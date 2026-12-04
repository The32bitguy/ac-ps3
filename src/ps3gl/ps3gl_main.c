/* ps3gl_main.c -- ps3gl lifecycle: state allocation, frame bracketing, logging,
 * and the extension entry-point lookup AC's getprocaddress() forwards to. */

#include "ps3gl.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

ps3gl_state_t *ps3gl_ptr = NULL;

#ifdef PS3GL_HOST_NULL
/* Counts neutralized RSX commands: a null-build run proves the front end got as
 * far as emitting. */
unsigned long ps3gl_host_rsx_calls = 0;
#endif

static uint32_t s_frame_index = 0;

gcmContextData *ps3gl_get_ctx(void)
{
    return ps3gl_ptr ? ps3gl_ptr->ctx : NULL;
}

void ps3gl_log(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

uint32_t ps3gl_frame_index(void)
{
    return s_frame_index;
}

/* GL initial state, as in the spec (all tests off, depth func LESS,
 * one TMU enabled=false, MODULATE texenv, white current color). */
static void ps3gl_default_state(void)
{
    memset(ps3gl_ptr, 0, sizeof(*ps3gl_ptr));

    ps3gl.rs.depth_func      = GL_LESS;
    ps3gl.rs.depth_mask      = 1;
    ps3gl.rs.blend_src       = GL_ONE;
    ps3gl.rs.blend_dst       = GL_ZERO;
    ps3gl.rs.alpha_func      = GL_ALWAYS;
    ps3gl.rs.cull_face       = GL_BACK;
    ps3gl.rs.front_face      = GL_CCW;
    ps3gl.rs.shade_model     = GL_SMOOTH;
    ps3gl.rs.line_width      = 1.0f;
    ps3gl.rs.polygon_mode    = GL_FILL;
    ps3gl.rs.color_mask_r = ps3gl.rs.color_mask_g = 1;
    ps3gl.rs.color_mask_b = ps3gl.rs.color_mask_a = 1;
    ps3gl.rs.stencil_write_mask = 0xFFFFFFFFu;
    ps3gl.rs.clear_depth     = 1.0f;
    ps3gl.rs.clear_color     = 0x00000000u;
    ps3gl.rs.stencil[0].func = ps3gl.rs.stencil[1].func = GL_ALWAYS;
    ps3gl.rs.stencil[0].mask = ps3gl.rs.stencil[1].mask = 0xFFFFFFFFu;
    ps3gl.rs.stencil[0].sfail = ps3gl.rs.stencil[0].zfail = ps3gl.rs.stencil[0].zpass = GL_KEEP;
    ps3gl.rs.stencil[1] = ps3gl.rs.stencil[0];

    ps3gl.fog.mode    = GL_LINEAR;
    ps3gl.fog.density = 1.0f;
    ps3gl.fog.start   = 0.0f;
    ps3gl.fog.end     = 1.0f;

    ps3gl.imm.prim  = GL_TRIANGLES;
    ps3gl.imm.color = 0xFFFFFFFFu;
    ps3gl.imm.u0 = ps3gl.imm.v0 = 0.0f;
    ps3gl.imm.u1 = ps3gl.imm.v1 = 0.0f;

    ps3gl.active_tmu = 0;
    ps3gl.client_active_tmu = 0;
    ps3gl.matrix_mode = GL_MODELVIEW;
    ps3gl.active_program = -1;
    ps3gl.shader_key = 0;
    ps3gl.shader_name = "none";
    ps3gl.tex_next_name = 1;

    for (int i = 0; i < PS3GL_MAX_TEXTURES; i++)
        ps3gl.textures[i].glname = -1;
    for (int i = 0; i < PS3GL_MAX_LISTS; i++)
        ps3gl.lists[i].used = 0;

    for (int i = 0; i < PS3GL_MAX_TMUS; i++) {
        ps3gl_tmu_t *t = &ps3gl.tmu[i];
        t->env.mode = GL_MODULATE;
        t->env.rgb.combine   = GL_MODULATE;
        t->env.rgb.src[0]    = GL_TEXTURE;
        t->env.rgb.src[1]    = GL_PREVIOUS_ARB;
        t->env.rgb.src[2]    = GL_CONSTANT_ARB;
        t->env.rgb.op[0] = t->env.rgb.op[1] = t->env.rgb.op[2] = GL_SRC_COLOR;
        t->env.rgb.scale     = 1;
        t->env.alpha.combine = GL_MODULATE;
        t->env.alpha.src[0]  = GL_TEXTURE;
        t->env.alpha.src[1]  = GL_PREVIOUS_ARB;
        t->env.alpha.src[2]  = GL_CONSTANT_ARB;
        t->env.alpha.op[0] = t->env.alpha.op[1] = t->env.alpha.op[2] = GL_SRC_ALPHA;
        t->env.alpha.scale   = 1;
        t->env.color[0] = t->env.color[1] = t->env.color[2] = t->env.color[3] = 0.0f;
    }
}

int ps3gl_init(gcmContextData *ctx, uint32_t w, uint32_t h)
{
    if (ps3gl_ptr)
        return 1;

    ps3gl_ptr = (ps3gl_state_t *)malloc(sizeof(ps3gl_state_t));
    if (!ps3gl_ptr) {
        ps3gl_log("[ps3gl] FATAL: cannot allocate ps3gl state\n");
        return 0;
    }
    ps3gl_default_state();

    ps3gl.ctx = ctx;
    ps3gl.screen_w = w ? w : 1280;
    ps3gl.screen_h = h ? h : 720;

    ps3gl.rs.vp_w = (uint16_t)ps3gl.screen_w;
    ps3gl.rs.vp_h = (uint16_t)ps3gl.screen_h;

    ps3gl_matrices_init();
    ps3gl_states_init();
    ps3gl_textures_init();
    ps3gl_vring_init();
    ps3gl_lists_init();
    ps3gl_shaders_init();

    s_frame_index = 0;
    ps3gl_log("[ps3gl] init %ux%u%s\n", ps3gl.screen_w, ps3gl.screen_h,
              ctx ? "" : " (no GCM context: null mode)");
    return 1;
}

void ps3gl_shutdown(void)
{
    if (!ps3gl_ptr)
        return;

    ps3gl_wait_idle(ps3gl.ctx);
    ps3gl_shaders_shutdown();
    ps3gl_lists_shutdown();
    ps3gl_vring_shutdown();
    ps3gl_textures_shutdown();
    ps3gl_states_shutdown();

    free(ps3gl_ptr);
    ps3gl_ptr = NULL;
}

void ps3gl_stats_reset_frame(void)
{
    if (!ps3gl_ptr) return;
    ps3gl.stats.flushes = 0;
    ps3gl.stats.array_draws = 0;
    ps3gl.stats.list_draws = 0;
    ps3gl.stats.clear_calls = 0;
    ps3gl.stats.verts = 0;
    ps3gl.stats.max_batch_verts = 0;
    ps3gl.stats.vring_bytes = 0;
    ps3gl.stats.texenv_unknown = 0;
    memset(ps3gl.stats.texenv_keys, 0, sizeof(ps3gl.stats.texenv_keys));
}

/* A frame starts by taking the *other* vring segment: the fence written at the
 * end of the frame that used it two frames ago has long fired, and the one from
 * last frame does not need to be waited on at all. */
void ps3gl_begin_frame(void)
{
    if (!ps3gl_ptr) return;

    s_frame_index++;
    ps3gl.stats.frame = s_frame_index;

    ps3gl_flush_imm();
    ps3gl_wait_idle(ps3gl.ctx);
    ps3gl_flush_deferred_texture_frees();
    ps3gl_stats_reset_frame();

    ps3gl.vring.cur_seg ^= 1;
    ps3gl.vring.head = 0;
}

void ps3gl_end_frame(void)
{
    if (!ps3gl_ptr) return;

    ps3gl_flush_imm();

    if (ps3gl.vring.head > ps3gl.vring.peak_head)
        ps3gl.vring.peak_head = ps3gl.vring.head;

    /* Tell the RSX to poke this segment's label once everything queued so far
     * has executed; ps3gl_begin_frame waits on the label before reusing it. */
    if (ps3gl.ctx && ps3gl.vring.fence_label[ps3gl.vring.cur_seg]) {
        uint32_t seg = (uint32_t)ps3gl.vring.cur_seg;
        ps3gl.vring.fence_val[seg]++;
        rsxSetWriteBackendLabel(ps3gl.ctx,
                                seg == 0 ? PS3GL_LABEL_VRING_SEG0 : PS3GL_LABEL_VRING_SEG1,
                                ps3gl.vring.fence_val[seg]);
        rsxFlushBuffer(ps3gl.ctx);
    }
}

const ps3gl_stats_t *ps3gl_stats(void)
{
    return ps3gl_ptr ? &ps3gl_ptr->stats : NULL;
}

/* ---------------------------------------------------------------- */
/* Extension entry points                                           */
/* ---------------------------------------------------------------- */
/* AC resolves its ARB/EXT entry points through SDL_GL_GetProcAddress at startup
 * (rendergl.cpp:getprocaddress). On PS3 that function is redirected here, so
 * every extension AC knows about is answered with a ps3gl symbol instead of
 * NULL -- no `hasMT`/`hasST2` fallbacks, no NULL call sites. */
void *ps3gl_GetProcAddress(const char *name)
{
    if (!name) return NULL;

    if (!strcmp(name, "glActiveTextureARB"))       return (void *)glActiveTextureARB;
    if (!strcmp(name, "glClientActiveTextureARB")) return (void *)glClientActiveTextureARB;
    if (!strcmp(name, "glMultiTexCoord2fARB"))     return (void *)glMultiTexCoord2fARB;
    if (!strcmp(name, "glMultiTexCoord3fARB"))     return (void *)glMultiTexCoord3fARB;
    if (!strcmp(name, "glMultiDrawArraysEXT"))     return (void *)glMultiDrawArraysEXT;
    if (!strcmp(name, "glMultiDrawElementsEXT"))   return (void *)glMultiDrawElementsEXT;
    if (!strcmp(name, "glDrawRangeElementsEXT"))   return (void *)glDrawRangeElements;
    if (!strcmp(name, "glActiveStencilFaceEXT"))   return (void *)glActiveStencilFaceEXT;
    if (!strcmp(name, "glStencilOpSeparateATI"))   return (void *)glStencilOpSeparateATI;
    if (!strcmp(name, "glStencilFuncSeparateATI")) return (void *)glStencilFuncSeparateATI;
    return NULL;
}
