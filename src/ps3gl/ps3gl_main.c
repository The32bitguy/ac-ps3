/* ps3gl_main.c -- ps3gl lifecycle: state allocation, frame bracketing, logging,
 * and the extension entry-point lookup AC's getprocaddress() forwards to. */

#include "ps3gl.h"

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

/* The FIFO word offset of `begin`, sampled once at init as put - used.
 *
 * The RSX FIFO is a ring in main memory: put/get are word offsets from its base,
 * and librsx places the command buffer 4096 words into it (which is why its own
 * wrap helper, rsxResetCommandBuffer, jumps to a literal 4096).  Measuring the
 * offset instead of assuming it keeps the JUMP target honest if the SDK layout
 * ever differs, and lets the init line print the numbers the guard works from. */
static uint32_t s_fifo_bias = 4096u;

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

    if (ctx) {
        uint32_t cap = ps3gl_fifo_capacity();
        ps3gl.fifo.last_used = ps3gl_fifo_used();
        ps3gl.fifo.say = 48;
        {
            /* Where `begin` sits in the FIFO ring: put counts from the ring base,
             * so put - used is the word offset a wrap has to jump back to.  The
             * SDK places the command buffer at word 4096, which is the constant
             * librsx's own rsxResetCommandBuffer uses -- measure, then check. */
            gcmControlRegister *ctrl = gcmGetControlRegister();
            if (ctrl && ctrl->put >= ps3gl.fifo.last_used)
                s_fifo_bias = (uint32_t)ctrl->put - ps3gl.fifo.last_used;
        }
        ps3gl_log("[ps3gl] command buffer: %u words (%u KiB) at FIFO word %u, "
                  "%u used at init%s\n",
                  (unsigned)cap, (unsigned)(cap / 256u), (unsigned)s_fifo_bias,
                  (unsigned)ps3gl.fifo.last_used,
                  cap ? "" : " -- size unknown, budget check disabled");
    }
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

    /* Say what the previous frame put in the command buffer before resetting the
     * per-frame counters: capacity, high-water mark, drains, wraps, and how far
     * the RSX got through the front-end labels (R12 forensics). */
    ps3gl_fifo_report();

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

void ps3gl_fifo_drain(void)
{
    gcmContextData *ctx = ps3gl_ptr ? ps3gl.ctx : NULL;
#ifndef PS3GL_HOST_NULL
    gcmControlRegister *ctrl = gcmGetControlRegister();
    int waited = 0;

    if (!ctx || !ctrl) return;

    /* Bounded: 4000 x 50 us = 200 ms.  A drain that takes longer means the RSX
     * is not consuming, and spinning forever would turn a bad frame into a
     * hang -- the caller keeps its stream valid either way, because the guard
     * still refuses to write past `end`. */
    while ((ctrl->put - ctrl->get) > 0 && waited < 4000) {
        usleep(50);
        waited++;
    }
    if (waited)
        ps3gl.fifo.drains++;
    if (waited >= 4000)
        ps3gl_log("[ps3gl] WARNING: FIFO drain timed out (put=%u get=%u "
                  "capacity=%u)\n", (unsigned)ctrl->put, (unsigned)ctrl->get,
                  (unsigned)ps3gl.fifo.capacity);
#else
    (void)ctx;
#endif
}

/* Why ps3gl does not wrap the command buffer itself.
 *
 * The context is created by libgcm (rsxInit -> gcmInitBodyEx) and librsx drives
 * it: every command setter starts with RSX_CONTEXT_CURRENT_BEGIN(count), which
 * calls context->callback when the window is full.  That callback is libgcm's,
 * and it hands librsx a *new segment* of the default command buffer
 * (rsxSetupContextData updates begin/current/end).  Measured on RPCS3:
 * put reached 24 016 words while one segment is 7 167, and the client kept
 * rendering -- so the FIFO is a pool of segments and the segment window is not
 * the ring.  A hand-written JUMP back to `begin` (what rsxResetCommandBuffer
 * does internally, with a hard-coded 4096) therefore jumps relative to a base
 * ps3gl cannot know: it is only correct when begin happens to be the ring start,
 * and it hung the client when it was not.
 *
 * What ps3gl does instead: publish early (ps3gl_fifo_guard) so a group of
 * commands never has to straddle a segment boundary, and let libgcm switch
 * segments.  Both are cheap, and neither needs to know the ring geometry.
 */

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
    uint32_t used, capacity, reserve, need;

    if (!ps3gl_ptr || !ps3gl.ctx) return;

    ps3gl_fifo_trace(emitter);

    capacity = ps3gl_fifo_capacity();
    if (!capacity) return;          /* no GCM context (host null build) */

    used = ps3gl_fifo_used();

    /* Publish before the group would eat into the reserve.  `need` is the
     * measured batch cost plus the fixed reserve, capped at a quarter of the
     * buffer so a tiny buffer still makes progress. */
    reserve = ps3gl.fifo.est_batch ? ps3gl.fifo.est_batch * 2u : 64u;
    reserve += PS3GL_FIFO_RESERVE_WORDS;
    if (reserve > capacity / 2u) reserve = capacity / 2u;
    need = capacity - reserve;

    if (used >= need || ps3gl.fifo.group_batches >= PS3GL_FIFO_MAX_GROUP) {
        ps3gl_fifo_flush(emitter);
        used = ps3gl_fifo_used();
        if (used + reserve >= capacity) {
            /* The buffer is close to full even after publishing: let the RSX
             * execute what it has, then wrap under our own control.  Doing the
             * wrap here (rather than letting librsx's callback do it) is what
             * keeps the hardware FIFO and ps3gl's idea of the stream in step. */
            /* Nothing is in flight for long: one publish lets the RSX run,
             * and the next group starts from the new segment libgcm hands us. */
            ps3gl_fifo_drain();
        }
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

void ps3gl_fifo_report(void)
{
    if (!ps3gl_ptr || !ps3gl.ctx) return;

#if PS3GL_FIFO_DUMP
    {
        gcmControlRegister *ctrl = gcmGetControlRegister();
        ps3gl_log("[ps3gl] FIFO frame %u: used %u/%u words peak, est %u/batch, "
                  "%u flushes, %u drains, %u wraps, %u bad, label %u; "
                  "put=%u get=%u ref=0x%08x\n",
                  (unsigned)ps3gl.stats.frame,
                  (unsigned)ps3gl.fifo.peak_used, (unsigned)ps3gl.fifo.capacity,
                  (unsigned)ps3gl.fifo.est_batch, (unsigned)ps3gl.fifo.flushes,
                  (unsigned)ps3gl.fifo.drains, (unsigned)ps3gl.fifo.wraps,
                  (unsigned)ps3gl.fifo.bad,
                  (unsigned)*(volatile uint32_t *)gcmGetLabelAddress(PS3GL_LABEL_CMD_SERIAL),
                  ctrl ? (unsigned)ctrl->put : 0u,
                  ctrl ? (unsigned)ctrl->get : 0u,
                  ctrl ? (unsigned)ctrl->ref : 0u);
    }
#else
    ps3gl_log("[ps3gl] FIFO frame %u: used %u/%u words peak, est %u/batch, "
              "%u drains\n",
              (unsigned)ps3gl.stats.frame, (unsigned)ps3gl.fifo.peak_used,
              (unsigned)ps3gl.fifo.capacity, (unsigned)ps3gl.fifo.est_batch,
              (unsigned)ps3gl.fifo.drains);
#endif

    ps3gl.fifo.peak_used = ps3gl_fifo_used();
    ps3gl.fifo.flushes = 0;
    ps3gl.fifo.drains = 0;
    ps3gl.fifo.wraps = 0;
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
