/* ps3gl_draw.c -- GL-to-RSX: draw submission.
 *
 * Two entry shapes, one emitter:
 *   immediate mode  -> ps3gl_flush_imm() -> ps3gl_draw_vertices()
 *   client arrays   -> glDrawElements/glDrawArrays/glMultiDraw* -> expand into
 *                      the ring -> ps3gl_submit()
 *
 * Both end in exactly one rsxDrawVertexArray per batch after the state, matrix,
 * texture and program groups have been applied. Indexed draws are expanded to
 * un-indexed vertices on the PPE: AC's indexed geometry is model triangles from
 * vertmodel.h (a few thousand verts per batch), and skipping index staging keeps
 * the ring free of a second allocation pattern -- see the perf note in
 * docs/renderer-architecture.md.
 */

#include "ps3gl.h"
#include <math.h>
#include <stdio.h>

/* ---------------------------------------------------------------- */
/* Emitter                                                          */
/* ---------------------------------------------------------------- */

/* W8-L: local, self-contained products so the trace can say which order the
 * MVP actually came out in.  Column-major, out = a * b (standard GL layout). */
static void w8l_mul(float *out, const float *a, const float *b)
{
    float t[16];
    int c, r;
    for (c = 0; c < 4; c++)
        for (r = 0; r < 4; r++)
            t[c * 4 + r] = a[0 * 4 + r] * b[c * 4 + 0]
                         + a[1 * 4 + r] * b[c * 4 + 1]
                         + a[2 * 4 + r] * b[c * 4 + 2]
                         + a[3 * 4 + r] * b[c * 4 + 3];
    for (r = 0; r < 16; r++) out[r] = t[r];
}

/* Emitter label for the FIFO trace, which costs one branch chain per batch and
 * is a string the trace history keeps (so it must stay a literal, not a
 * formatted buffer).  W9: a switch instead of the comparison chain that
 * ps3gl_submit() used to evaluate inline; same three strings, same choice. */
static const char *prim_emitter(GLenum prim)
{
    switch (prim) {
    case GL_QUADS:
    case GL_QUAD_STRIP:
        return "submit/quads";
    case GL_TRIANGLES:
    case GL_TRIANGLE_STRIP:
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
        return "submit/tri";
    default:
        return "submit/other";
    }
}

/* verts already live in the ring at `offset`; just bind, state, draw.
 * R70: with `indexed` set, `ioffset` is the ring offset of `count` 16-bit indices into those vertices and the
 * draw is rsxDrawIndexArray; everything else (budget, state, matrices, textures, program, attribute binds) is shared. */
/* ---------------------------------------------------------------- */
/* r96: immediate-mode quad merge                                    */
/* ---------------------------------------------------------------- */
/* AC draws every HUD string as its own glBegin(GL_QUADS)/glEnd, and each one
 * was a full batch (state/matrix/texture/program applies, four attribute binds,
 * a draw).  With ps3gl_imm_merge on, glEnd of a GL_QUADS block applies the state
 * *now* and leaves the vertices pending; the next glBegin(GL_QUADS) appends to
 * them when the draw-relevant state is still bit-identical, so consecutive
 * same-font strings become one draw.  Anything else (another primitive, any
 * other draw, a clear, a read-back, a frame boundary, or a state change) draws
 * the pending block first, with the RSX state that was applied for it: setters
 * only change ps3gl's CPU copy until the next apply, and every path that writes
 * the RSX outside the applies (glClear, glReadPixels, glCopyTexSubImage2D,
 * begin/end frame, glFlush) already calls ps3gl_flush_imm() first.
 * `immmerge=0` in acps3-dbg.cfg = one draw per glEnd, as before. */
int ps3gl_imm_merge = 0;
uint32_t ps3gl_merge_appends = 0, ps3gl_merge_batches = 0, ps3gl_merge_quads = 0;
typedef struct {
    __typeof__(((ps3gl_state_t *)0)->rs)  rs;
    __typeof__(((ps3gl_state_t *)0)->fog) fog;
    ps3gl_tmu_t tmu[PS3GL_MAX_TMUS];
    int         texdirty[PS3GL_MAX_TMUS];
    float       mv[16], proj[16];
    int         mvdepth, projdepth;
} ps3gl_msnap_t;
static ps3gl_msnap_t s_msnap, s_mcur;
static int s_mpending = 0, s_mflushing = 0;

static void msnap_take(ps3gl_msnap_t *s)
{
    int i;
    memset(s, 0, sizeof(*s));
    memcpy(&s->rs, &ps3gl.rs, sizeof(s->rs));
    memcpy(&s->fog, &ps3gl.fog, sizeof(s->fog));
    for (i = 0; i < PS3GL_MAX_TMUS; i++) {
        memcpy(&s->tmu[i], &ps3gl.tmu[i], sizeof(s->tmu[i]));
        s->tmu[i].dirty = 0;
        s->texdirty[i] = ps3gl.tmu[i].dirty
            | (ps3gl.tmu[i].bound ? (ps3gl.tmu[i].bound->dirty | ps3gl.tmu[i].bound->content_dirty) : 0);
    }
    memcpy(s->mv, ps3gl.mv.stack[ps3gl.mv.depth], sizeof(s->mv));
    memcpy(s->proj, ps3gl.proj.stack[ps3gl.proj.depth], sizeof(s->proj));
}

int ps3gl_imm_pending(void) { return s_mpending; }

/* glEnd of a GL_QUADS block with merging on */
void ps3gl_imm_defer(void)
{
    if (s_mpending) return;            /* appended to a pending block: state is the snapshot's */
    ps3gl_fifo_guard("quads/merge");
    ps3gl.fifo.group_batches++;
    ps3gl_apply_states();
    ps3gl_apply_matrices();
    ps3gl_apply_textures();
    ps3gl_apply_shader();
    msnap_take(&s_msnap);
    s_mpending = 1;
}

/* glBegin(GL_QUADS) while a block is pending: may it append? */
int ps3gl_imm_can_append(void)
{
    if (!s_mpending || ps3gl.imm.prim != GL_QUADS) return 0;
    if (ps3gl.imm.count > PS3GL_MAX_VERTS / 2) return 0;
    msnap_take(&s_mcur);
    return !memcmp(&s_mcur, &s_msnap, sizeof(s_mcur));
}

/* draw the pending block with the state applied for it */
void ps3gl_imm_pending_flush(void)
{
    if (!s_mpending) return;
    s_mflushing = 1;
    if (ps3gl.imm.count > 0) {
        ps3gl_draw_vertices(ps3gl.imm.buf, ps3gl.imm.count, ps3gl.imm.prim);
        ps3gl_merge_batches++;
        ps3gl_merge_quads += (uint32_t)ps3gl.imm.count / 4u;
    }
    s_mflushing = 0;
    s_mpending = 0;
    ps3gl.imm.count = 0;
}

static void submit_impl(const ps3gl_vertex_t *verts, uint32_t offset, int count, GLenum prim, int indexed, uint32_t ioffset)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t gcm_prim;
    uint16_t stride = PS3GL_VERTEX_SIZE;

    (void)verts;

    if (count <= 0)
        return;

    /* r96: any other batch draws a pending merged block first, before its own
       applies change the RSX state the block was prepared with */
    if (s_mpending && !s_mflushing)
        ps3gl_imm_pending_flush();

    /* Per-frame submission accounting (W8-L).  ps3gl.fifo.batches is the number
     * of batches this frame actually handed the RSX; it is printed beside the
     * client's own draw counters by ps3gl_fifo_report(), so "the world stopped"
     * can be attributed to the client (fewer batches) or to the ring/FIFO
     * (drops, wraps, failures) from one line of log. */
    ps3gl.fifo.batches++;

    /* Frames the report prints also get a bbox of what was submitted: a world
     * pass that is still being handed to the RSX but no longer covers the map
     * (or contains NaN) is visible there and nowhere else. */
    if (ps3gl.trace_frame && verts) {
        int i;
        int persp = ps3gl.proj.stack[ps3gl.proj.depth][15] == 0.0f;

        if (persp) ps3gl.trace.batches3d++;
        if (persp && ps3gl.tmu[0].enabled && ps3gl.tmu[0].bound)
            ps3gl.trace.batches_tex++;
        ps3gl.trace.active_tmu = ps3gl.active_tmu;
        if (!ps3gl.trace.have && persp) {
            const float *mv = ps3gl.mv.stack[ps3gl.mv.depth];

            ps3gl.trace.have = 1;
            ps3gl.trace.mvdepth = ps3gl.mv.depth;
            ps3gl.trace.mv_t[0] = mv[12];
            ps3gl.trace.mv_t[1] = mv[13];
            ps3gl.trace.mv_t[2] = mv[14];
            /* The eye position the client is drawing from: the model-view is
             * R * T(-eye), so eye = -R^T * t.  AC's world culling runs on
             * camera1->o, not on the matrix, so this is the coordinate to check
             * against the map's floors -- an eye below the floor or inside a
             * solid square makes computeraytable() declare a wall 2 units away
             * in every direction and the whole world is culled. */
            {
                int a, b;
                for (a = 0; a < 3; a++) {
                    float s = 0.0f;

                    for (b = 0; b < 3; b++)
                        s += mv[a * 4 + b] * mv[12 + b];
                    ps3gl.trace.eye[a] = -s;
                }
            }
            /* Camera orientation and field of view as the client's own matrices
             * express them: AC gates the floor/ceiling passes on `pitch`, and its
             * LOD ladder on `yaw` and `fov` (worldrender.cpp:render_world), so a
             * camera that ends up looking straight down draws no floors at all
             * (and everything else goes with it).  pitch = asin(-R21),
             * yaw = atan2(R02, R22) for R = Rx(-pitch) * Ry(yaw); the vertical
             * field of view is 2*atan(1/proj[5]). */
            {
                const float *pj = ps3gl.proj.stack[ps3gl.proj.depth];
                float s = -mv[6];

                if (s > 1.0f) s = 1.0f;
                if (s < -1.0f) s = -1.0f;
                ps3gl.trace.pitch = (float)(asinf(s) * (180.0 / 3.14159265358979));
                ps3gl.trace.yaw = (float)(atan2f(mv[8], mv[10]) * (180.0 / 3.14159265358979));
                ps3gl.trace.fovy = pj[5] > 0.0001f
                    ? (float)(2.0 * atan2(1.0, (double)pj[5]) * (180.0 / 3.14159265358979))
                    : 0.0f;
            }
            ps3gl.trace.min[0] = ps3gl.trace.max[0] = verts[0].x;
            ps3gl.trace.min[1] = ps3gl.trace.max[1] = verts[0].y;
            ps3gl.trace.min[2] = ps3gl.trace.max[2] = verts[0].z;
            /* The raster/environment state the frame's first batch draws with.
             * Sampled once, before any state change of this frame is applied, so
             * it describes what the client left set at the frame boundary. */
            ps3gl.trace.tmu0_enabled = ps3gl.tmu[0].enabled;
            ps3gl.trace.tmu0_tex = ps3gl.tmu[0].bound ? ps3gl.tmu[0].bound->glname : -1;
            ps3gl.trace.prog = ps3gl.active_program;
            ps3gl.trace.depth_test = ps3gl.rs.depth_test_enable;
            ps3gl.trace.depth_mask = ps3gl.rs.depth_mask;
            ps3gl.trace.depth_func = ps3gl.rs.depth_func;
            ps3gl.trace.blend = ps3gl.rs.blend_enable;
            ps3gl.trace.cull = ps3gl.rs.cull_enable;
            ps3gl.trace.clear_color = ps3gl.rs.clear_color;
            ps3gl.trace.proj_zz = ps3gl.proj.stack[ps3gl.proj.depth][10];
        }
        for (i = 0; i < count; i++) {
            const float v[3] = { verts[i].x, verts[i].y, verts[i].z };
            int a;

            for (a = 0; a < 3; a++) {
                if (v[a] != v[a] || v[a] > 3.0e38f || v[a] < -3.0e38f) {
                    ps3gl.trace.nonfinite++;
                    continue;
                }
                if (v[a] < ps3gl.trace.min[a]) ps3gl.trace.min[a] = v[a];
                if (v[a] > ps3gl.trace.max[a]) ps3gl.trace.max[a] = v[a];
            }
        }
        ps3gl.trace.verts += (uint32_t)count;

        /* The sky box (draw_envbox) and the HUD are tiny batches, and the box
         * alone spans +-fog*4/3, so the frame bbox hides the world's extent.
         * Track the big batches separately: they are the world pass, and their
         * extent says whether the geometry handed to the RSX is still the map or
         * has collapsed (or gone NaN). */
        if (count >= 8) {
            if (!ps3gl.trace.have_w) {
                const float *m = ps3gl_get_mvp();
                const float *pj = ps3gl.proj.stack[ps3gl.proj.depth];

                ps3gl.trace.wmvp[0] = m[0];
                ps3gl.trace.wmvp[1] = m[5];
                ps3gl.trace.wmvp[2] = m[10];
                ps3gl.trace.wmvp[3] = m[15];
                ps3gl.trace.pj[0] = pj[0];
                ps3gl.trace.pj[1] = pj[5];
                ps3gl.trace.pj[2] = pj[10];
                ps3gl.trace.pj[3] = pj[11];
                ps3gl.trace.pj[4] = pj[14];
                ps3gl.trace.pj[5] = pj[15];
                ps3gl.trace.wmvp_gen = ps3gl_get_mvp_generation();
                {
                    const float *mvp = ps3gl_get_mvp();
                    float pm[16], mp[16];

                    w8l_mul(pm, pj, ps3gl.mv.stack[ps3gl.mv.depth]);
                    w8l_mul(mp, ps3gl.mv.stack[ps3gl.mv.depth], pj);
                    ps3gl_log("[ps3gl] world mvp check: stored %.5f %.5f %.5f %.5f"
                              " | proj*mv %.5f %.5f %.5f %.5f"
                              " | mv*proj %.5f %.5f %.5f %.5f\n",
                              (double)mvp[0], (double)mvp[5], (double)mvp[10],
                              (double)mvp[15],
                              (double)pm[0], (double)pm[5], (double)pm[10],
                              (double)pm[15],
                              (double)mp[0], (double)mp[5], (double)mp[10],
                              (double)mp[15]);
                }
                ps3gl.trace.have_w = 1;
            }
            if (!ps3gl.trace.wverts) {
                ps3gl.trace.wmin[0] = ps3gl.trace.wmax[0] = verts[0].x;
                ps3gl.trace.wmin[1] = ps3gl.trace.wmax[1] = verts[0].y;
                ps3gl.trace.wmin[2] = ps3gl.trace.wmax[2] = verts[0].z;
            }
            for (i = 0; i < count; i++) {
                const float w[3] = { verts[i].x, verts[i].y, verts[i].z };
                int a;

                for (a = 0; a < 3; a++) {
                    if (w[a] != w[a] || w[a] > 3.0e38f || w[a] < -3.0e38f)
                        continue;
                    if (w[a] < ps3gl.trace.wmin[a]) ps3gl.trace.wmin[a] = w[a];
                    if (w[a] > ps3gl.trace.wmax[a]) ps3gl.trace.wmax[a] = w[a];
                }
            }
            ps3gl.trace.wverts += (uint32_t)count;
        }
    }

    /* Budget first: a group (state + matrices + textures + program + the draw
     * itself) must fit inside the command buffer, or librsx drops whichever
     * command hits `end` and the RSX is left with a stream that does not match
     * what ps3gl believes it issued -- the R12 desync.  See ps3gl_main.c. */
    ps3gl_fifo_guard(prim_emitter(prim));
    if (!s_mflushing) {
        ps3gl.fifo.group_batches++;
        ps3gl_apply_states();
        ps3gl_apply_matrices();
        ps3gl_apply_textures();
        ps3gl_apply_shader();
    }

    /* The MVP this batch is actually drawn with, taken *after* the applies above
     * (before them it is still the previous pass's value).  World-space vertices
     * pushed through an orthographic matrix land in a corner of the frame, which
     * is the shape this wave measured, so this is the number that names that
     * failure. */
    if (ps3gl.trace_frame && !ps3gl.trace.mvp_gen
        && ps3gl.proj.stack[ps3gl.proj.depth][15] == 0.0f) {
        const float *m = ps3gl_get_mvp();

        ps3gl.trace.mvp[0] = m[0];
        ps3gl.trace.mvp[1] = m[5];
        ps3gl.trace.mvp[2] = m[10];
        ps3gl.trace.mvp[3] = m[15];
        ps3gl.trace.mvp_gen = ps3gl_get_mvp_generation();
    }

    ps3gl.stats.verts += (uint32_t)count;
    if ((uint32_t)count > ps3gl.stats.max_batch_verts)
        ps3gl.stats.max_batch_verts = (uint32_t)count;

    gcm_prim = ps3gl_gl_to_gcm_prim(prim);

    /* Attribute layout as PSL1GHT's rsxBindVertexArrayAttrib expects it:
     * (ctx, attr, frequency, offset, stride, elems, data-type, location).
     * POS is bound with 3 elements: the RSX then supplies w = 1.0, which is
     * what the shared vertex program's dp4 against mvp needs.
     * COLOR0 is 4 x U8 in R,G,B,A memory order -- ps3gl_pack_color() stores the
     * packed A8R8G8B8 word so that its big-endian bytes land in that order. */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_POS, 0,
                             offset + PS3GL_VATTR_POS_OFF, stride, 3,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_COLOR0, 0,
                             offset + PS3GL_VATTR_COLOR_OFF, stride, 4,
                             GCM_VERTEX_DATA_TYPE_U8, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX0, 0,
                             offset + PS3GL_VATTR_TC0_OFF, stride, 2,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX1, 0,
                             offset + PS3GL_VATTR_TC1_OFF, stride, 2,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);

    if (indexed)
        rsxDrawIndexArray(ctx, (u8)gcm_prim, ioffset, (uint32_t)count, GCM_INDEX_TYPE_16B, GCM_LOCATION_RSX);
    else
        rsxDrawVertexArray(ctx, gcm_prim, 0, (uint32_t)count);

    /* Front-end checkpoint: one label write per batch, so a frozen FIFO names
     * the last batch the RSX actually reached (the halo port's technique,
     * docs/renderer-integration.md §11.5).
     *
     * W9-R50: only with `trace=1`.  The label is read by nothing but the trace
     * report (ps3gl_main.c, `label %u`), and it is two FIFO methods on every
     * one of up to ~2600 batches a heavy frame -- more words per frame means more
     * FIFO wraps on the 28 KiB SDK buffer.  The serial itself still counts. */
    ++ps3gl.fifo.serial;
    if (ctx && ps3gl_trace_on())
        rsxSetWriteCommandLabel(ctx, PS3GL_LABEL_CMD_SERIAL, ps3gl.fifo.serial);
}

void ps3gl_submit(const ps3gl_vertex_t *verts, uint32_t offset, int count, GLenum prim)
{
    submit_impl(verts, offset, count, prim, 0, 0);
}

void ps3gl_submit_indexed(uint32_t voffset, uint32_t ioffset, int count, GLenum prim)
{
    submit_impl(NULL, voffset, count, prim, 1, ioffset);
}

void ps3gl_draw_vertices(const ps3gl_vertex_t *verts, int count, GLenum prim)
{
    uint32_t offset = 0;
    ps3gl_vertex_t *dst;

    if (count <= 0)
        return;

    /* ps3gl_vring_alloc() is the guard here: it rejects a count above
     * PS3GL_MAX_BATCH_VERTS (or larger than the free space) before returning, so
     * the memcpy below can never be handed a size the ring does not hold. */
    dst = ps3gl_vring_alloc(count, &offset);
    if (!dst) {
        ps3gl_log("[ps3gl] WARNING: vertex ring full, dropped %d verts (mode 0x%x)\n",
                  count, (unsigned)prim);
        return;
    }

    memcpy(dst, verts, (size_t)count * PS3GL_VERTEX_SIZE);
    ps3gl.stats.flushes++;
    ps3gl_submit(dst, offset, count, prim);
}

void ps3gl_flush_imm(void)
{
    if (!ps3gl_ptr) return;
    if (s_mpending) {               /* r96: a pending merged block (plus anything appended) */
        ps3gl_imm_pending_flush();
        return;
    }
    if (!ps3gl.imm.count)
        return;

    ps3gl_draw_vertices(ps3gl.imm.buf, ps3gl.imm.count, ps3gl.imm.prim);
    ps3gl.imm.count = 0;
}

/* ---------------------------------------------------------------- */
/* Client arrays                                                    */
/* ---------------------------------------------------------------- */

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const void *ptr)
{
    if (!ps3gl_ptr) return;
    ps3gl.va_vertex.ptr = ptr;
    ps3gl.va_vertex.size = size;
    ps3gl.va_vertex.type = type;
    ps3gl.va_vertex.stride = stride;
    /* A declared element count belongs to one array, so binding a new one clears
     * it: the caller re-declares with ps3gl_set_vertex_count() if it wants index
     * buffers validated against the exact extent (see ps3gl_expand_client_arrays). */
    ps3gl.va_vertex.count = 0;
}

void ps3gl_set_vertex_count(int count)
{
    if (!ps3gl_ptr) return;
    ps3gl.va_vertex.count = count < 0 ? 0 : count;
}

void glColorPointer(GLint size, GLenum type, GLsizei stride, const void *ptr)
{
    if (!ps3gl_ptr) return;
    ps3gl.va_color.ptr = ptr;
    ps3gl.va_color.size = size;
    ps3gl.va_color.type = type;
    ps3gl.va_color.stride = stride;
}

void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *ptr)
{
    ps3gl_array_ptr_t *a;
    if (!ps3gl_ptr) return;
    a = &ps3gl.va_texcoord[ps3gl.client_active_tmu < PS3GL_MAX_TMUS
                           ? ps3gl.client_active_tmu : 0];
    a->ptr = ptr;
    a->size = size;
    a->type = type;
    a->stride = stride;
}

void glEnableClientState(GLenum cap)
{
    if (!ps3gl_ptr) return;
    switch (cap) {
    case GL_VERTEX_ARRAY:        ps3gl.client_state |= PS3GL_CS_VERTEX; break;
    case GL_COLOR_ARRAY:         ps3gl.client_state |= PS3GL_CS_COLOR; break;
    case GL_TEXTURE_COORD_ARRAY: ps3gl.client_state |= ps3gl.client_active_tmu == 0
                                                        ? PS3GL_CS_TEX0 : PS3GL_CS_TEX1;
                                 break;
    default: break;
    }
}

void glDisableClientState(GLenum cap)
{
    if (!ps3gl_ptr) return;
    switch (cap) {
    case GL_VERTEX_ARRAY:        ps3gl.client_state &= ~PS3GL_CS_VERTEX; break;
    case GL_COLOR_ARRAY:         ps3gl.client_state &= ~PS3GL_CS_COLOR; break;
    case GL_TEXTURE_COORD_ARRAY: ps3gl.client_state &= ps3gl.client_active_tmu == 0
                                                        ? ~PS3GL_CS_TEX0 : ~PS3GL_CS_TEX1;
                                 break;
    default: break;
    }
}

void glClientActiveTexture(GLenum texture)
{
    int tmu;
    if (!ps3gl_ptr) return;
    tmu = (int)(texture - GL_TEXTURE0_ARB);
    if (tmu >= 0 && tmu < PS3GL_MAX_TMUS)
        ps3gl.client_active_tmu = tmu;
}

void glClientActiveTextureARB(GLenum texture)
{
    glClientActiveTexture(texture);
}

void glActiveTexture(GLenum texture)
{
    int tmu;
    if (!ps3gl_ptr) return;
    tmu = (int)(texture - GL_TEXTURE0_ARB);
    if (tmu >= 0 && tmu < PS3GL_MAX_TMUS)
        ps3gl.active_tmu = tmu;
}

void glActiveTextureARB(GLenum texture)
{
    glActiveTexture(texture);
}

/* ---------------------------------------------------------------- */
/* Client-array index validation (W9)                               */
/* ---------------------------------------------------------------- */

/* Is every index of `indices` inside [0, limit)?
 *
 * One pass over the index array, no pointer arithmetic and no stores.  The
 * well-formed case -- every frame the client actually draws -- now costs one
 * compare per index, and the branch that used to sit in front of *every*
 * attribute read of *every* vertex is gone.  A malformed array is still refused
 * with the same message as before; that path just runs the ordered walk below
 * instead of the copy loop.
 *
 * `limit` is a positive int, so `hi < limit` also proves every index fits an
 * int: an index of 0x80000000 or above fails this test and the refusal path
 * picks the exact message the old loop printed for it. */
static int index_array_in_range(GLenum type, const void *indices,
                                int count, int limit)
{
    int i;

    if (!indices)
        return 1;

    switch (type) {
    case GL_UNSIGNED_SHORT:
    {
        const uint16_t *p = (const uint16_t *)indices;
        int hi = 0;

        for (i = 0; i < count; i++)
            if (p[i] > hi) hi = p[i];
        return hi < limit;
    }
    case GL_UNSIGNED_INT:
    {
        const uint32_t *p = (const uint32_t *)indices;
        uint32_t hi = 0;

        for (i = 0; i < count; i++)
            if (p[i] > hi) hi = p[i];
        return hi < (uint32_t)limit;
    }
    case GL_UNSIGNED_BYTE:
    {
        const uint8_t *p = (const uint8_t *)indices;
        int hi = 0;

        for (i = 0; i < count; i++)
            if (p[i] > hi) hi = p[i];
        return hi < limit;
    }
    default:
        /* Unsupported index type: refused, exactly as the old `default:
         * return -1;` inside the loop did. */
        return 0;
    }
}

/* The refusal.  Walks the index array in element order and reports the *first*
 * offending element with the message the original per-vertex loop printed --
 * same text, same element, same order of precedence between "does not fit an
 * int" and "outside the array".  Only reached after index_array_in_range() has
 * already rejected the array, so no well-formed draw executes it. */
static int reject_index_array(GLenum type, const void *indices, int count,
                              int limit)
{
    int i;

    for (i = 0; i < count; i++) {
        int idx;

        switch (type) {
        case GL_UNSIGNED_SHORT: idx = (int)((const uint16_t *)indices)[i]; break;
        case GL_UNSIGNED_INT:
        {
            uint32_t u = ((const uint32_t *)indices)[i];
            if (u > 0x7FFFFFFFu) {
                ps3gl_log("[ps3gl] WARNING: draw refused: 32-bit index 0x%08x "
                          "does not fit an int\n", (unsigned)u);
                return -1;
            }
            idx = (int)u;
            break;
        }
        case GL_UNSIGNED_BYTE: idx = (int)((const uint8_t *)indices)[i]; break;
        default: return -1;
        }

        if (idx < 0 || idx >= limit) {
            ps3gl_log("[ps3gl] WARNING: draw refused: index %d of %d is outside "
                      "the %d-vertex array\n", idx, (int)count, limit);
            return -1;
        }
    }

    return -1;      /* unreachable: the caller only calls this after a failure */
}

/* ---------------------------------------------------------------- */
/* Client-array expansion                                           */
/* ---------------------------------------------------------------- */

/* The two specialised copies below cover the layout AC's world pass actually
 * binds (rendercubes.cpp:setupstrips): float3 positions, one float2 texcoord
 * set, ubyte4 colours, all in the same strided `vertex` array.  Everything the
 * generic path has to test per vertex -- which arrays exist, what stride they
 * use, whether the colour is ubyte or float, whether it has an alpha byte -- is
 * fixed by the caller's choice of function, so these loops are straight loads,
 * stores and pointer bumps.
 *
 * `overbright` is the client's overbright factor (ps3gl_rs_scale_rgb()); it is
 * the only per-vertex arithmetic the world path needs.  Nothing about the
 * emitted vertices changes: same fields, same order, same values. */
static void expand_world_seq(const uint8_t *pv, int vstride,
                             const uint8_t *pt0, int t0stride,
                             const uint8_t *pc, int cstride,
                             ps3gl_vertex_t *out, int count, float overbright)
{
    int i;

    for (i = 0; i < count; i++) {
        ps3gl_vertex_t *o = &out[i];
        const float *pf = (const float *)pv;
        const float *pt = (const float *)pt0;

        o->x = pf[0];
        o->y = pf[1];
        o->z = pf[2];
        o->w = 1.0f;
        o->u0 = pt[0];
        o->v0 = pt[1];
        o->u1 = 0.0f;
        o->v1 = 0.0f;
        o->color = ps3gl_scale_color(
                       ps3gl_pack_color_ub(pc[0], pc[1], pc[2], pc[3]),
                       overbright);

        pv += vstride;
        pt0 += t0stride;
        pc += cstride;
    }
}

static void expand_world_idx(const uint8_t *vptr, int vstride,
                             const uint8_t *t0ptr, int t0stride,
                             const uint8_t *cptr, int cstride,
                             const void *indices, GLenum type,
                             ps3gl_vertex_t *out, int count, float overbright)
{
    int i;

    /* One loop per index width instead of a switch per vertex. */
    if (type == GL_UNSIGNED_SHORT) {
        const uint16_t *ib = (const uint16_t *)indices;

        for (i = 0; i < count; i++) {
            size_t idx = (size_t)ib[i];
            ps3gl_vertex_t *o = &out[i];
            const float *pf = (const float *)(vptr + idx * (size_t)vstride);
            const float *pt = (const float *)(t0ptr + idx * (size_t)t0stride);
            const uint8_t *c = cptr + idx * (size_t)cstride;

            o->x = pf[0];
            o->y = pf[1];
            o->z = pf[2];
            o->w = 1.0f;
            o->u0 = pt[0];
            o->v0 = pt[1];
            o->u1 = 0.0f;
            o->v1 = 0.0f;
            o->color = ps3gl_scale_color(
                           ps3gl_pack_color_ub(c[0], c[1], c[2], c[3]),
                           overbright);
        }
        return;
    }
    if (type == GL_UNSIGNED_INT) {
        const uint32_t *ib = (const uint32_t *)indices;

        for (i = 0; i < count; i++) {
            size_t idx = (size_t)ib[i];
            ps3gl_vertex_t *o = &out[i];
            const float *pf = (const float *)(vptr + idx * (size_t)vstride);
            const float *pt = (const float *)(t0ptr + idx * (size_t)t0stride);
            const uint8_t *c = cptr + idx * (size_t)cstride;

            o->x = pf[0];
            o->y = pf[1];
            o->z = pf[2];
            o->w = 1.0f;
            o->u0 = pt[0];
            o->v0 = pt[1];
            o->u1 = 0.0f;
            o->v1 = 0.0f;
            o->color = ps3gl_scale_color(
                           ps3gl_pack_color_ub(c[0], c[1], c[2], c[3]),
                           overbright);
        }
        return;
    }
    {
        const uint8_t *ib = (const uint8_t *)indices;

        for (i = 0; i < count; i++) {
            size_t idx = (size_t)ib[i];
            ps3gl_vertex_t *o = &out[i];
            const float *pf = (const float *)(vptr + idx * (size_t)vstride);
            const float *pt = (const float *)(t0ptr + idx * (size_t)t0stride);
            const uint8_t *c = cptr + idx * (size_t)cstride;

            o->x = pf[0];
            o->y = pf[1];
            o->z = pf[2];
            o->w = 1.0f;
            o->u0 = pt[0];
            o->v0 = pt[1];
            o->u1 = 0.0f;
            o->v1 = 0.0f;
            o->color = ps3gl_scale_color(
                           ps3gl_pack_color_ub(c[0], c[1], c[2], c[3]),
                           overbright);
        }
    }
}

/* ---------------------------------------------------------------- */
/* R69: what vertex expansion costs (timers only)                    */
/* ---------------------------------------------------------------- */

/* r68 measured CPU draw submission at about 3.0 ms + 0.53 ms per 1,000 vertices.  These counters (printed as
 * ACPS3-VTX every 300 frames by ps3video.c) split that by layout class: world indexed / sequential (the strips
 * pass) and general indexed / sequential (models etc.), plus the vertex-ring carve and ps3gl_submit() cost per draw.
 * R69's table-driven fast path (`vfast`) was tried, measured no gain at the frame level and removed. */
#if defined(__powerpc__) || defined(__PPC__)
static inline unsigned long long vtx_tb(void)
{
    unsigned long long v;
    __asm__ volatile("mftb %0" : "=r"(v));
    return v;
}
#define VTX_TB_HZ 79800000.0
#else
static inline unsigned long long vtx_tb(void) { return 0; }
#define VTX_TB_HZ 1000000.0
#endif

enum { VC_WI, VC_WS, VC_GI, VC_GS, VC_N };      /* world indexed, world sequential, generic indexed, generic sequential */
static struct { unsigned long long ticks, verts, draws; } vtx_cls[VC_N];
static unsigned long long vtx_alloc_ticks, vtx_submit_ticks, vtx_draws;
static struct { unsigned sets, draws, fallbacks, unique, indices, chk, bad, refused; } idxst;

/* One expanded vertex for the general case.  Every array layout it needs is a
 * hoisted local of the caller (vstride, t0stride, have_t0, color_u8,
 * overbright...), so what is left inside the loop is the loads, the stores and
 * one predictable branch per optional array -- no repeated state reads, no
 * bounds check.  The emitted bytes are identical to the old loop's. */
#define PS3GL_EXPAND_AT(dst, pvx, pt0x, pt1x, pcx)                             \
    do {                                                                       \
        ps3gl_vertex_t *vo_ = (dst);                                           \
        const uint8_t  *pv_ = (pvx);                                           \
                                                                               \
        vo_->x = ((const float *)pv_)[0];                                      \
        vo_->y = ((const float *)pv_)[1];                                      \
        vo_->z = vcount > 2 ? ((const float *)pv_)[2] : 0.0f;                  \
        vo_->w = 1.0f;                                                         \
                                                                               \
        if (have_t0) {                                                         \
            const float *t_ = (const float *)(pt0x);                           \
            vo_->u0 = t_[0];                                                   \
            vo_->v0 = t_[1];                                                   \
        } else {                                                               \
            vo_->u0 = 0.0f;                                                    \
            vo_->v0 = 0.0f;                                                    \
        }                                                                      \
        if (have_t1) {                                                         \
            const float *t_ = (const float *)(pt1x);                           \
            vo_->u1 = t_[0];                                                   \
            vo_->v1 = t_[1];                                                   \
        } else {                                                               \
            vo_->u1 = 0.0f;                                                    \
            vo_->v1 = 0.0f;                                                    \
        }                                                                      \
                                                                               \
        if (have_c) {                                                          \
            const uint8_t *pc_ = (pcx);                                        \
            if (color_u8) {                                                    \
                vo_->color = ps3gl_pack_color_ub(pc_[0], pc_[1], pc_[2],       \
                                                 csize > 3 ? pc_[3] : 255);    \
            } else {                                                           \
                const float *cf_ = (const float *)pc_;                          \
                vo_->color = ps3gl_pack_color(cf_[0], cf_[1], cf_[2],          \
                                              csize > 3 ? cf_[3] : 1.0f);      \
            }                                                                  \
            /* AC's overbright pass: see ps3gl_shaders.c:ps3gl_rs_scale_rgb(). */ \
            vo_->color = ps3gl_scale_color(vo_->color, overbright);            \
        } else {                                                               \
            /* Loop-invariant: the immediate colour scaled once, not 7623      \
             * times a frame. */                                               \
            vo_->color = const_color;                                          \
        }                                                                      \
    } while (0)

/* Expand the bound client arrays into ps3gl_vertex_t.
 * `indices` != NULL selects indexed mode; `first` is the base vertex otherwise.
 * Returns the vertex count written, or -1 if it would not fit in max_out.
 *
 * Every index is still validated before it becomes a pointer. Unlike a GPU-side
 * driver this code dereferences the client arrays on the PPE, so an out-of-range
 * index from a downloaded .md2/.md3/.cgz (vertmodel.h:553, map auto-download is
 * on by default) would be a direct out-of-bounds read at an attacker-chosen
 * offset: a 16-bit index reaches 64 KB past the array, a 32-bit one gigabytes.
 * The bound is the element count the caller declared for the array, or
 * PS3GL_MAX_ARRAY_VERTS when it declared none. The non-indexed path has no
 * index to validate, but its base is still checked so a wild `first` cannot walk
 * off the array either.
 *
 * W9: the validation is a separate pass over the index array (see
 * index_array_in_range) instead of a check inside the copy loop, and the copy
 * loop itself is specialised for the layout the world pass binds. */
static int expand_impl(int *cls, GLenum mode, GLsizei count, GLenum type,
                       const void *indices, GLint first,
                       ps3gl_vertex_t *out, int max_out)
{
    const uint8_t *vptr = (const uint8_t *)ps3gl.va_vertex.ptr;
    const uint8_t *cptr = (const uint8_t *)ps3gl.va_color.ptr;
    const uint8_t *t0ptr = (const uint8_t *)ps3gl.va_texcoord[0].ptr;
    const uint8_t *t1ptr = (const uint8_t *)ps3gl.va_texcoord[1].ptr;
    int vstride = ps3gl.va_vertex.stride;
    int csize = ps3gl.va_color.size;
    int cstride = ps3gl.va_color.stride;
    int t0stride = ps3gl.va_texcoord[0].stride;
    int t1stride = ps3gl.va_texcoord[1].stride;
    int have_c, have_t0, have_t1, color_u8;
    int vcount;
    int idx_limit;
    int i;
    float overbright = ps3gl_rs_scale_rgb();
    uint32_t const_color = ps3gl.imm.color;

    (void)mode;

    if (!vptr || count <= 0 || count > max_out)
        return -1;

    vcount = ps3gl.va_vertex.size <= 0 ? 3 : ps3gl.va_vertex.size;
    if (vstride <= 0)
        vstride = vcount * 4;

    if (indices) {
        idx_limit = ps3gl.va_vertex.count > 0 ? ps3gl.va_vertex.count
                                              : PS3GL_MAX_ARRAY_VERTS;
        /* One scan for the whole array; the refusal path (same messages, first
         * offending element) runs only if it fails. */
        if (!index_array_in_range(type, indices, count, idx_limit))
            return reject_index_array(type, indices, count, idx_limit);
    } else {
        /* glDrawArrays: the vertices touched are [first, first+count), never more
         * than one ring segment's worth. */
        idx_limit = PS3GL_MAX_BATCH_VERTS;
        if (first < 0 || (int64_t)first + (int64_t)count > idx_limit) {
            ps3gl_log("[ps3gl] WARNING: glDrawArrays refused: vertices %d..%d are "
                      "outside the array\n", (int)first, (int)(first + count));
            return -1;
        }
    }

    /* Everything the copy needs about the bound layout, read once.  A zero
     * stride means "tightly packed" for that array (the same defaulting the old
     * loop did per vertex). */
    have_c  = cptr && (ps3gl.client_state & PS3GL_CS_COLOR);
    have_t0 = t0ptr && (ps3gl.client_state & PS3GL_CS_TEX0);
    have_t1 = t1ptr && (ps3gl.client_state & PS3GL_CS_TEX1);
    color_u8 = ps3gl.va_color.type == GL_UNSIGNED_BYTE;
    if (cstride <= 0)
        cstride = 4;
    if (t0stride <= 0)
        t0stride = 8;
    if (t1stride <= 0)
        t1stride = 8;
    if (!have_c)
        const_color = ps3gl_scale_color(const_color, overbright);

    /* AC's world/model layout: float3 positions, one float2 texcoord set, no
     * second texcoord, ubyte4 colours with alpha.  This is the strips path. */
    if (vcount == 3 && have_t0 && !have_t1 && have_c && color_u8 && csize >= 4) {
        *cls = indices ? VC_WI : VC_WS;
        if (!indices) {
            expand_world_seq(vptr + (size_t)first * (size_t)vstride, vstride,
                             t0ptr + (size_t)first * (size_t)t0stride, t0stride,
                             cptr + (size_t)first * (size_t)cstride, cstride,
                             out, count, overbright);
        } else {
            expand_world_idx(vptr, vstride, t0ptr, t0stride, cptr, cstride,
                             indices, type, out, count, overbright);
        }
        return count;
    }

    *cls = indices ? VC_GI : VC_GS;
    if (!indices) {
        const uint8_t *pv  = vptr + (size_t)first * (size_t)vstride;
        const uint8_t *pt0 = t0ptr ? t0ptr + (size_t)first * (size_t)t0stride
                                   : t0ptr;
        const uint8_t *pt1 = t1ptr ? t1ptr + (size_t)first * (size_t)t1stride
                                   : t1ptr;
        const uint8_t *pc  = cptr ? cptr + (size_t)first * (size_t)cstride
                                  : cptr;

        for (i = 0; i < count; i++) {
            PS3GL_EXPAND_AT(&out[i], pv, pt0, pt1, pc);
            pv += vstride;
            if (have_t0) pt0 += t0stride;
            if (have_t1) pt1 += t1stride;
            if (have_c)  pc  += cstride;
        }
        return count;
    }

    for (i = 0; i < count; i++) {
        int idx;

        switch (type) {
        case GL_UNSIGNED_SHORT: idx = (int)((const uint16_t *)indices)[i]; break;
        case GL_UNSIGNED_INT:   idx = (int)((const uint32_t *)indices)[i]; break;
        case GL_UNSIGNED_BYTE:  idx = (int)((const uint8_t *)indices)[i]; break;
        default: return -1;     /* already refused by index_array_in_range() */
        }

        PS3GL_EXPAND_AT(&out[i],
                        vptr + (size_t)idx * (size_t)vstride,
                        t0ptr + (size_t)idx * (size_t)t0stride,
                        t1ptr + (size_t)idx * (size_t)t1stride,
                        cptr + (size_t)idx * (size_t)cstride);
    }

    return count;
}

/* R69: public entry: expansion by layout class, timed. */
int ps3gl_expand_client_arrays(GLenum mode, GLsizei count, GLenum type,
                               const void *indices, GLint first,
                               ps3gl_vertex_t *out, int max_out)
{
    int cls = VC_GS, n;
    unsigned long long t0 = vtx_tb();

    n = expand_impl(&cls, mode, count, type, indices, first, out, max_out);
    if (n > 0) {
        vtx_cls[cls].ticks += vtx_tb() - t0;
        vtx_cls[cls].verts += (unsigned)n;
        vtx_cls[cls].draws++;
    }
    return n;
}

/* One line per window for the log (ps3video.c prints it next to ACPS3-GPU).  us/vertex is the CPU time of
 * the expansion alone, per class; alloc and submit are the other two per-draw costs of a client-array draw. */
int ps3gl_vtx_report(char *buf, size_t bufsize, unsigned frames)
{
    static const char *const nm[VC_N] = { "wi", "ws", "gi", "gs" };
    double us_per_tick = 1000000.0 / VTX_TB_HZ, f = frames ? (double)frames : 1.0, tot = 0.0;
    int n, i;

    n = snprintf(buf, bufsize, "ACPS3-VTX n=%u |", frames);
    for (i = 0; i < VC_N && n > 0 && n < (int)bufsize - 80; i++) {
        double us = (double)vtx_cls[i].ticks * us_per_tick;
        tot += us;
        n += snprintf(buf + n, bufsize - (size_t)n, " %s %.0fv/f %.0fd/f %.2fms/f %.3fus/v |", nm[i],
                      (double)vtx_cls[i].verts / f, (double)vtx_cls[i].draws / f, us / 1000.0 / f,
                      vtx_cls[i].verts ? us / (double)vtx_cls[i].verts : 0.0);
        vtx_cls[i].ticks = vtx_cls[i].verts = vtx_cls[i].draws = 0;
    }
    if (n > 0 && n < (int)bufsize - 80)
        n += snprintf(buf + n, bufsize - (size_t)n, " expand %.2fms/f alloc %.2fms/f submit %.2fms/f draws %.0f/f",
                      tot / 1000.0 / f, (double)vtx_alloc_ticks * us_per_tick / 1000.0 / f,
                      (double)vtx_submit_ticks * us_per_tick / 1000.0 / f, (double)vtx_draws / f);
    if (n > 0 && n < (int)bufsize - 140)
        n += snprintf(buf + n, bufsize - (size_t)n, " | widx=%d sets %.1f/f unique %.0fv/f idx %.0f/f draws %.0f/f fb %u refused %u chk %u/%d bad %u",
                      ps3gl_widx, (double)idxst.sets / f, (double)idxst.unique / f, (double)idxst.indices / f, (double)idxst.draws / f,
                      idxst.fallbacks, idxst.refused, idxst.chk, ps3gl_wcheck, idxst.bad);
    idxst.sets = idxst.draws = idxst.fallbacks = idxst.unique = idxst.indices = idxst.refused = 0;
    vtx_alloc_ticks = vtx_submit_ticks = vtx_draws = 0;
    return n;
}

/* ---------------------------------------------------------------- */
/* R70: indexed world draws from one converted vertex set            */
/* ---------------------------------------------------------------- */

/* The world strips used to go through expand_world_idx(): every index of every draw became a full 36-byte
 * ring vertex (10,000 a frame, 0.26 us each in r69's ACPS3-VTX), although the 'verts' array the indices
 * point into holds each vertex once.  With `widx=1` rendercubes.cpp brackets its draws in
 * ps3gl_idxset_begin(n) / ps3gl_idxset_end(): the n vertices of the bound world arrays are converted ONCE
 * into the ring, and each glDrawElements inside the bracket copies only its indices (16-bit) into the ring and
 * is drawn with rsxDrawIndexArray (the pattern the halo and xash samples use: index data in RSX-visible memory,
 * vertex attributes bound at the carve, start 0, no offsets into a bound array).
 * `verts` is rebuilt every frame by render_world(), so this is per frame, not per map.
 * Anything unusual (layout, overbright change, bad index, ring full, widx=0) falls back to the old
 * per-draw expansion, which is still bound and valid. */
int ps3gl_widx = 0;         /* config `widx=1` */
int ps3gl_wcheck = 600;     /* config `wcheck=N`: compare the first N set draws against the reference expansion */

#define IDX_CHK_MAX 8192
static struct {
    int active, nverts, vstride, t0stride, cstride;
    const void *vptr, *t0ptr, *cptr;
    float overbright;
    uint32_t voff;
    int shadowed;
} idxs;
static ps3gl_vertex_t idx_shadow[65535], idx_ref[IDX_CHK_MAX];

int ps3gl_idxset_begin(int nverts)
{
    ps3gl_vertex_t *out;
    uint32_t off;
    const uint8_t *vptr = (const uint8_t *)ps3gl.va_vertex.ptr;
    const uint8_t *cptr = (const uint8_t *)ps3gl.va_color.ptr;
    const uint8_t *t0ptr = (const uint8_t *)ps3gl.va_texcoord[0].ptr;
    int vstride = ps3gl.va_vertex.stride, cstride = ps3gl.va_color.stride, t0stride = ps3gl.va_texcoord[0].stride;
    float overbright = ps3gl_rs_scale_rgb();

    idxs.active = 0;
    if (!ps3gl_widx || !ps3gl_ptr || ps3gl.list.compiling) return 0;
    if (nverts <= 0 || nverts > 65535) { idxst.refused++; return 0; }
    if (!vptr || !cptr || !t0ptr || vstride <= 0 || cstride <= 0 || t0stride <= 0) { idxst.refused++; return 0; }
    /* exactly the layout expand_impl()'s world path takes: float3 position, float2 texcoord 0 only, ubyte4 colour */
    if (ps3gl.va_vertex.size != 3 || ps3gl.va_color.size < 4 || ps3gl.va_color.type != GL_UNSIGNED_BYTE ||
        (ps3gl.client_state & (PS3GL_CS_VERTEX | PS3GL_CS_COLOR | PS3GL_CS_TEX0 | PS3GL_CS_TEX1)) !=
            (PS3GL_CS_VERTEX | PS3GL_CS_COLOR | PS3GL_CS_TEX0)) { idxst.refused++; return 0; }
    out = ps3gl_vring_alloc(nverts, &off);
    if (!out) { idxst.refused++; return 0; }

    if (idxst.chk < (unsigned)ps3gl_wcheck) {
        /* checking: convert into main memory first (the ring is not readable), keep the copy as the shadow */
        expand_world_seq(vptr, vstride, t0ptr, t0stride, cptr, cstride, idx_shadow, nverts, overbright);
        memcpy(out, idx_shadow, (size_t)nverts * sizeof(ps3gl_vertex_t));
        idxs.shadowed = 1;
    } else {
        expand_world_seq(vptr, vstride, t0ptr, t0stride, cptr, cstride, out, nverts, overbright);
        idxs.shadowed = 0;
    }
    {   /* R72: first sets logged BEFORE any indexed draw is sent, so a hang leaves the last values in the boot log */
        static int nlogged = 0;
        if (nlogged < 3) {
            nlogged++;
            ps3gl_log("[ps3gl] WIDX set #%d: %d verts at ring offset 0x%x (align %u) vstride %d cstride %d t0stride %d overbright %.2f\n",
                      nlogged, nverts, (unsigned)off, (unsigned)(off & 127u), vstride, cstride, t0stride, (double)overbright);
        }
    }
    idxs.vptr = vptr; idxs.t0ptr = t0ptr; idxs.cptr = cptr;
    idxs.vstride = vstride; idxs.t0stride = t0stride; idxs.cstride = cstride;
    idxs.overbright = overbright; idxs.nverts = nverts; idxs.voff = off; idxs.active = 1;
    idxst.sets++; idxst.unique += (unsigned)nverts;
    return 1;
}

void ps3gl_idxset_end(void)
{
    idxs.active = 0;
}

void ps3gl_idxset_stats(unsigned *draws, unsigned *chk, unsigned *bad, unsigned *fallbacks)
{
    *draws = idxst.draws; *chk = idxst.chk; *bad = idxst.bad; *fallbacks = idxst.fallbacks;
}

/* One indexed world draw from the set.  Returns 1 if it was drawn, 0 if the caller must take the old path. */
static int draw_from_idxset(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    uint32_t ioff;
    uint16_t *dst;
    int i;

    if (!idxs.active || !indices || count <= 0 || count > 65535) return 0;
    if (mode != GL_TRIANGLES && mode != GL_QUADS) return 0;
    if (type != GL_UNSIGNED_INT && type != GL_UNSIGNED_SHORT) return 0;
    if (ps3gl.va_vertex.ptr != idxs.vptr || ps3gl.va_color.ptr != idxs.cptr || ps3gl.va_texcoord[0].ptr != idxs.t0ptr ||
        ps3gl.va_vertex.stride != idxs.vstride || ps3gl.va_color.stride != idxs.cstride ||
        ps3gl.va_texcoord[0].stride != idxs.t0stride) return 0;
    if ((ps3gl.client_state & (PS3GL_CS_VERTEX | PS3GL_CS_COLOR | PS3GL_CS_TEX0 | PS3GL_CS_TEX1)) !=
            (PS3GL_CS_VERTEX | PS3GL_CS_COLOR | PS3GL_CS_TEX0)) return 0;
    if (ps3gl_rs_scale_rgb() != idxs.overbright) return 0;
    /* in range of the set, or the old path refuses it with its usual message */
    if (!index_array_in_range(type, indices, count, idxs.nverts)) return 0;

    if (idxs.shadowed && count <= IDX_CHK_MAX && idxst.chk < (unsigned)ps3gl_wcheck) {
        int cls, n, bad = 0;

        n = expand_impl(&cls, mode, count, type, indices, 0, idx_ref, count);
        idxst.chk++;
        if (n != count) bad = 1;
        for (i = 0; !bad && i < count; i++) {
            size_t ix = type == GL_UNSIGNED_INT ? (size_t)((const uint32_t *)indices)[i] : (size_t)((const uint16_t *)indices)[i];
            if (memcmp(&idx_ref[i], &idx_shadow[ix], sizeof(ps3gl_vertex_t)) != 0) bad = 1;
        }
        if (bad) {
            idxst.bad++;
            idxs.active = 0;
            ps3gl_log("[ps3gl] WCHECK MISMATCH draw %u (count %d mode 0x%x): indexed set differs from the reference expansion; set disabled\n",
                      idxst.chk, (int)count, (unsigned)mode);
            return 0;
        }
        if (idxst.chk == (unsigned)ps3gl_wcheck)
            ps3gl_log("[ps3gl] WCHECK done: %u set draws compared, %u mismatches\n", idxst.chk, idxst.bad);
    }

    dst = (uint16_t *)ps3gl_vring_alloc_raw((uint32_t)count * 2u, &ioff);
    if (!dst) { idxst.fallbacks++; return 0; }
    if (type == GL_UNSIGNED_INT) {
        const uint32_t *s = (const uint32_t *)indices;
        for (i = 0; i < count; i++) dst[i] = (uint16_t)s[i];
    } else {
        memcpy(dst, indices, (size_t)count * 2u);
    }
#if defined(__powerpc__) || defined(__PPC__)
    __asm__ volatile("sync" ::: "memory");   /* order the vertex and index stores ahead of the draw that reads them */
#endif
    ps3gl.stats.array_draws++;
    {
        static int dlogged = 0;
        if (dlogged < 12) {
            dlogged++;
            ps3gl_log("[ps3gl] WIDX draw #%d: mode 0x%x count %d idx ring offset 0x%x (align %u) vert offset 0x%x\n",
                      dlogged, (unsigned)mode, (int)count, (unsigned)ioff, (unsigned)(ioff & 127u), (unsigned)idxs.voff);
        }
    }
    {
        unsigned long long ts = vtx_tb();
        ps3gl_submit_indexed(idxs.voff, ioff, count, mode);
        vtx_submit_ticks += vtx_tb() - ts;
        vtx_draws++;
    }
    idxst.draws++; idxst.indices += (unsigned)count;
    return 1;
}

/* One client-array draw: expand straight into the ring, then submit. */
static void draw_client_geometry(GLenum mode, GLsizei count, GLenum type,
                                 const void *indices, GLint first)
{
    uint32_t offset = 0;
    ps3gl_vertex_t *dst;
    int n;

    if (!ps3gl_ptr || count <= 0)
        return;

    /* The count is the batch's vertex total, and it arrives from parsed model/map
     * files (md3 numtriangles, cgz geometry) as often as from engine code. A draw
     * larger than one ring segment can never be emitted, so it is clamped here --
     * before the display-list recorder copies the index data -- instead of being
     * trusted all the way down to the 64-bit ring multiply. */
    if (count > (GLsizei)PS3GL_MAX_BATCH_VERTS) {
        ps3gl_log("[ps3gl] WARNING: draw of %d verts clamped to the ring segment (%d)\n",
                  (int)count, (int)PS3GL_MAX_BATCH_VERTS);
        count = (GLsizei)PS3GL_MAX_BATCH_VERTS;
    }

    /* Inside glNewList/glEndList a draw is recorded, not executed. */
    if (ps3gl.list.compiling) {
        ps3gl_record_draw(mode, count, type, indices, first);
        return;
    }

    if (!(ps3gl.client_state & PS3GL_CS_VERTEX)) {
        ps3gl_log("[ps3gl] WARNING: draw with no GL_VERTEX_ARRAY\n");
        return;
    }

    if (idxs.active && indices && draw_from_idxset(mode, count, type, indices))   /* R70 */
        return;

    {
        unsigned long long ta = vtx_tb();
        dst = ps3gl_vring_alloc(count, &offset);
        vtx_alloc_ticks += vtx_tb() - ta;
    }
    if (!dst) {
        ps3gl_log("[ps3gl] WARNING: vertex ring full, dropped %d verts\n", (int)count);
        return;
    }

    n = ps3gl_expand_client_arrays(mode, count, type, indices, first, dst, count);
    if (n <= 0) {
        /* expand_client_arrays() logs the specific reason (index or base vertex
         * outside the array, unsupported index type); this keeps the batch
         * counters honest by simply not submitting anything. */
        ps3gl.stats.array_rejects++;
        ps3gl_log("[ps3gl] WARNING: client-array draw rejected, nothing submitted\n");
        return;
    }

    ps3gl.stats.array_draws++;
    {
        unsigned long long ts = vtx_tb();
        ps3gl_submit(dst, offset, n, mode);
        vtx_submit_ticks += vtx_tb() - ts;
        vtx_draws++;
    }
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    draw_client_geometry(mode, count, type, indices, 0);
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    draw_client_geometry(mode, count, 0, NULL, first);
}

/* The [start,end] hint only lets a driver pre-transform a sub-range; ps3gl walks
 * the index list anyway, so this is exactly the unextended fallback. */
void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count,
                         GLenum type, const void *indices)
{
    (void)start; (void)end;
    glDrawElements(mode, count, type, indices);
}

void glMultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count,
                          GLsizei primcount)
{
    GLsizei i;
    if (!first || !count) return;
    for (i = 0; i < primcount; i++)
        if (count[i] > 0)
            glDrawArrays(mode, first[i], count[i]);
}

void glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type,
                            const void *const *indices, GLsizei primcount)
{
    GLsizei i;
    if (!count || !indices) return;
    for (i = 0; i < primcount; i++)
        if (count[i] > 0)
            glDrawElements(mode, count[i], type, indices[i]);
}

/* AC never enables these; kept for link completeness (varray.h references
 * GL_NORMAL_ARRAY on some paths). */

