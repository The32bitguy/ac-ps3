/*
SDL_thread.h - host verification shim (NOT part of the game distribution)

See SDL_timer.h in this directory for why these shims exist.  Only the
semaphore and thread entry points used by src/tools.cpp (AC_USE_SDL_THREADS
branch) are provided; they are implemented over Win32 in host_shim.cpp.
*/

#ifndef ACPS3_SHIM_SDL_THREAD_H
#define ACPS3_SHIM_SDL_THREAD_H

#include "SDL_timer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long SDL_threadID;

struct SDL_sem;
typedef struct SDL_sem SDL_sem;

struct SDL_Thread;
typedef struct SDL_Thread SDL_Thread;

extern SDL_sem *SDL_CreateSemaphore(Uint32 initial_value);
extern void SDL_DestroySemaphore(SDL_sem *sem);
extern int SDL_SemWait(SDL_sem *sem);
extern int SDL_SemTryWait(SDL_sem *sem);
extern int SDL_SemWaitTimeout(SDL_sem *sem, Uint32 ms);
extern Uint32 SDL_SemValue(SDL_sem *sem);
extern int SDL_SemPost(SDL_sem *sem);

typedef int (*SDL_ThreadFunction)(void *data);

extern SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data);
extern void SDL_WaitThread(SDL_Thread *thread, int *status);
extern SDL_threadID SDL_ThreadID(void);

#ifdef __cplusplus
}
#endif

#endif // ACPS3_SHIM_SDL_THREAD_H
