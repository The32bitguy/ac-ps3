/* tools/tests/ps3stub-audio/sys/thread.h - FAKE PSL1GHT header, syntax-check only.

   Minimal subset of <sys/thread.h> for the host syntax check of
   src/ps3audio/ps3audio_device.c's cellAudio feeder thread. See
   tools/tests/ps3stub-audio/audio/audio.h for the ground rules. */

#ifndef ACPS3_STUB_SYS_THREAD_H
#define ACPS3_STUB_SYS_THREAD_H

#include <ppu-types.h>

typedef u64 sys_ppu_thread_t;

/* thread attributes */
#define THREAD_JOINABLE     0x00000001
#define THREAD_ATTR_PRIORITY 0x00000002
#define THREAD_ATTR_STACKSIZE 0x00000004

s32 sysThreadCreate(sys_ppu_thread_t *threadId, void (*entry)(void *),
                    void *arg, s32 priority, u64 stacksize, u64 flags, const char *name);
void sysThreadExit(u64 status);
s32 sysThreadJoin(sys_ppu_thread_t threadId, void *retval);
s32 sysThreadYield(void);

#endif /* ACPS3_STUB_SYS_THREAD_H */
