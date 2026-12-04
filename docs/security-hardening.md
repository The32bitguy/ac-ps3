# Security hardening of the pre-existing parsers (wave 4)

Scope: the *pre-existing upstream* findings of the Sunfire review
(`.sunfire/runs/20261204-183634-106a89/report.md`, findings 6–9 and 11–19). The
in-change renderer/audio findings (1–5, 10) belong to W4-B; the code-injection
and parser findings below are engine code our port touches but did not write.

Every fix keeps the wire/file formats and the host behaviour unchanged, with two
deliberate exceptions, both listed in §4 (PS3 `cl_safemapcfg`, and truncated
waypoint files). Test: `tools/tests/security_test.cpp` +
`tools/tests/security_test.sh` (**346 checks, 0 failures**, clean under
`-fsanitize=address,undefined`).

## 1. Finding → fix → test

| # | Sev | Finding (CWE) | Sink | Fix | Test |
|---|-----|---------------|------|-----|------|
| 11 | HIGH | Unvalidated record count from a `.wpt` file (CWE-787) | `bot_waypoint.cpp:152` `bfp->read(&WPs[i], …)` into `WPs[1024]` | `recordcountfits(header.iWPCount, 1024)` before the version-1 loop; the load is rejected with a console message otherwise | `[finding 11/16]`: count 100000 rejected, 1024/0 accepted, 1025 and −1 rejected |
| 12 | HIGH | Unbounded run-length copy in the map-geometry loader (CWE-787) | `serverfiles.h:331` `loopi(n) memcpy(ss++, tt, …)` (case 255) | `rlerunextend()` refuses a run that would pass the layout end; the load aborts with `err = "map file broken: run-length block overflows the map layout"` | `[finding 12]`: 255-run one cube short of the end refused, exact fit allowed, canaries around the buffer untouched (16-cube and 1<<20-cube layouts) |
| 12b | HIGH | *Same pattern in the client decoder* (found while auditing the other RLE cases) | `worldio.cpp:189` `loopi(n) memcpy(s++, t, …)` | same `rlerunextend()` guard; `\f3while reading map: run-length block overflows the map` | as above (the helper is shared) |
| 13 | HIGH | Embedded map config executed as cubescript (CWE-94) | `worldio.cpp:309` `execute((const char *)q.buf)` (`HX_CONFIG`) | `cl_safemapcfg` (default **1 on PS3**, 0 elsewhere): the embedded config of a *server-delivered* map is not executed, only logged | `[findings 15/17/18]` + wiring check that `trustedmapcfg` gates the call |
| 14 | HIGH | Map `.cfg` executed as cubescript (CWE-94) | `worldio.cpp:1098` `execfile(mcfname)` | same gate: `execfile(mcfname)` skipped (logged) unless the map came from `packages/maps/official/`; `config/default_map_settings.cfg` (local, shipped) still runs | wiring check |
| 15 | MED | Path traversal in the `.wpt` load (CWE-22) | `bot_waypoint.cpp:122` `openfile(filename, "rb")` | map name must pass `safeplainfilename()` (no `/`, `\`, `:`, `..`, control chars; fits the buffer) before it becomes a path; `copystring`/`concatstring` instead of `strcpy`/`strcat` | `[findings 15/17/18]`: `../../x`, `..`, `sub/../../../etc/passwd`, `a/b`, `C:\…`, `/abs`, `a..b`, trailing control chars rejected; `ac_desert`, `ac_snow-2`, `1.3.0.2`, long demo names accepted |
| 16 | MED | OOB index from a `.wpt` link record (CWE-125) | `bot_waypoint.cpp:189` `WPs[path_index]` | `recordcountfits(path_index, m_iWaypointCount - 1)`; an out-of-range link is skipped with a message | `[finding 11/16]`: 5000 and −1 rejected, 1023 accepted only when 1024 records were loaded |
| 17 | MED | Path traversal in the `.wpt` save (CWE-22, arbitrary write) | `bot_waypoint.cpp:341` `openfile(filename, "wb")` | same `safeplainfilename()` gate before saving | wiring check + the shared predicate tests |
| — | MED | Same class in the waypoint *experience* files (`*.exp` load and save) | `bot_waypoint.cpp:LoadWPExpFile` / `SaveWPExpFile` | same gate (the review only named `.wpt`; the `.exp` path is built from the same untrusted `m_szMapName`) | wiring check |
| 18 | LOW | Demo playback path traversal (CWE-22) | `server.cpp:1223` `opengzfile("demos/%s.dmo")` | demo vote names are stripped with `behindpath()` at `SV_CALLVOTE`, and `setupdemoplayback()` refuses any name that fails `safeplainfilename()` | wiring check + predicate tests |
| 19 | LOW | Unbounded `sscanf("%s")` off the master TCP stream (CWE-120) | `server.cpp:4874` | `firsttoken(args, val, sizeof(val))`: first token copied with a bound, truncating instead of overflowing | `[finding 19]`: 5000-char argument truncated to 259 chars, canary bytes behind `val[]` intact, empty/blank lines rejected, other commands not matched |
| 6 | LOW | Fail-open commit pinning (CWE-494) | `scripts/00-fetch-ps3dev.sh` | a missing/unverifiable pin now **aborts**: clone failure, failed checkout, or `HEAD != pin` → `[FAIL] … exit 1`; the script ends non-zero if any repo failed | §5.1 |
| 7 | LOW | Unverified SDK tarball extracted and executed (CWE-494) | `scripts/02-install-prebuilt-ps3dev.sh` | pinned sha256 per TAG compared **before** `tar`/exec; no pin for a TAG or a mismatch → exit 1 | §5.2 |
| 8 | LOW | Unpinned upstream orchestrator executed (CWE-494) | `scripts/03-build-toolchain-from-source.sh` | the meta repo must check out the commit that `00-…` verified and recorded in `COMMITS.txt` (or `PS3DEV_META_REF`); `build-all.sh` must be tracked and unmodified | §5.3 |
| 9 | LOW | Predictable temp file (CWE-377) | `scripts/enet-ps3-compat/check-headers.sh` | `mktemp -d` (mode 0700) + `trap … EXIT` cleanup; probes live inside that directory | §5.4 |

## 2. Where the fixes live

The four decisions the parsers need are shared, so they live once, inline in
`src/tools.h` (section *"untrusted-input hardening helpers"*) — inline on purpose:
`tools/tests/security_test.cpp` then exercises the *same* code the parsers run,
without linking the engine (the parsers are client TUs that the host build does
not compile).

```c
safeplainfilename(name, maxlen)   // a name that becomes the last component of a local path
recordcountfits(count, capacity)  // a count/index read from an untrusted file header
rlerunextend(dst, src, run, end, cubesize) // one RLE block, never past `end`; NULL = refuse
firsttoken(line, out, outsize)    // first token of a line, truncated, for the master socket
```

Call sites (checked mechanically by the test script's "call-site wiring" section,
so a reverted call site fails the suite):

| File | Uses |
|------|------|
| `src/bot/bot_waypoint.cpp` | `recordcountfits(header.iWPCount, 1024)`, `recordcountfits(path_index, m_iWaypointCount - 1)`, `safeplainfilename(m_szMapName, …)` in `.wpt` load/save and `.exp` load/save; bounded `copystring`/`concatstring` |
| `src/serverfiles.h` | `rlerunextend()` for case 255 (the only RLE case that advances `ss` beyond one cube) |
| `src/worldio.cpp` | `rlerunextend()` in `rldecodecubes()`, `cl_safemapcfg` + `trustedmapcfg` for `HX_CONFIG` and the map `.cfg` |
| `src/server.cpp` | `firsttoken()` for `addgban`, `safeplainfilename(sg->smapname, …)` in `setupdemoplayback()`, `behindpath()` on demo vote names |

### 2.1 The map-config gate (`cl_safemapcfg`)

```c
#ifdef PS3
VAR(cl_safemapcfg, 0, 1, 1);   // PS3 default: map file = data
#else
VAR(cl_safemapcfg, 0, 0, 1);   // everything else: upstream behaviour, unchanged
#endif
static bool trustedmapcfg = true;   // set by load_world(): official map?
```

`load_world()` sets `trustedmapcfg = !cl_safemapcfg || <map came from
packages/maps/official/>`. Only shipped maps are trusted: `writemap()` and
`writecfggz()` write server bytes into `packages/maps/`, never into the
`official/` subdirectory, and `validmapname()` rejects the `/` needed to reach it.
The `pushscontext(IEXC_MAPCFG)` context is *not* a security boundary in 1.3.0.2
(`contextisolated[]` is all false and nothing calls `isolatecontext()`), which is
why the gate is at the `execute()`/`execfile()` call sites.

## 3. Why the case-255 bound is exactly the layout size

`layoutlen = 1 << (sfactor * 2)` cubes and `FLOORPLANBUFSIZE = sizeof(servsqr) <<
(SERVERMAXMAPFACTOR * 2)` = 4 MB = `1<<20` cubes, i.e. for the largest accepted
`sfactor` (10) `ee` is exactly the end of the allocation, as finding 12 says.
`rlerunextend()` therefore rejects a run when `(end - dst) / cubesize < run`,
which for sfactor<10 only rejects runs the loader could not have stored anyway.
No other case in that loop can advance `ss` past one cube: `254` copies in place,
`SOLID`/`default` write fields of `*ss`, and the loop's own `ss++` stops at `ee`.

## 4. Deliberate behaviour changes

1. **PS3 only, `cl_safemapcfg` default 1**: a map that did not come from
   `packages/maps/official/` no longer has its embedded `HX_CONFIG` or its `.cfg`
   executed; the console says so. Consequence: a custom/community map's
   per-mode settings (`mapoverride_*`, water/gamemode tweaks) are not applied on
   the PS3 client unless the user sets `/cl_safemapcfg 0`. Official maps and
   local scripts are unaffected. Host (non-PS3) builds keep upstream behaviour
   bit for bit — this is why the cvar exists instead of a hard-coded refusal.
2. **Truncated `.wpt` version-2 files**: a record whose read fails now stops the
   load (`truncated record %d of %d`) and `m_iWaypointCount` counts the records
   that were really loaded, instead of building nodes from uninitialised stack
   data. Complete files load exactly as before.
3. **Demo vote names** lose any directory part at the vote (`behindpath()`), the
   same treatment the map-name branch already had. A vote for `../../x` now names
   `x`, and a name that still fails the filter (e.g. `..`) reaches
   `setupdemoplayback()`, which refuses it with "cannot play demo: illegal demo
   name".
4. **Master `addgban`**: an argument longer than `MAXSTRLEN-1` is truncated
   instead of overflowing. A truncated token is not a valid IP/range, so
   `addgban()` rejects it as before.
5. **Illegal waypoint map names** now fail the load/save with a message instead
   of opening a traversed path. Only names that could never be a real map name
   (separators, `..`, control characters) are affected.

## 5. Verification

All commands run from the repository root (`ac-ps3`), host = MinGW-w64 g++ 15.1.0,
PPU = ppu-g++ 13.2.0 inside the `ps3dev` WSL distro.

### 5.1 Host server + platform test

```text
$ make -f build/Makefile.host all check
… 30 checks, 0 failures        (platform layer; Makefile.host check)
```

Server still runs and still loads every shipped map through the changed
geometry loop (this is the regression test for finding 12/12b):

```text
$ cd build/out/run && ../ac_server.exe -f28770
logging local AssaultCube server (version -1302, protocol 1300/104) now..
dedicated server started, waiting for clients...
added 44 servermaps
read 3 (3) IP list entries from 'config\geoip.cfg', 0 errors, 0 concatenated
```

(`-f28770` because a PS3 `ac_server.self` under RPCS3 of another wave holds the
default 28762–28764.)

### 5.2 Endian suite unchanged

```text
$ sh tools/tests/run_endian_test.sh
393 checks, 0 failure(s)
OK: bin/endian_map_legacy.bin … and bin/endian_map_new.bin … byte-identical, 1076 bytes
```

### 5.3 Security test (host + sanitizers)

```text
$ bash tools/tests/security_test.sh
== compiling with /c/mingw64/bin/g++
== running
AC-PS3 untrusted-input hardening test (docs/security-hardening.md)
[finding 11/16] waypoint file counts and link indexes
[findings 15/17/18] server-supplied names that become file paths
[finding 12] map geometry run-length blocks (serverfiles.h case 255, worldio.cpp)
[finding 19] master-server 'addgban' line
346 checks, 0 failures

== call-site wiring
  ok      src/bot/bot_waypoint.cpp uses the .wpt record-count bound
  ok      src/bot/bot_waypoint.cpp uses the .wpt link-index bound
  ok      src/bot/bot_waypoint.cpp uses the .wpt/.exp map-name sanitizer
  ok      src/serverfiles.h uses the bounded case-255 run-length copy
  ok      src/worldio.cpp uses the bounded case-255 run-length copy (client)
  ok      src/worldio.cpp uses the cl_safemapcfg map-config gate
  ok      src/server.cpp uses the bounded addgban parse
  ok      src/server.cpp uses the demo-name traversal check
  ok      src/server.cpp no longer has the unbounded sscanf("%s")
  ok      src/serverfiles.h no longer has the unbounded run-length copy

== sanitizer pass (ASan + UBSan) in WSL distro 'ps3dev'
346 checks, 0 failures
== sanitizer pass: clean (no ASan/UBSan report)

security_test: OK
```

The sanitizer pass compiles the same source with
`-fsanitize=address,undefined -fno-sanitize-recover=all` using the Linux g++ in
the `ps3dev` WSL distro. This host's MinGW g++ ships no ASan/UBSan runtime
(`ld: cannot find -lasan`), which is why the script delegates that pass.

### 5.4 The scripts fail closed

```text
$ PS3DEV_CACHE=/tmp/x/cache bash scripts/02-install-prebuilt-ps3dev.sh /tmp/x/prefix
  sha256    f9b8f4ae1aab9c27b0a3933fcba2df0fca45705a43fbb6014a0f7f147e3a40e9
  expected  1d4a518cd0afc05dd75246d71ca016d8f8aa918ba3ec452ba92b865137afe054
[FAIL] sha256 mismatch for …/ps3dev-linux-X64-nightly-2026-11-16.tar.gz: refusing to extract or execute it.
exit=1                                    (nothing was extracted)

$ PS3DEV_SRC=/tmp/y/src bash scripts/03-build-toolchain-from-source.sh
[FAIL] no pinned ps3dev meta commit available.
       run scripts/00-fetch-ps3dev.sh first …
exit=1

$ bash scripts/enet-ps3-compat/check-headers.sh      (PS3DEV=/nonexistent, scratch in $TMPDIR)
… 27 MISSING/have lines …
(scratch directory removed by the EXIT trap; $TMPDIR left empty)
```

`bash -n` passes on all four scripts.

### 5.5 PPU compile of the edited translation units

`ppu-g++ -fsyntax-only` with the real build flags (server config for
`server.cpp`/`tools.cpp`, client config for `worldio.cpp`/`bot_waypoint.cpp`):

```text
=== ppu-g++ -fsyntax-only  src/server.cpp (dedicated server config: serverfiles.h)
  OK server.cpp
=== ppu-g++ -fsyntax-only  src/tools.cpp (server config: the new tools.h helpers)
  OK tools.cpp
=== ppu-g++ -fsyntax-only  src/worldio.cpp (client config: cl_safemapcfg + rldecodecubes)
  OK worldio.cpp
=== ppu-g++ -fsyntax-only  src/bot/bot_waypoint.cpp (client config: .wpt parsing)
  OK bot_waypoint.cpp
```

The client-config runs set `-DPS3`, so the compiled `cl_safemapcfg` default is 1
(PS3) and the host/host-server builds still get 0 — checked by the two
definitions being `#ifdef PS3`-split in `worldio.cpp`.

## 6. Open items (not fixed here)

1. **`CBotManager::SetMapName()`/`CWaypointClass::SetMapName()`** does
   `strcpy(m_szMapName, map)` into `char m_szMapName[32]`
   (`src/bot/bot_waypoint.h:126`) from the same unfiltered `SV_MAPCHANGE` string.
   A >31-byte map name overflows that member before any of the checks above run.
   The header and the client packet handler (`clients2c.cpp:492`, which also
   skips `filtertext` for the map name) are outside this task's file ownership —
   for whoever owns `bot_waypoint.h`/`clients2c.cpp`: `copystring(m_szMapName,
   map, sizeof(m_szMapName))` plus `filtertext(text, behindpath(text),
   FTXT__MAPNAME)` at the `SV_MAPCHANGE` site (the `SV_MAPVOTE` handler already
   does exactly that at `clients2c.cpp:1170`).
2. **`scl.mapperm` defaults to empty** (`src/protos.h:1184`), so any client can
   upload a map with `SV_SENDMAP` (the admin gate at `server.cpp:3876` is off).
   The overflow is gone, but "unauthenticated map upload" is a server-policy
   decision, not a parser bug: recommend a non-empty default `mapperm` or an
   `incoming_limit`-style throttle in `server.cpp`.
3. **`protocol.cpp:539`** `delete buf` on a `new char[]` (pre-existing, flagged by
   W2-B): still warns under ppu-g++, not touched here.
4. **Test coverage limit**: the security test drives the shared guards and checks
   the call sites textually. It cannot execute `bot_waypoint.cpp` / `worldio.cpp`
   (client TUs, not in the host build) — their defence rests on the guard unit
   tests + the PPU syntax check + review. A client-side host build
   (`build/Makefile.hostclient`, wave 3) would allow a real file-level test of
   `LoadWaypoints()`; that needs a way to instantiate `CWaypointClass` outside the
   game, which is a bigger change than this task.
5. **The `.exp` load** still trusts `header.iWPCount` as a *loop* bound (no array,
   so no OOB): a crafted file makes it spin `fread()`s on a closed/short file.
   Cheap follow-up: bound it like the `.wpt` version-2 loop.
