# AssaultCube for PS3 (CFW/HEN)

**AssaultCube 1.3.0.2** "Lockdown edition" for the PlayStation 3. 

Built with **PSL1GHT** and draws through **ps3gl**.

It runs at 720p by default, but with the headroom of an GPU/RSX overclock there is a variety of resolution options for you to choose. Up to 1080p/FXAA, but 1600x1080 is the practical limit.

Practically always runs at 60FPS below 8v8 bot counts. You can play the largest maps with 16v16 at mostly 60FPS but there may be some stuttering late match.

Has basic options for customizing controller inputs. I will add some more later.

MULTIPLAYER: It works fine, but by some mechanism, PS3 clients(yes really) are flagged for cheating by the AssaultCube server. I recently added a mitigation for this but I would keep in mind that there is a chance you will get banned by the server masterlist if you play online.

I encourage you to exit via the in-game menu, exiting via XMB will cause the console to soft reboot (no harm). Might fix later.

I only tested on CFW but it should work on HEN. If any HEN players can confirm compatibility it would be appreciated.

## Game data and licence

- **Engine code** is under AssaultCube's zlib-style licence
  (<https://assault.cubers.net/docs/license.html>). It may be modified and
  redistributed, but not relicensed; keep the original licence text with any
  release.
- **Game media** (maps, textures, sounds, models) is under its own licences
  and is **not** in this repository. It may be redistributed only as an
  unmodified copy, which is how the package build below uses it.
  `data-ps3/` holds only the PS3-specific menu changes.

## Build an installable package

1. **Get the AssaultCube data**: download the AssaultCube repository from
   <https://github.com/assaultcube/AC> (Code, then Download ZIP) and unpack it
   anywhere outside this repo. Use the same version the port is built from
   (1.3.0.2 / the commit in `vendor/AC`).
2. **Build the client ELF** (see the table below). For a package to hand to
   players, build the release ELF: `make -f build/Makefile.ps3client RELEASE=1 elf`
   (output `build/out/ps3client-release/ac_client.elf`).
3. **Make the package**, inside the PSL1GHT environment:

   ```sh
   bash scripts/wsl.sh -c 'bash scripts/make-pkg.sh --elf build/out/ps3client/ac_client.elf --ac-data /path/to/AC-master'
   ```

   If you leave out `--ac-data`, the script uses `AC_DATA_DIR` from
   `local.env`, or asks for the folder. A Windows path works too. The output
   is `build/out/ACPS30001.pkg`.
4. **XMB graphics (optional)**: `--xmb-art <folder>` (or `XMB_ART_DIR` in
   `local.env`) takes a folder with `background.*`, `icon.*` and `title.*`
   images, and `scripts/make-xmb-art.py` turns them into `PIC1.PNG`
   (1920x1080), `ICON0.PNG` (320x176) and `PIC0.PNG` (1000x560). A plain
   white background around the icon is made transparent, and the title gets a
   light outline. Without it, a plain text icon is drawn. The art is not in
   this repository.

The all-in-one package (about 86 MB) contains `EBOOT.BIN`, `PARAM.SFO`, an
icon, and in `USRDIR/` an unmodified copy of the AssaultCube folder with
`data-ps3/` laid over it, so the game works straight after install.
`--engine-only` builds a small package with just `EBOOT.BIN`, for consoles
that already have the data. PSL1GHT's `pkg` tool stops at 1024 files, so for
the full data the script builds a copy of the same tool from the SDK source
with a larger limit (set `PSL1GHT_SRC` if the source is elsewhere).

## Install on a PS3

Copy the `.pkg` to `/dev_hdd0/packages/` (USB stick or FTP), then on the XMB
open Game, Package Manager, Install Package Files, Standard. Start
AssaultCube from the game column. Settings live in `USRDIR/profile/` and
survive reinstalling. On the very first start (no saved settings) the game
uses 720p, 4x anisotropic filtering, and the signed-in PS3 user's name as the
nickname; all of them can be changed in the menus. Signing for CFW and HEN, and PARAM.SFO notes:
[docs/packaging.md](docs/packaging.md).

## Build

The toolchain is the PSL1GHT SDK inside a WSL2 (or Linux) environment;
[docs/build-ps3.md](docs/build-ps3.md) covers installing it.

| what | command |
|---|---|
| PS3 client (debug: boot log, test switches, profilers) | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client all'` |
| PS3 client, release (no debug code) | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client RELEASE=1 all'` |
| PS3 dedicated server | `bash scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'` |
| installable package | `scripts/make-pkg.sh` (above) |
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
| SQUARE | reload | TRIANGLE | Primary Weapon |
| R1 | fire | R2 | swap-to-pistol+fire-pistol |
| L2 | Scope-in/Throw Grenade | L3 | weapon menu |
| R3 | Display map | START | menu |
| SELECT | scores | D-pad | WASD movement |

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
The PS3 ports of https://github.com/Mayo1970 were used as references.
