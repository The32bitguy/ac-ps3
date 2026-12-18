/*
ps3platform.h - PS3 (PSL1GHT / CFW-HEN) platform layer for the AC-PS3 port.

Design notes
------------
The engine was written for a desktop OS: it opens files with paths relative to
the game directory ("packages/maps/ac_desert.cgz", "config/maps.cfg",
"logs/..."), it calls clock_gettime()/usleep(), it uses pthreads or SDL threads,
and it assumes a process that can be killed from outside.  The PS3 has none of
those conveniences: there is no shell, no writable "current directory" that the
launcher sets, and PSL1GHT's newlib has no clock_gettime() at all.

This layer isolates all of that:

  * init/teardown           acps3_platform_init() / acps3_platform_shutdown()
                            (also run automatically from a constructor, so that
                            src/server.cpp's own main() -- which the dedicated
                            server uses and which we do not own -- runs on an
                            initialised platform)
  * filesystem root         acps3_root() + acps3_resolve_path(): every relative
                            engine path is rooted at the install directory
                            (default /dev_hdd0/game/ACPS30001/USRDIR for the
                            client, /dev_hdd0/game/ACPS30002/USRDIR for the
                            server -- via -DACPS3_DEFAULT_ROOT -- with an
                            /app_home fallback).  ACPS3_PATH_WRAP additionally
                            rewrites the stdio/dirent call sites so unmodified
                            engine code ("packages/...") just works.
  * time                    acps3_microseconds()/acps3_millis()/acps3_sleep()
                            over the PPU timebase (__gettime).
  * logging                 printf + optional debugnet; a UDP debug sink is
                            also available for bring-up without debugnet.
  * fatal / exit            acps3_fatal(), acps3_exit() through sys_process_exit.
  * networking              acps3_net_init(): sysModuleLoad(SYSMODULE_NET) +
                            netInitialize(), the prerequisite for ENet's BSD
                            sockets on PSL1GHT.
  * POSIX gaps              clock_gettime(), sem_timedwait(), pthread_setname_np()
                            shims, which src/tools.cpp needs and newlib-ps3
                            does not provide.

Proven patterns are taken from the reference ports under
vendor/samples/xash3d-platform-ps3/ (sys_ps3.c: SYS_PROCESS_PARAM, the NET
module load order, the sysutil exit callback, the "no netDeinitialize" finding)
and vendor/samples/halo-ps3-port/ (ps3_host.c: timebase arithmetic, a
clock_gettime() built on sysGetCurrentTime, root-directory probing;
ps3_system.c: candidate data roots, "net module before netInitialize").

Everything here is behind PS3 (defined by build/Makefile.ps3); without it this
header is never included by the engine's platform.h, so the host build is
byte-for-byte unaffected.  The file itself also compiles on a normal host in
"host check" mode (-DACPS3_HOSTCHECK), which is how tools/ verifies the path
resolution logic off-console.
*/

#ifndef ACPS3_PLATFORM_H
#define ACPS3_PLATFORM_H

#ifdef PS3
    #include <stdio.h>
    #include <stdarg.h>
    #include <string.h>
    #include <stdlib.h>
    #include <sys/types.h>
    #include <sys/stat.h>
    #include <dirent.h>
    #ifdef __cplusplus
    extern "C" {
    #endif
#else
    #include <stdio.h>
    #include <stdarg.h>
    #include <string.h>
    #include <stdlib.h>
    #include <sys/types.h>
    #include <sys/stat.h>
    #include <dirent.h>
    #ifdef __cplusplus
    extern "C" {
    #endif
#endif

/* The prototypes below spell the platform's boolean type as `bool` (C++, where
   this header started) and the C translation units that now include it for the
   boot trace -- src/ps3video.c, src/ps3gl/ps3gl_main.c -- get it from here.
   <stdbool.h> is a no-op in C++. */
#include <stdbool.h>

/* Default install directory of the game data on the console (see
   docs/packaging.md).  The engine-only .self lives in USRDIR next to the user's
   own AssaultCube 1.3.0.2 data, mirroring the AC3DS port. */
/* Overridable so that the two titles can install side by side: the client is
   ACPS30001, the -DSTANDALONE server is ACPS30002 (docs/packaging.md §2).  A
   title ID is nine characters; the old ten-character ACPS300001 was a typo and
   no such directory can exist on a console.  build/Makefile.ps3 sets the
   server's value explicitly. */
#ifndef ACPS3_DEFAULT_ROOT
#define ACPS3_DEFAULT_ROOT "/dev_hdd0/game/ACPS30001/USRDIR"
#endif

/* Where to look for that data, in order.  "/app_home" is what PSL1GHT mounts
   the running application's own directory as, so a self-contained package
   (data copied next to the .self) works without the HDD path. */
#define ACPS3_ROOT_CANDIDATES 2

/* marker directories probed to decide whether a candidate root is really an
   AssaultCube installation; AC always ships its config/ and packages/ dirs. */
#define ACPS3_ROOT_MARKER_1 "config"
#define ACPS3_ROOT_MARKER_2 "packages"

/* Longest path this layer will build.  AC's own MAXSTRLEN is 260; the extra
   room is for the install root prefix. */
#define ACPS3_MAXPATH 384

/* ------------------------------------------------------------------------- */
/* lifecycle                                                                  */
/* ------------------------------------------------------------------------- */

/* Initialise the platform layer.  Idempotent and safe to call from a
   constructor: it does the lv2/PSL1GHT bring-up in the right order (sysutil
   callback -> filesystem root probe -> timebase -> net module) and logs what it
   did.  Returns true once the layer is usable. */
extern bool acps3_platform_init(void);

/* Undo acps3_platform_init().  Called from atexit() and from acps3_exit();
   never unloads the NET module (vendor/samples/xash3d-platform-ps3/sys_ps3.c
   documents a shutdown freeze caused by netDeinitialize()). */
extern void acps3_platform_shutdown(void);

/* True between init and shutdown. */
extern bool acps3_platform_ready(void);

/* PS3 only: append one line to **three** files and mirror it as one UDP
   datagram to ACPS3_UDPLOG_IP:ACPS3_UDPLOG_PORT, so a boot that dies (or that a
   loader refuses before main) still leaves a trace:
     * /dev_hdd0/acps3-boot.log            the documented path -- but the HDD
                                          ROOT is not writable for an app:
                                          cellFsOpen() there fails with
                                          CELL_EACCES 0x80010029 (measured, see
                                          build-ps3-logs/w8f2/NOTES.md);
     * /dev_hdd0/tmp/acps3-boot.log        writable on every CFW/HEN install;
     * <install root>/acps3-boot.log       the app's own directory
                                          (/dev_hdd0/game/<TITLEID>/USRDIR/),
                                          i.e. the one the user browses in
                                          webMAN/multiMan's file manager;
     * plus the UDP log, readable *live* from the PC with `nc -ul 18194`, the
       only channel that survives a hard freeze.
   Each path latches on its first failure, so an unwritable one costs a single
   failed open and never touches the game.  The UDP sink comes up on the first
   call, i.e. inside the pre-main constructor: SYSMODULE_NET + netInitialize()
   + netSocket(SOCK_DGRAM) + a non-blocking/broadcast-enabled socket with
   sin_len set.  Any failure permanently disables just the UDP half.  No-op
   off-console. */
#ifndef ACPS3_RELEASE
extern void acps3_bootlog(const char *msg);
#endif

/* printf-style acps3_bootlog(): one formatted line to the same two files and
   the UDP sink.  Truncates at 255 bytes (a boot milestone is not an essay).
   No-op off-console. */
#ifndef ACPS3_RELEASE
extern void acps3_bootlogf(const char *fmt, ...);
#endif

#ifdef PS3
/* W8-R21: the "ACPS3-TR …" per-pass traces are compiled in but off unless this
   is set (a formatted write per pass per frame is ~1.5 MB/min, and nothing in
   normal play needs them).  Defined in src/ps3platform.cpp. */
extern int acps3_trace;

/* W8-R25: runtime debug switches, read once from /dev_hdd0/tmp/acps3-dbg.cfg
   (or <root>/acps3-dbg.cfg) at start-up -- see acps3_dbg_load().  Defaults are
   the shipped behaviour: watchdog line every 60 frames, watchdog thread on, RSX
   control register read, asynchronous log, audio update on.  Every start writes
   the values in force into the boot log. */
extern int acps3_dbg_wf;        /* ACPS3-WD cadence in frames, 0 = off */
extern int acps3_dbg_wdt;       /* hardware watchdog thread */
extern int acps3_dbg_ctrl;      /* gcmGetControlRegister() in the ACPS3-WD line */
extern int acps3_dbg_logsync;   /* 1 = synchronous logging (the pre-R24 path) */
extern int acps3_dbg_audio;     /* 0 = skip audiomanager::updateaudio() */
/* W8-R44: 1 = verbose input logging (ACPS3-IN / ACPS3-IE lines), 0 = off. */
extern int acps3_dbg_inlog;
/* W9-R50: 1 = pre-R50 FIFO wrap in ps3gl (full drain per wrap), 0 = default. */
extern int acps3_dbg_fullwrap;
/* W10-R51: minimum on-screen water rectangle, in percent of the screen, before
 * the water reflection pass runs (0 = always run, as before R51). */
extern int acps3_dbg_reflmin;
/* W10-R52: 1 = a frame that cannot be shown waits for a colour buffer instead of
 * re-running the simulation and input for that frame (ps3video_wait_flip_slot). */
extern int acps3_dbg_flipwait;
/* R65: 1 (default) = renderstrips() draws each texture's runs as at most two indexed draws
 * (one GL_TRIANGLES list holding the triangle runs and the strips unrolled, one GL_QUADS list)
 * instead of one draw per run.  0 = the per-run multi-draw path, for an A/B on the same package. */
extern int acps3_dbg_smerge;
/* R67: 1 = one world update per displayed frame: the main loop waits for a free colour buffer first
 * (pumping gets2c meanwhile), instead of updating and then dropping the frame.  Default 0 (the r66 loop);
 * `oneupd=1` in acps3-dbg.cfg turns it on. */
extern int acps3_dbg_oneupd;
#ifdef __cplusplus
extern "C"
#endif
unsigned acps3_logq_dropped_count(void);   /* R71: log lines dropped because the writer queue was full */
extern int acps3_dbg_widx, acps3_dbg_wcheck, acps3_dbg_spumix, acps3_dbg_mdlmerge, acps3_dbg_gputs, acps3_dbg_vmode, acps3_dbg_spuwalk, acps3_dbg_immmerge, acps3_dbg_clrskip, acps3_dbg_rdiag, acps3_rdiag_mode, acps3_dbg_zstats, acps3_dbg_stripsend, acps3_dbg_skysel;
/* r102: rdiag=3 cycles the four stripsend x skysel combinations per ACPS3-GPUP window (mode bit 0 = stripsend, bit 1 = skysel) */
static inline int acps3_stripsend_on(void) { return acps3_dbg_rdiag == 3 ? (acps3_rdiag_mode & 1) : acps3_dbg_rdiag == 2 ? acps3_rdiag_mode == 8 : acps3_dbg_stripsend; }
static inline int acps3_skysel_on(void) { return acps3_dbg_rdiag == 3 ? (acps3_rdiag_mode >> 1) & 1 : acps3_dbg_skysel; }   /* R70: see ps3platform.cpp */
/* W9-R46: 1 = the per-frame ps3gl forensic trace.  Gates ps3gl's report_wanted()
   (src/ps3gl/ps3gl_main.c), which is what prints the big "[ps3gl] frame N: ..."
   lines, collects the vertex bbox in ps3gl_submit() and takes three 1x1
   glReadPixels() samples at the end of the frame.  Those readbacks drain the RSX
   FIFO, which cost a measured 38 ms CPU stall on every frame%60==0 (ACPS3-HITCH
   cpu=38ms fence=0 wrap=0 drain<=1 idle=2).  0 (the default) is normal play:
   none of it runs.  `trace=1` in acps3-dbg.cfg restores exactly the pre-R46
   behaviour.  The ACPS3-WD line is acps3_dbg_wf's, not this one, and stays on. */
extern int acps3_dbg_trace;
/* W8-R26: per-pass split of the frame that was just closed, printed next to the
   video layer's own measurement as ACPS3-HITF.  Defined in src/rendergl.cpp. */
extern void acps3_hitch_dump(unsigned cpu_ms);
extern void acps3_dbg_load(void);

/* W8-R24: closes a main-loop stage for the per-pass frame timing that
   src/rendergl.cpp prints as ACPS3-PASS (300-frame average) and ACPS3-HITP /
   ACPS3-HITW (overrun frames only).  Defined in src/rendergl.cpp.  Stage names:
   "in", "upd", "srv", "audio", "flip", "present", "shot"; anything else lands
   in the "engine" bucket. */
extern void acps3_pass_mark(const char *stage);
#endif

/* "PS3 (PSL1GHT)" on the console, "host check" off-console.  For the boot log. */
extern const char *acps3_platform_name(void);

/* ------------------------------------------------------------------------- */
/* filesystem                                                                 */
/* ------------------------------------------------------------------------- */

/* The directory every relative engine path is rooted at, with a trailing "/".
   Never NULL; falls back to ACPS3_DEFAULT_ROOT even if nothing was found. */
extern const char *acps3_root(void);
extern void acps3_restart_self(void);   /* r103 */

/* Override the root (used by the boot sequence, tests, and any future launcher
   argument).  A trailing "/" is added if missing.  Returns the stored value. */
extern const char *acps3_set_root(const char *root);

/* True for "/..." paths and for the pseudo-schemes the engine passes through
   unmodified ("zip://...", "<decal>..." handled by path()). */
extern bool acps3_is_absolute_path(const char *path);

/* Translate an engine path into a console path.
   - absolute paths and zip:// are copied unchanged;
   - "./foo", "foo/bar" become "<root>/foo", "<root>/foo/bar";
   - ".." components are NOT collapsed (path() in stream.cpp already does that
     for engine paths; the install root is trusted).
   Returns out.  On overflow, out is truncated, NUL-terminated, and a warning is
   logged once.  out must be at least ACPS3_MAXPATH bytes for engine paths. */
extern char *acps3_resolve_path(const char *path, char *out, int outsize);

/* Path-translating wrappers around the libc calls the engine makes with
   relative paths.  ACPS3_PATH_WRAP renames the libc functions to these (see the
   macro block at the bottom of this header), so engine code keeps calling
   fopen()/opendir()/... and gets rooted paths for free. */
extern FILE *acps3_fopen(const char *path, const char *mode);
extern DIR *acps3_opendir(const char *path);
extern int acps3_mkdir(const char *path, int mode);
extern int acps3_rename(const char *from, const char *to);
extern int acps3_stat(const char *path, struct stat *st);
extern int acps3_lstat(const char *path, struct stat *st);
/* access() and remove() cannot be macro-rewritten: the engine has members of
   those names (hashtable::access, vector::remove), so a macro would break
   compilation.  Call these explicitly from any new code that needs them. */
extern int acps3_access(const char *path, int mode);
extern int acps3_remove(const char *path);

/* True if the path exists (replaces the engine's fileexists() host-specific
   branches for code that wants a portable answer). */
extern bool acps3_file_exists(const char *path);

/* Bytes available on the file system that holds `path` (a file or a directory
   inside the install root; the directory part is what is asked about).
   PSL1GHT has no <sys/statvfs.h>, so this wraps lv2 sysFsGetFreeSize().
   Returns -1 when it cannot be determined.  src/stream.cpp uses it for AC's
   50 MB free-space check before it opens a file for writing. */
extern long long acps3_free_bytes(const char *path);

/* ------------------------------------------------------------------------- */
/* timing                                                                     */
/* ------------------------------------------------------------------------- */

/* Monotonic microseconds since boot (PPU timebase, one mftb: no syscall on the
   hot path).  Wraps after ~584 000 years. */
extern unsigned long long acps3_microseconds(void);

/* Free running millisecond counter (the SDL_GetTicks() AC uses on desktop). */
extern unsigned int acps3_millis(void);

/* Sleep, in milliseconds.  usleep() on PSL1GHT, Sleep() in host-check mode. */
extern void acps3_sleep(int ms);

/* ------------------------------------------------------------------------- */
/* logging / diagnostics                                                      */
/* ------------------------------------------------------------------------- */

/* acps3_log_init(true) also tries to bring up the debugnet / UDP debug sink. */
extern void acps3_log_init(bool debugnet);
extern void acps3_log(const char *fmt, ...);
/* Only emitted when acps3_log_init(true) succeeded or ACPS3_DIAG is defined;
   cheap enough to leave in frame code. */
extern void acps3_diag_log(const char *fmt, ...);
extern void acps3_log_shutdown(void);

/* ------------------------------------------------------------------------- */
/* fatal errors, exit                                                         */
/* ------------------------------------------------------------------------- */

/* Print, flush, close the log, sys_process_exit(EXIT_FAILURE).  Never returns.
   The engine's fatal() calls exit(), which runs this via atexit(). */
extern void acps3_fatal(const char *msg);

/* Flush logs and terminate the process through lv2 (sys_process_exit), so the
   XMB gets the process back instead of showing a hung game. */
extern void acps3_exit(int code);

/* ------------------------------------------------------------------------- */
/* networking                                                                 */
/* ------------------------------------------------------------------------- */

/* Load SYSMODULE_NET and netInitialize(); MUST run before ENet creates its
   first socket (see ENet section of docs/server-port.md).  Returns 0 on
   success, the lv2/net error code otherwise.  Idempotent. */
extern int acps3_net_init(void);
extern void acps3_net_shutdown(void);

/* ------------------------------------------------------------------------- */
/* POSIX gaps (-DACPS3_POSIX_SHIMS, implemented in ps3platform.cpp)            */
/* ------------------------------------------------------------------------- */
/*
src/tools.cpp (the pthread branch of AC_USE_SDL_THREADS) calls three functions
newlib on PSL1GHT does not give it.  They are declared here rather than in
tools.cpp so that every translation unit sees one prototype, and they are
plain C++ symbols on purpose: this header is included from C++ only, and the
definitions in ps3platform.cpp are C++.  If a future ps3libraries provides any
of them, build without -DACPS3_POSIX_SHIMS and this block disappears with the
definitions.
*/
#ifdef ACPS3_POSIX_SHIMS
    #include <time.h>
    #include <pthread.h>
    extern int clock_gettime(clockid_t clock, struct timespec *ts);   /* sl_semaphore::timedwait() */
    extern int nanosleep(const struct timespec *req, struct timespec *rem); /* sl_sleep() */
    extern int pthread_setname_np(pthread_t thread, const char *name); /* sl_createthread() */
#endif

/* ------------------------------------------------------------------------- */
/* sysutil / XMB                                                              */
/* ------------------------------------------------------------------------- */

/* Pump the sysutil callback queue.  On the console, XMB "quit" delivers
   SYSUTIL_EXIT_GAME; without a pump the game never sees it and lv2 hangs
   waiting for the event to drain (vendor/samples/xash3d-platform-ps3/sys_ps3.c).
   Call once per frame from any place that is already frame-paced. */
extern void acps3_check_exit_requested(void);
extern bool acps3_exit_was_requested(void);

#ifdef __cplusplus
}
#endif

/* ------------------------------------------------------------------------- */
/* path wrapping                                                              */
/* ------------------------------------------------------------------------- */
/*
ACPS3_PATH_WRAP makes the engine's relative-path libc calls go through this
layer.  It is defined by build/Makefile.ps3 and never set for the host build.
Function-like macros only (so that "struct stat s;" and other declarations are
not rewritten) and only names the engine is known not to use as members or
local variables (checked against the whole tree: hashtable::access and
vector::remove are the reason access()/remove() are left out).

The headers those functions come from are included ABOVE the macros, so the
engine's own later #include <sys/stat.h> etc. are guarded no-ops and cannot be
re-expanded inside declarations.
*/
#if defined(PS3) && defined(ACPS3_PATH_WRAP) && !defined(ACPS3_NO_PATH_WRAP)

    #define fopen(p, m)      acps3_fopen((p), (m))
    #define opendir(p)       acps3_opendir((p))
    #define mkdir(p, m)      acps3_mkdir((p), (m))
    #define rename(a, b)     acps3_rename((a), (b))
    #define stat(p, s)       acps3_stat((p), (s))
    #define lstat(p, s)      acps3_lstat((p), (s))

#endif // PS3 && ACPS3_PATH_WRAP

#endif // ACPS3_PLATFORM_H
