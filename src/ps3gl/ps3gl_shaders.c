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
          F(CM_REP, S_PRIM, S_PREV, S_CONST, O_A, O_A, O_A, 1)),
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
          F(CM_REP, S_PRIM, S_PREV, S_CONST, O_A, O_A, O_A, 1)),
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
    "interp_refl", "interp_refl_t0"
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
    /* AC overbright: modulate with a `scale` uniform, so the x2 stays in
     * HDR until the blend, like desktop GL (docs/renderer-integration.md R1).
     * Falls back to the CPU fold if this blob is ever absent. */
    { shader_fp_overbright_data, &shader_fp_overbright_data_size, "ac_fp_overbright.fcg" },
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
        ps3gl.programs[i].env0_const = NULL;
        ps3gl.programs[i].env1_const = NULL;
        ps3gl.programs[i].scale_const = NULL;
        ps3gl.programs[i].fog_color_const = NULL;
        ps3gl.programs[i].fog_params_const = NULL;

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
                ps3gl.programs[i].fog_color_const  = rsxFragmentProgramGetConst(fp, "fog_color");
                ps3gl.programs[i].fog_params_const = rsxFragmentProgramGetConst(fp, "fog_params");
            }

            ps3gl.programs[i].loaded = 1;
        }
#endif
    }

    ps3gl.active_program = -1;
    ps3gl.mvp_uploaded_gen = 0;

    /* Overbright: with ac_fp_overbright.fcg loaded the x2 lives in the program's
     * `scale` uniform, so the CPU stops folding it into the vertex colour.  If
     * that blob is ever missing the old fold stays in place (visible, counted). */
    ps3gl.overbright_in_shader =
        (ps3gl.programs[PS3GL_PROG_MODULATE2X].fp != NULL &&
         ps3gl.programs[PS3GL_PROG_MODULATE2X].scale_const != NULL);

    /* Everything starts dirty so the first bind pushes the current values. */
    ps3gl.tmu_env_dirty = (1u << PS3GL_MAX_TMUS) - 1u;
    ps3gl.scale_dirty = 1;
    ps3gl.fog_dirty = 1;

    ps3gl_log("[ps3gl] overbright: %s; water programs: %s\n",
              ps3gl.overbright_in_shader ? "scale uniform in ac_fp_overbright"
                                         : "CPU fold (program missing)",
              ps3gl.programs[PS3GL_PROG_INTERP_CONST].fp ? "loaded" : "missing");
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

int ps3gl_shader_key(void)
{
    uint64_t sig0 = 0, sig1 = 0;
    int i;

    if (!ps3gl_ptr)
        return PS3GL_PROG_COLORONLY;

    if (tmu_active(0))
        sig0 = ps3gl_texenv_signature(&ps3gl.tmu[0].env);
    if (tmu_active(1))
        sig1 = ps3gl_texenv_signature(&ps3gl.tmu[1].env);

    if (!sig0 && !sig1)
        return PS3GL_PROG_COLORONLY;

    for (i = 0; i < s_registry_count; i++) {
        const ps3gl_texenv_program_t *e = &s_registry[i];
        if (e->sig0 == sig0 && e->sig1 == sig1)
            return e->prog;
    }

    /* Unregistered: keep drawing, report it once. The signature is printed so a
     * Wave-2 shader can be authored for exactly this combination. */
    if (!ps3gl.stats.texenv_unknown)
        ps3gl_log("[ps3gl] NOTE: unregistered texenv sig0=%08x%08x sig1=%08x%08x "
                  "(tmu0 mode=0x%x en=%d, tmu1 mode=0x%x en=%d) -- using modulate\n",
                  (unsigned)(sig0 >> 32), (unsigned)sig0,
                  (unsigned)(sig1 >> 32), (unsigned)sig1,
                  (unsigned)ps3gl.tmu[0].env.mode, ps3gl.tmu[0].enabled,
                  (unsigned)ps3gl.tmu[1].env.mode, ps3gl.tmu[1].enabled);

    return PS3GL_PROG_MODULATE;
}

void ps3gl_shader_select(int prog)
{
    if (prog < 0 || prog >= PS3GL_PROG_COUNT)
        prog = PS3GL_PROG_MODULATE;
    ps3gl.shader_key = prog;
    ps3gl.shader_name = s_program_names[prog];
    ps3gl.stats.texenv_keys[prog]++;
}

void ps3gl_apply_shader(void)
{
    int prog = ps3gl_shader_key();
    int bound = ps3gl.programs[prog].fp ? prog : PS3GL_PROG_MODULATE;
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t mvp_gen;

    ps3gl_shader_select(prog);

    if (prog != bound)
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
        if (ps3gl.programs[bound].fp_ucode)
            rsxLoadFragmentProgramLocation(ctx, ps3gl.programs[bound].fp,
                                           ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
        ps3gl.active_program = bound;
        ps3gl.mvp_uploaded_gen = 0;
        /* New program, new constant bank: re-send every uniform it declares. */
        ps3gl.tmu_env_dirty = (1u << PS3GL_MAX_TMUS) - 1u;
        ps3gl.scale_dirty = 1;
        ps3gl.fog_dirty = 1;
    }

    mvp_gen = ps3gl_get_mvp_generation();
    if (ps3gl.programs[bound].mvp_const && mvp_gen != ps3gl.mvp_uploaded_gen) {
        rsxSetVertexProgramParameter(ctx, ps3gl.programs[bound].vp,
                                     ps3gl.programs[bound].mvp_const,
                                     ps3gl_get_mvp());
        ps3gl.mvp_uploaded_gen = mvp_gen;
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
        }
        if (ps3gl.programs[bound].env1_const && (ps3gl.tmu_env_dirty & 2u)) {
            rsxSetFragmentProgramParameter(ctx, fp, ps3gl.programs[bound].env1_const,
                                           ps3gl.tmu[1].env.color,
                                           ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
            ps3gl.tmu_env_dirty &= ~2u;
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
        }
        /* Fog: uploaded whenever the bound program declares the uniforms.  No
         * shipped program does yet -- AC's fog needs a per-vertex fog factor
         * out of the vertex program, see docs/renderer-integration.md ("fog"). */
        if (ps3gl.programs[bound].fog_color_const && (ps3gl.fog_dirty & 1u)) {
            rsxSetFragmentProgramParameter(ctx, fp, ps3gl.programs[bound].fog_color_const,
                                           ps3gl.fog.color,
                                           ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
            ps3gl.fog_dirty &= ~1u;
        }
        if (ps3gl.programs[bound].fog_params_const && (ps3gl.fog_dirty & 2u)) {
            float params[4];
            params[0] = ps3gl.fog.start;
            params[1] = ps3gl.fog.end;
            params[2] = ps3gl.fog.enabled ? 1.0f : 0.0f;
            params[3] = 0.0f;
            rsxSetFragmentProgramParameter(ctx, fp, ps3gl.programs[bound].fog_params_const,
                                           params, ps3gl.programs[bound].fp_offset,
                                           GCM_LOCATION_RSX);
            ps3gl.fog_dirty &= ~2u;
        }
    }
}

/* True when every water program is present, i.e. AC may enable waterreflect /
 * waterrefract (see the extension string in ps3gl_states.c). */
int ps3gl_shaders_water_ready(void)
{
    if (!ps3gl_ptr)
        return 0;
    return ps3gl.programs[PS3GL_PROG_INTERP_CONST].fp != NULL &&
           ps3gl.programs[PS3GL_PROG_INTERP_CONST_T0].fp != NULL &&
           ps3gl.programs[PS3GL_PROG_INTERP_REFL].fp != NULL &&
           ps3gl.programs[PS3GL_PROG_INTERP_REFL_T0].fp != NULL;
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

/* Overbright: AC's "T * P x 2" wants texel times twice the vertex color. No
 * shipped fragment program can scale, so the factor is folded into the vertex
 * color at emit time (ps3gl_vertices.c / ps3gl_draw.c use this). Documented as
 * an approximation: values above 1.0 saturate instead of staying HDR until the
 * blend. */
float ps3gl_rs_scale_rgb(void)
{
    if (!ps3gl_ptr) return 1.0f;
    /* ac_fp_overbright multiplies by its `scale` uniform, so the CPU must not
     * fold the factor in as well. */
    if (ps3gl.overbright_in_shader)
        return 1.0f;
    if (ps3gl.tmu[0].enabled && ps3gl.tmu[0].env.mode == GL_COMBINE_ARB)
        return (float)ps3gl.tmu[0].env.rgb.scale;
    return 1.0f;
}
