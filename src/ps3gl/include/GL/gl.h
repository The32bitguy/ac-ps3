/*
 * GL/gl.h -- drop-in OpenGL 1.1 + selected ARB/EXT header for ps3gl.
 *
 * Adapted from vendor/samples/ps3gl-xash/include/GL/gl.h (ioquake3/xash3d PS3
 * port) and extended for the AssaultCube renderer: the ARB_texture_env_combine
 * pnames, the stencil two-side / separate entry points, multi-draw, the
 * remaining scalar vertex/texcoord/color forms, and the entry-point prototypes
 * (AC is C++, so every call needs a prototype at the point of use).
 *
 * On the PS3 build this header shadows the SDL one: src/ps3gl/include is put
 * before SDL's include dir, so AC's `#include <SDL_opengl.h>` resolves to
 * src/ps3gl/include/SDL/SDL_opengl.h, which pulls this in.
 * See docs/renderer-architecture.md, "Wave-2 integration".
 */

#ifndef __GL_H_PS3GL__
#define __GL_H_PS3GL__

#include <stddef.h>
#include <stdint.h>

/* ---------------------------------------------------------------- */
/* Types                                                            */
/* ---------------------------------------------------------------- */
typedef unsigned int    GLenum;
typedef unsigned char   GLboolean;
typedef unsigned int    GLbitfield;
typedef signed char     GLbyte;
typedef short           GLshort;
typedef int             GLint;
typedef int             GLsizei;
typedef unsigned char   GLubyte;
typedef unsigned short  GLushort;
typedef unsigned int    GLuint;
typedef float           GLfloat;
typedef float           GLclampf;
typedef double          GLdouble;
typedef double          GLclampd;
typedef void            GLvoid;

typedef ptrdiff_t       GLsizeiptr;
typedef ptrdiff_t       GLintptr;
typedef char            GLchar;
typedef int             GLintptrARB;
typedef int             GLsizeiptrARB;
typedef char            GLcharARB;

#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef APIENTRYP
#define APIENTRYP APIENTRY *
#endif

#define GL_FALSE    0
#define GL_TRUE     1

/* Errors */
#define GL_NO_ERROR                     0
#define GL_INVALID_ENUM                 0x0500
#define GL_INVALID_VALUE                0x0501
#define GL_INVALID_OPERATION            0x0502
#define GL_STACK_OVERFLOW               0x0503
#define GL_STACK_UNDERFLOW              0x0504
#define GL_OUT_OF_MEMORY                0x0505

/* Data types */
#define GL_BYTE                         0x1400
#define GL_UNSIGNED_BYTE                0x1401
#define GL_SHORT                        0x1402
#define GL_UNSIGNED_SHORT               0x1403
#define GL_INT                          0x1404
#define GL_UNSIGNED_INT                 0x1405
#define GL_FLOAT                        0x1406
#define GL_DOUBLE                       0x140A

/* Primitives */
#define GL_POINTS                       0x0000
#define GL_LINES                        0x0001
#define GL_LINE_LOOP                    0x0002
#define GL_LINE_STRIP                   0x0003
#define GL_TRIANGLES                    0x0004
#define GL_TRIANGLE_STRIP               0x0005
#define GL_TRIANGLE_FAN                 0x0006
#define GL_QUADS                        0x0007
#define GL_QUAD_STRIP                   0x0008
#define GL_POLYGON                      0x0009

/* Buffer bits */
#define GL_DEPTH_BUFFER_BIT             0x00000100
#define GL_STENCIL_BUFFER_BIT           0x00000400
#define GL_COLOR_BUFFER_BIT             0x00004000

/* Caps */
#define GL_TEXTURE_2D                   0x0DE1
#define GL_BLEND                        0x0BE2
#define GL_DEPTH_TEST                   0x0B71
#define GL_CULL_FACE                    0x0B44
#define GL_ALPHA_TEST                   0x0BC0
#define GL_SCISSOR_TEST                 0x0C11
#define GL_STENCIL_TEST                 0x0B90
#define GL_FOG                          0x0B60
#define GL_POLYGON_OFFSET_FILL          0x8037
#define GL_POLYGON_OFFSET_LINE          0x2A02
#define GL_POLYGON_OFFSET_POINT         0x2A01
#define GL_CLIP_PLANE0                  0x3000
#define GL_NORMALIZE                    0x0BA1
#define GL_LINE_SMOOTH                  0x0B20
#define GL_STENCIL_TEST_TWO_SIDE_EXT    0x8910

/* Comparison functions */
#define GL_NEVER                        0x0200
#define GL_LESS                         0x0201
#define GL_EQUAL                        0x0202
#define GL_LEQUAL                       0x0203
#define GL_GREATER                      0x0204
#define GL_NOTEQUAL                     0x0205
#define GL_GEQUAL                       0x0206
#define GL_ALWAYS                       0x0207

/* Blend factors */
#define GL_ZERO                         0
#define GL_ONE                          1
#define GL_SRC_COLOR                    0x0300
#define GL_ONE_MINUS_SRC_COLOR          0x0301
#define GL_SRC_ALPHA                    0x0302
#define GL_ONE_MINUS_SRC_ALPHA          0x0303
#define GL_DST_ALPHA                    0x0304
#define GL_ONE_MINUS_DST_ALPHA          0x0305
#define GL_DST_COLOR                    0x0306
#define GL_ONE_MINUS_DST_COLOR          0x0307
#define GL_SRC_ALPHA_SATURATE           0x0308

/* Texture parameters */
#define GL_TEXTURE_MAG_FILTER           0x2800
#define GL_TEXTURE_MIN_FILTER           0x2801
#define GL_TEXTURE_WRAP_S               0x2802
#define GL_TEXTURE_WRAP_T               0x2803
#define GL_TEXTURE_MAX_ANISOTROPY_EXT   0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#define GL_NEAREST                      0x2600
#define GL_LINEAR                       0x2601
#define GL_NEAREST_MIPMAP_NEAREST       0x2700
#define GL_LINEAR_MIPMAP_NEAREST        0x2701
#define GL_NEAREST_MIPMAP_LINEAR        0x2702
#define GL_LINEAR_MIPMAP_LINEAR         0x2703
#define GL_REPEAT                       0x2901
#define GL_CLAMP                        0x2900
#define GL_CLAMP_TO_EDGE                0x812F

/* Internal formats */
#define GL_ALPHA                        0x1906
#define GL_RGB                          0x1907
#define GL_RGBA                         0x1908
#define GL_LUMINANCE                    0x1909
#define GL_LUMINANCE_ALPHA              0x190A
#define GL_ALPHA8                       0x803C
#define GL_LUMINANCE8                   0x8040
#define GL_LUMINANCE8_ALPHA8            0x8045
#define GL_RGB5                         0x8050
#define GL_RGB8                         0x8051
#define GL_RGBA4                        0x8056
#define GL_RGB5_A1                      0x8057
#define GL_RGBA8                        0x8058
#define GL_RGB10_A2                     0x8059
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT  0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3

/* Pixel formats for read/copy */
#define GL_COLOR_INDEX                  0x1900
#define GL_STENCIL_INDEX                0x1901
#define GL_DEPTH_COMPONENT              0x1902
#define GL_RED                          0x1903
#define GL_GREEN                        0x1904
#define GL_BLUE                         0x1905
#define GL_BGR                          0x80E0
#define GL_BGRA                         0x80E1

/* Matrix modes and matrices */
#define GL_MODELVIEW                    0x1700
#define GL_PROJECTION                   0x1701
#define GL_TEXTURE                      0x1702
#define GL_MODELVIEW_MATRIX             0x0BA6
#define GL_PROJECTION_MATRIX            0x0BA7
#define GL_TEXTURE_MATRIX               0x0BA8

/* Vertex arrays */
#define GL_VERTEX_ARRAY                 0x8074
#define GL_NORMAL_ARRAY                 0x8075
#define GL_COLOR_ARRAY                  0x8076
#define GL_INDEX_ARRAY                  0x8077
#define GL_TEXTURE_COORD_ARRAY          0x8078
#define GL_EDGE_FLAG_ARRAY              0x8079

/* glGet parameters */
#define GL_MAX_TEXTURE_SIZE             0x0D33
#define GL_MAX_TEXTURE_UNITS_ARB        0x84E2
#define GL_MAX_LIGHTS                   0x0D31
#define GL_STENCIL_BITS                 0x0D57
#define GL_DEPTH_BITS                   0x0D56
#define GL_RED_BITS                     0x0D52
#define GL_GREEN_BITS                   0x0D53
#define GL_BLUE_BITS                    0x0D54
#define GL_ALPHA_BITS                   0x0D55
#define GL_VENDOR                       0x1F00
#define GL_RENDERER                     0x1F01
#define GL_VERSION                      0x1F02
#define GL_EXTENSIONS                   0x1F03
#define GL_PACK_ALIGNMENT               0x0D05
#define GL_UNPACK_ALIGNMENT             0x0CF5
#define GL_PACK_ROW_LENGTH              0x0D02
#define GL_UNPACK_ROW_LENGTH            0x0CF2
#define GL_LINE_WIDTH                   0x0B21
#define GL_COLOR_WRITEMASK              0x0C23
#define GL_DEPTH_WRITEMASK              0x0B72
#define GL_STENCIL_WRITEMASK            0x0B98
#define GL_VIEWPORT                     0x0BA2
#define GL_SCISSOR_BOX                  0x0C10
#define GL_MAX_VIEWPORT_DIMS            0x0D3A

/* ARB_vertex_buffer_object (kept so shared headers compile; ps3gl accepts the
 * calls and ignores them -- AC never creates a buffer) */
#define GL_ARRAY_BUFFER_ARB             0x8892
#define GL_ELEMENT_ARRAY_BUFFER_ARB     0x8893
#define GL_STATIC_DRAW_ARB              0x88E4
#define GL_DYNAMIC_DRAW_ARB             0x88E8
#define GL_STREAM_DRAW_ARB              0x88E0

/* Cull face / winding */
#define GL_CW                           0x0900
#define GL_CCW                          0x0901
#define GL_FRONT                        0x0404
#define GL_BACK                         0x0405
#define GL_FRONT_AND_BACK               0x0408

/* Shading */
#define GL_FLAT                         0x1D00
#define GL_SMOOTH                       0x1D01

/* Polygon mode */
#define GL_POINT                        0x1B00
#define GL_LINE                         0x1B01
#define GL_FILL                         0x1B02

/* Stencil ops */
#define GL_KEEP                         0x1E00
#define GL_REPLACE                      0x1E01
#define GL_INCR                         0x1E02
#define GL_DECR                         0x1E03
#define GL_INVERT                       0x150A
#define GL_INCR_WRAP                    0x8507
#define GL_DECR_WRAP                    0x8508
#define GL_INCR_WRAP_EXT                0x8507
#define GL_DECR_WRAP_EXT                0x8508

/* TexEnv */
#define GL_TEXTURE_ENV                  0x2300
#define GL_TEXTURE_ENV_MODE             0x2200
#define GL_TEXTURE_ENV_COLOR            0x2201
#define GL_MODULATE                     0x2100
#define GL_DECAL                        0x2101
#define GL_ADD                          0x0104
#define GL_COMBINE                      0x8570
#define GL_COMBINE_ARB                  0x8570
#define GL_COMBINE_RGB                  0x8571
#define GL_COMBINE_RGB_ARB              0x8571
#define GL_COMBINE_ALPHA                0x8572
#define GL_COMBINE_ALPHA_ARB            0x8572
#define GL_RGB_SCALE                    0x8573
#define GL_RGB_SCALE_ARB                0x8573
#define GL_ALPHA_SCALE                  0x0D1C
#define GL_SOURCE0_RGB                  0x8580
#define GL_SOURCE0_RGB_ARB              0x8580
#define GL_SOURCE1_RGB                  0x8581
#define GL_SOURCE1_RGB_ARB              0x8581
#define GL_SOURCE2_RGB                  0x8582
#define GL_SOURCE2_RGB_ARB              0x8582
#define GL_SOURCE0_ALPHA                0x8588
#define GL_SOURCE0_ALPHA_ARB            0x8588
#define GL_SOURCE1_ALPHA                0x8589
#define GL_SOURCE1_ALPHA_ARB            0x8589
#define GL_SOURCE2_ALPHA                0x858A
#define GL_SOURCE2_ALPHA_ARB            0x858A
#define GL_OPERAND0_RGB                 0x8590
#define GL_OPERAND0_RGB_ARB             0x8590
#define GL_OPERAND1_RGB                 0x8591
#define GL_OPERAND1_RGB_ARB             0x8591
#define GL_OPERAND2_RGB                 0x8592
#define GL_OPERAND2_RGB_ARB             0x8592
#define GL_OPERAND0_ALPHA               0x8598
#define GL_OPERAND0_ALPHA_ARB           0x8598
#define GL_OPERAND1_ALPHA               0x8599
#define GL_OPERAND1_ALPHA_ARB           0x8599
#define GL_OPERAND2_ALPHA               0x859A
#define GL_OPERAND2_ALPHA_ARB           0x859A
#define GL_TEXTURE                      0x1702
#define GL_CONSTANT                     0x8576
#define GL_CONSTANT_ARB                 0x8576
#define GL_PRIMARY_COLOR                0x8577
#define GL_PRIMARY_COLOR_ARB            0x8577
#define GL_PREVIOUS                     0x8578
#define GL_PREVIOUS_ARB                 0x8578
#define GL_INTERPOLATE                  0x8575
#define GL_INTERPOLATE_ARB              0x8575
#define GL_SUBTRACT                     0x84E7
#define GL_SUBTRACT_ARB                 0x84E7
#define GL_DOT3_RGB                     0x86AE
#define GL_DOT3_RGB_ARB                 0x86AE
#define GL_DOT3_RGBA                    0x86AF
#define GL_DOT3_RGBA_ARB                0x86AF

/* Multitexture */
#define GL_TEXTURE0                     0x84C0
#define GL_TEXTURE0_ARB                 0x84C0
#define GL_TEXTURE1                     0x84C1
#define GL_TEXTURE1_ARB                 0x84C1
#define GL_TEXTURE2                     0x84C2
#define GL_TEXTURE2_ARB                 0x84C2
#define GL_TEXTURE3                     0x84C3
#define GL_TEXTURE3_ARB                 0x84C3

/* Fog */
#define GL_FOG_INDEX                    0x0B61
#define GL_FOG_DENSITY                  0x0B62
#define GL_FOG_START                    0x0B63
#define GL_FOG_END                      0x0B64
#define GL_FOG_MODE                     0x0B65
#define GL_FOG_COLOR                    0x0B66
#define GL_FOG_HINT                     0x0C54
#define GL_EXP                          0x0800
#define GL_EXP2                         0x0801

/* Texgen (tracked only) */
#define GL_S                            0x2000
#define GL_T                            0x2001
#define GL_R                            0x2002
#define GL_Q                            0x2003
#define GL_TEXTURE_GEN_S                0x0C60
#define GL_TEXTURE_GEN_T                0x0C61
#define GL_TEXTURE_GEN_R                0x0C62
#define GL_TEXTURE_GEN_Q                0x0C63
#define GL_TEXTURE_GEN_MODE             0x2500
#define GL_EYE_LINEAR                   0x2400
#define GL_OBJECT_LINEAR                0x2401
#define GL_SPHERE_MAP                   0x2402

/* Display lists */
#define GL_COMPILE                      0x1300
#define GL_COMPILE_AND_EXECUTE          0x1301

/* Misc */
#define GL_GENERATE_MIPMAP              0x8191
#define GL_GENERATE_MIPMAP_HINT         0x8192
#define GL_LINE_SMOOTH_HINT             0x0C52
#define GL_DONT_CARE                    0x1100
#define GL_FASTEST                      0x1101
#define GL_NICEST                       0x1102
#define GL_NONE                         0

/* ---------------------------------------------------------------- */
/* Entry points                                                     */
/* ---------------------------------------------------------------- */
/* AC is C++ and calls into ps3gl, which is C: without this the console link
 * fails on every gl* symbol. */
#ifdef __cplusplus
extern "C" {
#endif

/* State */
void glEnable(GLenum cap);
void glDisable(GLenum cap);
GLboolean glIsEnabled(GLenum cap);
void glBlendFunc(GLenum sfactor, GLenum dfactor);
void glAlphaFunc(GLenum func, GLclampf ref);
void glDepthFunc(GLenum func);
void glDepthMask(GLboolean flag);
void glDepthRange(GLclampd n, GLclampd f);
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void glCullFace(GLenum mode);
void glFrontFace(GLenum mode);
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void glShadeModel(GLenum mode);
void glPolygonOffset(GLfloat factor, GLfloat units);
void glPolygonMode(GLenum face, GLenum mode);
void glLineWidth(GLfloat width);
void glPointSize(GLfloat size);
void glHint(GLenum target, GLenum mode);
void glClipPlane(GLenum plane, const GLdouble *equation);

/* Stencil */
void glStencilFunc(GLenum func, GLint ref, GLuint mask);
void glStencilMask(GLuint mask);
void glStencilOp(GLenum fail, GLenum zfail, GLenum zpass);
void glActiveStencilFaceEXT(GLenum face);
void glStencilOpSeparateATI(GLenum face, GLenum fail, GLenum zfail, GLenum zpass);
void glStencilFuncSeparateATI(GLenum frontfunc, GLenum backfunc, GLint ref, GLuint mask);

/* Framebuffer ops */
void glClear(GLbitfield mask);
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void glClearDepth(GLclampd depth);
void glClearStencil(GLint s);
void glDrawBuffer(GLenum mode);
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *pixels);
void glFinish(void);
void glFlush(void);

/* Queries */
void glGetIntegerv(GLenum pname, GLint *params);
void glGetBooleanv(GLenum pname, GLboolean *params);
void glGetFloatv(GLenum pname, GLfloat *params);
const GLubyte *glGetString(GLenum name);
GLenum glGetError(void);

/* Matrix stack */
void glMatrixMode(GLenum mode);
void glLoadIdentity(void);
void glLoadMatrixf(const GLfloat *m);
void glMultMatrixf(const GLfloat *m);
void glPushMatrix(void);
void glPopMatrix(void);
void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void glTranslatef(GLfloat x, GLfloat y, GLfloat z);
void glScalef(GLfloat x, GLfloat y, GLfloat z);
void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);

/* Immediate mode */
void glBegin(GLenum mode);
void glEnd(void);
void glVertex2f(GLfloat x, GLfloat y);
void glVertex2d(GLdouble x, GLdouble y);
void glVertex2i(GLint x, GLint y);
void glVertex3f(GLfloat x, GLfloat y, GLfloat z);
void glVertex3fv(const GLfloat *v);
void glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void glTexCoord2f(GLfloat s, GLfloat t);
void glTexCoord2i(GLint s, GLint t);
void glTexCoord2fv(const GLfloat *v);
void glTexCoord3f(GLfloat s, GLfloat t, GLfloat r);
void glMultiTexCoord2fARB(GLenum target, GLfloat s, GLfloat t);
void glMultiTexCoord2f(GLenum target, GLfloat s, GLfloat t);
void glMultiTexCoord3f(GLenum target, GLfloat s, GLfloat t, GLfloat r);
void glMultiTexCoord3fARB(GLenum target, GLfloat s, GLfloat t, GLfloat r);
void glColor3f(GLfloat r, GLfloat g, GLfloat b);
void glColor3d(GLdouble r, GLdouble g, GLdouble b);
void glColor3fv(const GLfloat *v);
void glColor3ubv(const GLubyte *v);
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glColor4fv(const GLfloat *v);
void glColor3ub(GLubyte r, GLubyte g, GLubyte b);
void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a);
void glColor4ubv(const GLubyte *v);
void glNormal3fv(const GLfloat *v);

/* Textures */
void glBindTexture(GLenum target, GLuint texture);
void glGenTextures(GLsizei n, GLuint *textures);
void glDeleteTextures(GLsizei n, const GLuint *textures);
GLboolean glIsTexture(GLuint texture);
void glTexImage2D(GLenum target, GLint level, GLint internalformat,
                  GLsizei width, GLsizei height, GLint border,
                  GLenum format, GLenum type, const void *pixels);
void glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                     GLsizei w, GLsizei h, GLenum format, GLenum type, const void *pixels);
void glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void *pixels);
void glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                         GLint x, GLint y, GLsizei w, GLsizei h);
void glTexParameterf(GLenum target, GLenum pname, GLfloat param);
void glTexParameteri(GLenum target, GLenum pname, GLint param);
void glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params);
void glTexEnvf(GLenum target, GLenum pname, GLfloat param);
void glTexEnvi(GLenum target, GLenum pname, GLint param);
void glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params);
void glActiveTexture(GLenum texture);
void glActiveTextureARB(GLenum texture);
void glClientActiveTexture(GLenum texture);
void glClientActiveTextureARB(GLenum texture);
void glPixelStorei(GLenum pname, GLint param);

/* Vertex arrays */
void glVertexPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
void glColorPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
void glNormalPointer(GLenum type, GLsizei stride, const void *ptr);
void glEnableClientState(GLenum cap);
void glDisableClientState(GLenum cap);
void glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices);
void glDrawArrays(GLenum mode, GLint first, GLsizei count);
void glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count,
                         GLenum type, const void *indices);
void glMultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count,
                          GLsizei primcount);
void glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type,
                            const void *const *indices, GLsizei primcount);

/* Display lists (recorded, see ps3gl_list.c) */
GLuint glGenLists(GLsizei range);
void glDeleteLists(GLuint list, GLsizei range);
void glNewList(GLuint list, GLenum mode);
void glEndList(void);
void glCallList(GLuint list);

/* Fog */
void glFogf(GLenum pname, GLfloat param);
void glFogi(GLenum pname, GLint param);
void glFogfv(GLenum pname, const GLfloat *params);
void glTexGeni(GLenum coord, GLenum pname, GLint param);

#ifdef __cplusplus
}
#endif

#endif /* __GL_H_PS3GL__ */
