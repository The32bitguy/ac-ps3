# AC-PS3 Master Plan

Goal: a playable **AssaultCube 1.3.0.2 client + dedicated server for PS3
CFW/HEN** (PSL1GHT SDK), engine-only distribution (user supplies official
1.3.0.2 media), testable on RPCS3 (`%USERPROFILE%\Downloads\rspc3\rpcs3.exe`)
and on real hardware.

## Architecture decisions (locked)

| # | Decision | Rationale |
|---|----------|-----------|
| A1 | **Rendering backend = `ps3gl`** (OpenGL 1.1 fixed-function subset implemented directly on RSX/GCM, shaders+batched immediate mode), adapted from `vendor/samples/ps3gl-xash` (xash3d) / `vendor/samples/ps3gl` (ioquake3). RSXGL (core 3.1, no immediate mode) stays a fallback. | AC's renderer is 100% GL1.x immediate mode (43 glBegin, matrix stacks, texenv combine for lightmaps). ps3gl already implements exactly this subset incl. 2 TMUs + texenv modes, proven by two shipped PS3 ports. |
| A2 | **Endian layer in the loader**, not a converter: PPU is BE; `.cgz`/demo formats are LE. Byte-swap at load/save behind compile-time endian check. | Keeps official maps/demos compatible; network protocol already byte-order-safe. |
| A3 | **Audio = own OpenAL-API shim over cellAudio** (`src/ps3audio/`), software mixer on PPU, libvorbis for ogg. | No OpenAL in ps3libraries; AC only uses a small AL subset. |
| A4 | **Platform layer** `src/ps3platform.*` + `#ifdef PS3`: filesystem rooted at install dir, lv2 sockets (BSD) for ENet, pthread-emb-ps3, PSL1GHT io for kb/mouse + SDL2 events. | See `vendor/samples/xash3d-platform-ps3/` for proven patterns. |
| A5 | **Host build always maintained** (`build/Makefile.host`, mingw g++) so every change is compile-checked off-console; unit tests under `tools/tests/`. | No GL debugger on console; bisect on desktop. |
| A6 | **Dedicated server first**, then client. | Server needs no renderer; proves BE/ENet/IO early. |

## Milestones

| ID | Milestone | Exit criteria |
|----|-----------|---------------|
| M0 | Foundation | Repo+plan committed; porting map done; toolchain recipe proven or blockers documented; endian fixes + host tests green; ps3gl adapted + host-compiled; audio shim designed; platform layer + host dedicated server running. |
| M1 | Server on PS3 | `ppu-g++` build of `-dedicated` server links; runs on RPCS3 (or documented blocker); ENet reachable from host client. |
| M2 | Client first frame | Client builds for PS3; renders a map frame via ps3gl (screenshot via RPCS3 or debugnet framebuffer dump); host build renders same scene with system GL. |
| M3 | Playable client | Input (kb/mouse + pad), HUD/text, menus, audio, shadows/water; can join a PC server (protocol 1300), play, bots, demos. |
| M4 | Package & release | Engine-only `.self` + install docs; media policy verified; README; known-issues list. |

## Phases / waves

- **Wave 1 (now, 6 parallel subagents, DeepSeek v4.1 Flash 1017):** T01 porting
  map · T02 PS3 toolchain proof · T03 endian layer · T04 ps3gl adaptation ·
  T05 audio shim · T06 platform layer + host server. (Areas below.)
- **Wave 2:** integrate ps3gl into renderer files; host client first frame;
  server cross-build; wire endian layer into loader; CI script.
- **Wave 3:** PS3 client build → RPCS3/console bring-up; input; SELF packaging.
- **Wave 4:** gameplay hardening (netplay, bots, demos, coop editing), audio
  in-game, performance pass on RSX, release docs.

## Wave-1 task register & file ownership

| Task | Subagent | Owns (create/edit) | Must NOT touch |
|------|----------|--------------------|----------------|
| T01 porting map | S1 | `docs/porting-map.md`, `docs/intake-notes.md` | anything in `src/`, `build/`, other docs |
| T02 toolchain | S2 | `docs/build-ps3.md`, `scripts/**`, `build-ps3-logs/**` | `src/`, other docs |
| T03 endian | S3 | `docs/endian-audit.md`, `src/tools.cpp`, `src/tools.h`, `src/worldio.cpp`, `src/world.h`, `src/entities.cpp`, `src/protocol.*`, `src/client.cpp`/`src/server.cpp` **only for demo/serialization call sites**, `tools/**` | `src/main.cpp`, `src/platform.h`, `src/render*.cpp`, `src/glshim|ps3gl|ps3audio` |
| T04 ps3gl renderer | S4 | `docs/renderer-architecture.md`, `src/ps3gl/**` (new dir, adapted from `vendor/samples/ps3gl-xash`), `tools/tests/glshim_test.*` | existing `src/*.cpp` (integration is Wave 2) |
| T05 audio | S5 | `docs/audio-port.md`, `src/ps3audio/**`, `tools/tests/audio_test.*` | existing `src/*.cpp` (except reading) |
| T06 platform+server | S6 | `docs/server-port.md`, `src/ps3platform.*`, `src/platform.h`, `src/main.cpp` (minimal `#ifdef PS3` only), `build/Makefile.host`, `build/Makefile.ps3`, `build/config.mk` | `src/tools.*`, `src/worldio.cpp`, `src/render*.cpp`, `src/ps3gl|ps3audio` |

If two tasks seem to need the same file, the earlier row wins; ask the
the project lead via OPEN ITEMS otherwise.

## Verification policy

- Every code deliverable must be compile-checked with the host toolchain
  (mingw g++ at `/c/mingw64/bin/g++`, cmake, make) and, where meaningful,
  unit-tested (`tools/tests/`), with real command output pasted into the doc.
- PS3 builds additionally via `ppu-g++` once T02 lands the toolchain.
- Runtime proof on RPCS3 where possible; otherwise a debugnet/printf capture.
- 502/server errors on your own tool calls: retry up to 3×.

## References

- Feasibility: `docs/feasibility-notes.md`
- ps3gl (GL1.1 on RSX/GCM): `vendor/samples/ps3gl-xash/` (full `GL/gl.h` drop-in),
  `vendor/samples/ps3gl/` (ioquake3 variant)
- GL1 game wired to ps3gl: `vendor/samples/ioquake3-renderergl1/`,
  `vendor/samples/qgl_ps3.c`, `vendor/samples/ps3_gl_stubs.c`
- Platform layer (input/sound/net/sys/osk): `vendor/samples/xash3d-platform-ps3/`
- Halo CE PS3 port internals: `vendor/samples/halo-ps3-port/`
- Upstream AC: `vendor/AC/` (github.com/assaultcube/AC, 1.3.0.2, zlib-style)
- Emulator for testing: `%USERPROFILE%\Downloads\rspc3\rpcs3.exe`
- GitHub user with more PS3 ports: https://github.com/Mayo1970 (IoQuake3-PS3,
  halo-ce-ps3, melee-ps3, xash3d-fwgs, …)
