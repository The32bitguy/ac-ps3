/* tools/tests/ps3stub-audio/ppu-types.h - FAKE PSL1GHT header, syntax-check only.

   The same minimal subset as build/ps3stub/ppu-types.h (which the PS3 platform
   layer uses), plus f32/f64: <audio/audio.h> is written in terms of f32, and
   that file is not ours to extend. Keeping this directory self-contained means
   the audio syntax check needs exactly one -I and cannot drift when the
   platform layer's stub changes.

   NOT a substitute for the real SDK header: it proves the local code shape
   (types, field names, call signatures as used), not the ABI. */

#ifndef ACPS3_STUB_AUDIO_PPU_TYPES_H
#define ACPS3_STUB_AUDIO_PPU_TYPES_H

#include <stdint.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
typedef float    f32;
typedef double   f64;

#endif /* ACPS3_STUB_AUDIO_PPU_TYPES_H */
