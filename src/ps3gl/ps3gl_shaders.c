/* ps3gl_shaders.c -- GL-to-RSX: texenv combine state and fragment-program
 * selection.
 *
 * The xash variant reduced texenv to seven fixed modes and folded
 * GL_COMBINE_ARB into plain MODULATE. AC's renderer needs the real thing: its
 * whole lighting model is texenv arithmetic.
 *
 *   rendergl.cpp:722,855,1101  setuptmu(0,"T * P x 2")        overbright world
 *   renderparticles.cpp:115    setuptmu(0,"C * T","= Ca")     explosion TMU0
 *   renderparticles.cpp:121    setuptmu(1,"P * Ta x 4", ...)  explosion TMU1
 *   water.cpp:147,157,167      setuptmu(0/1, ...)             water refract/reflect
 *
 * So ps3gl keeps the full ARB_texture_env_combine state per TMU (combine, three
 * sources, three operands, rgb/alpha scale, env color), converts it into a
 * 34-bit signature, and maps the signature pair (TMU0, TMU1) to a fragment
 * program through a registry of the programs AC actually asks for. Unknown
 * signatures are counted and logged: that list *is* the shader workload for
 * Wave 2.
 *
 * The registry rows are transcriptions of AC's setuptmu() strings. F() packs one
 * channel; the mnemonic macros mirror texture.cpp:parsetmufunc exactly:
 *   't' TEXTURE  'p' PREVIOUS  'k' CONSTANT  'c' PRIMARY
 *   '~' ONE_MINUS_SRC_*   'a' ..._ALPHA       'x2' RGB_SCALE 2
 */

#include "ps3gl.h"
#include "ps3gl_shader_data.h"

#include <stdio.h>

/* Register number of a program constant, for the diagnostics.
 *
 * librsx calls it `index`; the host RSX mirror (src/ps3gl/host, which
 * tools/tests/glshim_test.sh compiles this very file against, as C) has no
 * register numbers and calls the byte offset `offset`.  One place to keep the
 * host test build compiling -- never used to address anything.
 * PS3GL_HOST_RSX_H is the host header's own include guard. */
#ifdef PS3GL_HOST_RSX_H
#define PS3GL_CONST_REG(c) ((int)(c)->offset)
#else
#define PS3GL_CONST_REG(c) ((int)(c)->index)
#endif

/* ---------------------------------------------------------------- */
/* Semantic program keys                                            */
/* ---------------------------------------------------------------- */
#define PS3GL_PROG_COLORONLY      0   /* no texture: vertex color only */
#define PS3GL_PROG_MODULATE       1   /* tex * primary */
#define PS3GL_PROG_MODULATE2X     2   /* tex * primary * 2 (AC overbright) */
#define PS3GL_PROG_REPLACE        3
#define PS3GL_PROG_DECAL          4
#define PS3GL_PROG_ADD            5
#define PS3GL_PROG_BLEND          6
#define PS3GL_PROG_DUAL_MODULATE  7   /* tex0 * tex1 */
#define PS3GL_PROG_INTERP_CONST   8   /* water: interpolate with GL_CONSTANT */
#define PS3GL_PROG_MOD_ALPHA      9   /* explosion: prev * tex.a x4 */
#define PS3GL_PROG_INTERP_CONST_T0 10 /* water refract, TMU0 only */
#define PS3GL_PROG_INTERP_REFL    11  /* water reflect, 2 TMUs */
#define PS3GL_PROG_INTERP_REFL_T0 12  /* water reflect, TMU0 only */
#define PS3GL_PROG_LEAN2X         13  /* r101 diag: overbright2x without the fog probes */
#define PS3GL_PROG_LEAN2X_H       14  /* r101 diag: the same in half precision */
#define PS3GL_PROG_FXAA           15  /* r104: FXAA post pass */
#define PS3GL_PROG_COUNT          PS3GL_PROGRAM_COUNT

/* ---------------------------------------------------------------- */
/* Signature packing                                                */
/* ---------------------------------------------------------------- */
/* Per channel: combine(3) | s0(2) s1(2) s2(2) | o0(2) o1(2) o2(2) | scale(2) */
#define SIG_BITS 17

/* Constant expression: the registry below is a static table, so the packing has
 * to be usable in an initializer as well as at run time. */
#define PACK_FUNC(c, s0, s1, s2, o0, o1, o2, k)                            ((uint64_t)((c) & 7)                                                   | ((uint64_t)((s0) & 3) << 3)                                         | ((uint64_t)((s1) & 3) << 5)                                         | ((uint64_t)((s2) & 3) << 7)                                         | ((uint64_t)((o0) & 3) << 9)                                         | ((uint64_t)((o1) & 3) << 11)                                        | ((uint64_t)((o2) & 3) << 13)                                        | ((uint64_t)((((k) < 1) ? 1 : (((k) > 4) ? 4 : (k))) - 1) << 15))

static uint64_t pack_func(int combine, int s0, int s1, int s2,
                          int o0, int o1, int o2, int scale)
{
    return PACK_FUNC(combine, s0, s1, s2, o0, o1, o2, scale);
}

/* Mnemonics, one per AC parser character. */
#define CM_MOD    PS3GL_COMBINE_MODULATE
#define CM_REP    PS3GL_COMBINE_REPLACE
#define CM_ADD    PS3GL_COMBINE_ADD
#define CM_INT    PS3GL_COMBINE_INTERPOLATE
#define CM_SUB    PS3GL_COMBINE_SUBTRACT
#define CM_DOT    PS3GL_COMBINE_DOT3

#define S_TEX     PS3GL_TEXSRC_TEXTURE
#define S_PREV    PS3GL_TEXSRC_PREVIOUS
#define S_CONST   PS3GL_TEXSRC_CONSTANT
#define S_PRIM    PS3GL_TEXSRC_PRIMARY

#define O_C       PS3GL_TEXOP_SRC_COLOR
#define O_1MC     PS3GL_TEXOP_ONE_MINUS_SRC_COLOR
#define O_A       PS3GL_TEXOP_SRC_ALPHA
#define O_1MA     PS3GL_TEXOP_ONE_MINUS_SRC_ALPHA

#define F(c, s0, s1, s2, o0, o1, o2, k) \
    PACK_FUNC(c, s0, s1, s2, o0, o1, o2, k)

/* AC's INITTMU alpha channel: MODULATE(TEX, PREV, CONST) all SRC_ALPHA, scale 1.
 * Used as the alpha half whenever a setuptmu() call passes alphafunc=NULL. */
#define SIG_ALPHA_DEFAULT  F(CM_MOD, S_TEX, S_PREV, S_CONST, O_A, O_A, O_A, 1)

/* Assemble a two-channel TMU signature. */
#define SIG(rgb, alpha)    ((rgb) | ((alpha) << SIG_BITS))

static uint64_t pack_func_ex(const ps3gl_texfunc_t *f)
{
    int c = ps3gl_texcombine_code(f->combine);
    int s0 = ps3gl_texsrc_code(f->src[0]);
    int s1 = ps3gl_texsrc_code(f->src[1]);
    int s2 = ps3gl_texsrc_code(f->src[2]);
    int o0 = ps3gl_texop_code(f->op[0]);
    int o1 = ps3gl_texop_code(f->op[1]);
    int o2 = ps3gl_texop_code(f->op[2]);

    if (c == PS3GL_TEX_UNKNOWN || s0 == PS3GL_TEX_UNKNOWN || s1 == PS3GL_TEX_UNKNOWN ||
        s2 == PS3GL_TEX_UNKNOWN || o0 == PS3GL_TEX_UNKNOWN || o1 == PS3GL_TEX_UNKNOWN ||
        o2 == PS3GL_TEX_UNKNOWN)
        return 0;   /* 0 is reserved: "not expressible" */

    return pack_func(c, s0, s1, s2, o0, o1, o2, f->scale);
}

/* Arguments a combine actually reads (ARB_texture_env_combine /
 * ARB_texture_env_dot3):
 *
 *   REPLACE               Arg0
 *   MODULATE ADD SUBTRACT Arg0, Arg1        (DOT3 is Arg0 x Arg1 as well)
 *   INTERPOLATE           Arg0, Arg1, Arg2  (the only three-input mode)
 *
 * The arguments a mode does not read are dead GL state, and AC leaves them
 * dirty on purpose: texture.cpp:parsetmufunc() only writes the sources and
 * operands its setuptmu() string names, so TMU0's Arg2 keeps whatever the last
 * setuptmu() put there.  water.cpp:167 ("T , K @ Ca") leaves PRIMARY/SRC_ALPHA
 * in Arg2, and the very next world pass -- rendergl.cpp:754
 * setuptmu(0,"T * P x 2") -- then signs as MODULATE{TEXTURE,PREVIOUS,PRIMARY}
 * {SRC_COLOR,SRC_COLOR,SRC_ALPHA} x2 = 0xaa42c1a1 instead of the overbright
 * row's 0x...c1a0-and-friends, misses the registry and renders with plain
 * modulate: flat, unlit-looking world (docs/renderer-integration.md §13).
 *
 * So the signature has to be canonical: pad every argument the combine ignores
 * with the neutral (CONSTANT, SRC_COLOR for RGB / SRC_ALPHA for alpha) pair the
 * registry rows use.  Same GL program picture, but now history-independent. */
static int combine_arity(int combine)
{
    switch (combine) {
    case PS3GL_COMBINE_REPLACE:     return 1;
    case PS3GL_COMBINE_INTERPOLATE: return 3;
    default:                        return 2;   /* MODULATE, ADD, SUBTRACT, DOT3 */
    }
}

static void canonicalise_func(ps3gl_texfunc_t *f, int alpha)
{
    int arity = combine_arity(ps3gl_texcombine_code(f->combine));
    int i;

    if (arity < 1)
        arity = 1;      /* unknown/0: keep whatever the driver last saw */
    for (i = arity; i < 3; i++) {
        f->src[i] = GL_CONSTANT_ARB;
        f->op[i]  = alpha ? GL_SRC_ALPHA : GL_SRC_COLOR;
    }
}

/* A legacy texenv mode is defined in terms of the equivalent combine, so the
 * signature is computed from the expansion, never from the mode field. */
static void effective_funcs(const ps3gl_texenv_t *env,
                            ps3gl_texfunc_t *rgb, ps3gl_texfunc_t *alpha)
{
    int i;

    if (env->mode == GL_COMBINE_ARB) {
        *rgb = env->rgb;
        *alpha = env->alpha;
        return;
    }

    rgb->combine = env->mode;
    rgb->scale = 1;
    rgb->src[0] = GL_TEXTURE;
    rgb->src[1] = GL_PREVIOUS_ARB;
    rgb->src[2] = GL_CONSTANT_ARB;

    alpha->combine = env->mode;
    alpha->scale = 1;
    alpha->src[0] = GL_TEXTURE;
    alpha->src[1] = GL_PREVIOUS_ARB;
    alpha->src[2] = GL_CONSTANT_ARB;

    for (i = 0; i < 3; i++) {
        rgb->op[i] = GL_SRC_COLOR;
        alpha->op[i] = GL_SRC_ALPHA;
    }
}

uint64_t ps3gl_texenv_signature(const ps3gl_texenv_t *env)
{
    ps3gl_texfunc_t rgb, alpha;
    uint64_t sr, sa;

    if (!env)
        return 0;

    effective_funcs(env, &rgb, &alpha);
    /* Dead arguments out of the signature: setuptmu() never resets them (see
     * canonicalise_func()), so without this the world pass signs differently
     * depending on which water/particle pass ran before it. */
    canonicalise_func(&rgb, 0);
    canonicalise_func(&alpha, 1);
    sr = pack_func_ex(&rgb);
    sa = pack_func_ex(&alpha);
    if (!sr || !sa)
        return 0;
    return sr | (sa << SIG_BITS);
}

/* ---------------------------------------------------------------- */
/* Registry of the texenv programs AC asks for                      */
/* ---------------------------------------------------------------- */
typedef struct {
    uint64_t    sig0;      /* TMU0; 0 = TMU0 disabled */
    uint64_t    sig1;      /* TMU1; 0 = TMU1 disabled */
    int         prog;
    const char *name;
    const char *origin;    /* AC call site, for whoever authors the missing FP */
} ps3gl_texenv_program_t;

static const ps3gl_texenv_program_t s_registry[] = {
    /* TMU0 alone ---------------------------------------------------- */

    /* GL default / texture.cpp:resettmu() / INITTMU rgb: MODULATE(TEX, PREV) */
    { SIG(F(CM_MOD, S_TEX, S_PREV, S_CONST, O_C, O_C, O_C, 1), SIG_ALPHA_DEFAULT),
      0, PS3GL_PROG_MODULATE, "ps3gl.modulate", "GL defaults / texture.cpp resettmu" },

    /* rendergl.cpp:722,855,1101  setuptmu(0,"T * P x 2") */
    { SIG(F(CM_MOD, S_TEX, S_PREV, S_CONST, O_C, O_C, O_C, 2), SIG_ALPHA_DEFAULT),
      0, PS3GL_PROG_MODULATE2X, "ac.overbright2x", "rendergl.cpp setuptmu(0,\"T * P x 2\")" },

    /* renderparticles.cpp:115  setuptmu(0,"C * T","= Ca") */
    { SIG(F(CM_MOD, S_PRIM, S_TEX, S_CONST, O_C, O_C, O_C, 1),
          F(CM_REP, S_PRIM, S_CONST, S_CONST, O_A, O_A, O_A, 1)),
      0, PS3GL_PROG_MOD_ALPHA, "ac.particle_tmu0",
      "renderparticles.cpp setuptmu(0,\"C * T\",\"= Ca\")" },

    /* water.cpp:147  setuptmu(0,"K , T @ Ka") */
    { SIG(F(CM_INT, S_CONST, S_TEX, S_CONST, O_C, O_C, O_A, 1), SIG_ALPHA_DEFAULT),
      0, PS3GL_PROG_INTERP_CONST_T0, "ac.water_refract_tmu0",
      "water.cpp setuptmu(0,\"K , T @ Ka\")" },

    /* water.cpp:167  setuptmu(0,"T , K @ Ca","Ka * P~a") */
    { SIG(F(CM_INT, S_TEX, S_CONST, S_PRIM, O_C, O_C, O_A, 1),
          F(CM_MOD, S_CONST, S_PREV, S_CONST, O_A, O_1MA, O_A, 1)),
      0, PS3GL_PROG_INTERP_REFL_T0, "ac.water_reflect_tmu0",
      "water.cpp setuptmu(0,\"T , K @ Ca\",\"Ka * P~a\")" },

    /* TMU0 + TMU1 --------------------------------------------------- */

    /* lightmap-style dual texture: TMU0 MODULATE(TEX,PRIM), TMU1 MODULATE(TEX,PREV) */
    { SIG(F(CM_MOD, S_TEX, S_PREV, S_CONST, O_C, O_C, O_C, 1), SIG_ALPHA_DEFAULT),
      SIG(F(CM_MOD, S_TEX, S_PREV, S_CONST, O_C, O_C, O_C, 1), SIG_ALPHA_DEFAULT),
      PS3GL_PROG_DUAL_MODULATE, "gl.dual_modulate", "dual-TMU lightmap stage (GL1.1 style)" },

    /* renderparticles.cpp:115+121  explosion: TMU0 "C * T"/"= Ca", TMU1 "P * Ta x 4" */
    { SIG(F(CM_MOD, S_PRIM, S_TEX, S_CONST, O_C, O_C, O_C, 1),
          F(CM_REP, S_PRIM, S_CONST, S_CONST, O_A, O_A, O_A, 1)),
      SIG(F(CM_MOD, S_PREV, S_TEX, S_CONST, O_C, O_A, O_C, 4),
          F(CM_MOD, S_PREV, S_TEX, S_CONST, O_A, O_A, O_A, 4)),
      PS3GL_PROG_MOD_ALPHA, "ac.particle_pair",
      "renderparticles.cpp setuptmu(0,\"C * T\") + setuptmu(1,\"P * Ta x 4\")" },

    /* water.cpp:147+157  refract: TMU0 "K , T @ Ka", TMU1 "P , T @ C~a" */
    { SIG(F(CM_INT, S_CONST, S_TEX, S_CONST, O_C, O_C, O_A, 1), SIG_ALPHA_DEFAULT),
      SIG(F(CM_INT, S_PREV, S_TEX, S_PRIM, O_C, O_C, O_1MA, 1), SIG_ALPHA_DEFAULT),
      PS3GL_PROG_INTERP_CONST, "ac.water_refract_pair",
      "water.cpp setuptmu(0,\"K , T @ Ka\") + setuptmu(1,\"P , T @ C~a\")" },

    /* water.cpp:167 (+TMU1 reflect) */
    { SIG(F(CM_INT, S_TEX, S_CONST, S_PRIM, O_C, O_C, O_A, 1),
          F(CM_MOD, S_CONST, S_PREV, S_CONST, O_A, O_1MA, O_A, 1)),
      SIG(F(CM_INT, S_PREV, S_TEX, S_PRIM, O_C, O_C, O_1MA, 1), SIG_ALPHA_DEFAULT),
      PS3GL_PROG_INTERP_REFL, "ac.water_reflect_pair",
      "water.cpp setuptmu(0,\"T , K @ Ca\") + TMU1" },
};

static const int s_registry_count = (int)(sizeof(s_registry) / sizeof(s_registry[0]));

static const char *s_program_names[PS3GL_PROG_COUNT] = {
    "coloronly", "modulate", "overbright2x", "replace", "decal", "add", "blend",
    "dual_modulate", "interp_const", "mod_alpha", "interp_const_t0",
    "interp_refl", "interp_refl_t0", "lean2x", "lean2x_h", "fxaa"
};

/* Fragment programs available per key. NULL = to be authored for Wave 2; the
 * draw still happens with the modulate program and the fallback is counted, so
 * the workload stays visible instead of becoming a silent visual bug. */
typedef struct {
    const unsigned char *data;
    const unsigned int  *size;
    const char          *file;
} ps3gl_fp_source_t;

static const ps3gl_fp_source_t s_fp_source[PS3GL_PROG_COUNT] = {
    { shader_fp_coloronly_data,  &shader_fp_coloronly_data_size,  "q3_fp_coloronly.fcg" },
    { shader_fp_modulate_data,   &shader_fp_modulate_data_size,   "q3_fp_modulate.fcg" },
    /* AC overbright: color.rgb * texel.rgb * 2 with the 2 baked into the
     * microcode, so the x2 stays in HDR until the blend like desktop GL
     * (docs/renderer-integration.md R1) and no fragment constant has to be
     * patched (W8-O -- see ac_fp_overbright2x.fcg for why the uniform did not
     * arrive).  Falls back to the CPU fold if this blob is ever absent. */
    { shader_fp_overbright_data, &shader_fp_overbright_data_size, "ac_fp_overbright2x.fcg" },
    { shader_fp_replace_data,    &shader_fp_replace_data_size,    "q3_fp_replace.fcg" },
    { shader_fp_decal_data,      &shader_fp_decal_data_size,      "q3_fp_decal.fcg" },
    { shader_fp_add_data,        &shader_fp_add_data_size,        "q3_fp_add.fcg" },
    { shader_fp_blend_data,      &shader_fp_blend_data_size,      "q3_fp_blend.fcg" },
    { shader_fp_modulate2_data,  &shader_fp_modulate2_data_size,  "q3_fp_modulate2.fcg" },
    { shader_fp_interp_const_data,    &shader_fp_interp_const_data_size,    "ac_fp_interp_const.fcg" },
    { shader_fp_mod_alpha4_data,      &shader_fp_mod_alpha4_data_size,      "ac_fp_mod_alpha4.fcg" },
    { shader_fp_interp_const_t0_data, &shader_fp_interp_const_t0_data_size, "ac_fp_interp_const_t0.fcg" },
    { shader_fp_interp_refl_data,     &shader_fp_interp_refl_data_size,     "ac_fp_interp_refl.fcg" },
    { shader_fp_interp_refl_t0_data,  &shader_fp_interp_refl_t0_data_size,  "ac_fp_interp_refl_t0.fcg" },
    { shader_fp_lean2x_data,          &shader_fp_lean2x_data_size,          "ac_fp_lean2x.fcg" },
    { shader_fp_lean2x_h_data,        &shader_fp_lean2x_h_data_size,        "ac_fp_lean2x_h.fcg" },
    { shader_fp_fxaa_data,            &shader_fp_fxaa_data_size,            "ac_fp_fxaa.fcg" },
};

/* ---------------------------------------------------------------- */
/* Init / shutdown                                                  */
/* ---------------------------------------------------------------- */

void ps3gl_shaders_init(void)
{
    int i;

    ps3gl_log("[ps3gl] shaders: %d program slots, %d texenv combos registered\n",
              PS3GL_PROG_COUNT, s_registry_count);

    for (i = 0; i < PS3GL_PROG_COUNT; i++) {
        ps3gl.programs[i].loaded = 0;
        ps3gl.programs[i].name = s_program_names[i];
        ps3gl.programs[i].vp = NULL;
        ps3gl.programs[i].fp = NULL;
        ps3gl.programs[i].fp_ucode = NULL;
        ps3gl.programs[i].mvp_const = NULL;
        ps3gl.programs[i].mv_const = NULL;
        ps3gl.programs[i].env0_const = NULL;
        ps3gl.programs[i].env1_const = NULL;
        ps3gl.programs[i].scale_const = NULL;
        ps3gl.programs[i].vp_fog_const = NULL;

#if PS3GL_SHADERS_AVAILABLE
        {
            rsxVertexProgram *vp = (rsxVertexProgram *)shader_vp_data;
            void *ucode = NULL;
            uint32_t usize = 0;

            rsxVertexProgramGetUCode(vp, &ucode, &usize);
            ps3gl.programs[i].vp = vp;
            ps3gl.programs[i].vp_ucode = ucode;
            ps3gl.programs[i].vp_ucode_size = usize;
            ps3gl.programs[i].mvp_const = rsxVertexProgramGetConst(vp, "mvp");
            ps3gl.programs[i].mv_const  = rsxVertexProgramGetConst(vp, "mv");
            /* Fog lives on the VP -- see q3_vp.vcg for why it cannot be a
             * fragment constant on this stack, and why it is ONE matrix-typed
             * constant (a four-register upload) rather than two float4s. */
            ps3gl.programs[i].vp_fog_const =
                rsxVertexProgramGetConst(vp, "fog");

            if (s_fp_source[i].data) {
                rsxFragmentProgram *fp = (rsxFragmentProgram *)s_fp_source[i].data;
                void *fucode = NULL;
                uint32_t fsize = 0;

                rsxFragmentProgramGetUCode(fp, &fucode, &fsize);
                ps3gl.programs[i].fp = fp;
                ps3gl.programs[i].fp_ucode_size = fsize;
                if (fucode && fsize) {
                    ps3gl.programs[i].fp_ucode = rsxMemalign(64, fsize);
                    if (ps3gl.programs[i].fp_ucode) {
                        memcpy(ps3gl.programs[i].fp_ucode, fucode, fsize);
                        rsxAddressToOffset(ps3gl.programs[i].fp_ucode,
                                           &ps3gl.programs[i].fp_offset);
                    }
                }
            }
            /* Uniform lookup by name: a program that does not declare one of
             * these gets NULL, and ps3gl_apply_shader() then skips it. */
            if (ps3gl.programs[i].fp) {
                rsxFragmentProgram *fp = ps3gl.programs[i].fp;
                ps3gl.programs[i].env0_const       = rsxFragmentProgramGetConst(fp, "env0");
                ps3gl.programs[i].env1_const       = rsxFragmentProgramGetConst(fp, "env1");
                ps3gl.programs[i].scale_const      = rsxFragmentProgramGetConst(fp, "scale");
            }

            ps3gl.programs[i].loaded = 1;
        }
#endif
    }

    ps3gl.active_program = -1;
    ps3gl.mvp_uploaded_gen = 0;

    /* Overbright: the x2 is applied by the fragment program, baked in (W8-O).
     *
     * W8-N folded the factor into the vertex colour on the CPU because the
     * uniform-based ac_fp_overbright never received its patched `scale` (it
     * stayed at the .fpo's baked 0).  The fold has two problems: it clamps in
     * an 8-bit attribute *before* the texture multiply, and it is a different
     * arithmetic from desktop GL (which multiplies in the fragment and clamps
     * at the blend).  Baking the 2 into a dedicated program (24 bytes of extra
     * microcode) removes both, keeps the multiply in one place, and needs no
     * constant upload at all -- which is also what the PS3 wants on principle:
     * a fragment constant costs a microcode rewrite per change.
     *
     * The old comment, kept for the measurement it records:
     *
     * ac_fp_overbright.fcg computes `color.rgb * texel.rgb * scale` with `scale`
     * uploaded through rsxSetFragmentProgramParameter(), which patches the
     * value into the microcode image in RSX memory.  Measured on ac_desert
     * under RPCS3: with the overbright program bound and `scale` patched to 2
     * *before* the program is published (the ordering this file now uses),
     * every world fragment still comes out RGB 0 with a correct alpha --
     * ps3video readback `4c000000` / `56000000`, and the shim's own
     * glReadPixels probe agrees -- while forcing the very same batches through
     * plain modulate (same vertices, same textures, same matrices, only the
     * fragment program differs) paints the map correctly.  So the multiply is
     * happening against the program's baked scale (0), not the patched one.
     *
     * The CPU fold did give a picture for AC's two scale values (1 and 2,
     * doc/renderer-architecture.md R1) at the cost of one multiply per vertex
     * and pre-texture saturation.  W8-O replaced it with the baked-literal
     * program above; ps3gl_apply_shader() still keeps the "bind plain modulate
     * instead" path for the case where the blob is missing. */
    ps3gl.overbright_in_shader =
        ps3gl.programs[PS3GL_PROG_MODULATE2X].fp ? 1 : 0;

    /* Everything starts dirty so the first bind pushes the current values. */
    ps3gl.tmu_env_dirty = (1u << PS3GL_MAX_TMUS) - 1u;
    ps3gl.scale_dirty = 1;
    ps3gl.fog_dirty = 3;   /* W8-S1: colour AND params, see ps3gl_apply_shader */

    ps3gl_log("[ps3gl] overbright: %s; water programs: %s\n",
              ps3gl.overbright_in_shader ? "x2 baked into ac_fp_overbright2x"
                                         : "CPU fold into the vertex colour (blob missing)",
              ps3gl.programs[PS3GL_PROG_INTERP_CONST].fp ? "loaded" : "missing");

    /* One line per representative program saying whether the *constant*
     * plumbing resolved.  A NULL mvp is a hard failure that looks exactly
     * like a black screen with a healthy FIFO: ps3gl_apply_shader() skips
     * the matrix upload, the vertex program multiplies by a zero bank and
     * every triangle collapses to a point (W6-A2, docs
     * renderer-integration.md §11.5).  Printing it at init turns a
     * ten-minute emulator run into one grep. */
    {
        static const int probe[] = { PS3GL_PROG_MODULATE2X, PS3GL_PROG_COLORONLY };
        unsigned k;

        for (k = 0; k < sizeof(probe) / sizeof(probe[0]); k++) {
            int n = probe[k];
            ps3gl_log("[ps3gl] program '%s': fp=%s ucode=%s mvp=%s env0=%s "
                      "scale=%s vp_fog=%s\n",
                      s_program_names[n],
                      ps3gl.programs[n].fp ? "yes" : "no",
                      ps3gl.programs[n].fp_ucode ? "yes" : "no",
                      ps3gl.programs[n].mvp_const ? "yes" : "no",
                      ps3gl.programs[n].env0_const ? "yes" : "no",
                      ps3gl.programs[n].scale_const ? "yes" : "no",
                      ps3gl.programs[n].vp_fog_const ? "yes" : "no");
        }
        if (!ps3gl.programs[PS3GL_PROG_MODULATE].mvp_const)
            ps3gl_log("[ps3gl] WARNING: no 'mvp' constant in the vertex program: "
                      "nothing will be transformed and the screen stays black\n");
    }
}

void ps3gl_shaders_shutdown(void)
{
    int i;
    if (!ps3gl_ptr) return;
    for (i = 0; i < PS3GL_PROG_COUNT; i++) {
        if (ps3gl.programs[i].fp_ucode) {
            rsxFree(ps3gl.programs[i].fp_ucode);
            ps3gl.programs[i].fp_ucode = NULL;
        }
    }
}

/* ---------------------------------------------------------------- */
/* Key selection                                                    */
/* ---------------------------------------------------------------- */

static int tmu_active(int i)
{
    return ps3gl.tmu[i].enabled && ps3gl.tmu[i].bound &&
           ps3gl.tmu[i].bound->glname > 0;
}

const char *ps3gl_shader_key_name(int prog)
{
    if (prog < 0 || prog >= PS3GL_PROG_COUNT)
        return "invalid";
    return s_program_names[prog];
}

/* Distinct texenv signatures seen this run, and the program each resolved to.
 * Bounded on purpose: AC emits thousands of batches per frame, so a per-batch
 * report wrote 788 MB of TTY.log in ten minutes on RPCS3 and starved the
 * emulator (W6-A2 run 1, build-ps3-logs/w6a2/).  Eight pairs is every
 * combination AC has been observed to use plus margin.
 *
 * This is the console's answer to "which texenv combination is the world pass
 * actually asking for": *every* distinct pair appears once, registered or not,
 * with the program it selected -- so a fallback can never be silent, and a
 * registered row that stopped matching shows up as a changed signature rather
 * than as nothing at all (docs/renderer-integration.md §13). */
#define PS3GL_SIG_LOG_MAX 8
static uint64_t s_sig_log[PS3GL_SIG_LOG_MAX][2];
static int      s_sig_log_count = 0;

static void note_texenv_signature(uint64_t sig0, uint64_t sig1, int prog,
                                  int registered)
{
    int i;

    for (i = 0; i < s_sig_log_count; i++)
        if (s_sig_log[i][0] == sig0 && s_sig_log[i][1] == sig1)
            return;
    if (s_sig_log_count >= PS3GL_SIG_LOG_MAX)
        return;

    s_sig_log[s_sig_log_count][0] = sig0;
    s_sig_log[s_sig_log_count][1] = sig1;
    s_sig_log_count++;

    ps3gl_log("[ps3gl] texenv sig0=%08x%08x sig1=%08x%08x -> %s%s\n",
              (unsigned)(sig0 >> 32), (unsigned)sig0,
              (unsigned)(sig1 >> 32), (unsigned)sig1,
              ps3gl_shader_key_name(prog),
              registered ? "" : " (UNREGISTERED: drawing with modulate)");
}

/* Per-batch key memo (W9).
 *
 * ps3gl_apply_shader() resolves the program once per batch, and the world pass
 * is ~1268 batches a frame of six vertices each: that was 1268 texenv-signature
 * walks (two canonicalisations and two bit-packs per call) plus a registry
 * search, for a texenv state AC changes a handful of times a frame.  The cache
 * key is exactly the input the resolution reads -- which TMUs are active and
 * both env structs, compared word-wise -- so a hit returns the program the
 * search would have returned.  The search's two side effects (the bounded
 * distinct-signature log, and texenv_unknown for an unregistered signature) are
 * reproduced per call from the cached verdict, so the counters and the log lines
 * are unchanged.
 *
 * Nothing here alters what is drawn: the same program is selected, and
 * ps3gl_apply_shader()'s own dirty flags still drive every RSX command. */
static struct {
    int            valid;
    int            act0;
    int            act1;
    int            unknown;   /* last verdict came from the fallback */
    int            prog;
    ps3gl_texenv_t env0;
    ps3gl_texenv_t env1;
} s_key_memo;

static int env_same(const ps3gl_texenv_t *a, const ps3gl_texenv_t *b)
{
    /* All-float/int members, 4-byte aligned, no padding: a byte compare is a
     * bit compare, which is all this needs (not an equality of values). */
    return !memcmp(a, b, sizeof(*a));
}

int ps3gl_shader_key(void)
{
    uint64_t sig0 = 0, sig1 = 0;
    int i, act0, act1, prog, unknown = 0;

    if (!ps3gl_ptr)
        return PS3GL_PROG_COLORONLY;

    act0 = tmu_active(0);
    act1 = tmu_active(1);

    if (s_key_memo.valid && s_key_memo.act0 == act0 && s_key_memo.act1 == act1
        && (!act0 || env_same(&s_key_memo.env0, &ps3gl.tmu[0].env))
        && (!act1 || env_same(&s_key_memo.env1, &ps3gl.tmu[1].env))) {
        if (s_key_memo.unknown)
            ps3gl.stats.texenv_unknown++;
        return s_key_memo.prog;
    }

    if (act0)
        sig0 = ps3gl_texenv_signature(&ps3gl.tmu[0].env);
    if (act1)
        sig1 = ps3gl_texenv_signature(&ps3gl.tmu[1].env);

    if (!sig0 && !sig1) {
        prog = PS3GL_PROG_COLORONLY;
    } else {
        int registered = 0;

        prog = PS3GL_PROG_MODULATE;
        for (i = 0; i < s_registry_count; i++) {
            const ps3gl_texenv_program_t *e = &s_registry[i];
            if (e->sig0 == sig0 && e->sig1 == sig1) {
                note_texenv_signature(sig0, sig1, e->prog, 1);
                prog = e->prog;
                registered = 1;
                break;
            }
        }

        if (!registered) {
            /* Unregistered: keep drawing (with modulate) and count it, so "no
             * texenv fallbacks" is measurable instead of assumed.
             * ps3gl_apply_shader() used to be the only place that incremented
             * this, and only when the *selected* program had no blob -- which a
             * fallback never is, so the counter stayed at 0 for exactly the case
             * it was meant to measure (W7-A). */
            note_texenv_signature(sig0, sig1, PS3GL_PROG_MODULATE, 0);
            ps3gl.stats.texenv_unknown++;
            unknown = 1;
        }
    }

    s_key_memo.valid = 1;
    s_key_memo.act0 = act0;
    s_key_memo.act1 = act1;
    s_key_memo.prog = prog;
    s_key_memo.unknown = unknown;
    if (act0)
        s_key_memo.env0 = ps3gl.tmu[0].env;
    if (act1)
        s_key_memo.env1 = ps3gl.tmu[1].env;

    return prog;
}

void ps3gl_shader_select(int prog)
{
    if (prog < 0 || prog >= PS3GL_PROG_COUNT)
        prog = PS3GL_PROG_MODULATE;
    ps3gl.shader_key = prog;
    ps3gl.shader_name = s_program_names[prog];
    ps3gl.stats.texenv_keys[prog]++;
}

/* r101 diagnostic: while >= 0, draws keyed overbright2x run this slot instead (only
   the world strips set it, see rendercubes.cpp) */
int ps3gl_prog_override = -1;
int ps3gl_prog_force = -1;

void ps3gl_apply_shader(void)
{
    int prog = ps3gl_shader_key();
    if (ps3gl_prog_override >= 0 && prog == PS3GL_PROG_MODULATE2X) prog = ps3gl_prog_override;
    if (ps3gl_prog_force >= 0) prog = ps3gl_prog_force;
    int bound = ps3gl.programs[prog].fp ? prog : PS3GL_PROG_MODULATE;

    /* Fallback path only (W8-O): if ac_fp_overbright2x's blob is ever absent,
     * ps3gl_shaders_init() leaves overbright_in_shader at 0, the vertex colour
     * carries the factor (ps3gl_rs_scale_rgb() returns GL_RGB_SCALE_ARB), and
     * the batch must not also run a program that multiplies by 2.  This is the
     * fallback, not the intended configuration, so it leaves
     * stats.texenv_unknown alone and keeps the *key* at overbright2x so the
     * stats and ps3gl_shader_name_current() still report what AC asked for. */
    int folded_overbright = 0;

    if (!ps3gl.overbright_in_shader && bound == PS3GL_PROG_MODULATE2X) {
        bound = PS3GL_PROG_MODULATE;
        folded_overbright = 1;
    }
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t mvp_gen;
    int switched = 0;
    int fp_patched = 0;

    ps3gl_shader_select(prog);

    /* The unregistered-signature fallback is counted in ps3gl_shader_key();
     * this covers the other shape -- a registered row whose fragment program
     * blob is missing -- so the two never double count. */
    if (prog != bound && !folded_overbright)
        ps3gl.stats.texenv_unknown++;

    /* No `!ctx` early-out: on the host the RSX stubs absorb the uploads, so the
     * same program-selection path runs (and ps3gl_host_rsx_calls proves it). */

    /* Every slot shares the vertex program, so only the constant block and the
     * fragment program change between batches. */
    if (ps3gl.active_program != bound) {
        /* A program switch emits the whole vertex-program microcode (one inline
         * payload per 128 words), which is the largest single group ps3gl issues
         * outside a batch: make room for it first. */
        ps3gl_fifo_guard("program/switch");
        rsxLoadVertexProgram(ctx, ps3gl.programs[bound].vp,
                             ps3gl.programs[bound].vp_ucode);
        /* GCM_LOCATION_RSX, not GCM_LOCATION_CELL: the microcode copy below (and
         * every fragment-program constant) lives in rsxMemalign() memory, i.e. in
         * RSX local memory, and fp_offset is an RSX-local offset.  Declaring it as
         * main memory makes the RSX fetch microcode -- and write constants -- at
         * that offset in cell memory instead, which on RPCS3 shows up as
         *   rsx::get_address(offset=0xbf72e30, location=0xfeed0001):
         *   RSXIO memory not mapped!
         * and then as a dead RSX thread (the bogus constant write can land
         * anywhere, including the CFIFO ring -- the R12 desync).  Both reference
         * ports pass GCM_LOCATION_RSX here (ps3gl-xash/ps3gl_shaders.c:106,
         * halo-ps3-port/src/ps3_gpu.c:957). */
        /* The fragment program is loaded at the *end* of this function, after
         * its constants have been patched into the microcode image -- see the
         * block below.  Loading it here (as this did until W8-N) publishes the
         * .fpo's baked constant values to the RSX, and every uniform uploaded
         * afterwards only changes the copy in RSX memory. */
        ps3gl.active_program = bound;
        switched = 1;
        ps3gl.mvp_uploaded_gen = 0;
        /* New program, new constant bank: re-send every uniform it declares. */
        ps3gl.tmu_env_dirty = (1u << PS3GL_MAX_TMUS) - 1u;
        ps3gl.scale_dirty = 1;
        ps3gl.fog_dirty = 3;   /* W8-S1: colour AND params, see ps3gl_apply_shader */
    }

    mvp_gen = ps3gl_get_mvp_generation();
    if (mvp_gen != ps3gl.mvp_uploaded_gen) {
        /* The model-view goes up with the MVP (W8-S3): both are recomputed by
         * ps3gl_apply_matrices() and both are needed by the vertex program --
         * the MVP to place the vertex, the model-view row 2 to fog it.  Same
         * generation counter, so the pair costs one extra four-register block
         * only when the camera or an object transform actually changed. */
        if (ps3gl.programs[bound].mvp_const) {
            rsxSetVertexProgramParameter(ctx, ps3gl.programs[bound].vp,
                                         ps3gl.programs[bound].mvp_const,
                                         ps3gl_get_mvp());
            ps3gl.mvp_uploaded_gen = mvp_gen;
        }
        if (ps3gl.programs[bound].mv_const) {
            rsxSetVertexProgramParameter(ctx, ps3gl.programs[bound].vp,
                                         ps3gl.programs[bound].mv_const,
                                         ps3gl_get_mv());
        }
    }

    /* Fog.  Sent as a *vertex* program parameter and forwarded to the fragment
     * program through TEXCOORD2/TEXCOORD3 by q3_vp.vcg.
     *
     * This is not a stylistic choice.  rsxSetFragmentProgramParameter() has no
     * GCM command behind it: it rewrites the constant inside the fragment
     * microcode image, and that image is what identifies the program, so a
     * patched value never reaches the RSX.  W8-N measured exactly that for
     * ac_fp_overbright's `scale` (the draw stayed at the .fpo's baked 0 while
     * the same batches through plain modulate painted correctly), and W8-S1 hit
     * it again with the first fog implementation, which uploaded fog_color /
     * fog_params that way and produced a frame with no fog at all.
     *
     * W8-S3: ONE PARAM_FLOAT4x4 upload, not two PARAM_FLOAT4 ones.
     *
     * W8-S1 had the values arriving in the shader as zeros -- forced green fog
     * painted 0.00 % of the frame -- with the upload code, the constant lookup
     * (`vp_fog=yes` at load) and the shader assembly all verified.  What
     * differed between the constant that worked (`mvp`, PARAM_FLOAT4x4, four
     * registers, offset 0) and the two that did not (`fog_params` c[5],
     * `fog_color` c[6], PARAM_FLOAT4, one register each) is the *shape* of the
     * call: librsx's rsxSetVertexProgramParameter() dispatches PARAM_FLOAT4 to
     * a one-register block upload and PARAM_FLOAT4x4 to a count-from-the-table
     * block upload, and only the latter lands on this stack (measured: the
     * green-fog probe goes from 0.00 % to double digits with nothing else
     * changed -- build-ps3-logs/w8s3/REPORT.md section 3).
     *
     * So the shim declares `fog` as a float4x4 and uploads all four registers in
     * one call, exactly like `mvp`:
     *
     *     row0 = (start, end, enabled, probe)      -> TEXCOORD3
     *     row1 = (fog r, g, b, 1)                  -> TEXCOORD2.yzw
     *     row2, row3 = reserved (zero)
     *
     * `probe` is the fog-factor readout switch of `ps3glfogprobe 2` (see
     * ps3gl_fog_probe()); it is 0 in every normal frame, which makes the
     * fragment programs' readout lerp a no-op.
     *
     * The values change per frame at most (rendergl.cpp sets start/end/colour in
     * gl_drawframe), so the block is re-sent whenever a fog dirty bit is set --
     * including after a program switch, because every program has its own
     * constant bank.  One upload covers both dirty bits, so both are cleared
     * together. */
    if (ps3gl.fog_dirty) {
        if (ps3gl.programs[bound].vp_fog_const) {
            float fogmat[16];

            fogmat[0]  = ps3gl.fog.start;
            fogmat[1]  = ps3gl.fog.end;
            fogmat[2]  = ps3gl.fog.enabled ? 1.0f : 0.0f;
            fogmat[3]  = (float)ps3gl.fog.probe;
            fogmat[4]  = ps3gl.fog.color[0];
            fogmat[5]  = ps3gl.fog.color[1];
            fogmat[6]  = ps3gl.fog.color[2];
            fogmat[7]  = 1.0f;
            memset(&fogmat[8], 0, 8 * sizeof(float));

            /* Four registers plus the command header: make room first, the same
             * way the program switch does. */
            ps3gl_fifo_guard("vp/fog");
            rsxSetVertexProgramParameter(ctx, ps3gl.programs[bound].vp,
                                         ps3gl.programs[bound].vp_fog_const,
                                         fogmat);
            ps3gl.fog_dirty = 0;

            /* The exact values handed to the RSX, once per *distinct* set and
             * capped: enough to tell "the shim uploaded the right numbers" from
             * "the shader did not receive them" -- the difference W8-S1 could
             * not settle from the frame alone -- without writing a line per
             * batch (788 MB of TTY.log in ten minutes, W6-A2). */
            if (ps3gl.fog_uploads < 8 &&
                memcmp(fogmat, ps3gl.fog_last, sizeof(fogmat)) != 0) {
                memcpy(ps3gl.fog_last, fogmat, sizeof(fogmat));
                ps3gl_log("[ps3gl] fog upload #%d: start %.1f end %.1f enabled %d "
                          "probe %d colour %.3f %.3f %.3f (%s c[%d])\n",
                          ps3gl.fog_uploads + 1,
                          (double)fogmat[0], (double)fogmat[1],
                          ps3gl.fog.enabled, ps3gl.fog.probe,
                          (double)fogmat[4], (double)fogmat[5], (double)fogmat[6],
                          s_program_names[bound],
                          PS3GL_CONST_REG(ps3gl.programs[bound].vp_fog_const));
                ps3gl.fog_uploads++;
            }
        }
    }

    /* Fragment-program uniforms (docs/renderer-integration.md, "uniform
     * upload").  A program only sees the constants it declares, and every
     * program has its own constant bank, so a switch has to re-send them --
     * which is why the dirty bits are set again when the program changes. */
    if (ps3gl.programs[bound].fp) {
        rsxFragmentProgram *fp = ps3gl.programs[bound].fp;

        if (ps3gl.programs[bound].env0_const && (ps3gl.tmu_env_dirty & 1u)) {
            rsxSetFragmentProgramParameter(ctx, fp, ps3gl.programs[bound].env0_const,
                                           ps3gl.tmu[0].env.color,
                                           ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
            ps3gl.tmu_env_dirty &= ~1u;
            fp_patched = 1;
        }
        if (ps3gl.programs[bound].env1_const && (ps3gl.tmu_env_dirty & 2u)) {
            rsxSetFragmentProgramParameter(ctx, fp, ps3gl.programs[bound].env1_const,
                                           ps3gl.tmu[1].env.color,
                                           ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
            ps3gl.tmu_env_dirty &= ~2u;
            fp_patched = 1;
        }
        if (ps3gl.programs[bound].scale_const && ps3gl.scale_dirty) {
            float scale[4];
            scale[0] = (float)ps3gl.tmu[0].env.rgb.scale;
            scale[1] = scale[0];
            scale[2] = scale[0];
            scale[3] = 1.0f;
            rsxSetFragmentProgramParameter(ctx, fp, ps3gl.programs[bound].scale_const,
                                           scale, ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
            ps3gl.scale_dirty = 0;
            fp_patched = 1;
        }
    }

    /* Publish the fragment program *after* its constants (W8-N).
     *
     * rsxSetFragmentProgramParameter() does not send a uniform to a register:
     * it rewrites the 4 bytes of the microcode image in RSX memory that the
     * program reads that constant from.  The RSX executes the copy that
     * rsxLoadFragmentProgramLocation() handed it, so a patch made after the
     * load is invisible -- the hardware keeps running the .fpo's baked values.
     * For ac_fp_overbright that baked value is `scale` = 0, and the program is
     * `color.rgb * texel.rgb * scale`: every world fragment came out black with
     * a correct alpha (measured on ac_desert: `ps3video` readback
     * 73000000 / 56000000 -- alpha present, RGB zero).  Loading after the patch
     * fixes it, and it costs one FP upload per program switch.
     *
     * GCM_LOCATION_RSX, not GCM_LOCATION_CELL: fp_ucode is rsxMemalign()ed
     * memory, i.e. RSX local, and fp_offset is an RSX-local offset.  Declaring
     * it as main memory makes the RSX fetch microcode (and write constants) at
     * that offset in cell memory instead, which on RPCS3 shows up as
     *   rsx::get_address(offset=0xbf72e30, location=0xfeed0001):
     *   RSXIO memory not mapped!
     * and then as a dead RSX thread (the bogus constant write can land
     * anywhere, including the CFIFO ring -- the R12 desync).  Both reference
     * ports pass GCM_LOCATION_RSX here (ps3gl-xash/ps3gl_shaders.c:106,
     * halo-ps3-port/src/ps3_gpu.c:957). */
    if (ps3gl.programs[bound].fp_ucode && (switched || fp_patched)) {
        ps3gl_fifo_guard("program/fp");
        rsxLoadFragmentProgramLocation(ctx, ps3gl.programs[bound].fp,
                                       ps3gl.programs[bound].fp_offset,
                                       GCM_LOCATION_RSX);
    }
}

/* True when every water program is present *and drivable*, i.e. AC may enable
 * waterreflect / waterrefract (see the extension string in ps3gl_states.c).
 *
 * "Drivable" is the part that matters: all four water programs interpolate
 * their colour through the two environment uniforms (ac_fp_interp_const.fcg
 * declares env0 and env1, the _t0/refl variants env0), so a build in which
 * those constants cannot be located would run water with env0/env1 stuck at
 * zero -- a black mirror instead of a reflection.  On the console
 * rsxFragmentProgramGetConst() resolves them; the host mirror answers NULL for
 * every name (rsx/rsx.h), which is exactly why the host build keeps water
 * gated and the console build turns it on (R13, docs
 * renderer-integration.md §12.3). */
int ps3gl_shaders_water_ready(void)
{
    static const struct {
        int program;
        int needs_env1;
    } water[] = {
        { PS3GL_PROG_INTERP_CONST,    1 },
        { PS3GL_PROG_INTERP_CONST_T0, 0 },
        { PS3GL_PROG_INTERP_REFL,     1 },
        { PS3GL_PROG_INTERP_REFL_T0,  0 },
    };
    unsigned i;

    if (!ps3gl_ptr)
        return 0;

    for (i = 0; i < sizeof(water) / sizeof(water[0]); i++) {
        int n = water[i].program;

        if (!ps3gl.programs[n].fp || !ps3gl.programs[n].fp_ucode ||
            !ps3gl.programs[n].env0_const)
            return 0;
        if (water[i].needs_env1 && !ps3gl.programs[n].env1_const)
            return 0;
    }
    return 1;
}

/* Fog-factor readout switch (W8-S3 diagnostic).
 *
 * `ps3glfogprobe 2` calls this with 1: the next fog upload sets row0.w of the
 * `fog` matrix to 1, and every fogged fragment program then draws
 * (f, f, 1-f, 1) instead of its shaded colour -- i.e. the *fog factor itself*
 * in a ps3shot dump.  f is 0 (blue), 1 (yellow-red) or anything in between, so a
 * single frame answers "do the fog constants arrive at all" (uniform blue =
 * no), "is the ramp live" (a gradient) and "where does it start" without
 * recompiling a shader.  0 restores the normal epilogue. */
void ps3gl_fog_probe(int mode)
{
    if (!ps3gl_ptr) return;
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    if (ps3gl.fog.probe == mode) return;
    ps3gl.fog.probe = mode;
    ps3gl.fog_dirty |= 1u;
}

int ps3gl_shader_key_current(void)
{
    return ps3gl_ptr ? ps3gl.shader_key : -1;
}

const char *ps3gl_shader_name_current(void)
{
    return ps3gl_ptr ? ps3gl.shader_name : "none";
}

/* ---------------------------------------------------------------- */
/* TexEnv entry points                                              */
/* ---------------------------------------------------------------- */

static ps3gl_texenv_t *cur_env(void)
{
    return &ps3gl.tmu[ps3gl.active_tmu].env;
}

void glTexEnvi(GLenum target, GLenum pname, GLint param)
{
    ps3gl_texenv_t *e;

    if (!ps3gl_ptr || target != GL_TEXTURE_ENV) return;
    e = cur_env();

    switch (pname) {
    case GL_TEXTURE_ENV_MODE:       e->mode = (GLenum)param; break;
    case GL_COMBINE_RGB_ARB:        e->rgb.combine = (GLenum)param; break;
    case GL_COMBINE_ALPHA_ARB:      e->alpha.combine = (GLenum)param; break;
    case GL_RGB_SCALE_ARB:          e->rgb.scale = param;
                                    ps3gl.scale_dirty = 1; break;
    case GL_ALPHA_SCALE:            e->alpha.scale = param; break;
    default:
        if (pname >= GL_SOURCE0_RGB_ARB && pname <= GL_SOURCE2_RGB_ARB)
            e->rgb.src[pname - GL_SOURCE0_RGB_ARB] = (GLenum)param;
        else if (pname >= GL_OPERAND0_RGB_ARB && pname <= GL_OPERAND2_RGB_ARB)
            e->rgb.op[pname - GL_OPERAND0_RGB_ARB] = (GLenum)param;
        else if (pname >= GL_SOURCE0_ALPHA_ARB && pname <= GL_SOURCE2_ALPHA_ARB)
            e->alpha.src[pname - GL_SOURCE0_ALPHA_ARB] = (GLenum)param;
        else if (pname >= GL_OPERAND0_ALPHA_ARB && pname <= GL_OPERAND2_ALPHA_ARB)
            e->alpha.op[pname - GL_OPERAND0_ALPHA_ARB] = (GLenum)param;
        break;
    }
}

void glTexEnvf(GLenum target, GLenum pname, GLfloat param)
{
    glTexEnvi(target, pname, (GLint)(param + 0.5f));
}

void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params)
{
    int i;

    if (!ps3gl_ptr || !params || target != GL_TEXTURE_ENV) return;

    if (pname == GL_TEXTURE_ENV_COLOR) {
        for (i = 0; i < 4; i++)
            ps3gl.tmu[ps3gl.active_tmu].env.color[i] = params[i];
        ps3gl.tmu_env_dirty |= 1u << ps3gl.active_tmu;
        return;
    }
    if (pname == GL_TEXTURE_ENV_MODE) {
        ps3gl.tmu[ps3gl.active_tmu].env.mode = (GLenum)(GLint)params[0];
        return;
    }
    glTexEnvi(target, pname, (GLint)(params[0] + 0.5f));
}

/* Overbright: AC's "T * P x 2" wants texel times twice the vertex color.
 *
 * With ac_fp_overbright2x loaded (the shipped configuration since W8-O) the
 * fragment program multiplies by a baked 2.0f and this returns 1.0: the factor
 * must not be applied twice, and folding it into an 8-bit vertex colour would
 * clamp at 1.0 before the texture multiply.  When the blob is missing this
 * falls back to that fold (ps3gl_vertices.c / ps3gl_draw.c use it), which is
 * the documented approximation: values above 1.0 saturate instead of staying
 * HDR until the blend. */
float ps3gl_rs_scale_rgb(void)
{
    if (!ps3gl_ptr) return 1.0f;
    /* The overbright program applies the factor itself, so the CPU must not
     * fold it in as well. */
    if (ps3gl.overbright_in_shader)
        return 1.0f;
    if (ps3gl.tmu[0].enabled && ps3gl.tmu[0].env.mode == GL_COMBINE_ARB)
        return (float)ps3gl.tmu[0].env.rgb.scale;
    return 1.0f;
}
