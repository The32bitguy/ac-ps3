/* build/ps3stub/sysmodule/sysmodule.h - FAKE PSL1GHT header, syntax-check only. */
#ifndef ACPS3_STUB_SYSMODULE_H
#define ACPS3_STUB_SYSMODULE_H
#include <ppu-types.h>
#define SYSMODULE_NET 0x0003
s32 sysModuleLoad(u32 module);
s32 sysModuleUnload(u32 module);
#endif
