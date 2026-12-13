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

/* verts already live in the ring at `offset`; just bind, state, draw. */
void ps3gl_submit(const ps3gl_vertex_t *verts, uint32_t offset, int count, GLenum prim)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t gcm_prim;
    uint16_t stride = PS3GL_VERTEX_SIZE;

    (void)verts;

    if (count <= 0)
        return;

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
    ps3gl.fifo.group_batches++;

    ps3gl_apply_states();
    ps3gl_apply_matrices();
    ps3gl_apply_textures();
    ps3gl_apply_shader();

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

    rsxDrawVertexArray(ctx, gcm_prim, 0, (uint32_t)count);

    /* Front-end checkpoint: one label write per batch, so a frozen FIFO names
     * the last batch the RSX actually reached (the halo port's technique,
     * docs/renderer-integration.md §11.5).  One word per batch. */
    if (ctx)
        rsxSetWriteCommandLabel(ctx, PS3GL_LABEL_CMD_SERIAL, ++ps3gl.fifo.serial);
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
    if (!ps3gl_ptr || !ps3gl.imm.count)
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
int ps3gl_expand_client_arrays(GLenum mode, GLsizei count, GLenum type,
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

    dst = ps3gl_vring_alloc(count, &offset);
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
    ps3gl_submit(dst, offset, n, mode);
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

