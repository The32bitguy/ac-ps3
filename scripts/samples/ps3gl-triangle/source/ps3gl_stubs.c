/* ps3gl_stubs.c -- the three engine symbols ps3gl (vendor/samples/ps3gl-xash)
 * expects the host application to provide. In the real port these live in the
 * engine (Con_Printf -> console, Platform_DoubleTime -> platform layer,
 * PS3_RSX_GetColorBuffer -> vid_ps3.c). Here they are one-liners so a
 * standalone sample can link the identical ps3gl sources.
 */

#include <stdio.h>
#include <stdarg.h>

#include <ppu-types.h>
#include <ppu-asm.h>
#include <sys/systime.h>

/* ps3gl_main.c / ps3gl_vertices.c print through this. */
void Con_Printf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

/* ps3gl's per-frame instrumentation calls this; the real platform layer reads
 * the wall clock. Use the PPU time base: cheap, no syscalls. */
double Platform_DoubleTime(void)
{
    static u64 freq;

    if (!freq)
        freq = sysGetTimebaseFrequency();

    return freq ? (double)__gettime() / (double)freq : 0.0;
}
