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

/* ---------------------------------------------------------------- */
/* Emitter                                                          */
/* ---------------------------------------------------------------- */

/* verts already live in the ring at `offset`; just bind, state, draw. */
void ps3gl_submit(const ps3gl_vertex_t *verts, uint32_t offset, int count, GLenum prim)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t gcm_prim;
    uint16_t stride = PS3GL_VERTEX_SIZE;

    (void)verts;

    if (count <= 0)
        return;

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
