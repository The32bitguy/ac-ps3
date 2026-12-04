/* build/ps3stub/sysutil/sysutil.h - FAKE PSL1GHT header, syntax-check only. */
#ifndef ACPS3_STUB_SYSUTIL_H
#define ACPS3_STUB_SYSUTIL_H
#include <ppu-types.h>
#define SYSUTIL_EVENT_SLOT0 0
#define SYSUTIL_EXIT_GAME   0x0101
typedef void (*sysUtilCallback)(u64 status, u64 param, void *userdata);
int sysUtilRegisterCallback(int slot, sysUtilCallback func, void *userdata);
void sysUtilCheckCallback(void);
#endif
