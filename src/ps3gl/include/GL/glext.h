/*
 * GL/glext.h -- the extension declarations AssaultCube's renderer uses.
 *
 * AC includes this after <SDL_opengl.h> (with GL_GLEXT_LEGACY defined) and only
 * needs the PFN typedefs for the entry points it resolves through
 * SDL_GL_GetProcAddress at startup, plus the handful of EXT/ARB enums that the
 * real glext.h would have supplied. ps3gl supplies all of it statically, so on
 * PS3 the "proc address" lookup is answered by ps3gl_getprocaddress().
 */

#ifndef __glext_h_ps3gl_
#define __glext_h_ps3gl_

#include "gl.h"

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 0
#endif

/* GL_ARB_multitexture */
typedef void (APIENTRYP PFNGLACTIVETEXTUREARBPROC)(GLenum texture);
typedef void (APIENTRYP PFNGLCLIENTACTIVETEXTUREARBPROC)(GLenum texture);
typedef void (APIENTRYP PFNGLMULTITEXCOORD1FARBPROC)(GLenum target, GLfloat s);
typedef void (APIENTRYP PFNGLMULTITEXCOORD2FARBPROC)(GLenum target, GLfloat s, GLfloat t);
typedef void (APIENTRYP PFNGLMULTITEXCOORD3FARBPROC)(GLenum target, GLfloat s, GLfloat t, GLfloat r);
typedef void (APIENTRYP PFNGLMULTITEXCOORD4FARBPROC)(GLenum target, GLfloat s, GLfloat t, GLfloat r, GLfloat q);

/* GL_EXT_multi_draw_arrays */
typedef void (APIENTRYP PFNGLMULTIDRAWARRAYSEXTPROC)(GLenum mode, const GLint *first,
                                                     const GLsizei *count, GLsizei primcount);
typedef void (APIENTRYP PFNGLMULTIDRAWELEMENTSEXTPROC)(GLenum mode, const GLsizei *count,
                                                       GLenum type, const void *const *indices,
                                                       GLsizei primcount);

/* GL_EXT_draw_range_elements */
typedef void (APIENTRYP PFNGLDRAWRANGEELEMENTSEXTPROC)(GLenum mode, GLuint start, GLuint end,
                                                       GLsizei count, GLenum type,
                                                       const void *indices);

/* GL_EXT_stencil_two_side */
typedef void (APIENTRYP PFNGLACTIVESTENCILFACEEXTPROC)(GLenum face);

/* GL_ATI_separate_stencil */
typedef void (APIENTRYP PFNGLSTENCILOPSEPARATEATIPROC)(GLenum face, GLenum sfail,
                                                       GLenum dpfail, GLenum dppass);
typedef void (APIENTRYP PFNGLSTENCILFUNCSEPARATEATIPROC)(GLenum frontfunc, GLenum backfunc,
                                                         GLint ref, GLuint mask);

/* Enums the real glext.h supplied (kept here so AC's sources compile unchanged) */
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB 0x84C0
#endif
#ifndef GL_TEXTURE1_ARB
#define GL_TEXTURE1_ARB 0x84C1
#endif
#ifndef GL_MAX_TEXTURE_UNITS_ARB
#define GL_MAX_TEXTURE_UNITS_ARB 0x84E2
#endif
#ifndef GL_STENCIL_TEST_TWO_SIDE_EXT
#define GL_STENCIL_TEST_TWO_SIDE_EXT 0x8910
#endif
#ifndef GL_INCR_WRAP_EXT
#define GL_INCR_WRAP_EXT 0x8507
#endif
#ifndef GL_DECR_WRAP_EXT
#define GL_DECR_WRAP_EXT 0x8508
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

#endif /* __glext_h_ps3gl_ */
