# AssaultCube for PS3 (CFW/HEN)

**AssaultCube 1.3.0.2** "Lockdown edition for the PlayStation 3. 
Built with **PSL1GHT** and draws through **ps3gl**.
It runs at 720p by default, but a RSX OC can remove the GPU bottleneck at higher resolutions.
Large sightlines/maps get CPU bottlenecked, but this port mostly runs a locked 60FPS

## Game data and licence

- **Engine code** is under AssaultCube's zlib-style licence (see
  `vendor/AC/README.md` once the upstream source is fetched, and
  <https://assault.cubers.net/docs/license.html>). It may be modified and
  redistributed, but not relicensed; keep the original licence text with any
  release.
- **Game media** (maps, textures, sounds, models) is **not** covered by that
  licence and is **not** in this repository. Get AssaultCube 1.3.0.2 from
  <https://assault.cubers.net/download.html> and copy its `config/`,
  `packages/` and (optionally) `demos/` folders into the game's `USRDIR/` on
  the console. `data-ps3/` holds only the PS3-specific menu changes.
- `scripts/package-release.sh` refuses to assemble a release that contains
  game media.

## Install on a PS3

1. Install the `ACPS30001` package (Package Manager on the XMB), or copy the
   title folder to `/dev_hdd0/game/ACPS30001/` over FTP.
2. Copy your own AssaultCube 1.3.0.2 `config/` and `packages/` folders into
   `/dev_hdd0/game/ACPS30001/USRDIR/`, then copy
   `data-ps3/config/menus_settings.cfg` into its `config/` folder (it adds the
   PS3 video settings).
3. Start it from the game column.

Details, signing for CFW and HEN, and PARAM.SFO notes:
[docs/packaging.md](docs/packaging.md).

## Build

The toolchain is the PSL1GHT SDK inside a WSL2 (or Linux) environment;
[docs/build-ps3.md](docs/build-ps3.md) covers installing it.

| what | command |
|---|---|
| PS3 client | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client all'` |
| PS3 dedicated server | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'` |
| SPU mixer and ray table | `scripts/spu/build-spu-mixer.sh`, `scripts/spu/build-spu-raytable.sh` |
| host server (Windows) | `make -f build/Makefile.host` |
| host client (Linux/WSL2) | `scripts/host-client-build.sh` |

## Testing

- **Host suites**, no console needed, under `tools/tests/`: endian, GL shim,
  audio, input, security, screenshots, SPU mixer, ray table, world walk and
  strip merge.
- **On the console**: `tools/autotest/run.sh <round> <seconds> <label>`
  uploads a build to the PS3 over webMAN's FTP, plays a 6v6 bot match and
  pulls back the boot log and a performance summary. Put your console's
  address and MAC in `local.env` first (copy `local.env.example`).
  [docs/console-test-loop.md](docs/console-test-loop.md) explains each step.
- **Netplay** harness and protocol notes: [docs/netplay.md](docs/netplay.md).
- **RPCS3**: useful for bring-up, but it accepts some socket calls a real PS3
  refuses, so network fixes must be checked on hardware
  ([docs/rpcs3-testing.md](docs/rpcs3-testing.md)).

`docs/lessons.md` lists the hardware surprises met along the way, one line
each.

## Controls (DualShock 3)

| button | action | button | action |
|---|---|---|---|
| left stick | move | right stick | look |
| CROSS | jump, and select in menus | CIRCLE | knife |
| SQUARE | reload | TRIANGLE | previous weapon |
| R1 / R2 | fire | L1 | crouch |
| L2 | alt fire (iron sight) | L3 | weapon menu |
| R3 | grenade | START | menu |
| SELECT | scores | D-pad | move |

A USB keyboard and mouse use the normal AssaultCube binds. Full mapping:
[docs/input.md](docs/input.md).

## Repository layout

```text
src/            the port (AssaultCube 1.3.0.2 source, patched), ps3gl, SPU jobs
data-ps3/       PS3-specific config/menu files laid over the game data
build/          Makefiles for the PS3 client and server and the host builds
scripts/        toolchain, build, SPU, packaging and RPCS3 helpers
tools/          host test suites and the console autotest
docs/           design notes, measurements per build round, lessons
vendor/         upstream AssaultCube is fetched here (not committed); samples
```

## Credits

AssaultCube is by Rabid Viper Productions and the AssaultCube team
(<https://assault.cubers.net>), built on the Cube engine by Wouter van
Oortmerssen. This port is by The32bitguy. It uses PSL1GHT, the PS3 portlibs
(SDL2, zlib, libpng, libjpeg, libvorbis, libogg) and ENet.
