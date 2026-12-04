/* ac-ps3 ps3gl sample -- T02 step 4.
 *
 * Minimal standalone program that brings up the RSX/GCM the same way
 * vendor/samples/xash3d-platform-ps3/vid_ps3.c does, initialises ps3gl
 * (vendor/samples/ps3gl-xash, ps3gl_init/begin_frame/end_frame), then draws
 * one frame of immediate-mode GL 1.1 geometry: a smooth-shaded RGB triangle
 * plus a procedural checker-textured quad, and presents it through GCM.
 *
 * Everything the engine normally supplies is stubbed in ps3gl_stubs.c
 * (Con_Printf, Platform_DoubleTime, PS3_RSX_GetColorBuffer).
 *
 * Output: acps3-ps3gl-tri.elf / .self in this directory.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <malloc.h>

#include <ppu-types.h>
#include <sys/process.h>
#include <sysutil/sysutil.h>
#include <sysutil/video.h>

/* PSL1GHT's rsx headers declare foo() instead of foo(void); ps3gl.h wraps the
 * same includes with the same diagnostic pragmas. */
#include "ps3gl.h"

SYS_PROCESS_PARAM(1001, 0x100000);

#define FB_COUNT        2
#define RSX_CB_SIZE     (1 * 1024 * 1024)   /* 1 MB command buffer (engine uses 1 MB) */
#define RSX_HOST_SIZE   (8 * 1024 * 1024)   /* 8 MB IO buffer */
#define MAX_FRAMES      240                 /* ~4 s at 60 Hz, then exit */

static gcmContextData *g_ctx;
static void           *g_host_addr;
static u32             g_color_pitch;
static u32             g_color_offset[FB_COUNT];
static void           *g_color_buffer[FB_COUNT];
static u32             g_depth_offset;
static void           *g_depth_buffer;
static u32             g_width = 1280, g_height = 720;
static int             g_cur_fb;
static volatile u32    g_flip_queued, g_flip_completed;
static volatile int    g_exit;

/* ---------------------------------------------------------------- */
/* ps3gl hooks the engine normally provides                          */
/* ---------------------------------------------------------------- */

void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    if (pitch)  *pitch  = g_color_pitch;
    if (width)  *width  = g_width;
    if (height) *height = g_height;
    return g_color_buffer[g_cur_fb];
}

/* ---------------------------------------------------------------- */
/* GCM/RSX bring-up                                                 */
/* ---------------------------------------------------------------- */

static void flip_handler(u32 head)
{
    (void)head;
    g_flip_completed++;
}

static void sysutil_cb(u64 status, u64 param, void *userdata)
{
    (void)param;
    (void)userdata;
    if (status == SYSUTIL_EXIT_GAME)
        g_exit = 1;
}

static void wait_for_free_buffer(void)
{
    int waited = 0;

    while ((int)(g_flip_queued - g_flip_completed) > FB_COUNT - 2) {
        usleep(100);
        if (++waited > 20000) {
            printf("[sample] flip fence timed out, force-syncing\n");
            g_flip_completed = g_flip_queued;
            break;
        }
    }
}

static void set_render_target(int index)
{
    gcmSurface sf;
    int i;

    memset(&sf, 0, sizeof(sf));

    sf.colorFormat      = GCM_SURFACE_A8R8G8B8;
    sf.colorTarget      = GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = GCM_LOCATION_RSX;
    sf.colorOffset[0]   = g_color_offset[index];
    sf.colorPitch[0]    = g_color_pitch;

    /* MRT slots 1..3 must be populated even when unused (rsxSetSurface returns
     * void, so a bad config is a black screen, not an error). */
    for (i = 1; i < 4; i++) {
        sf.colorLocation[i] = GCM_LOCATION_RSX;
        sf.colorOffset[i]   = g_color_offset[index];
        sf.colorPitch[i]    = 64;
    }

    sf.depthFormat   = GCM_SURFACE_ZETA_Z24S8;
    sf.depthLocation = GCM_LOCATION_RSX;
    sf.depthOffset   = g_depth_offset;
    sf.depthPitch    = g_width * 4;

    sf.type      = GCM_SURFACE_TYPE_LINEAR;
    sf.antiAlias = GCM_SURFACE_CENTER_1;

    sf.width  = g_width;
    sf.height = g_height;
    sf.x      = 0;
    sf.y      = 0;

    rsxSetSurface(g_ctx, &sf);
}

static int rsx_bringup(void)
{
    videoState state;
    videoResolution res;
    videoConfiguration vconfig;
    s32 ret;
    int i;

    g_host_addr = memalign(1024 * 1024, RSX_HOST_SIZE);
    if (!g_host_addr) {
        printf("[sample] host memalign failed\n");
        return 0;
    }

    ret = rsxInit(&g_ctx, RSX_CB_SIZE, RSX_HOST_SIZE, g_host_addr);
    printf("[sample] rsxInit ret=%d ctx=%p (cb %u KiB, io %u MiB)\n",
           (int)ret, (void *)g_ctx, RSX_CB_SIZE / 1024, RSX_HOST_SIZE / (1024 * 1024));
    if (ret != 0 || !g_ctx)
        return 0;

    if (videoGetResolutionAvailability(VIDEO_PRIMARY, VIDEO_RESOLUTION_720,
                                       VIDEO_ASPECT_16_9, 0)) {
        if (videoGetResolution(VIDEO_RESOLUTION_720, &res) != 0) {
            printf("[sample] videoGetResolution failed\n");
            return 0;
        }
    } else if (videoGetState(0, 0, &state) == 0 &&
               videoGetResolution(state.displayMode.resolution, &res) == 0) {
        printf("[sample] 720p unavailable, using TV mode\n");
    } else {
        printf("[sample] no usable video mode\n");
        return 0;
    }

    g_width  = res.width;
    g_height = res.height;
    printf("[sample] display %ux%u\n", g_width, g_height);

    memset(&vconfig, 0, sizeof(vconfig));
    vconfig.resolution = VIDEO_RESOLUTION_720;
    vconfig.format     = VIDEO_BUFFER_FORMAT_XRGB;
    vconfig.pitch      = g_width * 4;
    vconfig.aspect     = VIDEO_ASPECT_16_9;
    ret = videoConfigure(0, &vconfig, NULL, 0);
    printf("[sample] videoConfigure ret=%d pitch=%u\n", (int)ret, (unsigned)vconfig.pitch);

    g_color_pitch = g_width * 4;

    for (i = 0; i < FB_COUNT; i++) {
        g_color_buffer[i] = rsxMemalign(64, g_color_pitch * g_height);
        if (!g_color_buffer[i]) {
            printf("[sample] rsxMemalign color[%d] failed\n", i);
            return 0;
        }
        rsxAddressToOffset(g_color_buffer[i], &g_color_offset[i]);
        ret = gcmSetDisplayBuffer(i, g_color_offset[i], g_color_pitch, g_width, g_height);
        if (ret != 0)
            printf("[sample] gcmSetDisplayBuffer[%d] ret=%d\n", i, (int)ret);
    }

    g_depth_buffer = rsxMemalign(64, g_width * g_height * 4);
    if (!g_depth_buffer) {
        printf("[sample] rsxMemalign depth failed\n");
        return 0;
    }
    rsxAddressToOffset(g_depth_buffer, &g_depth_offset);

    gcmSetFlipMode(GCM_FLIP_VSYNC);
    gcmSetFlipHandler(flip_handler);

    g_cur_fb = 0;
    printf("[sample] RSX ready: %ux%u, %d framebuffers\n", g_width, g_height, FB_COUNT);
    return 1;
}

/* ---------------------------------------------------------------- */
/* procedural 64x64 checker texture (RGBA8, big-endian-safe packing)  */
/* ---------------------------------------------------------------- */

static void make_checker(unsigned char *px, int size)
{
    int x, y;

    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            int on = ((x / 8) ^ (y / 8)) & 1;
            unsigned char *p = px + (y * size + x) * 4;

            p[0] = on ? 0xff : 0x20;   /* R */
            p[1] = on ? 0x40 : 0x20;   /* G */
            p[2] = on ? 0x20 : 0x60;   /* B */
            p[3] = 0xff;               /* A */
        }
    }
}

/* ---------------------------------------------------------------- */
/* frame                                                            */
/* ---------------------------------------------------------------- */

static void begin_frame(void)
{
    wait_for_free_buffer();
    set_render_target(g_cur_fb);
    ps3gl_begin_frame();
}

static void draw_frame(GLuint checker)
{
    static float spin;

    glViewport(0, 0, g_width, g_height);

    glClearColor(0.05f, 0.07f, 0.12f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    /* smooth-shaded RGB triangle */
    glDisable(GL_TEXTURE_2D);
    glBegin(GL_TRIANGLES);
        glColor3f(1.0f, 0.0f, 0.0f);  glVertex3f(-0.7f, -0.6f, 0.0f);
        glColor3f(0.0f, 1.0f, 0.0f);  glVertex3f( 0.7f, -0.6f, 0.0f);
        glColor3f(0.0f, 0.0f, 1.0f);  glVertex3f( 0.0f,  0.7f, 0.0f);
    glEnd();

    /* textured quad, slowly spinning about Z to prove matrix + texture path */
    glPushMatrix();
    glRotatef(spin, 0.0f, 0.0f, 1.0f);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, checker);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex3f(-0.35f, -0.35f, 0.0f);
        glTexCoord2f(1.0f, 0.0f); glVertex3f( 0.35f, -0.35f, 0.0f);
        glTexCoord2f(1.0f, 1.0f); glVertex3f( 0.35f,  0.35f, 0.0f);
        glTexCoord2f(0.0f, 1.0f); glVertex3f(-0.35f,  0.35f, 0.0f);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glPopMatrix();

    spin += 1.5f;
    if (spin > 360.0f)
        spin -= 360.0f;
}

int main(int argc, char **argv)
{
    GLuint tex = 0;
    unsigned char checker[64 * 64 * 4];
    int frames = 0;

    (void)argc;
    (void)argv;

    printf("=== AC-PS3 ps3gl sample ===\n");

    sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, sysutil_cb, NULL);

    if (!rsx_bringup()) {
        printf("[sample] RSX bring-up failed\n");
        sysProcessExit(1);
        return 1;
    }

    if (!ps3gl_init(g_ctx, g_width, g_height)) {
        printf("[sample] ps3gl_init failed\n");
        sysProcessExit(1);
        return 1;
    }
    printf("[sample] ps3gl_init ok (%s)\n", glGetString(GL_VERSION));

    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    make_checker(checker, 64);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, checker);
    printf("[sample] texture uploaded (name=%u)\n", (unsigned)tex);

    begin_frame();

    while (!g_exit && frames < MAX_FRAMES) {
        draw_frame(tex);
        ps3gl_end_frame();

        gcmSetWaitFlip(g_ctx);
        gcmSetFlip(g_ctx, g_cur_fb);
        rsxFlushBuffer(g_ctx);

        g_flip_queued++;
        g_cur_fb = (g_cur_fb + 1) % FB_COUNT;

        frames++;
        if ((frames % 60) == 0)
            printf("[sample] %d frames, GL error=0x%x\n", frames, (unsigned)glGetError());

        sysUtilCheckCallback();
        begin_frame();
    }

    printf("[sample] done after %d frames (g_exit=%d)\n", frames, g_exit);

    ps3gl_shutdown();
    sysProcessExit(0);
    return 0;
}
