/* build/ps3stub/sys/systime.h - FAKE PSL1GHT header, syntax-check only. */
#ifndef ACPS3_STUB_SYS_SYSTIME_H
#define ACPS3_STUB_SYS_SYSTIME_H
#include <ppu-types.h>
u64 sysGetTimebaseFrequency(void);
void sysGetCurrentTime(u64 *sec, u64 *nsec);
#endif
