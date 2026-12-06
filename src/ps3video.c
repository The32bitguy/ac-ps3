/*
 * ps3video.c -- RSX/GCM video layer for the AC-PS3 client (see ps3video.h).
 *
 * Sequence distilled from the two reference ports in this repo:
 *   vendor/samples/xash3d-platform-ps3/vid_ps3.c   (videoInit/Configure/Flip)
 *   vendor/samples/halo-ps3-port/bringup/          (mode probing, flip wait)
 * and proven on this machine by scripts/samples/ps3gl-triangle (T02), which
 * boots an unmodified ps3gl + this exact bring-up order to a signed .self.
 *
 * Mode selection: 720p first (AC's own default split, cheapest for the RSX),
 * then 1080 (the TV decides interlace/progressive from its EDID -- a 1080i TV
 * lands here), then 480, and finally "whatever the TV is already in".  The
 * requested size from AC's config (scr_w/scr_h) is only a hint: the console
 * output mode wins, and main.cpp copies the real size back into screenw/h.
 *
 * Host builds get the same entry points with no-ops, so the header can be
 * included and the code path type-checked off-console (PLAN.md decision A5).
 */

#include "ps3video.h"
#include "ps3gl.h"
#include "ps3platform.h"   /* acps3_bootlog(): the hardware boot trace */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef PS3

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wold-style-definition"
#include <ppu-types.h>
#include <ppu-asm.h>
#include <sys/process.h>
#include <sys/systime.h>
#include <sysutil/sysutil.h>
#include <sysutil/video.h>
#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>
#pragma GCC diagnostic pop

#define RSX_CB_SIZE     (1 * 1024 * 1024)   /* command buffer, matches T02's sample */
#define RSX_HOST_SIZE   (8 * 1024 * 1024)   /* IO/host buffer for the command FIFO */

/* Command FIFO size asked of GCM, in 32-bit words (the unit the gcm API is
 * named after).  One MiB: the reference ports allocate the same, and a world
 * frame of ac_desert emits ~300 000 words, so a 262 144-word ring never has to
 * wrap inside a frame. */
#define PS3VIDEO_FIFO_WORDS     (1024u * 1024u / 4u)
#define PS3VIDEO_FIFO_SEG_WORDS (PS3VIDEO_FIFO_WORDS / 8u)

/* Frame diagnostics (defined after ps3video_init): a marker in every colour
 * buffer at init and a sample readback of the first presented frames. */
static void ps3video_diag_mark(void);
static void ps3video_diag_sample(void);

static gcmContextData *s_ctx            = NULL;
static void          *s_host_addr       = NULL;
static u32            s_color_pitch     = 0;
static u32            s_color_offset[PS3VIDEO_FB_COUNT];
static void          *s_color_buffer[PS3VIDEO_FB_COUNT];
static u32            s_depth_offset    = 0;
static void          *s_depth_buffer    = NULL;
static u32            s_width           = 0;
static u32            s_height          = 0;
static const char    *s_mode_name       = "none";
static int            s_cur_fb          = 0;
static int            s_last_fb         = 0;
static int            s_in_frame        = 0;
static int            s_ready           = 0;
static volatile u32   s_flip_queued     = 0;
static volatile u32   s_flip_completed  = 0;
static u32            s_flip_count      = 0;
static u32            s_wait_count      = 0;
static u32            s_wait_us         = 0;
static volatile int   s_exit_requested  = 0;
static u64            s_tb_frequency    = 0;

/* Readback staging (main memory).  The colour buffers live in RSX local
 * memory, which is not where a frame ends up once the RSX has drawn it: the
 * pixels have to be pulled back with an RSX-side transfer before the PPU may
 * read them.  On hardware a direct PPU read of GDDR3 is a cache-coherence
 * hazard; on RPCS3 the rendered surface lives in the host GPU and is only
 * flushed into guest memory by a transfer/flip.  This buffer is the
 * destination of that copy. */
static void          *s_readback_buffer = NULL;
static u32            s_readback_offset = 0;
static u32            s_readback_pitch  = 0;
static u32            s_readback_mapped = 0;
static int            s_readback_fb     = -1;
static u32            s_readback_frame  = 0;

/* Rectangle readback cache (PS3_RSX_GetColorRegion).  Same staging buffer as
 * the full-frame path -- one 256x256 region is at most a fourteenth of a frame,
 * so a second allocation would be waste -- with its own key, and taking either
 * one invalidates the other. */
static int            s_region_fb       = -1;
static u32            s_region_frame    = 0;
static int            s_region_x        = 0;
static int            s_region_y        = 0;
static int            s_region_w        = 0;
static int            s_region_h        = 0;
static u32            s_region_pitch    = 0;

/* ------------------------------------------------------------------------- */
/* helpers                                                                   */
/* ------------------------------------------------------------------------- */

/* 0 = not asked yet, 1 = the request was accepted, -1 = this gcm has no
 * settable default FIFO (see ps3video_config_default_fifo). */
static int s_fifo_request = 0;

/* Size the RSX command FIFO before anyone creates the RSX context.
 *
 * Who allocates it: whichever of the two callers reaches gcmInitBody() first.
 * In this port that is SDL_PSL1GHT, inside SDL_Init(SDL_INIT_VIDEO) in
 * src/main.cpp ("init: sdl"); ps3video_init() only allocates one when SDL did
 * not, because a second context is CELL_ENOMEM.
 *
 * Why it has to be set here: gcmInitBody() ignores the cmdSize argument its
 * caller passes and allocates gcm's *default* command word size instead, which
 * is 7168 words (28 KiB).  Measured in the renderer's own init line:
 *
 *     [ps3gl] command buffer: 7167 words (27 KiB) at FIFO byte 4096
 *
 * although SDL passes 0x10000 bytes (16 384 words) to rsxInit().  A world
 * frame of ac_desert emits ~300 000 words, so the writer reaches the end of the
 * ring 2-6 times per frame and ps3gl_fifo_wrap() has to drain the RSX twice per
 * wrap -- pure latency (docs/renderer-integration.md §11.9 and §13.3).
 * gcmSetDefaultCommandBufferAndSegmentWordSize() is the only lever that changes
 * what the next gcmInitBody() allocates, so main.cpp calls this immediately
 * before SDL_Init() and ps3video_init() calls it again before its own rsxInit()
 * fallback.  Both calls are idempotent.
 *
 * Why there is a guard: the setter is an import from cellGcmSys and it is not
 * implemented everywhere this port runs.  Measured on this machine's RPCS3
 * 0.0.43 (the two standalone probes under build-ps3-logs/w7a2/probe and
 * .../probe2):
 *
 *   - the loader *does* bind the import: its stub word holds a normal function
 *     descriptor (entry 0x100c36d0, TOC 0x100d88d0), the same shape as the two
 *     gcm imports that work (gcmSetDisplayBuffer 0x100c1dbc, gcmSetFlipMode
 *     0x100c1db0).  So "is the stub word set" cannot discriminate, and a
 *     call cannot be made safe by checking the pointer;
 *   - calling it *before* the RSX context exists dies with an access violation
 *     at 0x4 inside the emulator's handler -- exactly the boot crash W7-B saw
 *     on a client relinked with this change;
 *   - calling it *after* the context exists returns 0x802100ff and leaves the
 *     ring untouched, so it cannot retro-fit a bigger FIFO either;
 *   - the getter pair of the same gcm state (cellGcmGetDefaultCommandWordSize /
 *     ...SegmentWordSize) *is* harmless there and reports 0.
 *
 * Hardware's getter reports gcm's real default (the 7168 words above), so the
 * getter is the canary: ask it first, and only touch the setter when the loader
 * admits to having a default FIFO size at all.  A loader without the API costs
 * one log line instead of a boot crash.  ACPS3_FIFO_WORDS overrides the size,
 * and forces the call even when the canary fails -- an escape hatch for a real
 * console whose getter would behave differently, never something to set on
 * RPCS3. */
int ps3video_config_default_fifo(void)
{
    u32 words, seg, want = PS3VIDEO_FIFO_WORDS, want_seg = PS3VIDEO_FIFO_SEG_WORDS;
    const char *env;
    s32 rc;

    if (s_fifo_request)
        return s_fifo_request > 0;

    env = getenv("ACPS3_FIFO_WORDS");
    if (env && *env) {
        unsigned long v = strtoul(env, NULL, 0);
        if (v >= 1024 && v <= (4u * 1024u * 1024u / 4u)) {
            want = (u32)v & ~7u;
            want_seg = (want / 8u) & ~7u;
        }
    }

    words = gcmGetDefaultCommandWordSize();
    seg   = gcmGetDefaultSegmentWordSize();
    printf("[ps3video] gcm default FIFO: %u words in %u-word segments%s\n",
           (unsigned)words, (unsigned)seg, env && *env ? " (ACPS3_FIFO_WORDS set)" : "");

    acps3_bootlogf("ACPS3-BOOT: gcm default FIFO getter: %u words / %u-word segments\n",
                   (unsigned)words, (unsigned)seg);

    if ((!env || !*env) && (words < 1024u || seg == 0u || (words & 7u) != 0u)) {
        printf("[ps3video] command FIFO request SKIPPED: this cellGcmSys has no "
               "settable default FIFO (getter reports %u words / %u-word "
               "segments).  Keeping the SDK's 7168-word ring and its wrap path "
               "-- on RPCS3 the setter faults inside the emulator (Access "
               "violation at 0x4, build-ps3-logs/w7a2/probe), on hardware this "
               "is the supported path.  docs/renderer-integration.md 13.3\n",
               (unsigned)words, (unsigned)seg);
        s_fifo_request = -1;
        acps3_bootlog("ACPS3-BOOT: FIFO request SKIPPED (getter zero): keeping the SDK's 7168-word ring; expect ~14 wraps/frame, not fatal\n");
        return 0;
    }

    rc = gcmSetDefaultCommandBufferAndSegmentWordSize(want, want_seg);
    printf("[ps3video] command FIFO request: %u words (%u KiB) in %u segments of "
           "%u words -- rc %d\n",
           (unsigned)want, (unsigned)(want * 4u / 1024u),
           (unsigned)(want / want_seg), (unsigned)want_seg, (int)rc);
    s_fifo_request = (rc == 0) ? 1 : -1;
    acps3_bootlogf("ACPS3-BOOT: FIFO request %u words/%u-word segs -> rc %d\n",
                   (unsigned)want, (unsigned)want_seg, (int)rc);
    return s_fifo_request > 0;
}

static u64 ps3video_ticks(void)
{
    return __gettime();
}

static u32 ps3video_ticks_to_us(u64 ticks)
{
    if (!s_tb_frequency)
        s_tb_frequency = sysGetTimebaseFrequency();
    if (!s_tb_frequency)
        return 0;
    return (u32)(ticks / s_tb_frequency * 1000000ULL +
                 ticks % s_tb_frequency * 1000000ULL / s_tb_frequency);
}

static void ps3video_flip_handler(u32 head)
{
    (void)head;
    s_flip_completed++;
}

static void ps3video_sysutil_callback(u64 status, u64 param, void *userdata)
{
    (void)param;
    (void)userdata;

    switch (status) {
    case SYSUTIL_EXIT_GAME:
    case SYSUTIL_DRAW_BEGIN:
    case SYSUTIL_DRAW_END:
        break;
    default:
        break;
    }
    if (status == SYSUTIL_EXIT_GAME)
        s_exit_requested = 1;
}

/* Block until the RSX has finished with the buffer we are about to draw into.
 * With PS3VIDEO_FB_COUNT buffers at most FB_COUNT - 2 flips may be in flight
 * (one, now that the count is 3), so a frame that overruns the vsync interval
 * still has a free buffer instead of blocking on the previous flip and
 * snapping the whole render loop to 30 fps.  The reference ports spin with a
 * short sleep and force-sync if the flip callback never comes (a TV that drops
 * sync must not hang the game). */
static void ps3video_wait_for_free_buffer(void)
{
    u64 start;
    int waited = 0;

    if ((int)(s_flip_queued - s_flip_completed) <= PS3VIDEO_FB_COUNT - 2)
        return;

    start = ps3video_ticks();
    while ((int)(s_flip_queued - s_flip_completed) > PS3VIDEO_FB_COUNT - 2) {
        usleep(100);
        sysUtilCheckCallback();
        if (++waited > 20000) {
            printf("[ps3video] flip fence timed out, force-syncing\n");
            s_flip_completed = s_flip_queued;
            break;
        }
    }
    s_wait_count++;
    s_wait_us += ps3video_ticks_to_us(ps3video_ticks() - start);
}

static void ps3video_set_render_target(int index)
{
    gcmSurface sf;
    int i;

    memset(&sf, 0, sizeof(sf));

    sf.colorFormat      = GCM_SURFACE_A8R8G8B8;
    sf.colorTarget      = GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = GCM_LOCATION_RSX;
    sf.colorOffset[0]   = s_color_offset[index];
    sf.colorPitch[0]    = s_color_pitch;

    /* MRT slots 1..3 must be populated even when unused: rsxSetSurface
     * returns void, so a malformed surface is a black screen, not an error. */
    for (i = 1; i < 4; i++) {
        sf.colorLocation[i] = GCM_LOCATION_RSX;
        sf.colorOffset[i]   = s_color_offset[index];
        sf.colorPitch[i]    = 64;
    }

    sf.depthFormat   = GCM_SURFACE_ZETA_Z24S8;
    sf.depthLocation = GCM_LOCATION_RSX;
    sf.depthOffset   = s_depth_offset;
    sf.depthPitch    = s_width * 4;

    sf.type      = GCM_SURFACE_TYPE_LINEAR;
    sf.antiAlias = GCM_SURFACE_CENTER_1;

    sf.width  = s_width;
    sf.height = s_height;
    sf.x      = 0;
    sf.y      = 0;

    /* The surface is the one thing a frame cannot be blamed on the shim for, so
     * print exactly what the RSX was told for the first two frames (W8-M).  A
     * surface whose height is half the display's shows up here and nowhere
     * else: the draws succeed, the clear succeeds, and the bottom half of the
     * screen is never written by anything. */
    {
        static int surface_reports = 0;
        if (surface_reports < 2) {
            surface_reports++;
            printf("[ps3video] surface[%d]: %ux%u at %u,%u pitch %u offset 0x%x, "
                   "depth Z24S8 pitch %u offset 0x%x\n",
                   index, (unsigned)sf.width, (unsigned)sf.height,
                   (unsigned)sf.x, (unsigned)sf.y, (unsigned)sf.colorPitch[0],
                   (unsigned)sf.colorOffset[0], (unsigned)sf.depthPitch,
                   (unsigned)sf.depthOffset);
        }
    }

    rsxSetSurface(s_ctx, &sf);
}

/* ------------------------------------------------------------------------- */
/* mode selection                                                            */
/* ------------------------------------------------------------------------- */

typedef struct {
    u32         id;
    const char *name;
} ps3video_candidate_t;

/* Order matters: 720p (AC's sweet spot on the RSX) then 1080 then 480 then
 * "let the TV decide". 576 (PAL SD) is covered by the last entry. */
static const ps3video_candidate_t s_candidates[] = {
    { VIDEO_RESOLUTION_720, "720p" },
    { VIDEO_RESOLUTION_1080, "1080" },
    { VIDEO_RESOLUTION_480, "480" },
    { VIDEO_RESOLUTION_UNDEFINED, "tv" }
};

static int ps3video_choose_mode(videoResolution *res, u32 *out_id, const char **out_name)
{
    static const u32 aspects[] = { VIDEO_ASPECT_16_9, VIDEO_ASPECT_AUTO, VIDEO_ASPECT_4_3 };
    unsigned i, a;
    videoState state;
    videoResolution mode_res;

    /* Prefer 16:9, which is what AC ships its HUD/overlay layout for, then let
     * the system pick (AUTO follows the TV's EDID), then 4:3 as a last resort. */
    for (i = 0; i < sizeof(s_candidates) / sizeof(s_candidates[0]); i++) {
        for (a = 0; a < sizeof(aspects) / sizeof(aspects[0]); a++) {
            if (s_candidates[i].id == VIDEO_RESOLUTION_UNDEFINED) {
                if (videoGetState(VIDEO_PRIMARY, 0, &state) != 0 || !state.state)
                    continue;
                if (videoGetResolution(state.displayMode.resolution, &mode_res) != 0)
                    continue;
            } else {
                if (!videoGetResolutionAvailability(VIDEO_PRIMARY, s_candidates[i].id,
                                                    aspects[a], 0))
                    continue;
                if (videoGetResolution(s_candidates[i].id, &mode_res) != 0)
                    continue;
            }

            *res = mode_res;
            *out_id = s_candidates[i].id;
            *out_name = s_candidates[i].name;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* init / teardown                                                           */
/* ------------------------------------------------------------------------- */

int ps3video_init(uint32_t req_w, uint32_t req_h)
{
    videoResolution res;
    videoConfiguration vconfig;
    u32 mode_id = VIDEO_RESOLUTION_720;
    const char *mode_name = "720p";
    s32 ret;
    int i;

    (void)req_w;
    (void)req_h;

    if (s_ready)
        return 1;

    acps3_bootlog("ACPS3-BOOT: ps3video_init begin\n");

    s_host_addr = memalign(1024 * 1024, RSX_HOST_SIZE);
    if (!s_host_addr) {
        printf("[ps3video] FATAL: host buffer memalign(%d) failed\n", RSX_HOST_SIZE);
        acps3_bootlogf("ACPS3-BOOT: FATAL ps3video: memalign(%d) for the rsx host buffer failed\n", RSX_HOST_SIZE);
        return 0;
    }
    acps3_bootlogf("ACPS3-BOOT: ps3video host buffer %u MiB ok\n", (unsigned)(RSX_HOST_SIZE / (1024 * 1024)));

    /* SDL_PSL1GHT already brings the RSX up when AC's main.cpp does
       SDL_Init(SDL_INIT_VIDEO) ("init: video: sdl" in the boot log), and that
       path calls rsxInit() itself.  A second rsxInit() then fails with
       0x80010004 (CELL_ENOMEM): its sys_rsx_memory_allocate() would reserve
       another full VRAM block, and RPCS3 (like hardware) has only one.
       librsx publishes the live context as gGcmContext (rsx/rsx.h), so adopt
       it when it is already there instead of initialising the RSX twice.
       Seen on RPCS3 as:
         sys_rsx_memory_allocate(... size=0xea00000 ...) -> 0x80010004 CELL_ENOMEM
         [ps3video] rsxInit ret=-2147418108 ctx=0x0 */
    if (gGcmContext) {
        s_ctx = gGcmContext;
        printf("[ps3video] RSX already up (gGcmContext=%p), reusing the SDK context\n",
               (void *)s_ctx);
        acps3_bootlogf("ACPS3-BOOT: RSX context reused from SDL (0x%x)\n", (unsigned)(size_t)s_ctx);
    } else {
        /* SDL did not create the context, so this call is the one that
         * sizes it (see ps3video_config_default_fifo).  No-op when
         * main.cpp already asked. */
        ps3video_config_default_fifo();
        ret = rsxInit(&s_ctx, RSX_CB_SIZE, RSX_HOST_SIZE, s_host_addr);
        printf("[ps3video] rsxInit ret=%d ctx=%p (cb %u KiB, io %u MiB)\n",
               (int)ret, (void *)s_ctx, RSX_CB_SIZE / 1024, RSX_HOST_SIZE / (1024 * 1024));
        if (ret != 0 || !s_ctx) {
            printf("[ps3video] FATAL: rsxInit failed (%d)\n", (int)ret);
            /* The classic hardware-only boot stop: a second rsxInit() cannot
               get VRAM (0x80010004 CELL_ENOMEM) when something else already
               owns the RSX. */
            acps3_bootlogf("ACPS3-BOOT: FATAL ps3video: rsxInit ret=%d ctx=0x%x\n",
                           (int)ret, (unsigned)(size_t)s_ctx);
            return 0;
        }
        acps3_bootlogf("ACPS3-BOOT: rsxInit ok (cb %u KiB, io %u MiB)\n",
                       (unsigned)(RSX_CB_SIZE / 1024),
                       (unsigned)(RSX_HOST_SIZE / (1024 * 1024)));
    }

    if (!ps3video_choose_mode(&res, &mode_id, &mode_name)) {
        printf("[ps3video] FATAL: no usable video mode\n");
        /* Hardware only: videoGetResolutionAvailability() answers from the
           TV's EDID, so a console on an analogue cable, or a display that
           reports no mode, lands here and RPCS3 never does. */
        acps3_bootlog("ACPS3-BOOT: FATAL ps3video: no usable video mode (videoGetResolutionAvailability failed for 720p/1080/480/tv)\n");
        return 0;
    }

    s_width  = res.width;
    s_height = res.height;
    s_mode_name = mode_name;
    printf("[ps3video] display %ux%u (%s)\n", s_width, s_height, s_mode_name);
    acps3_bootlogf("ACPS3-BOOT: display mode %s %ux%u\n", s_mode_name, s_width, s_height);

    memset(&vconfig, 0, sizeof(vconfig));
    vconfig.resolution = (u8)mode_id;
    vconfig.format     = VIDEO_BUFFER_FORMAT_XRGB;
    vconfig.aspect     = VIDEO_ASPECT_16_9;
    vconfig.pitch      = s_width * 4;
    ret = videoConfigure(VIDEO_PRIMARY, &vconfig, NULL, 0);
    printf("[ps3video] videoConfigure(%s) ret=%d pitch=%u\n",
           s_mode_name, (int)ret, (unsigned)vconfig.pitch);
    if (ret != 0) {
        /* Keep going with our own pitch: the scanout still works on RPCS3 and
         * on hardware the mode was already accepted by the availability test. */
        printf("[ps3video] WARNING: videoConfigure failed, continuing with pitch %u\n",
               (unsigned)(s_width * 4));
    }
    acps3_bootlogf("ACPS3-BOOT: videoConfigure(%s) ret=%d pitch=%u\n",
                   s_mode_name, (int)ret, (unsigned)vconfig.pitch);

    s_color_pitch = vconfig.pitch ? vconfig.pitch : s_width * 4;
    if (s_color_pitch < s_width * 4)
        s_color_pitch = s_width * 4;

    for (i = 0; i < PS3VIDEO_FB_COUNT; i++) {
        s_color_buffer[i] = rsxMemalign(64, s_color_pitch * s_height);
        if (!s_color_buffer[i]) {
            printf("[ps3video] FATAL: rsxMemalign color[%d] (%u bytes) failed\n",
                   i, (unsigned)(s_color_pitch * s_height));
            return 0;
        }
        rsxAddressToOffset(s_color_buffer[i], &s_color_offset[i]);
        ret = gcmSetDisplayBuffer(i, s_color_offset[i], s_color_pitch, s_width, s_height);
        if (ret != 0)
            printf("[ps3video] WARNING: gcmSetDisplayBuffer[%d] ret=%d\n", i, (int)ret);
    }

    s_depth_buffer = rsxMemalign(64, s_width * s_height * 4);
    if (!s_depth_buffer) {
        printf("[ps3video] FATAL: rsxMemalign depth (%u bytes) failed\n",
               (unsigned)(s_width * s_height * 4));
        acps3_bootlogf("ACPS3-BOOT: FATAL ps3video: rsxMemalign depth (%u bytes) failed\n",
                       (unsigned)(s_width * s_height * 4));
        return 0;
    }
    rsxAddressToOffset(s_depth_buffer, &s_depth_offset);
    /* Every display buffer is registered by now: this is the last line before
       a flip can work at all. */
    acps3_bootlogf("ACPS3-BOOT: surfaces ok: %d buffers (color0=0x%x color1=0x%x color2=0x%x) depth=0x%x pitch=%u\n",
                   (int)PS3VIDEO_FB_COUNT,
                   (unsigned)s_color_offset[0], (unsigned)s_color_offset[1],
                   (unsigned)(PS3VIDEO_FB_COUNT > 2 ? s_color_offset[2] : 0u),
                   (unsigned)s_depth_offset, (unsigned)s_color_pitch);

    gcmSetFlipMode(GCM_FLIP_VSYNC);
    gcmSetFlipHandler(ps3video_flip_handler);

    sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, ps3video_sysutil_callback, NULL);

    s_cur_fb = 0;
    s_last_fb = 0;
    s_flip_queued = s_flip_completed = 0;
    s_flip_count = s_wait_count = s_wait_us = 0;
    s_exit_requested = 0;
    s_in_frame = 0;
    s_ready = 1;

    /* Staging buffer for PS3_RSX_GetColorBuffer(): how many bytes a blit has
     * to move per readback, and where it lands. */
    s_readback_pitch = s_width * 4;
    /* The destination of the local-to-main blit has to be memory the RSX can
     * address, which plain main memory is not: it needs an RSX I/O mapping.
     * librsx maps only the io buffer it was given, so map our own staging
     * area here (1 MB aligned, a multiple of 1 MB -- the same rule rsxInit
     * states for its io buffer). */
    {
        size_t need = (size_t)s_readback_pitch * s_height;
        size_t map_size = (need + (1024 * 1024 - 1)) & ~(size_t)(1024 * 1024 - 1);

        s_readback_buffer = memalign(1024 * 1024, map_size);
        if (s_readback_buffer &&
            gcmMapMainMemory(s_readback_buffer, (u32)map_size, &s_readback_offset)) {
            printf("[ps3video] WARNING: gcmMapMainMemory(%u) failed for the readback "
                   "buffer; glReadPixels falls back to RSX-local memory\n",
                   (unsigned)map_size);
            free(s_readback_buffer);
            s_readback_buffer = NULL;
            s_readback_offset = 0;
        }
        if (s_readback_buffer && !s_readback_offset) {
            printf("[ps3video] WARNING: readback buffer mapped at offset 0\n");
            free(s_readback_buffer);
            s_readback_buffer = NULL;
        }
        if (!s_readback_buffer)
            printf("[ps3video] WARNING: no readback staging buffer\n");
        s_readback_mapped = (u32)map_size;
        /* gcmMapMainMemory() is a real lv2 call on hardware and an emulated one
           on RPCS3; a failed mapping only costs screenshots/water, so it is a
           note, never a fatal. */
        acps3_bootlogf("ACPS3-BOOT: readback buffer %s (%u bytes mapped)\n",
                       s_readback_buffer ? "ok" : "UNAVAILABLE",
                       (unsigned)(s_readback_buffer ? map_size : 0));
    }
    s_readback_fb = -1;
    s_readback_frame = 0;

    /* Fill both colour buffers with a marker before anything draws.  A frame
     * that still holds the marker after a present was never written by the RSX
     * (the draw never reached the surface), which is the one thing a black
     * screenshot cannot tell apart from "the scene really is black" -- see
     * ps3video_diag_sample() below and docs/renderer-integration.md §11.5. */
    ps3video_diag_mark();

    printf("[ps3video] offsets: color0=0x%x color1=0x%x depth=0x%x readback=0x%x "
           "(%u bytes)\n",
           (unsigned)s_color_offset[0], (unsigned)s_color_offset[1],
           (unsigned)s_depth_offset, (unsigned)s_readback_offset,
           (unsigned)s_readback_mapped);
    printf("[ps3video] RSX ready: %ux%u pitch %u, %d display buffers, Z24S8\n",
           s_width, s_height, (unsigned)s_color_pitch, PS3VIDEO_FB_COUNT);
    acps3_bootlog("ACPS3-BOOT: ps3video_init done (RSX ready)\n");
    return 1;
}

/* ------------------------------------------------------------------------- */
/* frame diagnostics (headless runs)                                         */
/* ------------------------------------------------------------------------- */
/* RPCS3 runs with --no-gui have no window and no screenshot key, so the only
 * evidence a frame reached the screen is the guest's own readback.  Two cheap
 * checks make that evidence conclusive:
 *
 *   ps3video_diag_mark()   writes a marker colour into every colour buffer at
 *                          init;
 *   ps3video_diag_sample() reads a few pixels of the buffer that was just
 *                          presented, for the first PS3VIDEO_DIAG_FRAMES frames.
 *
 * Marker still there = the RSX never wrote the surface.  Marker gone and black
 * = the scene drew black (state/program problem, not a draw problem).  Neither
 * costs anything after the first frames. */
#define PS3VIDEO_DIAG_FRAMES 3

static void ps3video_diag_mark(void)
{
    const u32 marker = 0xFF00FF00u;   /* ARGB: opaque green, obvious by eye too */
    int i;

    for (i = 0; i < PS3VIDEO_FB_COUNT; i++) {
        u32 *p = (u32 *)s_color_buffer[i];
        size_t words = (size_t)s_color_pitch * s_height / sizeof(u32);
        if (!p) continue;
        while (words--)
            *p++ = marker;
    }
}

static void ps3video_diag_sample(void)
{
    static u32 frame = 0;
    const void *base;
    u32 w = 0, h = 0, pitch = 0;
    u32 probes[5][2];
    int i;

    if (++frame > PS3VIDEO_DIAG_FRAMES)
        return;

    base = PS3_RSX_GetColorBuffer(&pitch, &w, &h);
    if (!base)
        return;

    probes[0][0] = w / 2; probes[0][1] = h / 2;
    probes[1][0] = w / 4; probes[1][1] = h / 4;
    probes[2][0] = w * 3 / 4; probes[2][1] = h / 4;
    probes[3][0] = w / 4; probes[3][1] = h * 3 / 4;
    probes[4][0] = w * 3 / 4; probes[4][1] = h * 3 / 4;

    printf("[ps3video] frame %u readback:", (unsigned)frame);
    for (i = 0; i < 5; i++) {
        const u32 *row = (const u32 *)((const u8 *)base + probes[i][1] * pitch);
        printf(" %08x", (unsigned)row[probes[i][0]]);
    }
    printf(" (fb %d, %ux%u)\n", s_last_fb, (unsigned)w, (unsigned)h);
}

void ps3video_shutdown(void)
{
    int i;

    if (!s_ready)
        return;

    /* The RSX may still be reading the ring and the display buffers; a full
     * idle wait before freeing is the difference between a clean exit and a
     * crash on the way out (vid_ps3.c does the same). */
    if (s_ctx)
        rsxFinish(s_ctx, 0);

    gcmSetFlipHandler(NULL);

    for (i = 0; i < PS3VIDEO_FB_COUNT; i++) {
        if (s_color_buffer[i]) {
            rsxFree(s_color_buffer[i]);
            s_color_buffer[i] = NULL;
        }
    }
    if (s_depth_buffer) {
        rsxFree(s_depth_buffer);
        s_depth_buffer = NULL;
    }
    if (s_host_addr) {
        free(s_host_addr);
        s_host_addr = NULL;
    }
    if (s_readback_buffer) {
        free(s_readback_buffer);
        s_readback_buffer = NULL;
    }

    s_ctx = NULL;
    s_color_pitch = 0;
    s_width = s_height = 0;
    s_mode_name = "none";
    s_ready = 0;
    printf("[ps3video] RSX shut down\n");
}

int ps3video_is_ready(void)
{
    return s_ready;
}

void *ps3video_context(void)
{
    return s_ctx;
}

uint32_t ps3video_width(void)
{
    return s_width ? s_width : 1280;
}

uint32_t ps3video_height(void)
{
    return s_height ? s_height : 720;
}

uint32_t ps3video_pitch(void)
{
    return s_color_pitch;
}

const char *ps3video_mode_name(void)
{
    return s_mode_name;
}

/* ------------------------------------------------------------------------- */
/* frame bracketing                                                          */
/* ------------------------------------------------------------------------- */

void ps3video_frame_begin(void)
{
    sysUtilCheckCallback();

    if (!s_ready)
        return;

    ps3video_wait_for_free_buffer();
    ps3video_set_render_target(s_cur_fb);
    s_in_frame = 1;

    /* ps3gl's ring is fenced per frame; the video layer owns the surface, so
     * the two are bracketed together here instead of in the draw loop. */
    ps3gl_begin_frame();
}

void ps3video_present(void)
{
    if (!s_ready)
        return;

    ps3gl_end_frame();

    gcmSetWaitFlip(s_ctx);
    gcmSetFlip(s_ctx, s_cur_fb);
    rsxFlushBuffer(s_ctx);

    s_flip_queued++;
    s_flip_count++;
    /* First presented frame: the last milestone that separates "the frame loop
       runs" from "the TV has something on it".  Written once. */
    if (s_flip_count == 1)
        acps3_bootlog("ACPS3-BOOT: first frame presented (gcmSetFlip + flush ok)\n");

    s_last_fb = s_cur_fb;
    s_cur_fb = (s_cur_fb + 1) % PS3VIDEO_FB_COUNT;
    s_in_frame = 0;

    ps3video_diag_sample();
}

uint32_t ps3video_flip_wait_count(void)
{
    return s_wait_count;
}

uint32_t ps3video_flip_wait_us(void)
{
    return s_wait_us;
}

uint32_t ps3video_flip_count(void)
{
    return s_flip_count;
}

int ps3video_exit_requested(void)
{
    return s_exit_requested;
}

void ps3video_check_callback(void)
{
    sysUtilCheckCallback();
}

/* ------------------------------------------------------------------------- */
/* colour buffer accessor (ps3gl glReadPixels / glCopyTexSubImage2D)          */
/* ------------------------------------------------------------------------- */

/* While a frame is being built the answer is the buffer being drawn into.
 * Between frames (screenshots taken after the swap) it is the one just
 * presented, which is the frame the caller means. */
void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    int fb = s_in_frame ? s_cur_fb : s_last_fb;

    if (!s_ready)
        return NULL;

    if (!s_readback_buffer) {
        /* No staging buffer: hand out the RSX-local surface as before.  On an
         * emulator that copy is not guaranteed to be what the RSX drew. */
        if (pitch)  *pitch  = s_color_pitch;
        if (width)  *width  = s_width;
        if (height) *height = s_height;
        return s_color_buffer[fb];
    }

    /* One copy per presented frame, however many readers ask: glReadPixels
     * (screenshots, dynshadow) and glCopyTexSubImage2D (water) both come
     * through here.
     *
     * While a frame is still being built, that de-duplication is wrong: a reader
     * that asks twice inside one frame wants the second answer to include the
     * commands it issued in between, and the staged buffer still holds the first
     * answer.  W8-O measured exactly that through this cache -- the HUD probe's
     * before/after readback reported "changed 0 of 921600" for a HUD that had
     * just submitted 1497 more vertices, because the second read was served from
     * the first read's copy.  (W8-G2's "gl_drawhud() changes none of 921600
     * pixels" came through the same cache, so treat that number with the same
     * suspicion.)  Mid-frame reads therefore always re-copy; between frames the
     * cache still answers "the frame that was presented", which is what a
     * screenshot wants. */
    if (s_in_frame || s_readback_fb != fb || s_readback_frame != s_flip_count) {
        static int warned = 0;

        rsxSetTransferImage(s_ctx, GCM_TRANSFER_LOCAL_TO_MAIN,
                            s_readback_offset, s_readback_pitch, 0, 0,
                            s_color_offset[fb], s_color_pitch, 0, 0,
                            s_width, s_height, 4);
        rsxFlushBuffer(s_ctx);
        /* The blit is a FIFO command, so a fence after it means the copy has
         * completed when it fires -- the same handshake cellGcmSetTransferImage
         * users do with cellGcmFinish(). */
        ps3gl_wait_idle(s_ctx);
        s_readback_fb = fb;
        s_readback_frame = s_flip_count;
        /* A full-frame copy overwrites the region path's contents too. */
        s_region_fb = -1;
        s_region_frame = 0;

        if (!warned) {
            printf("[ps3video] readback: %ux%u frame from fb %d via local-to-main "
                   "transfer (%u bytes)\n",
                   (unsigned)s_width, (unsigned)s_height, fb,
                   (unsigned)(s_readback_pitch * s_height));
            warned = 1;
        }
    }

    if (pitch)  *pitch  = s_readback_pitch;
    if (width)  *width  = s_width;
    if (height) *height = s_height;
    return s_readback_buffer;
}

/* One rectangle of the presented frame, pulled back on its own.  Same handshake
 * as the full-frame path (transfer command, then a wait on a fence behind it),
 * but the bytes moved are w * h * 4 instead of the whole surface: AC's water
 * reflection asks for the 256x256 corner it renders the mirror into
 * (rendergl.cpp:drawreflection() sets glViewport(0,0,size,size) and then copies
 * exactly that), and 262 KB instead of 3.7 MB is most of what that pass costs
 * on the console (docs/renderer-integration.md §13.2). */
void *PS3_RSX_GetColorRegion(int x, int y, int w, int h, uint32_t *dst_pitch,
                             int *out_w, int *out_h)
{
    int fb = s_in_frame ? s_cur_fb : s_last_fb;
    size_t need;
    u32 dpitch;
    u32 src_x, src_y;

    if (!s_ready || !s_readback_buffer || !s_readback_offset)
        return NULL;
    if (w <= 0 || h <= 0 || x < 0 || y < 0)
        return NULL;
    if ((u32)x + (u32)w > s_width || (u32)y + (u32)h > s_height)
        return NULL;

    /* The transfer engine needs a whole number of 16-byte units per row; 64 is
     * what the tile granularity likes and costs nothing. */
    dpitch = (((u32)w * 4u) + 63u) & ~63u;
    need = (size_t)dpitch * (size_t)h;
    if (need > (size_t)s_readback_pitch * (size_t)s_height)
        return NULL;

    /* RSX rows run top-down, GL rows bottom-up: the rectangle's top row is
     * (s_height - y - h) in surface coordinates. */
    src_x = (u32)x;
    src_y = s_height - (u32)y - (u32)h;

    if (!(s_region_fb == fb && s_region_frame == s_flip_count &&
          s_region_x == x && s_region_y == y &&
          s_region_w == w && s_region_h == h)) {
        static int region_reports = 0;

        rsxSetTransferImage(s_ctx, GCM_TRANSFER_LOCAL_TO_MAIN,
                            s_readback_offset, dpitch, 0, 0,
                            s_color_offset[fb], s_color_pitch, src_x, src_y,
                            (u32)w, (u32)h, 4);
        rsxFlushBuffer(s_ctx);
        ps3gl_wait_idle(s_ctx);

        /* One line per run (W7-A): the whole point of this path is that the
         * transfer is small, and the number is what the docs quote. */
        if (region_reports < 2) {
            printf("[ps3video] readback: %dx%d region at %d,%d from fb %d "
                   "(%u bytes, %.1f%% of the %u-byte frame)\n",
                   w, h, x, y, fb, (unsigned)need,
                   100.0f * (float)need / (float)(s_readback_pitch * s_height),
                   (unsigned)(s_readback_pitch * s_height));
            region_reports++;
        }

        /* The full-frame cache no longer describes the staging buffer. */
        s_readback_fb = -1;
        s_readback_frame = 0;

        s_region_fb    = fb;
        s_region_frame = s_flip_count;
        s_region_x     = x;
        s_region_y     = y;
        s_region_w     = w;
        s_region_h     = h;
        s_region_pitch = dpitch;
    }

    if (dst_pitch) *dst_pitch = s_region_pitch;
    if (out_w)     *out_w     = w;
    if (out_h)     *out_h     = h;
    return s_readback_buffer;
}

#else /* !PS3: host build, no RSX -- same contract, "not available" answers. */

int ps3video_init(uint32_t req_w, uint32_t req_h)
{
    (void)req_w;
    (void)req_h;
    return 0;
}

void ps3video_shutdown(void) {}
int  ps3video_is_ready(void) { return 0; }
void *ps3video_context(void) { return NULL; }
uint32_t ps3video_width(void) { return 0; }
uint32_t ps3video_height(void) { return 0; }
uint32_t ps3video_pitch(void) { return 0; }
const char *ps3video_mode_name(void) { return "host"; }
void ps3video_frame_begin(void) {}
void ps3video_present(void) {}
uint32_t ps3video_flip_wait_count(void) { return 0; }
uint32_t ps3video_flip_wait_us(void) { return 0; }
uint32_t ps3video_flip_count(void) { return 0; }
int  ps3video_exit_requested(void) { return 0; }
void ps3video_check_callback(void) {}

void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    if (pitch)  *pitch = 0;
    if (width)  *width = 0;
    if (height) *height = 0;
    return NULL;
}

void *PS3_RSX_GetColorRegion(int x, int y, int w, int h, uint32_t *dst_pitch,
                             int *out_w, int *out_h)
{
    (void)x; (void)y; (void)w; (void)h;
    if (dst_pitch) *dst_pitch = 0;
    if (out_w)     *out_w = 0;
    if (out_h)     *out_h = 0;
    return NULL;
}

int ps3video_config_default_fifo(void)
{
    /* No RSX on the host; the renderer keeps its ps3gl_get_color_buffer()
     * contract of "colour buffer not available".  Nothing to size, and the
     * "canary says no" answer is what the PS3 path would give too. */
    return 0;
}

#endif /* PS3 */
