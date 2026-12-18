/*
ps3platform.cpp - PS3 (PSL1GHT / CFW-HEN) platform layer for the AC-PS3 port.

See src/ps3platform.h for the design overview.  This file is compiled in three
ways:

  PS3                    the real console build (build/Makefile.ps3, ppu-g++)
  PS3 + ACPS3_SERVER_MAIN  the dedicated-server entry point: server.cpp's own
                         main() is renamed with -Dmain=acps3_server_main at
                         compile time (we do not modify server.cpp) and this file
                         supplies the real main() that initialises the platform
                         first.  Why a wrapper and not a constructor: the
                         sibling PS3 port found that constructor-priority
                         init/exit tricks hung a power-cycle boot, and says a
                         plain call from inside main() is the safe fallback
                         (vendor/samples/xash3d-platform-ps3/sys_ps3.c, the
                         "Exit-chain probe ... REMOVED 2026-07-28" note).
  ACPS3_HOSTCHECK        off-console, ordinary g++: used to unit-test the path
                         resolution / root probing logic on the dev machine.

Nothing here is reachable from the host game build: src/platform.h only
includes ps3platform.h under #ifdef PS3.
*/

#define ACPS3_NO_PATH_WRAP  /* we implement the wrappers themselves */

#include "ps3platform.h"
#ifdef PS3
#include "ps3audio/ps3audio.h"   /* W8-R21: ps3audio_dev_close() in the shutdown path */
#endif

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef PS3

    #include <errno.h>
    #include <unistd.h>
    #include <time.h>
    #include <semaphore.h>
    #include <pthread.h>

    /* PSL1GHT's own headers declare LV2 syscall wrappers as foo() rather than
       foo(void).  That only trips -Wstrict-prototypes in C, so this C++ file
       needs no diagnostic push; the reference ports carry one because their
       sys_ps3.c is C (vendor/samples/xash3d-platform-ps3/sys_ps3.c). */
    #include <ppu-asm.h>
    #include <ppu-types.h>
    #include <sys/systime.h>
    #include <sys/process.h>
    #ifdef ACPS3_HAVE_FS_FREESIZE
    #include <lv2/sysfs.h>      /* sysFsGetFreeSize(), see acps3_free_bytes() */
    #endif
    #include <sysmodule/sysmodule.h>
    #include <sysutil/sysutil.h>
    #include <net/net.h>
    /* acps3_bootlog(): early boot trace on HDD.
       <sys/file.h>, not <lv2/sysfs.h>: the boot log must go through the RAW
       lv2 syscalls (sysLv2FsOpen/Write/Close, syscall 801/803/804) and never
       through the libsysfs wrappers (sysFsOpen/Write/Close).  W8-R18: on
       PS3HEN the libsysfs path is what bounces the image -- PSL1GHT#19,
       "sysFs* crash the ps3 when used, sysLv2Fs* work fine".  <sys/file.h>
       pulls <lv2/sysfs.h> in anyway, so SYS_O_* and sysFSStat are still here. */
    #include <sys/file.h>
    /* acps3_bootlog()'s UDP half: a BSD socket to the dev machine, opened from
       the pre-main constructor.  net/net.h carries the lv2 socket service,
       netinet/in.h the BSD sockaddr shapes (PSL1GHT's sockaddr_in has a
       sin_len byte at offset 0 and htons() is an identity macro -- the stack
       takes host order, sys/net/net.h line 7-8 of arpa/inet.h). */
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>

    #ifdef ACPS3_HAVE_DEBUGNET
        #include <debugnet.h>
    #endif

    /* The AC server runs map/SEF/config worker threads and its snapshots are
       built on a deep call chain; the default PSL1GHT stack is too small.
       Same value the reference ports use
       (vendor/samples/xash3d-platform-ps3/sys_ps3.c, halo-ps3-port/ps3_main.c):
       priority 1001, 1 MB. */
    SYS_PROCESS_PARAM(1001, 0x100000)

#elif defined(_WIN32)

    #include <windows.h>
    #include <direct.h>   /* _mkdir, host-check build only */

#else

    #include <unistd.h>
    #include <time.h>

#endif

/* ------------------------------------------------------------------------- */
/* state                                                                      */
/* ------------------------------------------------------------------------- */

static volatile int acps3_ready = 0;
/* W8-R21: exported (C linkage) so the platform threads -- the cellAudio feeder
 * and the hardware watchdog in ps3video.c -- can see teardown and stop before
 * the log files and the RSX resources go away. */
extern "C" volatile int acps3_shutting_down = 0;
extern "C" int acps3_trace = 0;   /* W8-R21: ACPS3-TR traces off unless enabled */
static volatile int acps3_exit_req = 0;
static int acps3_net_state = 0;          /* 0 = not tried, 1 = up, <0 = error */
static int acps3_log_ok = 0;
static int acps3_diag_ok = 0;
static int acps3_overflow_warned = 0;

/* Root with a trailing slash, so resolving is a plain concatenation. */
static char acps3_root_dir[ACPS3_MAXPATH] = ACPS3_DEFAULT_ROOT "/";

/* ------------------------------------------------------------------------- */
/* small helpers                                                              */
/* ------------------------------------------------------------------------- */

static void acps3_copy_string(char *dst, const char *src, int dstsize)
{
    int i = 0;
    if(!dst || dstsize <= 0) return;
    if(src) for(; src[i] && i < dstsize - 1; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static int acps3_ends_with_slash(const char *s)
{
    int len = (int)strlen(s);
    return len > 0 && (s[len - 1] == '/' || s[len - 1] == '\\');
}

/* '/' on the console, whatever the engine's PATHDIV happened to be. */
static char acps3_div(void)
{
    return '/';
}

/* ------------------------------------------------------------------------- */
/* filesystem                                                                 */
/* ------------------------------------------------------------------------- */

const char *acps3_root(void)
{
    return acps3_root_dir;
}

const char *acps3_set_root(const char *root)
{
    char tmp[ACPS3_MAXPATH];

    if(!root || !root[0]) return acps3_root_dir;

    acps3_copy_string(tmp, root, sizeof(tmp));
    if(!acps3_ends_with_slash(tmp))
    {
        int len = (int)strlen(tmp);
        if(len < (int)sizeof(tmp) - 2)
        {
            tmp[len] = acps3_div();
            tmp[len + 1] = '\0';
        }
    }
    acps3_copy_string(acps3_root_dir, tmp, sizeof(acps3_root_dir));
    return acps3_root_dir;
}

bool acps3_is_absolute_path(const char *path)
{
    if(!path || !path[0]) return true;             /* nothing to prepend */
    if(path[0] == '/' || path[0] == '\\') return true;
    if(strstr(path, "://")) return true;           /* zip://, http:// ... */
    return false;
}

char *acps3_resolve_path(const char *path, char *out, int outsize)
{
    const char *root;
    int rootlen, pathlen, i;

    if(!out || outsize <= 0) return out;
    out[0] = '\0';
    if(!path) return out;

    if(acps3_is_absolute_path(path))
    {
        acps3_copy_string(out, path, outsize);
        return out;
    }

    /* the engine habitually writes "./packages/..." */
    while(path[0] == '.' && (path[1] == '/' || path[1] == '\\')) path += 2;
    while(path[0] == '/' || path[0] == '\\') path++;

    root = acps3_root();
    rootlen = (int)strlen(root);
    pathlen = (int)strlen(path);

    if(rootlen + pathlen >= outsize - 1)
    {
        if(!acps3_overflow_warned)
        {
            acps3_overflow_warned = 1;
            acps3_log("ACPS3: path too long for ACPS3_MAXPATH (%d), truncating: %s%s",
                outsize - 1, root, path);
        }
        /* keep the *tail* of the path: the file name matters more than the
           directory prefix when a caller hands us something absurd */
        if(outsize > 16)
        {
            acps3_copy_string(out, root, outsize);
            i = (int)strlen(out);
            acps3_copy_string(out + i, path, outsize - i);
        }
        else acps3_copy_string(out, root, outsize);
        return out;
    }

    acps3_copy_string(out, root, outsize);
    for(i = rootlen; path[0] && i < outsize - 1; path++, i++)
        out[i] = (path[0] == '\\') ? acps3_div() : path[0];
    out[i] = '\0';
    return out;
}

/*
File-system thread safety.
src/server.cpp runs readmapsthread, readserverconfigsthread and
demoworkerthread while the main thread is already serving, so these wrappers are
entered from four threads at once.  newlib's stdio is not safe against
concurrent *table* updates on PSL1GHT (vendor/samples/halo-ps3-port/ps3_host.c
says so and moved to the lv2 sysFs* calls entirely), and a FILE is handed to the
engine from inside the wrapper, so one mutex around the wrapper body is the
cheapest thing that removes the hazard for the allocation/path-resolution state.

What this does NOT cover, and docs/server-port.md says so: the engine's later
read/write calls on a stdio FILE.  newlib gives each FILE its own lock, so
concurrent I/O on *different* files is fine; the same FILE from two threads is
not, and never was in upstream AC either.
*/
#ifdef PS3
static pthread_mutex_t acps3_fs_mutex = PTHREAD_MUTEX_INITIALIZER;
    #define ACPS3_FS_LOCK()   pthread_mutex_lock(&acps3_fs_mutex)
    #define ACPS3_FS_UNLOCK() pthread_mutex_unlock(&acps3_fs_mutex)
#else
    #define ACPS3_FS_LOCK()   ((void)0)
    #define ACPS3_FS_UNLOCK() ((void)0)
#endif

FILE *acps3_fopen(const char *path, const char *mode)
{
    char resolved[ACPS3_MAXPATH];
    FILE *fp;
    ACPS3_FS_LOCK();
    fp = fopen(acps3_resolve_path(path, resolved, sizeof(resolved)), mode);
    ACPS3_FS_UNLOCK();
    return fp;
}

DIR *acps3_opendir(const char *path)
{
    char resolved[ACPS3_MAXPATH];
    DIR *d;
    ACPS3_FS_LOCK();
    d = opendir(acps3_resolve_path(path, resolved, sizeof(resolved)));
    ACPS3_FS_UNLOCK();
    return d;
}

#ifndef ACPS3_SYNTAX_ONLY
/*
The two wrappers below are the only POSIX signatures in this file that the
Windows host toolchain does not have (mingw's mkdir takes one argument, and
there is no lstat at all).  ACPS3_SYNTAX_ONLY exists so that the off-console
syntax check of the *PS3* code paths (build/Makefile.host: ps3syntax) can skip
them; they are compiled for real in every PS3 build and in the host-check build.
*/
int acps3_mkdir(const char *path, int mode)
{
    char resolved[ACPS3_MAXPATH];
#if defined(_WIN32) && !defined(PS3)
    /* Windows has no mode argument (and no lstat at all); the PS3 side is plain
       POSIX.  Only the host-check build takes this branch. */
    (void)mode;
    return _mkdir(acps3_resolve_path(path, resolved, sizeof(resolved)));
#else
    int result;
    ACPS3_FS_LOCK();
    result = mkdir(acps3_resolve_path(path, resolved, sizeof(resolved)), mode);
    ACPS3_FS_UNLOCK();
    return result;
#endif
}

int acps3_rename(const char *from, const char *to)
{
    char resolved_from[ACPS3_MAXPATH], resolved_to[ACPS3_MAXPATH];
    int result;
    ACPS3_FS_LOCK();
    result = rename(acps3_resolve_path(from, resolved_from, sizeof(resolved_from)),
                    acps3_resolve_path(to, resolved_to, sizeof(resolved_to)));
    ACPS3_FS_UNLOCK();
    return result;
}

int acps3_stat(const char *path, struct stat *st)
{
    char resolved[ACPS3_MAXPATH];
    int result;
    ACPS3_FS_LOCK();
    result = stat(acps3_resolve_path(path, resolved, sizeof(resolved)), st);
    ACPS3_FS_UNLOCK();
    return result;
}

int acps3_lstat(const char *path, struct stat *st)
{
    char resolved[ACPS3_MAXPATH];
    int result;
#if defined(PS3) || defined(_WIN32)
    /* no lstat() on the host and none in newlib on PSL1GHT either; for the
       engine's purpose (does this path exist, is it a directory) stat() is the
       same thing, and the console's file system has no symlinks to follow */
    ACPS3_FS_LOCK();
    result = stat(acps3_resolve_path(path, resolved, sizeof(resolved)), st);
    ACPS3_FS_UNLOCK();
    return result;
#else
    ACPS3_FS_LOCK();
    result = lstat(acps3_resolve_path(path, resolved, sizeof(resolved)), st);
    ACPS3_FS_UNLOCK();
    return result;
#endif
}
#endif // ACPS3_SYNTAX_ONLY

int acps3_access(const char *path, int mode)
{
    char resolved[ACPS3_MAXPATH];
    int result;
    ACPS3_FS_LOCK();
    result = access(acps3_resolve_path(path, resolved, sizeof(resolved)), mode);
    ACPS3_FS_UNLOCK();
    return result;
}

int acps3_remove(const char *path)
{
    char resolved[ACPS3_MAXPATH];
    int result;
    ACPS3_FS_LOCK();
    result = remove(acps3_resolve_path(path, resolved, sizeof(resolved)));
    ACPS3_FS_UNLOCK();
    return result;
}

bool acps3_file_exists(const char *path)
{
    struct stat st;
    if(acps3_stat(path, &st) != 0) return false;
    return S_ISREG(st.st_mode) != 0;
}

/*
Free space check for src/stream.cpp.  AC refuses to open a file for writing on
a full disk (filestream::open in src/stream.cpp: "MINFSSIZE" = 50 MB) and does
it with fstatvfs(), which newlib on PSL1GHT does not have.  The lv2 call behind
statvfs is sysFsGetFreeSize(), and it takes a *directory* path, so the directory
part of the path is what is asked about.  Returns bytes available, or -1 when it
cannot be determined (then the caller lets the open through: a full disk still
fails on the write, and refusing to log would be worse than a failed log).
*/
#if defined(PS3) && defined(ACPS3_HAVE_FS_FREESIZE) && !defined(ACPS3_SYNTAX_ONLY)
long long acps3_free_bytes(const char *path)
{
    char resolved[ACPS3_MAXPATH], directory[ACPS3_MAXPATH];
    u32 blockSize = 0;
    u64 freeBlocks = 0;
    int len;

    acps3_resolve_path(path, resolved, sizeof(resolved));

    /* strip the file name: sysFsGetFreeSize() answers for a directory */
    acps3_copy_string(directory, resolved, sizeof(directory));
    len = (int)strlen(directory);
    while(len > 1 && directory[len - 1] == '/') directory[--len] = '\0';
    while(len > 1 && directory[len - 1] != '/') directory[--len] = '\0';
    if(len > 1) directory[len - 1] = '\0';        /* drop the trailing '/' */
    if(directory[0] == '\0') acps3_copy_string(directory, "/", sizeof(directory));

    if(sysFsGetFreeSize(directory, &blockSize, &freeBlocks) != 0) return -1;
    return (long long)blockSize * (long long)freeBlocks;
}
#else
/*
No free-space number on this build.  PSL1GHT's <lv2/sysfs.h> *declares*
sysFsGetFreeSize(), but no library in the installed SDK implements it (checked:
none of the ppu/lib archives defines or references it -- scripts/enet-ps3-compat/
check-headers.sh prints the same list), and guessing the lv2 syscall number is
not acceptable for a call that can take the whole process down.  So this returns
-1 ("unknown") and src/stream.cpp lets the write through; a full disk still
fails on the write.  Build with -DACPS3_HAVE_FS_FREESIZE once an SDK ships the
function.
*/
long long acps3_free_bytes(const char *path)
{
    (void)path;
    return -1;
}
#endif

/* Directory probe used by the root search: never logs, never recurses. */
static bool acps3_directory_exists(const char *directory)
{
    DIR *d = opendir(directory);
    if(!d) return false;
    closedir(d);
    return true;
}

/* True if <root>/marker is a directory (boot-log diagnostics). */
static bool acps3_root_marker_exists(const char *marker)
{
    char tmp[ACPS3_MAXPATH];
    acps3_copy_string(tmp, acps3_root(), sizeof(tmp));
    acps3_copy_string(tmp + strlen(tmp), marker, sizeof(tmp) - strlen(tmp));
    return acps3_directory_exists(tmp);
}

/*
Root search.  Same shape as the halo-ps3-port data-root probe
(vendor/samples/halo-ps3-port/src/ps3_system.c: try the HDD path, then the USB
ones, decide by looking for a marker folder): here the candidates are the
documented install directory and PSL1GHT's /app_home (the running
application's own directory), and the markers are AC's config/ and packages/
folders, which any AssaultCube 1.3.0.2 installation has.

Order matters: the HDD install directory wins over a copy shipped next to the
.self, because that is where docs/packaging.md tells users to put the official
media.
*/
static const char *acps3_probe_root(void)
{
    static const char *const candidates[ACPS3_ROOT_CANDIDATES] =
    {
        ACPS3_DEFAULT_ROOT,
        "/app_home"
    };
    char probe[ACPS3_MAXPATH];
    int i;

    for(i = 0; i < ACPS3_ROOT_CANDIDATES; i++)
    {
        /* both markers, because a half-copied install (media only, no config/)
           must not win over a complete one */
        acps3_copy_string(probe, candidates[i], sizeof(probe));
        if(!acps3_ends_with_slash(probe))
        {
            int len = (int)strlen(probe);
            probe[len] = '/';
            probe[len + 1] = '\0';
        }
        {
            char tmp[ACPS3_MAXPATH];
            acps3_copy_string(tmp, probe, sizeof(tmp));
            acps3_copy_string(tmp + strlen(tmp), ACPS3_ROOT_MARKER_1, sizeof(tmp) - strlen(tmp));
            if(!acps3_directory_exists(tmp)) continue;

            acps3_copy_string(tmp, probe, sizeof(tmp));
            acps3_copy_string(tmp + strlen(tmp), ACPS3_ROOT_MARKER_2, sizeof(tmp) - strlen(tmp));
            if(!acps3_directory_exists(tmp)) continue;
        }
        acps3_copy_string(acps3_root_dir, probe, sizeof(acps3_root_dir));
        return acps3_root_dir;
    }

    acps3_copy_string(acps3_root_dir, ACPS3_DEFAULT_ROOT "/", sizeof(acps3_root_dir));
    return acps3_root_dir;
}

/* ------------------------------------------------------------------------- */
/* timing                                                                     */
/* ------------------------------------------------------------------------- */

unsigned long long acps3_microseconds(void)
{
#ifdef PS3
    /* One mftb on the hot path, the frequency queried once: 79.8 MHz on retail
       hardware, but read it rather than hardcode it
       (vendor/samples/ps3gl-xash/ps3gl_main.c: ps3gl_ticks / ps3gl_ticks_to_sec,
       and halo-ps3-port/ps3_host.c: ps3_host_microseconds). */
    static unsigned long long frequency = 0;
    unsigned long long ticks;

    if(!frequency) frequency = sysGetTimebaseFrequency();
    ticks = __gettime();
    if(!frequency) return 0;
    return ticks / frequency * 1000000ULL + ticks % frequency * 1000000ULL / frequency;
#elif defined(_WIN32)
    {
        static LARGE_INTEGER frequency;
        static int have_frequency = 0;
        LARGE_INTEGER counter;

        if(!have_frequency)
        {
            QueryPerformanceFrequency(&frequency);
            have_frequency = 1;
        }
        QueryPerformanceCounter(&counter);
        if(!frequency.QuadPart) return 0;
        return (unsigned long long)(counter.QuadPart * 1000000ULL / frequency.QuadPart);
    }
#else
    {
        struct timespec ts;
        if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
        return (unsigned long long)ts.tv_sec * 1000000ULL + (unsigned long long)ts.tv_nsec / 1000ULL;
    }
#endif
}

unsigned int acps3_millis(void)
{
    static unsigned long long base = (unsigned long long)-1;
    unsigned long long now = acps3_microseconds();

    if(base == (unsigned long long)-1) base = now;
    return (unsigned int)((now - base) / 1000ULL);
}

void acps3_sleep(int ms)
{
    if(ms <= 0) return;
#ifdef PS3
    /* usleep() is the sleep every reference PS3 port uses
       (vendor/samples/xash3d-platform-ps3/vid_ps3.c, ps3gl-xash/ps3gl_main.c). */
    usleep((useconds_t)ms * 1000);
#elif defined(_WIN32)
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* ------------------------------------------------------------------------- */
/* logging                                                                    */
/* ------------------------------------------------------------------------- */

void acps3_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

void acps3_diag_log(const char *fmt, ...)
{
    va_list ap;

    if(!acps3_diag_ok) return;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
    fflush(stdout);
}

#ifdef PS3
/* Defined next to acps3_bootlog() below; declared here because
   acps3_log_init() reports whether the UDP boot sink came up. */
static int acps3_bootlog_net_ready(void);
#endif

void acps3_log_init(bool debugnet)
{
    acps3_log_ok = 1;
    acps3_diag_ok = debugnet ? 1 : 0;

    /* stdout is the only channel that always exists.  fflush() after every
       line is not a nicety: if the process dies in lv2 there is no buffer
       flush at exit, and a buffered boot log is a blank boot log. */
    setvbuf(stdout, NULL, _IOLBF, 0);

#ifdef PS3
    #ifdef ACPS3_HAVE_DEBUGNET
        if(debugnet)
        {
            int ret = debugnet_init(ACPS3_DEBUGNET_IP, ACPS3_DEBUGNET_PORT, NULL);
            acps3_log("ACPS3: debugnet_init(%s:%d) = %d", ACPS3_DEBUGNET_IP, ACPS3_DEBUGNET_PORT, ret);
            if(ret < 0) acps3_diag_ok = 0;
        }
    #else
        /* debugnet is an optional ps3libraries component; the boot log's own UDP
           half is the channel that is always compiled in (acps3_bootlog below,
           default ACPS3_UDPLOG_IP:ACPS3_UDPLOG_PORT).  It is brought up by the
           pre-main constructor, i.e. before this function runs, so this is only
           a status line -- acps3_diag_log() keeps writing to stdout either way. */
        (void)debugnet;
        if(debugnet)
            acps3_log("ACPS3: boot-log UDP sink %s",
                      acps3_bootlog_net_ready()
                          ? "up -- on the PC: nc -ul 18194"
                          : "not available (no socket; file log only)");
    #endif
#else
    (void)debugnet;
#endif
}

void acps3_log_shutdown(void)
{
    /* The boot-log UDP socket is deliberately NOT closed: it stays usable for
       the last lines a dying boot writes (fatal(), platform_shutdown), and the
       process exit releases it anyway. */
    fflush(stdout);
    acps3_log_ok = 0;
    acps3_diag_ok = 0;
}

/* ------------------------------------------------------------------------- */
/* fatal / exit                                                               */
/* ------------------------------------------------------------------------- */

void acps3_fatal(const char *msg)
{
    acps3_log("ACPS3: FATAL: %s", msg ? msg : "(null)");
#ifdef PS3
    /* Before the shutdown below tears the log down, and before lv2 kills the
       process: on a console the only record of why a boot soft-launched back to
       the XMB is this line (src/main.cpp's fatal() does the same for the
       engine's own failure path). */
    {
        char line[256];
        snprintf(line, sizeof(line), "ACPS3-BOOT: acps3_fatal(): %s\n",
                 msg ? msg : "(null)");
        acps3_bootlog(line);
    }
#endif
    acps3_log_shutdown();
    acps3_platform_shutdown();
#ifdef PS3
    sysProcessExit(EXIT_FAILURE);   /* lv2/process.h, noreturn */
#else
    exit(EXIT_FAILURE);
#endif
}

/* r103: relaunch this EBOOT (the video menu's resolution takes effect at start-up).  Same
   shutdown as acps3_exit(), then lv2's exit-and-spawn; returns only if the spawn failed. */
int acps3_restart_req = 0;
void acps3_restart_self(void)
{
    char path[ACPS3_MAXPATH + 16];
    snprintf(path, sizeof(path), "%sEBOOT.BIN", acps3_root());
    acps3_bootlogf("ACPS3-BOOT: restart requested -> %s\n", path);
#ifdef PS3
    acps3_log_shutdown();
    acps3_platform_shutdown();
    sysProcessExitSpawn2(path, NULL, NULL, NULL, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_1M);
    sysProcessExit(EXIT_SUCCESS);   /* spawn failed: still leave cleanly */
#endif
}

void acps3_exit(int code)
{
    acps3_log("ACPS3: exiting with code %d", code);
#ifdef PS3
    acps3_bootlogf("ACPS3-BOOT: acps3_exit(%d)\n", code);
#endif
    acps3_log_shutdown();
    acps3_platform_shutdown();
#ifdef PS3
    sysProcessExit(code == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
#else
    exit(code);
#endif
}

/* ------------------------------------------------------------------------- */
/* sysutil / XMB                                                              */
/* ------------------------------------------------------------------------- */

#ifdef PS3
/*
XMB "quit game" arrives as SYSUTIL_EXIT_GAME in the sysutil callback.  The
reference port only latches a flag there and does the real quit at normal frame
depth -- calling into shutdown from inside the callback hangs lv2 waiting for
the event to drain (vendor/samples/xash3d-platform-ps3/sys_ps3.c,
PS3_SysutilCallback / PS3_CheckExitRequested).
*/
static void acps3_sysutil_callback(u64 status, u64 param, void *userdata)
{
    (void)param;
    (void)userdata;
    if(status == SYSUTIL_EXIT_GAME)
    {
        acps3_exit_req = 1;
        acps3_bootlog("ACPS3-BOOT: XMB exit-game request\n");
    }
}
#endif

void acps3_check_exit_requested(void)
{
#ifdef PS3
    sysUtilCheckCallback();
    if(acps3_exit_req)
    {
        acps3_exit_req = 0;
        acps3_exit(0);
    }
#endif
}

bool acps3_exit_was_requested(void)
{
    return acps3_exit_req != 0;
}

/* ------------------------------------------------------------------------- */
/* networking                                                                 */
/* ------------------------------------------------------------------------- */

int acps3_net_init(void)
{
    if(acps3_net_state == 1)
    {
        /* The boot log's UDP half brings the stack up first (it needs a socket
           from the pre-main constructor, see acps3_bootlog), and it records
           the two steps it took in the boot log.  Say so once here as well, so
           a TTY-only RPCS3 run still shows a NET line. */
        static int said = 0;
        if(!said)
        {
            said = 1;
            acps3_log("ACPS3: NET stack already up (sysModuleLoad(SYSMODULE_NET) "
                      "+ netInitialize() done by the boot logger)");
        }
        return 0;
    }
    if(acps3_net_state < 0) return acps3_net_state;

#ifdef PS3
    {
        /*
        Order is not optional: the NET system module must be loaded before
        netInitialize(), and both before any socket() -- confirmed by both
        reference ports (vendor/samples/xash3d-platform-ps3/sys_ps3.c:
        PS3_Init; halo-ps3-port/src/ps3_system.c: "the net module must load
        before netInitialize (ioQuake3-PS3, xashPS3)").
        */
        s32 ret = sysModuleLoad(SYSMODULE_NET);
        int net_ret;

        acps3_log("ACPS3: sysModuleLoad(SYSMODULE_NET) = 0x%08x", (unsigned int)ret);

        net_ret = netInitialize();
        acps3_log("ACPS3: netInitialize() = %d", net_ret);
        if(net_ret != 0)
        {
            acps3_net_state = net_ret ? -net_ret : -1;
            return acps3_net_state;
        }
    }
#endif

    acps3_net_state = 1;
    return 0;
}

void acps3_net_shutdown(void)
{
    /* netDeinitialize() is deliberately NOT called: the reference port found it
       freezes shutdown on hardware and replaced it with "+impl" later or
       nothing at all (vendor/samples/xash3d-platform-ps3/sys_ps3.c,
       PS3_Shutdown).  A dedicated server exits through sys_process_exit, which
       releases the module anyway. */
    acps3_net_state = 0;
}

/* ------------------------------------------------------------------------- */
/* init / teardown                                                            */
/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* boot trace (PS3)                                                          */
/* ------------------------------------------------------------------------- */
#ifdef PS3
/*
Where a hardware boot report comes from.

The console has no tty: PSL1GHT stdout only reaches RPCS3's TTY.log, so on a
real console a boot that dies -- or that a loader refuses before a single
instruction of ours runs -- leaves nothing at all.  That is exactly the report
this wave started from ("no /dev_hdd0/acps3-boot.log at all"), so the trace has
three independent channels.  The first line is *stamped* by a pre-main
constructor (before main(), before SDL, before the RSX) but is *written* from
main() -- see "W8-R15: the pre-main deferral" below, and do not move it back:

  1. /dev_hdd0/acps3-boot.log        the documented path (webMAN/multiMan file
                                     manager, FTP, or `cat` over the shell)
  2. /dev_hdd0/tmp/acps3-boot.log    a second copy, because /dev_hdd0's root is
                                     not writable on every CFW/HEN install while
                                     /dev_hdd0/tmp is
  3. UDP to ACPS3_UDPLOG_IP:ACPS3_UDPLOG_PORT (default 192.168.0.21:18194)
                                     one datagram per line, readable LIVE on
                                     the PC with `nc -ul 18194`.  This is the
                                     only channel that survives a hard freeze
                                     (whole-console lock-up), and the only one
                                     that can show the constructor line when the
                                     loader refuses the SELF afterwards.

Both file writes are best-effort: a failure latches that path off and never
touches the game (a missing log must not cost a boot).  The UDP half is a
one-shot: SYSMODULE_NET + netInitialize() + netSocket(AF_INET, SOCK_DGRAM) +
SO_NBIO + SO_BROADCAST, with sin_len set (lv2 fails a destination whose
sin_len is 0, docs/server-port.md section 4) and a host-order port/address
because PSL1GHT's htons()/htonl() are identity macros (arpa/inet.h).  Any
failure permanently disables just the UDP channel.

W8-R15: the pre-main deferral (the boot fix)
--------------------------------------------
What used to be wrong.  Until this round the constructor below called
acps3_bootlog(), and that reaches the HDD (sysLv2FsOpen/sysLv2FsWrite;
sysFsOpen/sysFsWrite until W8-R18 swapped them for the raw lv2 syscalls -- see
the include comment near the top of this file)
and the network (sysModuleLoad(SYSMODULE_NET) + netInitialize() + netSocket)
*before* the C runtime has run: before sbrk_init (no heap), before
init_metalock (no libc locks), before every engine constructor.  On this
console an image whose first code touches those services never reaches main():
the XMB refuses it and the loader bounces back, which is also why no boot log
was ever written -- the log itself was what killed the boot.  Measured in
W8-R13/R14: the same spin payload HANGS (i.e. executes) with no such
constructor and BOUNCES the moment this constructor is added, while every
build flag is provably inert (r14: eight rungs, one ELF, byte for byte).

What happens now.  The constructor does one plain store and nothing else -- no
syscall, no libc call, no allocation, no socket, no file.  It only records
"our first code ran".  main() writes the two lines that used to be written
pre-main: acps3_bootlog_flush() is the first statement of
acps3_platform_init(), which src/main.cpp calls as its very first statement.
The UDP socket is opened from main() for the same reason -- the flush calls
acps3_udplog_open() explicitly (it is still lazy for every later line).

Nothing about the log's content changes: still the same three file paths, and
still one datagram per line to ACPS3_UDPLOG_IP:ACPS3_UDPLOG_PORT.  What
changes is WHEN the first byte is written: after the runtime is up, never
before it.
*/
/* Three candidate files, tried independently on every write until one of them
   latches.  Why three: the HDD *root* is not writable for an application on a
   real PS3, and RPCS3 reproduces that exactly --

       sys_fs: 'cellFsOpen' failed with 0x80010029 : CELL_EACCES,
               "/dev_hdd0/acps3-boot.log"

   -- which is the whole reason the previous build could die with **no log at
   all** while our code had in fact run (measured, rpcs3-runs/w8f2-boot).  The
   writable places are /dev_hdd0/tmp (2) and the application's own directory
   (3, ACPS3_DEFAULT_ROOT == /dev_hdd0/game/<TITLEID>/USRDIR on the client),
   and (3) is also the one the user browses in webMAN/multiMan's file manager. */
#define ACPS3_BOOTLOG_PATH_1 "/dev_hdd0/acps3-boot.log"
#define ACPS3_BOOTLOG_PATH_2 "/dev_hdd0/tmp/acps3-boot.log"
#define ACPS3_BOOTLOG_PATH_3_SUFFIX "acps3-boot.log"
#define ACPS3_BOOTLOG_COUNT 3

/* The PC that runs `nc -ul 18194`.  Override with
   -DACPS3_UDPLOG_IP=\"10.0.0.5\" (or -DACPS3_UDPLOG_IP=\"0\" to switch the UDP
   half off entirely).  Same variable name the server build documents
   (build/Makefile.ps3), defaulted here so a client build needs no flags. */
#ifndef ACPS3_UDPLOG_IP
#define ACPS3_UDPLOG_IP "192.168.0.21"
#endif
#ifndef ACPS3_UDPLOG_PORT
#define ACPS3_UDPLOG_PORT 18194
#endif

/* W8-R24: the UDP sink is OFF by default.
 *
 * It has never delivered a datagram on this console.  Every line of a session
 * shows up in all three files and none in `nc -ul 18194`, with the socket
 * reported up and netSendTo() not failing -- and the file paths are what we
 * actually read, every round, by pulling them over FTP.  Keeping a
 * SYSMODULE_NET load + netInitialize() + a socket in the boot path buys
 * nothing and costs boot time and one more lv2 service in the way of the very
 * first code the console runs (that combination is what bounced the image in
 * W8-R14).
 *
 * The code is kept, not deleted: -DACPS3_UDPLOG_ENABLE=1 brings it back, and
 * then ACPS3_UDPLOG_IP/PORT choose the destination as before. */
#ifndef ACPS3_UDPLOG_ENABLE
#define ACPS3_UDPLOG_ENABLE 0
#endif

/* -1 = not opened yet, >= 0 = live fd, -2 = latched off for this boot (so an
   unwritable path costs exactly one failed sysLv2FsOpen, not one per line). */
#define ACPS3_BOOTLOG_DEAD (-2)
static s32 acps3_bootlog_fd[ACPS3_BOOTLOG_COUNT] = { -1, -1, -1 };

/* 0 = not tried yet, 1 = socket up, -1 = disabled for good. */
static int acps3_udplog_state = 0;
static int acps3_udplog_sock  = -1;
static struct sockaddr_in acps3_udplog_addr;

/* "192.168.0.21" -> 0xc0a80015, in HOST order (see above: the lv2 stack takes
   host order).  0 for anything malformed, which disables UDP. */
static unsigned acps3_udplog_parse_ip(const char *s)
{
    unsigned a = 0, b = 0, c = 0, d = 0;

    if(!s || !*s) return 0;
    if(sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return 0;
    if(a > 255u || b > 255u || c > 255u || d > 255u) return 0;
    return (a << 24) | (b << 16) | (c << 8) | d;
}

static int acps3_udplog_open(void)
{
    unsigned ip;
    s32 rc;
    int s, on = 1;

    if(acps3_udplog_state) return acps3_udplog_state > 0 ? 1 : 0;
    acps3_udplog_state = -1;   /* one shot, whatever happens next */

    ip = acps3_udplog_parse_ip(ACPS3_UDPLOG_IP);
    if(!ip) return 0;          /* "0" / "0.0.0.0": UDP channel off */

    /* The NET module must be loaded before netInitialize(), and both before any
       socket (acps3_net_init() does the same three steps for the engine, in the
       same order).  W8-R15: this now runs from main() -- either from
       acps3_bootlog_flush() or from the first acps3_bootlog() after it -- never
       from the pre-main constructor, so the engine still finds the stack ready:
       acps3_net_state = 1 makes acps3_net_init() return immediately and
       enet_initialize() then opens its sockets on a live stack. */
    rc = sysModuleLoad(SYSMODULE_NET);
    if(rc != 0 && rc != (s32)SYSMODULE_ERR_DUPLICATE) return 0;
    if(acps3_net_state != 1)
    {
        if(netInitialize() != 0) return 0;
        acps3_net_state = 1;
    }

    s = netSocket(AF_INET, SOCK_DGRAM, 0);
    if(s < 0) return 0;

    /* Non-blocking: a full socket buffer must never stall the boot.
       SO_BROADCAST costs nothing on a unicast destination and is what makes the
       255.255.255.255 default work. */
    netSetSockOpt(s, SOL_SOCKET, SO_NBIO, &on, (socklen_t)sizeof(on));
    netSetSockOpt(s, SOL_SOCKET, SO_BROADCAST, &on, (socklen_t)sizeof(on));

    memset(&acps3_udplog_addr, 0, sizeof(acps3_udplog_addr));
    acps3_udplog_addr.sin_len    = (u8)sizeof(acps3_udplog_addr);
    acps3_udplog_addr.sin_family = AF_INET;
    acps3_udplog_addr.sin_port   = (in_port_t)ACPS3_UDPLOG_PORT;
    acps3_udplog_addr.sin_addr.s_addr = (in_addr_t)ip;

    acps3_udplog_sock  = s;
    acps3_udplog_state = 1;
    return 1;
}

static int acps3_bootlog_net_ready(void)
{
    return acps3_udplog_state > 0 ? 1 : 0;
}

/* Path (3) is built from the install root, so it follows ACPS3_DEFAULT_ROOT
   (/dev_hdd0/game/ACPS30001/USRDIR/ for the client) and, after
   acps3_platform_init() has probed, whatever root was actually found. */
static void acps3_bootlog_path(int which, char *out, size_t outlen)
{
    if(which == 0)
        snprintf(out, outlen, "%s", ACPS3_BOOTLOG_PATH_1);
    else if(which == 1)
        snprintf(out, outlen, "%s", ACPS3_BOOTLOG_PATH_2);
    else
        snprintf(out, outlen, "%s%s", acps3_root(), ACPS3_BOOTLOG_PATH_3_SUFFIX);
}

static void acps3_bootlog_file(int which, const char *msg, size_t len)
{
    char path[ACPS3_MAXPATH + 32];
    u64 written = 0;
    s32 rc;

    if(acps3_bootlog_fd[which] == ACPS3_BOOTLOG_DEAD)
        return;
    if(acps3_bootlog_fd[which] < 0)
    {
        acps3_bootlog_path(which, path, sizeof(path));
        /* sysLv2FsOpen(), not sysFsOpen(): the lv2 syscall wrapper
           (src/ps3platform.cpp includes <sys/file.h> for exactly this reason).
           Signature is the syscall's, so it is one argument longer than
           libsysfs's: (path, oflags, &fd, mode, arg, argsize).  mode is unused
           for a plain open and the (arg, argsize) pair is the "open
           parameters" blob, which we do not have: both are 0, exactly as the
           sysFsOpen(..., NULL, 0) call it replaces.  SYS_O_* flag values are
           the CELL_FS_O_* values (0400 O_CREAT, 01000 O_TRUNC, 02000 O_APPEND,
           see lv2/sysfs.h), which the syscall takes unchanged. */
        rc = sysLv2FsOpen(path,
                          SYS_O_WRONLY | SYS_O_CREAT | SYS_O_APPEND,
                          &acps3_bootlog_fd[which], 0, NULL, 0);
        if(rc != 0 || acps3_bootlog_fd[which] < 0)
        {
            acps3_bootlog_fd[which] = ACPS3_BOOTLOG_DEAD;
            return;   /* latch this path off; the others still run */
        }
    }
    sysLv2FsWrite(acps3_bootlog_fd[which], msg, len, &written);
}

/* ------------------------------------------------------------------------- */
/* the write itself: three files + one datagram                               */
/* ------------------------------------------------------------------------- */

/* Everything that the log has to reach, in one call.  Split out of
   acps3_bootlog() in W8-R24 so the asynchronous writer below can hand it a
   *batch* of queued lines instead of one line per call. */
static void acps3_bootlog_write(const char *msg, size_t len)
{
    if(!len) return;

    /* Files first: even if bringing the network up below wedges, both files
       already hold this line -- and for the "did the constructor run at all?"
       question that line is the whole answer. */
    for(int which = 0; which < ACPS3_BOOTLOG_COUNT; which++)
        acps3_bootlog_file(which, msg, len);

#if ACPS3_UDPLOG_ENABLE
    if(acps3_udplog_state < 0) return;
    if(acps3_udplog_sock < 0 && !acps3_udplog_open()) return;
    netSendTo(acps3_udplog_sock, msg, len, 0,
              (struct sockaddr *)&acps3_udplog_addr,
              (socklen_t)sizeof(acps3_udplog_addr));
#else
    (void)len;   /* W8-R24: UDP compiled out (ACPS3_UDPLOG_ENABLE); the three files are the log */
#endif
}

/* ------------------------------------------------------------------------- */
/* W8-R24: the asynchronous writer                                            */
/* ------------------------------------------------------------------------- */
/*
 * What was wrong.  Until this round every acps3_bootlog() call wrote the line
 * to all three files *and* sent a datagram from whichever thread called it --
 * the render thread for ACPS3-WD/ACPS3-HITCH/ACPS3-PASS, the watchdog thread
 * for ACPS3-WDT.  Three sysLv2FsWrite calls per line, on the thread that is
 * trying to keep a 16.7 ms frame budget.
 *
 * W8-R23's census on hardware made that visible: of the first 400 overrun
 * frames (CPU >= 25 ms), 64 landed exactly on f % 60 == 0 -- the frames that
 * write the ACPS3-WD line -- and those frames ran 22-38 ms against a 16.7 ms
 * baseline.  One in four of the once-a-second watchdog lines cost 5-13 ms of
 * render-thread time just to reach the HDD.
 *
 * What happens now.  acps3_bootlog() becomes a memcpy into a lock-free-ish ring
 * (a trylock, so a contended queue drops a line instead of ever blocking the
 * frame), and one writer thread drains it with a single write per path.  The
 * frame thread never touches sys_fs or the socket again.
 *
 * The lines whose survival is the whole point of the log -- ACPS3-BOOT (what a
 * missing log means), acps3_fatal(), and any FAULT marker -- stay synchronous:
 * they drain the queue first, then write themselves immediately.  A hard freeze
 * can therefore lose at most one writer-thread sleep (ACPS3_LOGQ_US) of tail
 * lines, and the WDT thread keeps filling the queue while the render thread is
 * wedged, so a hang still shows its last second of watchdog lines.
 */
#define ACPS3_LOGQ_SLOTS 128
#define ACPS3_LOGQ_LINE  512   /* W8-R24: ACPS3-PASS/HITP lines carry 17 passes */
#define ACPS3_LOGQ_BATCH 1024
#define ACPS3_LOGQ_US    8000   /* writer wake-up period: <= 8 ms of tail risk */

static char acps3_logq[ACPS3_LOGQ_SLOTS][ACPS3_LOGQ_LINE];
static volatile unsigned acps3_logq_head;                     /* producers: fetch_and_add */
static unsigned acps3_logq_tail;                              /* writer thread only */
static volatile unsigned acps3_logq_ready[ACPS3_LOGQ_SLOTS];   /* slot fully written */
static volatile unsigned acps3_logq_dropped;
static volatile int acps3_logq_busy;   /* writer is inside acps3_bootlog_write() */
static volatile int acps3_logq_run;
static pthread_t acps3_logq_tid;

/* Urgent: written synchronously, ahead of the queue.  Prefix match, no strlen
   scan beyond the fixed prefix lengths. */
static int acps3_bootlog_urgent(const char *msg)
{
    if(!strncmp(msg, "ACPS3-BOOT", 10)) return 1;
    if(!strncmp(msg, "ACPS3: FATAL", 12)) return 1;
    if(!strncmp(msg, "ACPS3-FAULT", 11)) return 1;
    return 0;
}

/* W8-R25: a *lock-free* multi-producer push.
 *
 * R24 used a pthread mutex with trylock.  On hardware the once-a-second
 * ACPS3-WD frame then cost 30-60 ms (ACPS3-HITCH f=60/120/180/1140/1800, every
 * one of them a multiple of 60), which is more than the 5-13 ms the synchronous
 * path cost in R23 -- consistent with `trylock` not being the cheap EBUSY the
 * name promises on this pthread implementation, and the frame thread ending up
 * behind the writer thread's HDD write.
 *
 * So there is no mutex any more.  Producers take a slot with an atomic
 * fetch-and-add on the head, write it, and publish it with a `ready` flag; the
 * single consumer (the writer thread) walks slots in order and stops at the
 * first one that is not ready yet.  The frame thread's whole cost is a memcpy
 * and two atomics -- no lock, no syscall, no way to wait for a disk. */
static void acps3_logq_push(const char *msg, size_t len)
{
    unsigned h, slot;

    if(len >= ACPS3_LOGQ_LINE) len = ACPS3_LOGQ_LINE - 1;
    /* R71: claim a slot only when there is room.  The old code did the fetch-and-add FIRST and dropped a line
     * when the queue was full, which left a claimed slot that was never marked ready: the writer stops at the first
     * slot that is not ready, so ONE overflow (the boot burst of texture lines before the writer thread's first
     * wake-up) wedged the log for the rest of the session while the game ran on.  That is what the r70 logs showed:
     * lines up to 'first frame presented', then only the urgent direct writes (quit). */
    for(;;)
    {
        h = acps3_logq_head;
        if(h - *(volatile unsigned *)&acps3_logq_tail >= ACPS3_LOGQ_SLOTS)
        {
            acps3_logq_dropped++;   /* queue full: drop, never block the caller, never leave a hole */
            return;
        }
        if(__sync_bool_compare_and_swap(&acps3_logq_head, h, h + 1u)) break;
    }
    slot = h % ACPS3_LOGQ_SLOTS;
    memcpy(acps3_logq[slot], msg, len);
    acps3_logq[slot][len] = 0;
    __sync_synchronize();
    acps3_logq_ready[slot] = 1;
}

/* Everything pending, coalesced into as few writes as the batch buffer allows.
   Single consumer: the writer thread, or a caller that has already stopped it
   (acps3_bootlog_stop()), so no locking is needed on this side either. */
static void acps3_logq_drain(void)
{
    char batch[ACPS3_LOGQ_BATCH];
    size_t blen = 0;

    for(;;)
    {
        unsigned t, slot;
        const char *line;
        size_t len;

        t = acps3_logq_tail;
        if(t == acps3_logq_head) break;
        slot = t % ACPS3_LOGQ_SLOTS;
        if(!acps3_logq_ready[slot]) break;   /* producer still filling it */
        line = acps3_logq[slot];
        len = strlen(line);
        acps3_logq_ready[slot] = 0;
        __sync_synchronize();
        acps3_logq_tail = t + 1;
        if(!len) continue;
        if(blen + len > sizeof(batch))
        {
            acps3_bootlog_write(batch, blen);
            blen = 0;
        }
        memcpy(batch + blen, line, len);
        blen += len;
    }
    if(blen) acps3_bootlog_write(batch, blen);
}

static void *acps3_logq_thread(void *arg)
{
    (void)arg;
    while(acps3_logq_run)
    {
        if(acps3_logq_head == acps3_logq_tail)
        {
            usleep(ACPS3_LOGQ_US);
            continue;
        }
        acps3_logq_busy = 1;
        acps3_logq_drain();
        acps3_logq_busy = 0;
    }
    acps3_logq_busy = 1;
    acps3_logq_drain();   /* whatever arrived between the test and the stop */
    acps3_logq_busy = 0;
    return NULL;
}

unsigned acps3_logq_dropped_count(void)
{
    return acps3_logq_dropped;
}

static void acps3_bootlog_start(void)
{
    if(acps3_logq_run) return;
    acps3_logq_head = acps3_logq_tail = 0;
    memset((void *)acps3_logq_ready, 0, sizeof(acps3_logq_ready));
    acps3_logq_run = 1;
    if(pthread_create(&acps3_logq_tid, NULL, acps3_logq_thread, NULL) != 0)
        acps3_logq_run = 0;   /* no thread: stay synchronous, the log still works */
}

/* Joins the writer thread.  Called from acps3_platform_shutdown() *before*
   acps3_shutting_down is raised, so the final BOOT line still gets out. */
static void acps3_bootlog_stop(void)
{
    if(!acps3_logq_run) return;
    acps3_logq_run = 0;
    pthread_join(acps3_logq_tid, NULL);
    acps3_logq_drain();
}

/* ------------------------------------------------------------------------- */
/* W8-R25: runtime debug switches, read from a file at start-up              */
/* ------------------------------------------------------------------------- */
/*
 * Why a file and not a build: the once-a-second 30-60 ms stall that R24's log
 * exposed (every ACPS3-HITCH frame is a multiple of 60) has four candidate
 * causes, and each one would otherwise be a rebuild plus a console round trip.
 * A text file the user can edit over FTP turns that into four short sessions on
 * ONE package.
 *
 *   /dev_hdd0/tmp/acps3-dbg.cfg      (or <install root>/acps3-dbg.cfg)
 *
 *   wf=60       ACPS3-WD line every N frames; 0 = off
 *   wdt=1       hardware watchdog thread (the ACPS3-WDT line)
 *   ctrl=1      read the RSX control register (gcmGetControlRegister) in that line
 *   log=0       1 = write log lines synchronously from the caller (the R23 path)
 *   audio=1     0 = skip audiomanager::updateaudio() for this session
 *   trace=0     1 = the per-frame ps3gl forensic trace (the "[ps3gl] frame N"
 *               lines, the bbox scan and three 1x1 glReadPixels readbacks).
 *               0 = normal play: none of it runs.  The readbacks drain the RSX
 *               FIFO and cost a measured 38 ms CPU stall on each frame the
 *               report printed (once a second).
 *
 * A missing file, a missing key or an unreadable value all mean "use the
 * default", i.e. the shipped behaviour.  The values in force are written to the
 * boot log at every start, so any log says which configuration produced it. */
int acps3_dbg_wf      = 60;
int acps3_dbg_wdt     = 1;
int acps3_dbg_ctrl    = 1;
int acps3_dbg_logsync = 0;
int acps3_dbg_audio   = 1;
/* W8-R44: `inlog=1` in acps3-dbg.cfg turns on verbose input logging: one
   ACPS3-IN line per poll with the per-stage microsecond split (kb/mouse/pad/
   osk+repeat) and the event counters, one ACPS3-IE line per emitted event
   (capped), and poll/checkinput as separate ACPS3-PASS buckets ("inp"/"inc").
   Off by default: the format calls are not free in a 16.7 ms frame. */
int acps3_dbg_inlog = 0;
/* W9-R46: the ps3gl forensic trace (report_wanted() in src/ps3gl/ps3gl_main.c:
 * the big per-frame lines, the vertex bbox scan and the three 1x1 glReadPixels
 * samples).  Off by default: the readbacks drain the RSX FIFO and the hardware
 * measured a 38 ms CPU stall on every frame the report printed (the once-a-
 * second ACPS3-HITCH cpu=38ms fence=0 wrap=0 drain<=1 idle=2).  `trace=1`
 * brings the whole pre-R46 trace back. */
int acps3_dbg_trace   = 0;
/* W9-R50: `fullwrap=1` restores the pre-R50 FIFO wrap in ps3gl (full RSX drain
 * plus a wait for the JUMP on every wrap of the 28 KiB SDK FIFO).  Off by
 * default: that drain was 5-7 ms of CPU idle per heavy frame on the console
 * (ACPS3-HITCH drain=, r49 log).  Kept as the fallback should the
 * non-draining wrap misbehave on hardware. */
int acps3_dbg_fullwrap = 0;
/* W10-R51: `reflmin=N` skips the water reflection pass (a full second scene
 * draw) while the on-screen water rectangle is smaller than N percent of the
 * screen.  ac_africa has no water and still paid ~11 ms a frame for the mirror
 * pass, because one floor below the map's water level is enough to set the
 * water rectangle.  0 = always run (upstream). */
int acps3_dbg_reflmin = 1;   /* W10-R53d: area gate in % of the screen; r92 default 1: with 0 the mirror pass ran every frame
                              * on ac_africa with 0% water on screen (2.5-7 ms of the frames that missed vblank; off = 56.4 -> 59.5 fps) */
/* W10-R52: `flipwait=1` (default) makes the loop sleep until a colour buffer is
 * free when a frame must be dropped, instead of spinning the update and input
 * for every dropped frame (~17 updates per shown frame in the r50 log).
 * `flipwait=0` restores the r51 spin. */
int acps3_dbg_flipwait = 1;
/* R65: `smerge=1` (default) = one or two indexed draws per world texture instead of one per run
 * (rendercubes.cpp, ps3_renderstrips_merged); `smerge=0` = the per-run path. */
int acps3_dbg_smerge = 1;
/* R67: `oneupd=1` = wait for a free colour buffer at the top of the loop (one update per displayed frame);
 * 0 (default) = the r66 loop, which updates every iteration and drops the frame when no buffer is free. */
int acps3_dbg_oneupd = 0;
/* R70: `widx=1` = the world strips draw through one converted vertex set and 16-bit indices (rsxDrawIndexArray)
 * instead of expanding every index to a full vertex; `wcheck=N` compares the first N such draws with the old
 * expansion (default 600).  ps3video.c copies both into ps3gl each frame. */
/* R77: default ON (the owner): 5 minutes on ac_africa, 600 compared draws, 0 mismatches, no hang; `widx=0` turns it off. */
int acps3_dbg_widx = 1;
/* R78: sound-effect mixing on an SPU (src/ps3audio/spumix_shared.h).  1 (default) = SPU, with a self
 * test at start and a fall back to the PPU mixer on any failure; 0 = the PPU mixer as before; 2 = the SPU's
 * jobs rendered on the PPU (diagnosis).  Music decoding stays on the PPU in every mode. */
int acps3_dbg_spumix = 1;
/* R85: 1 (default) = each model mesh is one merged triangle strip (src/stripmerge.h); 0 = AC's strips. */
int acps3_dbg_mdlmerge = 1;
/* R86: 1 (default) = the occlusion ray table on an SPU (src/ps3ray.c); 0 = on the PPU as before. */
int acps3_dbg_spuray = 1;
int acps3_dbg_spuwalk = 1;     /* r95: world-walk occlusion tests on an SPU (0 = PPU isoccluded per cube) */
int acps3_dbg_immmerge = 1;    /* r96: merge consecutive same-state GL_QUADS immediate blocks (HUD text) into one draw */
int acps3_dbg_clrskip = 1;     /* r98: skip the colour clear while the camera is inside the map (upstream behaviour) */
int acps3_dbg_rdiag = 0;       /* r101 diagnostic: 1 = cycle the world-strip experiments per ACPS3-GPUP window (needs gputs=1) */
int acps3_rdiag_mode = 0;      /* r101: the experiment running now (rendercubes.cpp) */
int acps3_dbg_stripsend = 1;   /* r102: publish the FIFO after each world strip texture batch */
int acps3_dbg_skysel = 1;     /* r102: scissor the sky box to the sky strips' rectangle, skip it without them */
int acps3_dbg_zstats = 0;      /* r101 diagnostic: Z-pass counts + ZCull stats around the world pass -> ACPS3-ZSTATS */
int acps3_dbg_vmode = 0;   /* r93: 0 = 720p first (default); 1 = try 1080p first (falls back to 720p if the TV lacks it) */
int acps3_dbg_gputs = 0;   /* r97: per-pass RSX time by backend labels + poll thread -> ACPS3-GPUP (debug only, cfg gputs=1). r90/r91 used rsxSetTimeStamp, which hangs this RSX setup */
int acps3_dbg_wcheck = 600;
static char acps3_dbg_src[ACPS3_MAXPATH + 16] = "absent (defaults)";

static void acps3_dbg_kv(char *key, int value)
{
    char *p = key;

    while(*p == ' ' || *p == '\t') p++;
    if(!*p) return;
    if(!strcmp(p, "wf"))         acps3_dbg_wf = value;
    else if(!strcmp(p, "wdt"))   acps3_dbg_wdt = value;
    else if(!strcmp(p, "ctrl"))  acps3_dbg_ctrl = value;
    else if(!strcmp(p, "log"))   acps3_dbg_logsync = value;
    else if(!strcmp(p, "audio")) acps3_dbg_audio = value;
    else if(!strcmp(p, "inlog")) acps3_dbg_inlog = value;
    else if(!strcmp(p, "trace")) acps3_dbg_trace = value;
    else if(!strcmp(p, "fullwrap")) acps3_dbg_fullwrap = value;
    else if(!strcmp(p, "reflmin")) acps3_dbg_reflmin = value;
    else if(!strcmp(p, "flipwait")) acps3_dbg_flipwait = value;
    else if(!strcmp(p, "smerge")) acps3_dbg_smerge = value;
    else if(!strcmp(p, "oneupd")) acps3_dbg_oneupd = value;
    else if(!strcmp(p, "widx")) acps3_dbg_widx = value;
    else if(!strcmp(p, "spumix")) acps3_dbg_spumix = value;
    else if(!strcmp(p, "mdlmerge")) acps3_dbg_mdlmerge = value;
    else if(!strcmp(p, "spuray")) acps3_dbg_spuray = value;
    else if(!strcmp(p, "spuwalk")) acps3_dbg_spuwalk = value;
    else if(!strcmp(p, "immmerge")) acps3_dbg_immmerge = value;
    else if(!strcmp(p, "clrskip")) acps3_dbg_clrskip = value;
    else if(!strcmp(p, "rdiag")) acps3_dbg_rdiag = value;
    else if(!strcmp(p, "zstats")) acps3_dbg_zstats = value;
    else if(!strcmp(p, "stripsend")) acps3_dbg_stripsend = value;
    else if(!strcmp(p, "skysel")) acps3_dbg_skysel = value;
    else if(!strcmp(p, "gputs")) acps3_dbg_gputs = value;
    else if(!strcmp(p, "vmode")) acps3_dbg_vmode = value;
    else if(!strcmp(p, "wcheck")) acps3_dbg_wcheck = value;
}

void acps3_dbg_load(void)
{
#ifdef ACPS3_RELEASE
    /* Release: no acps3-dbg.cfg; the shipped defaults, minus the debug-only
       watchdog thread and self-checks. */
    acps3_dbg_wdt = 0;
    acps3_dbg_wcheck = 0;
    acps3_dbg_gputs = 0;
    acps3_dbg_rdiag = 0;
    acps3_dbg_zstats = 0;
    acps3_dbg_trace = 0;
    acps3_dbg_inlog = 0;
    return;
#endif
    char path[ACPS3_MAXPATH + 32];
    char line[192];
    int which;

    for(which = 0; which < 2; which++)
    {
        FILE *fp;
        int lines = 0;

        if(which == 0)
            snprintf(path, sizeof(path), "/dev_hdd0/tmp/acps3-dbg.cfg");
        else
            snprintf(path, sizeof(path), "%sacps3-dbg.cfg", acps3_root());
        fp = fopen(path, "rb");
        if(!fp) continue;
        snprintf(acps3_dbg_src, sizeof(acps3_dbg_src), "%s", path);
        while(lines++ < 64 && fgets(line, (int)sizeof(line), fp))
        {
            char *s = line, *eq, *tail;

            while(*s == ' ' || *s == '\t') s++;
            if(!*s || *s == '#' || *s == '\r' || *s == '\n') continue;
            eq = strchr(s, '=');
            if(!eq) continue;
            *eq = 0;
            tail = eq;
            while(tail > s && (tail[-1] == ' ' || tail[-1] == '\t')) *--tail = 0;
            acps3_dbg_kv(s, atoi(eq + 1));
        }
        fclose(fp);
        break;   /* the first readable path wins, same as the boot log */
    }

    acps3_bootlogf("ACPS3-BOOT: dbg cfg %s: wf=%d wdt=%d ctrl=%d log=%d audio=%d "
                   "inlog=%d trace=%d fullwrap=%d reflmin=%d flipwait=%d smerge=%d oneupd=%d widx=%d wcheck=%d spumix=%d mdlmerge=%d spuray=%d gputs=%d vmode=%d spuwalk=%d immmerge=%d clrskip=%d rdiag=%d zstats=%d stripsend=%d skysel=%d\n",
                   acps3_dbg_src, acps3_dbg_wf, acps3_dbg_wdt, acps3_dbg_ctrl,
                   acps3_dbg_logsync, acps3_dbg_audio,
                   acps3_dbg_inlog, acps3_dbg_trace, acps3_dbg_fullwrap,
                   acps3_dbg_reflmin, acps3_dbg_flipwait, acps3_dbg_smerge, acps3_dbg_oneupd, acps3_dbg_widx, acps3_dbg_wcheck, acps3_dbg_spumix, acps3_dbg_mdlmerge, acps3_dbg_spuray, acps3_dbg_gputs, acps3_dbg_vmode, acps3_dbg_spuwalk, acps3_dbg_immmerge, acps3_dbg_clrskip, acps3_dbg_rdiag, acps3_dbg_zstats, acps3_dbg_stripsend, acps3_dbg_skysel);
}

#ifdef ACPS3_RELEASE
/* Release: the log calls are compiled out (src/acps3_release.h); these stay as
   symbols, write nothing and start no writer thread. */
#undef acps3_bootlog
#undef acps3_bootlogf
extern "C" void acps3_bootlog(const char *msg);
extern "C" void acps3_bootlogf(const char *fmt, ...);
#endif
void acps3_bootlog(const char *msg)
{
    size_t len;
#ifdef ACPS3_RELEASE
    (void)msg; (void)len;
    return;
#endif

    if(!msg || !*msg) return;
    /* W8-R21 (exit path): once teardown started, the boot-log files and the UDP
     * socket are being closed.  The feeder thread and the hardware watchdog
     * thread can still be inside a log call at that moment; writing through a
     * closed FILE* / socket there is a fault *during exit*, which the console
     * reports as the "triple beep" (application closed due to an error) instead
     * of a normal return to the XMB.  Dropping late lines is the fix. */
    if(acps3_shutting_down) return;
    /* W8-R21: the per-frame "ACPS3-TR ..." pass traces used to find the
     * stencil-shadow freeze are compiled in but off by default -- they cost a
     * formatted write per pass per frame (~1.5 MB/min) and nothing in normal
     * play needs them.  Flip acps3_trace to 1 (or set ACPS3_TRACE=1 in the
     * build) to bring them back without a code change. */
    if(!acps3_trace && msg[0]=='A' && msg[1]=='C' && msg[2]=='P' && msg[3]=='S' &&
       msg[4]=='3' && msg[5]=='-' && msg[6]=='T' && msg[7]=='R') return;
    len = strlen(msg);

    /* W8-R24/R25: the two classes of line.
     *
     * Urgent (ACPS3-BOOT / FATAL / FAULT): the ones a missing log is read as
     * evidence about, plus everything when `log=1` asks for the R23 behaviour
     * back.  They go out from this thread immediately.  The writer thread may
     * be mid-write, so wait for it to finish its batch first: one spin that
     * happens a handful of times per boot, never on the frame path.
     *
     * Everything else (ACPS3-WD, ACPS3-WDT, ACPS3-HITCH, ACPS3-PASS, texture
     * census, engine chatter): into the lock-free ring, and the writer thread
     * does the sysLv2FsWrite calls.  Before the thread exists, or when
     * pthread_create() failed, the call falls through to the direct write --
     * the log is never *lost* by this change, only deferred. */
    if(acps3_bootlog_urgent(msg) || !acps3_logq_run || acps3_dbg_logsync)
    {
        while(acps3_logq_run && acps3_logq_busy) usleep(500);
        acps3_bootlog_write(msg, len);
        return;
    }
    acps3_logq_push(msg, len);
}

void acps3_bootlogf(const char *fmt, ...)
{
    char line[512];   /* W8-R24: was 256; ACPS3-PASS and ACPS3-HITP do not fit */
    va_list ap;
#ifdef ACPS3_RELEASE
    (void)fmt; (void)line; (void)ap;
    return;
#endif

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    acps3_bootlog(line);
}

/* Set by the constructor, consumed by acps3_bootlog_flush().  A plain store is
   all the constructor is allowed to do: it runs with no heap (sbrk_init has not
   run yet), no libc locks and no live LV2 services (see "the pre-main
   deferral" above). */
static volatile int acps3_bootlog_deferred = 0;

__attribute__((constructor))
static void acps3_bootlog_ctor(void)
{
    /* W8-R15: RECORD ONLY.  No file syscall (sysLv2Fs* since W8-R18, sysFs*
       before it), no net*, no snprintf, no allocation -- any of those here
       costs the whole boot on this console.  The two lines this function used
       to write are written by acps3_bootlog_flush(). */
    acps3_bootlog_deferred = 1;
}

/* First statement of acps3_platform_init(), i.e. of main() (src/main.cpp).
   Safe here and only here: the C runtime, the heap and libc's locks exist, so
   acps3_bootlog() may finally touch sys_fs and sys_net.  Emits exactly what the
   pre-main constructor used to, plus the "deferred" marker that says which
   build this is. */
void acps3_bootlog_flush(void)
{
    char line[128];

    if(!acps3_bootlog_deferred) return;   /* already flushed, or a build without it */
    acps3_bootlog_deferred = 0;
#ifdef ACPS3_RELEASE
    acps3_dbg_load();   /* release: no log files, no writer thread */
    return;
#endif

    /* Bring the UDP channel up first, so the very first line already reports on
       it truthfully (and so the network init is ordered here in main rather
       than inside a socket send).  One shot: a failure latches it off. */
    /* W8-R24: not at all unless the sink is compiled in -- see
       ACPS3_UDPLOG_ENABLE above; the console has never delivered a datagram. */
#if ACPS3_UDPLOG_ENABLE
    acps3_udplog_open();
#endif

    /* The two lines that decide what a missing log means.  If neither file nor
       the UDP trace shows the first one, no code of ours ran: the loader
       refused the EBOOT (wrong signing for the route) or the SELF never
       loaded.  If it shows, everything after it was ours. */
    acps3_bootlog("ACPS3-BOOT: constructor (pre-main) ran; log deferred to main"
                  " (W8-R15 fix)\n");
#if ACPS3_UDPLOG_ENABLE
    snprintf(line, sizeof(line), "ACPS3-BOOT: udp log %s:%d %s\n",
             ACPS3_UDPLOG_IP, (int)ACPS3_UDPLOG_PORT,
             acps3_bootlog_net_ready() ? "up" : "off (no socket; file log only)");
#else
    snprintf(line, sizeof(line), "ACPS3-BOOT: udp log off -- compiled out (W8-R24)\n");
    (void)acps3_bootlog_net_ready;
#endif
    acps3_bootlog(line);

    /* W8-R24: from here on the high-rate lines (ACPS3-WD/WDT/HITCH/PASS) are
       written by a thread of their own instead of by the frame thread.  Started
       here and nowhere earlier: this is the first point in main() where libc
       locks, the heap and lv2 threads all exist. */
    acps3_bootlog_start();

    /* W8-R25: the runtime switches (see acps3_dbg_load()), read once, after the
       writer thread exists so the "which configuration is this?" line lands in
       the same log as the session it describes. */
    acps3_dbg_load();
}
#else
void acps3_bootlog(const char *msg)
{
    (void)msg; /* host builds: no-op */
}

void acps3_bootlogf(const char *fmt, ...)
{
    (void)fmt;
}

void acps3_bootlog_flush(void)
{
    /* host builds: no-op -- there is no deferred line to write */
}
#endif

const char *acps3_platform_name(void)
{
#ifdef PS3
    return "PS3 (PSL1GHT)";
#else
    return "host check";
#endif
}

bool acps3_platform_ready(void)
{
    return acps3_ready != 0;
}

static void acps3_atexit(void)
{
    acps3_platform_shutdown();
}

bool acps3_platform_init(void)
{
    if(acps3_ready) return true;
    if(acps3_shutting_down) return false;

    /* W8-R15: the boot log's first byte is written HERE, from main, not from a
       pre-main constructor ("the pre-main deferral" above).  src/main.cpp calls
       this function as its very first statement, so the deferred lines still
       describe the earliest moment of our own code -- they just no longer touch
       LV2 before the C runtime exists. */
    acps3_bootlog_flush();

    /* Unbuffered stdio, before anything can print or fault.  PSL1GHT's newlib
       makes stdout block-buffered whenever it is not a tty, and the console has
       no tty: on a clean sysProcessExit() newlib flushes and TTY.log shows
       everything, but a guest VM access violation never returns, so the whole
       boot trace would be lost (docs/rpcs3-testing.md, W3-A §3.5 -- that is
       why ac_server.self's TTY.log was empty for a whole wave).  Both streams,
       because the engine logs to printf and the platform layer to stderr. */
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    acps3_log_init(true);
    acps3_log("ACPS3: platform init on %s, build " __DATE__ " " __TIME__, acps3_platform_name());
#ifdef PS3
    acps3_bootlog("ACPS3-BOOT: platform init begin\n");
#endif

#ifdef PS3
    /* XMB quit handling has to be registered before anything can block. */
    sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, acps3_sysutil_callback, NULL);
    acps3_log("ACPS3: sysutil callback registered (slot 0)");
#ifdef PS3
    acps3_bootlog("ACPS3-BOOT: sysutil callback registered\n");
#endif
#endif

    /* Filesystem root.  Everything the engine opens relatively ("packages/...",
       "config/...", "logs/...") is rooted here by acps3_resolve_path(). */
    acps3_log("ACPS3: install root = %s", acps3_probe_root());
#ifdef PS3
    {
        char bl[ACPS3_MAXPATH + 64];
        snprintf(bl, sizeof(bl), "ACPS3-BOOT: install root = %s\n", acps3_root());
        acps3_bootlog(bl);
    }
#endif
    acps3_log("ACPS3:   %s -> %s, %s -> %s",
        ACPS3_ROOT_MARKER_1, acps3_root_marker_exists(ACPS3_ROOT_MARKER_1) ? "found" : "MISSING",
        ACPS3_ROOT_MARKER_2, acps3_root_marker_exists(ACPS3_ROOT_MARKER_2) ? "found" : "MISSING");

    /* Timebase is initialised lazily on first use; touch it once so the boot
       log proves it works before the game loop starts. */
    acps3_log("ACPS3: timebase: %u ms since platform init", acps3_millis());

    /* Networking comes up here so that enet_initialize() in the server's main()
       finds a working BSD socket layer. */
    acps3_net_init();

#ifdef PS3
    /*
    Audio module (wave 5, W5-C).  cellAudio lives in a loadable system module,
    and nothing else in the tree loads it: ps3audio_dev_open() calls
    sysModuleLoad(SYSMODULE_AUDIO) itself and tolerates
    SYSMODULE_ERR_DUPLICATE, but doing it here means the module is up before the
    engine reaches audiomgr.initsound() (main.cpp, initlog("sound")) and the
    boot log has one line that proves the module loaded even if the port later
    fails.  Order is not optional, as with SYSMODULE_NET above: the module must
    be loaded before audioInit(), and audioInit() before audioPortOpen()
    (vendor/samples/xash3d-platform-ps3/s_ps3.c, halo-ps3-port/ps3_audio.c).
    */
    {
        s32 ret = sysModuleLoad(SYSMODULE_AUDIO);
        acps3_log("ACPS3: sysModuleLoad(SYSMODULE_AUDIO) = 0x%08x%s", (unsigned int)ret,
                  ret == 0 ? "" : (ret == (s32)SYSMODULE_ERR_DUPLICATE ? " (already loaded)" : " (FAILED)"));
#ifdef PS3
        {
            char bl[96];
            snprintf(bl, sizeof(bl), "ACPS3-BOOT: sysModuleLoad(AUDIO) = 0x%08x\n", (unsigned int)ret);
            acps3_bootlog(bl);
        }
#endif
    }
#endif

    atexit(acps3_atexit);

    acps3_ready = 1;
    acps3_log("ACPS3: platform ready");
#ifdef PS3
    acps3_bootlog("ACPS3-BOOT: platform ready\n");
#endif
    return true;
}

void acps3_platform_shutdown(void)
{
    if(!acps3_ready || acps3_shutting_down) return;

    acps3_log("ACPS3: platform shutdown");
#ifdef PS3
    /* W8-R24: order matters.  This line used to be written *after*
       acps3_shutting_down had already been raised, i.e. it was silently
       dropped by acps3_bootlog()'s own shutdown guard, and no log has ever
       shown a clean exit.  Write it, let the writer thread join, and only
       then raise the flag: every line queued before this point lands on the
       HDD, and a log that ends without this line means the process did not
       exit cleanly. */
    acps3_bootlog("ACPS3-BOOT: platform shutdown (clean exit)\n");
    acps3_bootlog_stop();
#endif
    /* W8-R24: raised here, not at the top: acps3_bootlog() drops every line
     * once this is set, so raising it before the two writes above is what
     * kept a clean exit out of every log this project has produced. */
    acps3_shutting_down = 1;
#ifdef PS3
    /* W8-R21: (1) drop the sysutil callback before the RSX and the log files go
     * away -- the callback can fire from the system thread at any time, and a
     * callback landing after teardown is another "closed due to an error" exit.
     * (2) take down the cellAudio port here rather than leaving it to atexit
     * ordering: its feeder thread is joined inside ps3audio_dev_close(), and it
     * must be gone before the RSX teardown that follows. */
    sysUtilUnregisterCallback(SYSUTIL_EVENT_SLOT0);
    ps3audio_dev_close();
#endif
    acps3_net_shutdown();
    acps3_log_shutdown();
    acps3_ready = 0;
}

/* ------------------------------------------------------------------------- */
/* POSIX gaps filled for the engine                                           */
/* ------------------------------------------------------------------------- */
#ifdef PS3
#ifdef ACPS3_POSIX_SHIMS
/*
src/tools.cpp needs three things newlib on PSL1GHT does not give it (it takes
the pthread branch of the AC_USE_SDL_THREADS test when STANDALONE is defined
and WIN32/__APPLE__ are not):

  clock_gettime()       sl_semaphore::timedwait() calls it.  PSL1GHT's newlib
                        has no POSIX timers at all; sysGetCurrentTime() is the
                        lv2 call behind it, exactly as halo-ps3-port/ps3_host.c
                        does it.
  sem_timedwait()       not in pthread-emb-ps3's semaphore.h (see the open items
                        in docs/server-port.md); a try-wait loop over
                        sem_trywait() with usleep() is what the engine's
                        millisecond granularity needs.
  pthread_setname_np()  a debug nicety; the engine only passes a name.

If a future ps3libraries version provides any of these, compile without
-DACPS3_POSIX_SHIMS and this whole block disappears.
*/
int clock_gettime(clockid_t clock, struct timespec *ts)
{
    u64 seconds = 0, nanoseconds = 0;

    (void)clock;
    if(!ts) return -1;
    sysGetCurrentTime(&seconds, &nanoseconds);
    ts->tv_sec = (time_t)seconds;
    ts->tv_nsec = (long)nanoseconds;
    return 0;
}

int sem_timedwait(sem_t *sem, const struct timespec *abstime)
{
    struct timespec now;
    long long deadline_us, now_us;

    if(!sem || !abstime) return -1;
    deadline_us = (long long)abstime->tv_sec * 1000000LL + (long long)abstime->tv_nsec / 1000LL;

    for(;;)
    {
        if(sem_trywait(sem) == 0) return 0;
        if(errno != EAGAIN && errno != EINTR) return -1;
        if(clock_gettime(CLOCK_REALTIME, &now) != 0) return -1;
        now_us = (long long)now.tv_sec * 1000000LL + (long long)now.tv_nsec / 1000LL;
        if(now_us >= deadline_us)
        {
            errno = ETIMEDOUT;
            return -1;
        }
        usleep(1000); /* 1 ms: the engine's own timeouts are in milliseconds */
    }
}

int pthread_setname_np(pthread_t thread, const char *name)
{
    (void)thread;
    (void)name;
    return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    long long microseconds;

    if(!req) return -1;
    microseconds = (long long)req->tv_sec * 1000000LL + (long long)req->tv_nsec / 1000LL;
    if(microseconds > 0) usleep((useconds_t)microseconds);   /* the sleep every reference port uses */
    if(rem)
    {
        rem->tv_sec = 0;
        rem->tv_nsec = 0;
    }
    return 0;
}
#endif // ACPS3_POSIX_SHIMS
#endif // PS3

/* ------------------------------------------------------------------------- */
/* syslog: nothing to talk to on a console                                    */
/* ------------------------------------------------------------------------- */
#ifdef ACPS3_SYSLOG_STUBS
/*
src/log.cpp takes its unix branch on PS3 and calls openlog()/syslog()/closelog()
(src/log.cpp:54,124,83).  PSL1GHT has no <syslog.h> (build/shim-ps3/syslog.h
supplies the constants and the prototypes) and a console runs no syslogd, so
these are the sinks.  The first call says so once, from the console target that
does work, so a missing log is never a silent mystery; docs/server-port.md
carries the same note.
*/
static int acps3_syslog_warned = 0;

extern "C" void openlog(const char *ident, int option, int facility)
{
    (void)ident;
    (void)option;
    (void)facility;
}

extern "C" void closelog(void)
{
}

extern "C" void syslog(int priority, const char *format, ...)
{
    (void)priority;
    (void)format;
    if(!acps3_syslog_warned)
    {
        acps3_syslog_warned = 1;
        acps3_log("ACPS3: syslog output is discarded (a PS3 runs no syslogd) - "
                  "use the console/file log targets or -DACPS3_UDP_LOG_IP");
    }
}
#endif // ACPS3_SYSLOG_STUBS

/* ------------------------------------------------------------------------- */
/* dedicated-server entry point                                               */
/* ------------------------------------------------------------------------- */
#ifdef ACPS3_SERVER_MAIN
/*
server.cpp owns the dedicated server's main() and we do not modify it: the PS3
build compiles server.cpp with -Dmain=acps3_server_main (build/Makefile.ps3),
which renames that function, and this wrapper becomes the real entry point.
Keeping the platform bring-up in front of main() -- rather than in a constructor
-- is the pattern the reference ports settled on: a constructor-priority init
that also touched the exit chain hung a fresh power-on boot
(vendor/samples/xash3d-platform-ps3/sys_ps3.c).

The dedicated server does not need the renderer, SDL, or the client's main.cpp;
it needs the filesystem root, the timebase, the NET module, and stdout.
*/
extern int acps3_server_main(int argc, char **argv);

int main(int argc, char **argv)
{
    int ret;

    acps3_platform_init();

    acps3_log("ACPS3: dedicated server: args=%d, root=%s, writable logs go to %slogs/",
        argc, acps3_root(), acps3_root());

    ret = acps3_server_main(argc, argv);

    acps3_platform_shutdown();
    return ret;
}
#endif // ACPS3_SERVER_MAIN
