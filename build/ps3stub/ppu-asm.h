/* build/ps3stub/ppu-asm.h - FAKE PSL1GHT header, syntax-check only. */
#ifndef ACPS3_STUB_PPU_ASM_H
#define ACPS3_STUB_PPU_ASM_H
#include <ppu-types.h>
/* mftb on the real SDK */
u64 __gettime(void);
#endif
