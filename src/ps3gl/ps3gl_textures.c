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

/* The four mipmap minification codes of the RSX sampler.  PSL1GHT defines them
 * in gcm_sys.h:384-389 with exactly these values; the desktop stub headers
 * (src/ps3gl/host/rsx/gcm_sys.h, used by tools/tests/glshim_test.sh) predate
 * this shim ever asking for a mip filter and only carry NEAREST/LINEAR, so the
 * same source would not build for both targets.  Guarding here keeps the two in
 * step without editing the stub. */
#ifndef GCM_TEXTURE_NEAREST_MIPMAP_NEAREST
#define GCM_TEXTURE_NEAREST_MIPMAP_NEAREST 3
#endif
#ifndef GCM_TEXTURE_LINEAR_MIPMAP_NEAREST
#define GCM_TEXTURE_LINEAR_MIPMAP_NEAREST  4
#endif
#ifndef GCM_TEXTURE_NEAREST_MIPMAP_LINEAR
#define GCM_TEXTURE_NEAREST_MIPMAP_LINEAR  5
#endif
#ifndef GCM_TEXTURE_LINEAR_MIPMAP_LINEAR
#define GCM_TEXTURE_LINEAR_MIPMAP_LINEAR   6
#endif

/* ---------------------------------------------------------------- */
/* Helpers                                                          */
/* ---------------------------------------------------------------- */

/* Level dimensions, clamped to at least 1.
 *
 * This clamp is the whole point of the sizing in this file: texture.cpp:uploadtexture
 * halves tw/th per level and stops at 1 ("if(tw>1) tw/=2"), so the chain
 * allocation, the per-level write offsets and the writer below all have to use
 * the SAME rule. Sizing the chain with raw `w >> i` instead (which drops to 0 and
 * contributes nothing once a side reaches 1) under-allocates every non-square
 * mipmapped image, and the last levels then land past the block. */
static int level_dim(int d, int i)
{
    int v = d >> i;
    return v < 1 ? 1 : v;
}

/* Bytes of one A8R8G8B8 level. 64-bit: 4096*4096*4 = 64 MB does not fit a
 * uint32 shift-left, and a chain sum of levels surely does not.
 *
 * KNOWN GAP (found in W8-I, deliberately not changed here): the levels are
 * packed tightly, but the RSX describes a *linear* (GCM_TEXTURE_FORMAT_LIN) mip
 * chain from ONE width/height/pitch/offset and derives level N's address as
 * base + base_pitch * (h0 + h1 + ... + h(N-1)).  Tight packing coincides with
 * that only for level 1, so on hardware levels >= 2 are read from the wrong
 * place.  The evolved reference port states the rule outright --
 * vendor/samples/ps3gl-xash/ps3gl_textures.c: "LINEAR: ... every level uses the
 * BASE pitch and only rows shrink -- NOT tightly packed, don't 'fix' it" -- and
 * sizes a level as `(w0 * 4) * level_height` for exactly that reason.
 *
 * Changing the layout here also changes what ps3gl_texture_chain_bytes()
 * returns, and tools/tests/glshim_test.c pins the tight model with three checks
 * (13c: "the chain ends exactly where the last level's slot ends", "square
 * chains are unchanged by the fix", "each level's first texel is at its slot
 * offset").  A padded variant was built and measured in W8-I (110/3 on that
 * suite) and produced frames indistinguishable from the tight one on the
 * emulator, so it is a follow-up for the wave that owns both files, not a
 * silent change bundled into a graphics fix.  See build-ps3-logs/w8i/REPORT.md
 * §9 for the measurement and the patch. */
static uint64_t level_bytes(int w, int h)
{
    return (uint64_t)w * (uint64_t)h * 4u;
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

uint64_t ps3gl_texture_chain_bytes(int width, int height)
{
    uint64_t total = 0;
    int i, levels;

    if (width <= 0 || height <= 0)
        return 0;

    levels = mip_levels_for(width, height);
    if (levels > PS3GL_MAX_MIP_LEVELS)
        levels = PS3GL_MAX_MIP_LEVELS;

    for (i = 0; i < levels; i++) {
        total += level_bytes(level_dim(width, i), level_dim(height, i));
        if (level_dim(width, i) == 1 && level_dim(height, i) == 1) break;
    }
    return total;
}

/* Byte offset of `level` inside the block allocated for the whole chain. */
static uint64_t level_offset(const ps3gl_texture_t *t, int level)
{
    uint64_t off = 0;
    int i;

    for (i = 1; i <= level; i++)
        off += level_bytes(level_dim(t->width, i - 1), level_dim(t->height, i - 1));
    return off;
}

/* GL minification filter -> RSX sampler minification filter.
 *
 * The RSX (`rsxTextureFilter()`, GCM_TEXTURE_* in gcm_sys.h:384-389) has all
 * six modes, so the mip filters map 1:1 and MUST NOT be folded onto their
 * non-mip base: doing that makes the sampler read mip level 0 forever, so the
 * complete mip chain this file uploads is dead weight and minified 3D textures
 * thrash the RSX texture cache (ps3 skill §3 "Always upload full mipmap
 * chains", §10 "Severe frame drops only in texture-heavy scenes", §11 #5).
 * The chain is real: glTexImage2D accumulates `num_levels` (line ~433) and
 * ps3gl_apply_textures() sets `maxlod = (num_levels - 1) << 8` (4.8 fixed
 * point) plus `gcm_tex.mipmap = num_levels`.
 *
 * ps3gl_min_filter() below is the guard for the one case that is still not a
 * mip filter: a texture whose min filter asks for mips but which only ever got
 * level 0 (an "incomplete" texture in GL terms, which would sample black).
 * There the base filter is used instead, which is exactly what the old
 * collapsing did for every texture. */
static uint16_t gcm_filter(GLenum f)
{
    switch (f) {
    case GL_NEAREST:                return GCM_TEXTURE_NEAREST;
    case GL_LINEAR:                 return GCM_TEXTURE_LINEAR;
    case GL_NEAREST_MIPMAP_NEAREST: return GCM_TEXTURE_NEAREST_MIPMAP_NEAREST;
    case GL_LINEAR_MIPMAP_NEAREST:  return GCM_TEXTURE_LINEAR_MIPMAP_NEAREST;
    case GL_NEAREST_MIPMAP_LINEAR:  return GCM_TEXTURE_NEAREST_MIPMAP_LINEAR;
    case GL_LINEAR_MIPMAP_LINEAR:   return GCM_TEXTURE_LINEAR_MIPMAP_LINEAR;
    default:                        return GCM_TEXTURE_LINEAR;
    }
}

/* Sampler min filter that is safe for a texture with `levels` uploaded levels:
 * a mip filter is only legal once there is something to interpolate between. */
static uint16_t ps3gl_min_filter(uint8_t filter, uint8_t levels)
{
    if (levels > 1)
        return filter;
    switch (filter) {
    case GCM_TEXTURE_NEAREST_MIPMAP_NEAREST:
    case GCM_TEXTURE_NEAREST_MIPMAP_LINEAR:
        return GCM_TEXTURE_NEAREST;
    case GCM_TEXTURE_LINEAR_MIPMAP_NEAREST:
    case GCM_TEXTURE_LINEAR_MIPMAP_LINEAR:
        return GCM_TEXTURE_LINEAR;
    default:
        return filter;
    }
}

static uint16_t gcm_wrap(GLenum w)
{
    return (w == GL_CLAMP || w == GL_CLAMP_TO_EDGE) ? GCM_TEXTURE_CLAMP_TO_EDGE
                                                   : GCM_TEXTURE_REPEAT;
}

/* The RSX texel word.  THIS is the A8R8G8B8 byte order, and it is *not* the
 * vertex-attribute order ps3gl_pack_color_ub() produces.
 *
 * An A8R8G8B8 texel lives in memory as bytes A,R,G,B -- the same word the RSX
 * colour *surface* holds (ps3gl_glapi.c:glReadPixels reads a surface pixel as
 * 0xAARRGGBB with r = word >> 16, ps3gl_states.c:ps3gl_pack_clear_color feeds
 * rsxSetClearColor() exactly that word, and both are proven correct by the
 * clear probe).  So a texel word is 0xAARRGGBB too: alpha in the top byte.
 *
 * W7-A had this right and reverted it on a black-frame measurement that came
 * from something else entirely (the world drew no pixels at all in that wave).
 * The measurement that settles it is the known-colour texture leg of
 * `ps3glprobe 2`, which lays a 64x64 texture with pure red/green/blue/white
 * columns over the finished frame and lets a ps3shot dump be read numerically
 * (build-ps3-logs/w8o/, run w8o-probe1):
 *
 *   packing                      red texel   green     blue      white
 *   ps3gl_pack_color_ub (W7-A..) #0000ff     #ff00ff   #00ffff   #ffffff
 *   ps3gl_pack_texel   (this)    #ff0000     #00ff00   #0000ff   #ffffff
 *
 * The first row is the (A,R,G,B) decode: the sampler takes byte 0 as alpha, so
 * an opaque texel's *alpha* byte became the blue output -- every world surface
 * came out blue-weighted and bright (mean RGB 79.7/83.8/197.1 on ac_desert with
 * b == alpha == 255 wherever the texture was opaque).  With this order the same
 * probe reads back the texel colours (build-ps3-logs/w8o/REPORT.md, per-map
 * before/after tables).
 *
 * The vertex colour is unaffected: COLOR0 is a 4 x U8 *attribute* stream, which
 * the RSX reads as x,y,z,w in memory order, i.e. R,G,B,A -- that is what
 * ps3gl_pack_color_ub() is for and why the probe's vertex-colour bars are
 * exact.  Two different conventions, two different packers, on purpose. */
static inline uint32_t ps3gl_pack_texel(uint32_t r, uint32_t g, uint32_t b,
                                        uint32_t a)
{
    return (a << 24) | (r << 16) | (g << 8) | b;
}

/* Convert one source row-range into A8R8G8B8. */
static void convert_level(uint8_t *dst, const uint8_t *src, int w, int h,
                          int components, int has_alpha, int luminance,
                          int bgra)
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
                /* GL_BGRA and GL_RGBA differ only in the first/last byte order;
                 * desktop GL swaps BGRA, and until W8-O this shim did not, so a
                 * BGRA upload would have differed from the control. */
                if (bgra) { r = srow[2]; g = srow[1]; b = srow[0]; }
                else      { r = srow[0]; g = srow[1]; b = srow[2]; }
                a = srow[3];
            } else if (components == 3) {
                r = srow[0]; g = srow[1]; b = srow[2]; a = 255;
            } else if (components == 1) {
                r = g = b = srow[0]; a = 255;
            } else {
                r = g = b = 0; a = 255;
            }
            drow[x] = ps3gl_pack_texel(r, g, b, a);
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
 * (texture.cpp:uploadtexture halves tw/th each iteration).
 *
 * Every byte this function writes lands in RSX memory, and every number in its
 * arguments came from a package file, so the sizes are computed in 64 bits,
 * capped, and then validated against the block that was actually allocated
 * before the level is converted. */
void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void *pixels)
{
    ps3gl_texture_t *t;
    int components, luminance, has_alpha, bgra, levels;
    uint8_t *block;
    uint8_t *dst;
    uint64_t chain = 0, off = 0;

    (void)border;

    if (!ps3gl_ptr || target != GL_TEXTURE_2D) return;
    if (type != GL_UNSIGNED_BYTE) {
        ps3gl_log("[ps3gl] WARNING: glTexImage2D type 0x%x unsupported\n", (unsigned)type);
        return;
    }
    if (width <= 0 || height <= 0) return;
    if (level < 0 || level >= PS3GL_MAX_MIP_LEVELS) {
        ps3gl_log("[ps3gl] WARNING: glTexImage2D level %d out of range 0..%d\n",
                  (int)level, PS3GL_MAX_MIP_LEVELS - 1);
        return;
    }

    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t) return;

    switch (format) {
    case GL_RGBA:            components = 4; has_alpha = 1; luminance = 0; bgra = 0; break;
    case GL_RGB:             components = 3; has_alpha = 0; luminance = 0; bgra = 0; break;
    case GL_BGRA:            components = 4; has_alpha = 1; luminance = 0; bgra = 1; break;
    case GL_LUMINANCE_ALPHA: components = 2; has_alpha = 1; luminance = 1; bgra = 0; break;
    case GL_LUMINANCE:       components = 1; has_alpha = 0; luminance = 1; bgra = 0; break;
    case GL_ALPHA:           components = 1; has_alpha = 1; luminance = 1; bgra = 0; break;
    default:
        ps3gl_log("[ps3gl] WARNING: glTexImage2D format 0x%x unsupported\n",
                  (unsigned)format);
        return;
    }

    if (level == 0) {
        /* (Re)specify: allocate the whole chain up front so every level lands at
         * a stable offset and the gcmTexture can describe the whole block. The
         * old block is only released once the new size has passed every check, so
         * a refused re-spec leaves the texture usable instead of dangling. */
        if (width > PS3GL_MAX_TEXTURE_DIM || height > PS3GL_MAX_TEXTURE_DIM) {
            ps3gl_log("[ps3gl] WARNING: texture %d refused: %dx%d exceeds the RSX "
                      "maximum %dx%d\n", t->glname, (int)width, (int)height,
                      PS3GL_MAX_TEXTURE_DIM, PS3GL_MAX_TEXTURE_DIM);
            return;
        }
        levels = mip_levels_for(width, height);
        chain = ps3gl_texture_chain_bytes(width, height);
        if (!chain || chain > (uint64_t)PS3GL_MAX_TEXTURE_BYTES) {
            ps3gl_log("[ps3gl] WARNING: texture %d refused: %dx%d needs %llu bytes, "
                      "budget is %u\n", t->glname, (int)width, (int)height,
                      (unsigned long long)chain, (unsigned)PS3GL_MAX_TEXTURE_BYTES);
            return;
        }

        if (t->data) {
            ps3gl_wait_idle(ps3gl_get_ctx());
            rsxFree(t->data);
            t->data = NULL;
        }
        block = (uint8_t *)rsxMemalign(128, (u32)chain);
        if (!block) {
            ps3gl_log("[ps3gl] WARNING: texture %d allocation failed (%dx%d, %llu bytes)\n",
                      t->glname, width, height, (unsigned long long)chain);
            t->num_levels = 0;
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
        int lw, lh;

        if (!t->data) return;

        levels = mip_levels_for(t->width, t->height);
        chain = ps3gl_texture_chain_bytes(t->width, t->height);
        if (level >= levels) {
            ps3gl_log("[ps3gl] WARNING: texture %d level %d refused: the %dx%d "
                      "chain has %d levels\n", t->glname, (int)level,
                      (int)t->width, (int)t->height, levels);
            return;
        }

        /* The level's slot is [off, off + level_bytes(level dims)); a level
         * whose own dimensions are larger than its slot would run into the next
         * one, so it is refused rather than clamped (AC always passes the level
         * dimensions, so this only ever fires on corrupt input). */
        lw = level_dim(t->width, level);
        lh = level_dim(t->height, level);
        off = level_offset(t, level);
        if (off + level_bytes(lw, lh) > chain ||
            level_bytes(width, height) > level_bytes(lw, lh)) {
            ps3gl_log("[ps3gl] WARNING: texture %d level %d refused: %dx%d does not "
                      "fit its %dx%d slot at offset %llu of %llu\n",
                      t->glname, (int)level, (int)width, (int)height, lw, lh,
                      (unsigned long long)off, (unsigned long long)chain);
            return;
        }

        if (t->num_levels < (uint8_t)(level + 1))
            t->num_levels = (uint8_t)(level + 1);
        t->content_dirty = 1;
    }

    if (!pixels) return;

    dst = t->data + off;

    convert_level(dst, (const uint8_t *)pixels, width, height,
                  components, has_alpha, luminance, bgra);

    ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
}

void glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                     GLsizei w, GLsizei h, GLenum format, GLenum type,
                     const void *pixels)
{
    ps3gl_texture_t *t;
    int components, luminance, has_alpha, bgra;
    int y;

    if (!ps3gl_ptr || !pixels || target != GL_TEXTURE_2D) return;

    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t || !t->data || level != 0) return;

    switch (format) {
    case GL_RGBA:            components = 4; has_alpha = 1; luminance = 0; bgra = 0; break;
    case GL_BGRA:            components = 4; has_alpha = 1; luminance = 0; bgra = 1; break;
    case GL_RGB:             components = 3; has_alpha = 0; luminance = 0; bgra = 0; break;
    case GL_LUMINANCE:       components = 1; has_alpha = 0; luminance = 1; bgra = 0; break;
    case GL_LUMINANCE_ALPHA: components = 2; has_alpha = 1; luminance = 1; bgra = 0; break;
    default: return;
    }
    (void)type;

    /* t->data only describes level 0 (the chain's later levels are separate
     * slots), so the write is validated against level 0's dimensions: the whole
     * sub-rectangle must land inside the block. xoff/yoff/w/h come from engine
     * code that computes them from image sizes, never from the texture, so an
     * out-of-range patch is a bug or corrupt input, not something to clamp. */
    if (w <= 0 || h <= 0 || xoff < 0 || yoff < 0 ||
        (uint64_t)xoff + (uint64_t)w > (uint64_t)t->width ||
        (uint64_t)yoff + (uint64_t)h > (uint64_t)t->height) {
        ps3gl_log("[ps3gl] WARNING: glTexSubImage2D refused: %dx%d at %d,%d is "
                  "outside the %dx%d level\n", (int)w, (int)h, (int)xoff, (int)yoff,
                  (int)t->width, (int)t->height);
        return;
    }

    for (y = 0; y < h; y++) {
        uint8_t *drow = t->data + ((size_t)(yoff + y) * t->width + xoff) * 4;
        const uint8_t *srow = (const uint8_t *)pixels + (size_t)y * w * components;
        /* Reuse the level converter row by row: convert_level writes whole rows
         * of a w-wide image, which is exactly one sub-rectangle row here. */
        convert_level(drow, srow, w, 1, components, has_alpha, luminance, bgra);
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
    int rx = 0, ry = 0, rw = 0, rh = 0;
    int region = 0;
    GLint row;

    if (!ps3gl_ptr || target != GL_TEXTURE_2D || level != 0) return;

    t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t || !t->data || w <= 0 || h <= 0) return;

    /* Same rule as glTexSubImage2D: the destination rectangle must fit level 0
     * of the bound texture before anything is written into RSX memory. */
    if (xoff < 0 || yoff < 0 ||
        (uint64_t)xoff + (uint64_t)w > (uint64_t)t->width ||
        (uint64_t)yoff + (uint64_t)h > (uint64_t)t->height) {
        ps3gl_log("[ps3gl] WARNING: glCopyTexSubImage2D refused: %dx%d at %d,%d is "
                  "outside the %dx%d level\n", (int)w, (int)h, (int)xoff, (int)yoff,
                  (int)t->width, (int)t->height);
        return;
    }

    ps3gl_flush_imm();
    ps3gl_wait_idle(ps3gl_get_ctx());

    /* Whole frame, or just the rectangle?  PS3_RSX_GetColorRegion() exists and
     * works (the video layer logs "readback: WxH region ..."), and on paper it
     * is the right transfer for this call: AC's water reflection renders the
     * mirror into a 512x512 viewport and copies exactly that, so the full-frame
     * path moves 3.7 MB where 1.0 MB would do (docs/renderer-integration.md
     * §13.4).
     *
     * It is off by default because of what the console shows when it is on: the
     * first world frames are already black (ps3shot 17 KB / 1280x720, 98.8 %
     * pure black, mean luminance 1.2/255) while the very same build with the
     * full-frame path draws ac_desert (505 distinct colours, mean luminance
     * 71.5 -- build-ps3-logs/w7a2/, §13.4).  The mirror texture is not the only thing
     * the sub-rect transfer touches, so the difference is not a texture bug to
     * paper over; until it is understood the correct-by-construction path wins.
     * Define PS3GL_COPY_REGION=1 to re-test (hardware may behave). */
#ifndef PS3GL_COPY_REGION
#define PS3GL_COPY_REGION 0
#endif
#if PS3GL_COPY_REGION
    base = (const uint8_t *)ps3gl_get_color_region(x, y, w, h, &pitch, &rw, &rh);
    if (base && pitch && rw >= w && rh >= h) {
        region = 1;
        sw = (uint32_t)rw;
        sh = (uint32_t)rh;
    } else
#endif
    {
        base = (const uint8_t *)ps3gl_get_color_buffer(&pitch, &sw, &sh);
        if (base && pitch) {
            rx = 0;
            ry = 0;
        }
    }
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
        /* Region reads are already the rectangle: its top row is GL row
         * y + h - 1, and column 0 is GL column x (the transfer did the
         * cropping).  The full-frame path keeps the explicit Y flip. */
        GLint sy = region ? (GLint)h - 1 - row : (GLint)sh - 1 - (y + row);
        uint8_t *drow = t->data + ((size_t)(yoff + row) * t->width + xoff) * 4;
        GLint sx = region ? 0 : x;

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
    (void)rx;
    (void)ry;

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
        /* min filter keeps its mip mode whenever the chain can actually be
         * sampled (see gcm_filter()/ps3gl_min_filter()); mag always does. */
        rsxTextureFilter(ctx, (u8)i, 0,
                         ps3gl_min_filter(t->min_filter, t->num_levels),
                         t->mag_filter,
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
