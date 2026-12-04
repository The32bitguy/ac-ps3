# AssaultCube → PS3 (CFW/HEN) Port

A console port of AssaultCube 1.3.0.2 (Cube engine, zlib-style license) to the
Sony PlayStation 3 running custom firmware (CFW) or HEN, using **PSL1GHT** as
the SDK, **SDL2 (SDL_PSL1GHT)** for windowing/input where useful, **RSXGL**
(OpenGL 3.1 core on the RSX) as the GL backend, and **ps3libraries** for
zlib/libpng/libjpeg/libvorbis/libogg.

## License & media policy

- Engine code: zlib-style license (see `vendor/AC/README.md` and
  <https://assault.cubers.net/docs/license.html>; the clone carries no
  `COPYING` file). We may modify and redistribute the engine; clause 4 forbids
  relicensing — keep the original license text in distributions
  (`docs/packaging.md` §1, and `NOTICE.txt` in every release).
- **Game media (textures, sounds, models, maps) is NOT covered** by the engine
  license: it may only be redistributed as the unmodified official package.
  Therefore this project ships an **engine-only binary** (`.self`). At runtime
  it reads the game data from the user's own legally-obtained AssaultCube
  1.3.0.2 installation, mounted under a known path (default
  `/dev_hdd0/game/ACPS30001/USRDIR/` — see `docs/packaging.md`). This mirrors
  what the AC3DS port does.
- The policy is enforced **mechanically**: `scripts/package-release.sh`
  assembles the release from an explicit list of inputs and fails the build
  (`exit 2`) if any file in the tree looks like game data — a data directory in
  the path, a media file extension, or a SHA-256 that matches the official
  `vendor/AC/packages` tree under any name. `scripts/package-release.sh
  --self-test` proves the gate passes a clean tree and refuses both leak shapes;
  see `docs/packaging.md` §7.

## PS3 install (CFW/HEN) — quick start

Full details, CFW-vs-HEN signing differences and the release checklist:
**`docs/packaging.md`**. The short version:

1. Build the two binaries (`docs/build-ps3.md`):
   `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client self'` and
   `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'`.
2. Assemble the engine-only release: `scripts/package-release.sh`
   → `build/out/release/ac-ps3-<ver>-engine-only.zip`.
3. Copy the two title folders from the zip to the console's
   `/dev_hdd0/game/`:

   ```text
   ACPS30001/   PARAM.SFO  ICON0.PNG  PIC1.PNG  USRDIR/EBOOT.BIN   (client)
   ACPS30002/   PARAM.SFO  ICON0.PNG  PIC1.PNG  USRDIR/EBOOT.BIN   (dedicated server)
   ```

4. **Supply your own data**: copy the `config/`, `packages/` and (optionally)
   `demos/` directories of your own legally obtained AssaultCube 1.3.0.2 into
   `USRDIR/` next to `EBOOT.BIN`. The engine roots every relative path it opens
   (`./packages/...` → `<USRDIR>/packages/...`) at that directory, so a plain
   copy is enough — no config, no symlinks. Launch from the XMB game column.
5. No PKG and no re-signing is needed on CFW or HEN. `ACPS30001` is the CEX-
   signed client SELF (`--client-self build/out/ps3client/ac_client.fake.self`
   ships the fake-signed variant if your firmware prefers it);
   `ACPS30002` is the `-DSTANDALONE` dedicated server: it needs its own title
   because the XMB cannot pass a `-d` argument to an installed app.

**This project does not and will not ship AssaultCube's game media.** The
assets are the AssaultCube team's work and are not covered by the engine
license; obtain AssaultCube 1.3.0.2 from <https://assault.cubers.net/download.html>
and use your own copy.

## Layout

```
ac-ps3/
  README.md            <- this file
  docs/
    PLAN.md            <- master plan: phases, milestones, task register
    feasibility-notes.md
    porting-map.md     <- generated: subsystem/GL-call/endian inventory
    build-ps3.md       <- toolchain install + build recipe (generated)
    endian-audit.md    <- big-endian serialization audit + fixes
    renderer-architecture.md <- GL1.x-on-RSXGL shim design
    audio-port.md      <- OpenAL -> cellAudio shim design
    server-port.md     <- platform layer + dedicated server port
    packaging.md       <- install layout, PARAM.SFO, CFW/HEN signing, media gate
  src/                 <- working port tree (copy of vendor/AC/source/src, patched)
  vendor/AC/           <- pristine upstream clone (assaultcube/AC @ master, 1.3.0.2). DO NOT EDIT.
  build/               <- Makefiles (host + PS3), upstream Makefile for reference
  scripts/             <- toolchain/build scripts + make-sfo.py, package-release.sh
  tools/               <- host-side utilities (cgz endian converter, tests)
  tests/               <- host-runnable test harness
```

## Conventions for all contributors (including subagents)

1. Match upstream AC code style: no STL in engine code, C++03-compatible,
   same brace/indent style as the file being edited.
2. Platform code goes behind `#ifdef PS3` (defined by the PS3 build) — never
   `#ifdef _WIN32`-only assumptions.
3. Big-endian correctness is mandatory: the PPU is big-endian; all
   disk/network formats must be explicitly little-endian on the wire/disk.
4. Do not modify anything under `vendor/`.
5. Engine-only distribution: never copy `vendor/AC/packages/**` media into a
   distributable. Releases are cut with `scripts/package-release.sh`, which
   refuses to package a tree containing game data (`docs/packaging.md` §7).
6. If a tool call fails with a 502/server error, retry up to 3 times.

## Quick start (host dev)

See `docs/build-ps3.md` for the PS3 toolchain and `build/Makefile.host` for a
host build used to compile-check and unit-test porting layers off-console.
