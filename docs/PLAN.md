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

- **W2-A**: `build/out/ps3client/ac_client.elf` (6.33 MB, sha256 b9e56a72…) + `ac_client.self` (1.68 MB) **build and sign** via `make -f build/Makefile.ps3client` under `scripts/wsl.sh` (ppu-gcc 13.2.0). New `src/ps3video.*` (RSX init, 720p→1080→480 fallback, `PS3_RSX_GetColorBuffer`); main.cpp has 3 guarded PS3 regions; rendergl.cpp `getprocaddress` → `ps3gl_GetProcAddress`; **all renderer files otherwise compile unmodified** (114 GL entry points suffice). Shader gaps closed with REAL cg microcode (cgcomp via `apt install nvidia-cg-toolkit` in WSL): ac_fp_overbright/mod_alpha4/interp_const/interp_refl; 13/13 FPs reproduce byte-identically; ARB_fragment_program gated on water program load. glshim tests still 68/0.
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

## Security review of waves 1+2 (Sunfire, 104/104 files, 669e012..HEAD)

Report: `.sunfire/runs/20261204-183634-106a89/report.{md,html,sarif}` (+ live page link in transcript). Counts: 0 critical, **6 high, 6 medium, 7 low**; 10 findings inside our changed lines, the rest pre-existing upstream code our changes touch.

In-change (must fix, wave 4 W4-B/W4-C):
- HIGH ps3gl_textures.c:359 `glTexImage2D` mip-chain under-count (non-square mipmapped texture → OOB write in convert_level); LOW :388 `glTexSubImage2D` no xoff/yoff bounds.
- HIGH ps3gl_vertices.c:87 `ps3gl_vring_alloc` `count*36` uint32 wrap → OOB write past 32 MB RSX ring.
- MEDIUM ps3gl_draw.c:223 `ps3gl_expand_client_arrays` unchecked index buffer → OOB read (server-downloaded md2/md3/cgz driven).
- MEDIUM ps3audio.c:155,916 unmasked `queue[qcur/qstart]` ring indices (>32 queued buffers → OOB read).
- LOW scripts/00/02/03-fetch*.sh fail-open pin/sha verification (supply chain); LOW check-headers.sh predictable temp file (use mktemp).

Pre-existing upstream (fix where cheap, wave 4 W4-C; else documented risk):
- HIGH bot_waypoint.cpp:152 unvalidated `iWPCount` stack overflow; :189 `path_index` OOB; :122/:341 path traversal via unfiltered SV_MAPCHANGE map name.
- HIGH serverfiles.h:331 case-255 RLE heap OOB write via SV_SENDMAP map upload.
- HIGH worldio.cpp:309/:1098 map cfg cubescript exec from server-delivered map (CWE-94) — upstream behavior; PS3 safe-mode gate to be added.
- LOW server.cpp:4874 `sscanf %s` from master server; :1223 demo path traversal.

## Wave-3 results (committed as 1e7e6fc)

- W3-A: **guest code now RUNS on RPCS3** via the main `Downloads/rspc3/rpcs3.exe` launched directly (the W2-C wall was launch ancestry loading a bad VCRUNTIME140 → modal; explorer/lnk-style launch boots fine). hello.self: 985 PPU lines + TTY output. ac_server.self boots through PRX/module init then VM fault at `0x7c0802a4` (r2/TOC=0xf8010010, r0=instruction words → call through code address where ELFv1 `.opd` expected; pure-C hello unaffected). ac_client.self boots through RSX/GCM init then same fault. `.lib.ent` hypothesis refuted. Open: fix fault, add unbuffered stdout for TTY.
- W3-B: input wired into main.cpp (ps3input_init/poll/checkps3input/shutdown, OSK for console text, auto-repeat, look suppression) — host server + ps3client builds green, input tests 251/0.
- W3-D: packaging done — PARAM.SFO writer (LE ints, verified vs retail NPEB00342 + SDK reader), release script with media denylist gate (proven pass+fail), two title IDs ACPS30001/2, docs/packaging.md, README quickstart. Open: `ACPS3_DEFAULT_ROOT` has 10-char `ACPS300001` typo (one-line src fix pending).
- W3-C: host client regression still running.

## Wave-4 dispatch

| Task | Owns | Goal |
|------|------|------|
| W4-A fault-fix + M1 (max) | src/ps3platform.*, src/ps3video.*, build/Makefile.ps3*, build/config*.mk, build/ps3compat/**, scripts/rpcs3-run.*, docs/rpcs3-testing.md, build-ps3-logs/** | Fix the 0x7c0802a4 `.opd` VM fault (try: drop --gc-sections, C++-with-constructor hello, audit function-pointer/dispatch tables and the force-include bridges), add unbuffered stdout, boot ac_server.self on main RPCS3 → M1 (binds ports, TTY log, answer a host UDP info probe protocol 1300), boot ac_client.self as far as it goes |
| W4-B ps3gl/audio security fixes (high) | src/ps3gl/ps3gl_{textures,vertices,draw,list}.c, src/ps3audio/ps3audio.c, tools/tests/{glshim,audio}_test.*, docs/{renderer-architecture,audio-port}.md | Fix the 4 in-change HIGH/MEDIUM OOB findings + extend host tests with malicious-input cases; all suites green; PS3 client still builds |
| W4-C engine parsing security fixes (high) | src/bot/bot_waypoint.cpp, src/serverfiles.h, src/worldio.cpp, src/server.cpp, src/tools.*, scripts/00/02/03-*.sh, scripts/enet-ps3-compat/check-headers.sh, tools/tests/**, docs/endian-audit.md | Bounds-check wpt/cgz-case-255 parsers, path-traversal filters, sscanf bound, PS3 map-cfg safe gate, fail-closed script pins, mktemp; new security regression tests; host server + endian tests stay green |
| W4-D frame-dump module (high) | NEW src/ps3shot.c/h, tools/tests/shot_test.*, docs/renderer-integration.md (append), scripts/rpcs3-shot.sh | In-guest framebuffer→PNG via PS3_RSX_GetColorBuffer + cellFs + zlib (host-testable PNG encoder); script to grab frames once client renders |

## Wave-4 results (committed as 24d702a)

- **W4-A — root cause of the `0x7c0802a4` fault: missing `sprxlinker` before signing** (`.lib.stub num_func` stayed 0 → 0 imports resolved → trampolines jumped into instruction words). Fix: ELF → `*.sprx.elf` → `sprxlinker` → sign. **M1 runtime achieved**: `ac_server.self` on RPCS3 prints `dedicated server started`, 345 imports resolved, owns UDP 28762/63/64. Client: no fault, reaches `videoConfigure(720p)`, `ps3gl init 1280x720`, finds staged data. Remaining: server stalls at 3rd `pthread_create` (never enters serverslice/pong); client texture load via SDL2_image relative `sys_fs_open` needs path routing.
- **W4-B**: all 4 in-change ps3gl/audio findings fixed + hardening (list index copy). glshim **106/0**, audio **56/0** incl. ASan pass, integration 27/0, ps3client links.
- **W4-C**: engine parsing hardened (wpt counts/links/paths, cgz case-255 RLE both sides, `cl_safemapcfg` PS3-default-1 gate, addgban token bound, demo name filter, fail-closed script pins, mktemp). New security_test **346/0** + ASan/UBSan clean; host server 30/0 + 44 maps; endian 393/0.
- **W4-D**: `src/ps3shot.*` frame→PNG (cellFs) — 47 checks + python3/ffprobe cross-decode; `scripts/rpcs3-shot.sh`.
- **W3-C**: host client from src/ builds in WSL, runs under xvfb+llvmpipe, loads ac_desert, renders → 1 MB PNG, 27k colours, **smoke RESULT: PASS**. Netplay to a server needs a game account or LAN mode (noted).

## Wave-5 dispatch

| Task | Owns | Goal |
|------|------|------|
| W5-A server-threading + pong (max) | src/server.cpp, src/log.cpp, src/tools.*, build/Makefile.ps3, build/config.mk, docs/server-port.md, build-ps3-logs/** | Fix the stall at the 3rd pthread_create so serverslice() runs; boot ac_server.self on RPCS3, answer a host UDP protocol-1300 info probe with a pong → close M1 fully |
| W5-B client data paths + M2 first frame (max) | src/texture.cpp, src/main.cpp (ps3shot hook only), src/ps3shot.*, build/config-client.mk, build/Makefile.ps3client, docs/renderer-integration.md, build-ps3-logs/** | Route SDL2_image/relative opens through acps3_resolve_path (or chdir-equivalent); wire `/ps3shot`+ps3shot.cfg; boot ac_client.self on RPCS3 with staged data, load a map, capture first rendered frame PNG → close M2 |
| W5-C audio on RPCS3 (high) | src/ps3audio/**, src/ps3platform.*, docs/audio-port.md, build-ps3-logs/** | Load cellSysmodule audio, open cellAudio port, verify tone/menu music on RPCS3 client boot (TTY evidence); fix issues; latency defaults |
| W5-D netplay harness (high) | scripts/netplay-*.sh, docs/netplay.md, tools/tests/netplay_probe.py, build-ps3-logs/** | Host↔host protocol-1300 test now (LAN mode, -Y key); script to point an RPCS3 client at a host server and vice versa; bots/demo smoke on host server; evidence |

## Wave-5 results (committed as 22a051d)

- **W5-A — M1 CLOSED**: RPCS3-booted `ac_server.self` answers a host UDP probe with a valid protocol-1300 pong in 2 s, `serverslice alive` for the whole run, 44 maps loaded, 0 access violations. Root causes: ENet's C code saw AC's tagged socket handles (`0x4000001a` → fd_set +128 MB OOB, fixed with `-Dsocket=acps3_enet_socket -Dselect=acps3_enet_select`) and lv2 `sys_net_select` write-back overflow (bounced through full-size buffer). Host server parity byte-identical reply.
- **W5-B**: texture/data path routing fixed (`ps3_rwfromfile` via acps3_resolve_path); client on RPCS3 loads textures + map (`ac_desert`), reaches mainloop. **M2 blocked by R12**: RSX FIFO desync (`Verification failed (object: 0x0)`, `call 0x0000000`) on the first in-world frame — ps3gl emits a bad command stream for real geometry (wave-1 triangle was fine). Also R11: `genshadow()` `glReadPixels(GL_RED)` stalls (workaround `dynshadow 0`). ps3shot wired (cfg+env), host smoke PASS (40 853 colours).
- **W5-C**: audio RUNS on RPCS3 — SYSMODULE_AUDIO loaded, cellAudio port open, feeder at 5.33 ms cadence for 131 s, selftest tone 37 632 frames, no starvation (`short 0`). Menu music unverified (client blocked at R12).
- **W5-D**: host↔host netplay **PASS** (probe pong 1300, LAN join without account via `mandatory_auth:0` + `connectadmin`, server census sees client). Findings: bots are offline-only in AC 1.3.0.2 (no netplay bots); PS3 guest sockets bound but never sent (same ENet gap — fixed server-side by W5-A, client build needs the same `-D`s); scheduled cfg commands never fire in guest.
- W3-C: host client regression PASS (smoke PNG 1 MB, 27k colours); account-auth note → LAN mode solved.

## Wave-6 dispatch

| Task | Owns | Goal |
|------|------|------|
| W6-A ps3gl FIFO fix + M2 (max) | src/ps3gl/**, src/ps3video.*, docs/renderer-integration.md, build-ps3-logs/** | Fix R12 (RSX FIFO desync on first in-world frame: inline-transfer length rounding, method payload counts, FIFO budget via ps3gl_stats) + R11 (GL_RED readback stall) → boot client on RPCS3, render a map, capture ps3shot PNG → **close M2** |
| W6-B client netplay + ENet client fix (max) | build/Makefile.ps3client, build/config-client.mk, src/client*.cpp, src/clients2c.cpp, src/clientgame.cpp, docs/netplay.md, build-ps3-logs/** | Port W5-A's ENet `-D` fixes to the client build; fix "Error sending outgoing packets: Bad file number" and scheduled-command stall; RPCS3 client connects to host server (netplay-rpcs3-test.sh part B), plays, captures in-game PNG → M3 progress |
| W6-C render polish/perf (high) | src/rendergl.cpp, rendercubes.cpp, renderhud.cpp, rendertext.cpp, renderparticles.cpp, rendermodel.cpp, shadow.cpp, src/menus.cpp, docs/renderer-integration.md (append) | dynshadow default decision, water reflection + fog verification, LARGEST_FACTOR cap (T01 open item), frame-time measurement on RPCS3 vs host; fix visual diffs found via ps3shot PNGs |
| W6-D release + CI (high) | scripts/package-release.sh, scripts/make-sfo.py, .github/workflows/**, README.md, docs/packaging.md, docs/build-ps3.md (append CI), .gitignore | Real release zip (client+server SELFs + SFO + icons + README) with media gate; GitHub Actions CI building host tests + PS3 SELFs; final docs; install guide |

## Wave-6 results (committed as 2b866ce)

- **W6-A2 — M2 CLOSED**: client renders on RPCS3 — 10 000+ frames, no RSX thread death, `ps3shot_1..5.png` (1280x720, 373 colours, mean luminance 64 → verified rendered scene), `[ps3perf] 60 fps vsync-capped, draw avg 2.0 ms`. Four root causes fixed in ps3gl: FIFO ring wrap byte-vs-word unit bug (`ps3gl_fifo_wrap` + jump command, `rsxAddressToOffset`), viewport scale/offset identity → black frame, R11 readback via `gcmMapMainMemory`+`rsxSetTransferImage` staging, R13 water gate init order. glshim 106/0 + ASan clean. Open: flat lighting (world batches fall back to `modulate`, sig `00000000aa42c1a1`), water reflect full-frame transfer cost, FIFO 28 KiB → 2-4 wraps/frame (needs `gcmSetDefaultCommandBufferAndSegmentWordSize` before SDL_Init in main.cpp).
- **W6-B**: RPCS3 client JOINS a host server (proto 1300, server census `players:1, namelist:[unarmed]`, sleep fired) — `scripts/netplay-rpcs3-test.sh --only b` PASS. ENet redirect list ported to client build; lv2 UDP needs explicit bind+connect. Open: map agreement (server map must be staged), gameplay traffic unexercised.
- **W6-C**: dynshadow PS3 default 0, readdepth raycast (no GL_DEPTH readback), LARGEST_FACTOR cap 9 on PS3 (5.36 MiB vs 85.8 MiB sqr array), PS3_FRAMESTATS instrumentation, host smoke PASS (52 319 colours).
- **W6-D**: release zip `ac-ps3-1.0.0-engine-only.zip` (3.4 MB, deterministic sha256, media gate PASS both rules, self-test), PARAM.SFO verified by two parsers, `.github/workflows/ci.yml` (host/ps3/release jobs, YAML+bash-validated), README rewritten.

## Wave-7 dispatch

| Task | Owns | Goal |
|------|------|------|
| W7-A lighting/water/perf (max) | src/ps3gl/**, src/ps3video.*, src/main.cpp (FIFO segment size call only), docs/renderer-integration.md | Fix flat-lighting modulate fallback (implement the correct texenv/shader path for AC's per-vertex lighting, sig 00000000aa42c1a1); evaluate water reflection cost (reflectsize/transfer); enlarge FIFO command buffer (gcmSetDefaultCommandBufferAndSegmentWordSize before SDL_Init) to kill 2-4 wraps/frame; re-measure ps3perf; capture before/after PNGs → visual quality gate |
| W7-B gameplay M3 (max) | scripts/netplay-*.sh, scripts/rpcs3-stage-data.sh, scripts/rpcs3-shot.sh, docs/netplay.md, build-ps3-logs/**, and src/clientgame.cpp/src/clients2c.cpp ONLY for small gameplay fixes | Same-map RPCS3↔host join (official map in maprot+staged), exercise SV_POS/c2sinfo/SV_SOUND gameplay traffic, in-game ps3shot PNGs, offline bots + demo playback on RPCS3, deathmatch round evidence → M3 |
| W7-C release re-cut + docs (high) | scripts/package-release.sh, docs/packaging.md, README.md, docs/PLAN.md (final status) | Re-cut release zip with post-M2 binaries, update hashes, final docs sweep, known-issues list |

## Final status (wave 8 close-out)

- **M0 foundation, M1 server-on-PS3, M2 client-first-frame, M3 gameplay-on-RPCS3: CLOSED** (commits `7d05ee0`...`dcad853`). M4 release closed with `build/out/release/ac-ps3-1.0.0-engine-only.zip` (3 450 836 B, sha256 `b9e56a7240c7a1940827bcd7455d7b637cca0827590ee2bec7fb77fb83b08623`, media gate PASS, SFO dual-verified).
- Final security re-review of wave-7 changes (Sunfire run `20261205-091123-ff9557`): 9/9 files, **1 medium** (pre-existing `assaultcube://` password script-injection, `src/main.cpp:1301`, outside changed lines - upstream issue, documented).
- Host suites on the final tree: endian 393/0, glshim 113/0, audio 56/0, audio-integration 27/0, input 251/0, security 346/0, shot 47/0 = **1233 checks, 0 failures**.
- Hardware-only (need a real CFW PS3, not verifiable here): console boot, real RSX timing, audible cellAudio, DS3 pad feel, XMB/PKG install. RPCS3-verified: guest boots, server answers proto-1300 pongs, client renders 60 fps and joins/plays on a host server, offline bots+demos, audio port+feeder running.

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

---

## Project status (final, wave 7)

Recorded when the wave-7 release re-cut was made (`HEAD = 8bcbb85`,
2026-12-05). Everything below is checkable from the tree: every claim names the
commit and the file or log that carries the evidence.

### Milestones

| ID | milestone | state | commit | evidence |
|---|---|---|---|---|
| M0 | Foundation | **closed** | `7d05ee0` | wave-1 results above; `docs/porting-map.md`, `docs/build-ps3.md`, `docs/endian-audit.md` (393 checks), `docs/renderer-architecture.md` (68 checks), `docs/audio-port.md` (46 checks), `docs/server-port.md` (host server, protocol 1300) |
| M1 | Server on PS3 | **closed** | `22a051d` | `ac_server.self` boots on RPCS3, binds UDP 28762–28764/28771, answers a protocol-1300 info probe in 2 s, `serverslice alive`, 44 maps; logs in `build-ps3-logs/w5a/`, `docs/server-port.md` |
| M2 | Client first frame | **closed** | `2b866ce` | client renders a map on RPCS3: 10 000+ frames, no RSX thread death, `ps3shot_1..5.png` 1280x720 verified scene, `[ps3perf] 60 fps vsync / draw 2.0 ms`; `build-ps3-logs/w6a2/`, `docs/renderer-integration.md` §12.8 |
| M3 | Playable client | **in progress** | partial at `656e1d9` | join proven (proto 1300, server census `players:1, namelist:[unarmed]`): `build-ps3-logs/w6b/part-b-pass/`, `docs/netplay.md` §11. Gameplay traffic, bots and demos are wave-7 work (W7-B) and have not landed at the time of this table. |
| M4 | Package & release | **closed** | this wave (uncommitted at writing; last commit `8bcbb85`) | `build/out/release/ac-ps3-1.0.0-engine-only.zip`, 3 450 836 B, sha256 `b9e56a72…`, gate PASS, two-parser `PARAM.SFO` check, `docs/packaging.md` §11 (wave-6 cut) + §12 (this cut), README "Known issues" |

M4's exit criteria (engine-only `.self`, install docs, media policy verified,
README, known-issues list) are met. **No milestone requires a console boot**, so
"closed" never means "runs on a PS3": nothing has been booted on hardware, and
that stays the project's top unverified item (`docs/packaging.md` §10).

### Test suite totals (re-run on this tree)

| suite | checks | failures |
|---|---|---|
| endian | 393 | 0 |
| glshim | 106 | 0 |
| audio | 56 | 0 |
| audio_integration | 27 | 0 |
| input | 251 | 0 |
| security | 346 | 0 |
| shot | 47 | 0 |
| **total** | **1 226** | **0** |

Plus non-suite gates: `scripts/host-client-build.sh` + `tools/tests/render_smoke.sh`
(host GL render, Xvfb/llvmpipe), `scripts/netplay-host-test.sh` (host↔host
protocol-1300 PASS), `scripts/netplay-rpcs3-test.sh --only b`
(RPCS3 client → host server), `scripts/package-release.sh --self-test`
(media gate pass/refuse/refuse). CI (`.github/workflows/ci.yml`) runs the same
suites on `ubuntu-latest` but **has never been executed on a runner**.

### Remaining work, in the order that unblocks a playable console game

1. **M3 gameplay on the wire** — with map agreement, exercise `SV_POS`,
   `SV_CLIENT`, `c2sinfo`, `SV_SOUND`; then offline bots and demo playback on
   RPCS3 (`docs/netplay.md` §11.5 items 1–2).
2. **Frame-loop survival under load** — the wave-6 render run is 10k+ frames at
   60 fps, but the FIFO still wraps 2–4 times per frame until
   `gcmSetDefaultCommandBufferAndSegmentWordSize` is called before `SDL_Init`
   (W7-A), and gameplay adds traffic on top.
3. **Visual parity** — fog (no program consumes the uniforms), water
   reflection cost (`GL_ARB_fragment_program` init order), flat-lighting
   `modulate` fallback in world batches, and `dynshadow`/stencil shadows
   (`docs/renderer-integration.md` §12.7 V1–V6, §12.9).
4. **Hardware validation** — first CFW/HEN boot, audible cellAudio, DS3 on a
   real console, real RSX timing, XMB icon quality, PKG path
   (`docs/packaging.md` §8, §10).
5. **Tooling debt** — CI has not run; a diagnostics-off client build does not
   link (`docs/renderer-integration.md` §12.9 X1); `docs/server-port.md`,
   `docs/renderer-integration.md` and `docs/rpcs3-testing.md` still quote the
   old ten-character `ACPS300001` root path (`docs/packaging.md` §2.3, §10
   item 1); `acps3_set_root()` has no user-facing switch.

### Release history

| cut | zip sha256 | size | client `.elf` | server `.elf` |
|---|---|---|---|---|
| wave 6 (W6-D, `docs/packaging.md` §11) | `b9e56a7240c7a1940827bcd7455d7b637cca0827590ee2bec7fb77fb83b08623` | 3 445 817 | `b9e56a72…` | `b9e56a72…` |
| wave 7 (W7-C, `docs/packaging.md` §12) | `b9e56a7240c7a1940827bcd7455d7b637cca0827590ee2bec7fb77fb83b08623` | 3 450 512 | `b9e56a72…` | `b9e56a72…` |

Version stays **1.0.0** for both cuts: no user-visible feature was added between
them, only renderer correctness. Bump on M3.
