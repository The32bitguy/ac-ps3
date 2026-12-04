/*
 * build/ps3compat/acps3_platform_force.h -- force-included (-include) into
 * src/ps3platform.cpp by build/Makefile.ps3client only.
 *
 * Why: ps3platform.cpp calls two PSL1GHT entry points whose declarations live
 * in headers it does not include:
 *
 *   sysFsGetFreeSize()  <lv2/sysfs.h>       (free space on a mounted volume)
 *   sys_process_exit()  -> sysProcessExit() (sys/process.h), also -D'd
 *
 * The platform layer is wave-2 task W2-B's file, so this build supplies the
 * missing prototypes from here instead of editing it.  Delete this header and
 * the -D lines in build/config-client.mk once ps3platform.cpp includes
 * <lv2/sysfs.h> itself.
 */

#ifndef ACPS3_COMPAT_PLATFORM_FORCE_H
#define ACPS3_COMPAT_PLATFORM_FORCE_H

#ifndef ACPS3_COMPAT_FORCE_ACTIVE
#define ACPS3_COMPAT_FORCE_ACTIVE 1
#endif

/* PSL1GHT's <pthread.h> declares pthread_mutex_lock & friends *without* an
 * extern "C" wrapper (the __cplusplus block is further down the file), and
 * pthread_mutex_t is itself a pointer typedef.  A C++ translation unit therefore
 * emits a mangled reference (_Z18pthread_mutex_lockPP16pthread_mutex_t_) that
 * libpthread.a -- built as C -- does not export.  Including the header first,
 * inside the linkage block, fixes it for the whole TU: the header guard stops
 * the second (unwrapped) inclusion. */
#ifdef __cplusplus
extern "C" {
#endif
#include <pthread.h>
#ifdef __cplusplus
}
#endif

#include <lv2/sysfs.h>

#endif /* ACPS3_COMPAT_PLATFORM_FORCE_H */
