/*
 * glshim_test.c -- host (PS3GL_HOST_NULL) test for the ps3gl fixed-function
 * front end, replaying a synthetic AssaultCube frame.
 *
 * What is actually verified, in the order it runs:
 *   1. ortho + perspective matrix construction (values, not just no-crash)
 *   2. the MVP the vertex program would consume, by transforming a known point
 *      through proj*modelview and comparing against an analytic result
 *   3. push/pop stack depth and restore
 *   4. a textured quad with texenv MODULATE  -> 1 batch, 4 verts, key modulate
 *   5. a dual-TMU lightmap pass (MODULATE2)   -> key dual_modulate
 *   6. AC's overbright setuptmu(0,"T * P x 2") -> key overbright2x, and again
 *      with the *dirty* Arg2 the engine really leaves behind (the state that
 *      signed as 00000000aa42c1a1 on RPCS3 and flattened every world batch)
 *   7. AC's water reflection texenv pair -> key interp_refl
 *   8. alpha-blended particles with AC's explosion texenv pair
 *      (setuptmu(0,"C * T","= Ca") + setuptmu(1,"P * Ta x 4")) -> key mod_alpha
 *   9. scissor + blend state land in the GL state block
 *  10. the GL_TEXTURE projective matrix is applied to emitted texcoords
 *  11. a display list records a draw and replays it
 *  12. glReadPixels fills the caller's buffer
 *  13. frame counters (batches, verts, ring bytes, peak batch)
 *
 * Build + run: tools/tests/glshim_test.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* Deliberately reproduce src/platform.h's include dance from the AC side, so the
 * include-path shadow (§8.1 of docs/renderer-architecture.md) is exercised, not
 * just described: <SDL/SDL_opengl.h> must resolve to src/ps3gl/include's shadow. */
#define GL_GLEXT_LEGACY
#define __glext_h__
#include <SDL/SDL_opengl.h>
#undef __glext_h__
#include <GL/glext.h>

#include "ps3gl.h"

/* The ten entry points rendergl.cpp:gl_checkextensions() resolves at startup,
 * declared exactly the way AC declares them. If a typedef or prototype were
 * missing from the drop-in headers, this block would not compile. */
static PFNGLACTIVETEXTUREARBPROC       p_glActiveTexture;
static PFNGLCLIENTACTIVETEXTUREARBPROC p_glClientActiveTexture;
static PFNGLMULTITEXCOORD2FARBPROC     p_glMultiTexCoord2f;
static PFNGLMULTITEXCOORD3FARBPROC     p_glMultiTexCoord3f;
static PFNGLMULTIDRAWARRAYSEXTPROC     p_glMultiDrawArrays;
static PFNGLMULTIDRAWELEMENTSEXTPROC   p_glMultiDrawElements;
static PFNGLDRAWRANGEELEMENTSEXTPROC   p_glDrawRangeElements;
static PFNGLACTIVESTENCILFACEEXTPROC   p_glActiveStencilFace;
static PFNGLSTENCILOPSEPARATEATIPROC   p_glStencilOpSeparate;
static PFNGLSTENCILFUNCSEPARATEATIPROC p_glStencilFuncSeparate;

static int check_proc_addresses(void)
{
    int n = 0;
    p_glActiveTexture       = (PFNGLACTIVETEXTUREARBPROC)      ps3gl_GetProcAddress("glActiveTextureARB");
    p_glClientActiveTexture = (PFNGLCLIENTACTIVETEXTUREARBPROC)ps3gl_GetProcAddress("glClientActiveTextureARB");
    p_glMultiTexCoord2f     = (PFNGLMULTITEXCOORD2FARBPROC)    ps3gl_GetProcAddress("glMultiTexCoord2fARB");
    p_glMultiTexCoord3f     = (PFNGLMULTITEXCOORD3FARBPROC)    ps3gl_GetProcAddress("glMultiTexCoord3fARB");
    p_glMultiDrawArrays     = (PFNGLMULTIDRAWARRAYSEXTPROC)    ps3gl_GetProcAddress("glMultiDrawArraysEXT");
    p_glMultiDrawElements   = (PFNGLMULTIDRAWELEMENTSEXTPROC)  ps3gl_GetProcAddress("glMultiDrawElementsEXT");
    p_glDrawRangeElements   = (PFNGLDRAWRANGEELEMENTSEXTPROC)  ps3gl_GetProcAddress("glDrawRangeElementsEXT");
    p_glActiveStencilFace   = (PFNGLACTIVESTENCILFACEEXTPROC)  ps3gl_GetProcAddress("glActiveStencilFaceEXT");
    p_glStencilOpSeparate   = (PFNGLSTENCILOPSEPARATEATIPROC)  ps3gl_GetProcAddress("glStencilOpSeparateATI");
    p_glStencilFuncSeparate = (PFNGLSTENCILFUNCSEPARATEATIPROC)ps3gl_GetProcAddress("glStencilFuncSeparateATI");

    n += p_glActiveTexture != NULL;
    n += p_glClientActiveTexture != NULL;
    n += p_glMultiTexCoord2f != NULL;
    n += p_glMultiTexCoord3f != NULL;
    n += p_glMultiDrawArrays != NULL;
    n += p_glMultiDrawElements != NULL;
    n += p_glDrawRangeElements != NULL;
    n += p_glActiveStencilFace != NULL;
    n += p_glStencilOpSeparate != NULL;
    n += p_glStencilFuncSeparate != NULL;
    return n;
}

static int g_failures = 0;
static int g_checks = 0;

static void check(int cond, const char *what)
{
    g_checks++;
    if (!cond) {
        printf("  FAIL  %s\n", what);
        g_failures++;
    } else {
        printf("  ok    %s\n", what);
    }
    /* ps3gl_log() writes to stderr: flush stdout so a merged run reads in order. */
    fflush(stdout);
}

static int nearf(float a, float b, float eps)
{
    return fabsf(a - b) <= eps;
}

static void checkf(const char *what, float got, float want, float eps)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "%s (got %.6f want %.6f)", what, got, want);
    check(nearf(got, want, eps), buf);
}

/* Column-major clip = M * v, the convention ps3gl stores matrices in. */
static void transform(const float *m, const float *v, float *out)
{
    out[0] = m[0] * v[0] + m[4] * v[1] + m[8]  * v[2] + m[12] * v[3];
    out[1] = m[1] * v[0] + m[5] * v[1] + m[9]  * v[2] + m[13] * v[3];
    out[2] = m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14] * v[3];
    out[3] = m[3] * v[0] + m[7] * v[1] + m[11] * v[2] + m[15] * v[3];
}

/* ps3gl_get_mvp() is the transposed (row-major) MVP for the RSX constant block:
 * undo that so the test compares against GL-side column-major math. */
static void mvp_column_major(float *out)
{
    const float *m = ps3gl_get_mvp();
    int r, c;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            out[c * 4 + r] = m[r * 4 + c];
}

static void make_texture(const char *label, GLuint *name_out, int size, int rgba)
{
    unsigned char *pixels = (unsigned char *)malloc((size_t)size * size * (rgba ? 4 : 3));
    int i;

    for (i = 0; i < size * size * (rgba ? 4 : 3); i++)
        pixels[i] = (unsigned char)(i * 37 + 11);

    glGenTextures(1, name_out);
    glBindTexture(GL_TEXTURE_2D, *name_out);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0,
                 rgba ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, pixels);
    free(pixels);
    printf("  ..    %s: texture %u (%dx%d)\n", label, (unsigned)*name_out, size, size);
}

/* One textured quad, as rendertext.cpp/renderhud.cpp emit them. */
static void quad(float x, float y, float w, float h)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex2f(x, y);
    glTexCoord2f(1.0f, 0.0f); glVertex2f(x + w, y);
    glTexCoord2f(1.0f, 1.0f); glVertex2f(x + w, y + h);
    glTexCoord2f(0.0f, 1.0f); glVertex2f(x, y + h);
    glEnd();
}

/* ---- wave-4 security regressions: an independent model of the sizing rules ---- */

/* Level dimensions the way texture.cpp:uploadtexture and the shim both define
 * them: halve, never below 1. Written out again here on purpose -- the test must
 * not borrow the implementation it is checking. */
static int ref_level_dim(int d, int level)
{
    int v = d >> level;
    return v < 1 ? 1 : v;
}

/* Row pitch of a linear mip chain.
 *
 * W8-S4 changed this model on purpose.  A GCM_TEXTURE_FORMAT_LIN pyramid is
 * described to the RSX by ONE width/height/pitch/offset, and the hardware finds
 * level N at base + pitch * (h0 + h1 + ... + h(N-1)): every level keeps level
 * 0's pitch and only its row count shrinks.  The shim used to pack the levels
 * tightly (level N at base + sum(w_i*h_i*4)), which matches the hardware rule for
 * level 1 only -- levels >= 2 were read from past the block, which is the flat
 * menu panel of W8-S2 and the pale-blue minified surfaces of W8-S4.  The three
 * checks below that pinned the tight model are therefore restated against the
 * base-pitch model (build-ps3-logs/w8s4/REPORT.md §4). */
static unsigned long long ref_chain_pitch(int w)
{
    return (unsigned long long)w * 4u;
}

/* Bytes of one level's slot: the base pitch times that level's rows. */
static unsigned long long ref_level_slot(int w, int h, int level)
{
    return ref_chain_pitch(w) * (unsigned long long)ref_level_dim(h, level);
}

/* Sum of the level slots above `level` (the byte offset level `level` starts at). */
static unsigned long long ref_level_offset(int w, int h, int level)
{
    unsigned long long off = 0;
    int i;
    for (i = 0; i < level; i++)
        off += ref_level_slot(w, h, i);
    return off;
}

/* The TIGHT model the shim used before W8-S4 (level N at the sum of preceding
 * w_i*h_i*4).  Kept so the wave-4 out-of-bounds finding can still be replayed
 * arithmetically, and so the padded size can be compared against it. */
static unsigned long long ref_tight_offset(int w, int h, int level)
{
    unsigned long long off = 0;
    int i;
    for (i = 0; i < level; i++)
        off += (unsigned long long)ref_level_dim(w, i) *
               (unsigned long long)ref_level_dim(h, i) * 4u;
    return off;
}

/* The chain size the OLD glTexImage2D allocated: raw shifts, so a level whose
 * width or height has reached 0 contributes nothing. Kept to show, arithmetically,
 * why a non-square mipmapped upload used to write past its block. */
static unsigned long long ref_legacy_chain_bytes(int w, int h)
{
    unsigned long long total = 0;
    int i;
    for (i = 0; ; i++) {
        int lw = w >> i, lh = h >> i;
        total += (unsigned long long)lw * (unsigned long long)lh * 4u;
        if (lw <= 1 && lh <= 1) break;
        if (i > 16) break;
    }
    return total;
}

static int ref_mip_levels(int w, int h)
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

/* Fill a level's source image with one colour derived from the level index, so a
 * written texel can be attributed to the level that was supposed to write it. */
static unsigned char *level_source(int w, int h, int level)
{
    unsigned char *src = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    int i, n = w * h * 4;
    for (i = 0; i < n; i += 4) {
        src[i + 0] = (unsigned char)level;
        src[i + 1] = (unsigned char)level;
        src[i + 2] = (unsigned char)level;
        src[i + 3] = 0xFF;
    }
    return src;
}

/* The word a texture level's first texel must hold: the RSX A8R8G8B8 *texel*
 * order, which is the colour-surface order -- bytes A,R,G,B, i.e. 0xAARRGGBB --
 * and NOT the vertex-attribute order ps3gl_pack_color_ub() produces.
 *
 * W8-O settled this with the known-colour texture leg of `ps3glprobe 2` (a 64x64
 * texture with pure red/green/blue/white columns over the finished frame, dumped
 * by ps3shot): with the attribute order the sampler returned #0000ff / #ff00ff /
 * #00ffff for red / green / blue, i.e. it decoded byte 0 as *alpha*, so an
 * opaque texel's alpha byte became the blue output.  That is the whole "world is
 * 2-3x bright and blue-weighted" symptom (ac_desert 79.7/83.8/197.1).  With this
 * order the same probe reads #ff0000 / #00ff00 / #0000ff.  W7-A's revert blamed
 * a black-frame measurement from a wave in which the world drew no pixels at
 * all.  build-ps3-logs/w8o/REPORT.md. */
static uint32_t level_texel(int level)
{
    return ((uint32_t)255u << 24) | ((uint32_t)(uint8_t)level << 16) |
           ((uint32_t)(uint8_t)level << 8) | (uint32_t)(uint8_t)level;
}

/* Upload level 0 plus the rest of the chain of a w x h image, one glTexImage2D
 * per level, exactly as texture.cpp:uploadtexture does. */
static void upload_whole_chain(GLuint tex, int w, int h, int *levels_out)
{
    int levels = ref_mip_levels(w, h);
    int level;

    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);

    for (level = 0; level < levels; level++) {
        int lw = ref_level_dim(w, level), lh = ref_level_dim(h, level);
        unsigned char *src = level_source(lw, lh, level);
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, lw, lh, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, src);
        free(src);
    }
    if (levels_out) *levels_out = levels;
}

int main(void)
{
    GLuint tex0 = 0, tex1 = 0;
    float m[16];
    float v[4], clip[4];
    ps3gl_stats_t after_quad;
    const ps3gl_vertex_t *first_vertex;
    GLuint list;
    unsigned char readback[4 * 4 * 3];

    printf("ps3gl host-null test (PS3GL_HOST_NULL)\n");
    printf("-------------------------------------\n");

    /* ------------------------------------------------------------ */
    /* 1. init                                                       */
    /* ------------------------------------------------------------ */
    if (!ps3gl_init(NULL, 1280, 720)) {
        printf("FATAL: ps3gl_init failed\n");
        return 1;
    }
    check(check_proc_addresses() == 10,
          "all 10 extension entry points resolve through ps3gl_GetProcAddress");
    check(glGetString(GL_EXTENSIONS) != NULL, "extension string present");
    {
        const char *exts = (const char *)glGetString(GL_EXTENSIONS);
        check(strstr(exts, "GL_ARB_texture_env_combine") != NULL,
              "advertises ARB_texture_env_combine (AC's overbright gate)");
        check(strstr(exts, "GL_ARB_multitexture") != NULL,
              "advertises ARB_multitexture (AC's water/particle gate)");
        check(strstr(exts, "GL_ARB_fragment_program") == NULL,
              "does not advertise ARB_fragment_program (water stays gated)");
    }
    /* W8-N pinned check: ps3gl_begin_frame() must re-arm *every* raster state
     * group.  ps3gl_apply_states() only emits a register when its field changed,
     * so a group marked clean at the end of one frame is never re-sent in the
     * next -- and if the hardware's copy of that register drifted (a dropped
     * command, a group the client never touched again), every fragment of the
     * new frame is rejected by a test the shim believes is disabled.  That is
     * what made 1450 array draws a frame produce the clear colour alone (W8-N). */
    ps3gl.dirty = 0;   /* what the end of a frame leaves behind */
    ps3gl_begin_frame();
    check(ps3gl.dirty == PS3GL_DIRTY_ALL,
          "begin_frame re-arms every raster state group (W8-N frame resync)");
    check(ps3gl_matrix_depth(GL_MODELVIEW) == 0, "modelview stack starts at depth 0");
    check(ps3gl_matrix_depth(GL_PROJECTION) == 0, "projection stack starts at depth 0");

    /* ------------------------------------------------------------ */
    /* 2. HUD ortho, as rendergl.cpp:repaint() sets it up            */
    /* ------------------------------------------------------------ */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 1280.0, 720.0, 0.0, -1.0, 1.0);
    memcpy(m, ps3gl_matrix_current(GL_PROJECTION), sizeof(m));
    checkf("ortho[0] = 2/(r-l)", m[0], 2.0f / 1280.0f, 1e-6f);
    checkf("ortho[5] = 2/(t-b)", m[5], 2.0f / (0.0f - 720.0f), 1e-6f);
    checkf("ortho[10] = -2/(f-n)", m[10], -1.0f, 1e-6f);
    checkf("ortho[12] = -(r+l)/(r-l)", m[12], -1.0f, 1e-6f);
    checkf("ortho[13] = -(t+b)/(t-b)", m[13], 1.0f, 1e-6f);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(100.0f, 50.0f, 0.0f);

    /* ------------------------------------------------------------ */
    /* 3. MVP: transform a known point through proj*modelview        */
    /* ------------------------------------------------------------ */
    ps3gl_apply_matrices();
    mvp_column_major(m);
    v[0] = 10.0f; v[1] = 20.0f; v[2] = 0.0f; v[3] = 1.0f;
    transform(m, v, clip);
    checkf("clip.w (ortho, w=1)", clip[3], 1.0f, 1e-6f);
    /* world (110,70) -> ndc. AC's HUD ortho is (0,w,h,0), i.e. y grows downward
     * like screen space: x_ndc = 2x/w-1, y_ndc = 1-2y/h. */
    checkf("clip.x/ndc through MVP", clip[0] / clip[3], 2.0f * 110.0f / 1280.0f - 1.0f, 1e-5f);
    checkf("clip.y/ndc through MVP", clip[1] / clip[3], 1.0f - 2.0f * 70.0f / 720.0f, 1e-5f);

    /* ------------------------------------------------------------ */
    /* 4. perspective frustum, as rendergl.cpp:setupvideosize()      */
    /* ------------------------------------------------------------ */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0, 1.0, -1.0, 1.0, 0.1, 100.0);
    memcpy(m, ps3gl_matrix_current(GL_PROJECTION), sizeof(m));
    checkf("frustum[0]", m[0], 2.0f * 0.1f / 2.0f, 1e-6f);
    checkf("frustum[11]", m[11], -1.0f, 1e-6f);
    checkf("frustum[10]", m[10], -(100.0f + 0.1f) / (100.0f - 0.1f), 1e-5f);
    checkf("frustum[14]", m[14], -2.0f * 100.0f * 0.1f / (100.0f - 0.1f), 1e-5f);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -10.0f);
    ps3gl_apply_matrices();
    mvp_column_major(m);
    v[0] = 0.0f; v[1] = 0.0f; v[2] = 0.0f; v[3] = 1.0f;
    transform(m, v, clip);
    checkf("perspective clip.w = -z", clip[3], 10.0f, 1e-5f);
    /* z_ndc for a point at z=-10 with near .1 far 100 */
    checkf("perspective z_ndc", clip[2] / clip[3],
           (-(100.0f + 0.1f) / (100.0f - 0.1f) * -10.0f
            + -2.0f * 100.0f * 0.1f / (100.0f - 0.1f)) / 10.0f, 1e-5f);

    /* ------------------------------------------------------------ */
    /* 5. push / pop                                                 */
    /* ------------------------------------------------------------ */
    glPushMatrix();
    check(ps3gl_matrix_depth(GL_MODELVIEW) == 1, "push advances depth to 1");
    glTranslatef(5.0f, 0.0f, 0.0f);
    memcpy(m, ps3gl_matrix_current(GL_MODELVIEW), sizeof(m));
    checkf("translate after push", m[12], 5.0f, 1e-6f);
    checkf("translate after push (z kept)", m[14], -10.0f, 1e-6f);
    glPopMatrix();
    check(ps3gl_matrix_depth(GL_MODELVIEW) == 0, "pop restores depth 0");
    memcpy(m, ps3gl_matrix_current(GL_MODELVIEW), sizeof(m));
    checkf("pop restores translation", m[12], 0.0f, 1e-6f);

    /* A HUD-shaped frame again: ortho + identity modelview. */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, 1280.0, 720.0, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    /* ------------------------------------------------------------ */
    /* 6. textured quad, texenv MODULATE                             */
    /* ------------------------------------------------------------ */
    make_texture("diffuse", &tex0, 4, 1);
    glDisable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0_ARB);
    glBindTexture(GL_TEXTURE_2D, tex0);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    quad(0.0f, 0.0f, 64.0f, 64.0f);

    after_quad = *ps3gl_stats();
    check(after_quad.flushes == 1, "quad produced exactly 1 batch");
    check(after_quad.verts == 4, "quad produced exactly 4 verts");
    check(!strcmp(ps3gl_shader_name_current(), "modulate"), "quad selected the modulate program");
    check(after_quad.texenv_keys[1] == 1, "modulate key counted once");
    first_vertex = (const ps3gl_vertex_t *)(ps3gl.vring.base +
                    (size_t)ps3gl.vring.cur_seg * ps3gl.vring.seg_capacity);
    checkf("first emitted vertex x", first_vertex->x, 0.0f, 1e-6f);
    checkf("first emitted vertex u0", first_vertex->u0, 0.0f, 1e-6f);
    check(first_vertex->color == 0xFFFFFFFFu, "vertex color packs to A8R8G8B8 0xFFFFFFFF");

    /* ------------------------------------------------------------ */
    /* 7. dual-TMU lightmap pass (MODULATE2)                         */
    /* ------------------------------------------------------------ */
    make_texture("lightmap", &tex1, 4, 0);
    glActiveTexture(GL_TEXTURE1_ARB);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex1);
    /* TMU1 = GL_MODULATE(TEXTURE, PREVIOUS): "P * T", the classic lightmap stage */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glActiveTexture(GL_TEXTURE0_ARB);
    glClientActiveTexture(GL_TEXTURE1_ARB);
    glActiveTexture(GL_TEXTURE0_ARB);
    /* supply tc1 through the multi-texcoord path, as varray.h does */
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0.5f, 0.5f);
    glBegin(GL_TRIANGLE_STRIP);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0.0f, 0.0f); glTexCoord2f(0.0f, 0.0f); glVertex2f(0.0f, 0.0f);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 1.0f, 0.0f); glTexCoord2f(1.0f, 0.0f); glVertex2f(128.0f, 0.0f);
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0.0f, 1.0f); glTexCoord2f(0.0f, 1.0f); glVertex2f(0.0f, 128.0f);
    glEnd();

    check(!strcmp(ps3gl_shader_name_current(), "dual_modulate"),
          "dual-TMU lightmap pass selected dual_modulate (tex0*tex1)");
    check(ps3gl_stats()->texenv_keys[7] == 1, "dual_modulate key counted once");
    check(ps3gl_stats()->verts == 4 + 3, "strip added 3 verts");
    check(ps3gl_stats()->flushes == 2, "two batches so far");

    glActiveTexture(GL_TEXTURE1_ARB);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0_ARB);

    /* ------------------------------------------------------------ */
    /* 8. AC's overbright world pass: setuptmu(0, "T * P x 2")       */
    /* ------------------------------------------------------------ */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB_ARB, GL_CONSTANT_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 2);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_ALPHA_ARB, GL_CONSTANT_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_ALPHA_SCALE, 1);

    glColor4f(0.25f, 0.25f, 0.25f, 1.0f);
    quad(0.0f, 0.0f, 32.0f, 32.0f);
    check(!strcmp(ps3gl_shader_name_current(), "overbright2x"),
          "AC setuptmu(0,\"T * P x 2\") resolved to overbright2x");
    /* W8-O: the x2 lives in the program (ac_fp_overbright2x bakes it as a
     * literal), so the CPU must NOT fold it into the vertex colour as well --
     * that would double the factor, and folding it into an 8-bit attribute also
     * clamps at 1.0 before the texture multiply.  ps3gl_rs_scale_rgb() therefore
     * answers 1.0 while the overbright program is available. */
    checkf("no CPU fold when the program bakes the x2", ps3gl_rs_scale_rgb(),
           1.0f, 1e-6f);
    check(ps3gl.overbright_in_shader == 1,
          "ac_fp_overbright2x is the loaded overbright program");
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    /* ------------------------------------------------------------ */
    /* 8b. the world pass as the *engine* actually leaves it          */
    /* ------------------------------------------------------------ */
    /* texture.cpp:parsetmufunc() only writes the sources and operands its string
     * names, and setuptmu() commits what changed -- so TMU0's Arg2 is whatever
     * the last setuptmu() left there.  water.cpp:167 ("T , K @ Ca") leaves
     * PRIMARY/SRC_ALPHA, and the world pass that follows ("T * P x 2") then
     * signs as sig0=00000000aa42c1a1: MODULATE{TEXTURE,PREVIOUS,PRIMARY}
     * {SRC_COLOR,SRC_COLOR,SRC_ALPHA} x2.  No registry row matched it, every
     * world batch of every map drew with plain modulate (no overbright) and the
     * picture was flat on RPCS3 (docs/renderer-integration.md §13.1).
     *
     * The state below is exactly that signature; Arg2 is dead for MODULATE and
     * must not take part in the lookup. */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB_ARB, GL_PRIMARY_COLOR_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 2);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_ALPHA_ARB, GL_CONSTANT_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_ALPHA_SCALE, 1);

    quad(0.0f, 0.0f, 48.0f, 48.0f);
    check(!strcmp(ps3gl_shader_name_current(), "overbright2x"),
          "the engine's real world state (dirty Arg2, sig aa42c1a1) resolves to overbright2x");
    check(ps3gl_stats()->texenv_unknown == 0,
          "the engine's real world state is not a texenv fallback");

    /* ------------------------------------------------------------ */
    /* 8b2. the same signature with the offending leftover *absent*,  */
    /*      so a future change cannot fix one and break the other     */
    /* ------------------------------------------------------------ */
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB_ARB, GL_CONSTANT_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB_ARB, GL_SRC_COLOR);
    quad(0.0f, 0.0f, 48.0f, 48.0f);
    check(!strcmp(ps3gl_shader_name_current(), "overbright2x"),
          "the clean world state still resolves to overbright2x");

    /* ------------------------------------------------------------ */
    /* 8c. water reflection pair (water.cpp:167 + TMU1 "P , T @ C~a") */
    /* ------------------------------------------------------------ */
    /* TMU0 "T , K @ Ca" with the alpha half "Ka * P~a" */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_INTERPOLATE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_CONSTANT_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB_ARB, GL_PRIMARY_COLOR_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_ARB, GL_CONSTANT_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_ALPHA_ARB, GL_ONE_MINUS_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_ALPHA_SCALE, 1);

    /* TMU1 "P , T @ C~a" */
    glActiveTexture(GL_TEXTURE1_ARB);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_INTERPOLATE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB_ARB, GL_PRIMARY_COLOR_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB_ARB, GL_ONE_MINUS_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 1);
    glActiveTexture(GL_TEXTURE0_ARB);

    quad(0.0f, 0.0f, 16.0f, 16.0f);
    check(!strcmp(ps3gl_shader_name_current(), "interp_refl"),
          "water reflection texenv pair resolved to interp_refl");

    glActiveTexture(GL_TEXTURE1_ARB);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    /* ------------------------------------------------------------ */
    /* 9. alpha-blended particles + AC explosion texenv pair         */
    /* ------------------------------------------------------------ */
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1.0f, 0.5f, 0.25f, 0.75f);

    /* setuptmu(0,"C * T","= Ca") */
    glActiveTexture(GL_TEXTURE0_ARB);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PRIMARY_COLOR_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_ARB, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_ARB, GL_PRIMARY_COLOR_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_ARB, GL_SRC_ALPHA);

    glActiveTexture(GL_TEXTURE1_ARB);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex1);
    /* setuptmu(1,"P * Ta x 4","Pa * Ta x 4") */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 4);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_ALPHA_SCALE, 4);
    glActiveTexture(GL_TEXTURE0_ARB);

    quad(100.0f, 100.0f, 16.0f, 16.0f);
    check(!strcmp(ps3gl_shader_name_current(), "mod_alpha"),
          "AC explosion texenv pair resolved to mod_alpha");

    /* ------------------------------------------------------------ */
    /* 10. scissor + blend state                                     */
    /* ------------------------------------------------------------ */
    glEnable(GL_SCISSOR_TEST);
    glScissor(10, 20, 100, 200);
    check(ps3gl.rs.scissor_enable == 1, "scissor enabled");
    check(ps3gl.rs.scissor_x == 10 && ps3gl.rs.scissor_y == 20, "scissor origin stored");
    check(ps3gl.rs.scissor_w == 100 && ps3gl.rs.scissor_h == 200, "scissor size stored");
    check(ps3gl.rs.blend_enable == 1, "blend enabled");
    check(ps3gl.rs.blend_src == 0x12 && ps3gl.rs.blend_dst == 0x13,
          "glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA) mapped to GCM factors");
    glDisable(GL_SCISSOR_TEST);

    /* ------------------------------------------------------------ */
    /* 11. GL_TEXTURE matrix applied to emitted texcoords (water)    */
    /* ------------------------------------------------------------ */
    ps3gl_begin_frame();   /* fresh ring: vertex 0 is the next quad's first vertex */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE1_ARB);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0_ARB);
    glBindTexture(GL_TEXTURE_2D, tex0);

    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glScalef(0.5f, 0.25f, 1.0f);
    glMatrixMode(GL_MODELVIEW);
    glBegin(GL_QUADS);
    glTexCoord2f(2.0f, 4.0f); glVertex2f(0.0f, 0.0f);
    glTexCoord2f(2.0f, 4.0f); glVertex2f(1.0f, 0.0f);
    glTexCoord2f(2.0f, 4.0f); glVertex2f(1.0f, 1.0f);
    glTexCoord2f(2.0f, 4.0f); glVertex2f(0.0f, 1.0f);
    glEnd();
    first_vertex = (const ps3gl_vertex_t *)(ps3gl.vring.base +
                    (size_t)ps3gl.vring.cur_seg * ps3gl.vring.seg_capacity);
    checkf("texture matrix scaled u0 by 0.5", first_vertex->u0, 1.0f, 1e-6f);
    checkf("texture matrix scaled v0 by 0.25", first_vertex->v0, 1.0f, 1e-6f);
    check(ps3gl_matrix_depth(GL_TEXTURE) == 0, "texture matrix stack depth 0");
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);

    /* Overbright folding: 0.25 grey with RGB_SCALE 2 must land as 0x80808080 on
     * the emitted vertex, not 0x40404040. */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA_ARB, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_ARB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_ARB, GL_PREVIOUS_ARB);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_ALPHA_ARB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 2);
    glColor4f(0.25f, 0.25f, 0.25f, 1.0f);
    {
        /* Ring allocations are 128-byte aligned, so the next batch does not start
         * immediately after the previous one: take the head before drawing. */
        uint32_t next_off = ps3gl.vring.head;
        const ps3gl_vertex_t *ov;
        char buf[160];

        quad(0.0f, 0.0f, 8.0f, 8.0f);
        ov = (const ps3gl_vertex_t *)(ps3gl.vring.base +
             (size_t)ps3gl.vring.cur_seg * ps3gl.vring.seg_capacity + next_off);
        /* 0x404040ff, not 0x808080ff: the vertex colour is emitted unmodified
         * and the bound program multiplies by 2 in the fragment (W8-O).  The
         * old expectation pinned the CPU fold, which darkened every vertex
         * colour above 0.5 relative to desktop GL. */
        snprintf(buf, sizeof(buf),
                 "vertex color is emitted unscaled for overbright2x "
                 "(0x%08x, want 0x404040ff)", ov->color);
        check(ov->color == 0x404040FFu, buf);
    }
    check(ps3gl_stats()->texenv_unknown == 0, "no texenv fallbacks in this frame");
    glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 1);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);

    /* ------------------------------------------------------------ */
    /* 12. display list: compile a draw, replay it                   */
    /* ------------------------------------------------------------ */
    {
        static const float verts[8] = { 0, 0, 32, 0, 32, 32, 0, 32 };
        static const unsigned short idx[6] = { 0, 1, 2, 0, 2, 3 };
        unsigned int before = ps3gl_stats()->list_draws;
        unsigned int arrays_before = ps3gl_stats()->array_draws;

        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FLOAT, 8, verts);
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);

        list = glGenLists(1);
        check(list != 0, "glGenLists returns a name");
        glNewList(list, GL_COMPILE);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        glEndList();
        check(ps3gl.lists[list - 1].ncmds == 1, "display list recorded 1 command");
        check(ps3gl_stats()->array_draws == 0, "compilation did not draw");
        glCallList(list);
        check(ps3gl_stats()->list_draws == before + 1, "glCallList replayed the command");
        check(ps3gl_stats()->array_draws == arrays_before + 1,
              "replay went through the array path (1 batch)");
        glDeleteLists(list, 1);

        /* and the same geometry drawn directly still works */
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        check(ps3gl_stats()->array_draws == arrays_before + 2, "direct indexed draw counted");
        glDisableClientState(GL_VERTEX_ARRAY);
    }

    /* ------------------------------------------------------------ */
    /* 12b. R70: indexed world draws from one converted vertex set    */
    /* ------------------------------------------------------------ */
    {
        enum { NV = 500, NI = 1800 };
        static struct { float x, y, z, u, v; unsigned char c[4]; } va[NV + 16];   /* 16 spare so the old path can read the 'outside the set' index */
        static unsigned short i16[NI];
        static unsigned int i32[NI], bad32[12];
        unsigned int seed = 777u, d0, c0, b0, f0, d1, c1, b1, f1, arr0;
        int k, set, saved_w = ps3gl_widx, saved_c = ps3gl_wcheck;

#define RND2() (seed = seed * 1664525u + 1013904223u)
        for (k = 0; k < NV + 16; k++) {
            va[k].x = (float)(RND2() % 4096) / 8.0f; va[k].y = (float)(RND2() % 4096) / 8.0f; va[k].z = (float)(RND2() % 256) / 4.0f;
            va[k].u = (float)(RND2() % 64) / 64.0f; va[k].v = (float)(RND2() % 64) / 64.0f;
            va[k].c[0] = (unsigned char)(RND2() >> 24); va[k].c[1] = (unsigned char)(RND2() >> 24);
            va[k].c[2] = (unsigned char)(RND2() >> 24); va[k].c[3] = (unsigned char)(RND2() >> 24);
        }
        for (k = 0; k < NI; k++) { i32[k] = RND2() % NV; i16[k] = (unsigned short)i32[k]; }
        for (k = 0; k < 12; k++) bad32[k] = (unsigned int)(k < 11 ? k : NV + 5);   /* last index outside the set */
        glClientActiveTexture(GL_TEXTURE1_ARB);        /* earlier sections left unit 1 enabled: the world path uses unit 0 only */
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glClientActiveTexture(GL_TEXTURE0_ARB);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glVertexPointer(3, GL_FLOAT, (GLsizei)sizeof(va[0]), &va[0].x);
        glTexCoordPointer(2, GL_FLOAT, (GLsizei)sizeof(va[0]), &va[0].u);
        glColorPointer(4, GL_UNSIGNED_BYTE, (GLsizei)sizeof(va[0]), va[0].c);
        glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 2);

        ps3gl_widx = 1; ps3gl_wcheck = 1000;
        ps3gl_idxset_stats(&d0, &c0, &b0, &f0);
        arr0 = ps3gl_stats()->array_draws;
        set = ps3gl_idxset_begin(NV);
        check(set == 1, "idxset begin accepts the world layout");
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_INT, i32);
        glDrawElements(GL_TRIANGLES, NI, GL_UNSIGNED_SHORT, i16);
        glDrawElements(GL_QUADS, 1800, GL_UNSIGNED_INT, i32);
        glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_INT, bad32);     /* out of range: must fall back (and be refused) */
        ps3gl_idxset_end();
        ps3gl_idxset_stats(&d1, &c1, &b1, &f1);
        check(d1 - d0 == 3, "three in-range draws went through the set; the out-of-range one did not");
        check(c1 - c0 == 3 && b1 == b0, "set draws compared against the reference expansion with no mismatch");
        check(ps3gl_stats()->array_draws - arr0 == 4, "3 set draws + the 1 fallback draw counted as array draws");
        /* a draw after the set ended takes the old path */
        glDrawElements(GL_TRIANGLES, 30, GL_UNSIGNED_INT, i32);
        ps3gl_idxset_stats(&d1, &c1, &b1, &f1);
        check(d1 - d0 == 3, "draws after idxset_end use the ordinary expansion");
        /* widx=0 refuses the set */
        ps3gl_widx = 0;
        check(ps3gl_idxset_begin(NV) == 0, "widx=0: no set");
        ps3gl_widx = saved_w; ps3gl_wcheck = saved_c;
        glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE_ARB, 1);
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
    }

    /* ------------------------------------------------------------ */
    /* 13. glReadPixels (screenshot path)                            */
    /* ------------------------------------------------------------ */
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    memset(readback, 0, sizeof(readback));
    glReadPixels(0, 0, 4, 4, GL_RGB, GL_UNSIGNED_BYTE, readback);
    check(readback[0] == 0x20, "glReadPixels filled the caller's buffer (null build)");

    /* ------------------------------------------------------------ */
    /* 13b. fog: AC sets it every frame (rendergl.cpp:1036-1052)      */
    /* ------------------------------------------------------------ */
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_DENSITY, 0.25f);
    glFogi(GL_FOG_START, 64);
    glFogi(GL_FOG_END, 256);
    {
        const float fogc[4] = { 0.5f, 0.6f, 0.7f, 1.0f };
        float back[4];
        glFogfv(GL_FOG_COLOR, fogc);
        glEnable(GL_FOG);
        check(ps3gl.rs.depth_mask == 1, "state block still coherent after fog");
        check(ps3gl.fog.enabled == 1 && ps3gl.fog.mode == GL_LINEAR, "fog enabled, linear");
        checkf("fog start stored", ps3gl.fog.start, 64.0f, 1e-6f);
        checkf("fog end stored", ps3gl.fog.end, 256.0f, 1e-6f);
        glGetFloatv(GL_FOG_COLOR, back);
        checkf("fog colour round-trips", back[2], 0.7f, 1e-6f);
        check(glIsEnabled(GL_FOG) == GL_TRUE, "glIsEnabled(GL_FOG)");
        glDisable(GL_FOG);
    }

    /* ------------------------------------------------------------ */
    /* 13c. security regressions (wave 4)                            */
    /* ------------------------------------------------------------ */
    /* The three in-change findings, replayed as malicious input: a non-square
     * mipmapped texture (the mip-chain under-count), an index buffer pointing
     * outside its vertex array, and a draw count near the 32-bit multiply wrap. */
    printf("\n13c. security regressions: non-square mips, hostile indices, wrap\n");

    /* --- a) non-square mipmapped texture: the chain must hold every level --- */
    {
        GLuint mip = 0;
        ps3gl_texture_t *t;
        const int W = 100, H = 37;
        int levels = 0, level, ok = 1;
        unsigned long long chain, legacy;

        glGenTextures(1, &mip);
        upload_whole_chain(mip, W, H, &levels);
        t = ps3gl_texture_find(mip);
        check(t != NULL && t->data != NULL, "100x37 mipmapped upload allocated a block");
        if (!t || !t->data) { printf("FATAL: no texture block\n"); return 1; }

        chain = ps3gl_texture_chain_bytes(W, H);
        legacy = ref_legacy_chain_bytes(W, H);

        check(chain == ref_level_offset(W, H, ref_mip_levels(W, H)),
              "the chain ends exactly where the last level's slot ends");
        check(legacy < chain,
              "the old unclamped chain was smaller than the levels it had to hold (the bug)");
        check(legacy == ref_tight_offset(W, H, ref_mip_levels(W, H) - 1),
              "the old tight chain ended exactly at the last level's offset: that write was out of bounds");
        check(t->num_levels == (uint8_t)levels, "every level of the chain is recorded");
        check(t->gcm_tex.mipmap == (uint8_t)levels,
              "the descriptor advertises every level that was uploaded");
        check(ps3gl_texture_chain_bytes(64, 64) == ref_level_offset(64, 64, 7) &&
              ref_level_offset(64, 64, 7) > ref_tight_offset(64, 64, 7),
              "a square chain is padded to the base pitch, not packed tight");
        check(ps3gl_texture_chain_bytes(64, 64) == 256ull * 127ull,
              "64x64 chain is pitch(256) * (64+32+16+8+4+2+1) = 32512 bytes");

        /* Every level landed in its own slot, inside the block: the property the
         * under-count used to break. */
        for (level = 0; level < levels; level++) {
            unsigned long long off = ref_level_offset(W, H, level);
            uint32_t *texel = (uint32_t *)(t->data + off);
            if (off + 4 > chain || *texel != level_texel(level)) ok = 0;
        }
        check(ok, "each level's first texel is at its slot offset, inside the block");

        /* ...and its ROWS are at the base pitch, which is the whole point of the
         * W8-S4 layout: level 1 of a 100x37 image is 50 wide but its second row
         * starts 400 bytes in (the chain's pitch), not 200 (its own tight row).
         * Without this the RSX would read level 1's rows from level 0's padding. */
        {
            int rows_ok = 1;
            for (level = 1; level < levels; level++) {
                int lh = ref_level_dim(H, level);
                unsigned long long off = ref_level_offset(W, H, level);
                uint32_t *row1;
                if (lh < 2) continue;
                row1 = (uint32_t *)(t->data + off + ref_chain_pitch(W));
                if (off + ref_chain_pitch(W) + 4 > chain || *row1 != level_texel(level))
                    rows_ok = 0;
            }
            check(rows_ok, "every level's second row starts at the chain pitch, not at w*4");
        }

        /* The converter must leave the bytes between a level's last texel and the
         * chain pitch alone: a sentinel there survives a re-upload of the level. */
        {
            int pad_ok = 1;
            for (level = 1; level < levels; level++) {
                int lw = ref_level_dim(W, level), lh = ref_level_dim(H, level);
                unsigned long long off = ref_level_offset(W, H, level);
                uint32_t *pad;
                unsigned char *src;
                if (ref_chain_pitch(W) <= (unsigned long long)lw * 4u) continue;
                pad = (uint32_t *)(t->data + off + (unsigned long long)lw * 4);
                src = level_source(lw, lh, level);
                *pad = 0x5EEDFACEu;
                glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, lw, lh, 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, src);
                if (*pad != 0x5EEDFACEu) pad_ok = 0;
                free(src);
            }
            check(pad_ok, "a level's row padding is never written: rows use the chain pitch");
        }

        /* A level past the end of the chain is refused, and writes nothing. */
        {
            unsigned char *src = level_source(1, 1, 0x77);
            uint8_t num_before = t->num_levels;
            glTexImage2D(GL_TEXTURE_2D, levels, GL_RGBA8, 1, 1, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, src);
            check(t->num_levels == num_before, "a level beyond the chain is refused");
            free(src);
        }

        /* A level whose dimensions do not fit its slot is refused, and the slot
         * keeps what it had (no half-converted write, no clamp). */
        {
            unsigned long long off1 = ref_level_offset(W, H, 1);
            unsigned char *src = level_source(W, H, 0x5A);
            uint32_t sentinel = 0xDEADBEEFu;
            *(uint32_t *)(t->data + off1) = sentinel;

            glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, src);
            check(*(uint32_t *)(t->data + off1) == sentinel,
                  "a level larger than its slot is refused before writing");
            free(src);
        }

        /* The RSX limits: a side past the hardware maximum, and a chain past the
         * memory budget, are both refused without touching the live block. */
        {
            uint8_t *saved = t->data;
            unsigned char *src = level_source(1, 1, 0x11);

            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8192, 4, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, src);
            check(t->data == saved && t->width == W,
                  "an 8192x4 level 0 is refused (RSX maximum side)");
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4096, 4096, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, src);
            check(t->data == saved && t->width == W,
                  "a 4096x4096 chain (128 MiB at the base pitch) is refused (texture memory budget)");
            free(src);
        }

        /* glTexSubImage2D: the patch must fit level 0 before it is written. */
        {
            unsigned char *patch = level_source(4, 4, 0x33);
            uint32_t *row = (uint32_t *)(t->data + ((size_t)30 * W + 90) * 4);
            uint32_t sentinel = 0xCAFEBABEu;
            *row = sentinel;

            glTexSubImage2D(GL_TEXTURE_2D, 0, 98, 30, 4, 4, GL_RGBA,
                            GL_UNSIGNED_BYTE, patch);
            check(*row == sentinel, "a sub-image past the level width is refused");

            glTexSubImage2D(GL_TEXTURE_2D, 0, 90, 34, 4, 4, GL_RGBA,
                            GL_UNSIGNED_BYTE, patch);
            check(*row == sentinel, "a sub-image past the level height is refused");

            glTexSubImage2D(GL_TEXTURE_2D, 0, 90, 30, 4, 4, GL_RGBA,
                            GL_UNSIGNED_BYTE, patch);
            check(*row == level_texel(0x33), "an in-range sub-image is still applied");
            free(patch);
        }

        glDeleteTextures(1, &mip);
        check(ps3gl_texture_find(mip) == NULL, "the regression texture was deleted");
    }

    /* --- b) vertex ring: the count*36 multiply and the segment bound --- */
    {
        uint32_t cancel = (uint32_t)120000000u * 36u;
        unsigned long long exact = (unsigned long long)120000000u * 36u;
        uint32_t drops = ps3gl.vring.drops;
        unsigned short idx[6] = { 0, 1, 2, 0, 2, 3 };
        unsigned int draws = ps3gl_stats()->array_draws;

        check(exact == 4320000000ull && cancel == (uint32_t)25032704u,
              "the old (uint32_t)count * 36 wrapped for a 120M-vertex count");
        check(exact > 4000000000ull, "the 64-bit size for the same count does not wrap");

        /* 119304648 is the count whose 32-bit product wraps to exactly 32 bytes:
         * the old code reserved those 32 bytes and returned a pointer the caller
         * then filled with 4 GB of geometry. */
        check((uint32_t)119304648u * 36u == 32u,
              "36 * 119304648 wraps to 32 bytes in 32-bit arithmetic");
        check(ps3gl_vring_alloc(119304648, NULL) == NULL,
              "a count whose 32-bit size wraps to 32 bytes is refused");

        check(ps3gl_vring_alloc(120000000, NULL) == NULL,
              "ps3gl_vring_alloc refuses a count past the ring segment");
        check(ps3gl.vring.drops == drops + 2, "both refusals are counted as drops");
        check(ps3gl_vring_alloc(PS3GL_MAX_BATCH_VERTS + 1, NULL) == NULL,
              "one vertex more than the segment holds is refused");
        check(ps3gl_vring_alloc(-1, NULL) == NULL && ps3gl_vring_alloc(0, NULL) == NULL,
              "a negative or zero count is refused");
        check(ps3gl_vring_alloc(4, NULL) != NULL, "an in-range allocation still succeeds");
        check(ps3gl.vring.head > 0, "the segment holds data before the huge-count draw");

        /* glDrawElements at the wrap threshold: the count is clamped to the
         * segment at the API boundary, that clamped batch cannot fit next to the
         * data already reserved, so no index is ever read from the buffer. */
        drops = ps3gl.vring.drops;
        glEnableClientState(GL_VERTEX_ARRAY);
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
        glVertexPointer(2, GL_FLOAT, 8, idx);
        glDrawElements(GL_TRIANGLES, 119304648, GL_UNSIGNED_SHORT, idx);
        check(ps3gl_stats()->array_draws == draws, "a 120M-vertex draw emitted no batch");
        check(ps3gl.vring.drops == drops + 1, "a 120M-vertex draw was dropped at the ring");

        /* --- c) hostile index buffers --- */
        {
            static const float tri[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };   /* 4 vertices */
            unsigned short bad[6] = { 0, 1, 2, 0, 2, 9999 };
            unsigned short good[6] = { 0, 1, 2, 0, 2, 3 };
            uint32_t huge[3];
            uint32_t over[3];

            glVertexPointer(2, GL_FLOAT, 8, tri);
            check(ps3gl.va_vertex.count == 0, "glVertexPointer clears the declared count");
            ps3gl_set_vertex_count(4);
            check(ps3gl.va_vertex.count == 4, "ps3gl_set_vertex_count declares 4 vertices");

            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, bad);
            check(ps3gl_stats()->array_draws == draws,
                  "index 9999 into a 4-vertex array emitted no batch");

            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, good);
            check(ps3gl_stats()->array_draws == draws + 1,
                  "an in-range index buffer still draws");

            ps3gl_set_vertex_count(2);
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, good);
            check(ps3gl_stats()->array_draws == draws + 1,
                  "shrinking the declared count rejects an index that used to pass");

            /* 0x80000000 arrives as a negative int: the old cast made it a huge
             * positive offset instead of a negative one, either way it is wild. */
            ps3gl_set_vertex_count(4);
            huge[0] = 0; huge[1] = 1; huge[2] = 0x80000000u;
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, huge);
            check(ps3gl_stats()->array_draws == draws + 1,
                  "a 0x80000000 32-bit index is refused");

            /* With no declaration at all, the fallback ceiling still rejects an
             * index that no client array in AC could have. */
            glVertexPointer(2, GL_FLOAT, 8, tri);
            over[0] = 0; over[1] = 1; over[2] = 70000u;
            glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, over);
            check(ps3gl_stats()->array_draws == draws + 1,
                  "PS3GL_MAX_ARRAY_VERTS bounds an undeclared array");

            /* The non-indexed path: a wild base vertex is refused too. */
            glDrawArrays(GL_TRIANGLES, 0x40000000, 3);
            check(ps3gl_stats()->array_draws == draws + 1,
                  "glDrawArrays with an absurd first vertex is refused");
            glDrawArrays(GL_TRIANGLES, 0, 3);
            check(ps3gl_stats()->array_draws == draws + 2,
                  "glDrawArrays still draws inside the array");

            /* A display list snapshots the declared count with the pointer. */
            glVertexPointer(2, GL_FLOAT, 8, tri);
            ps3gl_set_vertex_count(4);
            list = glGenLists(1);
            glNewList(list, GL_COMPILE);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, bad);
            glEndList();
            check(ps3gl.lists[list - 1].ncmds == 1 &&
                  ps3gl.lists[list - 1].cmds[0].va_vertex.count == 4,
                  "a display list records the declared vertex count");
            {
                unsigned int before = ps3gl_stats()->array_draws;
                glCallList(list);
                check(ps3gl_stats()->array_draws == before,
                      "replaying it still rejects the hostile index");
            }
            glDeleteLists(list, 1);
        }

        glDisableClientState(GL_VERTEX_ARRAY);
    }

    /* ------------------------------------------------------------ */
    /* 13d. texel byte order: measured on the console, not assumed */
    /* ------------------------------------------------------------ */
    /* The upload path packs a level's texels in the RSX A8R8G8B8 *texel* order
     * (bytes A,R,G,B -> 0xAARRGGBB), which is the colour-surface order and the
     * one the console renders with.  Pinned on purpose: W7-A and W8-N both
     * shipped the attribute order (bytes R,G,B,A) here, which the sampler decodes
     * as alpha-red-green-blue -- an opaque texel then reads back as blue with
     * the alpha byte as its blue channel.  The known-colour texture leg of
     * `ps3glprobe 2` is what separates the two (build-ps3-logs/w8o/REPORT.md):
     *
     *   packing        red texel  green    blue     white
     *   attribute      #0000ff    #ff00ff  #00ffff  #ffffff      <- wrong
     *   texel (this)   #ff0000    #00ff00  #0000ff  #ffffff
     *
     * The three checks below pin the texel order for an RGB source, for an RGBA
     * source with alpha != 255 (so "alpha in the top byte" is observable), and
     * the vertex-attribute packer, which must keep its own order because the
     * probe's vertex-colour bars are exact. */
    {
        static const unsigned char px[3] = { 0x11, 0x22, 0x33 };
        static const unsigned char px4[4] = { 0x11, 0x22, 0x33, 0x44 };
        ps3gl_texture_t *t;
        GLuint probe = 0;

        glGenTextures(1, &probe);
        glBindTexture(GL_TEXTURE_2D, probe);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 1, 1, 0, GL_RGB,
                     GL_UNSIGNED_BYTE, px);
        t = ps3gl_texture_find(probe);
        check(t != NULL && t->data != NULL, "1x1 RGB probe uploaded");
        check(t && t->data && ((const uint32_t *)t->data)[0] == 0xFF112233u,
              "a texel is stored A,R,G,B -- the RSX A8R8G8B8 texel order");
        check(ps3gl_pack_color_ub(1, 2, 3, 4) == 0x01020304u,
              "the vertex-colour packer stays R,G,B,A (the attribute order)");

        /* RGBA with a non-opaque alpha, so the two candidate orders differ in
         * both the top and the bottom byte: attribute 0x11223344 (alpha low)
         * versus texel 0x44112233 (alpha high). */
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, px4);
        check(t && t->data && ((const uint32_t *)t->data)[0] == 0x44112233u,
              "an RGBA texel keeps alpha in the top byte (not in blue)");
        glDeleteTextures(1, &probe);
    }

    /* ------------------------------------------------------------ */
    /* 14. frame accounting                                          */
    /* ------------------------------------------------------------ */
    ps3gl_end_frame();
    check(ps3gl_stats()->verts >= 4, "frame reported vertices");
    check(ps3gl_stats()->max_batch_verts >= 4, "peak batch size recorded");
    check(ps3gl_stats()->vring_bytes > 0, "ring bytes consumed");
    check(ps3gl.vring.peak_head > 0, "ring peak watermark recorded");
#ifdef PS3GL_HOST_NULL
    check(ps3gl_host_rsx_calls > 0, "RSX commands were emitted (and neutralized)");
#endif

    /* ------------------------------------------------------------ */
    printf("\ncounters\n--------\n");
    printf("  batches (immediate)  : %u\n", ps3gl_stats()->flushes);
    printf("  array draws          : %u\n", ps3gl_stats()->array_draws);
    printf("  list draws           : %u\n", ps3gl_stats()->list_draws);
    printf("  vertices             : %u\n", ps3gl_stats()->verts);
    printf("  peak batch verts     : %u\n", ps3gl_stats()->max_batch_verts);
    printf("  ring bytes this frame: %u of %u per segment\n",
           ps3gl_stats()->vring_bytes, (unsigned)ps3gl.vring.seg_capacity);
    printf("  texenv fallbacks     : %u\n", ps3gl_stats()->texenv_unknown);
    printf("  program counts       :");
    {
        int i;
        for (i = 0; i < PS3GL_PROGRAM_COUNT; i++)
            if (ps3gl_stats()->texenv_keys[i])
                printf(" %s=%u", ps3gl_shader_key_name(i), ps3gl_stats()->texenv_keys[i]);
    }
    printf("\n");

    ps3gl_shutdown();

    printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
