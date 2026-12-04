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

/* Display buffers.  Two is the minimum for double buffering and what the
 * reference ports use: while the RSX scans out buffer N, the PPE draws N+1. */
#define PS3VIDEO_FB_COUNT 2

/* Result of ps3video_init(): 1 = RSX up (or already up), 0 = failure. */
int  ps3video_init(uint32_t req_w, uint32_t req_h);
void ps3video_shutdown(void);
int  ps3video_is_ready(void);

/* GCM context ps3gl_init() needs.  NULL when the video layer is down. */
void *ps3video_context(void);

/* Surface description (the real one after mode selection, not the request). */
uint32_t ps3video_width(void);
uint32_t ps3video_height(void);
uint32_t ps3video_pitch(void);       /* bytes per row of the colour buffer */
const char *ps3video_mode_name(void);/* "720p" / "1080" / "480" / "tv" */

/* Per-frame bracketing.  Both call into ps3gl: the intended order is
 * ps3video_frame_begin(), draw, ps3video_present(). */
void ps3video_frame_begin(void);
void ps3video_present(void);

/* Flip pacing statistics (frames waiting on the previous flip). */
uint32_t ps3video_flip_wait_count(void);
uint32_t ps3video_flip_wait_us(void);
uint32_t ps3video_flip_count(void);

/* Session events: the sysutil callback sets a flag, checked here. */
int  ps3video_exit_requested(void);
void ps3video_check_callback(void);

/* Front buffer accessor -- the contract ps3gl_glapi.c expects.  Returns the
 * A8R8G8B8 surface currently being drawn (or the last presented one when
 * called between frames), row 0 at the top, or NULL on a host build. */
void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height);

#ifdef __cplusplus
}
#endif

#endif /* PS3VIDEO_H */
