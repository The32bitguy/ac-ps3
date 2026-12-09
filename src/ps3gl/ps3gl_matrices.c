/* ps3gl_matrices.c -- GL-to-RSX: matrix stacks and the MVP the vertex program
 * consumes.
 *
 * Compared with the xash variant this adds the per-TMU texture matrix stack:
 * AC's water pass does glMatrixMode(GL_TEXTURE) + glLoadMatrixf(mvp.projective())
 * to map a screen-projected reflection/refraction texture onto the water
 * surface (water.cpp:setprojtexmatrix). The matrix cannot be a VP uniform (the
 * shared q3 VP has no texture-matrix input), so it is applied on the CPU while
 * texcoords are emitted -- see ps3gl_vertices.c and the RISK note in
 * docs/renderer-architecture.md.
 */

#include "ps3gl.h"
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static ps3gl_matstack_t *stack_for(GLenum mode)
{
    switch (mode) {
    case GL_PROJECTION: return &ps3gl.proj;
    case GL_TEXTURE:    return &ps3gl.tex[ps3gl.active_tmu];
    default:            return &ps3gl.mv;
    }
}

static ps3gl_matstack_t *current_stack(void)
{
    return stack_for(ps3gl.matrix_mode);
}

static float *current_matrix(void)
{
    ps3gl_matstack_t *s = current_stack();
    return s->stack[s->depth];
}

/* Recompute the cached identity test after any write. Texture-matrix vertices go
 * through ps3gl_vertices.c's per-vertex transform only when this is false. */
static void stack_touch(ps3gl_matstack_t *s)
{
    s->dirty = 1;
    s->identity = memcmp(s->stack[s->depth], ps3gl_identity, 64) == 0;
}

/* Column-major 4x4 multiply: out = a * b */
static void mat4_mul(float *out, const float *a, const float *b)
{
    float tmp[16];
    int c, r;
    for (c = 0; c < 4; c++) {
        for (r = 0; r < 4; r++) {
            tmp[c * 4 + r] =
                a[0 * 4 + r] * b[c * 4 + 0] +
                a[1 * 4 + r] * b[c * 4 + 1] +
                a[2 * 4 + r] * b[c * 4 + 2] +
                a[3 * 4 + r] * b[c * 4 + 3];
        }
    }
    memcpy(out, tmp, sizeof(tmp));
}

/* Column-major -> row-major for the RSX vertex-program constant block */
static void mat4_transpose(float *out, const float *in)
{
    int r, c;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            out[r * 4 + c] = in[c * 4 + r];
}

void ps3gl_matrices_init(void)
{
    int i;

    ps3gl.mv.depth = 0;
    ps3gl.mv.dirty = 1;
    memcpy(ps3gl.mv.stack[0], ps3gl_identity, sizeof(ps3gl_identity));
    ps3gl.mv.identity = 1;

    ps3gl.proj.depth = 0;
    ps3gl.proj.dirty = 1;
    memcpy(ps3gl.proj.stack[0], ps3gl_identity, sizeof(ps3gl_identity));
    ps3gl.proj.identity = 1;

    for (i = 0; i < PS3GL_MAX_TMUS; i++) {
        ps3gl.tex[i].depth = 0;
        ps3gl.tex[i].dirty = 1;
        memcpy(ps3gl.tex[i].stack[0], ps3gl_identity, sizeof(ps3gl_identity));
        ps3gl.tex[i].identity = 1;
    }

    ps3gl.matrix_mode = GL_MODELVIEW;
}

int ps3gl_matrix_depth(GLenum mode)
{
    return stack_for(mode)->depth;
}

const float *ps3gl_matrix_current(GLenum mode)
{
    ps3gl_matstack_t *s = stack_for(mode);
    return s->stack[s->depth];
}

/* ---------------------------------------------------------------- */
/* GL entry points                                                  */
/* ---------------------------------------------------------------- */

void glMatrixMode(GLenum mode)
{
    if (!ps3gl_ptr) return;
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE)
        return;
    ps3gl.matrix_mode = mode;
}

void glLoadIdentity(void)
{
    float *m;
    if (!ps3gl_ptr) return;
    m = current_matrix();
    memcpy(m, ps3gl_identity, 64);
    stack_touch(current_stack());
}

void glLoadMatrixf(const GLfloat *mat)
{
    float *m;
    if (!ps3gl_ptr || !mat) return;
    m = current_matrix();
    memcpy(m, mat, 64);
    stack_touch(current_stack());
}

void glMultMatrixf(const GLfloat *mat)
{
    float *m;
    if (!ps3gl_ptr || !mat) return;
    m = current_matrix();
    mat4_mul(m, m, mat);
    stack_touch(current_stack());
}

void glPushMatrix(void)
{
    ps3gl_matstack_t *s;
    if (!ps3gl_ptr) return;
    s = current_stack();
    if (s->depth < PS3GL_MAX_MATRIX_STACK - 1) {
        memcpy(s->stack[s->depth + 1], s->stack[s->depth], 64);
        s->depth++;
        stack_touch(s);
    } else {
        ps3gl_log("[ps3gl] WARNING: matrix stack overflow (mode 0x%x)\n",
                  (unsigned)ps3gl.matrix_mode);
    }
}

void glPopMatrix(void)
{
    ps3gl_matstack_t *s;
    if (!ps3gl_ptr) return;
    s = current_stack();
    if (s->depth > 0) {
        s->depth--;
        stack_touch(s);
    }
}

void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t,
             GLdouble n, GLdouble f)
{
    float ortho[16];
    float *m;

    if (!ps3gl_ptr) return;

    memset(ortho, 0, sizeof(ortho));
    ortho[0]  =  2.0f / (float)(r - l);
    ortho[5]  =  2.0f / (float)(t - b);
    ortho[10] = -2.0f / (float)(f - n);
    ortho[12] = -(float)(r + l) / (float)(r - l);
    ortho[13] = -(float)(t + b) / (float)(t - b);
    ortho[14] = -(float)(f + n) / (float)(f - n);
    ortho[15] =  1.0f;

    m = current_matrix();
    mat4_mul(m, m, ortho);
    stack_touch(current_stack());
}

void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t,
               GLdouble n, GLdouble f)
{
    float frus[16];
    float nn = (float)n;
    float *m;

    if (!ps3gl_ptr) return;

    memset(frus, 0, sizeof(frus));
    frus[0]  = 2.0f * nn / (float)(r - l);
    frus[5]  = 2.0f * nn / (float)(t - b);
    frus[8]  = (float)(r + l) / (float)(r - l);
    frus[9]  = (float)(t + b) / (float)(t - b);
    frus[10] = -(float)(f + n) / (float)(f - n);
    frus[11] = -1.0f;
    frus[14] = -2.0f * nn * (float)f / (float)(f - n);

    m = current_matrix();
    mat4_mul(m, m, frus);
    stack_touch(current_stack());
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    float tr[16];
    float *m;
    if (!ps3gl_ptr) return;
    memcpy(tr, ps3gl_identity, sizeof(tr));
    tr[12] = x;
    tr[13] = y;
    tr[14] = z;
    m = current_matrix();
    mat4_mul(m, m, tr);
    stack_touch(current_stack());
}

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    float sc[16];
    float *m;
    if (!ps3gl_ptr) return;
    memset(sc, 0, sizeof(sc));
    sc[0]  = x;
    sc[5]  = y;
    sc[10] = z;
    sc[15] = 1.0f;
    m = current_matrix();
    mat4_mul(m, m, sc);
    stack_touch(current_stack());
}

void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    float rad = angle * (float)(M_PI / 180.0);
    float c = cosf(rad), s = sinf(rad);
    float len = sqrtf(x * x + y * y + z * z);
    float ic;
    float rot[16];
    float *m;

    if (!ps3gl_ptr) return;
    if (len < 1e-6f) return;
    x /= len; y /= len; z /= len;
    ic = 1.0f - c;

    rot[0]  = x * x * ic + c;     rot[4]  = x * y * ic - z * s;  rot[8]  = x * z * ic + y * s;  rot[12] = 0;
    rot[1]  = y * x * ic + z * s; rot[5]  = y * y * ic + c;      rot[9]  = y * z * ic - x * s;  rot[13] = 0;
    rot[2]  = z * x * ic - y * s; rot[6]  = z * y * ic + x * s;  rot[10] = z * z * ic + c;      rot[14] = 0;
    rot[3]  = 0;                  rot[7]  = 0;                  rot[11] = 0;                  rot[15] = 1;

    m = current_matrix();
    mat4_mul(m, m, rot);
    stack_touch(current_stack());
}

void glGetFloatv(GLenum pname, GLfloat *params)
{
    if (!params) return;

    switch (pname) {
    case GL_MODELVIEW_MATRIX:
        memcpy(params, ps3gl.mv.stack[ps3gl.mv.depth], 64);
        break;
    case GL_PROJECTION_MATRIX:
        memcpy(params, ps3gl.proj.stack[ps3gl.proj.depth], 64);
        break;
    case GL_TEXTURE_MATRIX:
        memcpy(params, ps3gl.tex[ps3gl.active_tmu].stack[ps3gl.tex[ps3gl.active_tmu].depth], 64);
        break;
    case GL_FOG_COLOR:
        memcpy(params, ps3gl.fog.color, sizeof(ps3gl.fog.color));
        break;
    case GL_FOG_DENSITY: params[0] = ps3gl.fog.density; break;
    case GL_FOG_START:   params[0] = ps3gl.fog.start;   break;
    case GL_FOG_END:     params[0] = ps3gl.fog.end;     break;
    case GL_LINE_WIDTH:  params[0] = ps3gl.rs.line_width; break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- */
/* MVP for the vertex program                                       */
/* ---------------------------------------------------------------- */

/* Transposed (row-major) MVP as the VP constant block expects it. */
static float    s_mvp[16];
static uint32_t s_mvp_generation = 1;

/* Transposed *model-view* matrix, uploaded next to the MVP for the fog
 * coordinate (W8-S3).
 *
 * GL_LINEAR fog with the default GL_FOG_COORD_SRC == FRAGMENT_DEPTH fogs by
 * |z_eye|, the third component of the model-view transform of the vertex.
 * W8-S1 tried to read that as the clip-space w ("a standard perspective matrix
 * has row 3 == (0,0,-1,0), so w == -z_eye"), which is true of the *GL
 * projection matrix* but not of this shim's composed MVP: measured on
 * ac_desert the world MVP's corner element is m[15] == 1.0, so w interpolates
 * to ~1 and the fog factor stayed identically 0 -- the frame was byte-identical
 * to the pre-fog one (build-ps3-logs/w8s3/REPORT.md Sec. 3).  Taking z from
 * the model-view row instead is exact and convention-independent, and it also
 * gives the 2D passes (identity model-view, vertices at z == 0) a fog
 * coordinate of 0, so the HUD never fogs -- exactly what desktop GL does under
 * glOrtho. */
static float    s_mv[16];

const float *ps3gl_get_mvp(void)
{
    return s_mvp;
}

const float *ps3gl_get_mv(void)
{
    return s_mv;
}

uint32_t ps3gl_get_mvp_generation(void);

uint32_t ps3gl_get_mvp_generation(void)
{
    return s_mvp_generation;
}

void ps3gl_apply_matrices(void)
{
    float mvp[16];

    if (!ps3gl_ptr) return;
    if (!ps3gl.mv.dirty && !ps3gl.proj.dirty) return;

    mat4_mul(mvp, ps3gl.proj.stack[ps3gl.proj.depth],
                  ps3gl.mv.stack[ps3gl.mv.depth]);
    mat4_transpose(s_mvp, mvp);
    mat4_transpose(s_mv, ps3gl.mv.stack[ps3gl.mv.depth]);
    s_mvp_generation++;

    ps3gl.mv.dirty = 0;
    ps3gl.proj.dirty = 0;
}
