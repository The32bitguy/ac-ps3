/* ps3gl_textures.c -- GL-to-RSX: texture objects.
 *
 * AC uploads one mip level per glTexImage2D call (texture.cpp:uploadtexture
 * loops over levels), so every level is a separate write into a contiguous
 * block sized for the whole chain. Formats are converted to A8R8G8B8 on the
 * PPU: the RSX has no LUMINANCE/ALPHA texture format that matches GL's
 * sampling rules, and AC's fonts/HUD are LUMINANCE or RGBA.
 *
 * The chain is laid out the way a GCM_TEXTURE_FORMAT_LIN pyramid is *addressed*
 * by the RSX, not the way it packs smallest: every level keeps the level-0 row
 * pitch and only its row count shrinks (see chain_pitch()/level_slot_bytes()).
 * That is the one layout where the RSX's own level arithmetic --
 * base + pitch * (h0 + h1 + ... + h(N-1)) -- lands on bytes we wrote, so every
 * level of the chain is samplable and there is no cap on the min filter's LOD.
 *
 * Clamp/repeat, min/mag filter and the mip chain map 1:1 onto gcmTexture, so
 * texture.cpp's parameters need no translation beyond the enum switch.
 */

#include "ps3gl.h"

#include <stdlib.h>
#include <string.h>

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
 * uint32 shift-left, and a chain sum of levels surely does not. */
static uint64_t level_bytes(int w, int h)
{
    return (uint64_t)w * (uint64_t)h * 4u;
}

/* ------------------------------------------------------------------ */
/* The chain layout: base pitch, shrinking rows                        */
/* ------------------------------------------------------------------ */
/* A GCM_TEXTURE_FORMAT_LIN mip pyramid is described to the RSX by ONE
 * width/height/pitch/offset (gcmTexture; PSL1GHT gcm_sys.h, "Size of a texture
 * line in bytes"), so the hardware has to derive every level address from that
 * single pitch.  It does it by walking the *rows* of the pyramid:
 *
 *     addr(level N) = base + pitch * (h0 + h1 + ... + h(N-1))
 *
 * i.e. every level is read at the base pitch, with only its row count
 * shrinking.  Therefore level N's slot is `pitch * h_N` bytes and the chain is
 * `pitch * (h0 + h1 + ... + hL-1)`.
 *
 * Until W8-S4 this file packed the levels tightly (level N at
 * base + w0*h0*4 + w1*h1*4 + ...).  Tight packing agrees with the hardware
 * rule for level 1 only; for a square chain level 2 sits at 1.25*w0*h0*4 while
 * the RSX looks at 1.5*w0*h0*4, so levels >= 2 were read from *past* the block
 * -- whatever RSX memory happened to follow it (font atlases, other maps'
 * textures, the sky).  That is the whole of the "minified surfaces turn a flat
 * wrong colour" family: W8-S2's flat-luma-105 menu panel (fixed in W8-S3 by
 * capping the LOD range at the two levels the tight layout described, at the
 * cost of sampling levels 0-1 only) and the pale-blue bands on the minified
 * parts of world surfaces (build-ps3-logs/w8s4/REPORT.md).
 *
 * Two in-tree references state the same rule and both therefore shave a level's
 * rows down while holding the base pitch:
 *   - vendor/samples/ps3gl/ps3gl_textures.c: mip_level_offset() =
 *     sum(pitch * mip_level_dim(h0, i)), mip_total_size() = the same over all
 *     levels, convert_pixels() takes `dst_stride` = that pitch;
 *   - vendor/samples/ps3gl-xash/ps3gl_textures.c: tex_level_bytes() =
 *     (w0 * 4) * mip_level_dim(h0, level), with the comment "LINEAR: RSX
 *     describes the chain from ONE width/height/pitch/offset, every level uses
 *     the BASE pitch and only rows shrink -- NOT tightly packed, don't 'fix' it".
 *
 * Cost: a padded chain is 1.5x the tight one for a square image (2*h0 rows at
 * the base pitch instead of 4/3*h0), and every byte of it is a byte the sampler
 * can legitimately read. */

/* Row pitch shared by every level: bytes per texel row at level 0.  This is
 * what goes into gcmTexture.pitch, and it is the multiplier in the RSX's own
 * level arithmetic above -- the two MUST be the same number. */
static uint32_t chain_pitch(int width)
{
    return (uint32_t)width * 4u;
}

/* Bytes of `level`'s slot: the base pitch times that level's row count. */
static uint64_t level_slot_bytes(int width, int height, int level)
{
    return (uint64_t)chain_pitch(width) * (uint64_t)level_dim(height, level);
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
        total += level_slot_bytes(width, height, i);
        if (level_dim(width, i) == 1 && level_dim(height, i) == 1) break;
    }
    return total;
}

/* Byte offset of `level` inside the block allocated for the whole chain: the
 * base pitch times the rows of every level above it.  This is the RSX's own
 * formula, written once. */
static uint64_t level_offset(const ps3gl_texture_t *t, int level)
{
    uint64_t off = 0;
    int i;

    for (i = 0; i < level; i++)
        off += level_slot_bytes(t->width, t->height, i);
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
 * a mip filter is only legal once there is something to interpolate between.
 *
 * This is the ONLY remaining level-count guard, and it is about *uploaded*
 * levels, not about where the hardware looks: a chain whose levels 1..N never
 * arrived would let the sampler read slots that still hold another texture's
 * bytes.  It is not a substitute for the layout.  W8-S3's
 * ps3gl_samplable_levels() was: it capped the LOD range at 2 for EVERY texture
 * to hide the tight layout's broken level >= 2 addresses.  With the base-pitch
 * layout (see chain_pitch()) every level is addressable, so the cap is gone and
 * `maxlod` states the real level count again. */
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

/* Convert one source row-range into A8R8G8B8.
 *
 * `dst_pitch` is the destination row stride and is NOT always `w * 4`: every
 * level of a chain keeps the level-0 pitch, so a 128-wide level of a 256x256
 * image is written as 128 texels at 1024 bytes per row, leaving the rest of each
 * row as the padding the RSX's own level arithmetic walks over.  Level 0 (and
 * every sub-image / framebuffer copy, which only ever touch level 0) passes
 * w * 4 and is byte-for-byte what it always was. */
static void convert_level(uint8_t *dst, uint32_t dst_pitch, const uint8_t *src,
                          int w, int h, int components, int has_alpha,
                          int luminance, int bgra)
{
    int x, y;
    for (y = 0; y < h; y++) {
        uint32_t *drow = (uint32_t *)(dst + (size_t)y * dst_pitch);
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

/* W10-TEX: RSX texture accounting.  Every texel block that ps3gl allocates or
 * frees is counted here, so the log shows whether memory grows across maps
 * (the cache in texture.cpp keeps GL names for the whole session; only
 * resetgl() deletes them, and a map change does not).  Logged at each 32 MB
 * step and at every allocation failure. */
static size_t s_tex_bytes = 0;
static int s_tex_count = 0;
static size_t s_tex_next_log = 32u * 1024u * 1024u;

static void tex_account(int alloc, int width, int height)
{
    size_t b = (size_t)ps3gl_texture_chain_bytes(width, height);
    if (alloc) {
        s_tex_bytes += b;
        s_tex_count++;
        if (s_tex_bytes >= s_tex_next_log) {
            ps3gl_log("[ps3gl] TEX live=%d bytes=%uMB (step)\n", s_tex_count,
                      (unsigned)(s_tex_bytes >> 20));
            s_tex_next_log += 32u * 1024u * 1024u;
        }
    } else {
        s_tex_bytes = (s_tex_bytes >= b) ? s_tex_bytes - b : 0;
        if (s_tex_count > 0) s_tex_count--;
        while (s_tex_next_log > 32u * 1024u * 1024u &&
               s_tex_bytes + 32u * 1024u * 1024u <= s_tex_next_log)
            s_tex_next_log -= 32u * 1024u * 1024u;
    }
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

/* W10-TEX: one line per map load: live texture count and RSX MB held by ps3gl. */
static char s_fp_map[80];
static uint32_t s_fp_frames = 0;
static int s_fp_done = 1;

void ps3gl_texture_mapchange_log(const char *map)
{
    ps3gl_log("[ps3gl] TEX map=%s live=%d bytes=%uMB\n", map ? map : "?",
              s_tex_count, (unsigned)(s_tex_bytes >> 20));
    /* R62: menu thumbnails do not restart the footprint timer, only real map starts do. */
    if (map && !strstr(map, "preview") && strcmp(map, "thumb-no-glname")) {
        strncpy(s_fp_map, map, sizeof(s_fp_map) - 1);
        s_fp_map[sizeof(s_fp_map) - 1] = 0;
        s_fp_frames = 0;
        s_fp_done = 0;
    }
}

/* R62: the textures a map actually uses are loaded lazily while it renders, so the
 * count at map start is too low. This logs the count again after 900 frames (about
 * 15 s at 60 fps), once per map: the working set a full free-and-reload would keep. */
void ps3gl_texture_footprint_tick(void)
{
    if (s_fp_done) return;
    if (++s_fp_frames < 900) return;
    s_fp_done = 1;
    ps3gl_log("[ps3gl] TEX settled map=%s frames=900 live=%d bytes=%uMB\n", s_fp_map,
              s_tex_count, (unsigned)(s_tex_bytes >> 20));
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

    /* R64: a name that was never uploaded (stale, evicted, or never created) makes an
     * empty slot here and samples as black without any warning. Log the first few. */
    if (t && !t->data) {
        static unsigned r64_empty_binds = 0;
        if (++r64_empty_binds <= 64)
            ps3gl_log("[ps3gl] R64 bind of GL name %u with no data (draws black), count %u\n",
                      (unsigned)texture, r64_empty_binds);
    }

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
        if (t->data) {
            tex_account(0, t->width, t->height);
            rsxFree(t->data);
        }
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
    case GL_TEXTURE_MAX_ANISOTROPY_EXT:          /* r103: the RSX sampler's own max-aniso */
        t->aniso = (uint8_t)(param < 1 ? 1 : param > 16 ? 16 : param); break;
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

/* RSX-memory accounting for the chains this file allocates.
 *
 * The base-pitch layout costs 1.5x the tight one for a square image (2*h0 rows
 * at the base pitch against 4/3*h0), which is the one number that could turn a
 * working texture budget into allocation failures on a map with many large
 * textures.  Nothing in the engine asks how much texture memory is live, so this
 * reports it once every 64 chains: the total is a running sum of what has been
 * reserved (frees are not subtracted), i.e. an upper bound. */
static uint64_t s_chain_bytes;
static unsigned s_chain_count;

static void ps3gl_textures_note_chain(uint64_t bytes)
{
    s_chain_bytes += bytes;
    s_chain_count++;
    if ((s_chain_count % 64) == 0)
        ps3gl_log("[ps3gl] texture chains: %u reserved, %.2f MiB RSX "
                  "(base-pitch layout, frees not subtracted)\n",
                  s_chain_count, (double)s_chain_bytes / (1024.0 * 1024.0));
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
    uint64_t chain = 0, off = 0, slot = 0;
    uint32_t pitch = 0;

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
        if (chain > (uint64_t)PS3GL_MAX_TEXTURE_BYTES) {
            ps3gl_log("[ps3gl] WARNING: texture %d refused: %dx%d needs %llu bytes, "
                      "budget is %u\n", t->glname, (int)width, (int)height,
                      (unsigned long long)chain, (unsigned)PS3GL_MAX_TEXTURE_BYTES);
            return;
        }

        if (t->data) {
            ps3gl_wait_idle(ps3gl_get_ctx());
            tex_account(0, t->width, t->height);
            rsxFree(t->data);
            t->data = NULL;
        }
        block = (uint8_t *)rsxMemalign(128, (u32)chain);
        if (block) {
            /* W8-R21: the base-pitch layout leaves a lot of the block unwritten
             * on purpose -- level N's rows are w0*4 bytes wide but only
             * (w0>>N)*4 bytes are real, so a 256x256 chain is 524 288 B while
             * the texels are 349 525 B (33 % padding, 99.6 % of the last level).
             * rsxMemalign() does not zero what it hands back, so that padding
             * used to hold whatever the RSX memory previously contained, and
             * maxlod = (levels-1)<<8 lets the sampler walk into it.  Zeroing is
             * cheap (once per texture, at load) and makes the padding
             * deterministic instead of machine-state dependent.  See
             * build-ps3-logs/w8s9/ANALYSIS.md (H1). */
            memset(block, 0, (size_t)chain);
        }
        if (!block) {
            ps3gl_log("[ps3gl] WARNING: texture %d allocation failed (%dx%d, %llu bytes) "
                      "live=%d bytes=%uMB\n",
                      t->glname, width, height, (unsigned long long)chain,
                      s_tex_count, (unsigned)(s_tex_bytes >> 20));
            t->num_levels = 0;
            return;
        }
        t->data = block;
        tex_account(1, width, height);
        t->width = (uint16_t)width;
        t->height = (uint16_t)height;
        t->bpp = 4;
        t->num_levels = 1;
        t->has_alpha = (uint8_t)has_alpha;
        t->dirty = 1;
        t->content_dirty = 1;
        rsxAddressToOffset(t->data, &t->offset);

        t->gcm_tex.format    = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
        t->gcm_tex.mipmap    = 1;      /* levels uploaded so far; grows as they land */
        t->gcm_tex.dimension = GCM_TEXTURE_DIMS_2D;
        t->gcm_tex.cubemap   = GCM_FALSE;
        t->gcm_tex.remap     = PS3GL_TEX_REMAP_IDENTITY;
        t->gcm_tex.width     = (u16)width;
        t->gcm_tex.height    = (u16)height;
        t->gcm_tex.depth     = 1;
        t->gcm_tex.location  = GCM_LOCATION_RSX;
        /* The one pitch of the whole pyramid: the RSX multiplies it by the rows
         * above a level to find that level (chain_pitch()). */
        t->gcm_tex.pitch     = chain_pitch(width);
        t->gcm_tex.offset    = t->offset;

        ps3gl_textures_note_chain(chain);
#ifdef PS3
        /* W8-R21: one line per texture object, so a hardware run can be matched
         * against the map's slots by size/order.  Bounded by the number of
         * texture objects the client creates (a few hundred per map), and it is
         * the cheap half of the D1-D5 procedure in
         * build-ps3-logs/w8s9/ANALYSIS.md for the ac_arctic black surfaces. */
        {
#ifndef ACPS3_RELEASE
            extern void acps3_bootlogf(const char *fmt, ...);
#endif
            acps3_bootlogf("[ps3gl] tex %d %dx%d lv=%d chain=%u bpp=%d\n",
                           t->glname, (int)width, (int)height, (int)levels,
                           (unsigned)chain, (int)t->bpp);
        }
#endif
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

        /* The level's slot is [off, off + pitch*h_level); a level whose own
         * dimensions are larger than that slot would run into the next one, so
         * it is refused rather than clamped (AC always passes the level
         * dimensions, so this only ever fires on corrupt input).  Both the row
         * count and the row width have to fit: the row stride is the base pitch,
         * not this level's own width. */
        lw = level_dim(t->width, level);
        lh = level_dim(t->height, level);
        off = level_offset(t, level);
        slot = level_slot_bytes(t->width, t->height, level);
        if (off + slot > chain || width > lw || height > lh ||
            level_bytes(width, height) > slot) {
            ps3gl_log("[ps3gl] WARNING: texture %d level %d refused: %dx%d does not "
                      "fit its %dx%d slot at offset %llu of %llu\n",
                      t->glname, (int)level, (int)width, (int)height, lw, lh,
                      (unsigned long long)off, (unsigned long long)chain);
            return;
        }

        if (t->num_levels < (uint8_t)(level + 1)) {
            t->num_levels = (uint8_t)(level + 1);
            /* The descriptor is re-loaded at bind time, so the sampler is always
             * told how many levels actually exist, so a partially uploaded
             * chain never advertises a slot that still holds foreign bytes. */
            t->gcm_tex.mipmap = t->num_levels;
        }
        t->content_dirty = 1;
    }

    if (!pixels) return;

    dst = t->data + off;
    pitch = chain_pitch(t->width);

    convert_level(dst, pitch, (const uint8_t *)pixels, width, height,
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
         * of a w-wide image, which is exactly one sub-rectangle row here.  The
         * destination row stride is level 0's, which is the chain's base pitch,
         * so level 0 stays byte-identical to the pre-W8-S4 layout. */
        convert_level(drow, chain_pitch(t->width), srow, w, 1,
                      components, has_alpha, luminance, bgra);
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
        if (w > 0) {
            memcpy(drow, base + (size_t)sy * pitch + (size_t)sx * 4, (size_t)w * 4);
        }
    }
    (void)rx;
    (void)ry;

    t->content_dirty = 1;
    ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
}

/* r104: the FXAA pass's source.  A blit-engine copy of the colour buffer being drawn
 * into `tex` (RSX local, LIN, same size), queued in the FIFO behind the world's draws:
 * no CPU wait.  Returns 0 (and the caller skips the pass) on any mismatch. */
extern int ps3video_color_target(uint32_t *off, uint32_t *pitch, uint32_t *w, uint32_t *h);
int ps3gl_fxaa_grab(GLuint tex)
{
#ifndef PS3
    (void)tex;
    return 0;   /* host null build: no RSX */
#else
    uint32_t off, pitch, w, h;
    ps3gl_texture_t *t = ps3gl_texture_find(tex);
    gcmContextData *ctx;
    if (!ps3gl_ptr || !t || !t->data) return 0;
    if (!ps3video_color_target(&off, &pitch, &w, &h)) return 0;
    if (w != t->width || h != t->height) return 0;
    ps3gl_flush_imm();
    ps3gl_fifo_guard("fxaa");
    ctx = ps3gl_get_ctx();
    rsxSetTransferImage(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL,
                        t->offset, t->gcm_tex.pitch, 0, 0,
                        off, pitch, 0, 0, w, h, 4);
    rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);
    t->dirty = 1;
    return 1;
#endif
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
            /* maxlod is 4.8 fixed point, not a level count:
             * (levels - 1) << 8.  It states the levels that actually exist, so
             * the sampler may walk the WHOLE chain -- that is what the base-pitch
             * layout bought, and it is required: minified 3D textures with a
             * truncated LOD range sample a level too sharp for their footprint
             * (W8-S3's cap) instead of the mip that averages them (ps3 skill §3
             * "Always upload full mipmap chains"). */
            uint8_t  lv     = t->num_levels ? t->num_levels : 1;
            uint16_t maxlod = (uint16_t)((lv - 1) << 8);
            /* r103: GL max anisotropy -> the sampler's MAX_ANISO code (1,2,4,6,8,10,12,16 = 0..7) */
            uint8_t  an     = t->aniso;
            uint8_t  acode  = an >= 16 ? 7 : an >= 12 ? 6 : an >= 10 ? 5 : an >= 8 ? 4 : an >= 6 ? 3 : an >= 4 ? 2 : an >= 2 ? 1 : 0;
            rsxTextureControl(ctx, (u8)i, GCM_TRUE, 0, maxlod, acode);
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
