# AssaultCube → PS3 (CFW/HEN) Port

A console port of AssaultCube 1.3.0.2 (Cube engine, zlib-style license) to the
Sony PlayStation 3 running custom firmware (CFW) or HEN, using **PSL1GHT** as
the SDK, **SDL2 (SDL_PSL1GHT)** for windowing/input where useful, and **ps3gl**
(an OpenGL 1.x fixed-function implementation written directly against RSX/GCM)
as the renderer.

**Where the project stands:** the engine builds for the PS3 as two signed SELFs
(client + dedicated server), the renderer draws a real map frame on RPCS3 at a
vsync-capped 60 fps, the dedicated server answers the protocol-1300 info probe
and the client joins it, every porting layer (endian, renderer shim, audio,
input, net, screenshot) has a host-runnable suite that is green, and an
engine-only release zip is assembled, media-gated and hash-recorded.

**What is *not* proven:** nothing has been booted on real hardware, audio has
never been heard (only the cellAudio feeder measured), the pad has never been
touched, and M3 (a *playable* client: same map on both sides, live gameplay
traffic, bots, demos) is still in progress. Gameplay, input and timing claims
below are file-format, host-test and RPCS3 evidence — see
[docs/packaging.md](docs/packaging.md) §10 and §12, and
[docs/PLAN.md](docs/PLAN.md) "Project status".

| milestone | state | commit | evidence |
|---|---|---|---|
| M0 Foundation (porting map, toolchain, endian, ps3gl, audio, platform+host server) | **closed** | `7d05ee0` | [docs/PLAN.md](docs/PLAN.md) "Wave-1 results", [docs/porting-map.md](docs/porting-map.md), [docs/build-ps3.md](docs/build-ps3.md), [docs/endian-audit.md](docs/endian-audit.md) |
| M1 Server on PS3 (runs, binds ports, answers protocol 1300) | **closed** | `22a051d` | [docs/server-port.md](docs/server-port.md), [docs/PLAN.md](docs/PLAN.md) "Wave-5 results" |
| M2 Client first frame (renders a map frame via ps3gl) | **closed** | `2b866ce` | [docs/renderer-integration.md](docs/renderer-integration.md) §12.8, [docs/rpcs3-testing.md](docs/rpcs3-testing.md) |
| M3 Playable client (join + gameplay + bots + demos) | **in progress** | — | [docs/netplay.md](docs/netplay.md) §11 (join proven, gameplay traffic not yet exercised) |
| M4 Package & release (engine-only SELF + docs + gate + known issues) | **closed** | this cut | [docs/packaging.md](docs/packaging.md) §11–§12, "Release" below |

---

## License & media policy

- **Engine code**: zlib-style license (see `vendor/AC/README.md` and
  <https://assault.cubers.net/docs/license.html>; the clone carries no
  `COPYING` file). We may modify and redistribute the engine; clause 4 forbids
  relicensing — keep the original license text in distributions
  ([docs/packaging.md](docs/packaging.md) §1, and `NOTICE.txt` in every
  release).
- **Game media (textures, sounds, models, maps) is NOT covered** by the engine
  license: it may only be redistributed as the unmodified official package.
  Therefore this project ships an **engine-only binary** (`.self`). At runtime
  it reads the game data from the user's own legally-obtained AssaultCube
  1.3.0.2 installation, mounted under a known path (default
  `/dev_hdd0/game/ACPS30001/USRDIR/` — see
  [docs/packaging.md](docs/packaging.md) §2–§3). This mirrors what the AC3DS
  port does.
- The policy is enforced **mechanically**: [scripts/package-release.sh](scripts/package-release.sh)
  assembles the release from an explicit list of inputs and fails the build
  (`exit 2`) if any file in the tree looks like game data — a data directory in
  the path, a media file extension, or a SHA-256 that matches the official
  `vendor/AC/packages` tree under any name. `scripts/package-release.sh
  --self-test` proves the gate passes a clean tree and refuses both leak
  shapes; see [docs/packaging.md](docs/packaging.md) §7 and §12.4.

---

## Quick start: PS3 install (CFW + HEN)

Full details, the signing differences and the release checklist:
**[docs/packaging.md](docs/packaging.md)**. The short version:

1. **Get the release** `ac-ps3-1.0.0-engine-only.zip` (§"Release" below) and
   copy the two title folders to the console's `/dev_hdd0/game/` over FTP:

   ```text
   ACPS30001/   PARAM.SFO  ICON0.PNG  PIC1.PNG  USRDIR/EBOOT.BIN   (client)
   ACPS30002/   PARAM.SFO  ICON0.PNG  PIC1.PNG  USRDIR/EBOOT.BIN   (dedicated server)
   ```

2. **Supply your own data**: copy the `config/`, `packages/` and (optionally)
   `demos/` directories of your own legally obtained AssaultCube 1.3.0.2 into
   `USRDIR/` next to `EBOOT.BIN`. The engine roots every relative path it opens
   (`./packages/...` → `<USRDIR>/packages/...`) at that directory, so a plain
   copy is enough — no config, no symlinks. Launch from the XMB game column.
3. **No PKG and no re-signing** is needed:
   - **CFW** (signature checks patched): `ACPS30001` carries the CEX-signed
     client (`make_self`), `ACPS30002` the fake-signed dedicated server
     (`fself`). Both are already signed in the zip — copy and run.
   - **HEN** (homebrew enabler on OFW): the folder install works the same way
     on a HEN build that allows homebrew launch; if yours refuses the folder
     app, load `USRDIR/EBOOT.BIN` directly from a file manager that starts
     SELF/ELF (multiMAN, webMAN) instead of from the XMB icon.
   - The dedicated server needs its own title because the XMB cannot pass a
     `-d` argument to an installed app ([docs/packaging.md](docs/packaging.md)
     §2.1). A `-DSTANDALONE` build is installed, not a flag.
4. **RPCS3** needs no install at all: `rpcs3.exe --no-gui
   build/out/ps3client/ac_client.self`. RPCS3 does not check signatures, so it
   is not a test of the CFW/HEN path
   ([docs/rpcs3-testing.md](docs/rpcs3-testing.md)).

**This project does not and will not ship AssaultCube's game media.** Obtain
AssaultCube 1.3.0.2 from <https://assault.cubers.net/download.html> and use
your own copy.

---

## Quick start: host development (Windows + WSL2, or plain Linux)

The port is developed and compile-checked on the host, so a change can be
attributed to the port rather than to the console. Two supported flavours:

| what | command | output |
|---|---|---|
| host **server** (MinGW, Windows) | `make -f build/Makefile.host` | `build/out/ac_server.exe` |
| host **server** unit test | `make -f build/Makefile.host check` | `build/out/ps3platform_test.exe` |
| host **client** (Linux/WSL2, real GL) | `scripts/host-client-build.sh` | `build/out/hostclient/ac_client` |
| host **client** render smoke | `scripts/host-client-run.sh` | PNG in `build-ps3-logs/host-client/` |
| PS3 **client** SELF | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client all'` | `build/out/ps3client/ac_client.{elf,self,fake.self}` |
| PS3 **server** SELF | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'` | `build/out/ps3/ac_server.{elf,self}` |

All PS3 cross-builds go through [scripts/wsl.sh](scripts/wsl.sh), which
re-enters the `ps3dev` WSL2 distro; the toolchain itself is documented in
**[docs/build-ps3.md](docs/build-ps3.md)** (prebuilt SDK install is
`scripts/01-…` + `scripts/02-…`, ~2 minutes). `bash scripts/ps3dev-env.sh` sets
`PS3DEV`/`PSL1GHT`/`PATH` for any shell; the Makefiles do not need it, a manual
`ppu-gcc` invocation does.

Host client details and the Xvfb recipe:
[docs/host-client.md](docs/host-client.md).

---

## Testing

Seven host suites, each with the script that runs it — no console, no RPCS3.
Totals below were re-run on this tree (`HEAD = 8bcbb85`, 2026-12-05) while the
release was cut:

| suite | command | result | covers |
|---|---|---|---|
| endian | `sh tools/tests/run_endian_test.sh g++` | **393 checks, 0 failures** | big-endian wire/disk formats, forced-swap paths ([docs/endian-audit.md](docs/endian-audit.md)) |
| glshim | `sh tools/tests/glshim_test.sh` | **106 checks, 0 failures** | the GL1.x → RSXGL/ps3gl shim ([docs/renderer-architecture.md](docs/renderer-architecture.md)) |
| audio | `sh tools/tests/audio_test.sh` | **56 checks, 0 failures** | ps3audio mixer/OpenAL shim ([docs/audio-port.md](docs/audio-port.md)) |
| audio_integration | `sh tools/tests/audio_integration_test.sh` | **27 checks, 0 failures** | AC's own audio TUs against the shim (MinGW host) |
| input | `sh tools/tests/input_test.sh` | **251 checks, 0 failures** | pad/kb/mouse mapping ([docs/input.md](docs/input.md)) |
| security | `sh tools/tests/security_test.sh g++` | **346 checks, 0 failures** | untrusted map/demo/server input ([docs/security-hardening.md](docs/security-hardening.md)) |
| shot | `sh tools/tests/shot_test.sh` | **47 checks, 0 failures** | PNG screenshots of the RSX colour buffer ([src/ps3shot.c](src/ps3shot.c)) |

Plus the renderer smoke (`scripts/host-client-run.sh`, Xvfb + llvmpipe) and the
netplay harness (`scripts/netplay-host-test.sh`,
`scripts/netplay-rpcs3-test.sh` — see [docs/netplay.md](docs/netplay.md)).
If a suite reports `cannot execute binary file: Exec format error`, a stale
WSL-built object tree is being linked by the MinGW run: delete
`build/out/<suite>/` and re-run (this happened for `audio`, `input` and `shot`
on the Windows host).

CI runs the same suites on `ubuntu-latest` and cross-builds both SELFs:
[.github/workflows/ci.yml](.github/workflows/ci.yml), explained in
[docs/build-ps3.md](docs/build-ps3.md) §11.1. **The workflow has not been run on
a runner yet** — it is YAML- and bash-validated only.

---

## Controls

**Keyboard + mouse**: the stock AssaultCube binds, unchanged — WASD, mouse to
look, left/right click to fire/alt-fire, `R` reload, `Q` previous weapon,
`E` use, `T` chat, `Tab` scores, `Esc` menu.

**DualShock 3 / Sixaxis**: mapped in [src/ps3input.cpp](src/ps3input.cpp) and
documented with the bit table in [docs/input.md](docs/input.md) §4. No
`config.cfg` edit is needed — every pad button sends a stock AC keycode:

| DS3 | action | DS3 | action |
|---|---|---|---|
| left stick | move (W/A/S/D) | right stick | look (mouse delta) |
| CROSS | jump | CIRCLE | knife |
| SQUARE | reload | TRIANGLE | previous weapon |
| R1 / R2 | fire | L1 | crouch |
| L2 | alt fire (iron sight) | L3 | weapon menu |
| R3 | quick-nade | START | menu / escape |
| SELECT | scores | D-pad | forward / back / strafe |

The pad and the mouse share `sensitivity`/`invmouse`, because the stick is
scaled into AC mouse units rather than into its own axis. The pad map is
host-tested (251 checks) but has **never been exercised on hardware** — see
"Known issues".

---

## Release

```bash
scripts/package-release.sh --dry-run    # assemble + media gate, no zip
scripts/package-release.sh --self-test  # gate must pass one shape, refuse two
scripts/package-release.sh              # -> build/out/release/ac-ps3-<ver>-engine-only.zip
```

The 11-entry zip carries `README.txt` (install steps), `NOTICE.txt` (licenses),
`SHA256SUMS.txt`, and the two title directories with `PARAM.SFO`
(`ACPS30001`/`ACPS30002`), generated `ICON0.PNG`/`PIC1.PNG` and
`USRDIR/EBOOT.BIN`. Publish the sha256 the script prints; `.self` files are not
bit-reproducible (`make_self`/`fself` padding), the `.elf` is.

**Current cut (wave 8, 2026-12-05 19:05 UTC):** re-cut after fixing two PKG
defects that made the XMB show "Corrupted data" / install error `0x80029563`:
(1) `pkg` was invoked without a trailing slash on the source dir, so entry
names were stored as `/USRDIR/EBOOT.BIN` — the tool's `strcmp` against
`USRDIR/EBOOT.BIN` then failed and the EBOOT was packed as *raw data* instead
of *NPDRM SELF*; (2) the Type field patch (`0x80000001` → `0x00000001`) ran
*before* `package_finalize`, which rewrites it back — it now runs after.
Both PKGs verified against the known-good `ioquake3_ps3.pkg`: same header
layout, Type `0x00000001`, EBOOT entry `NPDRM SELF`, no leading slashes.

```text
ac-ps3-1.0.0-engine-only.zip   6 408 488 bytes, 11 entries
sha256  8f4ef6f4b1adf20ee0b1bac80447ec07a97cccef02606fc1a714af5ff9d809a3
gate    PASS, all three rules live (path, name, hash) + post-zip check PASS
pkgs    ACPS30001.pkg 1 745 424 B  sha256 78292a0b7543d45991862c95a8cb0916f27dc886f8a23f1d5519702c5bbb3637
        ACPS30002.pkg   538 208 B  sha256 d5d3867eec9774a6e429597c4828e38376ad6e85533620e6db797f3c5af5d2de
        raw `pkg` output (NO package_finalize), like the hardware-verified
        ioquake3 PKGs: Type=0x00000001, EBOOT entry = NPDRM SELF, content-id
        suffix ...0000, debug-encrypted data area, PS3_SYSTEM_VER 01.8000, SFO layout identical to
        the working ioquake3 SFO (TITLE dmax 0x80, TITLE_ID dmax 0x10, LICENSE 0x200)
inputs  client EBOOT = ac_client.npdrm.self 1 721 408 B (NPDRM self type 8,
        content-id UP0001-ACPS30001_00-0000000000000000) sha256 f2440b44…
        server EBOOT = ac_server.npdrm.self   522 928 B (same, ACPS30002) sha256 64dd91b4…
        ACPS3_SIGNING=fake|retail ships the fself/make_self variants instead
note    the zip's EBOOT.BIN is the fself build (keyrev 0x8000) for direct
        multiMan/webMAN folder boot, while the PKGs carry the NPDRM build
        (self type 8) for XMB install -- HEN refuses NPDRM EBOOTs on the
        file-manager boot path and refuses plain SELFs on the XMB path
```

The client binary carries an early boot trace: every boot appends milestones
to `/dev_hdd0/acps3-boot.log` (constructor, platform init, root, video up,
mainloop, clean shutdown), so a hardware boot that soft-launches back to the
XMB still leaves a readable trace via multiMan's file manager.

Superseded cuts: W7-C `c61ae819…` (3 450 512 B), wave-6 `c61ae819…`
(3 445 817 B). Inputs, gate log and per-file sums:
[docs/packaging.md](docs/packaging.md) §11 (wave-6 cut), §12 (W7-C cut) and §13 (this cut).

Version policy: the zip stays **1.0.0**. Nothing user-visible has been added
since the wave-6 cut — wave 7 is visual/perf and gameplay work on the same
feature set, so a bump would mislabel it. The version is bumped when M3 closes.

---

## Known issues

**Rendering / gameplay gaps (RPCS3-visible, no console needed to reproduce)**

1. **Fog is not applied.** `GL_FOG` is tracked and the `fog_color`/`fog_params`
   uniforms are uploaded, but no shipped fragment program consumes them (linear
   fog needs a per-vertex factor the shared vertex program does not pass, and
   the RSX has no fog unit). Maps therefore read as a hard horizon at the clear
   colour, with a slightly early far-plane pop
   ([docs/renderer-integration.md](docs/renderer-integration.md) §6.5, R4, V2/V6).
2. **Water reflection/refraction is off.** `GL_ARB_fragment_program` is not
   advertised at init order, so AC keeps water off ([docs/renderer-integration.md](docs/renderer-integration.md)
   §12.3, R13); with it forced on, a full-frame reflection capture is a
   readback + transfer per frame that has not been costed yet.
3. **No shadows on PS3.** `dynshadow` defaults to 0 because `genshadow()` reads
   back `GL_RED`, and stencil shadows never run because `stencilbits` stays 0
   although the GCM surface is Z24S8. Both are one-line/one-readback fixes owned
   by the renderer ([docs/renderer-integration.md](docs/renderer-integration.md)
   §12.7 V3/V4).
4. **Flat lighting in world batches** — some world geometry falls back to
   `modulate` instead of AC's per-vertex lighting (signature
   `00000000aa42c1a1`), under active work in wave 7
   ([docs/renderer-integration.md](docs/renderer-integration.md) §6).
5. **M3 is open**: the client joins a server that runs a map it has staged
   ([docs/netplay.md](docs/netplay.md) §11.4), but the gameplay packets
   (`SV_POS`, `c2sinfo`, `SV_SOUND`), bots and demo playback have not been
   exercised on the console side.

**Hardware-only items — cannot be closed here**

6. **Nothing has been booted on a PS3.** All runtime evidence is RPCS3. A
   `.self` that packages and boots in the emulator is not a `.self` that runs on
   CFW/HEN; the first console boot is the real test of `PARAM.SFO`, the folder
   install and the loader ([docs/packaging.md](docs/packaging.md) §10).
7. **Real RSX timing is unknown.** `[ps3perf] 60 fps (vsync) / draw 2.0 ms` is
   measured in RPCS3, which is not a timing reference for RSX/GCM throughput.
8. **Audio has never been heard.** The cellAudio port opens, the feeder runs at
   a 5.33 ms cadence for 131 s with no starvation (`short 0`) and a 37 632-frame
   selftest tone is produced — nobody has listened on a TV/speakers, and menu
   music is unverified ([docs/audio-port.md](docs/audio-port.md)).
9. **The DualShock 3 map is untested on hardware.** The bit tables are
   host-tested; pad enumeration and deadzones on a real console are not.
10. **XMB/PKG packaging is documented, not exercised.** Folder install is the
    recommended path; §8's PKG recipe has never been built
    ([docs/packaging.md](docs/packaging.md) §8).
11. **The icons are generated placeholders** (valid PNGs, CRCs checked) —
    nobody has looked at them on a TV.

**Build / tooling**

12. A *quiet* client build (diagnostics off) does not link: `src/server.cpp`
    calls `acps3_debugputval()`, declared only under `ACPS3_THREAD_DEBUG`
    ([docs/renderer-integration.md](docs/renderer-integration.md) §12.9 X1). The
    default `scripts/wsl.sh -c 'make -f build/Makefile.ps3client all'` links and
    signs, which is what the release ships.
13. `scripts/.gitattributes` pins `scripts/` to LF, but the rest of the tree
    follows the checkout (`core.autocrlf=true` here), so a CRLF-restored
    `tools/tests/*.sh` must be `dos2unix`-ed before WSL's `sh` will accept it.
14. On the Windows host, stale WSL-built objects make a MinGW suite fail with
    `Exec format error`; delete `build/out/<suite>/` (see "Testing").

---

## Documentation

| document | what it covers |
|---|---|
| [docs/PLAN.md](docs/PLAN.md) | master plan, decisions, waves, **final "Project status" section** (milestones + commits + remaining work) |
| [docs/feasibility-notes.md](docs/feasibility-notes.md) | why this port is possible at all |
| [docs/intake-notes.md](docs/intake-notes.md) | upstream intake: what is where in the 1.3.0.2 tree |
| [docs/porting-map.md](docs/porting-map.md) | generated subsystem / GL-call / endian inventory |
| [docs/build-ps3.md](docs/build-ps3.md) | SDK install, samples, ELF→SELF signing, pinned commits, **CI (§11.1)** |
| [docs/endian-audit.md](docs/endian-audit.md) | big-endian serialization audit and the fixes |
| [docs/renderer-architecture.md](docs/renderer-architecture.md) | GL 1.x-on-RSXGL/ps3gl shim design |
| [docs/renderer-integration.md](docs/renderer-integration.md) | renderer bring-up, dynshadow, fog, water, perf, **visual diffs (§12.7)** |
| [docs/audio-port.md](docs/audio-port.md) | OpenAL → cellAudio shim design, RPCS3 audio evidence |
| [docs/input.md](docs/input.md) | pad/keyboard/mouse mapping, on-screen keyboard, SDL2 path |
| [docs/server-port.md](docs/server-port.md) | platform layer, path rooting, dedicated server |
| [docs/netplay.md](docs/netplay.md) | ENet on PS3, host/RPCS3 netplay harness, **client join (§11)** |
| [docs/host-client.md](docs/host-client.md) | the Linux host client + Xvfb regression harness |
| [docs/rpcs3-testing.md](docs/rpcs3-testing.md) | RPCS3 setup and what it can/cannot prove |
| [docs/security-hardening.md](docs/security-hardening.md) | untrusted-input hardening and the SDK pin |
| [docs/packaging.md](docs/packaging.md) | install layout, PARAM.SFO, CFW/HEN signing, media gate, **release runs §11–§12** |

---

## Layout

```text
ac-ps3/
  README.md            <- this file
  docs/                <- design + verification documents (table above)
  src/                 <- working port tree (copy of vendor/AC/source/src, patched)
  vendor/AC/           <- pristine upstream clone (assaultcube/AC @ 1.3.0.2). DO NOT EDIT.
  build/               <- Makefiles (host, host-client, PS3 server, PS3 client) + config.mk
  scripts/             <- toolchain/build scripts, ci helpers, make-sfo.py, package-release.sh
  tools/tests/         <- host-runnable test suites (endian, glshim, audio, input, security, shot)
  build-ps3-logs/      <- per-wave evidence (RPCS3 logs, TTY sources, screenshots, notes)
  .github/workflows/   <- ci.yml (host suites, PS3 SELFs, release zip)
```

## Conventions for all contributors (including subagents)

1. Match upstream AC code style: no STL in engine code, C++03-compatible,
   same brace/indent style as the file being edited.
2. Platform code goes behind `#ifdef PS3` (defined by the PS3 build) — never
   `#ifdef _WIN32`-only assumptions.
3. Big-endian correctness is mandatory: the PPU is big-endian; all disk/network
   formats must be explicitly little-endian on the wire/disk.
4. Do not modify anything under `vendor/`.
5. Engine-only distribution: never copy `vendor/AC/packages/**` media into a
   distributable. Releases are cut with `scripts/package-release.sh`, which
   refuses to package a tree containing game data
   ([docs/packaging.md](docs/packaging.md) §7).
6. If a tool call fails with a 502/server error, retry up to 3 times.
