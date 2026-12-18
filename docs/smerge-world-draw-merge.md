# smerge: the world-pass draw merge (added in r65)

Reminder note so the change can be turned off or removed later if it is ever needed.
Nothing here is committed; the code is in the working tree like the rest of the port.

## What it does

`renderstrips()` (the world surfaces, once per world pass) used to issue one draw per run:
each run of triangles, each triangle strip and each run of quads was its own `glDrawArrays`.

With `smerge` on, each texture batch is drawn as **at most two indexed draws**:

1. One `GL_TRIANGLES` draw: the triangle runs, then the triangle strips unrolled into triangles
   (GL winding, odd triangles swap their first two vertices).
2. One `GL_QUADS` draw: the quad runs. Quads are **kept as quads** (not split), so the diagonal and the
   vertex-colour shading are unchanged.

Order inside a texture is the same as before: triangles, strips, quads. A single draw is capped at
6,144 indices (`PS3_SM_MAXIDX`, a multiple of both 3 and 4); a longer list is flushed in pieces.
If a frame has more than 65,536 vertices in the `verts` array (the ps3gl index limit,
`PS3GL_MAX_ARRAY_VERTS`), that frame falls back to the old per-run path (counted as `fallback`).

Why this avoids the r30 hang: the r30 merge (see `build-ps3-logs/w8p/r30/README.md`) offset into one
bound vertex array and drew each run with a non-zero `start`. `rsxDrawVertexArray()` ignores `start`
for fetching, so the RSX read the wrong vertices and wedged. smerge never does that: it goes through the
ordinary `glDrawElements` path, which copies the vertices into one fresh ring carve and draws with
`start == 0`. It sends the same command sequence as any normal large draw.

## Switch and default

- Config key: `smerge=1` (default, on) or `smerge=0` (the per-run path, exactly the pre-r65 behaviour).
- File on the console: `/dev_hdd0/tmp/acps3-dbg.cfg` (the first readable copy wins; the game reads it at boot,
  so restart after changing it). The boot line in `acps3-boot.log` shows the value as `... smerge=N`.
- Edited by FTP in r65: the file had no `smerge` line, so the line `smerge=0` was appended, and later
  changed to `smerge=1`. Local copies are in `build-ps3-logs/w8p/r65/cfg/`
  (`acps3-dbg.cfg.orig`, `.smerge0`, `.smerge1`).
- The old file also holds stale keys from earlier rounds (`merge=0`, `vsync=0`, `blockflip=1`, `spu=1`);
  the current build ignores them.

## Where the code is

| File | What |
| --- | --- |
| `src/rendercubes.cpp` | `ps3_renderstrips_merged()`, `ps3_sm_flush()`, `ps3_sm_addtri()`, `PS3_SM_MAXIDX`, and the branch at the top of `renderstrips()` (`if(acps3_dbg_smerge && verts.length() <= 65536) ... else { per-run path }`). All inside `#ifdef PS3`. |
| `src/ps3platform.cpp` | `int acps3_dbg_smerge = 1;` (about line 1256), the `smerge` key in `acps3_dbg_kv()`, and `smerge=%d` in the boot `ACPS3-BOOT: dbg cfg` line. |
| `src/ps3platform.h` | `extern int acps3_dbg_smerge;` |

## How to change it later

- **Flip the default to off:** in `src/ps3platform.cpp` change `int acps3_dbg_smerge = 1;` to `= 0;`
  and rebuild. The config key still works to turn it on.
- **Turn it off without a rebuild:** put `smerge=0` in `/dev_hdd0/tmp/acps3-dbg.cfg` and restart.
- **Remove it permanently:** in `src/rendercubes.cpp` delete the whole `#ifdef PS3` block from
  `#define PS3_SM_MAXIDX` through `ps3_renderstrips_merged()`, and in `renderstrips()` delete the two
  `#ifdef PS3` blocks so only the original `loopj(renderedtexs) { glBindTexture(...); RENDERSTRIPS(sb.tris, ...); RENDERSTRIPS(sb.tristrips, ...); RENDERSTRIPS(sb.quads, ...); }` loop remains. Then remove
  the `acps3_dbg_smerge` definition, key and boot-line field from `ps3platform.cpp` and the extern from
  `ps3platform.h`, and the `#include "ps3platform.h"` that rendercubes.cpp gained under `#ifdef PS3`.
  The ring and `glDrawElements` code in `src/ps3gl/` was not changed by smerge.

## Log line

Every 600 `renderstrips()` calls (the main world pass plus the minimap and reflection passes):

`ACPS3-SMERGE calls=600 runs=<runs before> draws=<draws now> indices=<indices sent> fallback=<frames on the old path>`

`runs` is what the old path would have drawn; `draws` is what smerge drew. `ACPS3-WD` `dc` still counts every
draw (models, HUD, particles too), so it drops less than the world pass does.

## Measured result (r65, `ac_africa` 6v6)

- World pass: about 27 draws per call against about 620 runs, roughly 23 times fewer.
- All draws per frame at the same vertex load: about 40% fewer (for example 1,537 against 865 at 10,000 to
  15,000 vertices a second; 2,710 against 1,282 at 15,000 to 20,000).
- Frame time: **no measurable gain.** Same r65 package, same map, seconds 40 to 166 of each game:
  `strips` 2.84 ms with `smerge=0` against 2.79 ms with `smerge=1`; `world` 2.03 against 2.10 ms.
  The games had different players on screen, so a gain under about 0.3 ms cannot be ruled out.
  The `strips` cost is therefore not per-draw overhead.
- Stability evidence is thin: one 236-second game on `ac_africa` (about 14,000 frames, with the water
  reflection pass in use), no warnings, no hang, clean exit. Not yet tried on other maps, in a long
  session, or across several map changes. The safe default is arguably off; it is on because no problem was seen.
