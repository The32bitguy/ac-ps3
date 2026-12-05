# AssaultCube → PS3 (CFW/HEN) Port

A console port of AssaultCube 1.3.0.2 (Cube engine, zlib-style license) to the
Sony PlayStation 3 running custom firmware (CFW) or HEN, using **PSL1GHT** as
the SDK, **SDL2 (SDL_PSL1GHT)** for windowing/input where useful, **RSXGL**
(OpenGL 3.1 core on the RSX) as the GL backend, and **ps3libraries** for
zlib/libpng/libjpeg/libvorbis/libogg.

Status: the engine builds for the PS3 (client + dedicated server SELFs), the
porting layers (endian, renderer shim, audio, input, net) have host-runnable
test suites, and an engine-only release zip is produced and gated. **Nothing
has been booted on hardware**, and RPCS3 does not yet start the guest PPU
thread — see [docs/PLAN.md](docs/PLAN.md) and
[docs/packaging.md](docs/packaging.md) §10.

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
- The policy is enforced **mechanically**: `scripts/package-release.sh`
  assembles the release from an explicit list of inputs and fails the build
  (`exit 2`) if any file in the tree looks like game data — a data directory in
  the path, a media file extension, or a SHA-256 that matches the official
  `vendor/AC/packages` tree under any name. `scripts/package-release.sh
  --self-test` proves the gate passes a clean tree and refuses both leak
  shapes; see [docs/packaging.md](docs/packaging.md) §7.

---

## Quick start: PS3 install (CFW/HEN)

Full details, CFW-vs-HEN signing differences and the release checklist:
**[docs/packaging.md](docs/packaging.md)**. The short version:

1. **Get the release** `ac-ps3-<ver>-engine-only.zip`
   (built by `scripts/package-release.sh`, §"Release" below) and copy the two
   title folders to the console's `/dev_hdd0/game/` over FTP:

   ```text
   ACPS30001/   PARAM.SFO  ICON0.PNG  PIC1.PNG  USRDIR/EBOOT.BIN   (client)
   ACPS30002/   PARAM.SFO  ICON0.PNG  PIC1.PNG  USRDIR/EBOOT.BIN   (dedicated server)
   ```

2. **Supply your own data**: copy the `config/`, `packages/` and (optionally)
   `demos/` directories of your own legally obtained AssaultCube 1.3.0.2 into
   `USRDIR/` next to `EBOOT.BIN`. The engine roots every relative path it opens
   (`./packages/...` → `<USRDIR>/packages/...`) at that directory, so a plain
   copy is enough — no config, no symlinks. Launch from the XMB game column.
3. **No PKG and no re-signing** is needed on CFW or HEN. `ACPS30001` ships the
   CEX-signed client SELF (`--client-self
   build/out/ps3client/ac_client.fake.self` packages the fake-signed variant if
   your firmware prefers it); `ACPS30002` is the `-DSTANDALONE` dedicated
   server, which needs its own title because the XMB cannot pass a `-d`
   argument to an installed app.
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

All PS3 cross-builds go through `scripts/wsl.sh`, which re-enters the `ps3dev`
WSL2 distro; the toolchain itself is documented in
**[docs/build-ps3.md](docs/build-ps3.md)** (prebuilt SDK install is
`scripts/01-…` + `scripts/02-…`, ~2 minutes). `bash
scripts/ps3dev-env.sh` sets `PS3DEV`/`PSL1GHT`/`PATH` for any shell.

Host client details and the Xvfb recipe:
[docs/host-client.md](docs/host-client.md).

---

## Testing

Seven host suites, each with the script that runs it — no console, no RPCS3:

| suite | command | covers |
|---|---|---|
| endian | `sh tools/tests/run_endian_test.sh g++` | big-endian wire/disk formats, forced-swap paths (393 checks) |
| glshim | `sh tools/tests/glshim_test.sh` | the GL1.x → RSXGL shim ([docs/renderer-architecture.md](docs/renderer-architecture.md)) |
| audio | `sh tools/tests/audio_test.sh` | ps3audio mixer/OpenAL shim ([docs/audio-port.md](docs/audio-port.md)) |
| audio_integration | `sh tools/tests/audio_integration_test.sh` | AC's own audio TUs against the shim (MinGW host) |
| input | `sh tools/tests/input_test.sh` | pad/kb/mouse mapping, 251 checks ([docs/input.md](docs/input.md)) |
| security | `sh tools/tests/security_test.sh g++` | untrusted map/demo/server input ([docs/security-hardening.md](docs/security-hardening.md)) |
| shot | `sh tools/tests/shot_test.sh` | PNG screenshots of the RSX colour buffer ([src/ps3shot.c](src/ps3shot.c)) |

Plus the renderer smoke (`scripts/host-client-run.sh`, Xvfb + llvmpipe) and the
netplay harness (`scripts/netplay-host-test.sh`,
`scripts/netplay-rpcs3-test.sh` — see [docs/netplay.md](docs/netplay.md)).

CI runs the same suites on `ubuntu-latest` and cross-builds both SELFs:
[.github/workflows/ci.yml](.github/workflows/ci.yml), explained in
[docs/build-ps3.md](docs/build-ps3.md) §11.1. **The workflow has not been run
on a runner yet.**

---

## Controls

**Keyboard + mouse**: the stock AssaultCube binds, unchanged — WASD, mouse to
look, left/right click to fire/alt-fire, `R` reload, `Q` previous weapon,
`E` use, `T` chat, `Tab` scores, `Esc` menu.

**DualShock 3 / Sixaxis**: mapped in `src/ps3input.cpp` and documented with the
bit table in [docs/input.md](docs/input.md) §4. No `config.cfg` edit is needed
— every pad button sends a stock AC keycode:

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
scaled into AC mouse units rather than into its own axis.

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
bit-reproducible (`make_self`/`fself` padding).

Wave-6 cut (two consecutive runs on the same inputs gave the same hash):

```text
ac-ps3-1.0.0-engine-only.zip   3 445 817 bytes, 11 entries
sha256  cec15d5c5cd6700b82199a5100b16252cc54552a961dd9ca4942a40ba1b6ea72
gate    PASS with all three rules live (path, name, hash) + post-zip PASS
```

Inputs, gate log, per-file sums: [docs/packaging.md](docs/packaging.md) §11.

---

## Known issues

1. **Nothing has been booted**: RPCS3 stops before the guest PPU thread starts
   and no console is available. All claims in these docs are file-format,
   layout and host-test evidence — a `.self` that packages cleanly is not a
   `.self` that runs.
2. **`tools/tests/glshim_test.sh` is red** while `src/ps3gl/` is being reworked
   (`ps3gl_main.c` does not preprocess at the time of writing). It is the gate,
   not something to work around.
3. **The PS3 client link regressed once during wave 6**
   (`acps3_debugputval()` declared only under `#ifdef ACPS3_THREAD_DEBUG` in
   `src/tools.h`). It builds again — the release zip above carries a client
   linked *after* the fix — but check the timestamps in
   [docs/packaging.md](docs/packaging.md) §11.1 before publishing a re-cut.
4. `ACPS3_DEFAULT_ROOT` spells the title ID `ACPS300001` (ten characters) while
   the docs and `PARAM.SFO` use `ACPS30001`; harmless because `/app_home`
   covers it ([docs/packaging.md](docs/packaging.md) §2.3, §10).

---

## Documentation

| document | what it covers |
|---|---|
| [docs/PLAN.md](docs/PLAN.md) | master plan: phases, milestones, decisions, task register |
| [docs/feasibility-notes.md](docs/feasibility-notes.md) | why this port is possible at all |
| [docs/intake-notes.md](docs/intake-notes.md) | upstream intake: what is where in the 1.3.0.2 tree |
| [docs/porting-map.md](docs/porting-map.md) | generated subsystem / GL-call / endian inventory |
| [docs/build-ps3.md](docs/build-ps3.md) | SDK install, samples, ELF→SELF signing, pinned commits, **CI (§11.1)** |
| [docs/endian-audit.md](docs/endian-audit.md) | big-endian serialization audit and the fixes |
| [docs/renderer-architecture.md](docs/renderer-architecture.md) | GL 1.x-on-RSXGL shim design |
| [docs/renderer-integration.md](docs/renderer-integration.md) | renderer bring-up, dynshadow, fog, water, perf |
| [docs/audio-port.md](docs/audio-port.md) | OpenAL → cellAudio shim design |
| [docs/input.md](docs/input.md) | pad/keyboard/mouse mapping, on-screen keyboard, SDL2 path |
| [docs/server-port.md](docs/server-port.md) | platform layer, path rooting, dedicated server |
| [docs/netplay.md](docs/netplay.md) | ENet on PS3, host/RPCS3 netplay harness |
| [docs/host-client.md](docs/host-client.md) | the Linux host client + Xvfb regression harness |
| [docs/rpcs3-testing.md](docs/rpcs3-testing.md) | RPCS3 setup and what it can/cannot prove |
| [docs/security-hardening.md](docs/security-hardening.md) | untrusted-input hardening and the SDK pin |
| [docs/packaging.md](docs/packaging.md) | install layout, PARAM.SFO, CFW/HEN signing, media gate, **release §11** |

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
