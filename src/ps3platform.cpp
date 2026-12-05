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
    #include <lv2/sysfs.h>        /* acps3_bootlog(): early boot trace on HDD */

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
static volatile int acps3_shutting_down = 0;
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
        /* debugnet is an optional ps3libraries component; when it is not in the
           build we fall back to the UDP debug sink below (xashPS3's approach:
           an unauthenticated datagram sink to the dev machine, compile-time
           only, never in a release build). */
        (void)debugnet;
        #ifdef ACPS3_UDP_LOG_IP
        {
            extern int acps3_udp_log_open(void);
            acps3_udp_log_open();
            acps3_diag_ok = 1;
        }
        #endif
    #endif
#else
    (void)debugnet;
#endif
}

void acps3_log_shutdown(void)
{
#ifdef PS3
    #if defined(ACPS3_UDP_LOG_IP) && !defined(ACPS3_HAVE_DEBUGNET)
    {
        extern void acps3_udp_log_close(void);
        acps3_udp_log_close();
    }
    #endif
#endif
    fflush(stdout);
    acps3_log_ok = 0;
    acps3_diag_ok = 0;
}

#ifdef PS3
#ifdef ACPS3_UDP_LOG_IP
/*
UDP debug sink: the observability channel used before debugnet/video bring-up
is available.  This is the pattern from
vendor/samples/xash3d-platform-ps3/sys_ps3.c (PS3_Printf): one AF_INET
SOCK_DGRAM socket to a compile-time dev-machine address, fire and forget.
*/
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static int acps3_udp_sock = -1;
static struct sockaddr_in acps3_udp_addr;

int acps3_udp_log_open(void)
{
    if(acps3_udp_sock >= 0) return acps3_udp_sock;
    acps3_udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if(acps3_udp_sock < 0) return -1;
    memset(&acps3_udp_addr, 0, sizeof(acps3_udp_addr));
    acps3_udp_addr.sin_family = AF_INET;
    acps3_udp_addr.sin_port = htons(ACPS3_UDP_LOG_PORT);
    acps3_udp_addr.sin_addr.s_addr = inet_addr(ACPS3_UDP_LOG_IP);
    return acps3_udp_sock;
}

void acps3_udp_log_close(void)
{
    if(acps3_udp_sock >= 0)
    {
        close(acps3_udp_sock);
        acps3_udp_sock = -1;
    }
}
#endif // ACPS3_UDP_LOG_IP
#endif // PS3

/* ------------------------------------------------------------------------- */
/* fatal / exit                                                               */
/* ------------------------------------------------------------------------- */

void acps3_fatal(const char *msg)
{
    acps3_log("ACPS3: FATAL: %s", msg ? msg : "(null)");
    acps3_log_shutdown();
    acps3_platform_shutdown();
#ifdef PS3
    sysProcessExit(EXIT_FAILURE);   /* lv2/process.h, noreturn */
#else
    exit(EXIT_FAILURE);
#endif
}

void acps3_exit(int code)
{
    acps3_log("ACPS3: exiting with code %d", code);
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
    if(acps3_net_state == 1) return 0;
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

#ifdef PS3
/* Early boot trace on the HDD.  The console has no tty: PSL1GHT stdout only
   reaches RPCS3's TTY.log, so a boot that dies (or is refused) on real
   hardware leaves nothing.  Every milestone appends one line to
   /dev_hdd0/acps3-boot.log via cellFs, readable from multiMan's file manager
   after the soft-launch back to XMB.  The constructor fires before main(), so
   even a crash inside platform init leaves the first lines. */
static s32 acps3_bootlog_fd = -1;

void acps3_bootlog(const char *msg)
{
    if(acps3_bootlog_fd < 0)
    {
        s32 rc = sysFsOpen("/dev_hdd0/acps3-boot.log",
                           SYS_O_WRONLY | SYS_O_CREAT | SYS_O_APPEND,
                           &acps3_bootlog_fd, NULL, 0);
        if(rc != 0)
            return; /* never let diagnostics break the boot */
    }
    u64 written = 0;
    sysFsWrite(acps3_bootlog_fd, msg, strlen(msg), &written);
}

__attribute__((constructor))
static void acps3_bootlog_ctor(void)
{
    acps3_bootlog("ACPS3-BOOT: constructor (pre-main)\n");
}
#else
void acps3_bootlog(const char *msg)
{
    (void)msg; /* host builds: no-op */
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
    acps3_shutting_down = 1;

    acps3_log("ACPS3: platform shutdown");
#ifdef PS3
    acps3_bootlog("ACPS3-BOOT: platform shutdown (clean exit)\n");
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
