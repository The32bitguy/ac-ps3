# AC-PS3 server port: platform layer + dedicated server

Status (**M1 exit criterion met**): the dedicated server **cross-builds and links
for the PS3** with `ppu-g++` 13.2.0 and signs to a SELF —

```
build/out/ps3/ac_server.elf    4 818 688 bytes   elf64-powerpc, 0 undefined symbols
build/out/ps3/ac_server.self   4 821 120 bytes   "SCE\0" fake-signed SELF
build/out/ps3/lib/libenet.a      391 420 bytes   ENet 1.3.6 + LV2 host layer
```

— and the host server still builds, runs, loads 44 maps and answers the AC 1300
protocol. What has **not** been done: run the `.self` (RPCS3 bring-up is a
separate work item, and the emulator is blocked on an unrelated
`vcruntime140.dll` modal on this machine; hardware is not available). The boot
log §6.3 predicts is the host log in §2.4 behind the platform lines.

* Owners: T06 (wave 1: platform layer, host server) and W2-B (wave 2: the PS3
  cross-build, the ENet LV2 host layer, the leftover endian/fs fixes).
  Files: `docs/server-port.md`, `src/ps3platform.*`, `src/platform.h` (one
  guarded include), `src/main.cpp` (two guarded calls), `build/Makefile.host`,
  `build/Makefile.ps3`, `build/config.mk`, `build/shim-ps3/syslog.h`,
  `scripts/enet-ps3-compat/**`, plus host-build scaffolding in `build/`
  (`zlib_compat.c`, `shim/`, `ps3stub/`, `ps3platform_test.cpp`).
  Wave-2 also touched four engine files to fix endian/portability bugs:
  `src/tools.cpp`, `src/stream.cpp`, `src/server.cpp`,
  `src/bot/bot_waypoint.cpp`, `src/serverfiles.h`.
* Related: `docs/build-ps3.md` (toolchain), `docs/packaging.md` (install
  layout), `docs/endian-audit.md` (wire/disk byte order, and the fixes appended
  by W2-B), `scripts/enet-ps3-compat/README.md` (the ENet overlay).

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
`ht.access(l)` into a compile error. Because those two *are* needed with rooted
paths, `src/stream.cpp` now calls the wrappers through two aliases of its own
instead of the macro layer:

```c++
#ifdef PS3
    #define acstream_access(p, m) acps3_access((p), (m))
    #define acstream_remove(p)    acps3_remove((p))
#else
    #define acstream_access(p, m) access((p), (m))
    #define acstream_remove(p)    remove((p))
#endif
```

used at the four sites that need it — `fileexists()` (`stream.cpp:131`),
`delfile()` (501), `backup()` (508) and `filerotate()` (1145). On the host the
substitution is the plain libc call, so nothing changes off-console; the two
vector-style uses of the same *names* (`subdirs.remove(i)`,
`files.remove(i)`) are untouched, which is exactly why a macro could not be used.

Paths are not the only thing `src/stream.cpp` wanted from POSIX: `filestream::open`
refuses to open a file for writing when the volume has less than 50 MB free, via
`fstatvfs()`, and **newlib on PSL1GHT has no `<sys/statvfs.h>`**. The PS3 branch
asks the platform layer instead (`acps3_free_bytes()`); because the lv2 call
behind statvfs (`sysFsGetFreeSize`) is declared by the SDK but implemented by
**no library** in it, that helper currently answers "unknown" and the write is
allowed (`docs/endian-audit.md` §A.4, open item 2).

The wrappers' bodies are otherwise pass-throughs to libc; the *mapping* is what
`make check` verifies for real.

**Thread safety — decided and implemented.** `src/server.cpp` runs
`readmapsthread`, `readserverconfigsthread` and `demoworkerthread` while the main
thread is serving, so the wrappers are entered from four threads at once, and
`vendor/samples/halo-ps3-port/src/ps3_host.c` records that newlib's file calls
are not safe against concurrent *table* updates on PSL1GHT. One
`pthread_mutex_t` (`acps3_fs_mutex`, `PTHREAD_MUTEX_INITIALIZER`, so no init
order problem) now serialises each wrapper body. What that does **not** cover:
the engine's own read/write calls on a `FILE *` it already holds. newlib locks
per FILE, so different files from different threads are fine; the same `FILE`
from two threads is not, and never was in upstream AC either. Moving to the lv2
`sysFs*` family would remove the question entirely, at the cost of rewriting
every stream in the engine — not warranted before the server has run on
hardware.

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

## 4. ENet on LV2 sockets: what the bundled ENet actually needs

ENet 1.3.6 (`vendor/AC/source/enet`, a copy that may not be edited) is portable C
over BSD sockets, and its wire format already uses `ENET_HOST_TO_NET_*`, so
**nothing in ENet changes** for the big-endian PPU. The assumptions behind that
sentence were checked against the installed SDK rather than another port's
notes, with `scripts/enet-ps3-compat/check-headers.sh`; the overlay that acts on
them is `scripts/enet-ps3-compat/` (README there). `build/Makefile.ps3` compiles
ENet with the overlay's include path first and with ten `-D` redirects, and
archives the result as `build/out/ps3/lib/libenet.a`, which the server links.
**ENet builds with zero warnings.**

What already works, contrary to the wave-1 estimate:

| item | reality in `/opt/ps3dev` |
|---|---|
| `<arpa/inet.h>` | **exists**; declares `inet_addr/aton/ntoa/ntop/pton`, defines `htons/htonl/ntohs/ntohl` as the identity (correct: network order *is* big-endian, the PPU is big-endian) |
| `inet_pton`/`inet_ntop` | exported by `libnet.a` as LV2 imports — no replacement needed |
| `gethostbyname`/`gethostbyaddr`, `socket`, `bind`, `connect`, `select`, `setsockopt`, `poll`, `send`, `recv`, `sendto`, `recvfrom` | all in `libnet.a` |
| `getifaddrs`/`SIOCGIFCONF` | indeed absent — but **ENet 1.3.6 never calls them** (that was an assumption in the wave-1 notes); the only consumer of a local IP is AC's own master/LAN code |
| `netInitialize()` | still required before the first `socket()`, done in `acps3_net_init()` (§3.1) |

What genuinely had to be bridged (each one cost a link or a runtime failure):

1. **`sendmsg`/`recvmsg` do not exist.** `<net/socket.h>` declares them, but no
   library in the SDK defines them (`libnet.a` exports `netSendMsg`/`netRecvMsg`
   instead) and ENet delivers *only* through `sendmsg`. Linked without the
   wrapper: `undefined reference to sendmsg`. The overlay's wrappers call the
   LV2 pair through `struct net_msghdr`, whose identity with `struct msghdr`
   (48 bytes, same field offsets on the 64-bit PPU) is enforced by compile-time
   assertions in `enet_host_backend.c`.
2. **`sin_len` must be set.** PSL1GHT's `struct sockaddr_in` is BSD-shaped
   (`u8 sin_len` first, `sin_family` at offset 1, `sizeof == 16`) and LV2 fails
   an address whose `sin_len` is 0 — `ENOENT` from `sendto`, recorded on
   hardware in `vendor/samples/halo-ps3-port/src/ps3_net.c` and
   `vendor/samples/xash3d-platform-ps3/net_ps3.h`. ENet memsets its `sockaddr_in`
   and sets only family/port/address, so every `bind`/`connect`/`send` would
   have failed on a console. The wrappers set it.
3. **A socket is not closed with `close()`.** `libnet.a` has `netClose`
   (a.k.a. `closesocket`), not `close`; `enet_socket_destroy` would have leaked
   the descriptor (and newlib's `close` is not the socket path).
4. **Socket errors are not in `errno`.** LV2 keeps a per-thread `net_errno`;
   ENet branches on `errno == EWOULDBLOCK` (`enet_socket_send`) and
   `== EINPROGRESS` (`enet_socket_connect`). Without the translation a
   would-block send looks like a fatal error. Every wrapper now maps
   `net_errno` → `errno` (`ENet`'s two cases included).
5. **`ioctl(FIONBIO)`** — no `<sys/ioctl.h>` at all; `enet_socket_set_option`
   switches non-blocking with it. Implemented as
   `setsockopt(fd, SOL_SOCKET, SO_NBIO, …)`, the xash3d pattern.
6. **The local address has no `getifaddrs`.** `enet_ps3_local_ip()` asks netCtl
   (`NET_CTL_INFO_IP_ADDRESS`) when `libnetctl.a` is linked and falls back to
   loopback otherwise; `SYSMODULE_NETCTL` still has to be loaded before that
   works on hardware (open item, §7).

Also relevant: AC's own server-info sockets (`serverms.cpp`, ports 28762/28764)
bypass ENet and call `enet_socket_create/bind/send/select` directly, so every
item above applies to them too — that is exactly what the host UDP probe in §2.5
exercises.

Verify the overlay itself at any time:

```
$ scripts/wsl.sh scripts/enet-ps3-compat/check-headers.sh   # every fact above
$ bash scripts/enet-ps3-compat/run-host-test.sh             # 43 checks, 0 failures
```

## 5. Build files

* **`build/config.mk`** — shared settings: source/object lists, `-DSTANDALONE`,
  paths derived from the makefile's own location (so `make -f
  build/Makefile.host` works from any directory), the PSL1GHT locations the
  prebuilt SDK in the `ps3dev` WSL distro actually has (`PS3DEV=/opt/ps3dev`,
  `PSL1GHT=$PS3DEV`, `PS3LIB=$PS3DEV/portlibs/ppu`), title id / install dir,
  and the elf/self names under `build/out/ps3/`.
* **`build/Makefile.host`** — verified (§2). Notable details, all learned the
  hard way on this box: `SHELL` must be a real bash for the POSIX recipes;
  `CC`/`CXX`/`AR` need the `$(origin …),default` idiom because make predefines
  them; and the compiler must be given as `C:/mingw64/bin/g++.exe`, because
  GNU make on Windows spawns plain commands itself (no shell) and cannot
  resolve a Unix-style `/c/mingw64/bin/g++`.
* **`build/Makefile.ps3`** — **verified** (§6). ppu-g++/ppu-gcc from
  `$(PS3DEV)/ppu/bin`, `-mcpu=cell -m64 -mminimal-toc -O2 -g`, `-std=gnu++11
  -Wno-register` (the engine is C++03 with a couple of C++11 extensions; the
  default gnu++17 of ppu-g++ 13 trips over PSL1GHT's own `ppu-asm.h`),
  `-fsigned-char` as upstream requires, and
  `-DPS3 -DSTANDALONE -DACPS3_PATH_WRAP -DACPS3_POSIX_SHIMS -DACPS3_SERVER_MAIN
  -DACPS3_SYSLOG_STUBS`. It **exports `PS3DEV`/`PSL1GHT`/`PS3LIBRARIES`**, which
  PSL1GHT's GCC specs read from the environment at link time (`ppu-g++` stops
  with `fatal error: environment variable 'PSL1GHT' not defined` otherwise), so
  no `source scripts/ps3dev-env.sh` is needed first.
  Targets: `all`/`self`, `elf`, `enet` (libenet.a alone), `info`, `clean`,
  `install-dir`, `hosttest` (the ENet backend's host test), `compat-check`
  (what the SDK provides) and `botcheck` (compiles `src/bot/bot_waypoint.cpp` in
  the *client* configuration, which the server build cannot include — §5.1).

### 5.1 Why `src/bot/*.cpp` is not part of the server, and how it is checked

The wave-2 dispatch for this task said to add `src/bot/*.cpp` to the server's
translation units. That is not possible, and the reason is upstream's design:
`src/bot/bot.h:148` declares `botent *m_pMyEnt`, and `botent` is defined in
`src/clientgame.cpp` — the bot AI is host-side game code that runs inside the
client, not in the dedicated server. Compile it with `-DSTANDALONE` and it stops
at `error: 'botent' does not name a type` before it reaches anything else.
Upstream's `make server` omits `bot/` for exactly this reason.

`src/bot/bot_waypoint.cpp` still had a real big-endian bug (§A.2 of
`docs/endian-audit.md`), so it is compile-checked with the real PPU compiler in
the configuration it *is* built in:

```
$ scripts/wsl.sh -c 'make -f build/Makefile.ps3 botcheck'
check build/../src/bot/bot_waypoint.cpp
botcheck: client-only sources compile for the PPU
```

## 6. PS3 build and run instructions (VERIFIED)

Prerequisites: the PSL1GHT + ps3libraries SDK, which on this machine is the
prebuilt `ps3dev` tree inside the WSL2 distro of the same name
(`/opt/ps3dev`, `ppu-gcc` 13.2.0). From Git Bash everything goes through
`scripts/wsl.sh`.

### 6.1 Build

```
$ scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'
...
built build/out/ps3/lib/libenet.a
built build/out/ps3/ac_server.elf
/opt/ps3dev/bin/fself build/out/ps3/ac_server.elf build/out/ps3/ac_server.self
built build/out/ps3/ac_server.self
```

A clean build is 9 engine/platform objects + 10 ENet objects (9 C files + the
LV2 host layer), and its whole output is the four lines above: **one warning**,
`protocol.cpp:539` (`operator delete` on a `new char[]` — an upstream bug, see
§7 item 1), nothing else. `libenet.a` (the object ENet was asked to be
warning-free) is silent.

```
$ scripts/wsl.sh -c 'make -f build/Makefile.ps3 info'
PS3DEV   = /opt/ps3dev
PSL1GHT  = /opt/ps3dev
PS3LIB   = /opt/ps3dev/portlibs/ppu
compilers= /opt/ps3dev/ppu/bin/ppu-g++ / /opt/ps3dev/ppu/bin/ppu-gcc
ppu-g++ (GCC) 13.2.0
ELF      = build/out/ps3/ac_server.elf
SELF     = build/out/ps3/ac_server.self
```

Overrides for another SDK tree: `make -f build/Makefile.ps3 PS3DEV=… PSL1GHT=…
PS3LIB=…`.

### 6.2 What came out (this build)

```
$ ls -l build/out/ps3/ac_server.elf build/out/ps3/ac_server.self \
         build/out/ps3/lib/libenet.a
-rwxr-xr-x 4818688  build/out/ps3/ac_server.elf
-rwxr-xr-x 4821120  build/out/ps3/ac_server.self
-rwxr-xr-x  391420  build/out/ps3/lib/libenet.a

$ sha256sum build/out/ps3/lib/libenet.a            # the one hash that is stable
a6569ce7907f308f5f12580de57ef71e45101a231beeb21ede0e2977ce960e57  build/out/ps3/lib/libenet.a

$ ppu-objdump -p build/out/ps3/ac_server.elf | head -4
build/out/ps3/ac_server.elf:     file format elf64-powerpc

Program Header:
    LOAD off 0x0000000000000000 vaddr 0x0000000000010000 paddr 0x0000000000010000 …

$ ppu-nm -u build/out/ps3/ac_server.elf | wc -l
0                                    # nothing left to resolve

$ head -c 8 build/out/ps3/ac_server.self | od -A n -t x1
 53 43 45 00 00 00 00 02            # "SCE" + SELF header, fself output
```

`build/out/ps3/ac_server.elf` is a 64-bit big-endian PowerPC ELF (the two
`--flags 400000/600000` LOAD segments and the `.[unresolved]`-free symbol table
are the PSL1GHT layout). On reproducibility: `libenet.a` **is** byte-reproducible (built with `ppu-ar
rcsD`, i.e. without member timestamps), so its hash above is worth comparing.
The `.elf` and `.self` hashes are not printed for that reason: `fself` adds
fresh padding to the SELF on every run, and the ELF carries `-g` line
information from every compiled source, so any other wave-2 edit to `src/`
moves both. Build twice from an unchanged tree and compare the `.elf`.

Install on the console (engine-only distribution, see `docs/packaging.md`):

```
/dev_hdd0/game/ACPS300001/PS3_GAME/USRDIR/EBOOT.BIN     <- build/out/ps3/ac_server.self
/dev_hdd0/game/ACPS300001/USRDIR/config/       <- from the user's own AC 1.3.0.2
/dev_hdd0/game/ACPS300001/USRDIR/packages/     <- ditto
/dev_hdd0/game/ACPS300001/USRDIR/demos/        <- ditto (optional)
```

`make -f build/Makefile.ps3 install-dir` stages that layout in
`build/out/ps3/pkg/usrdir/`.

### 6.3 Expected boot log (not yet observed on hardware)

The host log in §2.4, prefixed by the platform lines; every line below is
emitted before the call it reports can fail, so a log that stops tells you where:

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
logging started: console(INFO), file(INFO, "..."), syslog(INFO), timestamp(DISABLED)
ACPS3: syslog output is discarded (a PS3 runs no syslogd) - use the console/file log targets ...
dedicated server started, waiting for clients...
```

Ports on the console: 28762 (LAN info), 28763 (game), 28764 (server info).

**Verification status: the link and the signing are verified; running it is
not.** First suspects if it does not come up, in order: the load address of the
`.self` (RPCS3/the console reject an ELF linked for the wrong base), the install
root probe (it logs `config -> MISSING` when the media is not under the path),
`netInitialize()` (returns non-zero when `SYSMODULE_NET` did not load) and the
`sin_len` path in ENet (§4 item 2, only reachable once a client talks to it).

## 7. Open items

Closed by the wave-2 cross-build (kept here because the reasons are the useful
part):

| was | now |
|---|---|
| `src/tools.cpp` included `<sys/shm.h>` behind a shim | guarded with `#ifndef PS3` in `tools.cpp`; no `shm*` call exists in the tree, so nothing was lost |
| `clock_gettime`/`sem_timedwait`/`pthread_setname_np` shims might clash | still needed: newlib-ps3 has none of the three, and it also has **no `nanosleep`** (added). Declared in `ps3platform.h` so every TU sees one prototype |
| `access()`/`remove()` unresolved on console paths (§3.3) | `src/stream.cpp` calls `acps3_access()`/`acps3_remove()` through two aliases |
| file-system thread safety "first suspect" | one mutex serialises the wrappers (§3.3) |
| `build/shim-ps3/sys/ioctl.h` unverified | not needed any more for ENet (the overlay owns it); the SDK indeed has no `<sys/ioctl.h>` |
| library names/order guessed | verified — `-lz -lpthread -lnetctl -lnet -lsysutil -lsysmodule -lio -llv2 -lrt -lm`, and `libpthread.a` is `pthread-emb-ps3` under that name |
| `-mminimal-toc`/`-O2` guessed | both work as they are; the link has 0 unresolved symbols |
| `SYSMODULE_NETCTL` not loaded | still not loaded; it is only needed by `enet_ps3_local_ip()` (see below) |
| shm.h/statvfs/`syslog.h`/`lstat`/`sys_process_exit` mismatches | all found by the first real compile, all fixed (§8) |

Still open:

1. **Upstream bug, not ours:** `src/protocol.cpp:539` (`gmode_parse`) calls
   `delete buf` on a pointer from `newstring()` (`new char[]`); ppu-g++
   reports `-Wmismatched-new-delete`. It is the only warning the PS3 build
   emits. Owner: whoever holds `src/protocol.cpp` (T03/W2-*), not the platform
   layer.
2. **No free-space check on the console** — `acps3_free_bytes()` returns -1
   because `sysFsGetFreeSize()` is declared by `<lv2/sysfs.h>` but implemented
   by no library in this SDK. `src/stream.cpp` therefore lets a write proceed;
   a full disk fails at the write. Fix when an SDK ships the symbol:
   `-DACPS3_HAVE_FS_FREESIZE`.
3. **`acps3_check_exit_requested()` has no caller** in the dedicated-server
   path: the pump belongs in `serverslice()`'s loop in `src/server.cpp` (which
   the platform layer does not own). Consequence on hardware: XMB "quit" is
   latched but not acted on for a dedicated server (the client does call it from
   its frame loop once integrated). Concretely: `server.cpp`'s main loop would
   need one `#ifdef PS3 acps3_check_exit_requested(); #endif` per frame.
4. **`SYSMODULE_NETCTL` is not loaded**, so `enet_ps3_local_ip()` falls back to
   loopback on hardware. Only matters if AC's LAN/master announcement needs the
   console's own address (`src/serverms.cpp`). Loading it is a one-line addition
   in `acps3_platform_init()` next to `SYSMODULE_NET`, and `libnetctl.a` is
   already linked.
5. **Nothing has run on a console or in RPCS3 yet**: link + signing verified,
   execution not. See §6.3 for the order in which the boot log narrows it down.
6. **`build/shim-ps3/sys/shm.h`** is now dead (tools.cpp no longer includes
   `<sys/shm.h>` under PS3) and could be deleted; it is harmless because it is
   only reachable through `-idirafter`.
7. **`-O0 -g` bring-up variant** was recommended in wave 1 and is still the
   better first configuration on hardware (`make -f build/Makefile.ps3
   PS3_OPT='-O0 -g'`), together with the UDP debug sink
   (`PS3_DEFINES+='-DACPS3_UDP_LOG_IP="192.168.1.10" -DACPS3_UDP_LOG_PORT=18194'`).

Host build:

8. The host build compiles whatever state `src/` is in, including other
   subagents' in-progress edits; a change that breaks the server subset breaks
   this build too, which is the point of keeping it.
9. `build/Makefile.host` uses a Ghidra-shipped zlib source copy as its default
   `ZLIB_SRC_DIR` because this machine has no zlib-dev. On any other machine use
   `ZLIB_MODE=system` (or point `ZLIB_SRC_DIR` at a zlib tree).

## 8. What the first real cross-build changed

Every entry below was found by compiling, not by reading, and is the reason the
build now links. Kept as a log so the next PS3 build of this engine starts from
the right assumptions.

| # | symptom | cause | fix |
|---|---|---|---|
| 1 | `fatal error: syslog.h: No such file or directory` | `src/log.cpp` takes its unix branch on PS3 (`AC_USE_SYSLOG`) and PSL1GHT has no `<syslog.h>` | `build/shim-ps3/syslog.h` (constants + prototypes) + no-op `openlog/syslog/closelog` in `ps3platform.cpp` under `-DACPS3_SYSLOG_STUBS`, which log one "discarded" line so nobody hunts a missing log |
| 2 | `fatal error: sys/statvfs.h: …` | `src/stream.cpp`'s 50 MB free-space check uses `fstatvfs()` | `PS3` branch calling `acps3_free_bytes()` (lv2 `sysFsGetFreeSize`, which turns out to be unimplemented — see §7 item 2) |
| 3 | `'clock_gettime' was not declared in this scope` (+ `pthread_setname_np`, then `nanosleep`) | the shims existed but were declared nowhere the engine could see; `nanosleep` did not exist at all | declared in `ps3platform.h` under `-DACPS3_POSIX_SHIMS`, `nanosleep()` added over `usleep()` |
| 4 | `'lstat' was not declared` | newlib-ps3 has no `lstat` | `acps3_lstat()` uses `stat()` under PS3 (console fs has no symlinks) |
| 5 | `'sys_process_exit' was not declared` | the name is `sysProcessExit` (`lv2/process.h`); the wave-1 *stub* header had the wrong name, which is why this survived until the real SDK | `ps3platform.cpp` uses `sysProcessExit()`; `build/ps3stub/sys/process.h` corrected so `make ps3syntax` checks reality |
| 6 | `fatal error: environment variable 'PSL1GHT' not defined` (at link) | PSL1GHT's GCC specs read `$PSL1GHT` from the environment | `build/Makefile.ps3` `export`s `PS3DEV`/`PSL1GHT`/`PS3LIBRARIES` |
| 7 | `undefined reference to sendmsg` / `recvmsg` | declared but implemented by no library; ENet delivers through them | ENet overlay wrappers over `netSendMsg`/`netRecvMsg` (§4) |
| 8 | `undefined reference to nanosleep` | no `nanosleep` in newlib-ps3 | shim over `usleep()` (§8 row 3) |
| 9 | `undefined reference to sysFsGetFreeSize` | declared in `<lv2/sysfs.h>`, implemented nowhere | branch compiled out; documented (§7 item 2) |
| 10 | `ISO C++17 does not allow 'register'` (warning, from `ppu-asm.h`) | ppu-g++ 13 defaults to gnu++17; PSL1GHT's headers are gnu89/03-era | `-std=gnu++11 -Wno-register` |
| 11 | `libenet.a` compiled with implicit declarations of `inet_aton`/`inet_ntoa` | the wave-1 `arpa/inet.h` shadowed the SDK header and declared nothing | overlay forwards to the real header (`include_next`) |
| 12 | `htons()` would have byte-swapped every port | the wave-1 overlay mapped the four macros to `bswap16/32`, which is a *swap* on a big-endian host | overlay uses the SDK's identity macros; `enet_ps3_byteorder.h` reproduces the correct semantics for other hosts and is host-tested |

## 9. Security hardening (wave 4)

The Sunfire review of waves 1+2 (`.sunfire/runs/20261204-183634-106a89/report.md`)
found four pre-existing parser bugs in the server's untrusted-input paths. They
are fixed in this wave; `docs/security-hardening.md` has the finding → fix → test
table and the full evidence. Summary for the server half:

| Finding | Where | Fix (behaviour on a hostile input) |
|---|---|---|
| 12 HIGH — heap OOB write, case-255 run | `src/serverfiles.h` `servermap::load()` | `rlerunextend()` bounds every run against `ee` (= end of the layout buffer, which is exactly the `FLOORPLANBUFSIZE` allocation at `sfactor` 10); a run that does not fit aborts the load with `map file broken: run-length block overflows the map layout`. A client `SV_SENDMAP` upload can no longer corrupt the heap. |
| 19 LOW — unbounded `sscanf("%s")` | `src/server.cpp` `processmasterinput()` | first token copied with `firsttoken(args, val, sizeof(val))` (truncates at 259 chars) instead of an unbounded `%s`; a 5000-character line off the master socket can no longer smash the stack. |
| 18 LOW — demo playback traversal | `src/server.cpp` `setupdemoplayback()` + `SV_CALLVOTE` | demo vote names are stripped with `behindpath()` where they are filtered, and playback refuses any name that fails `safeplainfilename()` (`cannot play demo: illegal demo name`). No path outside `demos/` is opened. |
| 12b HIGH — the same RLE pattern *client side* | `src/worldio.cpp` `rldecodecubes()` | same guard; a hostile `.cgz` cannot write past the client's cube array. |

The dedicated server was re-run after the change: it still **adds all 44 shipped
servermaps** (i.e. every `.cgz` still parses through the bounded loop) and starts
normally on `-f28770` — see §5.1 of `docs/security-hardening.md` for the log.

Two notes for the platform layer, neither a defect of it:

1. `cl_safemapcfg` (PS3 default 1) is a *client* cvar in `src/worldio.cpp`; the
   dedicated server loads maps with `servermap::load()`, which never executes map
   cubescript, so the server is unaffected by the gate. The map `.cfg` a client
   receives is still downloaded (that is protocol), only its execution is gated.
2. The PS3 server's map loading is byte-for-byte the host code path here, so the
   PPU inherits the same bound: `ppu-g++ -fsyntax-only` of `src/server.cpp` in the
   dedicated-server configuration passes (evidence in
   `docs/security-hardening.md` §5.5).

## 10. Runtime bring-up on RPCS3: the eight bugs between "banner" and "serving" (W5-A)

Wave 4 got the SELF to print its banner and bind UDP 28762-64 and then stop at the
third `pthread_create()` in `src/server.cpp`. That was **not** one bug but eight,
each hidden behind the previous one. All eight are fixed now (files:
`src/tools.cpp`, `src/tools.h`, `src/server.cpp`, `build/Makefile.ps3`); the guest
creates all four threads, enters `for(;;) serverslice(5)`, binds 28762-64 and
answers a host info probe with a valid protocol-1300 pong (§10.4). Items 1-5 are
the table below, 6-8 are in §10.3.

| # | symptom (RPCS3) | cause | fix |
|---|---|---|---|
| 1 | `pthread_create()` for the 2nd/3rd engine thread never returned although the child thread was already running; one guest thread spun in `sys_semaphore_trywait` + `sys_ppu_thread_get_value` + `sys_ppu_thread_yield` at ~4.3 M syscalls/s | PSL1GHT's pthread-emb-ps3 has no blocking LV2 wait behind `sem_wait()`: it polls. AC's `readmapsthread` and `logworkerthread` both park in `sl_semaphore::wait()` (a 0-count semaphore), so two threads burned the PPU | `sl_semaphore::wait()` on PS3 is now `sem_trywait()` + `sl_sleep(1)` (`src/tools.cpp`) - same semantics, no spin. `pthread_attr_*` cannot help: `pte_osThreadCreate` hardcodes priority 3071 and a 64 KB stack (`li r6,3071`, `li r7,0x10000` in the disassembly; RPCS3 logs `prio=3071, stacksize=0x10000`) |
| 2 | `VM: Access violation writing location 0x1809eea8` the moment the loop started - i.e. `&sockset + 128 MB` | PSL1GHT tags socket handles with `SOCKET_FD_MASK` (`0x40000000`, `<net/socket.h>`), and its `fd_set` is a bitmap of **32-bit** words, while newlib's `FD_SET()` indexes by `__fd_mask == long` (**64-bit**, and the bit then lands in the wrong 32-bit word on a big-endian PPU) | `FD_SET`/`FD_ISSET`/`FD_CLEAR` are redefined for the PS3 build (`src/tools.h`) to `acps3_fdset_*()` (`src/tools.cpp`): mask the handle, 32-bit words, bounds-checked |
| 3 | `sys_net_bnet_recvmsg(s=1073741850, ...)` then `VM: Access violation reading location 0xd4100130` | ENet's LV2 overlay hands `netRecvMsg()`/`netSendMsg()` the *tagged* handle and a `struct msghdr` with 64-bit pointers, where lv2 wants its own `struct net_msghdr` with 32-bit addresses | `sendmsg`/`recvmsg`/`close` are redirected (`build/Makefile.ps3`) to `acps3_sendmsg()`/`acps3_recvmsg()`/`acps3_socketclose()` (`src/tools.cpp`): strip the tag, use `sendto()`/`recvfrom()` for the single-iovec case every ENet packet has, `sin_len` fix on the destination |
| 4 | `VM: Access violation reading 0xd4100130` again, now inside `enet_time_get()` | `gettimeofday()` on PSL1GHT is newlib's generic `ENOSYS` stub (`newlib/libc/syscalls/sysgettod.c`), so ENet's clock ran on uninitialised stack - and `acps3_microseconds()` (the obvious replacement) calls `sysGetTimebaseFrequency()`, a PSL1GHT `LV2_INLINE` that leaves the caller's `r1` with `0x40000000` OR-ed in on this toolchain (RPCS3: `0xd4100130` == `r1 + 176` with `r1 = 0xd4100080`) | `gettimeofday()` is provided by `src/tools.cpp` over `sysGetCurrentTime()` - the syscall `ps3platform.cpp`'s `clock_gettime()` already uses successfully |
| 5 | guest reaches `servermsinit()` and exits with `could not create server info socket` | not a bug: the ports it wants were held by another `ac_server.exe` (a leftover from my own host-side check) | run the boot with 28762-64 free (§10.1) |

Two build-system fixes came out of this as well:

* `build/Makefile.ps3` compiles the engine with `-MMD -MP` and `-include`s the
  `.d` files. Without it an edit to a *header* (the `fd_set` shim in
  `src/tools.h`) rebuilt nothing, which looks exactly like "my fix has no
  effect" under the emulator - that cost one whole debug cycle here.
* `PS3_BRINGUP_DEBUG=1` (the default) adds `-DACPS3_THREAD_DEBUG` and
  `-DACPS3_SERVER_LOOP_DEBUG`: one TTY line per `sl_semaphore`/`sl_createthread`
  call, one per startup step in `src/server.cpp`, and a `serverslice alive` line
  every 5 s. They are written with `write(1,...)` and no stdio at all, so a
  diagnostic can neither be lost to, nor cause, a stdio lock. `PS3_BRINGUP_DEBUG=0`
  builds the quiet release binary.

### 10.1 How to boot and probe it

```bash
# 1. build (WSL)
scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'

# 2. make sure nothing else owns 28762-64 (another agent's host server does!)
tasklist | grep -i ac_server;  netstat -ano | grep -E "2876[2-4]"

# 3. boot it (waits for a free emulator log, then boots the SELF, then probes)
build-ps3-logs/w5a/boot-and-probe.sh build/out/ps3/ac_server.self 110 \
      build-ps3-logs/rpcs3-runs/w5a-pong17
```

`build-ps3-logs/w5a/udp-probe.py` sends the 16-byte extended request
`01 01 01 01 80 14 05 00 00 0a 00 00 06 00 01 00` (and the plain `00 00 05 14`) to
28762/28764/28763 and only accepts a reply whose **source port is 28764** - AC's
`serverms()` always answers from `pongsock` (`serverport+1`), and a second
AssaultCube on the same machine would answer from its own `serverport+1`.

### 10.2 What the TTY shows

```text
ACPS3: platform ready
ACPS3: dedicated server: args=1, root=/dev_hdd0/game/ACPS30002/PS3_GAME/USRDIR/
ACPS3: step sl_createthread(readmapsthread)
ACPS3-THR: sl_createthread, calling pthread_create for 936264
ACPS3-THR: sl_createthread, pthread_create returned 0
ACPS3: step readmapsthread created
ACPS3: step sl_createthread(readserverconfigsthread)
ACPS3-THR: sl_createthread, pthread_create returned 0
ACPS3: step readserverconfigsthread created
ACPS3: step sl_createthread(demoworkerthread)
ACPS3-THR: sl_createthread, pthread_create returned 0
ACPS3: step demoworkerthread created, entering serverslice()
ACPS3: pongsock 1073741848
ACPS3: lansock 1073741849
ACPS3: mastersock -1
ACPS3: sizeof(ENetSocketSet) 128
ACPS3: sizeof(fd_set) 64
ACPS3-THR: thread body entered, fn 936336
ACPS3-THR: thread body entered, fn 936792
ACPS3-THR: thread body entered, fn 935904
ACPS3-THR: thread body entered, fn 934848
```

All four `pthread_create()` calls return, `main` enters `serverslice()`, and the
sockets carry PSL1GHT's tag (`1073741848` = `0x40000018` = 24). With 28762-64 free
the guest binds them (RPCS3: `sys_net: [Native] Trying to bind
0.0.0.0:28764/28762/28763`) and `serverms()` starts polling them from the main
loop, which is exactly the code path items 2, 3, 6 and 7 used to kill. The full
"it serves now" transcript is in §10.4.

### 10.3 Three more bugs between "polling" and "serving" (same wave)

Getting from "the loop polls the sockets" to "the loop answers them" took three
more fixes. Two of them are the *same* class of bug as items 2 and 3, one level
deeper: they are inside ENet itself, which is C and never sees AC's `src/tools.h`.

| # | symptom (RPCS3) | cause | fix |
|---|---|---|---|
| 6 | `VM: Access violation reading location 0xd4100130`, with the PC right after `bl enet_time_get` and `r3 = 0x4000001a`, `r8 = 0x4000000`, `r9 = 0xd41000f0` | ENet builds **its own** `fd_set` in `vendor/AC/source/enet/unix.c:enet_socket_wait()`, with newlib's `FD_SET()` - i.e. indexed by the *tagged* handle (`0x4000001a >> 6` = 0x1000000 words = 128 MB past the buffer) and handing `select()` `nfds = socket + 1 = 0x4000001b` | the vendored ENet is compiled with `-Dsocket=acps3_enet_socket` (`build/Makefile.ps3` -> `src/tools.cpp`), so its handles are plain lv2 fds (26): `26 >> 6` is word 0 and bit 26, exactly the layout `sys_net_select` reads. `-Dselect=acps3_enet_select` additionally masks `nfds` and bounds it. `-DFD_SET=...` **cannot** work here: `<sys/select.h>` `#define`s the macro after the `-D`, so the redirect is silently lost (that is why the attempt with `-DFD_SET` changed nothing and the disassembly still showed `srdi r9,r3,6`) |
| 7 | `VM: Access violation writing location 0x40` a few ms after `select()` returned, with `r31 == r29 == 0` (in `enet_host_service()` `r31` is the `ENetHost *`) | lv2's `sys_fd_set` covers 1024 fds = **128 bytes** and `sys_net_select()` writes the whole set back, while ENet's local `readSet`/`writeSet` are newlib's **64-byte** `fd_set`. The write-back of `writeSet` ran over the saved `r29`/`r31` of `enet_socket_wait()`'s frame, so `host` came back as 0 and `host->serviceTime = ...` faulted at `0x40` | `acps3_enet_select()` now bounces every set through a full-size (128-byte) local buffer and copies only the caller's 64 bytes back, so nothing outside the caller's set is ever written |
| 8 | the reply arrived but its "pong" looked like an echo of the request (`80 14 05 00 ...`) | not a bug in the server: AC's `getint()`/`putint()` (`src/protocol.cpp`) use a **variable-length** encoding - one byte for -1..252, three bytes for -256..65279 (`0x80` then the low 16 bits little-endian) and five bytes otherwise. `80 14 05` **is** 1300. My first probe decoder assumed fixed 32-bit big-endian ints and reported the (already correct) reply as "undecodable" | `build-ps3-logs/w5a/udp-probe.py` decodes the real format and only reports VALID for `protocol == 1300` |

Two notes that cost time and are worth keeping:

* `make` cannot see a `-D` change. After adding `-Dselect=...` the SELF was
  relinked from a **stale** `enet_unix.o` (mtime hours old) and the emulator
  showed the identical fault - the fix looked useless. `build/Makefile.ps3` now
  makes every object (engine *and* ENet) depend on the makefile itself.
  Careful: that dependency has to read `$(word 1,$(MAKEFILE_LIST))`; by the time
  the rule is parsed the `-include`d `.d` files are already in `MAKEFILE_LIST`,
  so `$(lastword ...)` silently expands to a `.d` file.
* `sys_net_select()` writing back a 128-byte set is also why AC's own
  `ENetSocketSet` (`sizeof == 128`) was fine while ENet's `fd_set` was not.

### 10.4 M1 CLOSED: the RPCS3-booted server answers a host UDP info probe

Verified 2026-12-05 with the artifacts in `build-ps3-logs/rpcs3-runs/w5a-pong17/`
(`TTY.log`, `RPCS3.log`, `probe.txt`, `summary.txt`).

```bash
# host build + tests (unchanged code paths, must stay green)
$ make -f build/Makefile.host all check
30 checks, 0 failures

# PS3 cross build (ELF -> sprxlinker -> SELF)
$ scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'
built build/out/ps3/ac_server.elf
sprxlinked build/out/ps3/ac_server.sprx.elf
built build/out/ps3/ac_server.self            # 4.8 MB, PS3_BRINGUP_DEBUG=1

# boot in the user's own RPCS3 and probe 127.0.0.1:28762-64 from Windows
$ build-ps3-logs/w5a/boot-and-probe.sh build/out/ps3/ac_server.self 110 \
      build-ps3-logs/rpcs3-runs/w5a-pong17
```

Probe transcript (`probe.txt`), host side, `python3` UDP to `127.0.0.1`:

```text
== AC-PS3 UDP info probe: host=127.0.0.1, request 0101010180140500000a000006000100 (protocol 1300) ==
  port 28762 LAN discovery (CUBE_SERVINFO_PORT_LAN) -> 28 bytes from 127.0.0.1:28764 via 16-byte ext request
    reply hex: 0101010180140500000a00000600010080140500000a000006000100
    pong hex : 80140500000a000006000100
    decoded  : VALID protocol=1300 mode=0 players=0 minremain=10 map='' desc='' maxclients=6 pongflags=0x0
  port 28764 pong/extinfo (serverport+1)            -> 28 bytes from 127.0.0.1:28764 via 16-byte ext request
    reply hex: 0101010180140500000a00000600010080140500000a000006000100
    pong hex : 80140500000a000006000100
    decoded  : VALID protocol=1300 mode=0 players=0 minremain=10 map='' desc='' maxclients=6 pongflags=0x0
== RESULT: valid protocol-1300 pong from the guest after 2.0 s ==
```

Reading it: `80 14 05` is AC's 3-byte encoding of **1300** (0x0514, low 16 bits
little-endian), then `00` mode, `00` players, `0a` minremain (= 10, the
demo-server default), `00` mapname (empty - see the map note below), `00`
servdesc, `06` maxclients, `00` pongflags, and `01 00` = the `EXTPING_NAMELIST`
query echoed with an empty namelist. The request echo in front of the pong is
`serverms()` behaviour, not a bug.

Guest side (`TTY.log` of the same run, trimmed to the interesting lines):

```text
ACPS3: platform ready
ACPS3: dedicated server: args=1, root=/dev_hdd0/game/ACPS30002/PS3_GAME/USRDIR/
logging local AssaultCube server (version -1302, protocol 1300/104) now..
server is LAN-only - without connection to masterserver
dedicated server started, waiting for clients...
Ctrl-C to exit
ACPS3: step readmapsthread created
ACPS3: step readserverconfigsthread created
ACPS3: step demoworkerthread created, entering serverslice()
ACPS3: pongsock 1073741848
ACPS3: lansock 1073741849
ACPS3: mastersock -1
ACPS3: sizeof(ENetSocketSet) 128
ACPS3: sizeof(fd_set) 64
ACPS3: serverms enter, serverhost 1342429600
ACPS3: serverms enter, timeout 5
added 0 servermaps
ACPS3: serverslice alive, slices: 895
ACPS3: serverslice alive, ms: 5002
...
ACPS3: serverslice alive, slices: 896
ACPS3: serverslice alive, ms: 5003
```

That last pair is `ACPS3_SERVER_LOOP_DEBUG`'s heartbeat (`src/server.cpp`): ~895
`slices` per 5000 ms of guest time, i.e. one `serverslice(5)` every ~5.6 ms, for
the whole run - the loop no longer crashes, and RPCS3 logs **no** access
violation at all (`grep -c "Access violation" RPCS3.log` -> 0).

**M1 is closed**: ENet, the big-endian packet encoding, the filesystem layer and
the pthread layer are all proven at runtime on the emulator, and a host process
gets a valid protocol-1300 pong back.

The Windows host build answers the *identical* 28 bytes to the same probe
(`./build/out/ac_server.exe & python3 build-ps3-logs/w5a/udp-probe.py 127.0.0.1`),
so the reply above is the port's real wire format and not an emulator artifact.

**All 44 maps.** The same boot with the game data staged into the emulator's
install dir (see §10.5) reports:

```text
added 44 servermaps
read 0 map rotation entries from 'config/maprot.cfg'
```

i.e. the guest's `readmapsthread` walked `packages/maps/official/` over LV2
`sys_fs_*`, decompressed and registered every one of the 44 official maps (the
host build loads the same 44), and the pong stayed valid and byte-identical
(`build-ps3-logs/rpcs3-runs/w5a-pong18-maps/probe.txt`, still
`VALID protocol=1300 ...`, 0 access violations). `map=''` in the pong is correct:
no map is *active* yet (the server sits in the demo/idle state until a client
joins, and `config/maprot.cfg` has no rotation entries).

### 10.5 What M1 does not cover yet

* **Game data staging (done for the 44-map run, not part of the repo).** The
  emulator has no `dev_hdd0/game/ACPS30002/` title dir until it is created, so a
  fresh boot prints `config -> MISSING, packages -> MISSING` and
  `added 0 servermaps`. The 44-map run above was made with

  ```bash
  HDD="$HOME/Downloads/rspc3/dev_hdd0/game/ACPS30002/PS3_GAME/USRDIR"
  mkdir -p "$HDD"
  cp -r build/out/run/config build/out/run/packages build/out/run/private "$HDD"/
  ```

  (`build/out/run/` is the host build's data tree: 44 `.cgz` maps, 49 MB.) A
  packaging step that fills `USRDIR` from the repo belongs to whoever owns
  `scripts/`; the server itself needs nothing else.
* **`config/maprot.cfg` is empty**, so `read 0 map rotation entries`: a client
  that joins gets no map change until a rotation is shipped. Same data task.
* **`scripts/enet-ps3-compat/enet_host_backend.c`** still contains the unmasked
  `sendmsg`/`recvmsg`/`close` wrappers from item 3, and its `enet_socket_wait`
  question is now settled by item 6. `build/Makefile.ps3` bypasses the wrappers
  via `-D` redirects into `src/tools.cpp`; the overlay's owner should adopt the
  same fix, after which the `-Dsendmsg`/`-Drecvmsg`/`-Dclose` lines can go.
* **`sysGetTimebaseFrequency()` / `acps3_microseconds()`** (`src/ps3platform.cpp`,
  not a W5-A file): item 4's `LV2_INLINE` leaves the caller with `r1 | 0x40000000`
  on this toolchain. `src/tools.cpp`'s `gettimeofday()` sidesteps it over
  `sysGetCurrentTime()`, but anything else that calls `acps3_microseconds()` on
  PS3 is still exposed.
* `PS3_BRINGUP_DEBUG=1` is the default, so a boot's TTY is ~78 000 lines (mostly
  the `ACPS3-SEL`/`ACPS3-TOD` startup trace). `make -f build/Makefile.ps3 self
  PS3_BRINGUP_DEBUG=0` builds the quiet release SELF.
