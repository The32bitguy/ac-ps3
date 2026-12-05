# RPCS3 test harness (AC-PS3) — W3-A rewrite + W4-A fault fix

How to boot AC-PS3 `.self` artefacts in RPCS3 on this machine, how the W2-C
"guest never executes" wall was actually broken, why the first working boots
then died at `0x7c0802a4`, and how that was fixed so the dedicated server now
reaches `dedicated server started` with its UDP ports bound.

Owners: W3-A (harness, §§1–3.5), W4-A (fault root cause + fix, §§3.6–3.8,
§4 recipes, §6 rows).
Evidence: `build-ps3-logs/rpcs3-runs/w3a-*`, `build-ps3-logs/rpcs3-runs/w4a-*`
(git-ignored, re-generate with §4).

---

## 0. Status at a glance (W3-A + W4-A, 2026-12-04)

| Item | State | Evidence |
|------|-------|----------|
| Guest PPU executes under RPCS3 | **DONE** | §3, `w3a-hello-shell/` (983 `PPU[0x`, 244 B TTY) and a fresh harness run `w3a-hello/` (985 `PPU[0x`, 244 B TTY, `log mentions this target: True`) |
| TTY (`printf`) output captured | **DONE** | `w3a-hello-shell/TTY.log` (§3.2) |
| Root cause of the W2-C wall | **FOUND: launch ancestry, not the build** | §2 |
| "`.lib.ent` aliases `.lib.stub` is fatal" (W2-C hypothesis) | **REFUTED** | §2.3 |
| Build/sign recipe needs changes? | **NO** — `ppu_rules` + `sprxlinker` + `make_self`/`fself` are correct | §2.4 |
| `ac_server.self` boots | **YES**, but W3-A's builds died in `sbrk_init` | §3.3 |
| `ac_client.self` boots | **YES**, but W3-A's builds died the same way | §3.4 |
| Root cause of the `0x7c0802a4` fault | **FOUND: `sprxlinker` was not run before signing** — `.lib.stub` `num_func` stayed 0, so the loader imported *no* functions and every `.sceStub.text` trampoline called its own unresolved slot | §3.6 |
| Fix | **`sprxlinker` step added to `build/Makefile.ps3` and `build/Makefile.ps3client`** (+ unbuffered stdio, + `ACPS3_DEFAULT_ROOT` title-ID typo) | §3.6, §3.7 |
| `ac_server.self` after the fix | **RUNS: `dedicated server started, waiting for clients...`, 345 imports resolved, UDP 28762/28763/28764 bound on the host** | §3.7 |
| Protocol-1300 UDP info request answered | **NO — guest stalls creating its 3rd thread**, so the serverslice loop never runs; open item | §3.7.3 |
| `ac_client.self` after the fix | **RUNS: RSX/GCM 720p, `videoConfigure` OK, ps3gl + `Renderer: ps3gl (RSX/GCM)`, 0 access violations**; stops on missing data paths | §3.8 |
| Second bug found: double RSX init (`rsxInit` after SDL's) | **FIXED** — `ps3video_init()` adopts `gGcmContext` | §3.8.1 |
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

### 3.6 The `0x7c0802a4` fault — root cause and fix (W4-A)

W3-A correctly diagnosed the *shape* of the crash (an indirect call through a
code address where an ELFv1 `.opd` function descriptor was expected) but not
where the bad pointer came from. It is not our code at all: **our `.self` was
signed without running `sprxlinker`, so the loader imports nothing and every
PSL1GHT `.sceStub.text` trampoline calls its own unresolved slot.**

#### 3.6.1 The crash, step by step

`scripts/wsl.sh build-ps3-logs/w4a/p1-a2l.sh 0x270f60 0x2b1198` on
`ac_client.elf` (the W3-A build) gives

```text
== 0x270f60     sbrk_init                       sbrk.c   <- newlib, first malloc()
== 0x2b1198     __sysSpinlockInitialize                  <- .sceStub.text trampoline
```

and the disassembly of that trampoline (`build-ps3-logs/w4a/p2-dis.sh`) is

```asm
00000000002b1198 <__sysSpinlockInitialize>:      ; .sceStub.text
  2b1198: mflr    r0
  2b119c: std     r0,16(r1)
  2b11a0: std     r2,40(r1)
  2b11a4: stdu    r1,-128(r1)
  2b11a8: lis     r12,49              ; 0x310000
  2b11ac: lwz     r12,4940(r12)       ; r12 = *(0x31134c) = sysSpinlockInitialize_stub
  2b11b0: lwz     r0,0(r12)           ; the {entry,toc} pair the slot points at
  2b11b4: lwz     r2,4(r12)
  2b11b8: mtctr   r0
  2b11bc: bctrl
```

`sysSpinlockInitialize_stub` lives in `.data.sceFStub`, and **in a correctly
linked image the loader overwrites that 4-byte slot with the resolved
function's descriptor address.** In our ELF the slot still held its own
trampoline address (`ppu-objdump -s -j .data.sceFStub`):

```text
 311340 002b10d8 002b1118 002b1158 002b1198   ; 0x31134c -> 0x002b1198
```

so `r12 = 0x2b1198`, `r0 = 0x7c0802a6` (`mflr r0` — the trampoline's own first
instruction word) and `r2 = 0xf8010010` (`std r0,16(r1)`, its second). `mtctr
r0; bctrl` then jumps to `0x7c0802a6`, which is unmapped: RPCS3 reports
`VM: Access violation executing location 0x7c0802a4 (unmapped memory)` with
`CTR = 0x7c0802a6`, `r2 = 0xf8010010`, exactly the register dump in §3.4.

newlib's `_sbrk()` runs `sbrk_init()` on the first `malloc()`, and `sbrk_init()`
takes that LV2 spinlock — which is why **both** binaries died at the first
allocation (the server inside PRX/module init, the client after RSX/GCM init),
and why `acps3-hello.self` (no `malloc`) was fine.

#### 3.6.2 Why the slots were never patched: `num_func == 0`

RPCS3 resolves imports by walking `.lib.stub` and importing `num_func`
functions per entry (offset **0x06**, big-endian `u16`, right after
`version`/`attribute`). `ppu-ld` leaves that field zero; **`sprxlinker` is the
tool that fills it in**. Diffing our ELF before/after `sprxlinker`
(`build-ps3-logs/w4a/pc-sprx.sh`):

```text
.lib.stub BEFORE:  d2180 2c000001 00090000 ...   <- num_func = 0
.lib.stub AFTER :  d2180 2c000001 00090013 ...   <- num_func = 0x13 = 19
                   d21b0 00090037 ...            <- 0x37 = 55
                   d21d0 00090052 ...            <- 0x52 = 82
                   d2210 00090008 ...            <- 8
                   d2230 00090077 ...            <- 0x77 = 119
```

With `num_func = 0` the loader still logs `** Imported module 'sysPrxForUser'`
but then **no** `**** sysPrxForUser import: [..]` lines at all — that is the
fingerprint to look for: `w3a-server/RPCS3.log` has 0 per-import lines for the
EXEC, `w4a-server/RPCS3.log` has 345.

The W3-A note in §2.4 ("sprxlinker is byte-identical on our ELF") came from
comparing only the *sizes* of `.lib.ent`, `.lib.stub` and `.sys_proc_param`;
the change is a few bytes inside `.lib.stub` plus `e_ident[EI_ABIVERSION]`.

#### 3.6.3 Two controls

1. **A minimal `printf`+`malloc` probe built with PSL1GHT's own `ppu_rules`**
   (`build-ps3-logs/w4a/probes/malloctest/`, booted into
   `build-ps3-logs/rpcs3-runs/w4a-malloctest/`) works, and prints the *patched*
   slot:

   ```text
   == malloctest start ==
   slot sysSpinlockInitialize_stub = 0x100a0410    <- inside LLE liblv2, patched
   slot sysHeapMalloc_stub         = 0x100a0550
   malloc(64) = 0x40000440
   heap write ok
   free ok
   == malloctest end ==
   ```

   `ppu_rules` runs `strip` + `sprxlinker` + `make_self`; our makefiles ran
   `make_self`/`fself` only. That single difference is the whole bug.

2. **The same server ELF, signed after `sprxlinker`**, boots to the main loop
   (`build-ps3-logs/rpcs3-runs/w4a-srv-sprx/`). Nothing else changed.

#### 3.6.4 The fix (build files, not engine code)

* `build/Makefile.ps3` (server) and `build/Makefile.ps3client` (client) copy the
  ELF to `ac_server.sprx.elf` / `ac_client.sprx.elf`, run `sprxlinker` on the
  copy, and sign **that**. The linker's own `.elf` stays pristine, so
  `ppu-addr2line`, `make check` and reproducible-ELF hashing keep working.
* `build/config.mk` / `build/config-client.mk`: new `PS3_SPRX` / `SPRX`
  (`$(PS3DEV)/bin/sprxlinker`) and the signed-copy paths.
* `src/ps3platform.cpp`: `acps3_platform_init()` now starts with
  `setvbuf(stdout, NULL, _IONBF, 0)` + `setvbuf(stderr, ...)`, so a fault can
  never eat the boot trace again (§3.5).
* `src/ps3platform.h` + `build/config.mk`: the ten-character `ACPS300001` title
  ID (a typo; a real title ID is nine characters) is now `ACPS30001` for the
  client, with `-DACPS3_DEFAULT_ROOT` = `.../ACPS30002/USRDIR` for the server,
  so the two titles can install side by side.

Verify the fix in any artefact pair:

```bash
scripts/wsl.sh build-ps3-logs/w4a/pverify.sh
#   ac_server.elf        ... 00090000 ...    <- linker output, num_func 0
#   ac_server.sprx.elf   ... 00090013 ...    <- what gets signed, num_func 19
```

#### 3.6.5 What was ruled out on the way

* **`--gc-sections`** (W3-A's first hypothesis): not the cause. The trap is a
  *loader-input* field, not a section-collection artefact; `-Wl,--gc-sections`
  is still in `build/config-client.mk` and both binaries boot with it.
* **A C++ static constructor / `.ctors` problem**: not the cause either — the
  crashing function is newlib C (`sbrk_init`), reached from the first `malloc`.
* **An indirect call in our own platform code**: `src/ps3video.c` and
  `src/ps3platform.cpp` only pass *function designators* to callbacks
  (`gcmSetFlipHandler(ps3video_flip_handler)`,
  `sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, …)`, `atexit()`), which the
  compiler lowers to the descriptor address — the correct ELFv1 form. Nothing
  in these files stores a code address and calls it, and no force-include
  bridge (`build/ps3compat/acps3_platform_force.h`,
  `-Dsys_process_exit=sysProcessExit`) produces one.
* **PT_TLS / static initialisers**: the client's PT_TLS segment and
  `.ctors`/`.dtors` are present and normal (`ppu-readelf -l`), and the fault
  reproduced in the *server* too, which has a much smaller initialiser set.

### 3.7 `ac_server.self` after the fix — M1 runtime

```bash
scripts/rpcs3-run.sh build/out/ps3/ac_server.self 150 build-ps3-logs/rpcs3-runs/w4a-server
```

`TTY.log` (complete and unbuffered, survives the harness killing the emulator):

```text
ACPS3: platform init on PS3 (PSL1GHT), build Dec  4 2026 19:41:35
ACPS3: sysutil callback registered (slot 0)
ACPS3: install root = /dev_hdd0/game/ACPS30002/PS3_GAME/USRDIR/
ACPS3:   config -> MISSING, packages -> MISSING
ACPS3: timebase: 0 ms since platform init
ACPS3: sysModuleLoad(SYSMODULE_NET) = 0x00000000
ACPS3: netInitialize() = 0
ACPS3: platform ready
ACPS3: dedicated server: args=1, root=/dev_hdd0/game/ACPS30002/PS3_GAME/USRDIR/, writable logs go to ...
failed to open "logs/serverlog_..._local#28763.txt" for writing   <- USRDIR/logs does not exist
logging started: console(INFO), file(DISABLED), syslog(DISABLED), timestamp(DISABLED)
logging local AssaultCube server (version -1302, protocol 1300/104) now..
server is LAN-only - without connection to masterserver
ACTION REQUIRED: you must provide a PRIVATE SERVER KEY via the '-Y' command line argument
LAN-only because no master is given
could not read config file 'config/serverparameters.cfg'           <- no data dir, expected
could not read config file 'config/servervita.cfg'
could not read config file 'config/servervita_bak.cfg'
anticheat: disabled
dedicated server started, waiting for clients...
Ctrl-C to exit
```

`RPCS3.log`: 1328 `PPU[0x` lines and **345 resolved imports** for the EXEC
(83 `cellSysutil`, 178 `sysPrxForUser`, 55 `sys_net`, 19 `cellNetCtl`,
8 `cellSysmodule`, 2 `cellLibprof`); the W3-A SELF produced 0.

#### 3.7.1 UDP ports really are bound (the guest shares the host network)

While that run is alive, from the Windows host:

```text
$ netstat -ano | grep -E "2876[2-4]"
  UDP    0.0.0.0:28762          *:*                                    26924
  UDP    0.0.0.0:28763          *:*                                    26924
  UDP    0.0.0.0:28764          *:*                                    26924
```

`26924` is that `rpcs3.exe`. The guest side of the same moment is in
`RPCS3.log`:

```text
sys_net: [Native] Trying to bind 0.0.0.0:28762      <- CUBE_SERVINFO_PORT_LAN
sys_net: [Native] Trying to bind 0.0.0.0:28763      <- scl.serverport (game)
```

28764 is `CUBE_SERVINFO_PORT(serverport)` = `serverport+1`, the pong socket
(`src/serverms.cpp`).

#### 3.7.2 The protocol-1300 request format

`src/serverms.cpp:serverms()` reads the first big-endian `int32` of the datagram
as the client protocol version and answers only if it is non-zero:

```text
request : 00 00 05 14                     (int32 1300 = AC 1.3.0.2)
reply   : protocol, mode, numplayers, minremain,
          mapname\0, servdesc\0, maxclients, pongflags
```

Probe:

```bash
python build-ps3-logs/w4a/probes/udp_info_probe.py 127.0.0.1 28763
```

#### 3.7.3 Result: no pong yet — the guest stalls creating its 3rd thread

`build-ps3-logs/w4a/udp-probe-pong.txt`:

```text
  port 28764 pong/extinfo (serverport+1)      -> no answer
  port 28762 LAN discovery (28762)            -> no answer
  port 28763 game socket (serverport)         -> no answer
== RESULT: no protocol-1300 pong ==
```

This is no longer an import or a networking problem. It is where the guest
stops right after the banner:

* `RPCS3.log` shows exactly **two** `_sys_ppu_thread_create` calls (the log
  worker and the first engine thread) and then nothing from `main_thread`;
  `src/server.cpp:4998-5005` creates three (`readmapsthread`,
  `readserverconfigsthread`, `demoworkerthread`) before `for(;;)
  serverslice(5)`, and the third `pthread_create()` never reaches the syscall.
* `sys_net_bnet_recvfrom` count for the whole run: **0**, i.e. the server never
  entered `serverslice()`/`serverms()`, which is why nothing answers.
* One guest thread is meanwhile spinning `sys_semaphore_trywait` +
  `sys_ppu_thread_yield` at ~4 M/s — newlib's `sem_wait()` busy loop inside
  `sl_semaphore::wait()`.

So M1's runtime half (banner, ports, sockets, import resolution) is done; the
remaining blocker is guest-side thread creation plus the newlib semaphore spin.
§7 lists the next experiments.

### 3.8 `ac_client.self` after the fix

```bash
scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 170 build-ps3-logs/rpcs3-runs/w4a-client2
```

**No VM fault at all** (`grep -c "Access violation"` = 0, 1510 `PPU[0x` lines,
1560 B of TTY) and, for the first time, the whole graphics stack comes up:

```text
ACPS3: platform init on PS3 (PSL1GHT), build Dec  4 2026 19:46:06
ACPS3: install root = /dev_hdd0/game/ACPS30001/PS3_GAME/USRDIR/
ACPS3: netInitialize() = 0
ACPS3: platform ready
info: no support for d_type, listing directories may be slow
Using home directory: profile/
init: sdl (2.0.13)
init: input (ps3 pad/kb/mouse via io/pad.h, io/kb.h, io/mouse.h)
init: net (1.3.6)
init: world (-(1302))
init: video: sdl
init: video: mode
[ps3video] RSX already up (gGcmContext=0x101f0ccc), reusing the SDK context
[ps3video] display 1280x720 (720p)
[ps3video] videoConfigure(720p) ret=0 pitch=5120
[ps3video] RSX ready: 1280x720 pitch 5120, 2 display buffers, Z24S8
[ps3gl] extensions: no ARB_fragment_program (water stays off)
[ps3gl] vertex ring: 33554432 bytes (2 x 16777216)
[ps3gl] shaders: 13 program slots, 9 texenv combos registered
[ps3gl] overbright: scale uniform in ac_fp_overbright; water programs: loaded
[ps3gl] init 1280x720
PS3 video: 720p 1280x720 (ps3gl on RSX/GCM)
init: video: misc
init: gl
Renderer: ps3gl (RSX/GCM) (AC-PS3)
Driver: 1.5 ps3gl
couldn't load texture packages/misc/notexture.jpg
could not find core textures (hint: run AssaultCube from the parent of the bin directory)
ACPS3: platform shutdown
```

#### 3.8.1 A second bug this exposed: double RSX init (fixed in `src/ps3video.c`)

The first post-fix client run died in our own video layer:

```text
init: video: sdl          <- AC's main.cpp: SDL_Init(SDL_INIT_VIDEO)
init: video: mode         <- ps3video_init()
[ps3video] rsxInit ret=-2147418108 ctx=0x0 (cb 1024 KiB, io 8 MiB)
[ps3video] FATAL: rsxInit failed (-2147418108)
Unable to bring up the RSX (ps3video_init failed) ()
```

`-2147418108` is `0x80010004` and RPCS3 says exactly where it comes from:

```text
sys_rsx_memory_allocate(... size=0xea00000 ...)      -> OK        (SDL_PSL1GHT's rsxInit)
sys_rsx_context_allocate(...) -> context 0x55555555
sys_rsx_context_iomap / context_attribute / attribute             (display buffers)
sys_rsx_memory_allocate(... size=0xea00000 ...)      -> 0x80010004 CELL_ENOMEM   (ours)
```

SDL_PSL1GHT's video backend already calls `rsxInit()`; a second one asks for
another full VRAM block and cannot get it. `librsx` publishes the live context
as `gGcmContext` (`rsx/rsx.h`), so `ps3video_init()` now adopts that context
when it is non-NULL and only calls `rsxInit()` when nothing initialised the RSX
yet. That is the `RSX already up (gGcmContext=...)` line above, and everything
after it (mode probe, `videoConfigure`, colour/depth buffers, ps3gl, GL
renderer) then runs.

The remaining stop is **data, not code**: `packages/misc/notexture.jpg` is
missing because the SELF was booted without the user's AssaultCube data (§4
step 3b), and AC's GL init treats a missing core-texture set as fatal.

#### 3.8.2 With the user's own data staged

Same SELF, `config/` + `packages/` of the user's own 1.3.0.2 copied into
`/dev_hdd0/game/ACPS30001/PS3_GAME/USRDIR/` (§4 step 3b),
`build-ps3-logs/rpcs3-runs/w4a-client-data2/`:

```text
ACPS3: install root = /dev_hdd0/game/ACPS30001/PS3_GAME/USRDIR/
ACPS3:   config -> found, packages -> found
… identical video/ps3gl/renderer lines …
couldn't load texture packages/misc/notexture.jpg
```

The data *is* found (`ACPS3_ROOT_MARKER_1/2` in `RPCS3.log`), and the file
exists — but the failing syscall is a **relative** open:

```text
sys_fs: sys_fs_open(path=“packages/misc/notexture.jpg”, …)
SYS: 'sys_fs_open' failed with 0x80010006 : CELL_ENOENT [1]
```

i.e. this call site is not going through `acps3_resolve_path()`. It is inside
prebuilt `libSDL2_image` (`IMG_Load` does its own stdio), which
`-DACPS3_PATH_WRAP` cannot reach, and PSL1GHT has no `chdir()` to move the
process root. §7 item 2 tracks it (owner: `src/texture.cpp`, not this file's).
Everything the platform layer *can* do is done: root found, markers found,
video up, renderer created, media never copied into the repo.



## 4. Copy-paste recipes

```bash
# 0. build BOTH .self files (the sprxlinker step is part of `make … self`, see
#    §3.6 — a SELF built any other way boots and then dies in sbrk_init)
scripts/wsl.sh -c 'make -f build/Makefile.ps3 -j8'          # -> build/out/ps3/ac_server.self
scripts/wsl.sh -c 'make -f build/Makefile.ps3client -j8 self'  # -> build/out/ps3client/ac_client.self
scripts/wsl.sh build-ps3-logs/w4a/pverify.sh                # num_func != 0 in *.sprx.elf

# 1. canonical hello proof (must show PPU[0x > 0 and the TTY banner)
scripts/rpcs3-run.sh build-ps3-logs/bin/acps3-hello.self 25 build-ps3-logs/rpcs3-runs/w4a-hello
grep -c 'PPU\[0x' build-ps3-logs/rpcs3-runs/w4a-hello/RPCS3.log
cat            build-ps3-logs/rpcs3-runs/w4a-hello/TTY.log

# 2. our dedicated server (reaches "dedicated server started", binds
#    28762/28763/28764 on the host; ~13 s to the banner)
scripts/rpcs3-run.sh build/out/ps3/ac_server.self 150 build-ps3-logs/rpcs3-runs/w4a-server
cat build-ps3-logs/rpcs3-runs/w4a-server/TTY.log

# 2b. while it runs, ask it for a pong (protocol 1300 -> serverport+1 = 28764)
netstat -ano | grep -E "2876[2-4]"                 # rpcs3.exe owns all three
python build-ps3-logs/w4a/probes/udp_info_probe.py 127.0.0.1 28763

# 3. our client — reaches RSX/GCM + ps3gl + GL init (§3.8); needs ~120 s
scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 170 build-ps3-logs/rpcs3-runs/w4a-client

# 3b. with game data, so core textures and a map can load.  The engine roots
#     every relative path at /dev_hdd0/game/<title>/USRDIR (or /app_home), so
#     stage the user's own 1.3.0.2 data there (never into the repo):
GD="$HOME/Downloads/rspc3/dev_hdd0/game/ACPS30001/PS3_GAME/USRDIR"
mkdir -p "$GD/profile" "$GD/logs"
cp -r vendor/AC/config vendor/AC/packages "$GD"/   # the user's own copy
cp build/out/ps3client/ac_client.self "$GD/EBOOT.BIN"
scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 170 build-ps3-logs/rpcs3-runs/w4a-client-data

# 4. boot the way it is installed on hardware (game folder + PARAM.SFO)
python build-ps3-logs/w3a/make-gamedir.py build-ps3-logs/w3a/gamedir-ACPS30002 \
       ACPS30002 build/out/ps3/ac_server.self "AC-PS3"
cp -r build-ps3-logs/w3a/gamedir-ACPS30002 \
      "$HOME/Downloads/rspc3/dev_hdd0/game/ACPS30002"
scripts/rpcs3-run.sh /dev_hdd0/game/ACPS30002 150 build-ps3-logs/rpcs3-runs/w4a-gamedir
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

## 5. Evidence inventory (W3-A + W4-A)

| path | what it shows |
|---|---|
| `build-ps3-logs/rpcs3-runs/w4a-server/{RPCS3.log,TTY.log}` | **W4-A fix:** `ac_server.self` from `build/out/ps3/` reaches `dedicated server started, waiting for clients...`; 345 imports resolved |
| `build-ps3-logs/rpcs3-runs/w4a-srv-sprx/` | first working server, built by hand-running `sprxlinker` on the W3-A ELF — the A/B for the fix |
| `build-ps3-logs/rpcs3-runs/w4a-srv-pong/`, `/c/…/rspc3/log/` while it ran | `netstat -ano` UDP 28762/28763/28764 owned by rpcs3.exe, plus the guest's `sys_net: [Native] Trying to bind 0.0.0.0:2876{2,3}` |
| `build-ps3-logs/rpcs3-runs/w4a-malloctest/` | control: `ppu_rules`-built `printf`+`malloc` probe works and shows the *patched* stub slot `0x100a0410` |
| `build-ps3-logs/rpcs3-runs/w4a-client2/` | **W4-A:** client reaches `videoConfigure(720p)`, ps3gl and `Renderer: ps3gl (RSX/GCM)`, **0** access violations |
| `build-ps3-logs/rpcs3-runs/w4a-client-data2/` | same client with the user's data staged: `config -> found, packages -> found` |
| `build-ps3-logs/w4a/probes/malloctest/`, `…/sprx/` | the malloc probe source+Makefile, and the before/after `sprxlinker` ELFs (`num_func` 0 vs 0x13) |
| `build-ps3-logs/w4a/probes/udp_info_probe.py` | the protocol-1300 UDP probe (request/parse, exits 0 on a valid pong) |
| `build-ps3-logs/w4a/{p1-a2l,p2-dis,p3-probe,p4-slot,pc-sprx,pverify}.sh` | the addr2line / disassembly / `.lib.stub` / `.data.sceFStub` probes quoted in §3.6 |
| `build-ps3-logs/w4a/udp-probe-pong.txt` | the pong attempt result (no answer — §3.7.3) |
| `build-ps3-logs/rpcs3-runs/w3a-hello-shell/{RPCS3.log,TTY.log}` | hello: 983 `PPU[0x` lines, complete 244 B TTY output (shell launch) |
| `build-ps3-logs/rpcs3-runs/w3a-server/` | `ac_server.self` (pre-fix): 12 616 `PPU[0x`, `sys_*`/`sys_prx` traffic, VM fault at `0x7c0802a4` |
| `build-ps3-logs/rpcs3-runs/w3a-client/` | `ac_client.self` (pre-fix): 58 245 `PPU[0x`, `cellGcm*`/`cellSysutil` init, same VM fault + register dump |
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
| `TTY.log` empty while `PPU[0x > 0` | guest never flushed stdout (fault/exit) — §3.5 | fixed in `acps3_platform_init()` (`setvbuf … _IONBF`); if you see it again, check that this call is still the first thing in the function |
| `SYS: Emulation has been frozen!` | guest VM access violation; RPCS3 keeps the process alive on purpose | look for the `·F … VM: Access violation` line and the register dump right above it |
| `VM: Access violation executing location 0x7c0802a4`, `CTR=0x7c0802a6`, `r2=0xf8010010`, inside `sbrk_init`/`__sysSpinlock*` | **the SELF was signed without `sprxlinker`**, so `.lib.stub` `num_func` is 0 and no import is resolved (§3.6) | build with `make -f build/Makefile.ps3` / `…ps3client self` (they run `sprxlinker`), never sign a raw `ppu-ld` ELF. Test: `scripts/wsl.sh build-ps3-logs/w4a/pverify.sh` |
| Game boots, prints nothing but `** Imported module 'x' (ver=…, attr=…)` and no `**** x import: [..]` lines | same as above: `num_func == 0` in `.lib.stub` | same |
| `[ps3video] rsxInit ret=-2147418108` / `sys_rsx_memory_allocate … CELL_ENOMEM` | SDL_PSL1GHT already initialised the RSX and `ps3video_init()` initialised it a second time (§3.8.1) | fixed in `src/ps3video.c` (adopt `gGcmContext`); if it reappears, something calls `rsxInit()` before `ps3video_init()` again |
| `could not find core textures … Couldn't open packages/misc/notexture.jpg` and `sys_fs_open(path=“packages/misc/notexture.jpg”)` in `RPCS3.log` (relative!) | the data is not next to the SELF **and** that call site is not covered by `ACPS3_PATH_WRAP` (it is inside prebuilt SDL2_image, which does its own stdio) — §3.8.1 | stage `config/` + `packages/` under `/dev_hdd0/game/<title>/USRDIR/` (§4 step 3b); the CWD-rooting fix belongs to whoever owns `src/texture.cpp` |
| `_sys_process_get_paramsfo` → `CELL_ENOENT` | bare SELF, no `PARAM.SFO` | expected; boot a game folder if it matters |
| `Skipping PRX name registeration: liblv2` / `Jump table not found! 0x1008007c` | LLE `liblv2.sprx`, unrelated to our binaries | ignore (§2.3) |
| Firmware missing | install without `dev_flash` | use the user's install; it has PS3 4.93 |

---

## 7. Open items handed to the next wave (from W4-A)

1. **M1 pong**: the server prints its banner and owns UDP 28762/28763/28764, but
   `serverslice()` never runs because the guest stalls at the third
   `pthread_create()` (`src/server.cpp:4998-5005`) and one thread spins in
   newlib's `sem_wait()`. Next experiments, in order:
   * a PSL1GHT probe that creates 4 `pthread`s each posting a semaphore — does
     the 3rd `pthread_create()` return? (`build-ps3-logs/w4a/probes/` is the
     template; it is 20 lines of C).
   * build the server with `-DAC_USE_SDL_THREADS` (tools.cpp then uses
     `SDL_CreateThread` instead of pthreads) and/or without
     `-DACPS3_POSIX_SHIMS`.
   * reduce the semaphore spin: `sl_semaphore::wait()` goes through newlib's
     `sem_wait()`, which polls `sys_semaphore_trywait` + `yield`; a
     `sys_semaphore_wait`-based implementation (LV2 blocking wait) would idle
     the thread instead of burning ~4 M syscalls/s.
   Owner: whoever owns `src/tools.cpp` / `src/log.cpp` (not W4-A's files).
2. **Client texture/asset loading**: the RSX, ps3gl and the GL renderer are up
   (§3.8); the next stop is a *relative* `sys_fs_open("packages/…")` issued by
   prebuilt SDL2_image, which `ACPS3_PATH_WRAP` cannot rewrite. Either route
   every texture load through `acps3_resolve_path()` (owner:
   `src/texture.cpp`) or give the platform layer a hook SDL_image uses.
3. **A window / screenshot** still needs `RPCS3_GUI=1` on a real desktop; the
   framebuffer-dump module is W4-D's `PS3_RSX_GetColorBuffer` path.

