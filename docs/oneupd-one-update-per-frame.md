# oneupd: one world update per displayed frame (added in r67)

Reminder note so the change can be turned off or removed later if it is ever needed.
Nothing here is committed; the code is in the working tree like the rest of the port.

## Why

The r66 profile (`ACPS3-PROF`, `ac_africa` 6v6) showed `c2sinfo` at 1.8 calls per displayed frame:
the main loop is free-running, so when no colour buffer is free the iteration still ran input, the
whole update (bots, physics, local server), audio and the culling ray table, and only then dropped the
frame and waited. About 0.8 of every iteration was work for a frame that was never drawn, and it counted
inside the frame budget. Expected saving: about 1.5 to 2 ms per displayed frame (physics steps do not
shrink, they are time-based at 200 per second).

## What it does

With `oneupd=1`, at the top of every loop iteration (before the clock is read), if `frames > 3` and the
window is not minimized, the loop waits until a colour buffer is free, then continues. So the iteration
that updates is the iteration that draws.

- The wait is `ps3video_wait_flip_slot_pump()`: polls every 200 microseconds, **capped at 8 ms** (same cap as
  the existing `ps3video_wait_flip_slot()`). If no buffer frees within 8 ms the loop carries on exactly as
  before, and a frame that still cannot draw takes the old drop-and-`flipwait` path. It cannot hang.
- While it waits it calls `gets2c()` (the ENet receive) about every 2 ms, so incoming packets are still
  serviced between updates. Position sends (`c2sinfo`) are still limited to once per 40 ms and still happen
  inside the update.
- The wait is counted in the `fwait` pass bucket.
- Game time is unchanged: `curtime` and `lastmillis` come from real elapsed time, physics runs at fixed
  5 ms steps from `lastmillis`, bot aiming is scaled by elapsed time. Updates just come about every
  17 ms instead of every 9 ms.

## Switch and default

- Config key: `oneupd=1` (on) or `oneupd=0` (the r66 loop). **The built-in default is 0 (off).** It is only on
  when `/dev_hdd0/tmp/acps3-dbg.cfg` contains `oneupd=1`, read at boot. The boot line
  `ACPS3-BOOT: dbg cfg ... smerge=N oneupd=N` shows the value in the log.
- In r67 the line `oneupd=1` was appended to the console config. Local copies are in
  `build-ps3-logs/w8p/r67/cfg/` (`acps3-dbg.cfg.before`, `.oneupd1`).

## Where the code is

| File | What |
| --- | --- |
| `src/main.cpp` | `ps3_pump_net()` (calls `gets2c()`), near the top under `#ifdef PS3`; and the block at the top of the `for(;;)` main loop, just before `int millis = SDL_GetTicks() - clockrealbase;` |
| `src/ps3video.c`, `src/ps3video.h` | `ps3video_flip_slot_free()` and `ps3video_wait_flip_slot_pump()` (PS3 section, next to `ps3video_wait_flip_slot()`) |
| `src/ps3platform.cpp`, `src/ps3platform.h` | `int acps3_dbg_oneupd = 0;`, the `oneupd` key in `acps3_dbg_kv()`, and `oneupd=%d` in the boot line |

## How to change it later

- **Off without a rebuild:** set `oneupd=0` in the config (or delete the line) and restart.
- **Make it the default:** in `src/ps3platform.cpp` change `int acps3_dbg_oneupd = 0;` to `= 1;` and rebuild.
- **Remove it permanently:** delete the `#ifdef PS3` block before `int millis = ...` in `src/main.cpp` and the
  `ps3_pump_net()` definition at the top; delete the two functions in `ps3video.c` and their declarations in
  `ps3video.h`; delete `acps3_dbg_oneupd` from `ps3platform.cpp`/`.h` (definition, `oneupd` key, boot-line field).

## What to check on hardware (this is how to tell if it worked)

- `ACPS3-PROF`: `c2sinfo` calls per frame should be about 1.0 (it was 1.8), and `raytable` calls the same.
- Pass timers: `upd`, `fwait`, `frame` against an r66 `ac_africa` game; `ACPS3-WD` fps and the share of
  seconds at 59 fps or better.
- Risks to look for: a return of the 60 to 30 fps snap (should not, the wait is bounded), movement that feels
  late, bots that react slower. Online the main effect is position sends at 20 Hz at 60 fps and about 15 Hz
  at 30 fps, which is how the desktop client behaves at those frame rates.
