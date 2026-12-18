# r68: what the new log lines mean (measurement only, no behaviour change)

r68 adds counters and timers to the r66 profiling. Config switches and game behaviour are the same as r66
(`smerge=1`, `oneupd=0` in the console config; r68 reads `oneupd` too). Nothing is committed.

## ACPS3-GPU (every 300 presented frames): is the RSX the limit?

After the last draw of each presented frame the code writes a backend label (index 100 to 107, the same primitive
the vertex ring uses) and the CPU only reads it, from every pass mark, the flip wait and present. It never waits.

| field | meaning |
| --- | --- |
| `lag=mean\|max` (ms) | CPU finished submitting the frame, to RSX finished it. About 0 to 1 = the RSX keeps up (CPU-bound). Several ms = the RSX is behind. `>2ms/>5ms/>10ms` count frames |
| `span=mean\|max` | from the earliest the RSX could start the frame (CPU began it, the previous finish, the previous flip) to its finish. `n` frames used, `blind` = frames where two finishes were seen in one poll |
| `sub=mean\|max` | CPU time from frame start to the end of submission |
| `depth` | frames submitted but not finished at submission time |
| `ring=KB verts subs` | per frame: bytes written into the vertex ring, vertices, draw submits. `ring` is the number item 1 (persistent world vertex buffer) would remove |
| `miss` | frames the ring was too small to track (should be 0) |

Accuracy: a finish is seen within about a pass mark of when it happened (usually under 1 ms, worse inside long unmarked code), so lag is an upper bound and span a rough one.
How to read it: heavy windows with `lag` mean above about 3 ms or `>5ms` frames common mean the GPU matters; if `lag` stays under 1 ms on heavy frames the limit is the CPU.

## ACPS3-PASS: engine split

The old `engine` bucket is now `engine` (the remainder) plus `setup` (dodynlights, camera, matrices, clear, up to the world traversal), `clients` (renderclients and its model batch), `ents` (renderentities and bounce entities), `hudgunp` (hud gun), `waypts` (waypoint think), `readd` (readdepth and edit entities), `stencil`. Marks book the time since the previous mark, so each is the work just before it.

## ACPS3-PROFP / ACPS3-PROFM: per-model cost, now with players and weapons

- `ACPS3-PROFP`: per draw phase, `phase=ms/frame|models/frame|vertices/model|submits/model`. Phases: `map` (scenery), `edit`, `clients` (players), `ents` (items, bounce), `hudgun`, `refl` (reflection pass), `other`.
- `ACPS3-PROFM`: top 24 models in 3 lines (`p=1..3`), each `phase:name=ms/frame|calls/frame|vertices/call|submits/call`. Table holds 256 entries (was 64); `lost` counts models that did not fit. The hud gun, drawn without batching, is now counted too.
