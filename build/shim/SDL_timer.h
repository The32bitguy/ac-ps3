/*
SDL_timer.h - host verification shim (NOT part of the game distribution)

The AC dedicated server on Windows goes through platform.h's
AC_USE_SDL_THREADS branch, so src/tools.cpp calls SDL_GetTicks()/SDL_Delay()
instead of clock_gettime()/nanosleep().  This machine has no SDL2 development
package, so build/Makefile.host compiles the server against these two tiny
headers instead of real SDL2.  Only the handful of entry points that
src/tools.cpp actually uses are provided, implemented over Win32 in
build/shim/host_shim.cpp.

This directory is only ever put on the include path by build/Makefile.host.
The PS3 build (build/Makefile.ps3) does not use it at all: on PS3 the server
takes the pthread branch of platform.h.
*/

#ifndef ACPS3_SHIM_SDL_TIMER_H
#define ACPS3_SHIM_SDL_TIMER_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int Uint32;

extern Uint32 SDL_GetTicks(void);
extern void SDL_Delay(Uint32 ms);

#ifdef __cplusplus
}
#endif

#endif // ACPS3_SHIM_SDL_TIMER_H
