/*
 * host/ppu-types.h -- host (PS3GL_HOST_NULL) stand-in for PSL1GHT's <ppu-types.h>.
 *
 * Only used when ps3gl is compiled with -DPS3GL_HOST_NULL, i.e. on a desktop
 * compiler to test the GL front end without an RSX. On the console the real
 * PSL1GHT header is used and this file is not on the include path.
 *
 * The typedefs are the same width as PSL1GHT's, so every struct that embeds
 * them keeps its console layout.
 */

#ifndef PS3GL_HOST_PPU_TYPES_H
#define PS3GL_HOST_PPU_TYPES_H

#include <stdint.h>
#include <stddef.h>

typedef uint8_t     u8;
typedef uint16_t    u16;
typedef uint32_t    u32;
typedef uint64_t    u64;
typedef int8_t      s8;
typedef int16_t     s16;
typedef int32_t     s32;
typedef int64_t     s64;
typedef float       f32;
typedef double      f64;

typedef u32         sys_addr_t;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

#endif /* PS3GL_HOST_PPU_TYPES_H */
