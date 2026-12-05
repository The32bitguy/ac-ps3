# Host client regression build (W3-C)

A build of the **complete AssaultCube 1.3.0.2 client from `src/`** that runs on
the development host (WSL2 Ubuntu 24.04, x86-64), headless, using the system's
SDL2 + OpenGL (Mesa `llvmpipe` software rasteriser) + OpenAL (`null` backend) and
the bundled ENet.

Why it exists: the PS3 build cannot be debugged at frame granularity on the
console (and RPCS3 currently cannot screenshot it either — see
`docs/rpcs3-testing.md`). With this build the same `src/` tree renders the same
map with a reference GL implementation, so a broken frame can be attributed:

* breaks here **and** on the console → the change is in engine code (`src/*.cpp`);
* works here, breaks on the console → the change is in the PS3-only layer
  (`src/ps3gl/`, `src/ps3video.c`, `src/ps3platform.*`, `src/ps3input.*`) or in
  the RSX/GCM setup;
* works on both but looks wrong → compare the two screenshots (this document
  produces the host one).

Everything here is host-side only. Nothing under `src/` is patched by this task:
the PS3 `#ifdef PS3` regions in the current tree are inert on a normal host
build, which is exactly the property this harness verifies on every run.

## 1. Files

| File | Role |
|------|------|
| `build/Makefile.hostclient` | the build: host `g++` for the client TU set, host `gcc` for the bundled ENet, links `build/out/hostclient/ac_client` |
| `scripts/host-client-build.sh` | apt deps (first run) + `make -f build/Makefile.hostclient -j` |
| `scripts/host-client-run.sh` | Xvfb + fluxbox + llvmpipe + OpenAL-null run, loads an official map, captures a PNG into `build-ps3-logs/host-client/` |
| `tools/tests/render_smoke.sh` | build + run + assert (PNG exists, is a real PNG, has ≥ N distinct colours, map really loaded, no fatal) |

Artefacts are gitignored: `build/out/hostclient/` (binary, ENet lib, run dir) and
`build-ps3-logs/host-client/` (logs, PNGs).

## 2. Build

From Git Bash on this machine (the script re-enters the `ps3dev` WSL distro
through `scripts/wsl.sh`), or from inside WSL directly:

```bash
scripts/host-client-build.sh            # apt deps (first run, ~1 min) + make -j
scripts/host-client-build.sh --no-deps  # rebuild only
```

Dependencies (installed by the script; `apt`, all in Ubuntu 24.04):

```
libsdl2-dev libsdl2-image-dev libopenal-dev libvorbis-dev libogg-dev libx11-dev
libgl-dev mesa-common-dev zlib1g-dev libgl1-mesa-dri libglx-mesa0
xvfb x11-utils fluxbox python3-pil file
```

Output: `build/out/hostclient/ac_client` (≈9 MB, indexed out of the current
`src/`) and `build/out/hostclient/libenet.a`.

### What the makefile does and does not build

* TU set = upstream's `CLIENT_OBJS` (`vendor/AC/source/src/Makefile`) =
  `build/config-client.mk`'s `CLIENT_SRCS` + `BOT_SRCS` — the client links the
  server code too, because AssaultCube is listen-server capable.
* ENet comes from `vendor/AC/source/enet` with the host `gcc`
  (`-DHAS_SOCKLEN_T`, or `unix.c`'s `typedef int socklen_t` collides with
  glibc's `unsigned int`).
* `-I src/ps3gl/include` is **deliberately absent**: that directory shadows
  `<SDL_opengl.h>`/`<GL/glext.h>` with ps3gl's drop-in headers, which is what the
  PS3 build needs and what a host build must never see.
* `src/ps3gl/*`, `src/ps3video.c`, `src/ps3audio/*`, `src/ps3platform.cpp`,
  `src/ps3input.cpp` are **not compiled**: they are PS3-only. The engine TUs only
  see them behind `#ifdef PS3`, so their absence is itself a check that the
  guards are right.
* `-O2 -g -fsigned-char -fno-strict-aliasing -rdynamic`, no `-ffast-math`, no
  `-O3`: a regression build should not hide float shortcuts, and `-rdynamic`
  keeps AC's `fatal()` backtrace useful.
* libs mirror upstream's Linux line: `sdl2-config --libs`, `-lSDL2_image`,
  `-lX11` (main.cpp drives the pointer through Xlib), `-lGL -lopenal
  -lvorbisfile -lvorbis -logg -lz -lm -lpthread -ldl`.

`make -f build/Makefile.hostclient check` additionally prints `file`/`ldd` for
the binary and runs `ac_client --version`.

## 3. Run

```bash
scripts/host-client-run.sh                  # ac_desert, 1024x768, default "-g window"
scripts/host-client-run.sh -m ac_mineshaft  # other official map
scripts/host-client-run.sh -r 640x480 -t 90 # smaller / shorter
scripts/host-client-run.sh -N               # + local dedicated server, client LAN-connects
```

What the script sets up (all inside `build/out/`; `vendor/` stays read-only):

* `build/out/hostclient/run/` — a **copy** of `vendor/AC/config`, a **symlink**
  to `vendor/AC/packages`, `screenshots/`, and a throwaway `profile/` homedir
  (`--home=`), so `config/saved.cfg`, `clientlog.txt`, screenshots and the
  entropy file all land under `build/out/`. The profile is seeded with a one-line
  `profile/config/saved.cfg`; without it `main()` runs `config/defaults.cfg`'s
  first-run block, which pops the `[welcome]` setup menu over the map (and
  `mapstartonce` re-shows it a second after the map starts) — that menu would be
  what the screenshot shows.
* `Xvfb :<first free 90..120>` at `client+96 x client+160 x24`, **plus
  fluxbox**. The window manager is not optional: with a bare Xvfb the client
  keeps showing the loading screen (measured: 1 295 distinct colours, 91 % pure
  black) because SDL never gets the window into the state where AC renders.
* `LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe` (Mesa 25.2.8 llvmpipe, LLVM
  20.1.2 reports OpenGL 4.5 compatibility), `ALSOFT_DRIVERS=null
  SDL_AUDIODRIVER=dummy` (silent, works with no sound device), `-t0` (windowed),
  `-v0` (vsync off — llvmpipe has no vblank to wait for).
* Session script: AC executes `-e<script>` (the "initscript") **after**
  `localconnect()`/map load, and `sleep <ms> <cmd> <persist>`
  (`clientgame.cpp` `addsleep`) queues commands into the game loop — the only way
  to run something on a frame that has actually been drawn (AC renders from
  frame 3 on). `--init=<file>` runs before that and is used for the settings that
  must be in place early (`autodownload 0`, i.e. no calls to
  `packages.cubers.net`, which keeps the run offline and deterministic).
* A map is loaded with `--loadmap=<map>`; `ac_desert`, `ac_mineshaft`,
  `ac_douze`, … are the official `.cgz` files in `vendor/AC/packages/maps/official`.

## 4. Evidence

### 4.1 Build

```
$ scripts/host-client-build.sh --no-deps
== host client build ================================================
g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
...
built build/out/hostclient/ac_client
-rw-r--r-- 1 root root 9193368 build/out/hostclient/ac_client
```

Every engine TU compiles from the current `src/`; the only warnings are upstream
code smells (`-Wrestrict` in `copystring` from `loadallxmaps`,
`-Wmismatched-new-delete` in `protocol.cpp`'s `gmode_parse`) — both also present
in an unmodified upstream build with g++ 13.

### 4.2 Run — rendered map frame

`build-ps3-logs/host-client/ac_client_smoke.png` (1024×768, 1 180 959 bytes) is
the artefact of `scripts/host-client-run.sh`: AC standing in `ac_desert` — brick
walls, crates, the lit interior, shotgun viewmodel, HUD (health 100 / MTP-57 ammo
20+40), minimap, `fps 85` — with the console echo and the main menu on top. The
map was loaded by the script (`--loadmap=ac_desert`), not by hand.

```
$ scripts/host-client-run.sh
== Xvfb :90 1024x768 + fluxbox (Mesa software rasteriser) =======
== running host client (map ac_desert) ==================================
== waiting for a rendered frame (budget 150s) =================
   probe: 295 distinct colours, top colour 90% of the frame    <- empty X screen
   probe: 52316 distinct colours, top colour 1% of the frame   <- rendered map
== captured: X11 window grab (52316 colours, top 1%) -> build-ps3-logs/host-client/ac_client_smoke.png
== artefact: build-ps3-logs/host-client/ac_client_smoke.png
-rwxrwxrwx 1 root root 1180959 ... ac_client_smoke.png
```

The frame depends on where the player spawns and which menus are up, so the
colour count varies between runs: 16 780 – 58 843 distinct colours observed over
seven runs of the same script (a bare-Xvfb loading screen is 1 295 colours, 91 %
pure black; an empty X screen ~300 colours at 90 %). The assertion thresholds are
chosen to accept every real frame above and still reject those two.

Client log excerpt (`build-ps3-logs/host-client/run-*.log`):

```
init: sdl (2.30.0)
init: net (1.3.6)
init: world (-(1302))
init: video: sdl
init: gl
Renderer: llvmpipe (LLVM 20.1.2, 256 bits) (Mesa)
Driver: 4.5 (Compatibility Profile) Mesa 25.2.8-0ubuntu0.24.04.5
init: sound
Sound: OpenAL Soft / OpenAL Soft (OpenAL Community)
Driver: 1.1 ALSOFT 1.23.1
init: cfg
init: models
init: docs
init: localconnect
init: mainloop
read map packages/maps/official/ac_desert.cgz rev 19 (25 milliseconds)
Desert Village by Arghvark & makkE
loaded textures (191 milliseconds)
loaded mapmodels (452 milliseconds)
loaded mapsounds (155 milliseconds)
game mode is "TDM"
```

Frame analysis of the artefact (the same numbers `render_smoke.sh` asserts on):

```
size (1024, 768), 16780 distinct colours, most common colour (29,29,29) = 1.0 % of the frame
```

### 4.3 Smoke test

```
$ tools/tests/render_smoke.sh
== 1/5 build =======================================================
== 2/5 run (headless, Xvfb + Mesa software rasteriser) ==============
...
== 3/5 artefact ====================================================
  PASS  PNG exists, 1180959 bytes (> 20000)
  PASS  PNG signature ok
== 4/5 image content ===============================================
  image: 1024x768, 52316 distinct colours, most common colour (0, 0, 0) covers 1.1% of the frame
  PASS  52316 distinct colours (>= 256)
  PASS  no single colour dominates (1.1%)
== 5/5 log =========================================================
  log: build-ps3-logs/host-client/run-20261205-021939.log
  PASS  map ac_desert was loaded
  renderer: llvmpipe (LLVM 20.1.2, 256 bits) (Mesa)
  PASS  no fatal/abort/segfault in the log
====================================================================
RESULT: PASS  (build-ps3-logs/host-client/ac_client_smoke.png)
```

Exit code 0; a blank frame, a fatal, a missing map load or a truncated PNG each
turn this into `RESULT: FAIL` with exit code 1. Transcripts:
`build-ps3-logs/host-client/final-verify*.txt` (clean `make clean` + full rebuild +
smoke), `smoke-run.txt`, `net-run.txt`.

## 5. `glReadPixels` — why the harness grabs the window

AC's own `screenshot` command (`src/main.cpp`, `mapscreenshot()`) reads the frame
with `glReadPixels`. On this Mesa/llvmpipe build that call **never returns**, so
`-g window` (the default) grabs the X window with a 60-line Xlib helper
(`XGetImage`, generated into `build/out/hostclient/xgrab.c` by the run script)
instead. It captures the same pixels the swap chain just presented — the host
equivalent of what the PS3 build reads back from the RSX colour buffer.

Evidence, `gdb -p <ac_client> -batch -ex bt` while the client was alive and the
`screenshot` command was pending:

```
#17 readdepth (w=800, h=600, pos=...) at src/rendergl.cpp:1022
#18 gl_drawframe (w=800, h=600, changelod=0.85, curfps=51.2, elapsed=20) at src/rendergl.cpp:1134
#19 main () at src/main.cpp:1639
#5  ___pthread_cond_wait (...) from /lib/x86_64-linux-gnu/libgallium-25.2.8...so
```

i.e. `glReadPixels` (`GL_DEPTH_COMPONENT` 1×1 in `readdepth()`, and the full
frame in `mapscreenshot()`) parks the main thread on a gallium fence. It also
happens with `LP_NUM_THREADS=0/1`, with `GALLIUM_DRIVER=softpipe`, with
`-s0 -z16` (no stencil), and after the loop had reached a healthy 89 fps for two
minutes of game time — so it is not frame cost and not a stencil/format choice.
A standalone 20-line GLX program does `glReadPixels` fine on the same display, so
it needs AC's immediate-mode-heavy context. On a machine with a real GPU (or a
different Mesa) `-g ac` uses AC's own command; the artefact is equivalent.

## 6. Using it for regression

When a renderer change is suspect, run, in this order:

1. `tools/tests/render_smoke.sh` — one command, exits non-zero on a black/blank
   frame, a fatal, or a map that did not load. Run it after every change that
   touches `src/render*.cpp`, `src/shadow.cpp`, `src/water.cpp`,
   `src/texture.cpp`, `src/worldrender.cpp`, `src/ps3gl/**` or `src/ps3video.c`.
2. `scripts/host-client-run.sh -m <the map that looked wrong>` — compare with
   `build-ps3-logs/host-client/ac_client_smoke.png` (a known-good frame) and with
   the console/capture.
3. Bisect: `git stash`/`git checkout <rev> -- src/` around the suspect commit,
   rebuild (`--no-deps`, ~40 s with `-j$(nproc)`), re-run. The binary is a normal
   host process, so `gdb`, `valgrind --tool=memcheck`, `perf` and `apitrace` all
   work on it — none of that exists on the console.
4. Renderer-specific knobs are `src/`'s own variables, so
   `scripts/host-client-run.sh` plus a one-line edit of the generated
   `build/out/hostclient/run/regress-session.cfg` (e.g. `shadows 0`,
   `maxtexsize 256`, `fov 120`, `showfps 1`) isolates a class of bug quickly.

Useful extras: `-t <seconds>` bounds the run, `-r 640x480` is ~3× faster,
`-N` also starts the dedicated server (`ac_client -d`), and both scripts run
either from Git Bash or inside WSL.

## 7. Open items

1. **Audio is a dummy backend, not AC's mixer under load.** The run uses
   `ALSOFT_DRIVERS=null` + `SDL_AUDIODRIVER=dummy`; OpenAL Soft initialises and
   AC plays sounds into a null device (`Sound: OpenAL Soft ... ALSOFT 1.23.1`),
   so audio *code paths* execute but nothing is audible and no cellAudio-style
   timing/underrun behaviour is exercised. Testing `src/ps3audio` needs the PS3
   build; testing AC's mixing logic needs a real or file-sink device
   (`ALSOFT_DRIVERS=wave` writes a WAV of the session).
2. **AC's own `screenshot`/`mapshot` cannot run on llvmpipe** (§5). The harness
   uses the X window grab instead. Re-test `-g ac` on a GPU host; if it works
   there, prefer it (identical output, one less moving part).
3. **The window grab needs a window manager.** fluxbox is required inside Xvfb;
   without it AC never leaves the loading screen. This is an environment
   property, not an engine bug (same binary, same map, same driver), but it is
   worth remembering before blaming a renderer change.
4. **`readdepth()` per-frame readback is a llvmpipe hot spot** (§5). On the PS3
   build this is `ps3gl`'s `glReadPixels` → `PS3_RSX_GetColorBuffer`; check that
   path's cost/batching separately, because it cannot be timed here.
5. **Network: see §8** — client ↔ local dedicated server reaches
   "connected to server" and is then stopped by AC 1.3.0.2's account requirement
   (`server requires a valid game account to connect`). ENet/UDP, the protocol
   1300 handshake and the server-side accept all work; a full join would need a
   signed-in client, and no such credentials exist offline.

## 8. Network smoke (client ↔ local dedicated server)

`scripts/host-client-run.sh -N` starts the same binary as a dedicated server
(`ac_client -d`, UDP 28762) and has the client join with `lanconnect`. Measured
result (`build-ps3-logs/host-client/net-run.txt`, `server-*.log`, artefact
`ac_client_smokenet.png`, 933 436 bytes / 26 132 colours):

```
# client log (tail)
init: localconnect
init: mainloop
could not read "private/authprivate.cfg"
attempting to connect over LAN
connected to server
server requires a valid game account to connect
please authenticate or create a new game account
disconnected
read map packages/maps/official/ac_desert.cgz rev 19 (33 milliseconds)

# server log (tail)
added servermap packages/maps/official/ac_werk
read 0 map rotation entries from 'config/maprot.cfg'
[172.25.30.24] client connected (XI)
[172.25.30.24] disconnected client  cn 0, 0 seconds played
```

So the whole transport path works end to end on the host build: ENet over UDP,
the protocol-1300 `SV_SERVINFO` handshake (`connected to server`, and the server
logs the peer by IP), and a clean disconnect. What stops the session from going
further is AC 1.3.0.2's **account requirement**: the server sets `req_auth` in
`SV_SERVINFO`, and `src/clients2c.cpp:297` drops the link when the client has no
signed-in account (`sk`, which needs `config/authprivate.cfg` and the AC master
server — there is no server-side switch to relax it in this tree, and no account
is available offline).

Notes for whoever repeats this:

* `lanconnect` (`src/client.cpp:139`) calls `connectserv_(NULL)` → ENet broadcast,
  i.e. it is the only connect command that does not first demand an account;
  `connect`/`connectadmin` would pop the login menu instead.
* The client's own listen server (`localconnect`, always on at startup) is
  unaffected and is what the map screenshots show, so gameplay/renderer
  regressions can still be exercised fully without a network peer.
* A real join needs a signed-in client. Options if that is ever needed: pass a
  pre-generated `private/authprivate.cfg`/`authkeys.cfg` into the run dir's
  `profile/`, or run the server with the `PRODUCTION`-off build's
  `authsetup unarmed` test key (see `src/crypto.cpp`).
