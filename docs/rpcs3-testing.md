# RPCS3 test harness (AC-PS3) — W3-A rewrite

How to boot AC-PS3 `.self` artefacts in RPCS3 on this machine, how the W2-C
"guest never executes" wall was actually broken, and what our own binaries do
once they really run.

Owner of this file + `scripts/rpcs3-run.{sh,ps1}`: W3-A.
Evidence: `build-ps3-logs/rpcs3-runs/w3a-*` (git-ignored, re-generate with §4).

---

## 0. Status at a glance (W3-A, 2026-12-04)

| Item | State | Evidence |
|------|-------|----------|
| Guest PPU executes under RPCS3 | **DONE** | §3, `w3a-hello-shell/` (983 `PPU[0x`, 244 B TTY) and a fresh harness run `w3a-hello/` (985 `PPU[0x`, 244 B TTY, `log mentions this target: True`) |
| TTY (`printf`) output captured | **DONE** | `w3a-hello-shell/TTY.log` (§3.2) |
| Root cause of the W2-C wall | **FOUND: launch ancestry, not the build** | §2 |
| "`.lib.ent` aliases `.lib.stub` is fatal" (W2-C hypothesis) | **REFUTED** | §2.3 |
| Build/sign recipe needs changes? | **NO** — `ppu_rules` + `sprxlinker` + `make_self`/`fself` are correct | §2.4 |
| `ac_server.self` boots | **YES, to guest (`sys_*` HLE traffic), then VM access violation** | §3.3 |
| `ac_client.self` boots | **YES, to `cellGcm*`/`cellSysutil` init, then same fatal** | §3.4 |
| Screenshot of a frame | still not possible headless (`--no-gui` has no window) | old §5, unchanged |

---

## 1. The harness (thin, one launch path)

```
scripts/rpcs3-run.sh <file.self|file.elf|game-dir|/dev_hdd0/game/ID> [timeout_sec] [outdir]
scripts/rpcs3-run.sh -h
```

`rpcs3-run.sh` converts Git-Bash paths and runs `scripts/rpcs3-run.ps1`, which

1. records the current byte sizes of `<EmuDir>\log\RPCS3.log` / `TTY.log`
   (the log directory is **shared** with any other RPCS3 instance on this
   machine, including other agents'),
2. builds a temporary `run.lnk` and opens it with **`explorer.exe`**
   (double-click semantics — this one detail is what makes the guest run, §2),
3. waits `timeout_sec`, kills the emulator it started,
4. copies `RPCS3.log` + `TTY.log` into `outdir`, writes `meta.txt` and
   `summary.txt`, and reports `PPU[0x` count, TTY text, and whether the log
   actually belongs to this run ("log mentions this target: True/False" —
   `False` means another instance clobbered it, just re-run).

Environment overrides:

| var | meaning |
|---|---|
| `RPCS3_EMU_DIR` | RPCS3 install (default `%USERPROFILE%\Downloads\rspc3`) |
| `RPCS3_GUI=1` | do not pass `--no-gui` (a window appears; only with a real desktop) |
| `RPCS3_DIRECT=1` | plain child process instead of the shell launch — reproduces the `vcruntime140.dll` modal, diagnosis only |

**There is no copied emulator tree, no WMI/Task-Scheduler relaunch, no rebuilt
environment block any more.** Those were W2-C's machinery; they were slow and,
worse, they were the reason the guest never ran (§2).

---

## 2. Why the guest "never executed" (W2-C's blocker) — solved

### 2.1 The actual symptom

Every W2-C/W3-A run of a *child-of-an-agent-shell* rpcs3.exe produced a 1 012-byte
`RPCS3.log` ending in

```
·E 0:00:00.000894 SYS: Found incorrectly installed module: 'vcruntime140.dll'
   (path='%USERPROFILE%\AppData\Local\Programs\le-chat-desktop\resources\bin\vibe-app-server\_internal\VCRUNTIME140.dll', …)
```

…and a MODAL dialog. RPCS3 then sat there with `TTY.log` empty and
`PPU[0x count = 0`. When the launch *did* get past the modal it still produced
0 `PPU[0x` lines, which is what W2-C reported as "the guest never starts".

Nothing about that state is a property of the SELF. It is a property of the
launch: RPCS3 refuses to boot (`SYS: … failed`) if a CRT DLL was resolved from
the Electron app's directory. The DLL search directory is inherited from the
parent process, so **any** launch from this agent's process tree is poisoned —
PATH scrubbing does not help (W2-C proved it, W3-A re-proved it), and copying
`vcruntime140.dll` next to `rpcs3.exe` does not help either.

### 2.2 What does work: launch it like a user does

```
scripts/rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 25 <outdir>
```

`explorer.exe <run.lnk>` → `rpcs3.exe` with parent `explorer.exe` → no modal, and
the guest executes. Same binary, same config, same install, only the launch
differs. Manual equivalent, if you want to do it by hand:

```powershell
$ws = New-Object -ComObject WScript.Shell
$sc = $ws.CreateShortcut("$env:TEMP\rpcs3.lnk")
$sc.TargetPath      = '%USERPROFILE%\Downloads\rspc3\rpcs3.exe'
$sc.Arguments       = '--no-gui "C:\path\to\app.self"'
$sc.WorkingDirectory= '%USERPROFILE%\Downloads\rspc3'
$sc.Save()
Start-Process "$env:WINDIR\explorer.exe" -ArgumentList "$env:TEMP\rpcs3.lnk"
```

Things that **do not** work (tested this session, all end in the modal): direct
`./rpcs3.exe …` from Git Bash; `Start-Process` from PowerShell; `-WindowStyle
Hidden`; scrubbed `$env:PATH`; a `.lnk` opened with `Start-Process` (that keeps
PowerShell as the parent); copying `vcruntime140.dll`/`vcruntime140_1.dll` from
`System32` next to `rpcs3.exe`. Only letting **explorer** create the process
works.

### 2.3 W2-C's `.lib.ent` / `.lib.stub` hypothesis is wrong

The lines W2-C quoted are **not** about our executable:

```
·! ppu_loader: Loading library: liblv2.sprx
·W ppu_loader: **** Loaded to 0x10080000...0x10093b67 (size=0x13b68)
·! ppu_loader: Library liblv2 (rtoc=0x100a8ab0):
·! ppu_loader: ** Special: [module_start] at 0x100a0068 [0x10080000, 0x100a8ab0]
·E ppu_loader: Skipping PRX name registeration: liblv2, max=0x10090000
·W PPU: [0x10080000] Jump table not found! 0x1008007c-0x10093b68
```

Those addresses (`0x10080000`, `0x100a0068`, `0x1009271c`, `0x1008..`) are the
**LLE-loaded `dev_flash/sys/external/liblv2.sprx`**, which RPCS3 maps at
`0x10080000`. They appear in every run, including the working hello run, and in
a third-party PSL1GHT homebrew (`dev_hdd0/game/HLWPS3001`).

For our own EXEC the loader says, in the working run:

```
·! ppu_loader: * libent_start = *0xd2180      (ac_server.self, empty export table)
·! ppu_loader: * libstub_start = *0xd2180     (== libent_start: normal for PSL1GHT)
```

`libent_start == libstub_start` (empty `.lib.ent`, `.lib.stub` at the same
offset) is the **normal PSL1GHT static-EXEC layout** — a third-party PSL1GHT
homebrew on this machine has exactly the same shape (`*0x266e8` == `*0x266e8`).
With the launch fixed, such a binary runs: the loader does not need a non-empty
export table, and `module_start`/`module_info` are *not* consulted for a static
EXEC (they are PRX/SPRX concepts).

### 2.4 The build side is fine — what was verified instead

Checks done in this session (`build-ps3-logs/w3a/probe-*.sh`, log excerpts in
`build-ps3-logs/w3a/`):

| Check | Result |
|---|---|
| Is the PSL1GHT crt linked? | **Yes** — `ppu-gcc -v` shows `lv2-crti.o`, `lv2-crt0.o`, `lv2-sprx.o`, `crtbegin/crtend`, `lv2-crtn.o` and `-T …/lv2.ld` |
| `_start`, `module_start`, `__sys_process_param` present? | `._start` = `0x103f4` (T), `_start` descriptor in `.rodata` at `0x10000000` (that is what `ENTRY(_start)` picks, `e_entry = 0x10000000`), `__sys_process_param` in `.sys_proc_param` |
| Is `e_entry` the problem? | **No** — relinked with `-Wl,-e,._start` (e_entry `0x103f4`): identical behaviour |
| Does `sprxlinker` mangle the EXEC? | **No** — byte-identical `.lib.ent`, `.lib.stub`, `.sys_proc_prm_param` before/after |
| `make_self` vs `fself` vs `e_type=0xFFA0` | all boot identically once the launch is fixed; `make_self` (current `Makefile.ps3`/`.ps3client` recipe) is used everywhere below |
| Signature variants built for the record | `build-ps3-logs/w3a/variants/{v1-plain,v2-sprx,v3-entry-code,v4-sceexec}-*.self` |

=> **No signing or linker change was needed**; `build/Makefile.ps3`,
`build/Makefile.ps3client`, `build/config.mk`, `build/config-client.mk` are
untouched by W3-A.

---

## 3. What our binaries actually do now

### 3.1 The pass/fail signal

```
grep -c 'PPU\[0x' <outdir>/RPCS3.log      # > 0  => the guest PPU thread ran
wc -c           <outdir>/TTY.log          # > 0  => the guest printed
```

Both were 0 for every W2-C run; both are non-zero below.

### 3.2 `acps3-hello.self` — full run, TTY captured

```
$ scripts/rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 25 build-ps3-logs/rpcs3-runs/w3a-hello
```

`RPCS3.log` (983 `PPU[0x` lines), first guest lines:

```
·! 0:00:04.247265 {PPU[0x1000000] main_thread} PPU: Reading OPD section at 0x40368...
·! 0:00:04.247428 {PPU[0x1000000] main_thread} PPU: Reading .eh_frame section at 0x2e5f8...
·! 0:00:04.252340 {PPU[0x1000000] main_thread} PPU: Function analysis: 476 functions (601 enqueued)
·! 0:00:04.258711 {PPU[0x1000000] main_thread} PPU: Entering ppu_initialize(const ppu_module&..)
```

`TTY.log` — complete, 244 bytes, i.e. the guest ran `main()` to completion
(re-run through the current harness at 19:1x: `rc=exited  elapsed=8s`,
985 `PPU[0x` lines, same 244 B of TTY):

```
=== AC-PS3 / PSL1GHT hello world ===
argc=1 argv[0]=/app_home/acps3-hello.self
sysutil callback registered; ^ that means librt/lv2/sysutil links
tick 1/8
… tick 8/8 …
=== goodbye (g_exit=0) ===
```

(The `Reading OPD section at 0x40368` line is RPCS3 resolving `_start`'s function
descriptor — i.e. the PSL1GHT `ENTRY(_start)`/`.opd` scheme works exactly as
intended.)

### 3.3 `ac_server.self` — boots into the guest, then a VM fault

```
$ scripts/rpcs3-run.sh build/out/ps3/ac_server.self 55 build-ps3-logs/rpcs3-runs/w3a-server
```

* `SYS: Title: ac_server.self`, `Elf path: /app_home/ac_server.self`
* **12 616** `PPU[0x` lines. Guest HLE traffic: `sys_memory_allocate`,
  `sys_process_get_paramsfo`, `sys_prx_load_module('/dev_flash/sys/external/libsysmodule.sprx')`,
  `_sys_prx_start_module`, LLE module registration (`cellDaisy`, `cellSpudll`…).
* `_sys_process_get_paramsfo` → `CELL_ENOENT` (expected for a bare SELF with no
  `PARAM.SFO`; harmless).
* Then, 38 s in:

```
·F {PPU[0x1000000] Thread (main_thread) [0x0007a8a8]} VM: Access violation executing location 0x7c0802a4 (unmapped memory)
·W … SYS: Emulation has been frozen!
```

`0x7a8a8` is `.sbrk_init` in PSL1GHT libc (`ppu-objdump -d`:
`ld r3,-32592(r2)`), i.e. the crash is in **newlib/libc start-up**, not in AC code.
`TTY.log` is empty (§3.5).

### 3.4 `ac_client.self` — boots into RSX/GCM init, then the same fault

```
$ scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 95 build-ps3-logs/rpcs3-runs/w3a-client
```

* **58 245** `PPU[0x` lines, ran 67 s.
* Guest HLE calls: `cellGcmSys` ×207, `cellGcmSetFlipHandler/FlipCommand/
  FlipMode/FlipImmediate`, `cellGcmFunc` ×16, `cellSysutil` ×9,
  `sys_mmapper`, `sys_memory`, `sys_usbd`, `sys_prx` — i.e. **`ps3video`/RSX init
  and the sysutil event loop really execute.**
* Then the identical fatal:

```
·F 0:01:07.429585 {PPU[0x1000000] Thread (main_thread) [0x00270f60]} VM: Access violation executing location 0x7c0802a4 (unmapped memory)
```

Register dump from RPCS3 (abridged) — this is the interesting part:

```
r0 : 0x7c0802a6            <- an *instruction word* (mflr r0)
r2 : 0xf8010010            <- TOC = another instruction word (std r0,16(r1))
r10: 0x270f60              <- ld r3,-0x7f10(r2)      (the running function)
r12: 0x2b1198  -> mflr r0
```

A TOC register holding an instruction word is the classic signature of a **call
through a code address where an ELFv1 function descriptor was expected**: the
callee's first two words (`mflr r0`, `std r0,16(r1)`) were consumed as
`{entry_point, TOC}`. Both our server and our client die this way; the pure-C
hello (no static constructors, no libstdc++) does not.

Not yet ruled out (next wave, ~1 experiment each):

1. `-Wl,--gc-sections` (+ `-ffunction-sections`) vs PSL1GHT's `.ctors`/`.init_array`
   handling — build one variant without `--gc-sections`.
2. A C++ hello with one global constructor (`__attribute__((constructor))`) —
   if that reproduces the fault, it is the static-init path, not AC code.
3. Something taking `&func` across a shared-object boundary (`cellGcmSys`
   dispatch tables in `ps3gl`/`ps3video` are hand-built function arrays).

### 3.5 Why our `TTY.log` is empty although the code runs

PSL1GHT's `stdout` is **fully buffered** when it is not a tty. `acps3-hello`
calls `sysProcessExit(0)`, so newlib flushes and everything lands in `TTY.log`.
Our server/client **never reach a clean exit** (they fault), so the buffer is
lost and `TTY.log` stays 0 bytes even though `printf` "worked".

Workaround for later waves (owner: whoever owns `src/`): call
`setvbuf(stdout, NULL, _IONBF, 0)` (or `fflush(stdout)`) right after the first
`printf` in the platform init, so init traces survive a fault. Until then, read
guest progress from `RPCS3.log` (`sys_*`/`cell*` HLE lines), not from `TTY.log`.

---

## 4. Copy-paste recipes

```bash
# 1. canonical hello proof (must show PPU[0x > 0 and the TTY banner)
scripts/rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 25 build-ps3-logs/rpcs3-runs/w3a-hello
grep -c 'PPU\[0x' build-ps3-logs/rpcs3-runs/w3a-hello/RPCS3.log
cat            build-ps3-logs/rpcs3-runs/w3a-hello/TTY.log

# 2. our dedicated server
scripts/rpcs3-run.sh build/out/ps3/ac_server.self 60 build-ps3-logs/rpcs3-runs/w3a-server

# 3. our client (needs ~60-90 s: LLVM compiles ~350 k PPU instructions)
scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 95 build-ps3-logs/rpcs3-runs/w3a-client

# 4. boot the way it is installed on hardware (game folder + PARAM.SFO)
python build-ps3-logs/w3a/make-gamedir.py build-ps3-logs/w3a/gamedir-ACPS30002 \
       ACPS30002 build/out/ps3client/ac_client.self "AC-PS3"
cp -r build-ps3-logs/w3a/gamedir-ACPS30002 \
      "$HOME/Downloads/rspc3/dev_hdd0/game/ACPS30002"
scripts/rpcs3-run.sh /dev_hdd0/game/ACPS30002 90 build-ps3-logs/rpcs3-runs/w3a-gamedir
```

Notes

* `--no-gui` is the default and is enough for TTY + log evidence. A *window*
  (screenshots) additionally needs a real desktop; `RPCS3_GUI=1` only helps when
  the session actually has one.
* The install's `log\RPCS3.log` is truncated by **every** start, so if another
  RPCS3 instance is running (other agents do run retail games here), a run can
  be clobbered mid-flight. `summary.txt` says `log mentions this target: True`
  when the capture is yours — re-run if it says `False`.
* Do **not** park anything else in `%USERPROFILE%\Downloads\rspc3`: the install
  dir is shared. `build-ps3-logs/w3a/*.lnk` is where the launcher shortcut goes.

---

## 5. Evidence inventory (W3-A)

| path | what it shows |
|---|---|
| `build-ps3-logs/rpcs3-runs/w3a-hello-shell/{RPCS3.log,TTY.log}` | hello: 983 `PPU[0x` lines, complete 244 B TTY output (shell launch) |
| `build-ps3-logs/rpcs3-runs/w3a-server/` | `ac_server.self`: 12 616 `PPU[0x`, `sys_*`/`sys_prx` traffic, VM fault at `0x7c0802a4` |
| `build-ps3-logs/rpcs3-runs/w3a-client/` | `ac_client.self`: 58 245 `PPU[0x`, `cellGcm*`/`cellSysutil` init, same VM fault + register dump |
| `build-ps3-logs/rpcs3-runs/w3a-baseline/` | the *broken* launch for comparison: `hlwps3001`, `hlwps3001-freshtree`, `hlwps-userlike`, `hlwps-gui`, `hlwps-novideo`, `npeb00342` — all 0 `PPU[0x` |
| `build-ps3-logs/w3a/variants/` | `fself`/`make_self`/`e_entry`/`e_type` variants + copied ELFs (`a-sprxlinker.elf`, `c-before-sprxlinker.elf`) |
| `build-ps3-logs/w3a/probe-entry.sh`, `probe-crt.sh`, `probe-cache.sh`, `probe-crash.sh`, `make-variants.sh`, `make-gamedir.py` | the probes quoted in §2 and §3 (run via `scripts/wsl.sh <script>`) |

Cross-checks that the *machine* can run homebrew at all, used to rule out the
emulator/environment: `dev_hdd0/game/STUXPS300/USRDIR/selftest_file.txt`
(`supertux-ps3 … uptime_us=67495`, written by a guest on 2026-11-27) and per-title
shader/PPU caches under `…\rspc3\cache\{STUXPS300,GHELLOPS3,HLWPS3001,ENEMY7PS3}`.

---

## 6. Troubleshooting

| Symptom | Cause | Fix |
|---|---|---|
| Modal "Found incorrectly installed module: 'vcruntime140.dll'", 1 012-byte `RPCS3.log`, 0 `PPU[0x` | rpcs3.exe was created by a process of this agent's tree (inherited DLL search dir) | launch through `explorer.exe` + `.lnk` (harness default). PATH scrubbing, DLL copying and `Start-Process` do **not** help |
| `PPU[0x count = 0` but no modal | very old runs (W2-C) | re-run with the current harness; check `summary.txt` |
| `summary.txt` says `log mentions this target: False` | another RPCS3 instance (another agent's retail run) truncated the shared log | re-run |
| `TTY.log` empty while `PPU[0x > 0` | guest never flushed stdout (fault/exit) — §3.5 | read `RPCS3.log` HLE lines, or add `setvbuf(…_IONBF)` in the guest |
| `SYS: Emulation has been frozen!` | guest VM access violation; RPCS3 keeps the process alive on purpose | look for the `·F … VM: Access violation` line and the register dump right above it |
| `_sys_process_get_paramsfo` → `CELL_ENOENT` | bare SELF, no `PARAM.SFO` | expected; boot a game folder if it matters |
| `Skipping PRX name registeration: liblv2` / `Jump table not found! 0x1008007c` | LLE `liblv2.sprx`, unrelated to our binaries | ignore (§2.3) |
| Firmware missing | install without `dev_flash` | use the user's install; it has PS3 4.93 |
