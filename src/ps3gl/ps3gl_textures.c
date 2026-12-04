/* ps3gl_textures.c -- GL-to-RSX: texture objects.
 *
 * AC uploads one mip level per glTexImage2D call (texture.cpp:uploadtexture
 * loops over levels), so every level is a separate write into a contiguous
 * block sized for the whole chain. Formats are converted to A8R8G8B8 on the
 * PPU: the RSX has no LUMINANCE/ALPHA texture format that matches GL's
 * sampling rules, and AC's fonts/HUD are LUMINANCE or RGBA.
 *
 * Clamp/repeat, min/mag filter and the mip chain map 1:1 onto gcmTexture, so
 * texture.cpp's parameters need no translation beyond the enum switch.
 */

#include "ps3gl.h"

#include <stdlib.h>

/* ---------------------------------------------------------------- */
/* Helpers                                                          */
/* ---------------------------------------------------------------- */

static int level_size(int w, int h)
{
    return w * h * 4;
}

static int total_size(int w, int h, int levels)
{
    int total = 0;
    int i;
    for (i = 0; i < levels; i++) {
        total += level_size(w >> i, h >> i);
        if ((w >> i) <= 1 && (h >> i) <= 1) break;
    }
    return total;
}

static int mip_levels_for(int w, int h)
{
    int levels = 1;
    while (w > 1 || h > 1) {
        w >>= 1; h >>= 1;
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        levels++;
    }
    return levels;
}

static uint16_t gcm_filter(GLenum f)
{
    switch (f) {
    case GL_NEAREST:                return GCM_TEXTURE_NEAREST;
    case GL_LINEAR:                 return GCM_TEXTURE_LINEAR;
    case GL_NEAREST_MIPMAP_NEAREST: return GCM_TEXTURE_NEAREST;
    case GL_LINEAR_MIPMAP_NEAREST:  return GCM_TEXTURE_LINEAR;
    case GL_NEAREST_MIPMAP_LINEAR:  return GCM_TEXTURE_NEAREST;
    case GL_LINEAR_MIPMAP_LINEAR:   return GCM_TEXTURE_LINEAR;
    default:                        return GCM_TEXTURE_LINEAR;
    }
}

static uint16_t gcm_wrap(GLenum w)
{
    return (w == GL_CLAMP || w == GL_CLAMP_TO_EDGE) ? GCM_TEXTURE_CLAMP_TO_EDGE
                                                   : GCM_TEXTURE_REPEAT;
}

/* Convert one source row-range into A8R8G8B8. */
static void convert_level(uint8_t *dst, const uint8_t *src, int w, int h,
                          int components, int has_alpha, int luminance)
{
    int x, y;
    for (y = 0; y < h; y++) {
        uint32_t *drow = (uint32_t *)(dst + (size_t)y * w * 4);
        const uint8_t *srow = src + (size_t)y * w * components;
        for (x = 0; x < w; x++) {
            uint8_t r, g, b, a;
            if (luminance) {
                r = g = b = srow[0];
                a = has_alpha ? srow[1] : 255;
            } else if (components == 4) {
                r = srow[0]; g = srow[1]; b = srow[2]; a = srow[3];
            } else if (components == 3) {
                r = srow[0]; g = srow[1]; b = srow[2]; a = 255;
            } else if (components == 1) {
                r = g = b = srow[0]; a = 255;
            } else {
                r = g = b = 0; a = 255;
            }
            drow[x] = ps3gl_pack_color_ub(r, g, b, a);
            srow += components;
        }
    }
}

/* ---------------------------------------------------------------- */
/* Objects                                                          */
/* ---------------------------------------------------------------- */

ps3gl_texture_t *ps3gl_texture_find(GLuint name)
{
    int i;
    if (!ps3gl_ptr || name == 0)
        return NULL;
    for (i = 0; i < PS3GL_MAX_TEXTURES; i++) {
        if (ps3gl.textures[i].glname == (int)name)
            return &ps3gl.textures[i];
    }
    return NULL;
}

ps3gl_texture_t *ps3gl_texture_alloc(GLuint name)
{
    int i;
    ps3gl_texture_t *t;

    if (!ps3gl_ptr)
        return NULL;

    t = ps3gl_texture_find(name);
    if (t)
        return t;

    for (i = 0; i < PS3GL_MAX_TEXTURES; i++) {
        if (ps3gl.textures[i].glname < 0) {
            t = &ps3gl.textures[i];
            memset(t, 0, sizeof(*t));
            t->glname = (int)name;
            t->wrap_s = GCM_TEXTURE_REPEAT;
            t->wrap_t = GCM_TEXTURE_REPEAT;
            t->min_filter = GCM_TEXTURE_LINEAR;
            t->mag_filter = GCM_TEXTURE_LINEAR;
            t->num_levels = 0;
            return t;
        }
    }
    ps3gl_log("[ps3gl] WARNING: texture table full (%d)\n", PS3GL_MAX_TEXTURES);
    return NULL;
}

/* Texel blocks cannot be freed while a queued draw may still sample them, so
 * glDeleteTextures waits for the pipeline first and calls this afterwards. */
void ps3gl_defer_texture_free(void *data)
{
    if (!data)
        return;
    rsxFree(data);
}

void ps3gl_flush_deferred_texture_frees(void)
{
    /* Texture blocks are freed eagerly in glDeleteTextures after a fence wait;
     * this hook exists so callers do not need to know that. */
}

void ps3gl_textures_init(void)
{
    int i;
    for (i = 0; i < PS3GL_MAX_TEXTURES; i++) {
        ps3gl.textures[i].glname = -1;
        ps3gl.textures[i].data = NULL;
    }
    ps3gl.tex_next_name = 1;
}

void ps3gl_textures_shutdown(void)
{
    int i;
    if (!ps3gl_ptr) return;
    for (i = 0; i < PS3GL_MAX_TEXTURES; i++) {
        if (ps3gl.textures[i].data)
            rsxFree(ps3gl.textures[i].data);
        ps3gl.textures[i].data = NULL;
        ps3gl.textures[i].glname = -1;
    }
}

/* ---------------------------------------------------------------- */
/* GL entry points                                                  */
/* ---------------------------------------------------------------- */

void glGenTextures(GLsizei n, GLuint *textures)
{
    GLsizei i;
    if (!ps3gl_ptr || !textures) return;
    for (i = 0; i < n; i++)
        textures[i] = ps3gl.tex_next_name++;
}

void glBindTexture(GLenum target, GLuint texture)
{
    ps3gl_tmu_t *tmu;
    ps3gl_texture_t *t;

    if (!ps3gl_ptr || target != GL_TEXTURE_2D) return;

    tmu = &ps3gl.tmu[ps3gl.active_tmu];
    t = (texture == 0) ? NULL : ps3gl_texture_alloc(texture);

    if (tmu->bound != t) {
        tmu->bound = t;
        tmu->dirty = 1;
    }
}

GLboolean glIsTexture(GLuint texture)
{
    return ps3gl_texture_find(texture) ? GL_TRUE : GL_FALSE;
}

void glDeleteTextures(GLsizei n, const GLuint *textures)
{
    GLsizei i;
    int k;

    if (!ps3gl_ptr || !textures) return;

    /* Sampled by queued draws: make sure the GPU is done before freeing. */
    ps3gl_wait_idle(ps3gl_get_ctx());

    for (i = 0; i < n; i++) {
        ps3gl_texture_t *t = ps3gl_texture_find(textures[i]);
        if (!t) continue;
        for (k = 0; k < PS3GL_MAX_TMUS; k++)
            if (ps3gl.tmu[k].bound == t)
                ps3gl.tmu[k].bound = NULL;
        if (t->data)
            rsxFree(t->data);
        memset(t, 0, sizeof(*t));
        t->glname = -1;
    }
}

void glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    ps3gl_texture_t *t;
    if (!ps3gl_ptr || target != GL_TEXTURE_2D) return;
    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t) return;

    switch (pname) {
    case GL_TEXTURE_WRAP_S:      t->wrap_s = (uint8_t)gcm_wrap((GLenum)param); break;
    case GL_TEXTURE_WRAP_T:      t->wrap_t = (uint8_t)gcm_wrap((GLenum)param); break;
    case GL_TEXTURE_MIN_FILTER:  t->min_filter = (uint8_t)gcm_filter((GLenum)param); break;
    case GL_TEXTURE_MAG_FILTER:  t->mag_filter = (uint8_t)gcm_filter((GLenum)param); break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT: break;   /* RSX: fixed 1x, see note below */
    default: break;
    }
    t->dirty = 1;
    ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
}

void glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    glTexParameteri(target, pname, (GLint)(param + 0.5f));
}

void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params)
{
    if (!params) return;
    glTexParameteri(target, pname, (GLint)(params[0] + 0.5f));
}

/* AC calls glTexImage2D once per mip level with the *level's* dimensions
 * (texture.cpp:uploadtexture halves tw/th each iteration). */
void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void *pixels)
{
    ps3gl_texture_t *t;
    int components, luminance, has_alpha, levels;
    uint8_t *block;
    uint8_t *dst;

    (void)border;

    if (!ps3gl_ptr || target != GL_TEXTURE_2D) return;
    if (type != GL_UNSIGNED_BYTE) {
        ps3gl_log("[ps3gl] WARNING: glTexImage2D type 0x%x unsupported\n", (unsigned)type);
        return;
    }
    if (width <= 0 || height <= 0) return;

    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t) return;

    switch (format) {
    case GL_RGBA:            components = 4; has_alpha = 1; luminance = 0; break;
    case GL_RGB:             components = 3; has_alpha = 0; luminance = 0; break;
    case GL_BGRA:            components = 4; has_alpha = 1; luminance = 0; break;
    case GL_LUMINANCE_ALPHA: components = 2; has_alpha = 1; luminance = 1; break;
    case GL_LUMINANCE:       components = 1; has_alpha = 0; luminance = 1; break;
    case GL_ALPHA:           components = 1; has_alpha = 1; luminance = 1; break;
    default:
        ps3gl_log("[ps3gl] WARNING: glTexImage2D format 0x%x unsupported\n",
                  (unsigned)format);
        return;
    }

    if (level == 0) {
        /* (Re)specify: allocate the whole chain up front so every level lands at
         * a stable offset and the gcmTexture can describe the whole block. */
        if (t->data) {
            ps3gl_wait_idle(ps3gl_get_ctx());
            rsxFree(t->data);
        }
        levels = mip_levels_for(width, height);
        block = (uint8_t *)rsxMemalign(128, (u32)total_size(width, height, levels));
        if (!block) {
            ps3gl_log("[ps3gl] WARNING: texture %d allocation failed (%dx%d)\n",
                      t->glname, width, height);
            return;
        }
        t->data = block;
        t->width = (uint16_t)width;
        t->height = (uint16_t)height;
        t->bpp = 4;
        t->num_levels = 1;
        t->has_alpha = (uint8_t)has_alpha;
        t->dirty = 1;
        t->content_dirty = 1;
        rsxAddressToOffset(t->data, &t->offset);

        t->gcm_tex.format    = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
        t->gcm_tex.mipmap    = (uint8_t)levels;
        t->gcm_tex.dimension = GCM_TEXTURE_DIMS_2D;
        t->gcm_tex.cubemap   = GCM_FALSE;
        t->gcm_tex.remap     = PS3GL_TEX_REMAP_IDENTITY;
        t->gcm_tex.width     = (u16)width;
        t->gcm_tex.height    = (u16)height;
        t->gcm_tex.depth     = 1;
        t->gcm_tex.location  = GCM_LOCATION_RSX;
        t->gcm_tex.pitch     = (u32)(width * 4);
        t->gcm_tex.offset    = t->offset;
    } else {
        if (!t->data) return;
        if (level > 8) return;
        if (t->num_levels < (uint8_t)(level + 1))
            t->num_levels = (uint8_t)(level + 1);
        t->content_dirty = 1;
    }

    if (!pixels) return;

    /* Level offset: sum of the sizes of the levels above it. */
    {
        int i;
        size_t off = 0;
        int lw = t->width, lh = t->height;
        for (i = 1; i <= level; i++) {
            off += (size_t)level_size(lw, lh);
            lw >>= 1; lh >>= 1;
            if (lw < 1) lw = 1;
            if (lh < 1) lh = 1;
        }
        dst = t->data + off;
    }

    convert_level(dst, (const uint8_t *)pixels, width, height,
                  components, has_alpha, luminance);

    ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
}

void glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                     GLsizei w, GLsizei h, GLenum format, GLenum type,
                     const void *pixels)
{
    ps3gl_texture_t *t;
    int components, luminance, has_alpha;
    int y;

    if (!ps3gl_ptr || !pixels || target != GL_TEXTURE_2D) return;

    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t || !t->data || level != 0) return;

    switch (format) {
    case GL_RGBA:            components = 4; has_alpha = 1; luminance = 0; break;
    case GL_RGB:             components = 3; has_alpha = 0; luminance = 0; break;
    case GL_LUMINANCE:       components = 1; has_alpha = 0; luminance = 1; break;
    case GL_LUMINANCE_ALPHA: components = 2; has_alpha = 1; luminance = 1; break;
    default: return;
    }
    (void)type;

    for (y = 0; y < h; y++) {
        uint8_t *drow = t->data + ((size_t)(yoff + y) * t->width + xoff) * 4;
        const uint8_t *srow = (const uint8_t *)pixels + (size_t)y * w * components;
        /* Reuse the level converter row by row: convert_level writes whole rows
         * of a w-wide image, which is exactly one sub-rectangle row here. */
        convert_level(drow, srow, w, 1, components, has_alpha, luminance);
    }

    t->content_dirty = 1;
    ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
}

/* AC's mapshot path (main.cpp:mapscreenshot) reads a texture back after
 * rendering the map preview into it. */
void glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void *pixels)
{
    ps3gl_texture_t *t;
    int x, y, w, h;
    uint8_t *dst = (uint8_t *)pixels;

    if (!ps3gl_ptr || !pixels || target != GL_TEXTURE_2D) return;
    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t || !t->data || level != 0) {
        ps3gl_log("[ps3gl] WARNING: glGetTexImage on an unbound texture\n");
        return;
    }
    if (format != GL_RGB || type != GL_UNSIGNED_BYTE) {
        ps3gl_log("[ps3gl] WARNING: glGetTexImage format 0x%x/0x%x unsupported\n",
                  (unsigned)format, (unsigned)type);
        return;
    }

    w = t->width;
    h = t->height;
    for (y = 0; y < h; y++) {
        const uint32_t *srow = (const uint32_t *)(t->data + (size_t)y * w * 4);
        uint8_t *drow = dst + (size_t)y * w * 3;
        for (x = 0; x < w; x++) {
            uint32_t argb = srow[x];
            drow[x * 3 + 0] = (uint8_t)(argb >> 16);
            drow[x * 3 + 1] = (uint8_t)(argb >> 8);
            drow[x * 3 + 2] = (uint8_t)argb;
        }
    }
}

/* AC: rendergl.cpp:765 (water reflection) and :883 (map-model preview) copy the
 * framebuffer into a texture. The RSX surface is already A8R8G8B8, so this is a
 * row copy with a Y flip; the texture's mip 0 block is the destination. */
void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                         GLint x, GLint y, GLsizei w, GLsizei h)
{
    ps3gl_texture_t *t;
    const uint8_t *base;
    uint32_t pitch = 0, sw = 0, sh = 0;
    GLint row;

    if (!ps3gl_ptr || target != GL_TEXTURE_2D || level != 0) return;

    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t || !t->data || w <= 0 || h <= 0) return;

    ps3gl_flush_imm();
    ps3gl_wait_idle(ps3gl_get_ctx());

    base = (const uint8_t *)ps3gl_get_color_buffer(&pitch, &sw, &sh);
    if (!base || !pitch) {
        static int warned = 0;
        if (!warned) {
            ps3gl_log("[ps3gl] NOTE: glCopyTexSubImage2D has no colour buffer "
                      "(host null build); left the texture untouched\n");
            warned = 1;
        }
        return;
    }

    for (row = 0; row < h; row++) {
        GLint sy = (GLint)sh - 1 - (y + row);
        uint8_t *drow = t->data + ((size_t)(yoff + row) * t->width + xoff) * 4;
        GLint sx = x;

        if (sy < 0 || sy >= (GLint)sh) {
            memset(drow, 0, (size_t)w * 4);
            continue;
        }
        if (sx < 0) {
            memset(drow, 0, (size_t)(-sx) * 4);
            drow += (size_t)(-sx) * 4;
            w += sx;   /* shrink the copy to the visible part */
            sx = 0;
        }
        if (sx + w > (GLint)sw)
            w = (GLsizei)((GLint)sw - sx);
        if (w > 0)
            memcpy(drow, base + (size_t)sy * pitch + (size_t)sx * 4, (size_t)w * 4);
    }

    t->content_dirty = 1;
    ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
}

/* ---------------------------------------------------------------- */
/* Bind to RSX                                                      */
/* ---------------------------------------------------------------- */

void ps3gl_apply_textures(void)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    int i;

    for (i = 0; i < PS3GL_MAX_TMUS; i++) {
        ps3gl_tmu_t *tmu = &ps3gl.tmu[i];
        ps3gl_texture_t *t = tmu->bound;

        if (!tmu->enabled || !t || !t->data) {
            if (tmu->dirty) {
                rsxTextureControl(ctx, (u8)i, GCM_FALSE, 0, 0, 0);
                tmu->dirty = 0;
            }
            continue;
        }

        if (!tmu->dirty && !t->dirty) continue;

        if (t->content_dirty) {
            /* Uploads write texels straight into RSX memory: order the PPE
             * stores, then invalidate the sampler cache before it reads them. */
            __sync_synchronize();
            rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);
        }

        rsxLoadTexture(ctx, (u8)i, &t->gcm_tex);
        {
            /* maxlod is 4.8 fixed point, not a level count. */
            uint16_t maxlod = (uint16_t)(((t->num_levels ? t->num_levels : 1) - 1) << 8);
            rsxTextureControl(ctx, (u8)i, GCM_TRUE, 0, maxlod, GCM_TEXTURE_MAX_ANISO_1);
        }
        rsxTextureFilter(ctx, (u8)i, 0, t->min_filter, t->mag_filter,
                         GCM_TEXTURE_CONVOLUTION_QUINCUNX);
        rsxTextureWrapMode(ctx, (u8)i, t->wrap_s, t->wrap_t,
                           GCM_TEXTURE_CLAMP_TO_EDGE,
                           GCM_TEXTURE_UNSIGNED_REMAP_NORMAL,
                           GCM_TEXTURE_ZFUNC_NEVER, 0);

        tmu->dirty = 0;
        t->dirty = 0;
        t->content_dirty = 0;
    }
}
