/* ps3gl_vertices.c -- GL-to-RSX: the vertex ring in RSX memory and the
 * immediate-mode accumulator.
 *
 * AC's world/HUD/model geometry arrives through client arrays (rendercubes.cpp
 * fills a vertex[] and calls glMultiDrawArrays; vertmodel.h calls
 * glDrawElements), while text, particles, the HUD and the editor use
 * glBegin/glEnd. Both paths converge on ps3gl_draw_vertices(), which is the
 * only place that speaks RSX draw commands.
 */

#include "ps3gl.h"
/* W8-R20: acps3_bootlogf for the idle trace.  Declared here rather than by
 * including ps3platform.h: tools/tests/glshim_test compiles this file for the
 * host with only ps3gl/ on the include path, and the host build provides the
 * same symbol (no-op there), so a forward declaration keeps both builds happy. */
#ifndef ACPS3_RELEASE
extern void acps3_bootlogf(const char *fmt, ...);
#endif

/* ---------------------------------------------------------------- */
/* Ring buffer                                                      */
/* ---------------------------------------------------------------- */

void ps3gl_vring_init(void)
{
    static const int seg_labels[PS3GL_VRING_SEGMENTS] = {
        PS3GL_LABEL_VRING_SEG0, PS3GL_LABEL_VRING_SEG1
    };
    int i;

    ps3gl.vring.seg_capacity = PS3GL_VRING_SIZE / PS3GL_VRING_SEGMENTS;
    ps3gl.vring.base = (uint8_t *)rsxMemalign(128, PS3GL_VRING_SIZE);
    if (!ps3gl.vring.base) {
        ps3gl_log("[ps3gl] FATAL: vertex ring allocation failed (%u bytes)\n",
                  (unsigned)PS3GL_VRING_SIZE);
        return;
    }
    rsxAddressToOffset(ps3gl.vring.base, &ps3gl.vring.base_off);
    ps3gl.vring.head = 0;
    ps3gl.vring.cur_seg = 0;
    ps3gl.vring.drops = 0;
    ps3gl.vring.overflow = 0;
    ps3gl.vring.carves = 0;
    ps3gl.vring.misaligned = 0;

    /* Every carve is self-aligned to 128 bytes (skill: vertex streams 16 B,
     * index data 128 B), which only holds if the segment base is aligned in RSX
     * address space too -- the CPU pointer being 128-aligned says nothing about
     * the offset the RSX fetches from.  Reported once at init, and counted per
     * carve below, because a misaligned float attribute offset wedges the RSX
     * vertex fetch on hardware and silently reads the wrong bytes on RPCS3. */
    if (ps3gl.vring.base_off & 127u)
        ps3gl_log("[ps3gl] WARNING: vertex ring base offset 0x%x is not "
                  "128-aligned: every carve inherits the misalignment\n",
                  (unsigned)ps3gl.vring.base_off);

    /* One backend label per segment. begin_frame waits for the label written by
     * the frame that used this segment two frames ago before reusing it. */
    for (i = 0; i < PS3GL_VRING_SEGMENTS; i++) {
        ps3gl.vring.fence_label[i] =
            (uint32_t *)gcmGetLabelAddress((u8)seg_labels[i]);
        ps3gl.vring.fence_val[i] = 0;
        if (ps3gl.vring.fence_label[i])
            *ps3gl.vring.fence_label[i] = 0;
    }

    ps3gl_log("[ps3gl] vertex ring: %u bytes (%d x %u) at RSX offset 0x%x%s\n",
              (unsigned)PS3GL_VRING_SIZE, PS3GL_VRING_SEGMENTS,
              (unsigned)ps3gl.vring.seg_capacity,
              (unsigned)ps3gl.vring.base_off,
              (ps3gl.vring.base_off & 127u) ? " MISALIGNED" : "");
}

void ps3gl_vring_shutdown(void)
{
    if (ps3gl.vring.base) {
        rsxFree(ps3gl.vring.base);
        ps3gl.vring.base = NULL;
    }
}

void *ps3gl_vring_alloc_raw(uint32_t bytes, uint32_t *out_offset)
{
    uint32_t head;

    if (!ps3gl.vring.base || !bytes)
        return NULL;

    head = ps3gl.vring.head;
    /* Written as a subtraction so neither side can wrap: head <= seg_capacity is
     * maintained by the aligned bump below, and a request larger than what is
     * left is simply too large. */
    if (head > ps3gl.vring.seg_capacity ||
        bytes > ps3gl.vring.seg_capacity - head) {
        /* Never wrap mid-frame: a segment holds a whole frame, and a short one
         * loses this draw (counted) instead of overwriting in-flight data. */
        ps3gl.vring.drops++;
        ps3gl.vring.overflow++;
        return NULL;
    }

    ps3gl.vring.head = (head + bytes + 127u) & ~127u;
    ps3gl.stats.vring_bytes += bytes;
    ps3gl.vring.carves++;

    if (out_offset) {
        *out_offset = ps3gl.vring.base_off
                    + (uint32_t)ps3gl.vring.cur_seg * ps3gl.vring.seg_capacity
                    + head;
        /* The invariant the RSX vertex fetch depends on: 128-byte aligned start,
         * 4-byte aligned attribute offsets inside the vertex. */
        if (*out_offset & 127u)
            ps3gl.vring.misaligned++;
    }
    return ps3gl.vring.base
         + (uint32_t)ps3gl.vring.cur_seg * ps3gl.vring.seg_capacity
         + head;
}

ps3gl_vertex_t *ps3gl_vring_alloc(int count, uint32_t *out_offset)
{
    uint64_t bytes;

    /* Never trust the count. It reaches here from model/map file headers
     * (md3.h numtriangles, cgz layouts) through glDrawElements/glDrawArrays, and
     * the old `(uint32_t)count * PS3GL_VERTEX_SIZE` wrapped above ~119M verts:
     * the ring reserved a few wrapped bytes while the caller then wrote the full
     * count * 36 into it, past the 16 MB segment. Both the ceiling and the
     * multiply are now 64-bit, and the count is clamped by the draw paths before
     * it ever gets here. */
    if (count <= 0 || (uint32_t)count > (uint32_t)PS3GL_MAX_BATCH_VERTS) {
        ps3gl.vring.drops++;
        return NULL;
    }

    bytes = (uint64_t)count * (uint64_t)PS3GL_VERTEX_SIZE;
    if (bytes > (uint64_t)ps3gl.vring.seg_capacity) {
        ps3gl.vring.drops++;
        return NULL;
    }

    return (ps3gl_vertex_t *)ps3gl_vring_alloc_raw((uint32_t)bytes, out_offset);
}

void ps3gl_wait_idle(gcmContextData *ctx)
{
    if (!ctx || !ps3gl_ptr)
        return;
#ifdef PS3GL_HOST_NULL
    /* No GPU to drain: the label would never be written, so the poll below
     * would spin forever. The fence bookkeeping still runs. */
    (void)ctx;
#else
    {
        static volatile uint32_t *label = NULL;
        static uint32_t value = 0;
        static unsigned int tr_n = 0;   /* W8-R20 trace counter */
        int waited = 0;

        ps3gl_flush_imm();
        /* The fence below is a group like any other: make room for it first, so
         * it can never be the command that runs off the end of the buffer. */
        ps3gl_fifo_guard("wait_idle");

        if (!label) {
            label = (volatile uint32_t *)gcmGetLabelAddress(PS3GL_LABEL_WAIT_IDLE);
            if (!label) { rsxFlushBuffer(ctx); return; }
            *label = 0;
        }
        value++;
        rsxSetWriteBackendLabel(ctx, PS3GL_LABEL_WAIT_IDLE, value);
        rsxFlushBuffer(ctx);
#ifdef PS3
        /* W8-R20: trace wait_idle (guarded: the host test build of this file
         * has no boot-log implementation to link against) */
        if (++tr_n <= 1000000)
            acps3_bootlogf("ACPS3-TR idle enter n=%u v=%u f=%u\n",
                           tr_n, (unsigned)value,
                           (unsigned)ps3gl.stats.frame);
#endif
        /* 2000 x 100 us = 200 ms.  A fence that has not fired by then means the
         * RSX is not consuming the FIFO at all -- spinning longer only turns a
         * bad frame into a multi-minute stall (R11 was exactly that: `init:
         * models` sat here for nine minutes because every glReadPixels entered
         * this loop and the fence never came back).  Report it once, say where
         * the stream stood, and let the caller continue. */
#ifdef PS3
        {
            extern unsigned long long acps3_microseconds(void);
            unsigned long long w0 = acps3_microseconds();
            while (*label != value && waited < 2000) { usleep(100); waited++; }
            ps3gl_note_idle_us((uint32_t)(acps3_microseconds() - w0));
        }
#else
        while (*label != value && waited < 2000) { usleep(100); waited++; }
#endif
        if (*label != value)
            ps3gl_log("[ps3gl] WARNING: wait-idle fence timed out (%u/%u) after "
                      "%u words, %u batches (%s)\n",
                      (unsigned)value, (unsigned)*label,
                      (unsigned)ps3gl_fifo_used(), (unsigned)ps3gl.fifo.serial,
                      ps3gl.fifo.emitter ? ps3gl.fifo.emitter : "?");
#ifdef PS3
        if (tr_n <= 1000000)   /* W8-R20 */
            acps3_bootlogf("ACPS3-TR idle exit n=%u label=%u/%u waited=%d\n",
                           tr_n, (unsigned)*label, (unsigned)value, waited);
#endif
    }
#endif
}

/* GL primitive -> GCM primitive. The RSX understands strips, fans, quads and
 * line loops natively, so nothing is expanded on the CPU. */
uint32_t ps3gl_gl_to_gcm_prim(GLenum mode)
{
    switch (mode) {
    case GL_POINTS:         return GCM_TYPE_POINTS;
    case GL_LINES:          return GCM_TYPE_LINES;
    case GL_LINE_LOOP:      return GCM_TYPE_LINE_LOOP;
    case GL_LINE_STRIP:     return GCM_TYPE_LINE_STRIP;
    case GL_TRIANGLES:      return GCM_TYPE_TRIANGLES;
    case GL_TRIANGLE_STRIP: return GCM_TYPE_TRIANGLE_STRIP;
    case GL_TRIANGLE_FAN:   return GCM_TYPE_TRIANGLE_FAN;
    case GL_QUADS:
    case GL_QUAD_STRIP:     return GCM_TYPE_QUADS;
    case GL_POLYGON:        return GCM_TYPE_TRIANGLE_FAN;
    default:                return GCM_TYPE_TRIANGLES;
    }
}

/* ---------------------------------------------------------------- */
/* Immediate mode                                                   */
/* ---------------------------------------------------------------- */

/* Texture matrix: AC's water reflection pass loads a projective matrix into
 * GL_TEXTURE and then supplies object-space texcoords. The shared q3 vertex
 * program has no texture-matrix input, so the transform (and the projective
 * divide) happens here, per vertex. */
static void apply_texmat(int tmu, float *u, float *v)
{
    const ps3gl_matstack_t *s = &ps3gl.tex[tmu];
    const float *m = s->stack[s->depth];
    float in_u, in_v, o[4];

    if (s->identity)
        return;

    in_u = *u;
    in_v = *v;

    o[0] = m[0] * in_u + m[4] * in_v + m[12];
    o[1] = m[1] * in_u + m[5] * in_v + m[13];
    o[2] = m[2] * in_u + m[6] * in_v + m[14];
    o[3] = m[3] * in_u + m[7] * in_v + m[15];

    if (o[3] > 1e-6f || o[3] < -1e-6f) {
        *u = o[0] / o[3];
        *v = o[1] / o[3];
    } else {
        *u = o[0];
        *v = o[1];
    }
}

static void imm_emit(float x, float y, float z)
{
    ps3gl_vertex_t *v;
    float u0, v0, u1, v1;

    if (ps3gl.imm.count >= PS3GL_MAX_VERTS) {
        /* A single glBegin block larger than the batch buffer: flush it and
         * carry on (RSX topologies restart, so a strip/fan loses one primitive
         * per overflow -- counted, never silent). */
        ps3gl_log("[ps3gl] WARNING: immediate batch overflow at %d verts\n",
                  ps3gl.imm.count);
        ps3gl_flush_imm();
    }

    v = &ps3gl.imm.buf[ps3gl.imm.count++];
    v->x = x; v->y = y; v->z = z; v->w = 1.0f;

    u0 = ps3gl.imm.u0; v0 = ps3gl.imm.v0;
    u1 = ps3gl.imm.u1; v1 = ps3gl.imm.v1;
    apply_texmat(0, &u0, &v0);
    apply_texmat(1, &u1, &v1);
    v->u0 = u0; v->v0 = v0;
    v->u1 = u1; v->v1 = v1;
    v->color = ps3gl_scale_color(ps3gl.imm.color, ps3gl_rs_scale_rgb());
}

void glBegin(GLenum mode)
{
    if (!ps3gl_ptr) return;
    /* r96: a GL_QUADS block that finds a pending merged block with the same
       state keeps its vertices and appends (ps3gl_draw.c) */
    if (mode == GL_QUADS && ps3gl_imm_can_append()) {
        ps3gl_merge_appends++;
        return;
    }
    if (ps3gl.imm.count || ps3gl_imm_pending())
        ps3gl_flush_imm();
    ps3gl.imm.prim = mode;
    ps3gl.imm.count = 0;
}

void glEnd(void)
{
    if (!ps3gl_ptr) return;
    if (!ps3gl.imm.count) return;
    if (ps3gl_imm_merge && ps3gl.imm.prim == GL_QUADS && !ps3gl.list.compiling)
        ps3gl_imm_defer();
    else
        ps3gl_flush_imm();
}

void glVertex2f(GLfloat x, GLfloat y) { imm_emit(x, y, 0.0f); }
void glVertex2d(GLdouble x, GLdouble y) { imm_emit((float)x, (float)y, 0.0f); }
void glVertex2i(GLint x, GLint y) { imm_emit((float)x, (float)y, 0.0f); }
void glVertex3f(GLfloat x, GLfloat y, GLfloat z) { imm_emit(x, y, z); }
void glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { (void)w; imm_emit(x, y, z); }

void glVertex3fv(const GLfloat *v)
{
    if (!v) return;
    imm_emit(v[0], v[1], v[2]);
}

void glTexCoord2f(GLfloat s, GLfloat t)
{
    if (!ps3gl_ptr) return;
    ps3gl.imm.u0 = s;
    ps3gl.imm.v0 = t;
}

void glTexCoord2i(GLint s, GLint t)
{
    glTexCoord2f((GLfloat)s, (GLfloat)t);
}

void glTexCoord2fv(const GLfloat *v)
{
    if (!v) return;
    glTexCoord2f(v[0], v[1]);
}

void glTexCoord3f(GLfloat s, GLfloat t, GLfloat r)
{
    (void)r;
    glTexCoord2f(s, t);
}

void glMultiTexCoord2fARB(GLenum target, GLfloat s, GLfloat t)
{
    int tmu;
    if (!ps3gl_ptr) return;
    tmu = (int)(target - GL_TEXTURE0_ARB);
    if (tmu == 0) { ps3gl.imm.u0 = s; ps3gl.imm.v0 = t; }
    else if (tmu == 1) { ps3gl.imm.u1 = s; ps3gl.imm.v1 = t; }
}

void glMultiTexCoord2f(GLenum target, GLfloat s, GLfloat t)
{
    glMultiTexCoord2fARB(target, s, t);
}

void glMultiTexCoord3fARB(GLenum target, GLfloat s, GLfloat t, GLfloat r)
{
    (void)r;
    glMultiTexCoord2fARB(target, s, t);
}

void glMultiTexCoord3f(GLenum target, GLfloat s, GLfloat t, GLfloat r)
{
    (void)r;
    glMultiTexCoord2fARB(target, s, t);
}

/* ---------------------------------------------------------------- */
/* Colors                                                           */
/* ---------------------------------------------------------------- */

void glColor3f(GLfloat r, GLfloat g, GLfloat b)
{
    if (!ps3gl_ptr) return;
    ps3gl.imm.color = ps3gl_pack_color(r, g, b, 1.0f);
}

void glColor3d(GLdouble r, GLdouble g, GLdouble b)
{
    glColor3f((GLfloat)r, (GLfloat)g, (GLfloat)b);
}

void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (!ps3gl_ptr) return;
    ps3gl.imm.color = ps3gl_pack_color(r, g, b, a);
}

void glColor3fv(const GLfloat *v)
{
    if (!v) return;
    glColor3f(v[0], v[1], v[2]);
}

void glColor4fv(const GLfloat *v)
{
    if (!v) return;
    glColor4f(v[0], v[1], v[2], v[3]);
}

void glColor3ubv(const GLubyte *v)
{
    if (!v) return;
    if (ps3gl_ptr) ps3gl.imm.color = ps3gl_pack_color_ub(v[0], v[1], v[2], 255);
}

void glColor4ubv(const GLubyte *v)
{
    if (!v) return;
    if (ps3gl_ptr) ps3gl.imm.color = ps3gl_pack_color_ub(v[0], v[1], v[2], v[3]);
}

void glColor3ub(GLubyte r, GLubyte g, GLubyte b)
{
    if (!ps3gl_ptr) return;
    ps3gl.imm.color = ps3gl_pack_color_ub(r, g, b, 255);
}

void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
    if (!ps3gl_ptr) return;
    ps3gl.imm.color = ps3gl_pack_color_ub(r, g, b, a);
}

/* ps3gl's vertex carries no normal: AC never enables GL_LIGHTING (all lighting is
 * baked into vertex colors/lightmaps), so normals have no consumer. */
void glNormal3fv(const GLfloat *v)
{
    (void)v;
}

void glNormalPointer(GLenum type, GLsizei stride, const void *ptr)
{
    (void)type; (void)stride; (void)ptr;
}
