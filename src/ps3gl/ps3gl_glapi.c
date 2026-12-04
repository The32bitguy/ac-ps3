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
#define PS3_RSX_GetColorBuffer ps3gl_host_color_buffer
#else
extern void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *width, uint32_t *height);
#endif

/* Shared by glReadPixels (screenshots) and glCopyTexSubImage2D (water/mapshot). */
const void *ps3gl_get_color_buffer(uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    return PS3_RSX_GetColorBuffer(pitch, width, height);
}

/* The RSX surface is A8R8G8B8 with row 0 at the top; GL returns row 0 at the
 * bottom. Y is flipped here so AC's IMAGE_FLIP_Y handling stays untouched. */
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h,
                  GLenum format, GLenum type, void *pixels)
{
    uint32_t pitch = 0, sw = 0, sh = 0;
    const uint8_t *base;
    uint8_t *dst = (uint8_t *)pixels;
    GLint row;

    if (!ps3gl_ptr || !pixels) return;

    if (format != GL_RGB || type != GL_UNSIGNED_BYTE) {
        ps3gl_log("[ps3gl] WARNING: glReadPixels(0x%x,0x%x) unsupported; "
                  "AC only asks for GL_RGB/GL_UNSIGNED_BYTE\n",
                  (unsigned)format, (unsigned)type);
        return;
    }

    ps3gl_flush_imm();
    ps3gl_wait_idle(ps3gl_get_ctx());

    base = (const uint8_t *)PS3_RSX_GetColorBuffer(&pitch, &sw, &sh);
    if (!base || !pitch) {
        /* Host null build, or before the first frame: deterministic fill so a
         * screenshot path still produces a valid image buffer. */
        static int warned = 0;
        memset(pixels, 0x20, (size_t)w * (size_t)h * 3);
        if (!warned) {
            ps3gl_log("[ps3gl] NOTE: glReadPixels has no colour buffer "
                      "(host null build or pre-first-frame); filled 0x20\n");
            warned = 1;
        }
        return;
    }

    for (row = 0; row < h; row++) {
        GLint sy = (GLint)sh - 1 - (y + row);
        uint8_t *drow = dst + (size_t)row * (size_t)w * 3;
        GLint col;

        if (sy < 0 || sy >= (GLint)sh) {
            memset(drow, 0, (size_t)w * 3);
            continue;
        }

        {
            const uint32_t *srow = (const uint32_t *)(base + (size_t)sy * pitch);
            for (col = 0; col < w; col++) {
                GLint sx = x + col;
                uint32_t argb;
                if (sx < 0 || sx >= (GLint)sw) {
                    drow[col * 3 + 0] = drow[col * 3 + 1] = drow[col * 3 + 2] = 0;
                    continue;
                }
                argb = srow[sx];
                drow[col * 3 + 0] = (uint8_t)(argb >> 16);   /* R */
                drow[col * 3 + 1] = (uint8_t)(argb >> 8);    /* G */
                drow[col * 3 + 2] = (uint8_t)argb;           /* B */
            }
        }
    }
}
