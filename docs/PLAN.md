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

## Wave-1 results (M0 committed as 7d05ee0)

| Task | Result | Key evidence |
|------|--------|--------------|
| T01 porting map | docs/porting-map.md + intake-notes.md | 76 distinct gl* / 1055 sites, 0 shader/VBO/FBO; 64 platform-guard lines; putint/getint byte-explicit (wire format endian-safe); 44 maps load |
| T02 toolchain | docs/build-ps3.md + scripts/ | **WSL2 distro `ps3dev` has prebuilt ps3dev SDK: ppu-gcc 13.2.0 at /opt/ps3dev**; hello + ps3gl-triangle + ENet built to signed .self (byte-identical rebuild proven). RPCS3 blocked by unrelated vcruntime140.dll modal. Invoke WSL from Git Bash via `scripts/wsl.sh` (MSYS_NO_PATHCONV=1, `-d ps3dev`) |
| T03 endian | docs/endian-audit.md + src/tools.* world.* worldio.* protocol.* server.cpp | AC already mostly LE-clean; fixed real bugs (bswap-builtin guard would break ppu-g++ 4.x, header.reserved, getint UB). **393 checks, 0 failures**; LE output byte-identical |
| T04 ps3gl | src/ps3gl/ (4.9k LOC, 113 GL entry points) + docs/renderer-architecture.md | Adapted from xash3d ps3gl; host null build **68 checks, 0 failures**. Corrections: AC 1.3.0.2 uses per-vertex lighting (no lightmap textures), display lists ARE used, no glBitmap/glDrawPixels. Open: 2 FPs (ac_fp_interp_const, ac_fp_mod_alpha4), fog uniform, overbright2 FP, PS3_RSX_GetColorBuffer from video layer |
| T05 audio | src/ps3audio/ + docs/audio-port.md | AL subset over cellAudio, PPU mixer; host null build **46/46 PASS**; 32 symbols, 16 voices; note: ov_read yields native-order PCM |
| T06 platform/server | src/ps3platform.*, build/Makefile.host/.ps3 + docs/server-port.md | Host dedicated server builds + runs, binds UDP 28762-64, answers protocol **1300** pong, loads 44 maps. PS3 build UNVERIFIED (needs SDK wiring) |

Cross-cutting findings: (a) ENet on LV2 lacks getifaddrs/SIOCGIFCONF/inet_pton → backend needed; ntohs&co only as bswap* (shim exists in scripts/enet-ps3-compat). (b) src/tools.cpp:719 includes <sys/shm.h> → needs #ifndef PS3 guard. (c) src/stream.cpp access()/remove() can't be macro-wrapped (hashtable::access collision) → PS3 branch needed. (d) server.cpp p.put((uchar*)&ip,3) BE bug; bot_waypoint.cpp raw I/O; serverfiles.h duplicates swaps. (e) portlibs has SDL2/SDL2_image/SDL2_mixer/SDL2_ttf/SDL_net/NoRSX/vorbis/ogg/png/jpeg/zlib/mbedtls/debugnet. (f) RPCS3 at %USERPROFILE%\Downloads\rspc3\rpcs3.exe.

## Wave-2 dispatch (parallel, disjoint areas)

| Task | Owns | Goal |
|------|------|------|
| W2-A client-renderer-integration (max) | src/main.cpp, src/render*.cpp (rendergl/cubes/hud/text/particles/model), shadow.cpp, menus.cpp, console.cpp, scoreboard.cpp, src/ps3gl/**, new src/ps3video.*, build/Makefile.ps3client, build/config-client.mk, docs/renderer-integration.md | Wire ps3gl into the client (include shadow for SDL_opengl.h), RSX init in main.cpp replacing SDL_GL context, video layer w/ PS3_RSX_GetColorBuffer, fill shader gaps (2 FPs + fog + overbright2), **build ac_client.elf/.self with ppu-g++ via scripts/wsl.sh**, fix all errors |
| W2-B server-ps3-crossbuild (high) | build/Makefile.ps3, build/config.mk, build/Makefile.host, scripts/enet-ps3-compat/**, src/ps3platform.*, src/tools.cpp, src/stream.cpp, src/server.cpp, src/bot/bot_waypoint.cpp, src/serverfiles.h, docs/server-port.md, docs/endian-audit.md | **Build ac_server.elf/.self with ppu-g++**, ENet LV2 backend (getifaddrs/inet_pton), shm.h guard, stream.cpp PS3 branch, server.cpp IP fix, bot_waypoint lilswap, serverfiles.h dedup; keep host server green |
| W2-C rpcs3-harness (high) | scripts/rpcs3-*.{sh,ps1}, docs/rpcs3-testing.md, build-ps3-logs/** | Make RPCS3 boot headless here (clean copy of rpcs3.exe, scrubbed env via powershell -File, --no-gui), run T02's hello/tri .self, capture TTY.log/screenshots, write reproducible recipe |
| W2-D audio-integration (high) | src/ps3audio/**, src/openal.cpp, src/oggstream.cpp, src/sound.cpp, src/audiomanager.cpp, src/sound.h, docs/audio-port.md | Compile AC's audio TUs against ps3audio headers (host null backend), heap-fix 512KB stack buffer in oggstream, native-order PCM check, extend tests to link real openal.cpp/oggstream.cpp |
| W2-E input-module (high) | src/ps3input.h, src/ps3input.cpp, docs/input.md, tools/tests/input_test.* | PSL1GHT kb/mouse/pad + SDL2 events → AC input model; host-tested keymap tables (HID→SDLK, DS3→actions); integration doc for main.cpp (wave 3); no edits to existing src files |

## Wave-2 results (committed as 2b13f9a)

- **W2-A**: `build/out/ps3client/ac_client.elf` (6.33 MB, sha256 5fa6b394…) + `ac_client.self` (1.68 MB) **build and sign** via `make -f build/Makefile.ps3client` under `scripts/wsl.sh` (ppu-gcc 13.2.0). New `src/ps3video.*` (RSX init, 720p→1080→480 fallback, `PS3_RSX_GetColorBuffer`); main.cpp has 3 guarded PS3 regions; rendergl.cpp `getprocaddress` → `ps3gl_GetProcAddress`; **all renderer files otherwise compile unmodified** (114 GL entry points suffice). Shader gaps closed with REAL cg microcode (cgcomp via `apt install nvidia-cg-toolkit` in WSL): ac_fp_overbright/mod_alpha4/interp_const/interp_refl; 13/13 FPs reproduce byte-identically; ARB_fragment_program gated on water program load. glshim tests still 68/0.
- **W2-B**: `build/out/ps3/ac_server.elf` (4.82 MB) + `ac_server.self` (fself, "SCE" magic, nm -u empty) via `make -f build/Makefile.ps3 self`. ENet LV2 backend in scripts/enet-ps3-compat (sendmsg/recvmsg missing → implemented; sin_len; netClose; net_errno; netCtl local IP; corrected byte-order). Leftover fixes landed: tools.cpp shm guard, stream.cpp PS3 branches, server.cpp:4806 IP fix, bot_waypoint lilswap, serverfiles.h dedup. Host server still runs (44 maps, proto 1300); endian 393/0; ENet host test 43/0.
- **W2-C**: RPCS3 harness works: `scripts/rpcs3-run.sh <self> <timeout>` (powershell/WMI launcher; vcruntime140 modal bypassed — it was process ancestry, not PATH). RPCS3 4.93 firmware present in clean tree; **SELFs boot to the loader and resolve all imports, but the guest PPU thread never starts** (0 `PPU[0x` lines, empty TTY.log) — hypothesis: `.lib.ent` aliases `.lib.stub`, so module_start/module_info land outside the loaded image. Build-side fix needed (wave 3). Screenshots impossible headless → in-guest framebuffer dump path planned.
- **W2-D**: audio integrated at source level: 5 audio TUs compile warning-free against ps3audio headers; oggstream 512 KB stack buffer → heap (measured 524448 → 160 B frame); ogg native-order PCM guard added; integration test 27/27 + wave-1 46/46.
- **W2-E**: `src/ps3input.*` drop-in module (HID→AC 108-row table, DS3 pad map, SDL2 translator), 251/251 host checks, ppu-g++ cross-compiles clean; docs/input.md has exact wave-3 call sites in main.cpp.

## Wave-3 dispatch (parallel, disjoint areas)

| Task | Owns | Goal |
|------|------|------|
| W3-A rpcs3-boot-fix (max) | scripts/rpcs3-*, docs/rpcs3-testing.md, build-ps3-logs/**, build/Makefile.ps3, build/Makefile.ps3client, build/config*.mk (signing/entry only) | Fix guest execution on RPCS3 (module_start/.lib.ent issue — compare with known-good PSL1GHT sample Makefile, try make_self_npdrm/.sprx/proper entry), get `PPU[0x` + non-empty TTY.log for hello.self, then boot ac_server.self AND ac_client.self, capture logs |
| W3-B input-wiring (high) | src/main.cpp, src/ps3input.*, docs/input.md, src/console.cpp (only if OSK needs it) | Wire ps3input into main.cpp at the exact call sites from docs/input.md; add OSK text input for console/chat; host server build + ps3 client build must stay green; input tests stay 251/0 |
| W3-C host-client-regression (high) | scripts/host-client-*, docs/host-client.md, build/Makefile.hostclient | Build full client on host in WSL (apt libsdl2-dev libsdl2-image-dev libopenal-dev zlib1g-dev; xvfb + LIBGL_ALWAYS_SOFTWARE=1), run with vendor/AC packages, load a map, /screenshot → PNG evidence; scripted |
| W3-D packaging (high) | docs/packaging.md, scripts/make-sfo.*, scripts/package-release.sh, README.md | PARAM.SFO/EBOOT.BIN layout, /dev_hdd0/game/ACPS3xxxx/USRDIR install dir, engine-only media policy (release script fails if packages/ leak), release checklist, README quickstart |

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
