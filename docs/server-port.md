# AC-PS3 server port: platform layer + dedicated server (T06)

Status: **host dedicated server builds, runs and speaks the AC 1300 protocol on
this machine (verified, log below). The PS3 build is written and documented but
not yet executed — the PSL1GHT toolchain was not installed here (T02).**

* Owner: T06 (platform layer + dedicated server). Files: `docs/server-port.md`,
  `src/ps3platform.h`, `src/ps3platform.cpp`, `src/platform.h` (one guarded
  include), `src/main.cpp` (two guarded calls), `build/Makefile.host`,
  `build/Makefile.ps3`, `build/config.mk`, plus host-build scaffolding in
  `build/` (`zlib_compat.c`, `shim/`, `shim-ps3/`, `ps3stub/`,
  `ps3platform_test.cpp`).
* Related: `docs/build-ps3.md` (toolchain), `docs/packaging.md` (install
  layout), `docs/endian-audit.md` (wire/disk byte order).

## 1. Why the dedicated server first

PLAN.md decision A6: the dedicated server needs no renderer, no audio and no
window, so it exercises the parts of the port that are hardest to fake —
big-endian game logic, ENet over the console's sockets, file I/O rooted at a
console path, and threads — with a 20-second feedback loop instead of a
console-flashing one. It also gives the client work a running peer to test
against.

The upstream build already has exactly this configuration: `make server` in
`vendor/AC/source/src/Makefile` compiles **eight** translation units with
`-DSTANDALONE` and links `enet`. Nothing else is needed, which is why the PS3
server is a realistic first milestone (M1) while the client is not.

```
crypto log protocol serverms server stream tools wizard
```

`main()` for that configuration lives in `src/server.cpp` (line ~5020), **not**
in `src/main.cpp` — `main.cpp` is the client. That is why the platform entry
point for PS3 is a wrapper around a renamed `server.cpp` `main()` (§5.8) rather
than a call added to `main.cpp`.

## 2. Host build: what was actually run

Toolchain on the verification machine:

```
$ g++ --version
g++.exe (MinGW-W64 x86_64-ucrt-posix-seh, built by Brecht Sanders, r1) 15.1.0
$ make --version
GNU Make 3.82
```

Two host gaps have to be covered before the upstream server sources compile
here; both are handled **inside `build/` only** (no engine file is edited for
them):

| gap | how it is covered |
|---|---|
| No zlib development package (`/c/mingw64/include/zlib.h` and `libz.a` absent), but `stream.cpp`/`tools.cpp`/`protocol.cpp` need `crc32`, `inflate/deflate`, `uncompress` | `build/Makefile.host` builds zlib into `build/out/libz.a` from a local zlib 1.3.1 source copy (`ZLIB_SRC_DIR`, defaults to the Ghidra copy on this box) and adds the three entry points that copy lacks (`crc32`, `compress*`, `uncompress`) from `build/zlib_compat.c`. `ZLIB_MODE=system` uses a real zlib install instead. |
| No SDL2 development package, but `platform.h` selects `AC_USE_SDL_THREADS` on Win32 even for `STANDALONE`, so `tools.cpp` reaches for `SDL_timer.h`/`SDL_thread.h` and `SDL_*` semaphores/threads | `build/shim/` provides exactly those entry points (`SDL_GetTicks`, `SDL_Delay`, `SDL_CreateSemaphore`, `SDL_SemWait/TryWait/WaitTimeout/Value/Post`, `SDL_CreateThread`, `SDL_WaitThread`, `SDL_ThreadID`) over the Win32 API. The PS3 build does not use this: it takes the pthread branch. |

### 2.1 Build

```
$ make -f build/Makefile.host
C:/mingw64/bin/g++.exe ... -DSTANDALONE ... -c -o build/out/obj/crypto.o build/../src/crypto.cpp
   (x8 engine translation units, x9 ENet C files, x1 shim)
C:/mingw64/bin/gcc.exe -O2 -w -Ibuild/../vendor/AC/source/enet/include -c -o build/out/obj/enet_host.o ...
built build/out/libz.a (zlib mode=bundled)
built build/out/ac_server.exe
```

`build/out/ac_server.exe` is ~809 KB; there are no errors and the only warnings
are the pre-existing upstream ones (`strncpy` truncation in `tools.h`, etc.).

Targets: `all`/`server`, `check` (§2.2), `ps3syntax` (§2.3), `run` (§2.4),
`clean` (removes only this makefile's artifacts — `build/out` is shared with the
other subagents' host builds), `fresh`.

### 2.2 Platform layer test

```
$ make -f build/Makefile.host check
ps3platform host check (host check)
[init]
ACPS3: platform init on host check, build Dec  4 2026 16.18.10
ACPS3: install root = /dev_hdd0/game/ACPS300001/USRDIR/
ACPS3:   config -> MISSING, packages -> MISSING
ACPS3: platform ready
  PASS  acps3_platform_init() succeeds
  ...
[root mapping]
  PASS  relative path is rooted
  PASS  "./" prefix is stripped
  PASS  backslashes become separators
  PASS  absolute path passes through
  PASS  zip:// pseudo-path passes through
  PASS  trailing slash is not doubled
  PASS  over-long path is truncated to the buffer
[wrapped libc calls]
  PASS  acps3_mkdir creates <root>/wrapped
  PASS  acps3_fopen("wrapped/probe.txt", "w") writes under the root
  PASS  acps3_stat reports a regular file
  PASS  readdir shows the file written through the wrapper
  PASS  acps3_rename works across the rooted paths
  PASS  acps3_remove deletes it
[time]
  PASS  50 ms sleep took at least 40 ms
...
30 checks, 0 failures
```

This is not a mock: `src/ps3platform.cpp` is compiled in host-check mode
(`-DACPS3_HOSTCHECK`) and the test drives the real wrappers against a real
temporary directory, so the root mapping and the `fopen`/`opendir`/`stat`/
`rename` rewrites are executed, not just inspected.

### 2.3 PS3 code-path syntax check (no SDK needed)

`build/ps3stub/` holds *fake* PSL1GHT headers (`ppu-types.h`, `ppu-asm.h`,
`sys/systime.h`, `sys/process.h`, `sysmodule/sysmodule.h`, `sysutil/sysutil.h`,
`net/net.h`, and POSIX `sys/socket.h`/`netinet/in.h`/`arpa/inet.h`/`unistd.h`)
so the `#ifdef PS3` code can be type-checked on the host:

```
$ make -f build/Makefile.host ps3syntax
ps3syntax: both PS3 variants (plain, UDP debug sink) parse cleanly
```

This caught two real bugs in the first draft of `ps3platform.cpp`
(`SYS_PROCESS_PARAM` placement, and host-only `_mkdir`/`lstat` branches firing
under `-DPS3`). It does **not** prove the code links or runs on a console: the
real header contents, `-mminimal-toc` codegen and the libraries are still
unverified.

### 2.4 Run

```
$ make -f build/Makefile.host run
starting ac_server.exe in build/out/run (Ctrl-C to stop)
cd build/out/run && ../ac_server.exe
logging started: console(INFO), file(INFO, "logs\serverlog_20261204_16.42.25_local#28763.txt"), syslog(DISABLED), timestamp(DISABLED)
logging local AssaultCube server (version -1302, protocol 1300/104) now..
server is LAN-only - without connection to masterserver
ACTION REQUIRED: you must provide a PRIVATE SERVER KEY via the '-Y' command line argument
LAN-only because no master is given
could not read config file 'config\servervita.cfg'
could not read config file 'config\servervita_bak.cfg'
anticheat: disabled
dedicated server started, waiting for clients...
Ctrl-C to exit
added 44 servermaps
read 0 map rotation entries from 'config\maprot.cfg'
read 0 admin passwords from 'config\serverpwd.cfg'
read 0 (0) blacklist entries from 'config\serverblacklist.cfg', 0 errors
read 3 (3) IP list entries from 'config\geoip.cfg', 0 errors, 0 concatenated
read 0 + 0 entries from nickname blacklist file 'config\nicknameblacklist.cfg', 0 errors
make: *** [run] Error 143            <- 143 = SIGTERM from the 12 s timeout, i.e. it was still serving
```

`added 44 servermaps` means it opened and CRC-checked the 44 `.cgz` packages
through `stream.cpp`'s gzip path — the zlib + file I/O path works.

`run` copies `config/`, `packages/` (49 MB) and `demos/` out of the pristine
`vendor/AC` clone into `build/out/run/` and creates `logs/` (the server writes a
log there but never creates the directory). Nothing under `vendor/` is touched.

### 2.5 Networking proof (ENet + AC 1300 info protocol)

The server binds three UDP sockets and answers a real AC server-info request:

```
$ netstat -ano | grep -E "UDP +0.0.0.0:287[0-9][0-9]"
  UDP    0.0.0.0:28762          *:*      24796     <- LAN info (CUBE_SERVINFO_PORT_LAN)
  UDP    0.0.0.0:28763          *:*      24796     <- game (ENet host)
  UDP    0.0.0.0:28764          *:*      24796     <- server info (port+1)

$ python -c "... sendto(b'\x01\x01\x01\x01', ('127.0.0.1', 28764)) ..."
pong 16 bytes: 0101010180140500000a000006000100
{'protocol': 1300, 'mode': 0, 'players': 0, 'minremain': 10, ...}
```

Decoding the reply with AC's own variable-length int encoding
(`putint`/`getint` in `src/protocol.cpp`: 1 byte if -127..127, else `0x80` + 2
bytes LE, else `0x81` + 4 bytes LE) gives `protocol=1300`, `mode=0` (DM),
`players=0`, `minremain=10`, empty map name and description, `maxclients=6` —
i.e. a PC client's server browser would list this server.

## 3. Platform layer design (`src/ps3platform.*`)

Everything is behind `#ifdef PS3`, so the host build compiles byte-identically to
upstream: `src/platform.h` gained one guarded `#include "ps3platform.h"` at the
very end (after the standard headers, so the path-wrapping macros cannot leak
into system declarations).

### 3.1 Init order

`acps3_platform_init()` is idempotent and does, in this order:

1. `acps3_log_init()` — line-buffered stdout, optional debugnet/UDP sink.
2. `sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, ...)` — XMB quit latch.
3. Root probe (`/dev_hdd0/game/ACPS300001/USRDIR`, then `/app_home`, decided by
   the presence of `config/` *and* `packages/`).
4. Timebase touch (first `sysGetTimebaseFrequency()`).
5. `acps3_net_init()` — `sysModuleLoad(SYSMODULE_NET)` then `netInitialize()`,
   before ENet can create a socket.
6. `atexit(acps3_shutdown)`.

The order and the two "must come first" rules come straight from the sibling
PS3 ports:

* `vendor/samples/xash3d-platform-ps3/sys_ps3.c` — `PS3_Init`:
  `sysUtilRegisterCallback` → `sysModuleLoad(SYSMODULE_NET)` →
  `netInitialize()`, and its hardware finding that `netDeinitialize()` freezes
  shutdown, so `PS3_Shutdown` does **not** call it.
* `vendor/samples/halo-ps3-port/src/ps3_system.c` — "the net module must load
  before netInitialize (ioQuake3-PS3, xashPS3)"; and `find_data_root()`, which
  probes candidate directories by looking for a marker folder.
* `vendor/samples/halo-ps3-port/src/ps3_host.c` — timebase arithmetic and the
  missing `clock_gettime()`.

### 3.2 Entry point (why there is a `main()` here)

`src/server.cpp` owns the dedicated server's `main()` and is not ours to edit
(and should not be: it is upstream code shared with the PC port). The PS3 build
therefore compiles that one file with `-Dmain=acps3_server_main`
(`build/Makefile.ps3`), and `src/ps3platform.cpp` supplies the real entry point
under `#ifdef ACPS3_SERVER_MAIN`:

```c++
int main(int argc, char **argv)
{
    acps3_platform_init();
    ...
    ret = acps3_server_main(argc, argv);   // server.cpp's original main
    acps3_platform_shutdown();
    return ret;
}
```

A constructor (`__attribute__((constructor))`) would have avoided the rename,
and was rejected: the xash3d port records that a constructor-priority
init/exit-chain trick **hung a fresh power-cycle boot** before `PS3_Init` ran,
and says a plain call from inside `main()` is the safe fallback
(`sys_ps3.c`, "Exit-chain probe ... REMOVED 2026-07-28"). The host build does not
use any of this — it links upstream's `main()` untouched.

### 3.3 Filesystem: what the engine expects vs what the console has

The engine opens relative paths everywhere (`fopen("packages/maps/x.cgz")` in
`src/stream.cpp:570`, `fopen("config/…")`, `opendir(packages/maps)`,
`fopen("logs/serverlog_…")`). On a desktop the launcher sets the working
directory; on the console there is no launcher and no writable cwd to rely on.

Decision (A4 in PLAN.md), implemented in three layers so that *unmodified*
engine code works:

1. **`acps3_root()`** — the install directory, `ACPS3_DEFAULT_ROOT`
   (`/dev_hdd0/game/ACPS300001/USRDIR`, matching `docs/packaging.md`) with
   `/app_home` (what PSL1GHT mounts the running app's own directory as) as the
   fallback. A candidate is accepted only if it has **both** `config/` and
   `packages/`, so a half-copied install cannot win.
2. **`acps3_resolve_path()`** — `./packages/x` → `<root>/packages/x`;
   absolute paths and pseudo-path schemes (`zip://`) pass through untouched;
   `\` becomes `/`; overflow truncates safely and logs once. Public so the client
   and `docs/packaging.md` tooling can use it directly.
3. **`ACPS3_PATH_WRAP`** (PS3 build only) — function-like macros in
   `ps3platform.h` rename `fopen`/`opendir`/`mkdir`/`rename`/`stat`/`lstat` to
   `acps3_*` wrappers, so every existing call site in the engine gets a rooted
   path with no edits:

```c++
#define fopen(p, m)   acps3_fopen((p), (m))
#define opendir(p)    acps3_opendir((p))
#define mkdir(p, m)   acps3_mkdir((p), (m))
#define rename(a, b)  acps3_rename((a), (b))
#define stat(p, s)    acps3_stat((p), (s))
#define lstat(p, s)   acps3_lstat((p), (s))
```

Function-like (not object-like) macros on purpose: `struct stat s;` and
`struct stat stat1, stat2;` (`src/stream.cpp:323`, `src/bot/bot_util.cpp:362`)
must not be rewritten, and they are not, because a function-like macro only
expands when followed by `(`. The headers those functions come from are included
*before* the macro block, so the engine's own later `#include <sys/stat.h>` is a
guarded no-op and cannot be expanded inside a declaration.

`access()` and `remove()` are deliberately **not** wrapped: the engine has
members of those names (`hashtable::access` in `src/tools.cpp:961`,
`vector::remove` throughout), and a 2-argument macro would turn
`ht.access(l)` into a compile error. `acps3_access()`/`acps3_remove()` exist for
new code, and the consequence is documented as an open item (§8).

The wrappers' bodies are trivial pass-throughs to libc; the *mapping* is what
`make check` verifies for real.

### 3.4 Timing

AC takes the pthread branch on PS3 and calls `clock_gettime()`/`nanosleep()`;
the client wants `SDL_GetTicks()`; ENet wants its own clock. The layer provides
one source of truth:

* `acps3_microseconds()` — `__gettime()` (one `mftb`, no syscall) and
  `sysGetTimebaseFrequency()` cached once, divided the overflow-safe way
  (`ticks/freq*1e6 + ticks%freq*1e6/freq`, as in
  `halo-ps3-port/src/ps3_host.c`).
* `acps3_millis()`, `acps3_sleep()` (`usleep`, the sleep every reference port
  uses).

### 3.5 Logging, fatal errors, exit, XMB quit

* `acps3_log()`/`acps3_diag_log()` — `vfprintf(stdout)` + `fflush`; stdout is
  set line-buffered because a console crash loses buffered output entirely
  (observed on the host too: piping the server's stdout to a file loses the
  whole boot log if the process is killed).
* Debug channels: `debugnet` when `-DACPS3_HAVE_DEBUGNET` is set, otherwise a
  compile-time UDP sink (`-DACPS3_UDP_LOG_IP=… -DACPS3_UDP_LOG_PORT=…`), the
  pattern from `xash3d-platform-ps3/sys_ps3.c`'s `PS3_Printf`. Off by default
  in release builds.
* `acps3_fatal()` / `acps3_exit()` — flush, shut down, `sys_process_exit()` so
  the XMB gets the process back instead of showing a hung game. Upstream's
  `fatal()` calls `exit()`, which runs our `atexit` hook.
* `acps3_check_exit_requested()` — pumps `sysUtilCheckCallback()` and only then
  quits; the reference port notes that quitting from inside the callback hangs
  lv2 waiting for the event to drain.

### 3.6 POSIX gaps (`-DACPS3_POSIX_SHIMS`)

`src/tools.cpp` (not our file) needs three things newlib-ps3 does not have; the
layer supplies them, and the whole block disappears if a future SDK provides
them:

| function | why |
|---|---|
| `clock_gettime()` | `sl_semaphore::timedwait()`; newlib on PSL1GHT has no POSIX timers — implemented over `sysGetCurrentTime()` exactly as `halo-ps3-port/ps3_host.c` does |
| `sem_timedwait()` | not in pthread-emb-ps3's `semaphore.h`; implemented as a `sem_trywait()` + 1 ms `usleep()` loop, which is fine at AC's millisecond granularity |
| `pthread_setname_np()` | debug nicety only; no-op |

### 3.7 Threads

`platform.h` defines `AC_USE_SDL_THREADS` only when `WIN32`/`__APPLE__` or not
`STANDALONE`; on PS3 (`STANDALONE`, no `WIN32`) `tools.cpp` takes the pthread
branch, so the server needs `pthread-emb-ps3` (linked in `build/Makefile.ps3`)
and **not** SDL. If SDL threads turn out to be the better trade on hardware, add
`-DAC_FORCE_SDL_THREADS` and link SDL2 — no source change required.

## 4. ENet on lv2 sockets

ENet 1.3.6 (bundled, `vendor/AC/source/enet`) is portable C over BSD sockets and
its wire format already uses `ENET_HOST_TO_NET_*`, so **nothing in ENet has to
change** for the big-endian PPU. What it needs from the platform:

1. **`SYSMODULE_NET` + `netInitialize()` before the first `socket()`** — done in
   `acps3_net_init()` (§3.1). `enet_initialize()` in `server.cpp`'s `main()`
   runs after the platform layer's init, and it only zeroes a few counters; the
   socket creation that matters (`enet_host_create` in `initserver`) comes much
   later, so the ordering is safe even though `enet_initialize` is not the
   place we hook.
2. **`ioctl(FIONBIO)`** — used by `unix.c:223` to switch sockets to non-blocking.
   PSL1GHT has no `ioctl`; the equivalent is `setsockopt(fd, SOL_SOCKET,
   SO_NBIO, …)`. `build/shim-ps3/sys/ioctl.h` maps `FIONBIO` to `SO_NBIO` and
   implements `ioctl()` as that `setsockopt` call, following
   `xash3d-platform-ps3/net_ps3.h` ("PSL1GHT has no ioctl(); … exposes
   FIONBIO as setsockopt(SO_NBIO) instead"). It is on the include path with
   `-idirafter`, so a real SDK header wins if one appears.
3. **`gethostbyname()`** — `unix.c` uses it for host resolution; newlib has it.
   (The xash3d port had to shim `getaddrinfo()` because *its* net code called
   it unconditionally; ENet 1.3.6 does not.) PSL1GHT is IPv4-only, and ENet's
   `enet_address_set_host()` is only reached with a non-empty `-i` server IP, so
   a DNS-less server is not a problem.
4. **`select()`** — `enet_sockets_wait_events()` uses it; PSL1GHT's socket layer
   provides `select()`. If it turns out to be missing, `enet_socket_wait()`
   falls back to a poll loop.
5. **`ENetSocket` type** — `int` on POSIX; the engine's `ENET_SOCKET_NULL`
   checks and `ENET_SOCKETSET_*` macros are used as-is.

Also relevant: AC's own "server info" sockets (`serverms.cpp`, ports 28762/28764)
bypass ENet and call `enet_socket_create/bind/send/select` directly, so the same
notes apply to them — that is exactly what the UDP probe in §2.5 exercised.

## 5. Build files

* **`build/config.mk`** — shared settings: source/object lists, `-DSTANDALONE`,
  paths derived from the makefile's own location (so `make -f build/Makefile.host`
  works from any directory), PSL1GHT locations (`$PS3DEV`, `$PSL1GHT`,
  `$PS3LIB`), title id / install dir, elf/self names.
* **`build/Makefile.host`** — verified (§2). Notable details, all learned the
  hard way on this box: `SHELL` must be a real bash for the POSIX recipes;
  `CC`/`CXX`/`AR` need the `$(origin …),default` idiom because make predefines
  them; and the compiler must be given as `C:/mingw64/bin/g++.exe`, because
  GNU make on Windows spawns plain commands itself (no shell) and cannot
  resolve a Unix-style `/c/mingw64/bin/g++`.
* **`build/Makefile.ps3`** — ppu-g++ build following PSL1GHT conventions
  (`$(PS3DEV)/ppu/bin/ppu-g++`, `$(PSL1GHT)/ppu/include`, `$(PS3LIB)/ppu/lib`,
  `make_fself`), `-DPS3 -DSTANDALONE -DACPS3_PATH_WRAP -DACPS3_POSIX_SHIMS
  -DACPS3_SERVER_MAIN`, engine subset + ENet + `ps3platform.cpp`, links
  `-lz -lpng -ljpeg -lvorbisfile -lvorbis -logg -lmbedtls -lmbedcrypto
  -lmbedx509 -lpthread -lnet -lsysutil -lsysmodule -lio -llv2 -lrt -lm`, outputs
  `build/out/ac_server.elf` then `build/out/ac_server.self`. `make -f
  build/Makefile.ps3 -n self` parses and shows every step (§6).

## 6. PS3 build and run instructions (UNVERIFIED)

Prerequisites: PSL1GHT + ps3libraries + pthread-emb-ps3 installed per
`docs/build-ps3.md`, `$PS3DEV` pointing at the install root.

```
$ make -f build/Makefile.ps3 -n self        # what it will run (parses clean here)
$ make -f build/Makefile.ps3                # -> build/out/ac_server.elf + .self
$ make -f build/Makefile.ps3 install-dir    # stage pkg/usrdir/EBOOT.BIN
```

Overrides: `make -f build/Makefile.ps3 PS3DEV=/c/ps3dev PS3LIB=...`.

Install on the console (engine-only distribution, see `docs/packaging.md`):

```
/dev_hdd0/game/ACPS300001/USRDIR/EBOOT.BIN     <- build/out/ac_server.self
/dev_hdd0/game/ACPS300001/USRDIR/config/       <- from the user's own AC 1.3.0.2
/dev_hdd0/game/ACPS300001/USRDIR/packages/     <- ditto
/dev_hdd0/game/ACPS300001/USRDIR/demos/        <- ditto (optional)
```

Then launch from the XMB, or run the `.self` directly in RPCS3
(`%USERPROFILE%\Downloads\rspc3\rpcs3.exe`). Expected boot log (the host
equivalent is in §2.4, prefixed by the platform lines):

```
ACPS3: platform init on PS3 (PSL1GHT), build ...
ACPS3: sysutil callback registered (slot 0)
ACPS3: install root = /dev_hdd0/game/ACPS300001/USRDIR/
ACPS3:   config -> found, packages -> found
ACPS3: timebase: 0 ms since platform init
ACPS3: sysModuleLoad(SYSMODULE_NET) = 0x00000000
ACPS3: netInitialize() = 0
ACPS3: platform ready
ACPS3: dedicated server: args=1, root=..., writable logs go to .../logs/
logging started: ...
dedicated server started, waiting for clients...
```

Ports on the console: 28762 (LAN info), 28763 (game), 28764 (server info).

**Verification status: none of the commands in §6 have been executed.** What is
known: the source-level PS3 paths type-check (§2.3), the object list is the one
that builds and runs on the host (§2.1), and the ENet/socket/threads reasoning
is grounded in two shipped PS3 ports.

## 7. Open items

Engine / other owners (not editable by T06):

1. **`src/tools.cpp` includes `<sys/shm.h>`** in the pthread branch (line ~719)
   for SysV shared memory that only the Linux build ever used; nothing in the
   branch calls `shm*`. The PS3 build papers over it with
   `build/shim-ps3/sys/shm.h` (empty). Proper fix: guard the include with
   `#ifndef PS3`.
2. **`sem_timedwait`/`pthread_setname_np`/`clock_gettime`** are supplied by
   `ps3platform.cpp` under `-DACPS3_POSIX_SHIMS`; if pthread-emb-ps3 already
   provides any of them, drop the define (duplicate definitions otherwise).
   Verify against the installed headers once T02 lands the toolchain.
3. **File-system thread safety**: `halo-ps3-port/src/ps3_host.c` reports that
   newlib's file calls on PSL1GHT are not thread-safe and uses the lv2 `sysFs*`
   family instead. `src/server.cpp` runs `readmapsthread`,
   `readserverconfigsthread` and `demoworkerthread` concurrently with the main
   thread, all doing `fopen`. If maps/configs fail to load on hardware with
   otherwise correct paths, this is the first suspect: serialize the wrappers
   (a single mutex inside `acps3_fopen`) or move to lv2 calls.
4. **`access()`/`remove()` are not path-wrapped** (§3.3), so `fileexists()`
   (`src/stream.cpp:117`) and the demo rotate/backup code
   (`stream.cpp:487,494,1130`) see console paths they cannot resolve. A
   `stream.cpp` change (`fileexists` → `acps3_access`, or a `PS3` branch) is the
   clean fix; `acps3_access()`/`acps3_remove()` are ready for it.
5. **`acps3_check_exit_requested()` has no caller** in the dedicated-server
   path: the pump would have to run from `serverslice()`'s loop in
   `src/server.cpp`, which T06 does not own. Consequence on hardware: XMB "quit"
   is latched but not acted on for a dedicated server (it is for the client,
   which calls it from its frame loop once integrated).
6. `SYSMODULE_NETCTL` is not loaded (only `SYSMODULE_NET`, as in xash3d). The
   halo port loads it for internet play; add it if master-server registration
   needs it.

PS3 build (needs the toolchain):

7. Library names/order in `build/Makefile.ps3` are guessed from ps3libraries'
   component list — verify `-lmbedtls`, `-lpng`, `-lrt` and whether
   pthread-emb-ps3 installs `libpthread.a` under that name.
8. `build/shim-ps3/sys/ioctl.h` and `sys/shm.h` assume PSL1GHT lacks those
   headers; re-check against the installed SDK (they are `-idirafter`, so a real
   header wins, but a *partial* real header would break).
9. `-mminimal-toc` and `-O2` for a 5000-line `server.cpp` are a starting guess;
   a `-O0 -g` variant with the UDP debug sink is the recommended first
   bring-up configuration.
10. RPCS3 run, then hardware: what the log above should look like, and where to
    look if it does not (net module load, then `netInitialize`, then the root
    probe — each logs before it can fail).

Host build:

11. The host build compiles whatever state `src/` is in. It currently contains
    the other subagents' in-progress edits (`protocol.cpp`, `tools.cpp`,
    `worldio.cpp`, …); a T03 change that breaks the server subset will break
    this build too, which is the point of keeping it.
12. `build/Makefile.host` uses a Ghidra-shipped zlib source copy as its default
    `ZLIB_SRC_DIR` because this machine has no zlib-dev. On any other machine
    use `ZLIB_MODE=system` (or point `ZLIB_SRC_DIR` at a zlib tree).
