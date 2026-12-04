/*
 * ps3shot.h -- in-guest frame dump: RSX colour buffer -> PNG file.
 *
 * RPCS3 `--no-gui` has no window, so there is nothing for the emulator's own
 * screenshot key to grab and the harness cannot ask it for one
 * (docs/rpcs3-testing.md, "Screenshot of a frame: still not possible
 * headless").  The client therefore dumps the frame itself, from inside the
 * guest, straight out of the RSX colour buffer it just drew into:
 *
 *   ps3shot_capture("screenshots/ps3shot_1.png")
 *     -> PS3_RSX_GetColorBuffer(&pitch,&w,&h)   (src/ps3video.c, the same
 *        accessor ps3gl's glReadPixels()/glCopyTexSubImage2D() use)
 *     -> A8R8G8B8 -> RGB24 (rows top to bottom, alpha dropped)
 *     -> minimal PNG encoder on top of zlib (portlibs zlib, -lz)
 *     -> cellFs/sysFs write under the AC install root (acps3_resolve_path)
 *
 * Why not libpng: the tree already links zlib for AC's own gzip/crc32 use and
 * a PNG of a 720p frame is 4 header chunks around one zlib stream.  A local
 * encoder keeps the byte layout verifiable on the host (tools/tests/shot_test)
 * instead of trusting a library we cannot run on a PS3 here.
 *
 * Host builds: compiled with -DPS3SHOT_HOST_NULL the console readback and the
 * cellFs write are replaced by a caller-supplied A8R8G8B8 buffer
 * (ps3shot_set_source) and plain stdio, so the encoder and the whole pipeline
 * are exercised byte-for-byte off-console -- that is what
 * tools/tests/shot_test.c does.
 *
 * Wiring (wave 5, not in this file): the AC command `/ps3shot` and the
 * ACPS3_SHOT_FRAMES=N boot trigger both end up calling ps3shot_capture_numbered()
 * once per frame after the first map load.  See docs/renderer-integration.md,
 * "Frame dump / screenshots (wave 4)".
 */

#ifndef PS3SHOT_H
#define PS3SHOT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Result codes.  0 is success; every failure has its own value so the caller
 * can log why a capture produced no file.  All negative. */
#define PS3SHOT_OK           0
#define PS3SHOT_EARG       (-1)  /* NULL path/pixels, or width/height 0 or too big */
#define PS3SHOT_ENOSRC     (-2)  /* no colour buffer: video layer down, before the
                                    first present, or host-null with no source */
#define PS3SHOT_ECOMP      (-3)  /* zlib compress2() did not return Z_OK */
#define PS3SHOT_ENOMEM     (-4)  /* malloc() failed while building the image */
#define PS3SHOT_ENOSPC     (-5)  /* PNG does not fit the caller's buffer */
#define PS3SHOT_EIO        (-6)  /* open/write/close failed (cellFs or stdio) */
#define PS3SHOT_EBADSRC    (-7)  /* injected source unusable: pitch < width*4 */

/* Longest path this module builds (same budget as ACPS3_MAXPATH). */
#define PS3SHOT_MAXPATH      384

/* Where capture_numbered() puts frames when the caller passes NULL/"".
 * Relative to the AC install root, so on the console it lands in
 * /dev_hdd0/game/<title-id>/USRDIR/screenshots/. */
#define PS3SHOT_DEFAULT_DIR  "screenshots"

/* Largest dimension a single frame may have.  1080p is 1920x1080; the cap is
 * only there so a bogus readback header cannot make us allocate absurdly. */
#define PS3SHOT_MAX_DIM     4096

/* zlib level for IDAT.  6 is zlib's default; a frame compresses to roughly a
 * fifth of its raw size at 6 and the dump is not on the frame's critical path
 * (it runs once, on the trigger frame).  Override per build if needed. */
#ifndef PS3SHOT_ZLEVEL
#define PS3SHOT_ZLEVEL      6
#endif

/* Human readable form of the result codes above ("ok", "no colour buffer"...).
 * Never NULL. */
const char *ps3shot_strerror(int err);

/* ------------------------------------------------------------------------- */
/* the whole pipeline                                                        */
/* ------------------------------------------------------------------------- */

/* Capture the current frame to `path` (PNG).  `path` is an engine path: on the
 * console it goes through acps3_resolve_path(), so "screenshots/a.png" becomes
 * <install root>/screenshots/a.png and an absolute "/dev_hdd0/..." path is
 * used as is.  Missing parent directories are created (one level, which is all
 * the numbered helper needs).  On the host this is a plain stdio write to the
 * path as given.
 * Returns PS3SHOT_OK, or one of the negative codes; nothing is written on
 * failure. */
int ps3shot_capture(const char *path);

/* ps3shot_capture("%s/ps3shot_%u.png") with the directory built for you;
 * `dir` == NULL or "" means PS3SHOT_DEFAULT_DIR.  This is the entry point the
 * frame dump loop in wave 5 calls N times. */
int ps3shot_capture_numbered(const char *dir, unsigned index);

/* ------------------------------------------------------------------------- */
/* the pieces (used by the pipeline above and by tools/tests/shot_test.c)     */
/* ------------------------------------------------------------------------- */

/* Worst-case PNG size for a width x height RGB frame, or 0 for an invalid
 * size.  ps3shot_rgb_to_png() never writes more than this, and returns
 * PS3SHOT_ENOSPC when handed a smaller buffer. */
size_t ps3shot_png_bound(uint32_t width, uint32_t height);

/* A8R8G8B8 (X8R8G8B8, what the RSX scans out) -> tightly packed RGB24, row 0
 * at the top, alpha dropped.  The source row pitch is in bytes and must be at
 * least width*4; `rgb` must hold width*height*3 bytes.  This is the conversion
 * ps3gl_glapi.c:glReadPixels() applies, minus its GL Y flip (a PNG row 0 is
 * the top row, like the RSX buffer). */
int ps3shot_argb_to_rgb(uint8_t *rgb, const void *argb, uint32_t argb_pitch,
                        uint32_t width, uint32_t height);

/* Encode tightly packed RGB24 as an 8-bit truecolour PNG into `dst` (capacity
 * `dstcap`).  Returns the number of bytes written, or a negative code.
 * The stream is: signature, IHDR (bit depth 8, colour type 2, no interlace),
 * one IDAT holding a single zlib stream of scanlines that are each prefixed
 * with filter byte 0, IEND; every chunk CRC is crc32() over type+data. */
int ps3shot_rgb_to_png(uint8_t *dst, size_t dstcap, const uint8_t *rgb,
                       uint32_t width, uint32_t height);

/* ------------------------------------------------------------------------- */
/* frame source                                                              */
/* ------------------------------------------------------------------------- */

/* Use a caller-supplied A8R8G8B8 surface instead of the live RSX buffer for
 * the next (and following) captures.  Needed on the host-null build, and
 * useful on the console to dump a buffer that was already read back (e.g. a
 * frame AC grabbed itself).  `argb` may be NULL to clear, which is the same as
 * ps3shot_clear_source().  The buffer must stay valid until the last capture.
 * Note: on the console the pointer is cached, not copied -- hand over memory
 * that is not recycled. */
int ps3shot_set_source(const void *argb, uint32_t pitch, uint32_t width,
                       uint32_t height);

/* Drop the injected source and go back to PS3_RSX_GetColorBuffer(). */
void ps3shot_clear_source(void);

/* 1 when an injected source is in use, 0 when the live buffer is. */
int ps3shot_has_source(void);

#ifdef __cplusplus
}
#endif

#endif /* PS3SHOT_H */
