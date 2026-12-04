/*
host_shim.cpp - host verification shim implementation (NOT shipped)

Implements the small SDL2 surface declared by build/shim/SDL_timer.h and
build/shim/SDL_thread.h over the Win32 API, so the dedicated server can be
built and run on a Windows host that has no SDL2 development package.

Every call site is src/tools.cpp's AC_USE_SDL_THREADS branch:
    SDL_GetTicks, SDL_Delay,
    SDL_CreateSemaphore, SDL_DestroySemaphore, SDL_SemWait, SDL_SemTryWait,
    SDL_SemWaitTimeout, SDL_SemValue, SDL_SemPost,
    SDL_CreateThread, SDL_WaitThread, SDL_ThreadID

Semantics match SDL2 for the ways AC uses them (0 on success, -1 on error;
SDL_SemValue returns the current count).
*/

#include <windows.h>
#include <stdlib.h>

#include "SDL_timer.h"
#include "SDL_thread.h"

struct SDL_sem
{
    /* A real counting semaphore: critical section + condition variable + count.
       Do NOT implement this over a Win32 semaphore HANDLE: SDL_SemValue() only
       reads the count, while a HANDLE has no read-only query (the obvious
       "release then wait to sample it" trick lets another blocked waiter steal
       the token and deadlocks -- observed here in mlog() vs logworkerthread()). */
    CRITICAL_SECTION   cs;
    CONDITION_VARIABLE cv;
    Uint32             count;
};

struct SDL_Thread
{
    HANDLE handle;
    DWORD  id;
    int    retval;
};

extern "C" {

Uint32 SDL_GetTicks(void)
{
    return (Uint32)GetTickCount();
}

void SDL_Delay(Uint32 ms)
{
    Sleep((DWORD)ms);
}

SDL_sem *SDL_CreateSemaphore(Uint32 initial_value)
{
    SDL_sem *sem = (SDL_sem *)malloc(sizeof(SDL_sem));
    if(!sem) return NULL;
    InitializeCriticalSection(&sem->cs);
    InitializeConditionVariable(&sem->cv);
    sem->count = initial_value;
    return sem;
}

void SDL_DestroySemaphore(SDL_sem *sem)
{
    if(!sem) return;
    DeleteCriticalSection(&sem->cs);
    free(sem);
}

int SDL_SemWait(SDL_sem *sem)
{
    int res = 0;
    if(!sem) return -1;
    EnterCriticalSection(&sem->cs);
    while(sem->count == 0)
    {
        if(!SleepConditionVariableCS(&sem->cv, &sem->cs, INFINITE))
        {
            res = -1;
            break;
        }
    }
    if(res == 0) sem->count--;
    LeaveCriticalSection(&sem->cs);
    return res;
}

int SDL_SemTryWait(SDL_sem *sem)
{
    int res;
    if(!sem) return -1;
    EnterCriticalSection(&sem->cs);
    if(sem->count > 0)
    {
        sem->count--;
        res = 0;
    }
    else res = 1;   /* SDL_MUTEX_TIMEDOUT */
    LeaveCriticalSection(&sem->cs);
    return res;
}

int SDL_SemWaitTimeout(SDL_sem *sem, Uint32 ms)
{
    DWORD start;
    int res = 0;

    if(!sem) return -1;
    if(ms == 0xFFFFFFFFu) return SDL_SemWait(sem);

    start = GetTickCount();
    EnterCriticalSection(&sem->cs);
    while(sem->count == 0)
    {
        DWORD elapsed = GetTickCount() - start;
        if(elapsed >= (DWORD)ms)
        {
            res = 1;   /* SDL_MUTEX_TIMEDOUT */
            break;
        }
        if(!SleepConditionVariableCS(&sem->cv, &sem->cs, (DWORD)ms - elapsed))
        {
            res = (GetLastError() == ERROR_TIMEOUT) ? 1 : -1;
            break;
        }
    }
    if(res == 0) sem->count--;
    LeaveCriticalSection(&sem->cs);
    return res;
}

Uint32 SDL_SemValue(SDL_sem *sem)
{
    Uint32 value;
    if(!sem) return 0;
    EnterCriticalSection(&sem->cs);
    value = sem->count;
    LeaveCriticalSection(&sem->cs);
    return value;
}

int SDL_SemPost(SDL_sem *sem)
{
    if(!sem) return -1;
    EnterCriticalSection(&sem->cs);
    sem->count++;
    WakeConditionVariable(&sem->cv);
    LeaveCriticalSection(&sem->cs);
    return 0;
}

struct acps3_shim_threadstart
{
    SDL_ThreadFunction fn;
    void              *data;
    SDL_Thread        *thread;
};

static DWORD WINAPI acps3_shim_threadmain(LPVOID param)
{
    acps3_shim_threadstart *start = (acps3_shim_threadstart *)param;
    int ret = start->fn(start->data);
    start->thread->retval = ret;
    free(start);
    return 0;
}

SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *name, void *data)
{
    acps3_shim_threadstart *start;
    SDL_Thread *thread;

    (void)name;
    if(!fn) return NULL;

    thread = (SDL_Thread *)malloc(sizeof(SDL_Thread));
    if(!thread) return NULL;
    thread->handle = NULL;
    thread->id = 0;
    thread->retval = 0;

    start = (acps3_shim_threadstart *)malloc(sizeof(acps3_shim_threadstart));
    if(!start)
    {
        free(thread);
        return NULL;
    }
    start->fn = fn;
    start->data = data;
    start->thread = thread;

    thread->handle = CreateThread(NULL, 0, acps3_shim_threadmain, start, 0, &thread->id);
    if(!thread->handle)
    {
        free(start);
        free(thread);
        return NULL;
    }
    return thread;
}

void SDL_WaitThread(SDL_Thread *thread, int *status)
{
    if(!thread) return;
    WaitForSingleObject(thread->handle, INFINITE);
    if(status) *status = thread->retval;
    CloseHandle(thread->handle);
    free(thread);
}

SDL_threadID SDL_ThreadID(void)
{
    return (SDL_threadID)GetCurrentThreadId();
}

} // extern "C"
