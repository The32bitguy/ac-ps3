/* build/ps3stub/ppu-types.h - FAKE PSL1GHT header, syntax-check only.
   Minimal subset of <ppu-types.h> so that src/ps3platform.cpp can be compiled
   (with -fsyntax-only) on the host to catch typos in the PS3-only code paths.
   NOT a substitute for the real SDK header. */
#ifndef ACPS3_STUB_PPU_TYPES_H
#define ACPS3_STUB_PPU_TYPES_H
#include <stdint.h>
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
#endif
