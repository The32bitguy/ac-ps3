/*
 * host/rsx/gcm_sys.h -- host (PS3GL_HOST_NULL) mirror of PSL1GHT's <rsx/gcm_sys.h>.
 *
 * Declares the GCM types and constants ps3gl uses, and the handful of GCM
 * entry points whose return value ps3gl acts on (rsxMemalign / rsxAddressToOffset /
 * gcmGetLabelAddress / rsxFinish). The rest of the GCM API is neutralized in
 * host/rsx/rsx.h.
 *
 * Field names below follow PSL1GHT's gcmTexture: ps3gl only ever assigns fields
 * by name, so a host build and a console build compile the same source.
 */

#ifndef PS3GL_HOST_GCM_SYS_H
#define PS3GL_HOST_GCM_SYS_H

#include "../ppu-types.h"
#include <stdlib.h>
#include <string.h>

/* Opaque command buffer. On the console this is the real gcmContextData
 * (begin/current/end/callback); ps3gl only passes the pointer around, so the
 * host mirror is a distinct type with the same name.  `begin` is kept because
 * the FIFO budget check (ps3gl_fifo_guard, R12) measures the stream in words
 * between begin and current -- the same arithmetic then runs off-console. */
typedef struct _gcmContextData {
    u32 *begin;
    u32 *current;
    u32 *end;
    s32 (*callback)(struct _gcmContextData *, u32);
} gcmContextData;

/* RSX control register mirror: put/get/ref in words.  A host run never advances
 * them, which is exactly what the budget check has to tolerate. */
typedef struct _gcmCtrlRegister {
    volatile u32 put;
    volatile u32 get;
    volatile u32 ref;
} gcmControlRegister;

static inline gcmControlRegister *gcmGetControlRegister(void)
{
    static gcmControlRegister reg = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    return &reg;
}

/* The console answers the *default* command buffer size in words.  The host
 * mirror cannot know it, so ps3gl falls back to end - begin there. */
static inline u32 gcmGetDefaultCommandWordSize(void)
{
    return 0;
}

/* gcmTexture: PSL1GHT field order. */
typedef struct {
    u8  format;
    u8  mipmap;
    u8  dimension;
    u8  cubemap;
    u32 remap;
    u16 width;
    u16 height;
    u16 depth;
    u8  location;
    u8  padding;
    u32 pitch;
    u32 offset;
} gcmTexture;

/* Texture formats ps3gl emits. */
#define GCM_TEXTURE_FORMAT_A8R8G8B8     0x99
#define GCM_TEXTURE_FORMAT_ARGB8        GCM_TEXTURE_FORMAT_A8R8G8B8
#define GCM_TEXTURE_DIMS_2D             0x02
#define GCM_TEXTURE_FORMAT_LIN                  0x20   /* linear, non-swizzled */
#define GCM_TEXTURE_UN                  0x00   /* swizzled */

/* Sampler / wrap modes */
#define GCM_TEXTURE_NEAREST             0x01
#define GCM_TEXTURE_LINEAR              0x02
#define GCM_TEXTURE_REPEAT              0x01
#define GCM_TEXTURE_CLAMP_TO_EDGE       0x03
#define GCM_TEXTURE_CONVOLUTION_QUINCUNX 0x00
#define GCM_TEXTURE_MAX_ANISO_1         0x00
#define GCM_TEXTURE_UNSIGNED_REMAP_NORMAL 0x00
#define GCM_TEXTURE_ZFUNC_NEVER         0x00

/* Memory / misc */
#define GCM_LOCATION_CELL               0x01
#define GCM_LOCATION_RSX                0x02
#define GCM_FALSE                       0
#define GCM_TRUE                        1
#define GCM_INVALIDATE_TEXTURE          0x01
#define GCM_CLEAR_R                     0x01
#define GCM_CLEAR_G                     0x02
#define GCM_CLEAR_B                     0x04
#define GCM_CLEAR_A                     0x08
#define GCM_CLEAR_Z                     0x10
#define GCM_CLEAR_S                     0x20

/* 16 hardware label slots; ps3gl uses a few for ring/frame fences. */
#define GCM_LABEL_COUNT                 256

static inline volatile u32 *gcmGetLabelAddress(u8 index)
{
    static volatile u32 labels[GCM_LABEL_COUNT];
    return &labels[index];
}

static inline s32 gcmMapMainMemory(void *ptr, u32 size, u32 *offset)
{
    (void)ptr; (void)size;
    if (offset) *offset = 0x00100000;
    return 0;   /* host memory is "mapped" */
}

#endif /* PS3GL_HOST_GCM_SYS_H */
