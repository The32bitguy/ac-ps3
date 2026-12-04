# RPCS3 test harness (AC-PS3, W2-C)

How to boot an AC-PS3 homebrew `.self` in RPCS3 on this machine, headlessly,
from Git Bash — plus exactly where the wall is today and what to do about it.

Owner: W2-C. Files: `scripts/rpcs3-run.sh`, `scripts/rpcs3-run.ps1`,
`docs/rpcs3-testing.md`, evidence under `build-ps3-logs/rpcs3-w2c/`,
`build-ps3-logs/rpcs3-runs/`, `build-ps3-logs/w2c/`.

`build-ps3-logs/` is in `.gitignore`, so the evidence below is **local only**
(re-generate it with the commands in §2); the harness and this document are the
committed deliverables.

---

## 0. Status at a glance

| Item | State | Evidence |
|------|-------|----------|
| Harness (`scripts/rpcs3-run.sh`/`.ps1`) written, runnable | **DONE** | §2 |
| RPCS3 starts headlessly and loads our SELF | **DONE** | §4, `rpcs3-w2c/60-loader-ok-but-no-ppu-thread.txt` |
| `vcruntime140.dll` modal fatal | **SOLVED** (clean-ancestry relaunch) | §3 |
| Firmware requirement (needed even for a homebrew SELF) | **SOLVED** (clean tree carries `dev_flash/`, fw 4.93) | §3.5 |
| Guest PPU actually executes / `TTY.log` output | **BLOCKED** — loader finishes, PPU thread is never created | §4 |
| Screenshot of a frame | **NOT POSSIBLE today** (`--no-gui` has no window; GUI mode dies; no CLI switch) | §5 |

Everything below was measured in this session; file names are relative to the
repo root.

---

## 1. What is installed here

| | |
|---|---|
| Emulator | `%USERPROFILE%\Downloads\rspc3\rpcs3.exe`, **RPCS3 v0.0.43-20663-0ca5eb0e Alpha \| master** (x64, Qt 6.12.1, LLVM 22.1.8, Vulkan SDK 341) |
| Second build | `%USERPROFILE%\Downloads\rspc3-st\rpcs3.exe` — *byte-identical copy* (same 70 044 160 bytes, same version). There is no alternative build to fall back to. |
| Firmware | PS3 4.93, installed in `…\rspc3\dev_flash\sys` (189 MB). Also boots retail games on this machine. |
| GPU | Intel Iris Xe (Vulkan; RSX renderer is forced to Vulkan, see §4.3) |
| Host | Windows 10.0.26200, 12 cores, 31.7 GiB |
| Clean emulator tree | `C:\rpcs3clean` (rpcs3.exe + DLLs + `qt6\` + `fonts\` + `Icons\` + `dev_flash\` + fresh `config\`, `log\`, `dev_hdd0\`, …), built by the harness |

RPCS3's CLI is minimal and was verified by scanning the binary:

```
$ grep -a -o -E '\-\-[a-z][a-z0-9_-]{3,20}' rpcs3.exe | sort -u   # only RPCS3's own option present:
--no-gui
```

So: **no `--headless`, no `--dump`, no config-path override, no `--version`/`--help`**
(GUI-subsystem binary; it writes `log/RPCS3.log` instead of stdout). The only
config-dir mechanism is "portable layout" — the emulator uses the directory the
exe lives in, which is why the harness runs from a private copy tree.

---

## 2. The harness

```
scripts/rpcs3-run.sh <path.self|path.elf|game-dir> [timeout_sec] [outdir]
scripts/rpcs3-run.sh -h
```

`rpcs3-run.sh` is a thin Git-Bash wrapper (path conversion + env knobs) that
executes `scripts/rpcs3-run.ps1` via
`powershell -NoProfile -ExecutionPolicy Bypass -File <ps1>` — never by passing
argv straight to a Windows exe from bash (that mangles `/`-paths).

`rpcs3-run.ps1` runs in two stages:

* **stage 1** (whatever ancestry the caller has): creates/validates the clean
  emulator tree, then **re-launches itself** so that the emulator process does
  not inherit this shell's DLL-search pollution (§3).
* **stage 2** (clean ancestry): starts `rpcs3.exe --no-gui <target>` with a
  *fully rebuilt environment block*, redirects stdout/stderr, enforces
  `-TimeoutSec` (kills on expiry), then copies `RPCS3.log` + `TTY.log` into the
  output directory and prints a summary.

Knobs (`RPCS3_*` env vars, or the matching `-Parameter`s):

| env var | ps1 parameter | default | meaning |
|---|---|---|---|
| `RPCS3_EMU_SRC` | `-EmuSrc` | `%USERPROFILE%\Downloads\rspc3` | install used as the source of the clean copy |
| `RPCS3_WORKDIR` | `-WorkDir` | `C:\rpcs3clean` | clean emulator tree (short path, no stray DLLs) |
| `RPCS3_LAUNCHER` | `-Launcher` | `wmi` | `wmi` (headless), `schtasks` (real interactive desktop), `direct` (diagnosis only) |
| `RPCS3_GUI=1` | `-Gui` | off | omit `--no-gui` |
| `RPCS3_SHOT=1` | `-Screenshot` | off | with `-Gui`: grab the largest RPCS3 window to `screenshot.png` |
| `RPCS3_REBUILD=1` | `-Rebuild` | off | delete + recreate the clean tree |
| `RPCS3_FRESH_CONFIG=1` | `-FreshConfig` | off | wipe `config\` before running |
| `RPCS3_NO_FIRMWARE=1` | `-NoFirmware` | off | build the tree **without** `dev_flash\` (firmware study, §3.5) |

Output directory (default `build-ps3-logs/rpcs3-runs/<stamp>-<name>/`):

```
summary.txt        <- what the console prints (RC, TTY, filtered log, screenshot status)
meta.txt           <- target, args, launcher, env PATH, rc, elapsed
RPCS3.log          <- emulator log (always the primary evidence)
TTY.log            <- guest printf() output (0 bytes == guest never wrote)
rpcs3-stdout.txt   <- host stdout (usually empty: GUI subsystem)
rpcs3-stderr.txt   <- host stderr (RPCS3 prints its *fatal* reasons here, see §3.5)
screenshot.png     <- only if -Gui -Screenshot succeeded
stage2.done        <- stage-2 completion marker (stage 1 waits on it)
```

### Copy-paste recipes

```bash
# canonical headless run of a .self (the only thing that works today)
bash scripts/rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 60

# boot the way it will be installed on hardware (game folder + PARAM.SFO)
bash scripts/rpcs3-run.sh build-ps3-logs/w2c/gamedir/ACPS30001 45

# firmware-less experiment (proves firmware is mandatory → §3.5)
RPCS3_NO_FIRMWARE=1 RPCS3_WORKDIR='C:\rpcs3clean-nofw' \
  bash scripts/rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 40

# start over with a pristine emulator copy
RPCS3_REBUILD=1 RPCS3_FRESH_CONFIG=1 bash scripts/rpcs3-run.sh <self> 60

# interactive-desktop launcher (needed if you want a window / -Gui)
RPCS3_LAUNCHER=schtasks RPCS3_GUI=1 RPCS3_SHOT=1 bash scripts/rpcs3-run.sh <target> 60

# diagnosis: reproduce the vcruntime140 fatal on purpose
RPCS3_LAUNCHER=direct bash scripts/rpcs3-run.sh <self> 20
```

---

## 3. Blocker #1 — `vcruntime140.dll` modal fatal (SOLVED)

### 3.1 Symptom (unchanged from T02's note)

```
·E 0:00:00.000511 SYS: Found incorrectly installed module: 'vcruntime140.dll'
   (path='%USERPROFILE%\AppData\Local\Programs\le-chat-desktop\resources\bin\
    vibe-app-server\_internal\VCRUNTIME140.dll', windows='C:\WINDOWS')
```

…then a **modal** RPCS3 dialog ("Fatal Error … Emulation is stopped"), so nothing
boots and `TTY.log` is never produced. Reproduce with `RPCS3_LAUNCHER=direct`
(`rpcs3-w2c/10-vcruntime-fatal-noWmi.log`).

### 3.2 It is *not* PATH, and it is *not* the environment block

Measured, in this order:

1. A child started with a completely rebuilt environment block still gets it.
   `cmd /c set` from the same `ProcessStartInfo` shows the scrubbed block really
   is what the child receives:

   ```
   PATH=C:\Windows\System32;C:\Windows;C:\Windows\System32\Wbem
   SystemRoot=C:\WINDOWS
   ```
   …and RPCS3 *still* logs the fatal (`probe5` scenario **S2**).
2. `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Windows\AppInit_DLLs` is
   empty, `LoadAppInit_DLLs=0`; `AppCertDlls` absent (`rpcs3-w2c/probe-environment.txt`).
3. Enumerating the modules of a *running, fatally-blocked* `rpcs3.exe` shows the
   DLLs come from the Electron runtime directory:

   ```
   dbghelp.dll            %USERPROFILE%\AppData\Local\Programs\le-chat-desktop\resources\bin\vibe-app-server\_internal\dbghelp.dll
   VCRUNTIME140.dll       …\_internal\VCRUNTIME140.dll
   VCRUNTIME140_1.dll     …\_internal\VCRUNTIME140_1.dll
   RTSSHooks64.dll        C:\Program Files (x86)\RivaTuner Statistics Server\RTSSHooks64.dll
   ```

   i.e. that directory is injected into the DLL search order of processes created
   **from this agent session's process tree** (`_internal` is not on the scrubbed
   `PATH`, and Windows would otherwise pick `C:\Windows\System32`).

### 3.3 What actually clears it: break process *ancestry*

| launch route | parent of `rpcs3.exe` | result |
|---|---|---|
| bash → `powershell -File` → `Process.Start` | powershell (agent tree) | **fatal** |
| `Shell.Application.ShellExecute` from that powershell | still agent-influenced | **fatal** |
| **WMI `Win32_Process.Create`** → `powershell -File` → `Process.Start` | `WmiPrvSE.exe` | **boots** ✅ |
| **Task Scheduler** (`LogonType Interactive`) → `powershell -File` → `Process.Start` | `taskhostw.exe` | **boots** ✅ (and has a real desktop) |

This is what `-Launcher wmi` (default) and `-Launcher schtasks` implement:
stage 1 = "relaunch myself somewhere clean", stage 2 = the real work.
The scrubbed environment block is kept in stage 2 as belt-and-braces, but the
**ancestry** is the actual fix.

### 3.4 Practical consequence

* Never launch RPCS3 (or any interactive Windows tool you need to be sane) as a
  direct child of this agent's shell.
* `-Launcher wmi` is enough for headless runs; `-Launcher schtasks` additionally
  gives an interactive desktop (session 1, `WinSta0`) — required if you ever want
  a visible window.
* If a future session sees the fatal again, the recipe is unchanged: relaunch
  through WMI/Task Scheduler, don't waste time on `PATH`.

### 3.5 Blocker #1b — firmware is mandatory (documented, not a bug)

A firmware-less tree fails cleanly and tells you why (stderr *and* log):

```
RPCS3: Booting '…acps3-hello.self' failed!
Reason: Firmware is missing
Title: "acps3-hello.self" (emulation is stopping)
```
```
·A SYS: Missing Firmware
·E ppu_loader: PS3 firmware is not installed or the installed firmware is invalid.
   You should install the PS3 Firmware (Menu: File -> Install Firmware).
·E sys_game: Error parsing firmware version
·E SYS: Booting '…acps3-hello.self' with cli argument failed: reason: Firmware is missing
```

Exit code `-1073740791` (`0xC0000409`, abort) — that is RPCS3 aborting on the
modal error in `--no-gui` mode. Nothing in `config.yml` bypasses this (there is
no "boot without firmware" toggle; the only route is `File → Install Firmware`
in the GUI, i.e. having `dev_flash/sys` present). The harness therefore copies
`dev_flash\` (189 MB) into the clean tree by default; full-boot evidence:
`rpcs3-w2c/30-boot-no-firmware.log`, `.stderr.txt`.

With firmware present RPCS3 reports `·A SYS: Firmware version: 4.93` and boots —
see §4.

---

## 4. Blocker #2 — RPCS3 loads the SELF, but the guest never runs (OPEN)

### 4.1 What the emulator does do

From `build-ps3-logs/rpcs3-w2c/60-loader-ok-but-no-ppu-thread.txt`
(target = a proper game folder with `PARAM.SFO`, see §4.4):

```
·A SYS: Firmware version: 4.93
·! SYS: Boot path: /dev_hdd0/game/ACPS30001/
·! SYS: Elf path: /dev_hdd0/game/ACPS30001/USRDIR/EBOOT.BIN
·! ppu_loader: *** sdk version: 0x192001
·! ppu_loader: SELF header information found: ctrl_flags1=0x40000000, authid=0x1010000001000003
·! ppu_loader: * libent_start = *0x325fc
·! ppu_loader: ** Imported module 'cellSysutil' (ver=0x1, attr=0x9, 0x0, 0x0) [0x325fc]
·! ppu_loader: ** Imported module 'sysPrxForUser' (ver=0x1, attr=0x9, 0x0, 0x0) [0x32628]
·! ppu_loader: ** Special: [module_start] at 0x100a0068 [0x10080000, 0x100a8ab0]
·! ppu_loader: ** Special: [module_stop]  at 0x100a0058 [0x10080080, 0x100a8ab0]
·! ppu_loader: ** Special: &[module_info] at 0x1009271c
·! ppu_loader: **** sysPrxForUser export: (0xe6f2c1e7) at 0x100a0110 … :  sys_process_exit
   …(a few hundred resolved imports/exports)…
·! {cellAudio Thread} cellAudio: Opened audio backend (sampling_rate=48000, …)
·! GUI: Changing stylesheet to 'Darker Style by TheMitoSan'
```

…and then nothing: `TTY.log` stays **0 bytes** and

```
$ grep -c 'PPU\[0x' RPCS3.log
0
```

A retail boot on the *same* machine logs dozens of
`{PPU[0x1000000] main_thread} PPU: …` lines a couple of seconds after the RSX
swapchain line; ours never gets there (reference log:
`build-ps3-logs/w2c/user-rspc3-logs/RPCS3.log`, from the user's own retail run).

### 4.2 Everything that was ruled out

| Ruled out | How |
|---|---|
| our clean emulator tree / config | same target fails in the **user's own proven install** (`-WorkDir %USERPROFILE%\Downloads\rspc3`), `rpcs3-w2c/35-user-install-ab.log` |
| `--no-gui` vs GUI | both fail, at the same point |
| a non-interactive desktop / Vulkan present | `-Launcher schtasks` (real `WinSta0` desktop) gives the *identical* boot and the same result |
| PPU recompiler (LLVM) | `Core: PPU Decoder: Interpreter (static)` → same |
| renderer | `Video: Renderer: Null` is rejected (`CFG: Setting the default renderer to Vulkan`) — no null/headless renderer in this build |
| signed vs fake SELF, SELF vs ELF | `acps3-hello.self`, `acps3-hello.fake.self`, `acps3-hello.elf` all identical |
| the *other* T02 artefact | `acps3-ps3gl-tri.self` behaves the same |
| missing `PARAM.SFO` / bare-file boot | booting a real game folder `ACPS30001` (title/serial/category parsed correctly) behaves the same |
| the environment block | scrubbed in stage 2 (proved with `cmd /c set`) |

### 4.3 Leading hypothesis (for T02 / W2-A / W2-B)

The loader logs PRX-style tables our static EXEC does not really have:

* `* libent_start = *0x325fc` — **the same address as `.lib.stub`**
  (`ppu-readelf -S`: `.lib.ent` @ `0x325fc`, size 0; `.lib.stub` @ `0x325fc`) —
  RPCS3 reads the *stub* table as an *export* table.
* Consequently RPCS3 reports exports of modules we never define
  (`sysPrxForUser`, `sysPs2Disc`, `sysBdMediaId`, `sysConsoleId`) with
  `fnids=0x10092778 faddrs=0x10092a70`, and locates `module_start`,
  `module_stop`, `module_info` at `0x100a0068 / 0x100a0058 / 0x1009271c` and a
  module range `[0x10080000, 0x100a8ab0]` — **all outside the loaded image**
  (segments end at `0x100525b8`, see `rpcs3-w2c/90-elf-inspection.txt`).
* RPCS3 then emits the "Jump table not found! 0x1008007c-0x10093b68" warnings and
  `ppu_loader: Skipping PRX name registeration: liblv2, max=0x10090000`, and never
  creates the main PPU thread.

So the guest image RPCS3 believes in is shifted/padded ~`0x70000` past reality.
Candidate fixes to try (build-side, **not** harness-side):

1. emit a **non-empty `.lib.ent`** (or at least one whose address does not alias
   `.lib.stub`) — e.g. build a `.sprx` and let RPCS3 load it as a PRX;
2. compare our `lv2.ld`/`make_self` output against a **known-good PSL1GHT
   homebrew SELF** that is confirmed to run on RPCS3 (any ps3dev sample);
3. try a newer RPCS3 build (the `v0.0.43-20663` here is the only one installed —
   `rspc3-st` is a byte-identical copy, not an alternative).

### 4.4 Game-folder layout used for the "real install" test

`docs/packaging.md` plans `/dev_hdd0/game/ACPS300001/USRDIR/`, so the harness was
also pointed at a folder instead of a file. RPCS3 then parses `PARAM.SFO` and
boots `/dev_hdd0/game/<ID>/USRDIR/EBOOT.BIN` exactly like a retail game
(`Boot path: /dev_hdd0/game/ACPS30001/`). Minimal SFO generator used
(artefact: `build-ps3-logs/rpcs3-w2c/gamedir-ACPS30001-PARAM.SFO`):

```python
import struct, io
def sfo(entries):
    n = len(entries); key_table_start = 20 + 16*n
    keys = b''; data = b''; recs = []
    for k, fmt, val in entries:
        recs.append((len(keys), fmt, len(val), len(val), len(data)))
        keys += k.encode('ascii') + b'\0'
        data += val + b'\0' * (-len(val) % 4)
    out = io.BytesIO()
    out.write(b'\x00PSF')
    out.write(struct.pack('<IIII', 0x00000101, key_table_start,
                          key_table_start + len(keys), n))
    for r in recs: out.write(struct.pack('<HHIII', *r))
    out.write(keys); out.write(data); return out.getvalue()
u8 = lambda s: s.encode('ascii') + b'\0'
e = [('APP_VER',0x0204,u8('01.00')), ('ATTRIBUTE',0x0404,struct.pack('<I',0)),
     ('CATEGORY',0x0204,u8('HG')),
     ('CONTENT_ID',0x0204,b'UP0001-ACPS30001_00-0000000000000000\0'),
     ('PARENTAL_LEVEL',0x0404,struct.pack('<I',1)),
     ('PS3_SYSTEM_VER',0x0204,u8('04.9300')),
     ('RESOLUTION',0x0404,struct.pack('<I',63)),
     ('SOUND_FORMAT',0x0404,struct.pack('<I',1)),
     ('TITLE',0x0204,u8('AC-PS3 hello (homebrew)')),
     ('TITLE_ID',0x0204,u8('ACPS30001')), ('VERSION',0x0204,u8('01.00'))]
open('PARAM.SFO','wb').write(sfo(e))
```

Then: `mkdir -p <gamedir>/ACPS30001/USRDIR && cp x.self <gamedir>/ACPS30001/USRDIR/EBOOT.BIN`.

---

## 5. Screenshots (for M2 / M3) — what is and is not possible

* `--no-gui` runs **without any window**, so there is nothing to capture; the
  guest framebuffer is only reachable if the guest writes it out itself.
* GUI mode (`-Gui`, no `--no-gui`) under an interactive desktop launcher still
  exits with `rc=1` after ~15 s and never creates a queryable window
  (`screenshot FAILED: RPCS3 has no visible window (headless?)`,
  `rpcs3-w2c/40-gui-screenshot-failure.*`). The harness supports
  `-Gui -Screenshot` (largest top-level window of the process, via `EnumWindows`
  + `CopyFromScreen`) but it cannot succeed while the emulator dies that fast.
* RPCS3 v0.0.43 offers **no CLI switch** for screenshots/frame dumps
  (`--no-gui` is the only option in the binary), and no headless mode.

**Recommended strategy for M2/M3** (in order of likelihood):

1. **In-guest frame dump** (best): have the ps3gl/video layer read the RSX
   colour buffer (`PS3_RSX_GetColorBuffer`, W2-A) and write a PPM/TGA via
   `cellFs` to `/app_home/` — that path is the emulator's `dev_hdd0/...` or the
   target's own directory, which the harness copies out. This also works on real
   hardware (`debugnet` variant if no file system write is wanted).
2. **Human-in-the-loop**: a person runs `rpcs3.exe` from the desktop and presses
   F12 (RPCS3 writes into `<emudir>\screenshots\`).
3. Re-test `-Gui -Screenshot` once the guest actually executes (§4 fixed) — the
   capture code is already in the harness.

---

## 6. Notes for W2-A (client) and W2-B (server)

Once `ac_client.self` / `ac_server.self` exist:

```bash
bash scripts/rpcs3-run.sh build-ps3-logs/bin/ac_server.self 90
bash scripts/rpcs3-run.sh build-ps3-logs/bin/ac_client.self 90
# then read the two files that matter:
cat build-ps3-logs/rpcs3-runs/<stamp>-ac_server.self/TTY.log   # guest printf
grep -c 'PPU\[0x' build-ps3-logs/rpcs3-runs/<stamp>-ac_server.self/RPCS3.log
```

* `TTY.log` + a non-zero `PPU[0x` count is the **pass/fail signal** for "the
  guest runs at all". Today both fail (§4) for T02's demo binaries, so treat the
  first `.self` you produce as a probe of the same blocker before debugging your
  own code.
* If the PPU thread does start, the dedicated server's sockets go through LV2 —
  grep the log for `sys_net`, and remember the emulator's `dev_hdd0` is
  `C:\rpcs3clean\dev_hdd0`, so AC's `-dedicated` config/media must be placed
  relative to `Boot path:` (use the game-folder layout of §4.4 to control it).
* Keep `-TimeoutSec` short (60–90 s): the emulator happily sits in a
  no-PPU-thread state until killed, and RPCS3's LLVM/SPRX workers keep 100 % CPU.

---

## 7. Troubleshooting table

| Symptom | Cause | Fix |
|---|---|---|
| Modal "Found incorrectly installed module: 'vcruntime140.dll'" | process ancestry polluted by this agent session (DLLs resolved from `…\vibe-app-server\_internal`) | use `-Launcher wmi` (default) or `-Launcher schtasks`; do **not** try to fix it with `PATH` |
| `Reason: Firmware is missing` (stderr) / `Missing Firmware` (log), rc `-1073740791` | clean tree built with `-NoFirmware`, or source install has no `dev_flash` | rebuild without `-NoFirmware` (harness copies `dev_flash\`), or install firmware in the GUI |
| `screenshot FAILED: RPCS3 has no visible window` | `--no-gui`, or GUI mode died first | see §5 |
| `stage 2 produced no summary.txt` | stage 2 threw before finishing | read `RPCS3.log` in the same directory; run the same command with `-Launcher direct -OutDir <dir>` to see the exception live |
| `Timed out`/`unknown` output, `TTY.log` 0 bytes, `PPU[0x` count 0 | the §4 blocker | not a harness problem — see §4.3 |
| Nothing on stdout from `rpcs3.exe` | GUI-subsystem binary | read `RPCS3.log` / `rpcs3-stderr.txt` |
| `Win32_Process.Create returned 9` | WMI needs an executable as first token | the harness prefixes `powershell.exe`; keep that if you write your own |

---

## 8. Evidence inventory

| file | what it shows |
|---|---|
| `build-ps3-logs/rpcs3-w2c/probe-environment.txt` | scrubbed env really reaches the child; `AppInit_DLLs`/`AppCertDlls` empty; modules of a blocked `rpcs3.exe` loaded from `…\_internal` |
| `build-ps3-logs/rpcs3-w2c/10-vcruntime-fatal-noWmi.log` | the modal blocker, reproduced on purpose (`-Launcher direct`) |
| `build-ps3-logs/rpcs3-w2c/20-boot-hello-self-schtasks.log` | full clean boot of `acps3-hello.self` (interactive desktop launcher), `TTY.log` empty |
| `build-ps3-logs/rpcs3-w2c/30-boot-no-firmware.log`, `.stderr.txt` | "Firmware is missing" abort |
| `build-ps3-logs/rpcs3-w2c/35-user-install-ab.log` | same target, user's own RPCS3 install → same no-PPU-thread result |
| `build-ps3-logs/rpcs3-w2c/40-gui-screenshot-failure.{meta,summary}.txt` | GUI mode `rc=1`, no window, screenshot impossible |
| `build-ps3-logs/rpcs3-w2c/50-final-headless-run.txt` | console transcript of a full harness run (game-folder target) |
| `build-ps3-logs/rpcs3-w2c/51-canonical-hello-run.txt` | console transcript of the canonical `acps3-hello.self` run, final scripts |
| `build-ps3-logs/rpcs3-w2c/60-loader-ok-but-no-ppu-thread.txt` | the extracted proof of §4 |
| `build-ps3-logs/rpcs3-w2c/90-elf-inspection.txt` | `ppu-readelf -h -l -S` of `acps3-hello.elf` (`.lib.ent` aliasing `.lib.stub`, segment ends, TLS) |
| `build-ps3-logs/w2c/probe*.ps1` | the isolation experiments (S1–S5, WMI vs ShellExecute vs Task Scheduler) |
| `build-ps3-logs/w2c/gamedir/ACPS30001/` | game-folder layout used for the install-like test |
| `build-ps3-logs/w2c/user-rspc3-logs/` | backup of the user's own RPCS3 log/config taken before A/B testing |
