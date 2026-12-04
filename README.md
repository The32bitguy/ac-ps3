# AssaultCube → PS3 (CFW/HEN) Port

A console port of AssaultCube 1.3.0.2 (Cube engine, zlib-style license) to the
Sony PlayStation 3 running custom firmware (CFW) or HEN, using **PSL1GHT** as
the SDK, **SDL2 (SDL_PSL1GHT)** for windowing/input where useful, **RSXGL**
(OpenGL 3.1 core on the RSX) as the GL backend, and **ps3libraries** for
zlib/libpng/libjpeg/libvorbis/libogg.

## License & media policy

- Engine code: zlib-style license (see `vendor/AC/COPYING` / README). We may
  modify and redistribute the engine; clause 4 forbids relicensing — keep the
  original license text in distributions.
- **Game media (textures, sounds, models, maps) is NOT covered** by the engine
  license: it may only be redistributed as the unmodified official package.
  Therefore this project ships an **engine-only binary** (`.self`). At runtime
  it reads the game data from the user's own legally-obtained AssaultCube
  1.3.0.2 installation, mounted under a known path (default
  `/dev_hdd0/game/ACPS300001/USRDIR/` — see `docs/packaging.md`). This mirrors
  what the AC3DS port does.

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
    packaging.md       <- ELF->SELF, install layout, media policy
  src/                 <- working port tree (copy of vendor/AC/source/src, patched)
  vendor/AC/           <- pristine upstream clone (assaultcube/AC @ master, 1.3.0.2). DO NOT EDIT.
  build/               <- Makefiles (host + PS3), upstream Makefile for reference
  scripts/             <- toolchain/build scripts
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
   distributable.
6. If a tool call fails with a 502/server error, retry up to 3 times.

## Quick start (host dev)

See `docs/build-ps3.md` for the PS3 toolchain and `build/Makefile.host` for a
host build used to compile-check and unit-test porting layers off-console.
