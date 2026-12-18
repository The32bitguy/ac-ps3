/*
 * host/rsx/rsx.h -- host (PS3GL_HOST_NULL) mirror of PSL1GHT's <rsx/rsx.h>.
 *
 * Every RSX command setter ps3gl calls is neutralized here: the call still
 * happens (so arity and argument evaluation are compiled and checked), it just
 * produces no command. Allocation, offset translation and label addresses stay
 * real so the vertex ring, texture uploads and fence logic execute for real and
 * can be asserted by tools/tests/glshim_test.c.
 *
 * ps3gl_host_rsx_calls counts neutralized calls; the test and the HUD use it to
 * prove the GL front end reached the emitter.
 */

#ifndef PS3GL_HOST_RSX_H
#define PS3GL_HOST_RSX_H

#include "gcm_sys.h"
#include <stdlib.h>

typedef struct _rsxVertexProgram {
    const void *data;
    u32         size;
} rsxVertexProgram;

typedef struct _rsxFragmentProgram {
    const void *data;
    u32         size;
} rsxFragmentProgram;

typedef struct _rsxProgramConst {
    const char *name;
    u32         offset;
} rsxProgramConst;

/* Attribute slots */
#define GCM_VERTEX_ATTRIB_POS       0
#define GCM_VERTEX_ATTRIB_NORMAL    2
#define GCM_VERTEX_ATTRIB_COLOR0    3
#define GCM_VERTEX_ATTRIB_COLOR1    4
#define GCM_VERTEX_ATTRIB_TEX0      8
#define GCM_VERTEX_ATTRIB_TEX1      9

/* Attribute types */
#define GCM_VERTEX_DATA_TYPE_F32         0x02
#define GCM_INDEX_TYPE_32B               0   /* R70: values as in the real gcm_sys.h */
#define GCM_INDEX_TYPE_16B               1
#define GCM_VERTEX_DATA_TYPE_U8        0x04  /* 4 packed bytes, big-endian A8R8G8B8 */

/* Primitive types */
#define GCM_TYPE_POINTS             1
#define GCM_TYPE_LINES              2
#define GCM_TYPE_LINE_LOOP          3
#define GCM_TYPE_LINE_STRIP         4
#define GCM_TYPE_TRIANGLES          5
#define GCM_TYPE_TRIANGLE_STRIP     6
#define GCM_TYPE_TRIANGLE_FAN       7
#define GCM_TYPE_QUADS              8

#define GCM_ZERO              0x00
#define GCM_ONE               0x01
#define GCM_SRC_COLOR         0x10
#define GCM_ONE_MINUS_SRC_COLOR 0x11
#define GCM_SRC_ALPHA         0x12
#define GCM_ONE_MINUS_SRC_ALPHA 0x13
#define GCM_DST_ALPHA         0x14
#define GCM_ONE_MINUS_DST_ALPHA 0x15
#define GCM_DST_COLOR         0x16
#define GCM_ONE_MINUS_DST_COLOR 0x17

#define GCM_FUNC_ADD            0x00
#define GCM_FUNC_MIN            0x01
#define GCM_FUNC_MAX            0x02
#define GCM_FUNC_SUBTRACT            0x03
#define GCM_FUNC_REVERSE_SUBTRACT        0x04

#define GCM_NEVER              0x10
#define GCM_LESS               0x11
#define GCM_EQUAL              0x12
#define GCM_LEQUAL             0x13
#define GCM_GREATER            0x14
#define GCM_NOTEQUAL           0x15
#define GCM_GEQUAL             0x16
#define GCM_ALWAYS             0x17

/* Stencil ops. Note GCM_ZERO is shared with the blend factors above: PSL1GHT
 * has one GCM_ZERO for both, which is why the two tables must not define it
 * twice (the console header would reject the redefinition). */
#define GCM_KEEP         0x01
#define GCM_REPLACE      0x03
#define GCM_INCR         0x04
#define GCM_DECR         0x05
#define GCM_INVERT       0x06
#define GCM_INCR_WRAP    0x07
#define GCM_DECR_WRAP    0x08

/* Colour write mask: one bit per byte lane (gcm_sys.h). */
#define GCM_COLOR_MASK_B            0x00000001
#define GCM_COLOR_MASK_G            0x00000100
#define GCM_COLOR_MASK_R            0x00010000
#define GCM_COLOR_MASK_A            0x01000000

#define GCM_SHADE_MODEL_FLAT        0x00
#define GCM_SHADE_MODEL_SMOOTH      0x01

#define GCM_SURFACE_TARGET          0x0000
#define GCM_SURFACE_DEPTH           0x0001
#define GCM_SURFACE_STENCIL         0x0002

#define GCM_CULL_FRONT              0x01
#define GCM_CULL_BACK               0x02
#define GCM_FRONTFACE_CW            0x00
#define GCM_FRONTFACE_CCW           0x01

/* Neutralized command setters.
 *
 * Each name is aliased to one variadic stub instead of a variadic macro: that
 * way the arguments are still evaluated (so a host build catches "unused
 * variable" bugs in the emission paths the same way a console build would) and
 * the call still increments ps3gl_host_rsx_calls. Type checking is deliberately
 * given up here -- the console build uses PSL1GHT's real prototypes. */
extern unsigned long ps3gl_host_rsx_calls;

static inline void ps3gl_rsx_stub(void *ctx, ...)
{
    (void)ctx;
    ps3gl_host_rsx_calls++;
}

#define rsxSetBlendEnable               ps3gl_rsx_stub
#define rsxSetBlendFunc                 ps3gl_rsx_stub
#define rsxSetBlendEquation             ps3gl_rsx_stub
#define rsxSetAlphaTestEnable           ps3gl_rsx_stub
#define rsxSetAlphaFunc                 ps3gl_rsx_stub
#define rsxSetDepthTestEnable           ps3gl_rsx_stub
#define rsxSetDepthWriteEnable          ps3gl_rsx_stub
#define rsxSetDepthFunc                 ps3gl_rsx_stub
#define rsxSetCullFaceEnable            ps3gl_rsx_stub
#define rsxSetCullFace                  ps3gl_rsx_stub
#define rsxSetFrontFace                 ps3gl_rsx_stub
#define rsxSetScissor                   ps3gl_rsx_stub
#define rsxSetViewport                  ps3gl_rsx_stub
#define rsxSetViewportClip              ps3gl_rsx_stub
#define rsxSetColorMask                 ps3gl_rsx_stub
#define rsxSetShadeModel                ps3gl_rsx_stub
#define rsxSetPolygonOffsetFillEnable   ps3gl_rsx_stub
#define rsxSetPolygonOffset             ps3gl_rsx_stub
#define rsxSetStencilTestEnable         ps3gl_rsx_stub
#define rsxSetStencilFunc               ps3gl_rsx_stub
#define rsxSetStencilMask               ps3gl_rsx_stub
#define rsxSetStencilOp                 ps3gl_rsx_stub
#define rsxSetClearColor                ps3gl_rsx_stub
#define rsxSetClearDepthStencil         ps3gl_rsx_stub
#define rsxClearSurface                 ps3gl_rsx_stub
#define rsxSetWriteBackendLabel         ps3gl_rsx_stub
#define rsxSetWriteCommandLabel         ps3gl_rsx_stub
#define rsxSetJumpCommand               ps3gl_rsx_stub
#define rsxSetWaitLabel                 ps3gl_rsx_stub
#define rsxFlushBuffer                  ps3gl_rsx_stub
#define rsxFinish                       ps3gl_rsx_stub
#define rsxBindVertexArrayAttrib        ps3gl_rsx_stub
#define rsxDrawVertexArray              ps3gl_rsx_stub
#define rsxDrawIndexArray               ps3gl_rsx_stub
#define rsxSetVertexProgramParameter    ps3gl_rsx_stub
#define rsxLoadVertexProgram            ps3gl_rsx_stub
#define rsxLoadFragmentProgramLocation  ps3gl_rsx_stub
#define rsxInvalidateTextureCache       ps3gl_rsx_stub
#define rsxTextureControl               ps3gl_rsx_stub
#define rsxLoadTexture                  ps3gl_rsx_stub
#define rsxTextureFilter                ps3gl_rsx_stub
#define rsxTextureWrapMode              ps3gl_rsx_stub

/* Fragment-program constants.  The real ps3gl needs these to find and patch
 * uniforms (env0/env1/scale/fog_*), so the host mirror declares them too: on the
 * host there is no Cg reflection and no constant bank, so GetConst() answers
 * NULL (ps3gl then skips the upload) and the setter is a no-op. */
static inline rsxProgramConst *rsxFragmentProgramGetConst(const rsxFragmentProgram *fp,
                                                         const char *name)
{
    (void)fp; (void)name;
    return NULL;
}

static inline void rsxSetFragmentProgramParameter(gcmContextData *context,
                                                  const rsxFragmentProgram *program,
                                                  const rsxProgramConst *param,
                                                  const f32 *value,
                                                  u32 offset, u32 location)
{
    ps3gl_rsx_stub(context, program, param, value, offset, location);
}

/* The real ones. */
static inline void *rsxMemalign(u32 align, u32 size)
{
    /* malloc() on the host; the console path uses RSX-local XDR.
     *
     * The bookkeeping pointer lives in the `sizeof(void *)` bytes *before* the
     * aligned block, so the allocation has to reserve them too: `size + align`
     * was one word short whenever malloc returned an address that was already
     * within eight bytes of the alignment, and the store then landed in the
     * previous block's redzone (ASan: heap-buffer-overflow at this line, and an
     * irregular abort at exit without it). */
    void *p = malloc((size_t)size + (size_t)align + sizeof(void *));
    void *aligned;
    if (!p) return NULL;
    aligned = (void *)(((uintptr_t)p + sizeof(void *) + (align - 1))
                       & ~(uintptr_t)(align - 1));
    *(void **)((uintptr_t)aligned - sizeof(void *)) = p;
    return aligned;
}

static inline void rsxFree(void *ptr)
{
    if (ptr) free(*(void **)((uintptr_t)ptr - sizeof(void *)));
}

static inline int rsxAddressToOffset(const void *ptr, u32 *offset)
{
    if (offset) *offset = (u32)((uintptr_t)ptr & 0x0FFFFFFFu);
    return 0;
}

/* The .fpo/.vpo blobs are Cg binaries, not the mirror structs above: on the
 * host they are opaque, so there is no ucode to hand out. Returning size 0 is
 * what tells ps3gl to skip the RSX upload while still having a program object. */
static inline void rsxFragmentProgramGetUCode(rsxFragmentProgram *fp,
                                              void **ucode, u32 *size)
{
    (void)fp;
    if (ucode) *ucode = NULL;
    if (size)  *size  = 0;
}

static inline void rsxVertexProgramGetUCode(rsxVertexProgram *vp,
                                            void **ucode, u32 *size)
{
    (void)vp;
    if (ucode) *ucode = NULL;
    if (size)  *size  = 0;
}

static inline rsxProgramConst *rsxVertexProgramGetConst(rsxVertexProgram *vp,
                                                       const char *name)
{
    /* Host has no Cg reflection: the constant is never patchable, so ps3gl
     * skips the RSX upload (it still computes and stores the MVP). */
    (void)vp; (void)name;
    return NULL;
}

#endif /* PS3GL_HOST_RSX_H */
