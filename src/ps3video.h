/*
 * ps3video.h -- RSX/GCM video layer for the AC-PS3 client.
 *
 * This is the thin layer that owns everything SDL_GL used to own on a desktop:
 * the RSX command buffer, the display buffers, the depth buffer, the TV mode
 * and the present/flip.  It sits *below* ps3gl (which implements OpenGL 1.1 on
 * top of the GCM context handed out here), exactly the way the xash3d and
 * halo-ps3 ports split vid_ps3.c (video) from ps3gl (GL).
 *
 * Wiring, in the order src/main.cpp uses it:
 *
 *   ps3video_init(w, h)        RSX bring-up, mode selection, buffers
 *   ps3gl_init(ps3video_context(), ps3video_width(), ps3video_height())
 *   for (;;) {
 *       ps3video_frame_begin()  wait for a free display buffer, bind the
 *                               surface, ps3gl_begin_frame()
 *       ... AC's gl* calls, unchanged ...
 *       ps3video_present()      ps3gl_end_frame(), setFlip, flush
 *   }
 *   ps3gl_shutdown(); ps3video_shutdown();
 *
 * ps3gl reads the framebuffer back through PS3_RSX_GetColorBuffer() (declared
 * in ps3gl.h, defined in ps3video.c), which is what makes glReadPixels
 * (screenshots / mapshot preview) and glCopyTexSubImage2D (water) work.
 *
 * Host builds: the file compiles everywhere (the console part is behind
 * #ifdef PS3, the host part answers "not available" like ps3gl's null build),
 * so a MinGW -fsyntax-only check covers it without PSL1GHT installed.
 */

#ifndef PS3VIDEO_H
#define PS3VIDEO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Display buffers.  Two is the minimum for double buffering, but with the
 * blocking "wait until the previous flip completed" protocol a two-buffer swap
 * chain snaps to 30 fps the moment one frame runs slightly over 16.7 ms.
 *
 * Three buffers plus the gcmSetFlipHandler() counter (ps3video.c:262 waits only
 * while more than FB_COUNT - 2 flips are in flight, i.e. one with three
 * buffers) is the documented fix: ps3 skill §3 "Flip protocol" / §10 "Frame
 * rate snaps from 60 to 30 on slightly heavy frames".  Cost is one more
 * 1280x720 XRGB surface in GDDR3 (3.7 MB), which the port has room for.
 * ps3video.c allocates/registers/rotates over this constant, so the count is
 * the only thing to change. */
#define PS3VIDEO_FB_COUNT 3

/* Result of ps3video_init(): 1 = RSX up (or already up), 0 = failure. */
int  ps3video_init(uint32_t req_w, uint32_t req_h);
void ps3video_shutdown(void);
int  ps3video_is_ready(void);

/* Size the RSX command FIFO.  Must run *before* the RSX context is created --
 * in this port that is SDL_Init(SDL_INIT_VIDEO) in src/main.cpp, because
 * SDL_PSL1GHT brings the RSX up and ps3video adopts its context.  gcm allocates
 * its 28 KiB default whatever size the caller asks for, so the default has to
 * be replaced first; ps3gl measures the ring it actually got and prints it
 * ("[ps3gl] command buffer: N words").
 *
 * Guarded by the getter pair ONLY in the RPCS3 mode: on the console HEN's
 * cellGcmSys answers gcmGetDefaultCommandWordSize() with 0 (measured, W8-S
 * boot log) even though the setter works, so a getter canary silently kept the
 * SDK's 7168-word ring and ~14 FIFO wraps per frame.  W8-R19 therefore requests
 * the ring UNCONDITIONALLY by default.  Two escapes: -DACPS3_FIFO_UNCONDITIONAL=0
 * at build time, or ACPS3_FIFO_CANARY=1 in the environment (both restore the
 * old guard, for RPCS3 where the setter faults before the context exists).
 * ACPS3_FIFO_WORDS=<words> overrides the size and forces the call in both modes.
 * Idempotent; returns 1 when a request was made, 0 when it was skipped or on the
 * host build.
 * See docs/renderer-integration.md §13.3. */
int ps3video_config_default_fifo(void);

/* GCM context ps3gl_init() needs.  NULL when the video layer is down. */
void *ps3video_context(void);

/* Surface description (the real one after mode selection, not the request). */
uint32_t ps3video_width(void);
uint32_t ps3video_height(void);
float    ps3video_aspect(void);   /* r94: display aspect (16:9 for the 1080-line scaled modes, else w/h) */
uint32_t ps3video_pitch(void);       /* bytes per row of the colour buffer */
const char *ps3video_mode_name(void);/* "720p" / "1080" / "480" / "tv" */

/* Per-frame bracketing.  Both call into ps3gl: the intended order is
 * ps3video_frame_begin(), draw, ps3video_present().
 *
 * W8-R28: ps3video_frame_begin() returns 1 when the frame can be presented and
 * the caller should draw it, 0 when this frame has to be dropped because no
 * colour buffer is free (the loop never blocks on the display).  A dropped
 * frame must not draw and must not call ps3video_present(). */
int  ps3video_frame_begin(void);
void ps3video_wait_flip_slot(void);   /* W10-R52: see ps3video.c */
void ps3video_gpu_ts(int idx, const char *const *names, int count);   /* r90: RSX timestamp at a pass mark */
void ps3video_gpu_poll(void);         /* R68: read the RSX frame-finish labels (cheap, never waits) */
/* R67: 1 when a colour buffer is free (what ps3video_frame_begin() tests), without taking it. */
int  ps3video_flip_slot_free(void);
/* R67: the same bounded wait (8 ms cap) as ps3video_wait_flip_slot(), calling pump() every pump_us
 * microseconds while it waits (the main loop passes the network receive). */
void ps3video_wait_flip_slot_pump(void (*pump)(void), unsigned pump_us);
void ps3video_present(void);

/* Flip pacing statistics (frames waiting on the previous flip). */
uint32_t ps3video_flip_wait_count(void);
uint32_t ps3video_flip_wait_us(void);
uint32_t ps3video_flip_count(void);
/* W8-R28: frames dropped by ps3video_frame_begin() because no colour buffer was
 * free (only ever non-zero with vsync=0).  Read by the ACPS3-WD line. */
uint32_t ps3video_frames_skipped(void);

/* W8-R25: frame pacing, present-to-present, for the current window.  min/max in
 * microseconds, `over` counts intervals > 17 ms (> one 60 Hz slot, i.e. a frame
 * the player sees held for two), `n` the samples.  Reading resets the window --
 * the ACPS3-WD line is its only consumer.  This is the "hitch in movement"
 * metric: an uneven interval moves the player in a step, whatever the average
 * fps says. */
void ps3video_pace_stats(uint32_t *min_us, uint32_t *max_us, uint32_t *over, uint32_t *n,
                         uint32_t *buckets);

/* Session events: the sysutil callback sets a flag, checked here. */
int  ps3video_exit_requested(void);
void ps3video_check_callback(void);

/* Front buffer accessor -- the contract ps3gl_glapi.c expects.  Returns the
 * A8R8G8B8 surface currently being drawn (or the last presented one when
 * called between frames), row 0 at the top, or NULL on a host build. */
void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height);

/* One rectangle of the same surface, for glCopyTexSubImage2D's callers (water
 * reflection, map-model preview, minimap).  GL window coordinates -- (x, y) is
 * the *lower* left corner -- clamped to the surface; the returned pointer is
 * the region's top row, `dst_pitch` its row pitch in bytes and `w`/`h` the
 * clamped size (rows top-down, like PS3_RSX_GetColorBuffer()).
 *
 * Why it exists: the transfer that makes RSX pixels readable by the PPU costs
 * bytes moved, and AC asks for a 256x256 corner of a 1280x720 frame.  Pulling
 * back the whole frame for that is 3 686 400 bytes instead of 262 144 -- 14x
 * more traffic plus the same full RSX idle wait (docs/renderer-integration.md
 * §13.2).  Returns NULL when the region cannot be produced (host build, no
 * colour buffer, bigger than the staging buffer): the caller then falls back
 * to PS3_RSX_GetColorBuffer(). */
void *PS3_RSX_GetColorRegion(int x, int y, int w, int h, uint32_t *dst_pitch,
                             int *out_w, int *out_h);

#ifdef __cplusplus
}
#endif

#endif /* PS3VIDEO_H */
