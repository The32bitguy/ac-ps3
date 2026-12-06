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
    ps3gl_fifo_guard(prim == GL_QUADS || prim == GL_QUAD_STRIP ? "submit/quads"
                     : prim == GL_TRIANGLES || prim == GL_TRIANGLE_STRIP
                       || prim == GL_TRIANGLE_FAN || prim == GL_POLYGON
                       ? "submit/tri" : "submit/other");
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

/* Expand the bound client arrays into ps3gl_vertex_t.
 * `indices` != NULL selects indexed mode; `first` is the base vertex otherwise.
 * Returns the vertex count written, or -1 if it would not fit in max_out.
 *
 * Every index is validated before it becomes a pointer. Unlike a GPU-side driver
 * this loop dereferences the client arrays on the PPE, so an out-of-range index
 * from a downloaded .md2/.md3/.cgz (vertmodel.h:553, map auto-download is on by
 * default) would be a direct out-of-bounds read at an attacker-chosen offset: a
 * 16-bit index reaches 64 KB past the array, a 32-bit one gigabytes. The bound is
 * the element count the caller declared for the array, or PS3GL_MAX_ARRAY_VERTS
 * when it declared none. The non-indexed path has no index to validate, but its
 * base is still checked so a wild `first` cannot walk off the array either. */
int ps3gl_expand_client_arrays(GLenum mode, GLsizei count, GLenum type,
                               const void *indices, GLint first,
                               ps3gl_vertex_t *out, int max_out)
{
    const uint8_t *vptr = (const uint8_t *)ps3gl.va_vertex.ptr;
    const uint8_t *cptr = (const uint8_t *)ps3gl.va_color.ptr;
    const uint8_t *t0ptr = (const uint8_t *)ps3gl.va_texcoord[0].ptr;
    const uint8_t *t1ptr = (const uint8_t *)ps3gl.va_texcoord[1].ptr;
    int vstride = ps3gl.va_vertex.stride;
    int vcount;
    int idx_limit;
    int i;
    float overbright = ps3gl_rs_scale_rgb();

    (void)mode;

    if (!vptr || count <= 0 || count > max_out)
        return -1;

    vcount = ps3gl.va_vertex.size <= 0 ? 3 : ps3gl.va_vertex.size;
    if (vstride <= 0)
        vstride = vcount * 4;

    if (indices) {
        idx_limit = ps3gl.va_vertex.count > 0 ? ps3gl.va_vertex.count
                                              : PS3GL_MAX_ARRAY_VERTS;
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

    for (i = 0; i < count; i++) {
        int idx = first + i;
        const float *v;
        ps3gl_vertex_t *o = &out[i];

        if (indices) {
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
            case GL_UNSIGNED_BYTE:  idx = (int)((const uint8_t *)indices)[i]; break;
            default: return -1;
            }

            if (idx < 0 || idx >= idx_limit) {
                ps3gl_log("[ps3gl] WARNING: draw refused: index %d of %d is outside "
                          "the %d-vertex array\n", idx, (int)count, idx_limit);
                return -1;
            }
        }

        v = (const float *)(vptr + (size_t)idx * (size_t)vstride);
        o->x = v[0];
        o->y = v[1];
        o->z = vcount > 2 ? v[2] : 0.0f;
        o->w = 1.0f;

        o->u0 = o->v0 = 0.0f;
        if (t0ptr && (ps3gl.client_state & PS3GL_CS_TEX0)) {
            const uint8_t *t = t0ptr + (size_t)idx *
                (ps3gl.va_texcoord[0].stride > 0 ? ps3gl.va_texcoord[0].stride : 8);
            o->u0 = ((const float *)t)[0];
            o->v0 = ((const float *)t)[1];
        }
        o->u1 = o->v1 = 0.0f;
        if (t1ptr && (ps3gl.client_state & PS3GL_CS_TEX1)) {
            const uint8_t *t = t1ptr + (size_t)idx *
                (ps3gl.va_texcoord[1].stride > 0 ? ps3gl.va_texcoord[1].stride : 8);
            o->u1 = ((const float *)t)[0];
            o->v1 = ((const float *)t)[1];
        }

        if (cptr && (ps3gl.client_state & PS3GL_CS_COLOR)) {
            int cstride = ps3gl.va_color.stride;
            const uint8_t *c = cptr + (size_t)idx * (size_t)(cstride > 0 ? cstride : 4);
            if (ps3gl.va_color.type == GL_UNSIGNED_BYTE) {
                o->color = ps3gl_pack_color_ub(c[0], c[1], c[2],
                                               ps3gl.va_color.size > 3 ? c[3] : 255);
            } else {
                const float *cf = (const float *)c;
                o->color = ps3gl_pack_color(cf[0], cf[1], cf[2],
                                            ps3gl.va_color.size > 3 ? cf[3] : 1.0f);
            }
        } else {
            o->color = ps3gl.imm.color;
        }

        /* AC's overbright pass: see ps3gl_shaders.c:ps3gl_rs_scale_rgb(). */
        o->color = ps3gl_scale_color(o->color, overbright);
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

