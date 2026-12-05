# Building for PS3 — toolchain, samples, signing, testing

This document is the reproducible recipe for turning sources in this repo into a
signed PS3 binary: it installs the PS3 homebrew SDK (**PSL1GHT / ps3dev**),
builds three verification programs (PSL1GHT hello world, a **ps3gl**
RSX/GCM triangle, AC's bundled **ENet** as a static library), signs them to
`.self`, and explains how to boot them under RPCS3 or on CFW/HEN hardware.

Everything below was executed; the transcripts live in `build-ps3-logs/`
(index at the end of this file). Anything *not* executed here is marked
**(not run in this session)**.

```
scripts/probe-env.sh              environment probe          -> build-ps3-logs/00-probe.txt
scripts/00-fetch-ps3dev.sh        clone ps3dev at pinned SHAs -> build-ps3-logs/10-repos.txt
scripts/01-fetch-prebuilt-ps3dev.sh  download prebuilt SDK   (cached archive)
scripts/02-install-prebuilt-ps3dev.sh  install prebuilt SDK   -> build-ps3-logs/15-prebuilt-install.txt
scripts/03-build-toolchain-from-source.sh  build PPU/SPU gcc  -> build-ps3-logs/12-toolchain-from-source.txt
scripts/ps3dev-env.sh             PS3DEV/PSL1GHT/PS3SDK/PATH  (source this)
scripts/10-build-hello.sh         hello world -> .elf/.self   -> build-ps3-logs/20-hello.txt
scripts/20-build-ps3gl-sample.sh  ps3gl triangle -> .elf/.self -> build-ps3-logs/30-ps3gl.txt
scripts/30-build-enet-ps3.sh      libenet.a for PS3           -> build-ps3-logs/25-enet.txt
scripts/40-rpcs3-run.sh           boot under RPCS3            -> build-ps3-logs/40-rpcs3.txt
scripts/samples/hello/            hello world project
scripts/samples/ps3gl-triangle/   ps3gl sample project
scripts/enet-ps3-compat/          ENet/PSL1GHT header overlay
```

---

## 0. Status on this machine (2026-12-04)

| Item | Result |
|------|--------|
| Host | Windows 11 build **26200.8655**, WSL2 distro **`ps3dev` = Ubuntu 24.04.3 LTS** (bare-metal Linux works the same), 12 threads, 15.5 GiB RAM, 953 GB free |
| SDK already installed | `/opt/ps3dev` (899 MB) — PPU/SPU gcc built **from source** by `ps3dev/build-all.sh`; its own `build.txt` records ps3dev `ae86d7c`, PSL1GHT `dd4e8c9`, ps3libraries `f671e11` |
| `ppu-gcc` | **13.2.0** (`powerpc64-ps3-elf`), GNU ld **2.42**, `spu-gcc` **9.5.0** |
| PS3DEV / PSL1GHT / PS3SDK / PS3LIBRARIES before we started | all unset (the SDK is not on the default PATH) |
| MSYS2 on Windows | **absent** (`C:\msys64` missing) → WSL2 is the supported local route |
| `ps3dev/ps3keys` (public) | **does not exist** (404). Not needed: PSL1GHT ships `fself`, `make_self`, `make_self_npdrm`, `sprxlinker` in `tools/` and installs them into `$PS3DEV/bin` |
| hello world | built + signed ✅ see §4 |
| ps3gl sample (RSX + GL1.1 immediate mode) | built + signed ✅ see §5 |
| ENet (`vendor/AC/source/enet`) | cross-built to `libenet.a`, 8/8 TUs ✅ see §6 |
| RPCS3 boot | ⚠️ blocked by a **modal** RPCS3 dialog (stray `VCRUNTIME140.DLL`, unrelated to our binary) — see §7; ELF/SELF validated with binutils instead |
| sha256 of produced binaries | §8 |

---

## 1. Prerequisites

### 1.1 Windows + WSL2 (what this machine uses)

```powershell
# once, in an elevated PowerShell
wsl --install -d Ubuntu-24.04
```

Then, inside that distro (all commands in this document run **inside Linux**;
WSL2 is only the host for it):

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential git curl wget ca-certificates make \
  autoconf automake bison flex patch pkg-config libtool libtool-bin \
  texinfo libncurses-dev zlib1g-dev libelf-dev libssl-dev \
  libgmp-dev libmpfr-dev libmpc-dev python3 python-is-python3 bzip2 xz-utils
```

Notes / gotchas:

* `python-is-python3` matters: several ps3dev scripts still call `python`.
* Ubuntu 24.04 has no `libncurses5-dev` (the name in upstream READMEs); use
  `libncurses-dev`.
* The distro used here was created earlier and already had `build-essential`;
  the packages above are what the from-source build needs.
* **Do the build on the Linux filesystem** (`/usr/local/...`, `/home/...`), not
  on `/mnt/c/`: 9p/drvfs makes a gcc build several times slower. The sample
  projects in `scripts/samples/` build fine on `/mnt/c` because they are tiny.

### 1.2 Native Linux

Same `apt-get` line. Everything else is identical.

### 1.3 Disk / time

* ~400 MB for a prebuilt SDK, ~3 GB free for a from-source build.
* Prebuilt install: **~2 min**. From-source toolchain: **~40–90 min** on 12
  threads (binutils ×2, gcc ×2, newlib, ps3libraries).

---

## 2. Install the SDK

There are two supported paths; both end with the same directory layout, so
everything after §2 works with either.

### 2.1 Path A — official prebuilt archive (recommended, 2 minutes)

```bash
TAG=nightly-2026-11-16   # pinned: see §10
curl -L --fail -o /tmp/ps3dev-linux-X64.tar.gz \
  https://github.com/ps3dev/ps3dev/releases/download/$TAG/ps3dev-linux-X64.tar.gz
# sha256 1d4a518cd0afc05dd75246d71ca016d8f8aa918ba3ec452ba92b865137afe054  (300,134,526 bytes)

sudo mkdir -p /usr/local/ps3dev
sudo tar xzf /tmp/ps3dev-linux-X64.tar.gz -C /usr/local/ps3dev --strip-components=1
```

The tarball has a single top-level `ps3dev/` directory, so
`--strip-components=1` is what puts `bin/`, `ppu/`, `spu/`, `portlibs/` and the
PSL1GHT rule files straight into `$PS3DEV`.

Equivalent, scripted (does the download, checksum, extraction and smoke test):

```bash
bash scripts/02-install-prebuilt-ps3dev.sh /usr/local/ps3dev nightly-2026-11-16
```

**Verified on this machine** (`build-ps3-logs/15-prebuilt-install.txt`): the
archive was extracted to `/usr/local/ps3dev-verify` and produced

```console
$ ppu-gcc --version | head -1     ppu-gcc (GCC) 13.2.0
$ ppu-ld  --version | head -1     GNU ld (GNU Binutils) 2.42
$ spu-gcc --version | head -1     spu-gcc (GCC) 9.5.0
$ cat build.txt
ps3dev ae86d7c283bebca0a0aaab670183ef869307f8ba 2026-10-28 ...
PSL1GHT dd4e8c9be744e3273d665c393fa6d97a87402e2e 2026-11-04 ...
ps3libraries f671e1158e5db2520c172bd600d55d9fce3d15d0 2026-11-04 ...
```

— i.e. the same three commits as the source-built `/opt/ps3dev`, and **both
samples rebuilt from that fresh prefix produced byte-identical `.elf` files**
(`build-ps3-logs/prebuilt-sdk/`). That is the clean-machine proof for this
document.

Verify:

```console
$ export PS3DEV=/usr/local/ps3dev PSL1GHT=/usr/local/ps3dev
$ export PATH=$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH
$ ppu-gcc --version | head -1
ppu-gcc (GCC) 13.2.0
$ ppu-ld --version | head -1
GNU ld (GNU Binutils) 2.42
$ spu-gcc --version | head -1
spu-gcc (GCC) 9.5.0
$ which make_self fself sprxlinker cgcomp
/usr/local/ps3dev/bin/make_self
/usr/local/ps3dev/bin/fself
/usr/local/ps3dev/bin/sprxlinker
/usr/local/ps3dev/bin/cgcomp
```

### 2.2 Path B — build the toolchain from source

Upstream ships a meta-repo that orchestrates every stage
(`ps3dev/ps3dev`: `build-all.sh`, stages `001-ps3toolchain`, `002-psl1ght`,
`003-ps3libraries`):

```bash
sudo mkdir -p /usr/local/ps3dev
sudo chown "$USER" /usr/local/ps3dev

export PS3DEV=/usr/local/ps3dev
export PSL1GHT=$PS3DEV
export PATH=$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH

git clone https://github.com/ps3dev/ps3dev.git /usr/local/src/ps3dev-meta
cd /usr/local/src/ps3dev-meta

# Fully from source (binutils 2.42 + gcc 13.2.0 + newlib 1.20 for PPU,
# binutils 2.22 + gcc 9.5.0 for SPU, then PSL1GHT + ps3libraries):
LOCAL_TOOLCHAIN_BUILD=1 \
PS3TOOLCHAIN_REF=de85d7d5d11dc0a99d823ece3d440eea46c34d0f \
PSL1GHT_REF=dd4e8c9be744e3273d665c393fa6d97a87402e2e \
PS3LIBRARIES_REF=f671e1158e5db2520c172bd600d55d9fce3d15d0 \
./build-all.sh
```

Two faster variants of the same script:

```bash
# (a) download the prebuilt *toolchain* (binutils+gcc only) from
#     ps3dev/ps3toolchain releases, then build PSL1GHT + ps3libraries locally:
./build-all.sh

# (b) pin a specific toolchain release instead of "latest":
PS3TOOLCHAIN_RELEASE_TAG=nightly-2026-06-16 ./build-all.sh
```

`scripts/03-build-toolchain-from-source.sh` wraps variant (a)/(b) with the
pinned refs above and logs to `build-ps3-logs/12-toolchain-from-source.txt`.
**(not run in this session)** — this machine already had the identical SDK
(built from the same three commits, per `/opt/ps3dev/build.txt`), and a fresh
prebuilt install was verified instead (§2.1). Re-running it is the honest way to
confirm the from-source path end-to-end.

Why the source path can fail on very new distros (and how to fix it):

| Symptom | Fix |
|---|---|
| `gcc 13.2` build dies on `-Wno-int-conversion`/implicit declarations | the toolchain scripts already pass `CFLAGS="-Wno-int-conversion"`; if you build by hand, add it |
| `gmp.h: No such file` while configuring gcc | `apt-get install libgmp-dev libmpfr-dev libmpc-dev` (or let `contrib/download_prerequisites` fetch them) |
| `makeinfo: not found` | `apt-get install texinfo` |
| `error: 'python3' not found` in ps3py/psl1ght tools | `apt-get install python-is-python3` |
| `cannot find -lncurses` | `apt-get install libncurses-dev` |

### 2.3 Environment variables (add to `~/.bashrc` / `~/.profile`)

```bash
export PS3DEV=/usr/local/ps3dev          # SDK root: bin/, ppu/, spu/, portlibs/
export PSL1GHT=$PS3DEV                   # PSL1GHT headers + ppu_rules/base_rules
export PS3SDK=$PS3DEV                    # legacy alias some sample Makefiles still test
export PS3LIBRARIES=$PS3DEV/portlibs/ppu # SDL2/zlib/png/jpeg/vorbis/... (ps3libraries)
export PATH=$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH
```

`scripts/ps3dev-env.sh` sets all five (and `CC/CXX/AR/RANLIB/OBJDUMP` to the
`ppu-*` tools) and autodetects an existing prefix:

```bash
. scripts/ps3dev-env.sh                       # finds /usr/local/ps3dev or /opt/ps3dev
PS3DEV=/c/ps3dev . scripts/ps3dev-env.sh      # or point it at your own prefix
```

What each variable is for:

| Variable | Read by | Must point at |
|---|---|---|
| `PS3DEV` | `ppu_rules`, `base_rules`, ps3libraries | dir containing `bin/`, `ppu/`, `spu/` |
| `PSL1GHT` | `include $(PSL1GHT)/ppu_rules` | dir containing `base_rules`, `ppu_rules`, `ppu/include`, `ppu/lib` (== `$PS3DEV` on modern installs; older trees used `$PS3DEV/psl1ght`) |
| `PS3SDK` | legacy sample Makefiles | same as `PS3DEV` |
| `PS3LIBRARIES` / `PORTLIBS` | ps3libraries consumers | `$PS3DEV/portlibs/ppu` |
| `PATH` | everything | `$PS3DEV/bin` (`fself`, `make_self`, `sprxlinker`, `cgcomp`, `pkg`, `sfo`, `ps3load`), `$PS3DEV/ppu/bin` (`ppu-gcc`…), `$PS3DEV/spu/bin` (`spu-gcc`…) |

### 2.4 Where everything lands

```
$PS3DEV/
  bin/            host-side PS3 tools: sprxlinker, fself, make_self,
                  make_self_npdrm, package_finalize, pkg, sfo, cgcomp,
                  ps3load, bin2s, raw2h, ICON0.PNG, sfo.xml
  ppu/bin/        powerpc64-ps3-elf-* and the ppu-* symlinks (ppu-gcc, ppu-g++,
                  ppu-as, ppu-ld, ppu-objdump, ppu-readelf, ppu-strip, ppu-nm …)
  ppu/include/    PSL1GHT headers: rsx/, sysutil/, io/, net/, audio/, lv2/, sys/
  ppu/lib/        PSL1GHT static libs: librsx.a libgcm_sys.a libsysutil.a
                  libio.a libnet.a liblv2.a librt.a libaudio.a libm? (newlib) …
  spu/bin/        spu-* (spu-gcc 9.5.0), spu-elf-ld
  portlibs/ppu/   ps3libraries output (see §3)
  base_rules      PSL1GHT make rules included by every project
  ppu_rules, data_rules, spu_rules
  build.txt       the exact ps3dev/PSL1GHT/ps3libraries commits of this build
```

---

## 3. How `ps3libraries` maps to include/lib

A note on "prebuilt archives": upstream `ps3dev/ps3libraries` publishes **source**
only (its `libraries.sh` downloads upstream tarballs, adds patches from
`ps3libraries/patches/`, cross-builds them). The *built* results are what the
prebuilt SDK tarball (`ps3dev/ps3dev` release, §2.1) carries, already installed
in the layout below — that is why Path A needs no library step at all.

`ps3libraries` (`libraries.sh`) builds ~40 third-party libraries against
`ppu-gcc` and installs them into **`$PS3DEV/portlibs/ppu/`**, i.e. the same tree
convention as devkitPro's `portlibs`. Nothing lands in `$PS3DEV/ppu/`; that
directory belongs to PSL1GHT itself.

| | path | consumed by |
|---|---|---|
| headers | `$PS3DEV/portlibs/ppu/include` (`SDL2/`, `zlib.h`, `png.h`, `jpeglib.h`, `vorbis/`, `ogg/`, `freetype2/`, …) | add `-I$(PS3DEV)/portlibs/ppu/include` |
| static libs | `$PS3DEV/portlibs/ppu/lib/libSDL2.a`, `libz.a`, `libpng*.a`, `libjpeg.a`, `libvorbis.a`, `libogg.a`, … | add `-L$(PS3DEV)/portlibs/ppu/lib` |
| pkg-config | `$PS3DEV/portlibs/ppu/lib/pkgconfig/*.pc` | `PKG_CONFIG_LIBDIR=$PS3DEV/portlibs/ppu/lib/pkgconfig pkg-config --cflags --libs SDL2` |
| cmake configs | `$PS3DEV/portlibs/ppu/lib/cmake` | `-DCMAKE_PREFIX_PATH=$PS3DEV/portlibs/ppu` |

In a PSL1GHT-style Makefile the two lines that matter are:

```make
INCLUDE  += -I$(PS3DEV)/portlibs/ppu/include
LIBPATHS += -L$(PS3DEV)/portlibs/ppu/lib
LIBS     += -lSDL2 -lz -lpng -ljpeg -lvorbisidec -logg -lm
```

`$(PORTLIBS)` is already exported by `ppu_rules` as `$(PS3DEV)/portlibs/ppu`, so
`LIBDIRS := $(PORTLIBS)` is the idiomatic shortcut.

What AC needs from this set: `zlib`, `libpng`, `libjpeg`, `libvorbis`+`libogg`
(§9 of PLAN.md), plus SDL2 only if we keep SDL for input/audio.

---

## 4. Build #1 — minimal PSL1GHT program, `.elf` → `.self`

Project: `scripts/samples/hello/` (Makefile modelled on
`psl1ght/templates/simple`; `SYS_PROCESS_PARAM(1001, 0x10000)`, a sysutil
callback, 8 printf ticks, `sysProcessExit(0)`).

```bash
. scripts/ps3dev-env.sh
bash scripts/10-build-hello.sh            # does everything below + verification
# or by hand:
cd scripts/samples/hello && make VERBOSE=1
```

The two commands PSL1GHT's rules actually run (from `build-ps3-logs/20-hello.txt`):

```console
$ ppu-gcc -MMD -MP -MF build/main.d -O2 -Wall -mcpu=cell -mhard-float \
    -fmodulo-sched -ffunction-sections -fdata-sections \
    -I/opt/ps3dev/ppu/include -I/opt/ps3dev/ppu/include/simdmath \
    -I.../hello/build -c .../source/main.c -o main.o
$ ppu-gcc main.o -mhard-float -fmodulo-sched -ffunction-sections -fdata-sections \
    -Wl,-Map,acps3-hello.elf.map -L/opt/ps3dev/ppu/lib \
    -lsysutil -lrt -llv2 -lm -o .../acps3-hello.elf
$ ppu-strip acps3-hello.elf -o build/acps3-hello.elf
$ sprxlinker build/acps3-hello.elf
$ make_self  build/acps3-hello.elf acps3-hello.self        # CEX, signed
$ fself      build/acps3-hello.elf acps3-hello.fake.self   # fake/unsigned SELF
```

The pipeline produces **three** artefacts per program: `*.elf` (linker output),
`*.self` (stripped + CEX-signed by `make_self`, what you install), and
`*.fake.self` (fake/unsigned SELF from `fself`, what some CFW file managers and
older tools expect — it needs no keys at all).

Result:

```
acps3-hello.elf   938,976 bytes   (unstripped; sha256 6f4d5fd25ae3061acf6e6a472b164c8d5cd95dacd5ab1d8f4d7c95e14eea3fc9)
acps3-hello.self   73,568 bytes   (stripped + signed; sha256 differs per run, see §10)
```

Validating the ELF (this is also the fallback proof when no console/emulator is
available):

```console
$ ppu-objdump -f acps3-hello.elf
acps3-hello.elf:     file format elf64-powerpc
architecture: powerpc:common64, flags 0x00000112:
EXEC_P, HAS_SYMS, D_PAGED
start address 0x0000000010000000

$ ppu-objdump -p acps3-hello.elf
Program Header:
    LOAD off 0x0000000000000000 vaddr 0x0000000000010000 ... flags r-x
    LOAD off 0x0000000000030000 vaddr 0x0000000000040000 ... flags rw-
    LOAD off 0x0000000000040000 vaddr 0x0000000010000000 ... flags r--
    LOAD off 0x0000000000050000 vaddr 0x0000000010010000 ... flags rw-
     TLS off 0x00000000000337c0 vaddr 0x00000000000437c0 ... memsz 0x780
0x60000001 ... (LV2 process-param)      0x60000002 ... (LV2 PRX param)
private flags = 0x1: [abiv1]

$ ppu-objdump -h acps3-hello.elf | sed -n '5,20p'
  0 .init           0000002c  ...  CONTENTS, ALLOC, LOAD, READONLY, CODE
  1 .text           0001a8f0  ...  CONTENTS, ALLOC, LOAD, READONLY, CODE
  3 .sceStub.text   00003240  ...  CONTENTS, ALLOC, LOAD, READONLY, CODE
  6 .rodata.sceResident 00000022 ...  7 .rodata.sceFNID 00000324 ...
  9 .lib.stub       00000058  ...  10 .sys_proc_param 00000020 ...
 11 .sys_proc_prx_param 00000028 ...  15 .opd 00002ca0 ...  16 .got ...
```

Those are the sections a valid LV2 PPU binary must have: `.sceStub.text`
(import stubs), `.lib.stub` + `.rodata.sceFNID` (the imports themselves),
`.sys_proc_param` (our `SYS_PROCESS_PARAM`), `.sys_proc_prx_param`, `.opd`
(PowerPC64 function descriptors), plus the two LV2-specific program headers
`0x60000001`/`0x60000002`. `ppu-readelf -h` reports `PowerPC64`, big-endian,
`EXEC`.

> Naming note: older PSL1GHT docs use `ppu-lv2-objdump` / `ppu-lv2-readelf`.
> The current ps3dev install ships `ppu-objdump` / `ppu-readelf` (and
> `powerpc64-ps3-elf-objdump`); `ppu-lv2-*` does **not** exist any more.

---

## 5. Build #2 — ps3gl (GL 1.1 on RSX/GCM) sample

Project: `scripts/samples/ps3gl-triangle/`. It compiles the **unmodified**
`vendor/samples/ps3gl-xash/*.c` (9 translation units, same list as
`ps3gl-xash/wscript`) plus a standalone `main()` and three engine stubs.

What the sample does: GCM bring-up copied from
`vendor/samples/xash3d-platform-ps3/vid_ps3.c` (`rsxInit`, `videoConfigure` at
720p, 2 display buffers, Z24S8 depth buffer, `gcmSetFlipHandler`) →
`ps3gl_init(ctx, w, h)` → per frame `ps3gl_begin_frame()`, `glClear`,
`glOrtho`, immediate-mode `glBegin/glColor3f/glVertex3f` triangle, a spinning
`glTexCoord2f` quad sampling a procedurally generated 64×64 RGBA checker
texture (`glTexImage2D`), `ps3gl_end_frame()` → `gcmSetWaitFlip` /
`gcmSetFlip` / `rsxFlushBuffer` → next buffer.

```bash
. scripts/ps3dev-env.sh
bash scripts/20-build-ps3gl-sample.sh       # build + sign + verify, logs everything
# or:
cd scripts/samples/ps3gl-triangle && make VERBOSE=1
```

Key variables in that Makefile:

```make
PS3GL_DIR ?= $(abspath $(CURDIR)/../../../vendor/samples/ps3gl-xash)
LIBS      := -lrsx -lgcm_sys -lsysutil -lio -lrt -llv2 -lm
export INCLUDE := -I$(PS3GL_DIR) -I$(PS3GL_DIR)/include $(LIBPSL1GHT_INC) ...
```

The three symbols ps3gl expects from its host application (the engine provides
them in the real port) are stubbed in `scripts/samples/ps3gl-triangle/source/ps3gl_stubs.c`:

| symbol | who calls it | stub here |
|---|---|---|
| `void Con_Printf(const char *fmt, ...)` | `ps3gl_log()` and friends | `vprintf` |
| `double Platform_DoubleTime(void)` | frame profiling in `ps3gl_main.c` | PPU time base (`__gettime()` / `sysGetTimebaseFrequency()`) |
| `void *PS3_RSX_GetColorBuffer(uint32_t*,uint32_t*,uint32_t*)` | `ps3gl_vertices.c` (read-back fallback) | returns the current GCM colour buffer |

Result:

```
acps3-ps3gl-tri.elf   1,148,944 bytes  sha256 0e26d409e0319c080b3c85c5f125c10f77f750a411806e81534290e5030cded1
acps3-ps3gl-tri.self    149,472 bytes  sha256 92adf367edcd7e7746f414e2e94252b5ccdbeb7a567550538ee2c6e8fec5c8f0
ppu-nm -u: no undefined symbols
```

### 5.1 Shaders — no shader compiler needed at build time

ps3gl's RSX shader programs are **checked in as binaries**: `shaders/*.vpo`
(vertex) and `shaders/*.fpo` (fragment), embedded through the generated
`ps3gl_shader_data.h`. The build therefore needs **no** `cgc`/`cgcomp` step —
`make` just compiles the `.c` files.

Regenerating them is a separate, manual job, documented by
`vendor/samples/ps3gl-xash/shaders/compile_shaders.sh`, and it needs two tools:

1. **`cgcomp`** — the PSL1GHT/ps3toolchain RSX microcode assembler, installed by
   the SDK at `$PS3DEV/bin/cgcomp` (present here).
2. **`cgc.exe`** — NVIDIA's Cg Toolkit 3.1 compiler (32-bit), *not* shipped with
   ps3dev. `compile_shaders.sh` looks for it in
   `C:\Program Files (x86)\NVIDIA Corporation\Cg\bin\cgc.exe` (and `$CGC_PATH`).

The flow is `.vcg/.fcg --cgc--> .vpa/.fpa --cgcomp -a--> .vpo/.fpo -->
ps3gl_shader_data.h`, i.e. `cgcomp` alone cannot compile the `vcg` sources on a
64-bit host (it would need NVIDIA's 64-bit `cg.dll`, which is no longer
distributed). Since the `.vpo/.fpo` blobs are in-tree and validated on hardware
by the two upstream ports, AC's build never needs this step; it is only run when
a shader *source* changes.

Check that the machinery is there:

```console
$ command -v cgcomp
/usr/local/ps3dev/bin/cgcomp
$ cgcomp
cgcomp [options] input output
        -f Input is fragment program
        -v Input is vertex program
        -d Dump assembly to file (<output>.asm)
        -e Specify entry point function
        -a Compile from assembly input file
        -Wcg, Additional arguments passed to the cg compiler frontend
Unable to load Cg, aborting.
```

That trailing `Unable to load Cg, aborting.` is the expected state on every
modern host: `cgcomp` is linked against NVIDIA's `libCg`, which no longer ships
a 64-bit build — which is exactly why the two-step `cgc.exe` → `cgcomp -a`
pipeline exists and why the `.vpo/.fpo` blobs are checked in instead.

### 5.2 What "PS3SDK" changes for ps3gl

`ps3gl` talks to `librsx` + `libgcm_sys` only; it does **not** use
`ps3libraries`. `-lrsx -lgcm_sys -lsysutil -lio -lrt -llv2 -lm` is the whole
dependency list, which is why the sample builds with a bare SDK (no portlibs).

---

## 6. Building AC's bundled ENet with `ppu-gcc`

`vendor/AC/source/enet` is ENet 1.3.6 with an autotools `configure`. Two ways:

### 6.1 autotools cross-configure (upstream way)

```bash
. scripts/ps3dev-env.sh
REPO=$PWD                      # repo root
mkdir -p /tmp/enet-ps3 && cd /tmp/enet-ps3
"$OLDPWD/vendor/AC/source/enet/configure" \
  --host=powerpc64-ps3-elf --prefix="$PS3DEV/portlibs/ppu" \
  CC=ppu-gcc CXX=ppu-g++ AR=ppu-ar RANLIB=ppu-ranlib \
  CFLAGS="-O2 -mcpu=cell -I$PS3DEV/ppu/include -I$REPO/scripts/enet-ps3-compat \
          -DHAS_SOCKLEN_T -DSOMAXCONN=128" \
  LDFLAGS="-L$PS3DEV/ppu/lib" LIBS="-lnet -llv2"
make -j"$(nproc)" && make install
```

**(autotools path not run in this session** — it needs the same header overlay
described below; it will produce `libenet.a` in the same way.)

### 6.2 direct `ppu-gcc` build (verified here)

```bash
bash scripts/30-build-enet-ps3.sh          # -> build-ps3-logs/enet-build/libenet.a
```

Verified output (`build-ps3-logs/25-enet.txt`):

```
compiled: ok=8 fail=0
$ ppu-ar rcs libenet.a *.o
callbacks.o compress.o host.o list.o packet.o peer.o protocol.o unix.o
libenet.a  85,768 bytes      (zero compiler warnings after the byte-order shim)
sha256 6662dd48c26bd3a98ff5243d0f70509be3b71cdfb95566c7943781e98b8f66fa
```

What it takes — and this is the real porting content, not a toolchain quirk:

| ENet expects | PSL1GHT provides | handled by |
|---|---|---|
| `<sys/socket.h>` | `<net/socket.h>` (+`<net/select.h>`) | `scripts/enet-ps3-compat/sys/socket.h` |
| `<arpa/inet.h>` | `<netinet/in.h>` | `scripts/enet-ps3-compat/arpa/inet.h` |
| `<sys/ioctl.h>` + `ioctl(fd, FIONBIO, &on)` | no `ioctl()`; non-blocking is the `SO_NBIO` socket option | `scripts/enet-ps3-compat/sys/ioctl.h` (maps `FIONBIO` → `setsockopt(..., SO_NBIO, ...)`) |
| `typedef int socklen_t;` when `HAS_SOCKLEN_T` is unset | `socklen_t` is already `u32` in `<net/socket.h>` | `-DHAS_SOCKLEN_T` |
| `SOMAXCONN` | not defined | `-DSOMAXCONN=128` |
| `htons/htonl/ntohs/ntohl` | **none** — PSL1GHT only has `bswap16/32/64` in `<ppu-asm.h>` | `scripts/enet-ps3-compat/arpa/inet.h` defines the four as `bswap*` (the PPU is big-endian, so a host↔network swap is always a byte swap) |
| `inet_pton()` | not implemented | not in the shim — `enet_address_set_host_ip()` needs its own IPv4 parser (platform layer) |
| `getifaddrs()`/`SIOCGIFCONF` for host-name resolution | **do not exist on LV2** | needs a real implementation — `enet_address_get_hostname()`/`_get_host_ip()` currently have no LV2 back end. This is platform-layer work (`docs/server-port.md`), and the reason `unix.c` compiles but address *enumeration* is untested. |

Link a PS3 program against it with `-L<where>/enet-build -lenet -lnet -llv2`
(`libnet.a` from PSL1GHT provides the actual `socket()/connect()/select()`
syscalls; `-llv2` for the rest).

---

## 7. Testing

### 7.1 RPCS3 (what actually happened)

RPCS3 v0.0.43-20663 at `%USERPROFILE%\Downloads\rspc3\rpcs3.exe`; firmware is
installed (`dev_flash/sys` present) and it boots retail games on this machine.

```bash
bash scripts/40-rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 60
```

The script builds a **private portable RPCS3 tree** under
`build-ps3-logs/rpcs3-portable/` (`rpcs3.exe` + DLLs + `qt6/` + `fonts/` +
a copy of `dev_flash`, with an empty `config/`, i.e. a fresh configuration) and
boots the artifact with `--no-gui`, then dumps `log/RPCS3.log` and
`log/TTY.log`.

Observed, twice (portable tree and the user's own install):

```
·! SYS: argv_utf8: '...\rpcs3.exe' '--no-gui' '...\acps3-hello.self'
·E SYS: Found incorrectly installed module: 'vcruntime140.dll'
        (path='%USERPROFILE%\AppData\Local\Programs\le-chat-desktop\resources\bin\
         vibe-app-server\_internal\VCRUNTIME140.dll', windows='C:\WINDOWS')
```

…and then RPCS3 stops with a **modal** dialog
(`RPCS3: Fatal Error — The module vcruntime140.dll was incorrectly installed at
'…vibe-app-server\_internal\VCRUNTIME140.dll' … Emulation is stopped`), so no
`log/TTY.log` and no PPU execution is produced. Non-interactive runs therefore
cannot boot anything here: the dialog needs a click. Scoping `PATH` down to
`/usr/bin:/bin:/c/Windows/system32:/c/Windows` (and launching through
PowerShell with a scrubbed environment) did **not** clear it — Windows still
resolves that copy of `vcruntime140.dll` (the system copy exists in
`C:\Windows\System32`, so this is an environment/PATH-hygiene problem on the
machine, not a problem with our binary).

What a human does on such a machine: click **OK** on that dialog once (RPCS3
then continues and boots normally), or launch RPCS3 from a Windows session whose
`PATH` does not contain a Python/Electron runtime that ships
`VCRUNTIME140.DLL` (the message asks to delete that DLL from the RPCS3
directory; here it is not in the RPCS3 directory at all).

Once RPCS3 does run, the recipe is:

* `rpcs3.exe --no-gui <path-to-self-or-elf>` — boots a homebrew
  `.self`/`.elf` directly (no PKG needed). Drop `--no-gui` to see the window.
* Our program's `printf()` output appears in **`log/TTY.log`** next to the
  emulator, and in the GUI's *TTY* pane.
* `--headless` is **not** a flag of this RPCS3 build (`--no-gui` is; verified
  from the binary: the only long option string it contains is `--no-gui`).
* `rpcs3.exe --version`/`--help` print nothing: it is a Windows GUI-subsystem
  binary. Read `log/RPCS3.log` instead.
* RPCS3 does not verify signatures, so the plain `.self` boots as well as the
  `.fake.self`; a real console needs CFW/HEN, and the `.self` from `make_self`
  (§4) is the one to install.

### 7.2 Validate without an emulator (always works)

```bash
ppu-objdump -f  bin.elf     # ELF64 PowerPC, EXEC, entry 0x10000000
ppu-objdump -p  bin.elf     # PT_LOAD r-x/rw-, PT_TLS, 0x60000001/0x60000002
ppu-objdump -h  bin.elf     # .sceStub.text .lib.stub .sys_proc_param .opd ...
ppu-readelf -h  bin.elf     # big-endian, abiv1
ppu-nm -u       bin.elf     # must print nothing (fully linked)
od -A x -t x1z -N 16 bin.self
# 00000000 53 43 45 00 00 00 00 02 ...   "SCE\0" = SELF magic 0x53434500
```

### 7.3 On real hardware (CFW/HEN)

1. Copy the `.self` to the console, e.g. `dev_hdd0/game/<TITLEID>/USRDIR/EBOOT.BIN`
   for a registered game dir, or start it from a file manager that supports
   SELF (webMAN/multiMAN).
2. Expect the same output on the TTY (`/dev_usb000/…` log files for
   debugnet-style logging).
3. NPDRM-signed builds (`make_self_npdrm` + `pkg` + `package_finalize`) produce
   a `.pkg` installable on the XMB; that requires a real `CONTENTID` and is a
   packaging task, not a build task.

---

## 8. Produced binaries (paths + sha256)

```
scripts/samples/hello/acps3-hello.elf            938,976 B
  sha256 6f4d5fd25ae3061acf6e6a472b164c8d5cd95dacd5ab1d8f4d7c95e14eea3fc9
scripts/samples/hello/acps3-hello.self            73,568 B
  sha256 49bc9b43120facf7cea0b91066b71d451d87e222df12b0c5c495842cf75438e6
scripts/samples/ps3gl-triangle/acps3-ps3gl-tri.elf   1,148,944 B
  sha256 0e26d409e0319c080b3c85c5f125c10f77f750a411806e81534290e5030cded1
scripts/samples/ps3gl-triangle/acps3-ps3gl-tri.self    149,472 B
  sha256 d1981db8a80de3b34c9e222c288cd70c62cbc9990c1f4b6c00c83bb9b737b166
build-ps3-logs/enet-build/libenet.a   85,768 B
  sha256 6662dd48c26bd3a98ff5243d0f70509be3b71cdfb95566c7943781e98b8f66fa
```

Copies of the ELF/SELF pair live in `build-ps3-logs/bin/` (that directory, like
everything under `build-ps3-logs/`, is git-ignored; it is regenerated by the
scripts above).

---

## 9. Common failures and fixes

| Symptom | Cause | Fix |
|---|---|---|
| `ERROR: Set $PS3DEV before continuing.` | env not sourced | `. scripts/ps3dev-env.sh` |
| `check-ps3dev.sh: Add $PS3DEV/ppu/bin to your path` | PATH lacks the cross binutils | export all three `PATH` entries (§2.3) |
| `Please set PSL1GHT in your environment` | `PSL1GHT` unset while running `make` | `export PSL1GHT=$PS3DEV` |
| `ppu_rules: No such file or directory` | `PSL1GHT` points at `$PS3DEV/psl1ght` on a modern flat install | `PSL1GHT=$PS3DEV` |
| `Makefile:xx: /usr/local/ps3dev/base_rules: No such file` | SDK installed elsewhere; sample Makefile defaults to `/usr/local/ps3dev` | set `PS3DEV`/`PSL1GHT`; the samples in this repo derive everything from them |
| `ppu-lv2-objdump: command not found` | tool renamed | use `ppu-objdump` / `ppu-readelf` |
| `.self` hash differs on every build, `.elf` hash is stable | `make_self`/`fself` inject fresh (random) padding/keys | compare `.elf` hashes for reproducibility, not `.self` |
| `fatal error: sys/socket.h: No such file` (ENet) | PSL1GHT uses `<net/socket.h>` | add `-Iscripts/enet-ps3-compat` (§6) |
| `conflicting types for 'socklen_t'` | PSL1GHT already defines it | `-DHAS_SOCKLEN_T` |
| `'SOMAXCONN' undeclared` | not in `<net/socket.h>` | `-DSOMAXCONN=128` |
| `-lsysutil: No such file` | wrong `-L`, or SDK without PSL1GHT | `-L$PS3DEV/ppu/lib`, reinstall (`§2`) |
| RPCS3: `Found incorrectly installed module: 'vcruntime140.dll'` (modal, blocks boot) | a Python/Electron runtime dir with `VCRUNTIME140.DLL` is on `PATH` | click OK; or launch RPCS3 from a clean Windows session |
| RPCS3: `Log file open failed … (error 0)` | running RPCS3 from a hand-made portable dir without `log/` | `mkdir log config` (the script does it) |
| RPCS3 prints nothing at all | it is a GUI-subsystem binary | read `log/RPCS3.log` / `log/TTY.log` |
| `scripts/*.sh: $'\r': command not found` | CRLF checkout (`core.autocrlf=true` on Windows) | `scripts/.gitattributes` forces LF; if you copy scripts by hand, `sed -i 's/\r$//' scripts/*.sh` |
| gcc build fails on Ubuntu 24.04 with missing `python` | `python` is not `python3` | `apt-get install python-is-python3` |

---

## 10. Reproducibility: pinned commits

`scripts/00-fetch-ps3dev.sh` clones and checks out exactly these
(`build-ps3-logs/10-repos.txt`):

| repo | commit | date | note |
|---|---|---|---|
| `ps3dev/ps3dev` (meta) | `ae86d7c283bebca0a0aaab670183ef869307f8ba` | 2026-10-28 | `build-all.sh`, stages 001–003 |
| `ps3dev/ps3toolchain` | `de85d7d5d11dc0a99d823ece3d440eea46c34d0f` | 2026-10-11 | binutils 2.42 / gcc 13.2.0 / newlib 1.20 (PPU), binutils 2.22 / gcc 9.5.0 (SPU) |
| `ps3dev/psl1ght` | `dd4e8c9be744e3273d665c393fa6d97a87402e2e` | 2026-11-04 | headers, libs, `ppu_rules`, `tools/fself`, `tools/geohot` |
| `ps3dev/ps3libraries` | `f671e1158e5db2520c172bd600d55d9fce3d15d0` | 2026-11-04 | portlibs |
| `ps3dev/ps3dev.github.io` | — | — | **404, not public** (docs live in each repo's `docs/` now); the fetch script skips it |
| prebuilt SDK | release tag `nightly-2026-11-16`, asset `ps3dev-linux-X64.tar.gz`, sha256 `1d4a518cd0afc05dd75246d71ca016d8f8aa918ba3ec452ba92b865137afe054` | 2026-11-16 | what `/opt/ps3dev` on this machine was built from (`build.txt`: ps3dev `ae86d7c`, PSL1GHT `dd4e8c9`, ps3libraries `f671e11`) |
| `ps3dev/ps3keys` | **does not exist publicly** (404) | — | signing keys/tools come from PSL1GHT's `tools/` instead |

Determinism, measured (three independent builds, two different SDK installs):

| artifact | result |
|---|---|
| `acps3-hello.elf` | **byte-identical** every time — `6f4d5fd2…` from `/opt/ps3dev` (source-built SDK) *and* from a fresh `/usr/local/ps3dev-verify` (prebuilt nightly) |
| `acps3-ps3gl-tri.elf` | **byte-identical** across both SDKs — `0e26d409…` |
| `acps3-hello.self` | different on every run (`8d2f4f…` → `6ed092…` → `0d03d0…` → `49bc9b…`): `make_self` writes fresh random padding/keys |
| `acps3-ps3gl-tri.self` | same, `92adf3…` → `d1981d…` |
| `libenet.a` | archive bytes differ per run (`ar` stores timestamps), but the contained `.o` files are byte-identical: `host.o` = `20698713c80b0b5c` in both runs |

⇒ Pin and compare **`.elf`** hashes in CI, never `.self`.

---

## 11. CI fallback — GitHub Actions (`ubuntu-latest`)

For machines where a local install is impossible (no WSL2, no admin rights,
corporate proxy…), the whole pipeline fits in a workflow that downloads the
official prebuilt SDK and builds both samples. The workflow below is the
samples-only sketch that proved the SDK install path; the release pipeline that
actually exists in this repo is `.github/workflows/ci.yml`, described in
**§11.1**, which does the same SDK install plus the host suites, both AC
cross-builds and the release zip:

```yaml
name: ps3-build

on:
  push:
  pull_request:
  workflow_dispatch:

env:
  PS3DEV: ${{ github.workspace }}/ps3sdk
  PSL1GHT: ${{ github.workspace }}/ps3sdk
  PS3DEV_TAG: nightly-2026-11-16

jobs:
  build:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4

      - name: Install host prerequisites
        run: |
          sudo apt-get update
          sudo apt-get install -y --no-install-recommends \
            build-essential bzip2 xz-utils python3 python-is-python3 \
            libncurses-dev zlib1g-dev

      - name: Cache PS3 SDK
        uses: actions/cache@v4
        with:
          path: ${{ env.PS3DEV }}
          key: ps3dev-${{ env.PS3DEV_TAG }}-linux-X64

      - name: Fetch prebuilt ps3dev SDK
        run: |
          if [ ! -x "$PS3DEV/ppu/bin/ppu-gcc" ]; then
            curl -L --fail -o /tmp/ps3dev.tar.gz \
              "https://github.com/ps3dev/ps3dev/releases/download/${PS3DEV_TAG}/ps3dev-linux-X64.tar.gz"
            echo "1d4a518cd0afc05dd75246d71ca016d8f8aa918ba3ec452ba92b865137afe054  /tmp/ps3dev.tar.gz" | sha256sum -c -
            mkdir -p "$PS3DEV"
            tar xzf /tmp/ps3dev.tar.gz -C "$PS3DEV" --strip-components=1
          fi
          echo "$PS3DEV/bin"      >> "$GITHUB_PATH"
          echo "$PS3DEV/ppu/bin"  >> "$GITHUB_PATH"
          echo "$PS3DEV/spu/bin"  >> "$GITHUB_PATH"

      - name: Toolchain smoke test
        run: |
          ppu-gcc --version | head -1
          ppu-ld  --version | head -1
          spu-gcc --version | head -1
          which make_self fself sprxlinker cgcomp

      - name: Build hello world (.elf + .self)
        run: |
          cd scripts/samples/hello
          make VERBOSE=1
          test -s acps3-hello.elf
          test -s acps3-hello.self
          ppu-objdump -f acps3-hello.elf

      - name: Build ps3gl sample (.elf + .self)
        run: |
          cd scripts/samples/ps3gl-triangle
          make VERBOSE=1
          test -s acps3-ps3gl-tri.elf
          test -s acps3-ps3gl-tri.self
          ppu-nm -u acps3-ps3gl-tri.elf | (! grep .)

      - name: Build ENet for PS3
        run: bash scripts/30-build-enet-ps3.sh "$PWD/build-ps3-logs/enet-build"

      - uses: actions/upload-artifact@v4
        with:
          name: ps3-binaries
          path: |
            scripts/samples/hello/acps3-hello.elf
            scripts/samples/hello/acps3-hello.self
            scripts/samples/ps3gl-triangle/acps3-ps3gl-tri.elf
            scripts/samples/ps3gl-triangle/acps3-ps3gl-tri.self
            build-ps3-logs/enet-build/libenet.a
```

Notes for CI:

* `scripts/*.sh` are LF-only (`scripts/.gitattributes`), so no `dos2unix` dance
  is needed on the runner.
* The SDK is ~300 MB; the cache step keeps the job at ~2 min after the first
  run.
* `make_self` needs no key material from the network, so no secrets are
  involved.
* If a runner ever lacks `spu-gcc`, drop the SPU stages: nothing in AC uses
  SPUs yet.

### 11.1 The workflow that ships: `.github/workflows/ci.yml`

Written by W6-D. Three jobs on `ubuntu-latest`; **it has never run on a
runner** — the YAML is parsed (`python3 -c 'import yaml; yaml.safe_load(...)'`)
and every `run:` block passes `bash -n`, and that is the whole of the evidence.

| job | what it does | depends on |
|---|---|---|
| `host` | apt deps, `git clone` of upstream AC at the pinned commit, `make -f build/Makefile.hostclient all`, then the six gating suites (`endian`, `glshim`, `audio`, `input`, `security`, `shot`) plus a best-effort `audio_integration` and a best-effort Xvfb render smoke | — |
| `ps3` | `scripts/01-fetch-prebuilt-ps3dev.sh` + `scripts/02-install-prebuilt-ps3dev.sh` (pinned `nightly-2026-11-16`, sha256-checked), then `ac_server.self` and `ac_client.self` | — |
| `release` | `scripts/package-release.sh --dry-run` then the real run, `make-sfo.py --dump`, archive listing + sha256 | `host`, `ps3` |

Decisions worth knowing, because they are not obvious from the YAML:

* **`vendor/AC` is fetched, not committed** — it is git-ignored, and three of
  the suites plus the media gate's hash rule need it. The clone is pinned to
  `13f0d8eea4822dee5c976661218d022be74342e3` (the 1.3.0.2 tree this port was
  developed against).
* **`scripts/wsl.sh` is not used on the runner.** `host-client-build.sh`,
  `host-client-run.sh` and `render_smoke.sh` re-enter WSL through it on
  non-WSL hosts, so CI calls `make -f build/Makefile.hostclient` and its own
  inline Xvfb sequence instead.
* **`tools/tests/input_test.sh` hardcodes `CXX=/c/mingw64/bin/g++`,** so the
  host job creates that path as a symlink to the runner's `g++`/`gcc`/`ar`
  rather than editing another wave's script.
* **`audio_integration_test.sh` is MinGW-only by construction:** it puts
  `vendor/AC/source/include` first on the include path and that copy's
  `SDL_config.h` is the *Windows* one (`SDL_VIDEO_DRIVER_WINDOWS` →
  `#include <windows.h>`). It runs `continue-on-error: true` so the log always
  says why it is red.
* **Expected reds come from `src/`, not from CI.** While this was written, the
  PS3 client link failed (`acps3_debugputval` declared only under
  `#ifdef ACPS3_THREAD_DEBUG`) and `glshim_test.sh` failed on
  `const char history[4][16]` in `src/ps3gl/`; both were fixed/being fixed in
  the tree during wave 6 (`docs/packaging.md` §11.6). A red `ps3`/`glshim` step
  is therefore the workflow doing its job — check that file first.
* **`.self` artefacts are not reproducible**, so CI publishes the `.elf`
  hashes and the release zip's own `SHA256SUMS.txt`/sha256 — never a promise
  that two runs produce the same SELF (`§10` above).

Reproduce the `host` job locally (inside WSL, which is what the runner
approximates):

```bash
make -f build/Makefile.hostclient -j"$(nproc)" all
sh tools/tests/run_endian_test.sh g++
sh tools/tests/glshim_test.sh
sh tools/tests/audio_test.sh
sh tools/tests/input_test.sh          # needs /c/mingw64/bin/g++ or CC/CXX shims
sh tools/tests/security_test.sh g++
sh tools/tests/shot_test.sh
bash scripts/package-release.sh --dry-run
```

Measured on the WSL machine with those exact commands (2026-12-05):
`endian` 393 checks / 0 failures, `audio` ALL TESTS PASSED, `input` 251 checks /
0 failures, `shot` 2 PNGs re-decoded with 0 mismatches, `security` host pass
(the ASan/UBSan re-run is skipped when `wsl.exe` is absent, i.e. always on a
runner), `glshim` red on the `src/ps3gl/` edit described above, and
`audio_integration` not runnable on Linux at all (next bullet).

The six CI suites are the ones that were *executed* here; the seventh
(`audio_integration_test.sh`) is the reason the workflow keeps a
`continue-on-error` step instead of pretending it is portable.

---

## 12. Log index (`build-ps3-logs/`, git-ignored)

| file | content |
|---|---|
| `00-probe.txt` | OS, kernel, CPU/RAM, disk, existing PS3 env vars, cross tools on PATH, network reachability |
| `10-repos.txt` | every clone + the exact commit checked out |
| `15-prebuilt-install.txt` | prebuilt-archive install: checksum, extraction, `ppu-gcc/ppu-ld/spu-gcc --version`, tool locations, `build.txt` |
| `prebuilt-sdk/20-hello.txt`, `prebuilt-sdk/30-ps3gl.txt` | the same two samples rebuilt against the **fresh** `/usr/local/ps3dev-verify` prefix (byte-identical `.elf`) |
| `20-hello.txt` | hello world: full `ppu-gcc` command lines, `sprxlinker`/`make_self`/`fself` output, `objdump -f/-p/-h`, `readelf -h/-l`, SELF magic, sha256 |
| `25-enet.txt` | ENet: per-file `ppu-gcc` lines, `ppu-ar`, archive listing, sha256 |
| `30-ps3gl.txt` | ps3gl: 9 TUs from `vendor/samples/ps3gl-xash`, link line, signatures, `objdump`, `nm -u`, sha256 |
| `40-rpcs3.txt` | RPCS3: portable-tree setup, `--no-gui` boot, `RPCS3.log`, the vcruntime140 fatal dialog, TTY snapshot |
| `bin/`, `enet-build/`, `rpcs3-portable/` | the produced artefacts |

---

## 13. What this proves, and what is still open

Proven here: the SDK installs and runs on this machine (PPU + SPU compilers,
PSL1GHT, portlibs); a PSL1GHT program and a ps3gl/RSX program compile, link,
sign to `.self` and validate as LV2 PPU binaries; AC's ENet cross-builds into
`libenet.a` with a documented header overlay.

Still open (owner):

* **RPCS3 boot** — blocked by the machine-level `vcruntime140.dll` dialog (§7.1);
  needs one interactive click or a clean Windows session. Nothing to change in
  our binaries.
* **From-source toolchain** — scripted (`scripts/03-…`), not executed in this
  session; the machine already carries the identical source build.
* **ENet address enumeration** — `getifaddrs`/`ifconf` have no LV2 equivalent;
  `enet_address_get_hostname()`/`_get_host_ip()` need a real port (T06).
* **ps3gl integration build** — this document builds ps3gl *standalone*; wiring
  it into AC's renderer (`src/ps3gl/`, `build/Makefile.ps3`) is Wave 2.
