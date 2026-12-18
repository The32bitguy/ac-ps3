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
#include <pthread.h>   /* W8-R20d: independent watchdog thread */
#include <unistd.h>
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
static volatile u32   s_flip_handler_calls = 0;  /* W8-R26: counted, never logged */
static u32            s_flip_count      = 0;
static u32            s_wait_count      = 0;
static u32            s_wait_us         = 0;
static u32            s_frames_skipped  = 0;   /* W8-R28: vsync=0, no free buffer */
static volatile int   s_exit_requested  = 0;
static volatile int   s_wdt_run         = 1;   /* W8-R21: watchdog thread lifetime */
static unsigned long long s_frame_cpu_start = 0;   /* W8-R22: hitch accounting */
/* W8-R25: frame *pacing*, present-to-present.  This is what the player feels as
 * a hitch in movement: not a long frame, but an uneven one.  A 16.7 ms frame
 * that becomes 33 ms moves the player 33 ms worth of distance in one step, and
 * the eye reads that as the world jumping rather than as a low frame rate.
 * Min/max/count over 17 ms are read and reset by the ACPS3-WD line. */
static unsigned long long s_pace_last = 0;
static u32            s_pace_min = 0;
static u32            s_pace_max = 0;
static u32            s_pace_over = 0;
static u32            s_pace_n = 0;
static u32            s_pace_b[4] = { 0, 0, 0, 0 };   /* W8-R26: <12, <20, <28, >=28 ms */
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

/* W8-R19: is the getter pair still allowed to veto the request?
 *
 * It is not, on the console.  The hardware boot log of the W8-S client
 * (build-ps3-logs/w8p/r18/README.md) has
 *
 *     ACPS3-BOOT: gcm default FIFO getter: 0 words / 0-word segments
 *     ACPS3-BOOT: FIFO request SKIPPED (getter zero): keeping the SDK's
 *                 7168-word ring; expect ~14 wraps/frame, not fatal
 *
 * so HEN's cellGcmSys answers the getter pair with zeros exactly like RPCS3's
 * does, and the canary below could not tell "this gcm has no settable default"
 * from "getter unimplemented, setter fine".  On the console it guessed wrong:
 * the ring stayed at the SDK's 7168 words (27 KiB), so a world frame of
 * ac_desert (~300 000 words) went through ps3gl_fifo_wrap() roughly 14 times --
 * and W6-A2's wrap path (rsxSetJumpCommand, then wait for get == base) is one
 * of the two suspects for the hard fault the title takes ~10 s into a game.
 *
 * The request is therefore UNCONDITIONAL by default: the setter is the
 * documented way to size the ring and it works on the console.  The old
 * behaviour is still reachable, because on RPCS3 the setter genuinely does
 * fault when it is called before the context exists (Access violation at 0x4,
 * build-ps3-logs/w7a2/probe):
 *
 *   -DACPS3_FIFO_UNCONDITIONAL=0   build-time: canary is the default
 *                                  (what the RPCS3 boot gate builds)
 *   ACPS3_FIFO_CANARY=1            run-time: canary for this launch only
 *
 * ACPS3_FIFO_WORDS=<words> still forces the call with a size of its own, in
 * both modes, exactly as before. */
#ifndef ACPS3_FIFO_UNCONDITIONAL
    #define ACPS3_FIFO_UNCONDITIONAL 1
#endif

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
 * W8-R19 changed the conclusion.  The assumption above -- "hardware's getter
 * reports gcm's real default, so the getter is a usable canary" -- is false on
 * the console: HEN's cellGcmSys answers 0 words / 0-word segments, exactly like
 * RPCS3 does, so the canary skipped the 1 MiB request on hardware and the
 * shipped client ran the whole game on the SDK's 7168-word ring.  The request
 * is unconditional by default now (ACPS3_FIFO_UNCONDITIONAL, above
 * s_fifo_request); the canary survives only as the RPCS3 escape hatch.
 * ACPS3_FIFO_WORDS overrides the size and forces the call in both modes. */
int ps3video_config_default_fifo(void)
{
    u32 words, seg, want = PS3VIDEO_FIFO_WORDS, want_seg = PS3VIDEO_FIFO_SEG_WORDS;
    const char *env;
    int canary, have_default;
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

    /* W8-R19: canary by build default only, and only while nobody asked for
     * the request unconditionally.  See the ACPS3_FIFO_UNCONDITIONAL comment
     * above s_fifo_request. */
    canary = !ACPS3_FIFO_UNCONDITIONAL;
    {
        const char *ce = getenv("ACPS3_FIFO_CANARY");
        if (ce && *ce)
            canary = (strtoul(ce, NULL, 0) != 0);
    }

    words = gcmGetDefaultCommandWordSize();
    seg   = gcmGetDefaultSegmentWordSize();
    printf("[ps3video] gcm default FIFO: %u words in %u-word segments%s\n",
           (unsigned)words, (unsigned)seg, env && *env ? " (ACPS3_FIFO_WORDS set)" : "");

    acps3_bootlogf("ACPS3-BOOT: gcm default FIFO getter: %u words / %u-word segments\n",
                   (unsigned)words, (unsigned)seg);

    /* What the getter has to report for its answer to mean anything: a real
     * gcm default (>= 1024 words), non-zero segments, word-aligned. */
    have_default = (words >= 1024u && seg != 0u && (words & 7u) == 0u);

    if (canary && (!env || !*env) && !have_default) {
        printf("[ps3video] command FIFO request SKIPPED (canary): this cellGcmSys "
               "reports no default FIFO (getter %u words / %u-word segments) and "
               "the canary was asked for.  Keeping the SDK's 7168-word ring and "
               "its wrap path -- on RPCS3 the setter faults inside the emulator "
               "(Access violation at 0x4, build-ps3-logs/w7a2/probe), which is "
               "what -DACPS3_FIFO_UNCONDITIONAL=0 and ACPS3_FIFO_CANARY are for; "
               "the console default is the unconditional request.  "
               "docs/renderer-integration.md 13.3\n",
               (unsigned)words, (unsigned)seg);
        s_fifo_request = -1;
        acps3_bootlogf("ACPS3-BOOT: FIFO request SKIPPED (canary, getter %u/%u): "
                       "keeping the SDK's 7168-word ring\n",
                       (unsigned)words, (unsigned)seg);
        return 0;
    }

    if (!have_default)
        printf("[ps3video] gcm getter reports no usable default (%u words / "
               "%u-word segments) -- requesting anyway (W8-R19: HEN answers zero "
               "here and still honours the setter)\n",
               (unsigned)words, (unsigned)seg);

    /* W8-R19: this line is written *before* the call on purpose.  It is one
     * raw sysLv2FsWrite per boot-log file with no stdio buffer in the way, so a
     * console whose cellGcmSys faults inside the setter still leaves the last
     * line of /dev_hdd0/tmp/acps3-boot.log naming the call that killed it --
     * which is the first thing to check if the debug build dies before
     * "platform ready". */
    acps3_bootlogf("ACPS3-BOOT: FIFO setter call: %u words / %u-word segs "
                   "(getter %u/%u, canary %d)\n",
                   (unsigned)want, (unsigned)want_seg, (unsigned)words,
                   (unsigned)seg, canary);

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

/* W8-R26: NOTHING may be formatted or logged in here.
 *
 * This runs in the RSX flip *interrupt* handler.  Until this round it called
 *
 *     if (s_flip_completed % 60 == 0)
 *         acps3_bootlogf("ACPS3-TR flipcb n=%u head=%u\n", ...);
 *
 * i.e. a vsnprintf into a 512-byte buffer, once every 60 flips, with interrupts
 * disabled -- and `acps3_trace` being 0 only filtered the *write*, never the
 * formatting, because acps3_bootlogf() formats before acps3_bootlog() looks at
 * the filter.
 *
 * That was the once-a-second stall this project has chased through three rounds:
 * every ACPS3-HITCH frame in R24 and R25 is at a multiple of 60 (30-60 ms and
 * 26-43 ms respectively), it survived the asynchronous writer (R24), the
 * lock-free queue (R25) and the ACPS3-WD line's own accounting coming out at
 * 0.0 ms -- because it never was the watchdog line.  It only *coincided* with it:
 * both fire every 60 flips.
 *
 * A counter costs a decrement-and-branch and cannot stall anything.  If this
 * ever needs to be visible again, expose the counter through the ACPS3-WD line
 * (which runs on the frame thread), never from here. */
/* R68: RSX frame-finish timing.  After the last draw of every presented frame a backend label is written
 * (rsxSetWriteBackendLabel, the same primitive the vertex ring is fenced with; the RSX writes it only when
 * everything before it has finished).  The CPU never waits on it: ps3video_gpu_poll() just reads the label
 * words, from every pass mark in gl_drawframe, from the flip-slot wait and from present, so a finish is seen
 * within about a pass (usually well under 1 ms) of when it happened.
 *   lag   = time from "CPU finished submitting the frame" to "RSX finished it".  Near 0 = the RSX keeps up
 *           with the CPU (CPU-bound); several ms and growing = the RSX is the limit.
 *   span  = from when the RSX could start the frame (not before the CPU began it, the previous frame's finish
 *           or the previous flip) to its finish.  span minus sub is time the RSX spent beyond the CPU's own.
 *   sub   = CPU time from frame_begin to the end of submission (the number the HITF lines call cpu).
 *   depth = frames submitted but not yet finished when this one was submitted. */
#define GT_RING   8
#define GT_LABEL0 100
static u32 gt_seq, gt_polled, gt_flipseen, gt_n, gt_miss, gt_blind;
static unsigned long long gt_begin[GT_RING], gt_sub[GT_RING], gt_flipt[GT_RING], gt_prevdone;
static u32 gt_lag_sum, gt_lag_max, gt_lag2, gt_lag5, gt_lag10, gt_span_sum, gt_span_max, gt_span_n;
static u32 gt_sub_sum, gt_sub_max, gt_depth_sum;
static unsigned long long gt_bytes, gt_verts, gt_subs;

void ps3video_gpu_poll(void)
{
    unsigned long long now;
    u32 fc;

    if (!s_ready) return;
    fc = s_flip_completed;
    if (gt_polled == gt_seq && gt_flipseen == fc) return;
    now = acps3_microseconds();
    while (gt_flipseen != fc && (u32)(fc - gt_flipseen) < 64u) {
        gt_flipt[gt_flipseen % GT_RING] = now;
        gt_flipseen++;
    }
    gt_flipseen = fc;
    while (gt_polled != gt_seq) {
        u32 q = gt_polled, i = q % GT_RING;
        volatile u32 *lab = (volatile u32 *)gcmGetLabelAddress((u8)(GT_LABEL0 + i));
        unsigned long long start;
        u32 lag, sub;

        if (*lab != q + 1u) break;
        lag = (now > gt_sub[i]) ? (u32)(now - gt_sub[i]) : 0u;
        sub = (gt_sub[i] > gt_begin[i]) ? (u32)(gt_sub[i] - gt_begin[i]) : 0u;
        start = gt_begin[i];
        if (q > 0) {
            if (gt_prevdone > start) start = gt_prevdone;
            if ((u32)(gt_flipseen - q) < 0x80000000u && gt_flipseen >= q && gt_flipt[(q - 1) % GT_RING] > start)
                start = gt_flipt[(q - 1) % GT_RING];
        }
        gt_lag_sum += lag; if (lag > gt_lag_max) gt_lag_max = lag;
        if (lag > 2000u) gt_lag2++;
        if (lag > 5000u) gt_lag5++;
        if (lag > 10000u) gt_lag10++;
        if (now > start) {
            u32 span = (u32)(now - start);
            gt_span_sum += span; gt_span_n++;
            if (span > gt_span_max) gt_span_max = span;
        } else {
            gt_blind++;   /* two finishes seen in one poll: no usable span */
        }
        gt_sub_sum += sub; if (sub > gt_sub_max) gt_sub_max = sub;
        gt_prevdone = now;
        gt_polled++;
    }
}

/* r97: where the RSX time goes, by backend labels (r90/r91's rsxSetTimeStamp hangs this RSX setup).
 * Every pass mark (rendergl.cpp acst_mark) writes one backend label, GTS_LABEL, with value
 * frame<<8 | mark.  The RSX writes a backend label only once everything before it has gone through
 * the pipeline, so the value it holds says which pass the RSX has finished.  A poll thread (only
 * with gputs=1) reads the label every ~40 us and records each new value with its time; each frame's
 * marks are then timed from that record.  A mark the poll skipped (two passes finished between
 * polls) gets the time of the next one seen, so its time lands in the later pass.
 *   rsx seg = time from when the RSX could start the pass (previous pass finished, and the CPU had
 *             begun issuing it) to when the pass's label was written.  If the RSX had caught up and
 *             was waiting for the CPU to issue more, that wait lands here too; the `fed` figure is the
 *             share of each pass that finished within 0.1 ms of the CPU issuing its last command,
 *             i.e. was CPU-fed rather than RSX-bound. */
#define GTS_LABEL 120
#define GTS_PER   64u
#define GTS_FR    8u
#define GTS_NAMES 32
#define GTS_RING  4096u
static u8  gts_idx[GTS_FR][GTS_PER];
static unsigned long long gts_cpu[GTS_FR][GTS_PER], gts_t[GTS_FR][GTS_PER];
static u32 gts_cnt[GTS_FR], gts_fseq[GTS_FR], gts_used[GTS_FR], gts_fid[GTS_FR], gts_frame;
static unsigned long long gts_sum[GTS_NAMES], gts_tot, gts_totmax;
static u32 gts_fed[GTS_NAMES], gts_marks[GTS_NAMES];
static u32 gts_n, gts_bad, gts_late, gts_skipped;
static const char *const *gts_names;
static int gts_open;   /* r91: only between ps3gl_begin_frame and ps3gl_end_frame */
static int gts_count;
/* poll thread -> frame thread: single producer, single consumer */
static volatile u32 gts_rv[GTS_RING];
static volatile unsigned long long gts_rt[GTS_RING];
static volatile u32 gts_rw;
static u32 gts_rr;
static volatile int gts_thr_run;
static pthread_t gts_thr;

static void *gts_poller(void *arg)
{
    volatile u32 *lab = (volatile u32 *)gcmGetLabelAddress((u8)GTS_LABEL);
    u32 last = *lab;
    (void)arg;
    while (gts_thr_run) {
        u32 v = *lab;
        if (v != last) {
            u32 w = gts_rw;
            gts_rv[w % GTS_RING] = v;
            gts_rt[w % GTS_RING] = acps3_microseconds();
            __asm__ __volatile__ ("lwsync" ::: "memory");
            gts_rw = w + 1u;
            last = v;
        }
        usleep(40);
    }
    return NULL;
}

static void gts_start(void)
{
    static int started;
    if (started || !acps3_dbg_gputs) return;
    started = 1;
    *(volatile u32 *)gcmGetLabelAddress((u8)GTS_LABEL) = 0xffffffffu;
    gts_thr_run = 1;
    if (pthread_create(&gts_thr, NULL, gts_poller, NULL) != 0) {
        gts_thr_run = 0;
        acps3_bootlogf("ACPS3-GPUP poll thread failed: per-pass RSX timing off\n");
    } else {
        acps3_bootlogf("ACPS3-GPUP per-pass RSX timing on (backend label %d, poll thread)\n", GTS_LABEL);
    }
}

/* consume the poll record: time every mark that a seen value covers */
static void gts_drain(void)
{
    u32 w = gts_rw;
    __asm__ __volatile__ ("lwsync" ::: "memory");
    if (w - gts_rr > GTS_RING) gts_rr = w - GTS_RING;
    while (gts_rr != w) {
        u32 v = gts_rv[gts_rr % GTS_RING];
        unsigned long long t = gts_rt[gts_rr % GTS_RING];
        u32 fid = v >> 8, c = v & 0xffu, f, k;
        gts_rr++;
        if (v == 0xffffffffu) continue;
        for (f = 0; f < GTS_FR; f++) {
            if (!gts_used[f]) continue;
            if (gts_fid[f] == fid) {
                for (k = 0; k <= c && k < gts_cnt[f]; k++) if (!gts_t[f][k]) gts_t[f][k] = t;
            } else if ((u32)(fid - gts_fid[f]) - 1u < 0x00800000u) {
                /* a later frame's label: every mark of this earlier frame is done */
                for (k = 0; k < gts_cnt[f]; k++) if (!gts_t[f][k]) gts_t[f][k] = t;
            }
        }
    }
}

void ps3video_gpu_ts(int idx, const char *const *names, int count)
{
    u32 f, c;
    if (!gts_open || !s_ready || !s_ctx || !ps3gl_get_ctx() || !acps3_dbg_gputs || idx < 0 || idx >= GTS_NAMES) return;
    gts_start();
    if (!gts_thr_run) return;
    gts_names = names; gts_count = count < GTS_NAMES ? count : GTS_NAMES;
    f = gts_frame % GTS_FR;
    c = gts_cnt[f];
    if (c >= GTS_PER) return;
    ps3gl_flush_imm();            /* pending immediate-mode batches belong to this pass */
    /* r91: every write into the command buffer goes through ps3gl's guard */
    ps3gl_fifo_guard("gputs");
    rsxSetWriteBackendLabel(ps3gl_get_ctx(), (u32)GTS_LABEL, (gts_frame & 0x00ffffffu) << 8 | c);
    /* publish now: otherwise the pass's commands (and this label) wait for ps3gl's next periodic
       flush, and that wait would be booked to the pass as if the RSX were busy */
    ps3gl_fifo_flush("gputs");
    gts_idx[f][c] = (u8)idx;
    gts_cpu[f][c] = acps3_microseconds();
    gts_t[f][c] = 0;
    gts_fid[f] = gts_frame & 0x00ffffffu;
    gts_cnt[f] = c + 1;
    gts_used[f] = 1;
}

static void gts_harvest(u32 f)
{
    u32 c, n = gts_cnt[f];
    unsigned long long t0, t, tot, start;
    unsigned long long seg[GTS_NAMES];
    u32 fed[GTS_NAMES], mk[GTS_NAMES];
    if (n < 2) return;
    memset(seg, 0, sizeof(seg)); memset(fed, 0, sizeof(fed)); memset(mk, 0, sizeof(mk));
    for (c = 0; c < n; c++) if (!gts_t[f][c]) { gts_bad++; return; }
    t0 = gts_t[f][0];
    tot = 0;
    for (c = 1; c < n; c++) {
        u32 id = gts_idx[f][c];
        t = gts_t[f][c];
        if (t < t0 || t - t0 > 200000ull) { gts_bad++; return; }
        start = t0 > gts_cpu[f][c - 1] ? t0 : gts_cpu[f][c - 1];
        if (t > start) seg[id] += t - start;
        if (t <= gts_cpu[f][c] + 100ull) fed[id]++;
        if (t == t0) gts_skipped++;
        mk[id]++;
        tot += t > start ? t - start : 0;
        t0 = t;
    }
    for (c = 0; c < GTS_NAMES; c++) { gts_sum[c] += seg[c]; gts_fed[c] += fed[c]; gts_marks[c] += mk[c]; }
    gts_tot += tot;
    if (tot > gts_totmax) gts_totmax = tot;
    if (++gts_n >= 300u) {
        char line[1400];
        int len, i;
        len = snprintf(line, sizeof(line), "ACPS3-GPUP n=%u rsx=%.2f|%.1f bad=%u late=%u skipped=%u | ms(fed%%):",
                       gts_n, (double)gts_tot / (1e3 * gts_n), (double)gts_totmax / 1e3, gts_bad, gts_late, gts_skipped);
        for (i = 0; i < gts_count && len < (int)sizeof(line) - 40; i++) {
            double ms = (double)gts_sum[i] / (1e3 * gts_n);
            if ((ms >= 0.02 || gts_marks[i]) && gts_names)
                len += snprintf(line + len, sizeof(line) - len, " %s=%.2f(%u)", gts_names[i], ms,
                                gts_marks[i] ? (unsigned)(100u * gts_fed[i] / gts_marks[i]) : 0u);
        }
        {
            /* r101: rdiag=1 cycles the world-strip experiments, one per GPUP window (the window's
               first ~3 frames still belong to the previous mode: harvest runs that far behind) */
            extern int acps3_dbg_rdiag, acps3_rdiag_mode;
            if (acps3_dbg_rdiag && len < (int)sizeof(line) - 16) {
                len += snprintf(line + len, sizeof(line) - len, " diag=%d", acps3_rdiag_mode);
                /* rdiag=2: alternate normal / publish each strip batch at once (mode 8) */
                acps3_rdiag_mode = acps3_dbg_rdiag == 2 ? (acps3_rdiag_mode ? 0 : 8) : (acps3_rdiag_mode + 1) % (acps3_dbg_rdiag == 3 ? 4 : 8);
            }
        }
        acps3_bootlogf("%s\n", line);
        memset(gts_sum, 0, sizeof(gts_sum)); memset(gts_fed, 0, sizeof(gts_fed)); memset(gts_marks, 0, sizeof(gts_marks));
        gts_tot = gts_totmax = 0;
        gts_n = gts_bad = gts_late = gts_skipped = 0;
    }
}

/* r101: fragments that pass the depth test in the sky box and the world strips, and the ZCull
   statistics, from GET_REPORT writes of the Z-pass type (cfg zstats=1).  That type is what the
   Halo port runs on hardware; rsxSetTimeStamp (type 0x10) is the one that hangs (r91).  Four
   frames of report slots; a slot is read back when it comes round again. */
#define ZS_BASE 1024u
#define ZS_PER  8u
#define ZS_FR   4u
static u32 zs_frame, zs_n, zs_miss, zs_open, zs_issued[ZS_FR];
static unsigned long long zs_env, zs_strips, zs_zc[4];
static volatile gcmReportData *zs_rep(u32 i) { return (volatile gcmReportData *)gcmGetReportDataAddress(i); }

void ps3video_zstats_mark(int phase)   /* 0: before the sky box, 1: after it, 2: after the strips */
{
    extern int acps3_dbg_zstats;
    gcmContextData *ctx = ps3gl_get_ctx();
    u32 slot = zs_frame % ZS_FR, base = ZS_BASE + slot * ZS_PER, k;
    if (!acps3_dbg_zstats || !s_ready || !ctx) return;
    ps3gl_flush_imm();
    ps3gl_fifo_guard("zstats");
    if (phase == 0) {
        if (zs_issued[slot]) {
            int ok = 1;
            for (k = 0; k < 6; k++) if (!zs_rep(base + k)->timer) ok = 0;
            if (ok) {
                u32 e = zs_rep(base)->value, s = zs_rep(base + 1)->value;
                zs_env += e; zs_strips += s >= e ? s - e : 0;
                for (k = 0; k < 4; k++) zs_zc[k] += zs_rep(base + 2 + k)->value;
                zs_n++;
            } else zs_miss++;
            if (zs_n + zs_miss >= 300u) {
                double n = zs_n ? (double)zs_n : 1.0, px = (double)s_width * s_height;
                acps3_bootlogf("ACPS3-ZSTATS n=%u miss=%u | zpass/frame: envbox=%.0f (%.2f screens) strips=%.0f (%.2f screens) | zcull stats0-3/frame: %.0f %.0f %.0f %.0f\n",
                               zs_n, zs_miss, zs_env / n, zs_env / n / px, zs_strips / n, zs_strips / n / px,
                               zs_zc[0] / n, zs_zc[1] / n, zs_zc[2] / n, zs_zc[3] / n);
                zs_n = zs_miss = 0; zs_env = zs_strips = 0; memset(zs_zc, 0, sizeof(zs_zc));
            }
        }
        for (k = 0; k < 6; k++) { zs_rep(base + k)->timer = 0; zs_rep(base + k)->value = 0; }
        __sync_synchronize();
        if (!zs_open) { rsxSetZCullStatsEnable(ctx, GCM_TRUE); zs_open = 1; }
        rsxSetClearReport(ctx, GCM_ZPASS_PIXEL_CNT);
        rsxSetClearReport(ctx, GCM_ZCULL_STATS);
        rsxSetZPixelCountEnable(ctx, GCM_TRUE);
    } else if (phase == 1) {
        rsxSetReport(ctx, GCM_ZPASS_PIXEL_CNT, base);
    } else {
        rsxSetReport(ctx, GCM_ZPASS_PIXEL_CNT, base + 1);
        rsxSetReport(ctx, GCM_ZCULL_STATS,  base + 2);
        rsxSetReport(ctx, GCM_ZCULL_STATS1, base + 3);
        rsxSetReport(ctx, GCM_ZCULL_STATS2, base + 4);
        rsxSetReport(ctx, GCM_ZCULL_STATS3, base + 5);
        rsxSetZPixelCountEnable(ctx, GCM_FALSE);
        zs_issued[slot] = 1;
        zs_frame++;
    }
}

/* At each frame submission: advance to the next slot, reading back the frame that used it. */
static void gts_next_frame(void)
{
    u32 f;
    gts_fseq[gts_frame % GTS_FR] = gt_seq;     /* this frame's finish label is gt_seq + 1 */
    gts_frame++;
    f = gts_frame % GTS_FR;
    gts_drain();
    if (gts_used[f]) {
        if (gts_cnt[f] && gts_t[f][gts_cnt[f] - 1]) gts_harvest(f);   /* every mark timed */
        else gts_late++;
    }
    gts_cnt[f] = 0;
    gts_used[f] = 0;
}

static void ps3video_gpu_frame_submitted(unsigned long long begin_us)
{
    const ps3gl_stats_t *st;
    u32 i;

    ps3gl_widx = acps3_dbg_widx;       /* R70: config -> ps3gl */
    ps3gl_wcheck = acps3_dbg_wcheck;
    if (gt_seq - gt_polled >= GT_RING) { gt_polled = gt_seq - GT_RING + 1u; gt_miss++; }
    i = gt_seq % GT_RING;
    gt_begin[i] = begin_us ? begin_us : acps3_microseconds();
    gt_sub[i] = acps3_microseconds();
    rsxSetWriteBackendLabel(s_ctx, (u32)(GT_LABEL0 + i), gt_seq + 1u);
    if (acps3_dbg_gputs) gts_next_frame();
    gt_seq++;
    ps3video_gpu_poll();
    gt_depth_sum += gt_seq - gt_polled;
    st = ps3gl_stats();
    if (st) { gt_bytes += st->vring_bytes; gt_verts += st->verts; gt_subs += st->flushes; }
    if (++gt_n >= 300u) {
        u32 n = gt_n, sn = gt_span_n ? gt_span_n : 1u;
        acps3_bootlogf("ACPS3-GPU n=%u lag=%.2f|%.1f (>2ms %u >5ms %u >10ms %u) span=%.2f|%.1f (n=%u blind=%u) "
                       "sub=%.2f|%.1f depth=%.2f ring=%uKB verts=%u subs=%u miss=%u\n",
                       n, (double)gt_lag_sum / (1000.0 * (double)n), (double)gt_lag_max / 1000.0,
                       gt_lag2, gt_lag5, gt_lag10,
                       (double)gt_span_sum / (1000.0 * (double)sn), (double)gt_span_max / 1000.0, gt_span_n, gt_blind,
                       (double)gt_sub_sum / (1000.0 * (double)n), (double)gt_sub_max / 1000.0,
                       (double)gt_depth_sum / (double)n,
                       (unsigned)(gt_bytes / n / 1024u), (unsigned)(gt_verts / n), (unsigned)(gt_subs / n), gt_miss);
        {
            char vl[420];
            if (ps3gl_vtx_report(vl, sizeof(vl), n) > 0) acps3_bootlogf("%s\n", vl);   /* R69 */
        }
        gt_n = gt_lag_sum = gt_lag_max = gt_lag2 = gt_lag5 = gt_lag10 = 0;
        gt_span_sum = gt_span_max = gt_span_n = gt_sub_sum = gt_sub_max = gt_depth_sum = gt_blind = gt_miss = 0;
        gt_bytes = gt_verts = gt_subs = 0;
    }
}

static void ps3video_flip_handler(u32 head)
{
    (void)head;
    s_flip_completed++;
    s_flip_handler_calls++;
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
    /* r93/r94: `vmode` in acps3-dbg.cfg tries one mode before the normal order:
         1 = native 1080p (1920x1080, square pixels)
        10 = 1600x1080, 11 = 1440x1080, 12 = 1280x1080: rendered narrower, the video
             scaler stretches it to 1920 wide on output (16:9 display, non-square pixels)
       If the display does not offer it, the list below still applies. */
    if (acps3_dbg_vmode == 1 || (acps3_dbg_vmode >= 10 && acps3_dbg_vmode <= 12)) {
        u32 want = (u32)acps3_dbg_vmode;
        static const char *const nm[] = { "1600x1080", "1440x1080", "1280x1080" };
        for (a = 0; a < sizeof(aspects) / sizeof(aspects[0]); a++) {
            if (videoGetResolutionAvailability(VIDEO_PRIMARY, want, aspects[a], 0) &&
                videoGetResolution(want, &mode_res) == 0) {
                *res = mode_res;
                *out_id = want;
                *out_name = want == 1 ? "1080" : nm[want - 10];
                return 1;
            }
        }
        acps3_bootlogf("ACPS3-BOOT: vmode=%d is not offered by the display; using the normal order\n", acps3_dbg_vmode);
    }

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
                   (unsigned)s_color_offset[2],
                   (unsigned)s_depth_offset, (unsigned)s_color_pitch);

    gcmSetFlipMode(GCM_FLIP_VSYNC);
    gcmSetFlipHandler(ps3video_flip_handler);

    sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, ps3video_sysutil_callback, NULL);

    s_cur_fb = 0;
    s_last_fb = 0;
    s_flip_queued = s_flip_completed = 0;
    gt_seq = gt_polled = gt_flipseen = 0; gt_prevdone = 0;   /* R68 */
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
#ifdef PS3
    /* W8-R20d: independent watchdog thread.  If the render thread wedges or
     * faults, the per-frame ACPS3-WD/TR lines stop -- but do they stop because
     * the render thread is stuck, or because the whole PPU/lv2 is?  This thread
     * answers that: if ACPS3-WDT lines keep flowing after the last ACPS3-WD,
     * the PPU is alive and only the render path is stuck; if they stop too,
     * the hang is system-level (RSX/lv2), and the last WDT line's put/get say
     * whether the RSX stopped consuming. */
    {
        static pthread_t wdt_tid;
        extern void *ps3video_wdt_thread(void *);
        /* W8-R25: `wdt=0` in acps3-dbg.cfg suppresses it, so one package can
         * answer whether the once-a-second stall comes from this thread's
         * wake-up (gcmGetControlRegister + a log line, from a second thread)
         * rather than from the frame thread's own ACPS3-WD line. */
        if (!acps3_dbg_wdt)
            acps3_bootlog("ACPS3-BOOT: WDT watchdog thread disabled (dbg cfg wdt=0)\n");
        else if (pthread_create(&wdt_tid, NULL, ps3video_wdt_thread, NULL) == 0)
            acps3_bootlog("ACPS3-BOOT: WDT watchdog thread started\n");
        else
            acps3_bootlog("ACPS3-BOOT: WDT thread FAILED to start\n");
    }
#endif
    return 1;
}

#ifdef PS3
/* R63: the last phase mark the render thread passed (rendergl.cpp acst_mark). The
 * watchdog line prints it, so a freeze shows which stage it stopped in. */
static const char *s_stage = "-";
void ps3video_stage_set(const char *s)
{
    s_stage = s ? s : "-";
}

void *ps3video_wdt_thread(void *arg)
{
    extern volatile int acps3_shutting_down;
    (void)arg;
    /* W8-R21: this thread must not outlive the platform.  It used to loop
     * forever and keep writing the boot log, so on exit it wrote into the
     * closing files/socket -- a fault *during* teardown, which the console
     * shows as the triple beep rather than a clean return to the XMB. */
    while (!acps3_shutting_down && s_wdt_run) {
        gcmControlRegister *ctrl;
        usleep(1000000);
        if (acps3_shutting_down || !s_wdt_run) break;
        ctrl = gcmGetControlRegister();
        acps3_bootlogf("ACPS3-WDT t=%ums f=%u stage=%s put=%u get=%u q=%u c=%u fi=%u/%u ld=%u\n",
                       (unsigned)acps3_millis(), (unsigned)ps3gl_frame_index(), s_stage,
                       ctrl ? (unsigned)ctrl->put : 0u,
                       ctrl ? (unsigned)ctrl->get : 0u,
                       (unsigned)s_flip_queued, (unsigned)s_flip_completed,
                       (unsigned)ps3gl_fifo_used(), (unsigned)ps3gl_fifo_capacity(),
                       acps3_logq_dropped_count());   /* R71: ld = log lines dropped so far */
    }
    return NULL;
}
#endif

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

    s_wdt_run = 0;   /* W8-R21: let the debug watchdog thread leave before teardown */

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

/* r94: 1280/1440/1600 x 1080 are stretched to 1920x1080 by the video scaler, so the picture is
   16:9 whatever the surface's own width/height ratio is. */
float ps3video_aspect(void)
{
    if (s_height == 1080 && s_width && s_width < 1920) return 16.0f / 9.0f;
    return s_height ? (float)s_width / (float)s_height : 16.0f / 9.0f;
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

/* W10-R52: called by the main loop after ps3video_frame_begin() returned 0 (no
 * free colour buffer).  Sleeps in small steps until the flip queue has room
 * again, with an 8 ms cap so input is never held up for longer than that.  The
 * loop then runs one simulation step for the next frame instead of ~17 while
 * the display catches up.  No frame rate cap: the wait ends as soon as a buffer
 * frees, so a 60 Hz display still shows one frame per flip. */
void ps3video_wait_flip_slot(void)
{
    unsigned long long t0 = acps3_microseconds();

    while (s_ready && (int)(s_flip_queued - s_flip_completed) > (PS3VIDEO_FB_COUNT - 2)) {
        ps3video_gpu_poll();   /* R68 */
        if (acps3_microseconds() - t0 > 8000ull) break;
        usleep(200);
    }
}

int ps3video_flip_slot_free(void)
{
    return !(s_ready && (int)(s_flip_queued - s_flip_completed) > (PS3VIDEO_FB_COUNT - 2));
}

/* R67 (oneupd=1): wait at the TOP of the main loop for a free colour buffer, so each loop iteration
 * can draw and the update runs once per displayed frame.  Same cap as ps3video_wait_flip_slot(): if the
 * RSX still holds every buffer after 8 ms this returns and the loop behaves exactly as before. */
void ps3video_wait_flip_slot_pump(void (*pump)(void), unsigned pump_us)
{
    unsigned long long t0 = acps3_microseconds(), last = t0;

    while (!ps3video_flip_slot_free()) {
        unsigned long long now = acps3_microseconds();
        if (now - t0 > 8000ull) break;
        if (pump && now - last >= (unsigned long long)pump_us) {
            pump();
            last = acps3_microseconds();
        }
        usleep(200);
    }
}

/* Returns 1 when the caller should draw and then call ps3video_present(), 0
 * when this frame must be dropped (see the vsync=0 path below). */
int ps3video_frame_begin(void)
{
    sysUtilCheckCallback();

    if (!s_ready)
        return 0;

    /* W8-R28: no vsync -- the main loop is never blocked by the display.
     *
     * A colour buffer is ours to draw into only while at most
     * FB_COUNT - 2 flips are outstanding (one buffer is on screen, the
     * queued ones are still the RSX's).  With three buffers that is one
     * flip in flight.  When no buffer is free the frame is dropped *here*,
     * before a single RSX command or vertex is submitted, so the CPU keeps
     * its own cadence: the loop's frame time is the work it costs instead
     * of a whole 16.7 ms display quantum, which is what made movement
     * stutter when a frame missed a vsync (W8-R25/R26/R27).
     *
     * The pixels on screen are still one per vsync -- the RSX flip is
     * vblank-synchronous and there is no tearing-free faster path -- but
     * simulation and input now advance at their own rate, and the visible
     * frame deltas are even because a frame that could not be shown was
     * never simulated against the display's clock. */
    /* r120: lost flip events.  In a 54-minute session (9 map changes) the
     * flip handler stopped firing with two flips outstanding and the RSX idle
     * (put == get): every later frame was dropped here and the picture froze
     * while the loop, sound and network kept running.  When no flip has
     * completed for 250 ms, ask GCM directly: flip status 0 means the last
     * queued flip is on screen, so every flip is done.  After 1 s, carry on
     * regardless (one buffer stays reserved).  A stray late handler call can
     * then push completed past queued, so clamp it. */
    if ((int)(s_flip_queued - s_flip_completed) < 0)
        s_flip_completed = s_flip_queued;
    if ((int)(s_flip_queued - s_flip_completed) > (PS3VIDEO_FB_COUNT - 2)) {
        static u32 seen_c = 0, recovers = 0;
        static unsigned long long quiet_since = 0;
        unsigned long long now = acps3_microseconds();
        if (quiet_since == 0 || seen_c != s_flip_completed) {
            seen_c = s_flip_completed;
            quiet_since = now;
        } else if (now - quiet_since > 250000ull) {
            u32 st = gcmGetFlipStatus();
            if (st == 0 || now - quiet_since > 1000000ull) {
                u32 q = s_flip_queued, c = s_flip_completed;
                unsigned quiet_ms = (unsigned)((now - quiet_since) / 1000ull);
                s_flip_completed = (st == 0) ? q : q - 1;
                seen_c = s_flip_completed;
                quiet_since = 0;
                if (++recovers <= 50)
                    acps3_bootlogf("ACPS3-FLIPLOST #%u q=%u c=%u status=%u quiet=%ums -> c=%u\n",
                                   (unsigned)recovers, (unsigned)q, (unsigned)c, (unsigned)st,
                                   quiet_ms, (unsigned)s_flip_completed);
            }
        }
    }
    if ((int)(s_flip_queued - s_flip_completed) > (PS3VIDEO_FB_COUNT - 2)) {
        s_frames_skipped++;
        s_in_frame = 0;
        return 0;
    }

    ps3video_set_render_target(s_cur_fb);
    s_in_frame = 1;

    /* ps3gl's ring is fenced per frame; the video layer owns the surface, so
     * the two are bracketed together here instead of in the draw loop. */
    ps3gl_begin_frame();
    gts_open = 1;
    if (s_flip_count < 1000000)   /* W8-R20 */
        acps3_bootlogf("ACPS3-TR begin: gl_begin done f=%u\n", (unsigned)s_flip_count);
    s_frame_cpu_start = acps3_microseconds();   /* W8-R22: hitch accounting */
    return 1;
}

void ps3video_present(void)
{
    if (!s_ready)
        return;

    if (s_flip_count < 1000000)   /* W8-R20 */
        acps3_bootlogf("ACPS3-TR present enter f=%u\n", (unsigned)s_flip_count);
    gts_open = 0;
    ps3gl_end_frame();
    if (s_flip_count < 1000000)   /* W8-R20 */
        acps3_bootlogf("ACPS3-TR present: end_frame done f=%u\n",
                       (unsigned)s_flip_count);

    /* Never gcmSetWaitFlip: the RSX must not stall the command stream on the
     * previous flip.  gcmSetFlipMode(GCM_FLIP_VSYNC) in ps3video_init() still
     * makes each flip land on vblank, without tearing; the CPU just never waits
     * for it.  A frame that finds no free colour buffer is dropped in
     * ps3video_frame_begin(). */
    ps3video_gpu_frame_submitted(s_frame_cpu_start);   /* R68: label after the last draw, before the flip */
    gcmResetFlipStatus();   /* r120: so gcmGetFlipStatus() answers for this flip */
    gcmSetFlip(s_ctx, s_cur_fb);
    rsxFlushBuffer(s_ctx);
    if (s_flip_count < 1000000)   /* W8-R20 */
        acps3_bootlogf("ACPS3-TR present: flip queued f=%u fb=%u\n",
                       (unsigned)s_flip_count, (unsigned)s_cur_fb);

    s_flip_queued++;
    s_flip_count++;
    /* First presented frame: the last milestone that separates "the frame loop
       runs" from "the TV has something on it".  Written once. */
    if (s_flip_count == 1)
        acps3_bootlog("ACPS3-BOOT: first frame presented (gcmSetFlip + flush ok)\n");

    s_last_fb = s_cur_fb;
    s_cur_fb = (s_cur_fb + 1) % PS3VIDEO_FB_COUNT;
    s_in_frame = 0;

    /* W8-R22 hitch accounting: the CPU time this frame actually cost, and how
     * much of it was spent blocked on the RSX, split by cause.  A frame that
     * overruns ~25 ms without much of it in the waits is PPE work; a frame whose
     * time is mostly `wrap`/`drain` is the 27 KiB command ring; `fence` is the
     * vertex segment.  Rate-limited to the first 120 events so a bad session
     * cannot flood the log. */
    if (s_frame_cpu_start) {
        uint32_t cpu_ms = (uint32_t)((acps3_microseconds() - s_frame_cpu_start) / 1000u);
        uint32_t wf = 0, ww = 0, wd = 0;

        ps3gl_wait_stats(&wf, &ww, &wd);
        {
            uint32_t widle = ps3gl_idle_us();
            if (cpu_ms >= 25u) {
                static int hits = 0;
                if (++hits <= 400)
                    acps3_bootlogf("ACPS3-HITCH f=%u cpu=%ums fence=%ums wrap=%ums drain=%ums idle=%ums q=%u c=%u\n",
                                   (unsigned)s_flip_count, (unsigned)cpu_ms,
                                   (unsigned)(wf / 1000u), (unsigned)(ww / 1000u),
                                   (unsigned)(wd / 1000u), (unsigned)(widle / 1000u),
                                   (unsigned)s_flip_queued, (unsigned)s_flip_completed);
                /* W8-R26: and the per-pass split of *that* frame, next to the
                 * number this layer measured.  sum < cpu means the time was not
                 * inside any pass -- which is what a stall in an interrupt
                 * handler looks like from here, and what took three rounds to
                 * see.  Never again without this line. */
                if (hits <= 400) acps3_hitch_dump(cpu_ms);
            }
        }
        ps3gl_wait_stats_reset();
        s_frame_cpu_start = 0;
    }

    ps3video_diag_sample();

    /* W8-R25: present-to-present interval, i.e. the pacing of what is on screen. */
    {
        unsigned long long nowus = acps3_microseconds();
        if (s_pace_last) {
            u32 dt = (u32)(nowus - s_pace_last);
            if (!s_pace_n || dt < s_pace_min) s_pace_min = dt;
            if (dt > s_pace_max) s_pace_max = dt;
            if (dt > 17000u) s_pace_over++;
            /* W8-R26: the shape, not just the extremes.  R25's log showed
               `pace 9/31/10 of 60` -- a minimum of 9 ms next to a 31 ms maximum
               is a two-frame rhythm (one frame queued without waiting, the next
               waiting for two vsyncs), which reads as judder in motion even
               though the average is exactly 60 fps.  Four buckets say whether
               that rhythm is there, and whether `blockflip` flattened it. */
            if (dt < 12000u)      s_pace_b[0]++;
            else if (dt < 20000u) s_pace_b[1]++;
            else if (dt < 28000u) s_pace_b[2]++;
            else                  s_pace_b[3]++;
            s_pace_n++;
        }
        s_pace_last = nowus;
    }
}

/* W8-R25: read the pacing window (seconds) and reset it.  Called by the
   ACPS3-WD line so one line carries both the fps average and the spread that
   the average hides. */
void ps3video_pace_stats(uint32_t *min_us, uint32_t *max_us, uint32_t *over, uint32_t *n,
                          uint32_t *buckets)
{
    if (min_us) *min_us = s_pace_min;
    if (max_us) *max_us = s_pace_max;
    if (over)   *over   = s_pace_over;
    if (n)      *n      = s_pace_n;
    if (buckets) {
        buckets[0] = s_pace_b[0];
        buckets[1] = s_pace_b[1];
        buckets[2] = s_pace_b[2];
        buckets[3] = s_pace_b[3];
    }
    s_pace_min = 0;
    s_pace_max = 0;
    s_pace_over = 0;
    s_pace_n = 0;
    s_pace_b[0] = s_pace_b[1] = s_pace_b[2] = s_pace_b[3] = 0;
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

/* W8-R28: frames the vsync=0 path dropped because every colour buffer was
 * still the RSX's.  Zero with vsync=1; with vsync=0 it is the honest measure of
 * how far ahead of the display the loop is running. */
uint32_t ps3video_frames_skipped(void)
{
    return s_frames_skipped;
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
/* r104: where the frame being drawn lives (the FXAA pass copies it GPU-side) */
int ps3video_color_target(uint32_t *off, uint32_t *pitch, uint32_t *w, uint32_t *h)
{
    int fb = s_in_frame ? s_cur_fb : s_last_fb;
    if (!s_ready) return 0;
    *off = s_color_offset[fb]; *pitch = s_color_pitch; *w = s_width; *h = s_height;
    return 1;
}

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
float ps3video_aspect(void) { return 16.0f / 9.0f; }
uint32_t ps3video_pitch(void) { return 0; }
const char *ps3video_mode_name(void) { return "host"; }
int ps3video_frame_begin(void) { return 1; }
void ps3video_gpu_poll(void) {}
void ps3video_present(void) {}
uint32_t ps3video_flip_wait_count(void) { return 0; }
uint32_t ps3video_flip_wait_us(void) { return 0; }
uint32_t ps3video_flip_count(void) { return 0; }
uint32_t ps3video_frames_skipped(void) { return 0; }
void ps3video_pace_stats(uint32_t *min_us, uint32_t *max_us, uint32_t *over, uint32_t *n,
                          uint32_t *buckets)
{
    int i;
    if (min_us) *min_us = 0;
    if (max_us) *max_us = 0;
    if (over)   *over   = 0;
    if (n)      *n      = 0;
    if (buckets) for (i = 0; i < 4; i++) buckets[i] = 0;
}
int  ps3video_exit_requested(void) { return 0; }
void ps3video_check_callback(void) {}

int ps3video_color_target(uint32_t *off, uint32_t *pitch, uint32_t *w, uint32_t *h)
{
    (void)off; (void)pitch; (void)w; (void)h;
    return 0;
}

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
