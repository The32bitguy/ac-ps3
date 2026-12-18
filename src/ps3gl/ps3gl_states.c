/* ps3gl_states.c -- GL-to-RSX: raster state (blend, alpha test, depth, cull,
 * scissor, stencil, polygon offset, shade model) and the clear path.
 *
 * Each setter only marks the affected state group dirty; ps3gl_apply_states()
 * runs once per batch and emits the groups that changed. AC's HUD alone changes
 * blend/texture per glyph run, so re-emitting all ~20 commands per batch would
 * be the single biggest FIFO cost of the port.
 */

#include "ps3gl.h"

#include <stdio.h>    /* snprintf, for the viewport-lineage line below */

/* ---------------------------------------------------------------- */
/* Viewport / scissor lineage (W8-K)                                 */
/* ---------------------------------------------------------------- */
/* Per-frame record of what this file actually handed the RSX for the viewport,
 * the scissor rectangle and the clear.  A frame that comes out with the world in
 * a corner is a question about *which* pass owned the viewport, and a still PNG
 * cannot answer it: this can.  Recording is always on (three or four stores per
 * frame); a line is only printed for a frame that emitted a viewport which is
 * NOT the whole surface, or a scissored clear, plus the first four frames of a
 * run -- so a healthy run stays silent and a broken one says exactly which pass
 * did it, once per run per shape.
 *
 *   [ps3glw8k] frame 240: vp 1280x720+0+0 scissor off, clears 2 (1 scissored),
 *              small viewports 1/4  V1280x720+0+0 S256x256+0+0on C256x256 V...
 *
 * A healthy frame ends with V1280x720+0+0 (the main pass) after the reflection
 * pass's S256x256 C256x256 V256x256 V.../V1280x720 pair.
 */
#define W8K_EV_MAX 24
typedef struct {
    char kind;              /* 'V' viewport, 'S' scissor, 'C' clear */
    short a, b, c, d;       /* w,h,x,y  (clear: the rect it actually cleared) */
    short e;                /* clear only: the GCM_CLEAR_* mask */
    char  flag;             /* scissor test on/off for 'V'/'S'/'C' */
} w8k_ev_t;

static w8k_ev_t  w8k_ev[W8K_EV_MAX];
static int       w8k_n;
static uint32_t  w8k_last_frame;
static unsigned  w8k_printed;
static unsigned  w8k_clears, w8k_clear_scissored, w8k_small_vp, w8k_vp_total;
static uint32_t  w8k_last_sig;       /* shape of the last frame printed */

static void w8k_rec(char kind, int a, int b, int c, int d, int flag)
{
    if (w8k_n >= W8K_EV_MAX) return;
    w8k_ev[w8k_n].kind = kind;
    w8k_ev[w8k_n].a = (short)a;
    w8k_ev[w8k_n].b = (short)b;
    w8k_ev[w8k_n].c = (short)c;
    w8k_ev[w8k_n].d = (short)d;
    w8k_ev[w8k_n].e = 0;
    w8k_ev[w8k_n].flag = (char)flag;
    w8k_n++;
}

/* Called from the recorders: a frame boundary is where ps3gl_begin_frame()
 * moved ps3gl.stats.frame, so the ring above is the complete previous frame. */
/* A water map emits the same sub-viewport every frame; printing it 60 times a
 * second buries the log.  Hash the frame's shape and print each distinct shape
 * once (plus the first four frames unconditionally). */
static uint32_t w8k_signature(void)
{
    uint32_t h = 2166136261u;
    int i;
    for (i = 0; i < w8k_n; i++) {
        h = (h ^ (uint32_t)(unsigned char)w8k_ev[i].kind) * 16777619u;
        h = (h ^ (uint32_t)(unsigned short)w8k_ev[i].a) * 16777619u;
        h = (h ^ (uint32_t)(unsigned short)w8k_ev[i].b) * 16777619u;
        h = (h ^ (uint32_t)(unsigned short)w8k_ev[i].c) * 16777619u;
        h = (h ^ (uint32_t)(unsigned short)w8k_ev[i].d) * 16777619u;
        h = (h ^ (uint32_t)(unsigned short)w8k_ev[i].e) * 16777619u;
        h = (h ^ (uint32_t)(unsigned char)w8k_ev[i].flag) * 16777619u;
    }
    return h ^ (uint32_t)w8k_n;
}

static void w8k_frame_check(void)
{
    int i, lv = -1, ls = -1;
    char line[320];
    size_t used = 0;
    uint32_t sig = w8k_signature();

    if (ps3gl.stats.frame == w8k_last_frame) return;
    if (w8k_last_frame && (w8k_last_frame <= 4 || w8k_small_vp || w8k_clear_scissored)) {
        if (w8k_printed < 80 && (w8k_last_frame <= 4 || sig != w8k_last_sig)) {
            if (w8k_last_frame > 4) w8k_last_sig = sig;
            w8k_printed++;
            for (i = 0; i < w8k_n; i++) {
                if (w8k_ev[i].kind == 'V') lv = i;
                if (w8k_ev[i].kind == 'S') ls = i;
            }
            used = (size_t)snprintf(line, sizeof(line),
                        "[ps3glw8k] frame %u: ended %s/%s, "
                        "clears %u (%u scissored), zdepth %.2f, small vp %u/%u, "
                        "clear[%08x]  ",
                        (unsigned)w8k_last_frame,
                        lv < 0 ? "vp(none)" : "vp",
                        ls < 0 ? "scissor(none)" : "scissor",
                        w8k_clears, w8k_clear_scissored,
                        (double)ps3gl.rs.clear_depth,
                        w8k_small_vp, w8k_vp_total,
                        (unsigned)ps3gl.rs.clear_color);
            if (lv >= 0) used += (size_t)snprintf(line + used, sizeof(line) - used,
                        "endV%dX%d+%d+%d ", w8k_ev[lv].a, w8k_ev[lv].b,
                        w8k_ev[lv].c, w8k_ev[lv].d);
            if (ls >= 0) used += (size_t)snprintf(line + used, sizeof(line) - used,
                        "endS%dX%d+%d+%d%s ",
                        w8k_ev[ls].a, w8k_ev[ls].b, w8k_ev[ls].c, w8k_ev[ls].d,
                        w8k_ev[ls].flag ? "on" : "off");
            for (i = 0; i < w8k_n && used + 32 < sizeof(line); i++) {
                int n = w8k_ev[i].kind == 'C'
                    ? snprintf(line + used, sizeof(line) - used, "C%dX%d+%d+%d[%x] ",
                               w8k_ev[i].a, w8k_ev[i].b, w8k_ev[i].c, w8k_ev[i].d,
                               (unsigned)(unsigned short)w8k_ev[i].e)
                    : snprintf(line + used, sizeof(line) - used, "%c%dX%d+%d+%d%s ",
                               w8k_ev[i].kind, w8k_ev[i].a, w8k_ev[i].b,
                               w8k_ev[i].c, w8k_ev[i].d,
                               w8k_ev[i].kind == 'V' ? "" :
                               (w8k_ev[i].flag ? "on" : ""));
                if (n < 0 || (size_t)n >= sizeof(line) - used) break;
                used += (size_t)n;
            }
            ps3gl_log("%s\n", line);
        }
    }
    w8k_last_frame = ps3gl.stats.frame;
    w8k_n = 0;
    w8k_clears = w8k_clear_scissored = w8k_small_vp = w8k_vp_total = 0;
}

/* ---------------------------------------------------------------- */
/* GL -> GCM enum mapping                                           */
/* ---------------------------------------------------------------- */

static uint16_t gcm_blend_factor(GLenum f)
{
    switch (f) {
    case GL_ZERO:                return GCM_ZERO;
    case GL_ONE:                 return GCM_ONE;
    case GL_SRC_COLOR:           return GCM_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR: return GCM_ONE_MINUS_SRC_COLOR;
    case GL_SRC_ALPHA:           return GCM_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return GCM_ONE_MINUS_SRC_ALPHA;
    case GL_DST_ALPHA:           return GCM_DST_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return GCM_ONE_MINUS_DST_ALPHA;
    case GL_DST_COLOR:           return GCM_DST_COLOR;
    case GL_ONE_MINUS_DST_COLOR: return GCM_ONE_MINUS_DST_COLOR;
    default:                     return GCM_ONE;
    }
}


static uint16_t gcm_cmp_func(GLenum f)
{
    switch (f) {
    case GL_NEVER:    return GCM_NEVER;
    case GL_LESS:     return GCM_LESS;
    case GL_EQUAL:    return GCM_EQUAL;
    case GL_LEQUAL:   return GCM_LEQUAL;
    case GL_GREATER:  return GCM_GREATER;
    case GL_NOTEQUAL: return GCM_NOTEQUAL;
    case GL_GEQUAL:   return GCM_GEQUAL;
    default:          return GCM_ALWAYS;
    }
}

static uint16_t gcm_stencil_op(GLenum op)
{
    switch (op) {
    case GL_KEEP:      return GCM_KEEP;
    case GL_ZERO:      return GCM_ZERO;
    case GL_REPLACE:   return GCM_REPLACE;
    case GL_INCR:      return GCM_INCR;
    case GL_DECR:      return GCM_DECR;
    case GL_INVERT:    return GCM_INVERT;
    case GL_INCR_WRAP: return GCM_INCR_WRAP;
    case GL_DECR_WRAP: return GCM_DECR_WRAP;
    default:           return GCM_KEEP;
    }
}

/* ---------------------------------------------------------------- */
/* Subsystem                                                        */
/* ---------------------------------------------------------------- */

/* The water programs live in ps3gl_shaders.c; this accessor answers whether the
 * full set is loaded (declared in ps3gl.h so the two files stay decoupled). */
int ps3gl_shaders_water_ready(void);

/* Deliberately advertises only what ps3gl implements. AC's feature detection in
 * rendergl.cpp:gl_checkextensions branches on these strings:
 *   - texture_env_combine -> overbright lighting (sorted, T*P x2)
 *   - multitexture        -> water refraction/reflection + explosion mtex
 *   - multi_draw_arrays   -> rendercubes' per-texture batch dispatch
 *   - draw_range_elements -> vertmodel's static-model index ranges
 *   - stencil_wrap        -> INCR_WRAP/DECR_WRAP for shadow volumes
 * GL_EXT_stencil_two_side and GL_ATI_separate_stencil are deliberately NOT
 * advertised: the RSX has a single stencil unit, so a two-sided volume would
 * need two passes anyway. Without them AC's shadow.cpp takes its two-pass
 * glCullFace path, which uses only plain glStencilOp/glStencilFunc -- both
 * fully supported. ps3gl still implements the _Separate/_ActiveStencilFace
 * entry points (glapi) so a later single-pass RSX path can turn them on.
 * GL_ARB_fragment_program is what AC's rendergl.cpp:127 tests to decide whether
 * the card is "powerful enough" for water: it force-disables waterreflect and
 * waterrefract when the extension is missing.  Wave 2 authored the four water
 * programs (ac_fp_interp_const, _const_t0, _refl, _refl_t0), so it is
 * advertised -- but only when those blobs really loaded, so a shader-less build
 * still keeps water off instead of falling back to `modulate` for it.
 */
static char ps3gl_extension_string[256] =
    "GL_ARB_multitexture "
    "GL_EXT_texture_filter_anisotropic "   /* r103: RSX sampler anisotropy, up to 16x */
    "GL_ARB_texture_env_combine "
    "GL_EXT_texture_env_combine "
    "GL_EXT_multi_draw_arrays "
    "GL_EXT_draw_range_elements "
    "GL_EXT_stencil_wrap";

void ps3gl_states_init(void)
{
    ps3gl.dirty = PS3GL_DIRTY_ALL;
    ps3gl.rs.blend_src = gcm_blend_factor(GL_ONE);
    ps3gl.rs.blend_dst = gcm_blend_factor(GL_ZERO);
    ps3gl.pixel_pack = 4;
    ps3gl.pixel_unpack = 4;

    /* GL_ARB_fragment_program gates AC's water (rendergl.cpp:127).  It goes into
     * the string only when the four water programs actually loaded, which is
     * also what keeps a shader-less build from claiming support it lacks. */
    if (ps3gl_shaders_water_ready()) {
        strncat(ps3gl_extension_string, " GL_ARB_fragment_program",
                sizeof(ps3gl_extension_string) - strlen(ps3gl_extension_string) - 1);
        ps3gl_log("[ps3gl] extensions: ARB_fragment_program advertised (water on)\n");
    } else {
        ps3gl_log("[ps3gl] extensions: no ARB_fragment_program (water stays off)\n");
    }
}

void ps3gl_states_shutdown(void)
{
}

/* The rectangle the RSX may actually keep, in window (top-left origin) rows.
 *
 * GL has no separate "viewport clip" command, but a GL viewport DOES clip: no
 * fragment outside it is ever produced.  On the RSX the only clipping rectangle
 * that is certainly correct is the scissor (it is already converted from GL's
 * bottom-left origin), so the GL viewport is folded into it: the effective
 * scissor is the caller's scissor (or the whole surface when the test is off)
 * intersected with the viewport rectangle.
 *
 * For every pass that uses the whole surface - the world, the HUD, the menus,
 * all of them - that intersection is the caller's scissor unchanged, so this
 * cannot regress them.  The two sub-viewport passes are the water mirror
 * (glViewport(0,0,size,size) with a scissor that is already a sub-rectangle of
 * that same size x size box) and the minimap mapshot, whose scissor is off - and
 * the mapshot is the pass that needs it: with nothing clipping it, the envbox
 * it draws covered the whole 1280x720 frame and the 512x512 readback came back
 * with sky-coloured pixels over the map
 * (build-ps3-logs/w8s7/png/ps3-diag1-w8s7-minimap-precopy-view.png). */
static void ps3gl_emit_scissor(gcmContextData *ctx)
{
    int x0 = 0, x1 = (int)ps3gl.screen_w;
    int y0 = 0, y1 = (int)ps3gl.screen_h;   /* GL: y is measured from the bottom */
    int vx0, vy0, vx1, vy1, ry;

    if (ps3gl.rs.scissor_enable) {
        x0 = ps3gl.rs.scissor_x;
        y0 = ps3gl.rs.scissor_y;
        x1 = x0 + (int)ps3gl.rs.scissor_w;
        y1 = y0 + (int)ps3gl.rs.scissor_h;
    }

    vx0 = ps3gl.rs.vp_x;
    vy0 = ps3gl.rs.vp_y;
    vx1 = vx0 + (int)ps3gl.rs.vp_w;
    vy1 = vy0 + (int)ps3gl.rs.vp_h;

    if (vx0 > x0) x0 = vx0;
    if (vx1 < x1) x1 = vx1;
    if (vy0 > y0) y0 = vy0;
    if (vy1 < y1) y1 = vy1;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)ps3gl.screen_w) x1 = (int)ps3gl.screen_w;
    if (y1 > (int)ps3gl.screen_h) y1 = (int)ps3gl.screen_h;
    if (x1 <= x0) x1 = x0 + 1;
    if (y1 <= y0) y1 = y0 + 1;

    /* One conversion, on the already-intersected rectangle. */
    ry = (int)ps3gl.screen_h - y1;
    rsxSetScissor(ctx, (uint16_t)x0, (uint16_t)ry,
                  (uint16_t)(x1 - x0), (uint16_t)(y1 - y0));
    w8k_rec('S', x1 - x0, y1 - y0, x0, ry, ps3gl.rs.scissor_enable ? 1 : 0);
}

void ps3gl_apply_states(void)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t d = ps3gl.dirty;

    /* No `!ctx` early-out: in the host null build the RSX stubs absorb the calls,
     * so the very same emission path runs and can be inspected. */
    if (!d) return;

    if (d & PS3GL_DIRTY_BLEND) {
        rsxSetBlendEnable(ctx, ps3gl.rs.blend_enable ? GCM_TRUE : GCM_FALSE);
        if (ps3gl.rs.blend_enable) {
            rsxSetBlendFunc(ctx, ps3gl.rs.blend_src, ps3gl.rs.blend_dst, 0, 0);
            rsxSetBlendEquation(ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
        }
    }
    if (d & PS3GL_DIRTY_ALPHA) {
        rsxSetAlphaTestEnable(ctx, ps3gl.rs.alpha_test_enable ? GCM_TRUE : GCM_FALSE);
        if (ps3gl.rs.alpha_test_enable)
            rsxSetAlphaFunc(ctx, gcm_cmp_func((GLenum)ps3gl.rs.alpha_func), ps3gl.rs.alpha_ref);
    }
    if (d & PS3GL_DIRTY_DEPTH) {
        rsxSetDepthTestEnable(ctx, ps3gl.rs.depth_test_enable ? GCM_TRUE : GCM_FALSE);
        rsxSetDepthWriteEnable(ctx, ps3gl.rs.depth_mask ? GCM_TRUE : GCM_FALSE);
        rsxSetDepthFunc(ctx, gcm_cmp_func((GLenum)ps3gl.rs.depth_func));
    }
    if (d & PS3GL_DIRTY_CULL) {
        rsxSetCullFaceEnable(ctx, ps3gl.rs.cull_enable ? GCM_TRUE : GCM_FALSE);
        if (ps3gl.rs.cull_enable)
            rsxSetCullFace(ctx, ps3gl.rs.cull_face == GL_FRONT ? GCM_CULL_FRONT : GCM_CULL_BACK);
        rsxSetFrontFace(ctx, ps3gl.rs.front_face == GL_CW ? GCM_FRONTFACE_CW : GCM_FRONTFACE_CCW);
    }
    if (d & PS3GL_DIRTY_SCISSOR) {
        w8k_frame_check();
        ps3gl_emit_scissor(ctx);
    }
    if (d & PS3GL_DIRTY_VIEWPORT) {
        /* PSL1GHT: rsxSetViewport(ctx, x, y, w, h, zmin, zmax, scale[4],
         * offset[4]) then rsxSetViewportClip(ctx, sel, w, h).
         *
         * scale/offset are not decoration: they are the matrix the RSX uses to
         * map clip space (-1..1) onto window space, so an identity there maps a
         * whole 1280x720 frame into the two pixels around the origin.  Both
         * reference ports pass the real values
         * (ps3gl-xash/ps3gl_states.c:480-500, halo-ps3-port/src/ps3_gpu.c:674-682)
         * and this port did not, which is why the first frames that survived
         * R12 were black: the FIFO was perfect, every batch executed, and every
         * triangle landed in a corner (docs/renderer-integration.md §11.5).
         *
         * scale[1] is negative because GL clip space has +y up and RSX window
         * rows count down from the top; the depth scale/offset fold GL's fixed
         * 0..1 range (glDepthRange is a no-op, ps3gl_states.c). */
        static const float zn = 0.0f, zf = 1.0f;
        float scale[4], offset[4];
        int vx = ps3gl.rs.vp_x, vy_gl = ps3gl.rs.vp_y;
        int vw = ps3gl.rs.vp_w, vh = ps3gl.rs.vp_h;
        int vy, cx, cy, cw, ch;

        /* W8-S7: GL measures the viewport's y from the BOTTOM of the window, the
         * RSX window origin is its TOP row, so the same rectangle sits
         * `screen_h - y - h` rows from the top.  Missing this conversion is
         * invisible while every pass uses the whole surface (both give y == 0),
         * which is why it survived until now: the only two sub-viewports in AC
         * are the water mirror (rendergl.cpp:805) and the big minimap mapshot
         * (rendergl.cpp:961), and both drew their picture into the *mirrored*
         * half of the screen.  The minimap's 512x512 mapshot is then read back
         * with glCopyTexSubImage2D(0,0, 0,0, size,size), i.e. from GL row 0, so
         * it came out as the bottom 304 of the map's 512 rows stretched over the
         * whole 540x540 HUD box - the "offset/stretched big minimap" of
         * showmap 1 on every map (build-ps3-logs/w8s7/REPORT.md). */
        vy = (int)ps3gl.screen_h - vy_gl - vh;

        scale[0]  = vw * 0.5f;
        scale[1]  = vh * -0.5f;
        scale[2]  = (zf - zn) * 0.5f;
        scale[3]  = 0.0f;
        offset[0] = vx + vw * 0.5f;
        offset[1] = vy + vh * 0.5f;
        offset[2] = (zf + zn) * 0.5f;
        offset[3] = 0.0f;

        /* The hardware rect is clamped to the surface (a sub-viewport may start
         * off-screen); the scale/offset above keep the full extent so the
         * projection still lands where the caller meant. */
        cx = vx; cy = vy; cw = vw; ch = vh;
        if (cx < 0) { cw += cx; cx = 0; }
        if (cy < 0) { ch += cy; cy = 0; }
        if (cw < 1) cw = 1;
        if (ch < 1) ch = 1;
        if (cx + cw > (int)ps3gl.screen_w) cw = (int)ps3gl.screen_w - cx;
        if (cy + ch > (int)ps3gl.screen_h) ch = (int)ps3gl.screen_h - cy;
        if (cw < 1) cw = 1;
        if (ch < 1) ch = 1;

        rsxSetViewport(ctx, (uint16_t)cx, (uint16_t)cy,
                       (uint16_t)cw, (uint16_t)ch, zn, zf, scale, offset);
        /* W8-S7: the viewport is now part of the clip.  rsxSetViewportClip()
         * stays at the whole surface (that is what every reference port hands
         * it, and changing it changed nothing measurable: the minimap mapshot
         * still had the envbox painted over the whole frame), so the GL
         * viewport's clipping is folded into the scissor in ps3gl_emit_scissor()
         * instead - see the comment there.  Both are re-emitted here because the
         * clip depends on both rectangles. */
        rsxSetViewportClip(ctx, 0, ps3gl.screen_w, ps3gl.screen_h);
        ps3gl_emit_scissor(ctx);

        w8k_frame_check();
        w8k_vp_total++;
        if (cw != (int)ps3gl.screen_w || ch != (int)ps3gl.screen_h) w8k_small_vp++;
        w8k_rec('V', cw, ch, cx, cy, 0);
    }
    if (d & PS3GL_DIRTY_COLORMASK) {
        /* One bitmask, not four booleans: GCM_COLOR_MASK_{B,G,R,A} are byte
         * lanes (0x1 / 0x100 / 0x10000 / 0x1000000). */
        {
            uint32_t mask = 0;
            if (ps3gl.rs.color_mask_r) mask |= GCM_COLOR_MASK_R;
            if (ps3gl.rs.color_mask_g) mask |= GCM_COLOR_MASK_G;
            if (ps3gl.rs.color_mask_b) mask |= GCM_COLOR_MASK_B;
            if (ps3gl.rs.color_mask_a) mask |= GCM_COLOR_MASK_A;
            rsxSetColorMask(ctx, mask);
        }
    }
    if (d & PS3GL_DIRTY_POLYOFFSET) {
        rsxSetPolygonOffsetFillEnable(ctx, ps3gl.rs.polyoffset_fill ? GCM_TRUE : GCM_FALSE);
        if (ps3gl.rs.polyoffset_fill)
            rsxSetPolygonOffset(ctx, ps3gl.rs.polyoffset_factor, ps3gl.rs.polyoffset_units);
    }
    if (d & PS3GL_DIRTY_SHADE) {
        rsxSetShadeModel(ctx, ps3gl.rs.shade_model == GL_FLAT
                              ? GCM_SHADE_MODEL_FLAT : GCM_SHADE_MODEL_SMOOTH);
    }
    if (d & PS3GL_DIRTY_STENCIL) {
        rsxSetStencilTestEnable(ctx, ps3gl.rs.stencil_enable ? GCM_TRUE : GCM_FALSE);
        if (ps3gl.rs.stencil_enable) {
            rsxSetStencilMask(ctx, ps3gl.rs.stencil_write_mask);
            rsxSetStencilFunc(ctx, gcm_cmp_func((GLenum)ps3gl.rs.stencil[0].func),
                              ps3gl.rs.stencil[0].ref, ps3gl.rs.stencil[0].mask);
            rsxSetStencilOp(ctx,
                            gcm_stencil_op((GLenum)ps3gl.rs.stencil[0].sfail),
                            gcm_stencil_op((GLenum)ps3gl.rs.stencil[0].zfail),
                            gcm_stencil_op((GLenum)ps3gl.rs.stencil[0].zpass));
        }
    }

    ps3gl.dirty = 0;
}

/* ---------------------------------------------------------------- */
/* Enables                                                          */
/* ---------------------------------------------------------------- */

void glEnable(GLenum cap)
{
    if (!ps3gl_ptr) return;
    switch (cap) {
    case GL_BLEND:                 ps3gl.rs.blend_enable = 1;      ps3gl.dirty |= PS3GL_DIRTY_BLEND; break;
    case GL_ALPHA_TEST:            ps3gl.rs.alpha_test_enable = 1; ps3gl.dirty |= PS3GL_DIRTY_ALPHA; break;
    case GL_DEPTH_TEST:            ps3gl.rs.depth_test_enable = 1; ps3gl.dirty |= PS3GL_DIRTY_DEPTH; break;
    case GL_CULL_FACE:             ps3gl.rs.cull_enable = 1;       ps3gl.dirty |= PS3GL_DIRTY_CULL;  break;
    case GL_SCISSOR_TEST:          ps3gl.rs.scissor_enable = 1;    ps3gl.dirty |= PS3GL_DIRTY_SCISSOR; break;
    case GL_STENCIL_TEST:          ps3gl.rs.stencil_enable = 1;    ps3gl.dirty |= PS3GL_DIRTY_STENCIL; break;
    case GL_POLYGON_OFFSET_FILL:   ps3gl.rs.polyoffset_fill = 1;   ps3gl.dirty |= PS3GL_DIRTY_POLYOFFSET; break;
    /* W8-S1: the fog *state* reaches the fragment programs through the
     * `fog_params` uniform (bit 1 of fog_dirty: x=start, y=end, z=enabled), so a
     * change of the enabled flag has to mark it.  Only on an actual change --
     * rendergl.cpp toggles GL_FOG around the skybox every frame, and an
     * unconditional mark would re-patch and re-publish a fragment program twice
     * per frame for no visual difference. */
    case GL_FOG:                   if (!ps3gl.fog.enabled) { ps3gl.fog.enabled = 1; ps3gl.fog_dirty |= 2u; }
                                   break;
    case GL_TEXTURE_2D:            ps3gl.tmu[ps3gl.active_tmu].enabled = 1;
                                   ps3gl.tmu[ps3gl.active_tmu].dirty = 1; break;
    case GL_STENCIL_TEST_TWO_SIDE_EXT:
                                   ps3gl.rs.stencil_twoside = 1;   ps3gl.dirty |= PS3GL_DIRTY_STENCIL; break;
    case GL_LINE_SMOOTH:           break;  /* no RSX equivalent: lines are aliased */
    case GL_CLIP_PLANE0:           break;  /* AC never enables it on PS3 (shadowclip uses scissors) */
    default:                       break;
    }
}

void glDisable(GLenum cap)
{
    if (!ps3gl_ptr) return;
    switch (cap) {
    case GL_BLEND:                 ps3gl.rs.blend_enable = 0;      ps3gl.dirty |= PS3GL_DIRTY_BLEND; break;
    case GL_ALPHA_TEST:            ps3gl.rs.alpha_test_enable = 0; ps3gl.dirty |= PS3GL_DIRTY_ALPHA; break;
    case GL_DEPTH_TEST:            ps3gl.rs.depth_test_enable = 0; ps3gl.dirty |= PS3GL_DIRTY_DEPTH; break;
    case GL_CULL_FACE:             ps3gl.rs.cull_enable = 0;       ps3gl.dirty |= PS3GL_DIRTY_CULL;  break;
    case GL_SCISSOR_TEST:          ps3gl.rs.scissor_enable = 0;    ps3gl.dirty |= PS3GL_DIRTY_SCISSOR; break;
    case GL_STENCIL_TEST:          ps3gl.rs.stencil_enable = 0;    ps3gl.dirty |= PS3GL_DIRTY_STENCIL; break;
    case GL_POLYGON_OFFSET_FILL:   ps3gl.rs.polyoffset_fill = 0;   ps3gl.dirty |= PS3GL_DIRTY_POLYOFFSET; break;
    case GL_FOG:                   if (ps3gl.fog.enabled) { ps3gl.fog.enabled = 0; ps3gl.fog_dirty |= 2u; }
                                   break;
    case GL_TEXTURE_2D:            ps3gl.tmu[ps3gl.active_tmu].enabled = 0;
                                   ps3gl.tmu[ps3gl.active_tmu].dirty = 1; break;
    case GL_STENCIL_TEST_TWO_SIDE_EXT:
                                   ps3gl.rs.stencil_twoside = 0;   ps3gl.dirty |= PS3GL_DIRTY_STENCIL; break;
    default:                       break;
    }
}

GLboolean glIsEnabled(GLenum cap)
{
    if (!ps3gl_ptr) return GL_FALSE;
    switch (cap) {
    case GL_BLEND:                return ps3gl.rs.blend_enable ? GL_TRUE : GL_FALSE;
    case GL_ALPHA_TEST:           return ps3gl.rs.alpha_test_enable ? GL_TRUE : GL_FALSE;
    case GL_DEPTH_TEST:           return ps3gl.rs.depth_test_enable ? GL_TRUE : GL_FALSE;
    case GL_CULL_FACE:            return ps3gl.rs.cull_enable ? GL_TRUE : GL_FALSE;
    case GL_SCISSOR_TEST:         return ps3gl.rs.scissor_enable ? GL_TRUE : GL_FALSE;
    case GL_STENCIL_TEST:         return ps3gl.rs.stencil_enable ? GL_TRUE : GL_FALSE;
    case GL_POLYGON_OFFSET_FILL:  return ps3gl.rs.polyoffset_fill ? GL_TRUE : GL_FALSE;
    case GL_FOG:                  return ps3gl.fog.enabled ? GL_TRUE : GL_FALSE;
    case GL_TEXTURE_2D:           return ps3gl.tmu[ps3gl.active_tmu].enabled ? GL_TRUE : GL_FALSE;
    default:                      return GL_FALSE;
    }
}

/* ---------------------------------------------------------------- */
/* Setters                                                          */
/* ---------------------------------------------------------------- */

void glBlendFunc(GLenum sfactor, GLenum dfactor)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.blend_src = gcm_blend_factor(sfactor);
    ps3gl.rs.blend_dst = gcm_blend_factor(dfactor);
    ps3gl.dirty |= PS3GL_DIRTY_BLEND;
}

void glAlphaFunc(GLenum func, GLclampf ref)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.alpha_func = func;
    ps3gl.rs.alpha_ref = (uint32_t)(ref * 255.0f + 0.5f);
    ps3gl.dirty |= PS3GL_DIRTY_ALPHA;
}

void glDepthFunc(GLenum func)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.depth_func = func;
    ps3gl.dirty |= PS3GL_DIRTY_DEPTH;
}

void glDepthMask(GLboolean flag)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.depth_mask = flag ? 1 : 0;
    ps3gl.dirty |= PS3GL_DIRTY_DEPTH;
}

void glDepthRange(GLclampd n, GLclampd f)
{
    (void)n; (void)f;   /* RSX depth range is always 0..1 */
}

void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.color_mask_r = r ? 1 : 0;
    ps3gl.rs.color_mask_g = g ? 1 : 0;
    ps3gl.rs.color_mask_b = b ? 1 : 0;
    ps3gl.rs.color_mask_a = a ? 1 : 0;
    ps3gl.dirty |= PS3GL_DIRTY_COLORMASK;
}

void glCullFace(GLenum mode)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.cull_face = mode;
    ps3gl.dirty |= PS3GL_DIRTY_CULL;
}

void glFrontFace(GLenum mode)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.front_face = mode;
    ps3gl.dirty |= PS3GL_DIRTY_CULL;
}

void glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.scissor_x = (int16_t)x;
    ps3gl.rs.scissor_y = (int16_t)y;
    ps3gl.rs.scissor_w = (uint16_t)(w < 0 ? 0 : w);
    ps3gl.rs.scissor_h = (uint16_t)(h < 0 ? 0 : h);
    ps3gl.dirty |= PS3GL_DIRTY_SCISSOR;
}

void glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.vp_x = (int16_t)x;
    ps3gl.rs.vp_y = (int16_t)y;
    ps3gl.rs.vp_w = (uint16_t)(w < 0 ? 0 : w);
    ps3gl.rs.vp_h = (uint16_t)(h < 0 ? 0 : h);
    ps3gl.dirty |= PS3GL_DIRTY_VIEWPORT;
}

void glShadeModel(GLenum mode)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.shade_model = mode;
    ps3gl.dirty |= PS3GL_DIRTY_SHADE;
}

void glPolygonOffset(GLfloat factor, GLfloat units)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.polyoffset_factor = factor;
    ps3gl.rs.polyoffset_units = units;
    ps3gl.dirty |= PS3GL_DIRTY_POLYOFFSET;
}

void glPolygonMode(GLenum face, GLenum mode)
{
    (void)face;
    if (!ps3gl_ptr) return;
    /* AC uses this only for the map-editor wireframe toggle. The RSX has no
     * polygon mode; ps3gl_draw.c walks edges on the CPU instead. */
    ps3gl.rs.polygon_mode = (int)mode;
}

void glLineWidth(GLfloat width)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.line_width = width;
}

void glPointSize(GLfloat size)
{
    (void)size;
}

void glHint(GLenum target, GLenum mode)
{
    (void)target; (void)mode;
}

void glClipPlane(GLenum plane, const GLdouble *equation)
{
    (void)plane; (void)equation;
}

/* ---------------------------------------------------------------- */
/* Stencil                                                          */
/* ---------------------------------------------------------------- */

void glStencilFunc(GLenum func, GLint ref, GLuint mask)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.stencil[0].func = func;
    ps3gl.rs.stencil[0].ref = (uint32_t)ref;
    ps3gl.rs.stencil[0].mask = mask;
    ps3gl.rs.stencil[1] = ps3gl.rs.stencil[0];
    ps3gl.dirty |= PS3GL_DIRTY_STENCIL;
}

void glStencilMask(GLuint mask)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.stencil_write_mask = mask;
    ps3gl.dirty |= PS3GL_DIRTY_STENCIL;
}

void glStencilOp(GLenum fail, GLenum zfail, GLenum zpass)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.stencil[0].sfail = fail;
    ps3gl.rs.stencil[0].zfail = zfail;
    ps3gl.rs.stencil[0].zpass = zpass;
    ps3gl.rs.stencil[1] = ps3gl.rs.stencil[0];
    ps3gl.dirty |= PS3GL_DIRTY_STENCIL;
}

void glActiveStencilFaceEXT(GLenum face)
{
    /* shadow.cpp: glActiveStencilFaceEXT(GL_BACK) after enabling
     * GL_STENCIL_TEST_TWO_SIDE_EXT, then plain glStencilFunc/glStencilOp apply
     * to that face. Track it in the state block the next apply reads. */
    if (!ps3gl_ptr) return;
    ps3gl.rs.stencil_twoside = (face == GL_BACK) ? 2 : 1;
    ps3gl.dirty |= PS3GL_DIRTY_STENCIL;
}

void glStencilOpSeparateATI(GLenum face, GLenum fail, GLenum zfail, GLenum zpass)
{
    int i;
    if (!ps3gl_ptr) return;
    i = (face == GL_FRONT) ? 0 : 1;
    ps3gl.rs.stencil[i].sfail = fail;
    ps3gl.rs.stencil[i].zfail = zfail;
    ps3gl.rs.stencil[i].zpass = zpass;
    ps3gl.dirty |= PS3GL_DIRTY_STENCIL;
}

void glStencilFuncSeparateATI(GLenum frontfunc, GLenum backfunc, GLint ref, GLuint mask)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.stencil[0].func = frontfunc;
    ps3gl.rs.stencil[1].func = backfunc;
    ps3gl.rs.stencil[0].ref = ps3gl.rs.stencil[1].ref = (uint32_t)ref;
    ps3gl.rs.stencil[0].mask = ps3gl.rs.stencil[1].mask = mask;
    ps3gl.dirty |= PS3GL_DIRTY_STENCIL;
}

/* ---------------------------------------------------------------- */
/* Clear                                                            */
/* ---------------------------------------------------------------- */

/* glClearColor() needs 0xAARRGGBB, which is NOT what ps3gl_pack_color() packs.
 *
 * ps3gl_pack_color() produces the vertex-colour byte order (R,G,B,A in memory,
 * see ps3gl_draw.c's COLOR0 comment); rsxSetClearColor()'s register is
 * 0xAARRGGBB.  Feeding the RGBA word straight in makes the RSX paint
 * (G,B,A) instead of (R,G,B): measured twice, first in W8-G2
 * (build-ps3-logs/w8g/REPORT.md §3-4: glClearColor(1,0,0,1) presents as
 * (0,0,255)) and again here through the same probe.  AC clears to the map's fog
 * colour, which is what turned every desert frame's sky into a saturated
 * blue-violet (0x8099B3 -> (153,179,255) instead of (128,153,179)). */
static uint32_t ps3gl_pack_clear_color(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    uint32_t ri = (uint32_t)(r * 255.0f + 0.5f);
    uint32_t gi = (uint32_t)(g * 255.0f + 0.5f);
    uint32_t bi = (uint32_t)(b * 255.0f + 0.5f);
    uint32_t ai = (uint32_t)(a * 255.0f + 0.5f);
    if (ri > 255) ri = 255;
    if (gi > 255) gi = 255;
    if (bi > 255) bi = 255;
    if (ai > 255) ai = 255;
    return (ai << 24) | (ri << 16) | (gi << 8) | bi;
}

/* Point the RSX scissor at GL's scissor rectangle (or the whole surface when
 * GL_SCISSOR_TEST is off) before a surface clear.
 *
 * The RSX surface clear IS clipped by the scissor rectangle: RPCS3's
 * clear_surface() builds its VkClearRect from the scissor registers
 * (VKGSRender.cpp, `std::tie(scissor_x, ...) = clip_region(...); VkClearRect
 * region = {{scissor_x, scissor_y}, {scissor_w, scissor_h}}`), and the
 * ps3recomp RSX engine documents the same hardware behaviour ("a scissored
 * CLEAR_SURFACE clears only the scissor").  rsxClearSurface() itself only
 * writes NV4097_SET_CLEAR (0x1D94) -- one method, no rectangle -- so the
 * clipping has to come from the scissor register, which this shim tracks for
 * draws (ps3gl_apply_states(), PS3GL_DIRTY_SCISSOR) but never emitted for a
 * clear.  AC's water pass (src/rendergl.cpp:708-713: glScissor(...);
 * glEnable(GL_SCISSOR_TEST); glClear(color|depth)) therefore wiped the whole
 * frame it was drawing into.
 *
 * The value written here is exactly the one ps3gl_apply_states() would write,
 * so the shim's dirty-flag bookkeeping stays valid and no restore is needed. */
/* The rectangle the last clear actually covered, for the lineage line below. */
static int w8k_clear_rect[4];
static int w8k_last_clear_scissored;

static void ps3gl_set_clear_scissor(gcmContextData *ctx)
{
    int x, y, w, h, surface_w, surface_h;

    w8k_clear_rect[0] = w8k_clear_rect[1] = w8k_clear_rect[2] = w8k_clear_rect[3] = 0;
    w8k_last_clear_scissored = 0;

    if (!ctx) return;

    surface_w = (int)ps3gl.screen_w;
    surface_h = (int)ps3gl.screen_h;
    if (surface_w <= 0 || surface_h <= 0) return;

    w8k_clear_rect[0] = surface_w;
    w8k_clear_rect[1] = surface_h;

    if (!ps3gl.rs.scissor_enable) {
        rsxSetScissor(ctx, 0, 0, (uint16_t)surface_w, (uint16_t)surface_h);
        return;
    }

    /* GL scissors are bottom-left origin; GCM is top-left. */
    x = (int)ps3gl.rs.scissor_x;
    y = (int)ps3gl.rs.scissor_y;
    w = (int)ps3gl.rs.scissor_w;
    h = (int)ps3gl.rs.scissor_h;
    y = surface_h - y - h;

    /* rsxSetScissor() takes unsigned coordinates: clamp to the surface instead
     * of wrapping a negative rectangle into a full-screen one.  A rectangle
     * that ends up empty clears nothing, which is what GL specifies. */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w > surface_w - x) w = surface_w - x;
    if (h > surface_h - y) h = surface_h - y;
    if (w < 0) w = 0;
    if (h < 0) h = 0;

    rsxSetScissor(ctx, (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h);

    w8k_clear_rect[0] = w;
    w8k_clear_rect[1] = h;
    w8k_clear_rect[2] = x;
    w8k_clear_rect[3] = y;
    w8k_last_clear_scissored = 1;
}

void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.clear_color_f[0] = r;
    ps3gl.rs.clear_color_f[1] = g;
    ps3gl.rs.clear_color_f[2] = b;
    ps3gl.rs.clear_color_f[3] = a;
    ps3gl.rs.clear_color = ps3gl_pack_clear_color(r, g, b, a);
}

void glClearDepth(GLclampd depth)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.clear_depth = (float)depth;
}

void glClearStencil(GLint s)
{
    if (!ps3gl_ptr) return;
    ps3gl.rs.clear_stencil = (uint32_t)s;
}

void glClear(GLbitfield mask)
{
    gcmContextData *ctx;
    uint32_t caps = 0;

    if (!ps3gl_ptr) return;

    /* A pending immediate-mode batch must be in the FIFO before the clear. */
    ps3gl_flush_imm();

    ctx = ps3gl_get_ctx();
    ps3gl.stats.clear_calls++;

    if (mask & GL_COLOR_BUFFER_BIT)   caps |= GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A;
    if (mask & GL_DEPTH_BUFFER_BIT)   caps |= GCM_CLEAR_Z;
    if (mask & GL_STENCIL_BUFFER_BIT) caps |= GCM_CLEAR_S;

    if (!ctx || !caps) return;

    ps3gl_fifo_guard("clear");
    ps3gl_fifo_trace("clear");

    /* GL's clear is clipped by the scissor rectangle; the RSX clear is too,
     * but only through the scissor register (see above). */
    ps3gl_set_clear_scissor(ctx);
    w8k_frame_check();
    w8k_clears++;
    if (w8k_last_clear_scissored) w8k_clear_scissored++;
    w8k_rec('C', w8k_clear_rect[0], w8k_clear_rect[1],
            w8k_clear_rect[2], w8k_clear_rect[3], w8k_last_clear_scissored);
    if (w8k_n > 0) w8k_ev[w8k_n - 1].e = (short)caps;

    rsxSetClearColor(ctx, ps3gl.rs.clear_color);
    /* Z24S8 packed into one word: depth in the top 24 bits, stencil in the low
     * 8 (halo-ps3-port/src/ps3_video.c:296 clears 0xffffff00). */
    rsxSetClearDepthStencil(ctx,
                            ((uint32_t)(ps3gl.rs.clear_depth * 0xFFFFFF) << 8)
                            | (ps3gl.rs.clear_stencil & 0xFF));
    rsxClearSurface(ctx, caps);
}

void glDrawBuffer(GLenum mode)
{
    (void)mode;
}

void glFinish(void)
{
    if (!ps3gl_ptr) return;
    ps3gl_wait_idle(ps3gl_get_ctx());
}

void glFlush(void)
{
    if (!ps3gl_ptr) return;
    ps3gl_flush_imm();
}

/* ---------------------------------------------------------------- */
/* Fog                                                              */
/* ---------------------------------------------------------------- */
/* AC: rendergl.cpp gl_init() sets GL_LINEAR + density once, and glView() sets
 * start/end and colour every frame from the map's `fog` / `fogcolour`
 * (rendergl.cpp:1856-1860), plus a water variant while the camera is under the
 * surface.
 *
 * These values are now *applied* (W8-S1), not just recorded: the fog models the
 * fragment programs in src/ps3gl/shaders/ read is
 *
 *     TEXCOORD2.x   eye-space distance, written by q3_vp.vcg as clip w
 *     fog_params    (start, end, enabled)  -- this block
 *     fog_color     GL_FOG_COLOR           -- this block
 *
 * and `f` = saturate((eyeZ - start) / (end - start)) * enabled, with the final
 * colour lerped to fog_color.  Every setter below therefore has to raise the
 * matching fog_dirty bit, which is what actually pushes the value to a program
 * (ps3gl_shaders.c:ps3gl_apply_shader()); without it a mid-frame change -- the
 * underwater switch is exactly that -- would not arrive until the next program
 * switch.
 *
 * GL_FOG_MODE is tracked for glGetFloatv but the shaders implement GL_LINEAR
 * only.  That is not a limitation for AC: `gl_init()` is the single place that
 * sets the mode and it sets GL_LINEAR, so an EXP/EXP2 value can only come from
 * code that does not exist here. */

void glFogf(GLenum pname, GLfloat param)
{
    if (!ps3gl_ptr) return;
    switch (pname) {
    case GL_FOG_DENSITY: ps3gl.fog.density = param; break;
    case GL_FOG_START:   ps3gl.fog.start   = param; ps3gl.fog_dirty |= 2u; break;
    case GL_FOG_END:     ps3gl.fog.end     = param; ps3gl.fog_dirty |= 2u; break;
    case GL_FOG_MODE:    ps3gl.fog.mode    = (GLenum)(GLint)param; break;
    default: break;
    }
}

void glFogi(GLenum pname, GLint param)
{
    glFogf(pname, (GLfloat)param);
}

void glFogfv(GLenum pname, const GLfloat *params)
{
    int i;
    if (!ps3gl_ptr || !params) return;
    if (pname == GL_FOG_COLOR) {
        for (i = 0; i < 4; i++)
            ps3gl.fog.color[i] = params[i];
        ps3gl.fog_dirty |= 1u;
        return;
    }
    glFogf(pname, params[0]);
}

/* AC never enables texture-coordinate generation (grep: no GL_TEXTURE_GEN_*),
 * so this only has to exist and remember the mode for a readback. */
void glTexGeni(GLenum coord, GLenum pname, GLint param)
{
    (void)coord; (void)pname; (void)param;
}

/* ---------------------------------------------------------------- */
/* Queries                                                          */
/* ---------------------------------------------------------------- */

const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR:     return (const GLubyte *)"AC-PS3";
    case GL_RENDERER:   return (const GLubyte *)"ps3gl (RSX/GCM)";
    case GL_VERSION:    return (const GLubyte *)"1.5 ps3gl";
    case GL_EXTENSIONS: return (const GLubyte *)ps3gl_extension_string;
    default:            return (const GLubyte *)"";
    }
}

void glGetIntegerv(GLenum pname, GLint *params)
{
    if (!params || !ps3gl_ptr) return;

    switch (pname) {
    case GL_MAX_TEXTURE_SIZE:       params[0] = 4096; break;
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: params[0] = 16; break;   /* r103 */
    case GL_MAX_TEXTURE_UNITS_ARB:  params[0] = PS3GL_MAX_TMUS; break;
    case GL_MAX_LIGHTS:             params[0] = 0; break;
    case GL_DEPTH_BITS:             params[0] = 24; break;
    case GL_STENCIL_BITS:           params[0] = 8; break;
    case GL_RED_BITS:
    case GL_GREEN_BITS:
    case GL_BLUE_BITS:
    case GL_ALPHA_BITS:             params[0] = 8; break;
    case GL_PACK_ALIGNMENT:         params[0] = ps3gl.pixel_pack; break;
    case GL_UNPACK_ALIGNMENT:       params[0] = ps3gl.pixel_unpack; break;
    case GL_VIEWPORT:
        params[0] = ps3gl.rs.vp_x;
        params[1] = ps3gl.rs.vp_y;
        params[2] = ps3gl.rs.vp_w;
        params[3] = ps3gl.rs.vp_h;
        break;
    case GL_SCISSOR_BOX:
        params[0] = ps3gl.rs.scissor_x;
        params[1] = ps3gl.rs.scissor_y;
        params[2] = ps3gl.rs.scissor_w;
        params[3] = ps3gl.rs.scissor_h;
        break;
    case GL_MAX_VIEWPORT_DIMS:
        params[0] = (GLint)ps3gl.screen_w;
        params[1] = (GLint)ps3gl.screen_h;
        break;
    case GL_STENCIL_WRITEMASK:      params[0] = (GLint)ps3gl.rs.stencil_write_mask; break;
    default:                        params[0] = 0; break;
    }
}

void glGetBooleanv(GLenum pname, GLboolean *params)
{
    GLint v = 0;
    if (!params || !ps3gl_ptr) return;

    switch (pname) {
    case GL_DEPTH_WRITEMASK:   params[0] = ps3gl.rs.depth_mask ? GL_TRUE : GL_FALSE; return;
    case GL_COLOR_WRITEMASK:
        params[0] = ps3gl.rs.color_mask_r ? GL_TRUE : GL_FALSE;
        params[1] = ps3gl.rs.color_mask_g ? GL_TRUE : GL_FALSE;
        params[2] = ps3gl.rs.color_mask_b ? GL_TRUE : GL_FALSE;
        params[3] = ps3gl.rs.color_mask_a ? GL_TRUE : GL_FALSE;
        return;
    default: break;
    }
    glGetIntegerv(pname, &v);
    params[0] = v ? GL_TRUE : GL_FALSE;
}

GLenum glGetError(void)
{
    return GL_NO_ERROR;   /* no error queue: every entry point validates in place */
}

void glPixelStorei(GLenum pname, GLint param)
{
    if (!ps3gl_ptr) return;
    if (pname == GL_PACK_ALIGNMENT)        ps3gl.pixel_pack = param;
    else if (pname == GL_UNPACK_ALIGNMENT) ps3gl.pixel_unpack = param;
}
