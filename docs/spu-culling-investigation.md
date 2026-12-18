# SPU culling and visibility: investigation (read-only, no code changed)

Requested by the owner. Written after r62/r63/r64; numbers come from the r58 hardware log
(2,982 `ACPS3-PASS` windows, one long session) unless noted.

## 1. Where culling runs today

AssaultCube's world is **not an octree**. It is a 2D grid of `sqr` cells (floor, ceil,
wall type, a per-cell `occluded` byte) with mip levels (`wmip[]`). Visibility is a
2D occlusion map, not a 3D frustum or PVS walk.

| What | Where | Cost shape |
| --- | --- | --- |
| Ray table (the occlusion map) | `computeraytable()`, `src/worldocull.cpp` | 2048 rays (`NUMRAYS4`) marched across the grid, one `SOLID(S(x,y))` read per step. A comment in the source says 90% of this function is that one line. Runs once per frame. |
| Per-cell occlusion test | `isoccluded()` in `worldocull.cpp`, called from `render_seg_new()` in `worldrender.cpp:123` for every cell of the visible rectangle at each mip level | Float math (`ca`, `ma` macros with divides), then a scan of up to 512 `rdist[]` values. The source calls it "one of the most computationally expensive functions in the engine". |
| Per-model test | `rendermodel.cpp:788`, one `isoccluded()` call per model | Tens of calls per frame. Not worth offloading. |
| Particles | `render_particles` | `particles` bucket is 0.05 ms mean. Nothing to gain. |
| Shadows | none in this renderer | n/a |
| Frustum | handled by the ray-table angle test (`byaw`/`syaw` in `computeraytable()`) and the mip rectangle (`lodleft`..`lodbot`) | already cheap |

## 2. Share of the frame (r58 hardware log, mean over 2,982 windows)

| Bucket | Mean ms | Median ms |
| --- | --- | --- |
| frame total | 22.0 | 17.3 |
| world | 2.46 | 2.40 |
| strips | 5.01 | 4.60 |
| models | 2.96 | 2.40 |
| upd | 2.07 | 1.60 |
| hud | 0.51 | 0.30 |
| sky | 0.25 | 0.20 |
| particles | 0.05 | 0.00 |

`world` holds the ray table plus all `isoccluded()` calls. **The most that
culling can cost is therefore about 2.4 ms of a 17.3 ms median frame (14%).** Part of
`world` is the non-culling cell walk, so the real culling share is lower. The
log has no timer that splits the two. I did not guess a split.

## 3. Does it fit the SPU?

Constraints used: DMA in 16 KB chunks, 256 KB local store, results written to main
memory only (the repo's earlier plan, `docs/spu-vertex-plan.md`, found SPUs cannot DMA
into RSX memory), threading patterns from `vendor/samples/halo-ps3-port/spu/`.

**Ray table: poor fit as written, good fit if the data is repacked.**
- The grid is `sqr` records in main memory. One ray step is one small random read.
  An SPU would pay a DMA wait per step. That is worse than the PPU's cached reads.
- A 1-bit-per-cell solid bitmap built once at map load is 8 KB for a 256x256 map and
  128 KB for 1024x1024, so it fits the local store. Rays then run entirely in local store.
- Output is `rdist[512]` floats (2 KB) back to main memory. Fine.

**`isoccluded()`: good fit.** Each cell's test is independent. Inputs are the viewer position, the
cell, and `rdist[512]` (2 KB, resident in local store). Output is one byte per cell. A job
takes a block of cells and returns a byte array. It must go into a **separate result array**,
because `occluded` lives inside the `sqr` struct and an SPU write would need a
read-modify-write of a 16-byte-aligned neighbourhood. The PPU then copies the byte into
`sqr->occluded` (or `render_seg_new()` reads the array directly).

**Problems:**
1. **No overlap available for free.** `render_seg_new()` needs the result immediately for the
   cells it is about to draw. The ray table depends on `camera1`, which is set during the
   update. So the job cannot start much before it is needed. Gain is parallelism across
   SPEs (up to 5 or 6) shrinking latency, not overlap with other PPU work.
2. **Numerical differences.** SPU single-precision divide is an estimate plus refinement
   and rounds differently from the PPU. `isoccluded()` uses divides and float-to-int
   truncation. A rounding difference at a cell edge can flip occluded to visible or the
   other way. A false "occluded" shows as missing geometry. It would have to be made
   conservative (bias toward visible).
3. **No SPU build in the tree.** `scripts/spu/*` and `src/ps3audio/*` are staged for deletion
   in the working tree. The music decode path was tried and removed. SPU build, embed and
   thread-group code would have to be rebuilt first.
4. **Return on effort.** The vertex-expansion study in `docs/spu-vertex-plan.md` found
   0 to 0.1 ms. Culling is a better target than that, but the same lesson applies: the
   per-draw cost in `strips` (5 ms) is not touched by any of this.

## 4. Estimated gain and risk

- **Upper bound:** about 2.4 ms per frame (all of `world`). **Realistic:** 0.5 to 1.5 ms,
  and I would put it at the low end until the split is measured. That is about 3 to 9% of
  a 17.3 ms frame. It would not by itself turn 30 fps frames into 60 fps frames.
- **Risk: medium.** Wrong occlusion decisions are visible bugs (holes in the world).
  Needs a deterministic fallback to the PPU path and an A/B comparison mode that counts
  disagreements.

## 5. What to measure on hardware first (this is the real next step)

Add three timers, logged in the existing 300-frame `ACPS3-PASS` line, with no behaviour change:
1. `computeraytable()` total per frame.
2. Time spent inside all `isoccluded()` calls per frame, and the call count.
3. `render_seg_new()` total, so the cell walk can be separated from culling.

Decision rule: if (1)+(2) is under about 1 ms, stop. The SPU path will not pay for itself.
If it is 1.5 ms or more, the next step is a bitmap-based ray-table job on one SPE, run
beside the PPU version with a disagreement counter.

## 6. Other candidate jobs

Texture decode during loads (JPEG or PNG decode plus mipmap build) is the likelier
big win for load hitches. That is a separate question, and the new reload queue in r64
will give the data to size it (`R64 reload ... ms=` lines).
