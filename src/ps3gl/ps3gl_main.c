/* ps3gl_main.c -- ps3gl lifecycle: state allocation, frame bracketing, logging,
 * and the extension entry-point lookup AC's getprocaddress() forwards to. */

#include "ps3gl.h"
#ifdef PS3
#include "ps3platform.h"   /* acps3_bootlog(): the hardware boot trace */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#ifndef PS3GL_HOST_NULL
#include <unistd.h>   /* usleep: the drain/wrap wait */
#endif

ps3gl_state_t *ps3gl_ptr = NULL;

#ifdef PS3GL_HOST_NULL
/* Counts neutralized RSX commands: a null-build run proves the front end got as
 * far as emitting. */
unsigned long ps3gl_host_rsx_calls = 0;
#endif

static uint32_t s_frame_index = 0;

/* The byte offset of `begin` inside the RSX FIFO (the JUMP target of a wrap).
 *
 * The FIFO is a ring in main memory and put/get/ref are **byte** offsets from
 * its base -- not word offsets, which is what an earlier attempt here assumed
 * and what made its JUMP land 4x too far.  Measured at init from `begin`
 * itself (rsxAddressToOffset), with `put - used` as the fallback; librsx's own
 * rsxResetCommandBuffer hard-codes the value as 4096, and this build measures
 * exactly that, so the two agree. */
static uint32_t s_ring_base = 4096u;

/* Bounded waits on the RSX: 2000 x 50 us = 100 ms.  A FIFO that has not moved
 * by then is not going to, and waiting longer only turns a bad frame into a
 * multi-minute stall (R11 was that, at 100 us x 2000 per readback). */
#define PS3GL_FIFO_WAIT_SPINS 2000
#define PS3GL_FIFO_WAIT_US      50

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
#ifdef PS3
    /* ps3gl_init is the second half of AC's "init: video: mode" stage, and on
       hardware it allocates the 32 MiB vertex ring.  Its first and last lines
       are what separate "the RSX came up" from "the ring/allocations failed". */
    acps3_bootlogf("ACPS3-BOOT: ps3gl_init begin (%ux%u, ctx %s)\n",
                   (unsigned)(w ? w : 1280), (unsigned)(h ? h : 720),
                   ctx ? "given" : "NULL");
#endif
    ps3gl_default_state();

    ps3gl.ctx = ctx;
    ps3gl.screen_w = w ? w : 1280;
    ps3gl.screen_h = h ? h : 720;

    ps3gl.rs.vp_w = (uint16_t)ps3gl.screen_w;
    ps3gl.rs.vp_h = (uint16_t)ps3gl.screen_h;

    ps3gl_matrices_init();
    /* Shaders before states (R13): ps3gl_states_init() assembles GL_EXTENSIONS
     * from ps3gl_shaders_water_ready(), so the four water programs have to be
     * loaded *before* the extension string is built.  With the old order the
     * string never contained GL_ARB_fragment_program and AC force-disabled
     * waterreflect/waterrefract on every console boot
     * (docs/renderer-integration.md §12.3). */
    ps3gl_shaders_init();
    ps3gl_states_init();
    ps3gl_textures_init();
    ps3gl_vring_init();
    ps3gl_lists_init();

    /* Command-buffer budget (R12): the context may have been created by someone
     * else (ps3video adopts SDL_PSL1GHT's), so its size is measured, not
     * assumed.  Everything is in words, like put/get. */
    ps3gl.fifo.capacity      = 0;
    ps3gl.fifo.used          = 0;
    ps3gl.fifo.last_used     = 0;
    ps3gl.fifo.group_batches = 0;
    ps3gl.fifo.est_batch     = 0;
    ps3gl.fifo.peak_used     = 0;
    ps3gl.fifo.flushes       = 0;
    ps3gl.fifo.drains        = 0;
    ps3gl.fifo.wraps         = 0;
    ps3gl.fifo.bad           = 0;
    ps3gl.fifo.serial        = 0;
    ps3gl.fifo.validated     = 0;
    ps3gl.fifo.emitter       = "init";
    ps3gl.fifo.hist          = 0;
    ps3gl.fifo.say           = 0;
    memset((void *)ps3gl.fifo.history, 0, sizeof(ps3gl.fifo.history));

    s_frame_index = 0;
    ps3gl_log("[ps3gl] init %ux%u%s\n", ps3gl.screen_w, ps3gl.screen_h,
              ctx ? "" : " (no GCM context: null mode)");
#ifdef PS3
    acps3_bootlogf("ACPS3-BOOT: ps3gl ring %u KiB (%u-byte segments), vring base 0x%x\n",
                   (unsigned)(ps3gl.vring.seg_capacity / 1024u),
                   (unsigned)ps3gl.vring.seg_capacity,
                   (unsigned)ps3gl.vring.base_off);
#endif

    if (ctx) {
        uint32_t cap = ps3gl_fifo_capacity();
        uint32_t used_now = ps3gl_fifo_used();
        uint32_t base = 0;

        ps3gl.fifo.last_used = used_now;
        ps3gl.fifo.say = 48;

        /* Where `begin` lives in the FIFO, in bytes: that is the JUMP target a
         * wrap has to use.  rsxAddressToOffset() is the SDK's own translation
         * and works for the console and the host mirror alike; `put - used`
         * (both bytes) is the fallback for a context whose begin is not
         * translatable yet. */
        {
            gcmControlRegister *ctrl = gcmGetControlRegister();

            if (!ctx->begin || rsxAddressToOffset(ctx->begin, &base) != 0 || !base) {
                base = (ctrl && ctrl->put >= used_now * 4u)
                     ? (uint32_t)ctrl->put - used_now * 4u : 0u;
            }
            if (base)
                s_ring_base = base;
        }
        ps3gl_log("[ps3gl] command buffer: %u words (%u KiB) at FIFO byte %u, "
                  "%u words used at init%s\n",
                  (unsigned)cap, (unsigned)(cap / 256u), (unsigned)s_ring_base,
                  (unsigned)used_now,
                  cap ? "" : " -- size unknown, budget check disabled");
#ifdef PS3
        acps3_bootlogf("ACPS3-BOOT: command FIFO %u words (%u KiB) at byte %u\n",
                       (unsigned)cap, (unsigned)(cap / 256u), (unsigned)s_ring_base);
#endif
    }
#ifdef PS3
    acps3_bootlog("ACPS3-BOOT: ps3gl_init done\n");
#endif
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
    ps3gl.stats.array_rejects = 0;
    memset(ps3gl.stats.texenv_keys, 0, sizeof(ps3gl.stats.texenv_keys));
}

/* A frame starts by taking the *other* vring segment: the fence written at the
 * end of the frame that used it two frames ago has long fired, and the one from
 * last frame does not need to be waited on at all. */
static int report_wanted(uint32_t frame);

void ps3gl_begin_frame(void)
{
    if (!ps3gl_ptr) return;

    ps3gl_flush_imm();
    ps3gl_wait_idle(ps3gl.ctx);
    ps3gl_flush_deferred_texture_frees();

    /* Say what the frame that just finished put in the command buffer, in the
     * vertex ring and on the way to the RSX, *before* its counters are reset.
     * The order matters: ps3gl_fifo_report() now names a frame and prints that
     * frame's own draw/vertex/ring numbers, which are gone after
     * ps3gl_stats_reset_frame() and ps3gl.vring.head = 0. */
    ps3gl_fifo_report();
    ps3gl_stats_reset_frame();
    ps3gl.vring.peak_head = 0;

    s_frame_index++;
    ps3gl.stats.frame = s_frame_index;

    /* Arm the per-frame draw trace for the frames the report will print (see
     * report_wanted); ps3gl_submit() reads this flag and records the model-view
     * it sees on the frame's first batch, which is the world pass's camera. */
    ps3gl.trace_frame = report_wanted(s_frame_index);
    ps3gl.trace.have = 0;
    ps3gl.trace.batches3d = 0;
    ps3gl.trace.batches_tex = 0;
    ps3gl.trace.active_tmu = 0;
    ps3gl.trace.verts = 0;
    ps3gl.trace.wverts = 0;
    ps3gl.trace.have_w = 0;
    ps3gl.trace.wmvp_gen = 0;
    ps3gl.trace.nonfinite = 0;
    ps3gl.trace.px_ok = 0;
    ps3gl.trace.mvdepth = ps3gl.mv.depth;
    ps3gl.trace.mv_t[0] = ps3gl.trace.mv_t[1] = ps3gl.trace.mv_t[2] = 0.0f;
    /* W8-L: without this reset the "mvp" line printed frame 1's snapshot for
     * every later frame, which reads exactly like a frozen MVP (and is not). */
    ps3gl.trace.mvp_gen = 0;
    ps3gl.trace.mvp[0] = ps3gl.trace.mvp[1] = 0.0f;
    ps3gl.trace.mvp[2] = ps3gl.trace.mvp[3] = 0.0f;

    /* A frame must never be transformed by a matrix left over from an earlier
     * one.  AC rebuilds the projection and model-view through many passes per
     * frame and ps3gl_apply_matrices() only recomputes the MVP when one of the
     * stacks is dirty, so an entry point that writes a stack without touching
     * the flag leaves the RSX vertex program with a stale MVP -- which reads on
     * screen exactly like the failure this wave chased: every batch submitted,
     * nothing landing (or the world squeezed into a corner).  Marking both
     * stacks dirty here guarantees at least one honest rebuild per frame from
     * whatever the client then loads. */
    ps3gl.mv.dirty = 1;
    ps3gl.proj.dirty = 1;

    /* Same argument one layer out, for the *raster* state (W8-N).
     *
     * ps3gl_apply_states() emits a register group only when one of its fields
     * changed, which is right only if the RSX's copy of that register is known
     * to match.  Nothing guarantees that across a frame boundary: the last
     * write of a frame can be lost to the command buffer (librsx drops a
     * command that does not fit, and ps3gl marks the group clean regardless),
     * or another component can borrow the same register.  When that happens the
     * shim's fields say "depth off, cull off, stencil off" while the hardware
     * still holds the previous pass's values -- and every draw of the frame is
     * rejected by a test the shim believes is disabled, with a healthy FIFO,
     * full draws and no error anywhere.  That is exactly the shape W8-M left
     * behind: 1 450 array draws a frame, correct MVP, correct attributes, valid
     * vertices, and a frame that is the clear colour alone.
     *
     * Re-emitting thirteen registers once per frame costs nothing and makes the
     * frame's first batch independent of whatever the previous frame left in the
     * hardware.  Measured: with the groups re-emitted the world paints; without
     * it, nothing in the frame lands. */
    ps3gl.dirty = PS3GL_DIRTY_ALL;

    ps3gl.vring.cur_seg ^= 1;
    ps3gl.vring.head = 0;

    /* One line of raster state for the first frame: a black screen with a
     * healthy FIFO is decided by these numbers (viewport and scissor extents in
     * particular), and a headless run has no other way to show them. */
    if (s_frame_index == 1) {
        ps3gl_log("[ps3gl] frame 1 state: viewport %ux%u+%d+%d, scissor %s %ux%u+%d+%d, "
                  "depth %s func 0x%x mask %u, cull %s (face 0x%x), blend %s, "
                  "alpha %s\n",
                  (unsigned)ps3gl.rs.vp_w, (unsigned)ps3gl.rs.vp_h,
                  (int)ps3gl.rs.vp_x, (int)ps3gl.rs.vp_y,
                  ps3gl.rs.scissor_enable ? "on" : "off",
                  (unsigned)ps3gl.rs.scissor_w, (unsigned)ps3gl.rs.scissor_h,
                  (int)ps3gl.rs.scissor_x, (int)ps3gl.rs.scissor_y,
                  ps3gl.rs.depth_test_enable ? "test" : "off",
                  (unsigned)ps3gl.rs.depth_func, (unsigned)ps3gl.rs.depth_mask,
                  ps3gl.rs.cull_enable ? "on" : "off", (unsigned)ps3gl.rs.cull_face,
                  ps3gl.rs.blend_enable ? "on" : "off",
                  ps3gl.rs.alpha_test_enable ? "on" : "off");
    }
}

void ps3gl_end_frame(void)
{
    if (!ps3gl_ptr) return;

    ps3gl_flush_imm();

    if (ps3gl.vring.head > ps3gl.vring.peak_head)
        ps3gl.vring.peak_head = ps3gl.vring.head;

    /* What did this frame leave in the colour buffer?  Three one-pixel
     * readbacks (centre, near the top, near the bottom) on the frames the
     * report prints; glReadPixels() drains the FIFO first, so the answer is the
     * frame as the RSX drew it, not a guess from the draw counts.  A frame that
     * submits the world and reads back the clear colour is a state problem; one
     * that reads back world pixels and still looks wrong is a capture problem.
     * The vertex ring is fenced after this, so nothing is overwritten early. */
    if (ps3gl.trace_frame && ps3gl.screen_w && ps3gl.screen_h) {
        /* GL rows run bottom-up: 1/2, 7/8 and 1/8 of the height are the middle,
         * the top band (where the sky is) and the bottom band (where the floor
         * is). */
        static const int probe_y[3] = { 1, 7, 1 };   /* of 2, 8, 8 */
        static const int probe_d[3] = { 2, 8, 8 };
        uint32_t i;

        for (i = 0; i < 3; i++) {
            GLubyte px[3] = { 0, 0, 0 };

            glReadPixels((GLint)(ps3gl.screen_w / 2u),
                         (GLint)((uint32_t)ps3gl.screen_h * (uint32_t)probe_y[i]
                                 / (uint32_t)probe_d[i]),
                         1, 1, GL_RGB, GL_UNSIGNED_BYTE, px);
            ps3gl.trace.px_end[i] = ((uint32_t)px[0] << 16)
                                  | ((uint32_t)px[1] << 8) | (uint32_t)px[2];
        }
        ps3gl.trace.px_ok = 1;
    }

    /* Room for the fence label below: five words (one JUMP + a label write),
     * the same guarantee every other group gets. */
    ps3gl_fifo_guard("end_frame/fence");

    /* Tell the RSX to poke this segment's label once everything queued so far
     * has executed; ps3gl_begin_frame waits on the label before reusing it. */
    if (ps3gl.ctx && ps3gl.vring.fence_label[ps3gl.vring.cur_seg]) {
        uint32_t seg = (uint32_t)ps3gl.vring.cur_seg;
        ps3gl.vring.fence_val[seg]++;
        rsxSetWriteBackendLabel(ps3gl.ctx,
                                seg == 0 ? PS3GL_LABEL_VRING_SEG0 : PS3GL_LABEL_VRING_SEG1,
                                ps3gl.vring.fence_val[seg]);
    }

    /* One publish per frame through the budget accounting, so the validator sees
     * the whole frame's stream and the put/get report is taken from a known
     * point. */
    ps3gl_fifo_flush("end_frame");
}

const ps3gl_stats_t *ps3gl_stats(void)
{
    return ps3gl_ptr ? &ps3gl_ptr->stats : NULL;
}

/* ---------------------------------------------------------------- */
/* Command-buffer budget and stream validation (R12)                */
/* ---------------------------------------------------------------- */
/* Why this exists (docs/renderer-integration.md §11.5): on the client's first
 * in-world frame RPCS3's RSX thread died in RSXFIFO::fetch_u32 with
 * `Verification failed (object: 0x0)`, after decoding a word that is not a
 * command (`?? ?? (0x66616661)`) and a jump to address 0.  That signature is a
 * *desynchronised* FIFO: the RSX is parsing whatever follows the commands it was
 * given, because the writer published a put pointer that the emitted commands do
 * not account for.
 *
 * ps3gl never writes raw command words -- librsx does, one inline function per
 * method, each of which starts with
 *
 *     RSX_CONTEXT_CURRENT_BEGIN(count)
 *         if (context->current + count > context->end)
 *             if (rsxContextCallback(context, count) != 0) return;
 *
 * so a group that reaches the end of the buffer is *dropped* unless the wrap
 * callback installed by the context owner makes room.  On this build the
 * context is not ours (ps3video adopts the one SDL_PSL1GHT created, ps3video.c
 * ps3video_init), and a dropped group is indistinguishable from a group that
 * was never issued: the state machine has already been marked clean, the draw
 * never happens, and if the *drop* happens in the middle of a batch the RSX is
 * left executing a stream ps3gl believes is complete.
 *
 * So ps3gl keeps its own budget: before every group of commands it publishes the
 * pending stream and, if the group would come within PS3GL_FIFO_RESERVE_WORDS of
 * `end`, waits for the RSX to consume what was published.  That makes the wrap
 * callback unreachable from here, and it never depends on the buffer being
 * large enough for a whole frame -- AC's world frame is thousands of batches.
 *
 * Every field used below is plain arithmetic on the (SDK-declared) context
 * struct and the RSX control register: begin/current/end are word pointers and
 * put/get/ref are word offsets, which is also what makes this compilable and
 * assertable in the host null build (src/ps3gl/host/rsx/gcm_sys.h).
 */

uint32_t ps3gl_fifo_capacity(void)
{
    gcmContextData *ctx;
    uintptr_t begin, end;

    if (!ps3gl_ptr) return 0;
    if (ps3gl.fifo.capacity) return ps3gl.fifo.capacity;

    ctx = ps3gl.ctx;
    if (!ctx || !ctx->begin || !ctx->end) return 0;

    begin = (uintptr_t)ctx->begin;
    end   = (uintptr_t)ctx->end;
    if (end <= begin) return 0;

    ps3gl.fifo.capacity = (uint32_t)((end - begin) / sizeof(uint32_t));
    return ps3gl.fifo.capacity;
}

/* Words written into the buffer so far -- `current` is where the next command
 * word goes, so current - begin is exactly the stream length. */
uint32_t ps3gl_fifo_used(void)
{
    gcmContextData *ctx = ps3gl_ptr ? ps3gl.ctx : NULL;
    uintptr_t begin, cur;

    if (!ctx || !ctx->begin || !ctx->current) return 0;

    begin = (uintptr_t)ctx->begin;
    cur   = (uintptr_t)ctx->current;
    if (cur < begin) return 0;
    if ((uintptr_t)ctx->end > begin && cur > (uintptr_t)ctx->end)
        return (uint32_t)(((uintptr_t)ctx->end - begin) / sizeof(uint32_t));

    ps3gl.fifo.used = (uint32_t)((cur - begin) / sizeof(uint32_t));
    return ps3gl.fifo.used;
}

void ps3gl_fifo_trace(const char *emitter)
{
    int slot;

    if (!ps3gl_ptr || !emitter) return;
    ps3gl.fifo.emitter = emitter;

    slot = ps3gl.fifo.hist;
    if (slot < 0 || slot >= 4) slot = 0;
    strncpy(ps3gl.fifo.history[slot], emitter, sizeof(ps3gl.fifo.history[0]) - 1);
    ps3gl.fifo.history[slot][sizeof(ps3gl.fifo.history[0]) - 1] = 0;
    ps3gl.fifo.hist = (slot + 1) & 3;
}

#if PS3GL_FIFO_DUMP
/* Walk the words librsx emitted since the previous check as NV40 method
 * commands and require the walk to land exactly on `current`.
 *
 * A command word is (argument_count << 18) | method.  The argument count is
 * what the RSX uses to know how many payload words to consume, so a stream whose
 * walk does not end exactly at `current` is a stream the RSX will misparse --
 * which is the R12 signature.  ps3gl cannot know every method number the SDK
 * emits (librsx owns that table), so the check is structural: a plausible
 * argument count, a method inside the NV40 method space, and an exact landing.
 * The point is not to second-guess librsx but to name the *emitter* of the group
 * that broke the stream, since that is what a freeze cannot tell us. */
static void fifo_validate(void)
{
    gcmContextData *ctx = ps3gl.ctx;
    const uint32_t *w;
    uint32_t total, i, cmds = 0;

    if (!ctx || !ctx->begin || !ctx->current) return;
    if ((uintptr_t)ctx->current < (uintptr_t)ctx->begin) return;

    total = (uint32_t)(((uintptr_t)ctx->current - (uintptr_t)ctx->begin) / 4);
    if (total <= ps3gl.fifo.validated) return;   /* nothing new */

    w = ctx->begin;
    i = ps3gl.fifo.validated;                    /* continue where we stopped */
    ps3gl.fifo.validated = total;                /* only report each word once */

    while (i < total) {
        uint32_t word = w[i];
        uint32_t count  = (word >> 18) & 0x7FFu;
        uint32_t method = word & 0x3FFFu;

        /* 256 words is the largest inline payload any NV40 method uses; a larger
         * count means a data word is being read as a command. */
        if (count > 256u || method > 0x3FF0u) {
            if (ps3gl.fifo.bad++ < 4)
                ps3gl_log("[ps3gl] FIFO: word %u/%u is not a command "
                          "(0x%08x count=%u method=0x%x) after '%s'\n",
                          (unsigned)i, (unsigned)total, (unsigned)word,
                          (unsigned)count, (unsigned)method,
                          ps3gl.fifo.emitter ? ps3gl.fifo.emitter : "?");
            return;
        }
        i += 1 + count;
        cmds++;
    }

    if (i != total && ps3gl.fifo.bad++ < 4)
        ps3gl_log("[ps3gl] FIFO: walk ended at word %u, current is %u "
                  "(stream desync after '%s'; %u cmds, peak %u words)\n",
                  (unsigned)i, (unsigned)total,
                  ps3gl.fifo.emitter ? ps3gl.fifo.emitter : "?",
                  (unsigned)cmds, (unsigned)ps3gl.fifo.peak_used);
}
#endif /* PS3GL_FIFO_DUMP */

/* Wait until the RSX's `get` reaches `target` (a byte offset), bounded.
 * Returns 1 when it did.  Every caller keeps its stream valid either way: a
 * timeout is reported and the caller does nothing that depends on the wait. */
#ifndef PS3GL_HOST_NULL
static int fifo_wait_get(uint32_t target, const char *why)
{
    gcmControlRegister *ctrl = gcmGetControlRegister();
    int waited = 0;

    if (!ctrl) return 0;

    while ((uint32_t)ctrl->get != target && waited < PS3GL_FIFO_WAIT_SPINS) {
        usleep(PS3GL_FIFO_WAIT_US);
        waited++;
    }
    if ((uint32_t)ctrl->get != target) {
        ps3gl_log("[ps3gl] WARNING: FIFO %s wait timed out: get=%u want=%u "
                  "put=%u (%u words in flight)\n", why,
                  (unsigned)ctrl->get, (unsigned)target, (unsigned)ctrl->put,
                  (unsigned)(ctrl->put - ctrl->get));
        return 0;
    }
    return 1;
}
#endif /* !PS3GL_HOST_NULL */

/* Wait until the RSX has executed everything published so far. */
int ps3gl_fifo_drain(void)
{
    gcmContextData *ctx = ps3gl_ptr ? ps3gl.ctx : NULL;
#ifndef PS3GL_HOST_NULL
    gcmControlRegister *ctrl = gcmGetControlRegister();

    if (!ctx || !ctrl) return 0;
    if ((uint32_t)ctrl->get == (uint32_t)ctrl->put)
        return 1;                       /* already idle */

    ps3gl.fifo.drains++;
    return fifo_wait_get((uint32_t)ctrl->put, "drain");
#else
    (void)ctx;
    return 1;
#endif
}

/* Take the command buffer back to its start (R12).
 *
 * The FIFO is a ring and put/get/ref are **byte** offsets into it.  A writer
 * wraps it the way librsx's rsxResetCommandBuffer does, and ps3gl now does the
 * same thing -- with the target measured instead of hard-coded:
 *
 *   1. publish what is pending and let the RSX catch up, so nothing between the
 *      last publish and the JUMP is lost;
 *   2. write one JUMP command at `current` (rsxSetJumpCommand: 0x20000000|off,
 *      one word, no payload);
 *   3. set `put` back to the ring base.  A put below get is the hardware's
 *      "finish what is queued, then continue at put" signal, and the JUMP word
 *      just written is what makes the RSX land exactly there;
 *   4. wait until `get == base` -- the RSX is now writing/reading at the start
 *      again -- and only then reset `current` locally.
 *
 * Why this and not libgcm's callback: the command buffer this build runs on is
 * SDL_PSL1GHT's, and it is only 7168 words (28 KiB).  AC's first world frame
 * emits far more than that, so the callback at `end` runs dozens of times per
 * frame, and each of those is a wrap ps3gl does not control, does not record
 * and -- per the freeze in docs/renderer-integration.md §11.5 -- that the RSX
 * does not survive.  Wrapping here, while the RSX is idle and with the target
 * measured, keeps the emitted stream and the hardware's position in lockstep;
 * the guard below never lets `current` reach `end`, so that callback can no
 * longer fire at all. */
void ps3gl_fifo_wrap(void)
{
    gcmContextData *ctx = ps3gl_ptr ? ps3gl.ctx : NULL;
#ifndef PS3GL_HOST_NULL
    gcmControlRegister *ctrl = gcmGetControlRegister();
    uint32_t put;

    if (!ctx || !ctx->begin || !ctrl) return;

    rsxFlushBuffer(ctx);
    put = (uint32_t)ctrl->put;

    if ((uint32_t)ctrl->get != put && !ps3gl_fifo_drain()) {
        /* The RSX stopped consuming.  Do not move `current`: leaving the stream
         * where it is keeps a slow frame valid, and the guard still refuses to
         * write past `end`. */
        ps3gl_log("[ps3gl] WARNING: FIFO wrap skipped, RSX did not drain "
                  "(put=%u get=%u, %u words used)\n",
                  (unsigned)put, (unsigned)ctrl->get,
                  (unsigned)ps3gl_fifo_used());
        return;
    }

    rsxSetJumpCommand(ctx, s_ring_base);
    ctrl->put = s_ring_base;            /* the wrap signal */

    if (!fifo_wait_get(s_ring_base, "wrap")) {
        /* The RSX never took the JUMP: leave `current` alone (it still has the
         * JUMP word in front of it) and let the caller continue; the next guard
         * will try again.  Counted, because a wrap that does not complete leaves
         * `current` near `end` and every later group is then refused by librsx
         * (the R12 desync) -- W8-L needs that number next to the draw counts. */
        ps3gl.fifo.wrap_fail++;
        return;
    }

    ctx->current = ctx->begin;
    ps3gl.fifo.wraps++;
    ps3gl.fifo.last_used = 0;
    ps3gl.fifo.validated = 0;
    ps3gl.fifo.peak_used = 0;
    if (ps3gl.fifo.wraps <= 4u || (ps3gl.fifo.wraps % 128u) == 0u)
        ps3gl_log("[ps3gl] FIFO: wrap %u, byte %u -> base %u (%u words free)\n",
                  (unsigned)ps3gl.fifo.wraps, (unsigned)put,
                  (unsigned)s_ring_base, (unsigned)ps3gl_fifo_capacity());
#else
    (void)ctx;
#endif
}

void ps3gl_fifo_flush(const char *emitter)
{
    gcmContextData *ctx = ps3gl_ptr ? ps3gl.ctx : NULL;
    uint32_t used, emitted;

    if (!ps3gl_ptr || !ctx) return;

    used = ps3gl_fifo_used();

    /* A `current` that went backwards is librsx's wrap callback resetting the
     * buffer under us -- exactly the path this guard exists to avoid. */
    if (used + 8 < ps3gl.fifo.last_used) {
        ps3gl.fifo.wraps++;
        if (ps3gl.fifo.wraps <= 3)
            ps3gl_log("[ps3gl] WARNING: command buffer wrapped (%u -> %u words) "
                      "after '%s'; capacity %u\n",
                      (unsigned)ps3gl.fifo.last_used, (unsigned)used,
                      emitter ? emitter : "?", (unsigned)ps3gl.fifo.capacity);
        ps3gl.fifo.validated = 0;
    }

#if PS3GL_FIFO_DUMP
    fifo_validate();
#endif

    rsxFlushBuffer(ctx);

    emitted = used > ps3gl.fifo.last_used ? used - ps3gl.fifo.last_used : 0;
    if (ps3gl.fifo.group_batches) {
        uint32_t per = emitted / ps3gl.fifo.group_batches;
        /* Self-tuning estimate: a batch costs state + matrices + two texture
         * binds + the program apply + the draw itself.  Clamped so one cheap
         * frame cannot make the guard blind and one expensive one cannot make it
         * stall on every batch. */
        if (per < 8u) per = 8u;
        if (per > 4096u) per = 4096u;
        ps3gl.fifo.est_batch = ps3gl.fifo.est_batch
                             ? (ps3gl.fifo.est_batch * 3u + per) / 4u
                             : per;
        ps3gl.fifo.group_batches = 0;
    }
    ps3gl.fifo.last_used = used;
    ps3gl.fifo.flushes++;

    if (used > ps3gl.fifo.peak_used)
        ps3gl.fifo.peak_used = used;

#if PS3GL_FIFO_DUMP
    if (ps3gl.fifo.say > 0) {
        gcmControlRegister *ctrl = gcmGetControlRegister();
        ps3gl.fifo.say--;
        ps3gl_log("[ps3gl] FIFO: put=%u get=%u ref=0x%08x used=%u/%u words "
                  "est=%u/batch emitter=%s\n",
                  ctrl ? (unsigned)ctrl->put : 0u,
                  ctrl ? (unsigned)ctrl->get : 0u,
                  ctrl ? (unsigned)ctrl->ref : 0u,
                  (unsigned)used, (unsigned)ps3gl.fifo.capacity,
                  (unsigned)ps3gl.fifo.est_batch,
                  emitter ? emitter : "?");
    }
#endif
}

void ps3gl_fifo_guard(const char *emitter)
{
    uint32_t used, capacity, reserve;

    if (!ps3gl_ptr || !ps3gl.ctx) return;

    ps3gl_fifo_trace(emitter);

    capacity = ps3gl_fifo_capacity();
    if (!capacity) return;          /* no GCM context (host null build) */

    used = ps3gl_fifo_used();

    /* Keep room for the group about to be emitted: twice the measured batch
     * cost plus the fixed reserve, capped at half the buffer so a small buffer
     * still makes progress. */
    reserve = ps3gl.fifo.est_batch ? ps3gl.fifo.est_batch * 2u : 64u;
    reserve += PS3GL_FIFO_RESERVE_WORDS;
    if (reserve > capacity / 2u) reserve = capacity / 2u;

    if (used + reserve >= capacity) {
        /* The group would not fit: publish, wait for the RSX, and take the
         * buffer back to its start under ps3gl's own control (R12).  Never let
         * `current` reach `end`, because librsx's reaction to that is its wrap
         * callback -- the path that desynchronised the stream. */
        ps3gl_fifo_wrap();
    } else if (ps3gl.fifo.group_batches >= PS3GL_FIFO_MAX_GROUP) {
        /* Periodic publish: lets the RSX run in parallel and gives the batch
         * cost estimate something to measure. */
        ps3gl_fifo_flush(emitter);
    }

#if PS3GL_FIFO_DUMP
    /* First frame only, bounded: the emitter lineage of the very first in-world
     * frame is the forensic record a freeze needs, and 48 lines is cheap. */
    if (ps3gl.fifo.say > 0 && ps3gl.stats.frame <= 1u) {
        gcmControlRegister *ctrl = gcmGetControlRegister();
        ps3gl.fifo.say--;
        ps3gl_log("[ps3gl] FIFO: batch '%s' at word %u/%u (put=%u get=%u)\n",
                  emitter ? emitter : "?", (unsigned)used, (unsigned)capacity,
                  ctrl ? (unsigned)ctrl->put : 0u,
                  ctrl ? (unsigned)ctrl->get : 0u);
    }
#endif
}

/* Does the per-frame report print this frame?  The first two dozen frames are
 * the ones a map load goes through, and a vanish happens in them; after that a
 * sample every 60 frames is enough to show the steady state is still drawing.
 * ps3gl_submit() uses the same predicate to decide whether to collect the
 * vertex bbox, so the scan costs nothing on the frames nobody reads. */
static int report_wanted(uint32_t frame)
{
    return frame <= 24u || (frame % 60u) == 0u;
}

void ps3gl_fifo_report(void)
{
    static uint32_t last_batches;
    uint32_t frame, batches;
    int say;

    if (!ps3gl_ptr || !ps3gl.ctx) return;

    frame = ps3gl.stats.frame;
    batches = ps3gl.fifo.batches;

    /* A world pass that stops being emitted is silent: the log keeps saying
     * "60 fps" while the frame is the clear colour.  So a frame whose batch
     * volume falls by more than a quarter is printed too. */
    say = report_wanted(frame)
       || (frame > 4u && (uint64_t)batches * 4u < (uint64_t)last_batches * 3u);

    if (say) {
        gcmControlRegister *ctrl = gcmGetControlRegister();

        ps3gl_log("[ps3gl] frame %u: draws %u (array %u imm %u list %u rej %u) "
                  "verts %u max %u | batches %u serial %u | "
                  "ring head %u/%u peak %u carves %u drops %u ovf %u bad %u | "
                  "fifo used %u/%u peak %u flush %u drain %u wrap %u fail %u est %u",
                  (unsigned)frame,
                  (unsigned)(ps3gl.stats.array_draws + ps3gl.stats.flushes
                             + ps3gl.stats.list_draws),
                  (unsigned)ps3gl.stats.array_draws, (unsigned)ps3gl.stats.flushes,
                  (unsigned)ps3gl.stats.list_draws,
                  (unsigned)ps3gl.stats.array_rejects,
                  (unsigned)ps3gl.stats.verts,
                  (unsigned)ps3gl.stats.max_batch_verts,
                  (unsigned)batches, (unsigned)ps3gl.fifo.serial,
                  (unsigned)ps3gl.vring.head, (unsigned)ps3gl.vring.seg_capacity,
                  (unsigned)ps3gl.vring.peak_head,
                  (unsigned)ps3gl.vring.carves, (unsigned)ps3gl.vring.drops,
                  (unsigned)ps3gl.vring.overflow,
                  (unsigned)ps3gl.vring.misaligned,
                  (unsigned)ps3gl_fifo_used(),
                  (unsigned)ps3gl.fifo.capacity,
                  (unsigned)ps3gl.fifo.peak_used,
                  (unsigned)ps3gl.fifo.flushes, (unsigned)ps3gl.fifo.drains,
                  (unsigned)ps3gl.fifo.wraps, (unsigned)ps3gl.fifo.wrap_fail,
                  (unsigned)ps3gl.fifo.est_batch);
#if PS3GL_FIFO_DUMP
        if (ctrl)
            ps3gl_log(" put %u get %u ref 0x%08x label %u",
                      (unsigned)ctrl->put, (unsigned)ctrl->get,
                      (unsigned)ctrl->ref,
                      (unsigned)*(volatile uint32_t *)
                          gcmGetLabelAddress(PS3GL_LABEL_CMD_SERIAL));
#else
        (void)ctrl;
#endif
        ps3gl_log("\n");

#ifdef PS3
        /* TEMPORARY (W8-L diagnosis): the engine's own cull inputs.  AC removes
         * the whole world when `odist` (= fog * 1.5) is small or when the ray
         * table says a wall is 2 cells away in every direction
         * (src/worldocull.cpp).  Remove this block once the cause is fixed. */
        {
            extern int   fog;          /* rendergl.cpp: VARF(fog, ...) */
            extern float odist;        /* worldocull.cpp */
            extern float rdist[];      /* worldocull.cpp: [512] */
            extern unsigned char ocull;
            extern int   stats[];      /* worldrender.cpp: cubes drawn per mip */
            extern void *world;        /* world.cpp: sqr *world, the map data */
            extern void *wmip[];       /* world.cpp: sqr *wmip[], mips of it */
            extern int   lod;          /* worldrender.cpp: dynamic LOD */
            float lo = 1e30f, hi = -1e30f;
            int wall2 = 0, i;

            for (i = 0; i < 512; i++) {
                if (rdist[i] < lo) lo = rdist[i];
                if (rdist[i] > hi) hi = rdist[i];
                if (rdist[i] <= 2.0f) wall2++;
            }
            ps3gl_log("[ps3gl] frame %u: 3D batches %u (textured %u, active_tmu %d) | "
                      "ac fog %d odist %.1f ocull %d lod %d "
                      "rdist[%.1f .. %.1f] near2 %d/512 | world cubes %d %d %d %d | "
                      "world 0x%x wmip0 0x%x ring 0x%x..0x%x\n",
                      (unsigned)frame, (unsigned)ps3gl.trace.batches3d,
                      (unsigned)ps3gl.trace.batches_tex, ps3gl.trace.active_tmu,
                      fog, (double)odist, (int)ocull, lod, (double)lo, (double)hi, wall2,
                      stats[0], stats[1], stats[2], stats[3],
                      (unsigned)(uintptr_t)world, (unsigned)(uintptr_t)wmip[0],
                      (unsigned)(uintptr_t)ps3gl.vring.base,
                      (unsigned)((uintptr_t)ps3gl.vring.base + PS3GL_VRING_SIZE));
        }
#endif

        /* What the frame actually asked the RSX to fetch, and from where.  A
         * bbox that no longer spans the map is a client that stopped submitting
         * the world; a bbox that does span it, with nothing on screen, is a
         * state/program problem instead.  `nonfinite` catches a camera or a
         * model that went NaN. */
        if (ps3gl.trace.have && ps3gl.trace.verts) {
            ps3gl_log("[ps3gl] frame %u: bbox (%.1f %.1f %.1f)..(%.1f %.1f %.1f) "
                      "verts %u nonfinite %u | mv depth %d translate %.1f %.1f %.1f "
                      "eye %.1f %.1f %.1f pitch %.1f yaw %.1f fovy %.1f | "
                      "tmu0 %s tex %d prog %d depth %s mask %d func 0x%x blend %d "
                      "cull %d projzz %.3f clear 0x%08x\n"
                      "[ps3gl] frame %u: world bbox (%.0f %.0f %.0f)..(%.0f %.0f %.0f) "
                      "verts %u of %u\n",
                      (unsigned)frame,
                      (double)ps3gl.trace.min[0], (double)ps3gl.trace.min[1],
                      (double)ps3gl.trace.min[2],
                      (double)ps3gl.trace.max[0], (double)ps3gl.trace.max[1],
                      (double)ps3gl.trace.max[2],
                      (unsigned)ps3gl.trace.verts,
                      (unsigned)ps3gl.trace.nonfinite,
                      ps3gl.trace.mvdepth,
                      (double)ps3gl.trace.mv_t[0], (double)ps3gl.trace.mv_t[1],
                      (double)ps3gl.trace.mv_t[2],
                      (double)ps3gl.trace.eye[0], (double)ps3gl.trace.eye[1],
                      (double)ps3gl.trace.eye[2],
                      (double)ps3gl.trace.pitch, (double)ps3gl.trace.yaw,
                      (double)ps3gl.trace.fovy,
                      ps3gl.trace.tmu0_enabled ? "on" : "off",
                      ps3gl.trace.tmu0_tex, ps3gl.trace.prog,
                      ps3gl.trace.depth_test ? "on" : "off",
                      ps3gl.trace.depth_mask, (unsigned)ps3gl.trace.depth_func,
                      ps3gl.trace.blend, ps3gl.trace.cull,
                      (double)ps3gl.trace.proj_zz,
                      (unsigned)ps3gl.trace.clear_color,
                      (unsigned)frame,
                      (double)ps3gl.trace.wmin[0], (double)ps3gl.trace.wmin[1],
                      (double)ps3gl.trace.wmin[2],
                      (double)ps3gl.trace.wmax[0], (double)ps3gl.trace.wmax[1],
                      (double)ps3gl.trace.wmax[2],
                      (unsigned)ps3gl.trace.wverts,
                      (unsigned)ps3gl.trace.verts);
            ps3gl_log("[ps3gl] frame %u: world mvp %.5f %.5f %.5f %.5f gen %u "
                      "proj %.5f %.5f %.5f %.5f %.5f %.5f\n",
                      (unsigned)frame,
                      (double)ps3gl.trace.wmvp[0], (double)ps3gl.trace.wmvp[1],
                      (double)ps3gl.trace.wmvp[2], (double)ps3gl.trace.wmvp[3],
                      (unsigned)ps3gl.trace.wmvp_gen,
                      (double)ps3gl.trace.pj[0], (double)ps3gl.trace.pj[1],
                      (double)ps3gl.trace.pj[2], (double)ps3gl.trace.pj[3],
                      (double)ps3gl.trace.pj[4], (double)ps3gl.trace.pj[5]);
            ps3gl_log("[ps3gl] frame %u: mvp %.5f %.5f %.5f %.5f gen %u | "
                      "stacks mv %d proj %d tex %d dirty %d/%d/%d\n",
                      (unsigned)frame,
                      (double)ps3gl.trace.mvp[0], (double)ps3gl.trace.mvp[1],
                      (double)ps3gl.trace.mvp[2], (double)ps3gl.trace.mvp[3],
                      (unsigned)ps3gl.trace.mvp_gen,
                      ps3gl.mv.depth, ps3gl.proj.depth, ps3gl.tex[0].depth,
                      (int)ps3gl.mv.dirty, (int)ps3gl.proj.dirty,
                      (int)ps3gl.tex[0].dirty);
            if (ps3gl.trace.px_ok)
                ps3gl_log("[ps3gl] frame %u: pixels mid %06x top %06x bottom %06x "
                          "(AC readback, GL bottom-up)\n",
                          (unsigned)frame,
                          (unsigned)ps3gl.trace.px_end[0],
                          (unsigned)ps3gl.trace.px_end[1],
                          (unsigned)ps3gl.trace.px_end[2]);
        }
    }
    last_batches = batches;

    ps3gl.fifo.peak_used = ps3gl_fifo_used();
    ps3gl.fifo.flushes = 0;
    ps3gl.fifo.drains = 0;
    ps3gl.fifo.wraps = 0;
    ps3gl.fifo.wrap_fail = 0;
    ps3gl.fifo.batches = 0;
    ps3gl.stats.array_rejects = 0;
    /* Keep a few lines of per-batch trace for the first frames: a freeze shows
     * nothing after the fact, so the last emitter has to be printed before it
     * happens.  Anomalies and wraps are always printed. */
    if (ps3gl.stats.frame <= 8u && ps3gl.fifo.say < 8)
        ps3gl.fifo.say = 8;
    else
        ps3gl.fifo.say = 0;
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
