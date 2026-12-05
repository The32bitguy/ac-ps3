/* ps3gl_glapi.c -- GL entry points that are pure framebuffer/readback plumbing
 * rather than pipeline state.
 *
 * AC needs two of these for real:
 *   glReadPixels   main.cpp:mapscreenshot -> the screenshot file (GL_RGB)
 *   glGetTexImage  main.cpp:mapscreenshot for the map preview texture
 * glGetTexImage lives next to the texture store (ps3gl_textures.c). Readback of
 * the RSX colour buffer goes through PS3_RSX_GetColorBuffer(), which the video
 * layer (Wave 2, src/main.cpp + vid_ps3) provides -- the same handshake the xash
 * port used for VID_ScreenShot.
 */

#include "ps3gl.h"

/* Provided by the platform video layer on PS3. On the host null build there is
 * no surface, so the weak default below answers NULL and readback is a no-op
 * with one warning. */
#ifdef PS3GL_HOST_NULL
static void *ps3gl_host_color_buffer(uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    if (pitch)  *pitch = 0;
    if (width)  *width = 0;
    if (height) *height = 0;
    return NULL;
}
static void *ps3gl_host_color_region(int x, int y, int w, int h, uint32_t *pitch,
                                     int *out_w, int *out_h)
{
    (void)x; (void)y; (void)w; (void)h;
    if (pitch) *pitch = 0;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    return NULL;
}
#define PS3_RSX_GetColorBuffer ps3gl_host_color_buffer
#define PS3_RSX_GetColorRegion ps3gl_host_color_region
#else
extern void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height);
extern void *PS3_RSX_GetColorRegion(int x, int y, int w, int h, uint32_t *dst_pitch,
                                    int *out_w, int *out_h);
#endif

/* Shared by glReadPixels (screenshots) and glCopyTexSubImage2D (water/mapshot). */
const void *ps3gl_get_color_buffer(uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    return PS3_RSX_GetColorBuffer(pitch, width, height);
}

/* One rectangle only -- what a glCopyTexSubImage2D of a scissored region needs
 * (water reflection: 256x256 of a 1280x720 frame).  See ps3video.h. */
const void *ps3gl_get_color_region(int x, int y, int w, int h, uint32_t *pitch,
                                   int *out_w, int *out_h)
{
    return PS3_RSX_GetColorRegion(x, y, w, h, pitch, out_w, out_h);
}

/* The RSX surface is A8R8G8B8 with row 0 at the top; GL returns row 0 at the
 * bottom. Y is flipped here so AC's IMAGE_FLIP_Y handling stays untouched.
 *
 * Formats: AC asks for GL_RGB (main.cpp:mapscreenshot) and GL_RED
 * (vertmodel.h:1024, genshadow()).  GL_RED is not an optimisation to skip: it is
 * how AC bakes every dynamic model shadow, so a readback that only answers
 * GL_RGB leaves shadows undefined -- and, worse, the old code returned *before*
 * waiting for the RSX, which is what made `init: models` stall for minutes
 * (R11, docs/renderer-integration.md §11.4).  Every accepted format now goes
 * through the same wait-then-read path.
 *
 * `type` must be GL_UNSIGNED_BYTE (AC's only case); row packing honours
 * GL_PACK_ALIGNMENT, which AC sets to 1 for screenshots. */
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h,
                  GLenum format, GLenum type, void *pixels)
{
    uint32_t pitch = 0, sw = 0, sh = 0;
    const uint8_t *base;
    uint8_t *dst = (uint8_t *)pixels;
    int ncomp, align, rowbytes;
    GLint row;

    if (!ps3gl_ptr || !pixels) return;
    if (w <= 0 || h <= 0) return;

    switch (format) {
    case GL_RGB:       ncomp = 3; break;
    case GL_RGBA:      ncomp = 4; break;
    case GL_RED:
    case GL_GREEN:
    case GL_BLUE:
    case GL_ALPHA:
    case GL_LUMINANCE: ncomp = 1; break;
    default:
        ps3gl_log("[ps3gl] WARNING: glReadPixels format 0x%x unsupported\n",
                  (unsigned)format);
        return;
    }
    if (type != GL_UNSIGNED_BYTE) {
        ps3gl_log("[ps3gl] WARNING: glReadPixels type 0x%x unsupported; "
                  "AC only asks for GL_UNSIGNED_BYTE\n", (unsigned)type);
        return;
    }

    align = ps3gl.pixel_pack ? (int)ps3gl.pixel_pack : 4;
    if (align != 1 && align != 2 && align != 4 && align != 8) align = 4;
    rowbytes = ((w * ncomp) + align - 1) & ~(align - 1);

    /* Everything the frame issued must have executed before the colour buffer is
     * read: the RSX writes it, the PPU reads it. */
    ps3gl_flush_imm();
    ps3gl_wait_idle(ps3gl_get_ctx());

    base = (const uint8_t *)PS3_RSX_GetColorBuffer(&pitch, &sw, &sh);
    if (!base || !pitch) {
        /* Host null build, or before the first frame: deterministic fill so a
         * screenshot path still produces a valid image buffer. */
        static int warned = 0;
        memset(pixels, 0x20, (size_t)h * (size_t)rowbytes);
        if (!warned) {
            ps3gl_log("[ps3gl] NOTE: glReadPixels has no colour buffer "
                      "(host null build or pre-first-frame); filled 0x20\n");
            warned = 1;
        }
        return;
    }

    for (row = 0; row < h; row++) {
        GLint sy = (GLint)sh - 1 - (y + row);
        uint8_t *drow = dst + (size_t)row * (size_t)rowbytes;

        if (sy < 0 || sy >= (GLint)sh) {
            memset(drow, 0, (size_t)w * (size_t)ncomp);
            continue;
        }

        {
            const uint32_t *srow = (const uint32_t *)(base + (size_t)sy * pitch);
            for (GLint col = 0; col < w; col++) {
                GLint sx = x + col;
                uint32_t argb;
                uint8_t r, g, b, a;

                if (sx < 0 || sx >= (GLint)sw) {
                    memset(drow + (size_t)col * (size_t)ncomp, 0, (size_t)ncomp);
                    continue;
                }
                argb = srow[sx];
                r = (uint8_t)(argb >> 16);
                g = (uint8_t)(argb >> 8);
                b = (uint8_t)argb;
                a = (uint8_t)(argb >> 24);

                if (ncomp == 3) {
                    drow[col * 3 + 0] = r;
                    drow[col * 3 + 1] = g;
                    drow[col * 3 + 2] = b;
                } else if (ncomp == 4) {
                    drow[col * 4 + 0] = r;
                    drow[col * 4 + 1] = g;
                    drow[col * 4 + 2] = b;
                    drow[col * 4 + 3] = a;
                } else {
                    switch (format) {
                    case GL_RED:   drow[col] = r; break;
                    case GL_GREEN: drow[col] = g; break;
                    case GL_BLUE:  drow[col] = b; break;
                    case GL_ALPHA: drow[col] = a; break;
                    default:       /* GL_LUMINANCE */
                        drow[col] = (uint8_t)(((uint32_t)r * 77u + (uint32_t)g * 151u
                                               + (uint32_t)b * 28u) >> 8);
                        break;
                    }
                }
            }
        }
    }
}
