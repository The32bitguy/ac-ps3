# Outline: getting 6v6 on ac_africa to a stable 60 fps

Analysis only, nothing here is built. Written after r67. Evidence: r66 and r67 `ACPS3-PASS`, `ACPS3-PROF`,
`ACPS3-WD` lines for `ac_africa` 6v6 (window 40 to 170 s), `docs/lessons.md`, `docs/spu-vertex-plan.md`,
`docs/spu-culling-investigation.md`, r33/r34 notes, and the PS3 skill guide (sections 1 and 3).
Estimates are my reading of the logs, not measurements; each has a "confirm with" line.

## 1. Where we are

r66 (best config), 108 seconds sampled: mean 52.3 fps, 53% of seconds at 59+ fps, 25% at 45 or lower, 6% at 30 or lower.
Median PASS window 19.6 ms, mean 21.1 ms. Budget is 16.7 ms (and 33.3 ms is the cliff: with vsync and triple
buffering, a frame a little over 16.7 ms is not "a bit slow", it loses a whole refresh).

Mean per displayed frame (ms), r66:

| bucket | ms | notes |
| --- | --- | --- |
| update (`upd`) | 3.1 | bots 2.6, `phys_step` 1.2, `movelocal` 0.3. Runs 1.75 times per displayed frame |
| world (`render_world` traversal) | 2.0 | CPU, cube/visibility walk |
| strips | 2.7 | world triangles to the vertex ring; 27 draws per call after smerge |
| models | 2.8 | the "mapmodels" mark only |
| engine | 2.5 | players, entities, hudgun, waypoints and everything not marked |
| hud | 0.7 | |
| audio | 1.15 | `updateaudio`, also runs per iteration |
| raytable | 1.06 | `computeraytable`, also per iteration |
| fwait / loopgap | 2.4 / 1.1 | waiting and untracked loop time |
| reflect / sky / particles | about 0.7 / 0.3 / 0.3 | |

Model draw detail (ms/frame mean, per 13.5 `model_render` calls): `endbatches` 4.5, `model_render` 4.1,
`rendermodel` queueing 0.6, shadows 0.35. Map scenery is the cost: chain-link fence about 1.4 ms per draw,
paint bucket 1.6, pallet 0.85, gate 0.71, ladder 0.47, dumpster 0.27, small props 0.06 to 0.15.

Facts that shape the plan:

1. **We are CPU-bound on the PPE.** We have never measured the RSX side (no GPU timing exists in the build).
   Everything below that says "CPU" is measured; everything about the GPU is inferred or unknown. Closing this
   gap is the first job (section 3, item 0).
2. **The 30 fps cliff is the real enemy.** r67 proved the update cannot go on the critical path of the draw;
   the overlap of the extra update passes with the vsync wait in r66 was doing real work. Gains must come from
   making work cheaper, not from moving it into the critical path.
3. **Heavy frames, not mean frames, decide stability.** At equal load r66 holds about 59 fps up to roughly
   15,000 vertices on screen, then 51 fps at 15,000 to 20,000, 40 fps at 20,000 to 30,000, 35 fps above 30,000.
   Draw count roughly doubles with it (about 630 to 2,000 to 3,900 draws). So the target is the busy frame
   (about 20,000 to 30,000 vertices, 1,300 to 2,000 draws), which runs about 25 to 28 ms today and needs to lose
   about 8 to 11 ms.

## 2. Ranked plan (updated after r68; the original ranking is in the git-less history of this file's first version)

### What r68 measured (ac_africa 6v6, 29 windows of 300 frames after the first 14 s of the map)

- **The RSX is not the limit.** `ACPS3-GPU` lag (CPU finished submitting, RSX finished) is 1.2 to 2.7 ms in every window,
  including the heaviest (30,000 vertices: 2.6 ms), and frames with lag over 5 ms are 0 to 11 of 300. Frames in flight
  at submit: 1.0. The RSX finishes about 2 ms after the CPU stops; it is waiting for us, not the other way round.
  Fill-rate options (dynamic resolution, texture changes, shader work) are **dropped from the plan**.
- **CPU draw submission scales with vertices.** Fitting `sub` (frame start to end of submission, update excluded)
  against vertices per frame gives about **3.0 ms + 0.53 ms per 1,000 vertices**. A 10,000-vertex frame costs 8.4 ms
  to submit, a 30,000-vertex frame 19.8 ms. The vertex ring takes about 36 bytes per vertex (295 KB per frame at 8,000
  vertices, 1,064 KB at 30,000), and draws are only 33 to 63 submits per frame, so draw-call count is not the cost.
- **The old engine bucket (2.5 ms) is mostly the players:** `clients` 1.43 ms, `ents` 0.35, hud gun 0.20, setup 0.10,
  and nothing measurable left in readdepth, stencil, waypoints. Players are 2.6 visible models per frame at about 1,100
  vertices each and cost 0.37 microseconds per vertex, so about 1.0 ms of that is the player model draws and about 0.4 ms
  the surrounding code.
- **Reflection costs real time and is on:** `reflect` 0.8 ms mean, **1.6 ms in the heavy windows** (plus 0.55 ms of models drawn
  inside the reflection pass, phase `refl`). It is a second world pass for water that still does not display correctly.
  The config key `reflmin` (percent of screen the water must cover) is 0 in the boot line, so it always runs when water is in view.
- **Map scenery is expensive per vertex, players are not.** Phase `map` is 3.17 ms for 12 models per frame at about 218
  vertices each. Per vertex that is 2 to 3.5 microseconds for the pallet, chain-link fence and grates against 0.2 to 0.5 for
  players, weapons and most other props. The pallet costs 1.57 ms per call for 454 vertices. That cannot be geometry
  copying (a 1,100-vertex player costs 0.4 ms). Something per call or per model is slow: texture binding or the
  `setskin` path, alpha or blend setup, or the model's own start/end render. The draw-submit counter stayed 0 inside model
  calls, so submission is deferred and the cost is elsewhere. **Not yet pinned down; next measurement.**
- **The CPU idles 4 to 6 ms per frame in heavy windows.** `fwait` is 3.9 ms mean and **6.3 ms in the five heaviest
  windows** (frame 30 ms). Only one flip may be in flight (`FB_COUNT` 3), so a frame that misses 16.7 ms waits for the next
  vblank even though the CPU could already be working on the next frame. That idle time is the 33 ms lock in numbers.
- Session: mean 46.5 fps, 26% of seconds at 59+, 49% at 45 or lower, 12% at 30 or lower (heavier game than r66; vertices
  18,700 mean). At equal vertex count: 52 fps up to 15,000, 50 at 15 to 20,000, 38.5 at 20 to 30,000, 36 above.

### The plan now

| # | Change | Gain (ms per frame) | Conf | Risk | Effort | Confirm with |
| --- | --- | --- | --- | --- | --- | --- |
| A | Turn the water reflection pass off (`reflmin` high, or skip until the fix lands) | 0.8 mean, 1.6 heavy, plus 0.5 models | high | low | none (config) | `reflect` pass and `refl` phase; check the water still looks acceptable |
| B | Find and fix the per-call scenery model cost (pallet, fence, grates, paint bucket, door, beam) | 1.5 to 3 | medium | low to medium | measurement, then small | per-call split of `setskin`, render, texture bind, with max, per model |
| C | Allow two flips in flight (4th buffer) so the CPU uses its idle 4 to 6 ms on heavy frames | not ms; heavy windows from about 33 ms frames to about 24 ms (30 to 40 fps) | medium | medium (input latency +1 frame, FIFO and flip logic) | small | `fwait` in heavy windows, fps histogram |
| D | Persistent static world vertex buffer | 1.5 to 2.5 | medium | medium-high | large | `ring` KB per frame in `ACPS3-GPU`; strips pass |
| E | Cut vertices on screen: fog/draw distance, distance cull of small props, player LOD | 0.53 per 1,000 vertices removed; 1 to 3 on heavy frames | high | low | small (config and cull rule) | `verts` and `sub` in `ACPS3-GPU` |
| F | Stagger bot thinking | 0.8 to 1.3 | medium | medium | medium | `bots` bucket (2.75 ms, 17 bot AI calls per frame) |
| G | Audio once per displayed frame or less | 0.6 to 1.0 | high | low | small | `audio` pass (1.3 ms) |
| H | Raytable once per displayed frame or less (SPU later) | 0.5 to 0.8 | medium | low | small | `raytable` (1.03 ms, 1.9 calls) |
| I | Adaptive quality safety valve | stops the cliff | high | medium | medium | share of seconds at 30 fps |
| J | Static model cache in RSX memory | 2 to 3, **only if B shows the cost is vertex copy, which r68 argues against** | low | high | large | decided by B |

What changed against the first ranking:

1. **GPU-bound options are gone** (measured, not assumed). The plan is CPU only.
2. **New item A, nearly free:** disable the reflection pass. It is the single cheapest gain and larger on heavy frames than anything else
   on the list per unit of effort.
3. **New item C (buffering).** The CPU is idle for 4 to 6 ms on heavy frames only because one flip in flight forces the 33 ms lock.
   This will not reach 60, but it raises the heavy-frame floor from about 30 to about 40 fps and costs little.
4. **Item B replaces the old "static model cache" as the model plan.** The old plan assumed the cost was copying vertices. r68 shows
   players with 1,100 vertices are cheap and a 454-vertex pallet is not, so the cause is per-call, and a geometry cache (now J) would
   not fix it. Measure first; B may be a small fix.
5. **Persistent world buffer (D) stays but its case is weaker than first thought:** at 0.53 ms per 1,000 vertices, the world's roughly
   10,000 vertices are about 5 ms of submission, so removing the copy could save a good part of it, but the cost model also includes
   per-vertex work other than the ring write that r68 cannot separate.
6. **Vertex count is now the main currency (E).** Every 2,000 vertices removed is about 1 ms; the heavy windows have 25,000 to 30,000.
7. **Items F, G, H keep their order** (unchanged measurements: bots 2.75, audio 1.3, raytable 1.03).

Honest sum for a heavy frame (about 30 ms window mean, 24 ms of CPU work): A 1.6 + 0.5, B about 2, E about 2, F 1, G 0.8, H 0.6, D about 2 gives
about 10 ms, which gets a 24 ms frame to about 14 ms. That is enough on paper, but it needs B and D to deliver and has no slack.
Without D and B the plan reaches about 20 ms (50 fps) on heavy frames. C and I are what keep the rest from locking to 30.

## 3. The options in detail

### 0. (Done in r68: the heavy frame is CPU-bound, see section 2.) Measure first: is the heavy frame CPU or GPU?

Nothing in the logs says how long the RSX takes. Two cheap probes, both config switches:

- `gputime`: write a backend label after the last draw of the frame and compare its arrival to the flip time
  (microsecond timestamps from the CPU side when the label is observed). If the label arrives well before vsync
  on a 25 ms frame, the GPU is idle and everything is CPU. If it trails submission, the RSX is the limit.
- `nomodels`/`noworld` diagnostic keys that skip a pass on the heavy scene. If frame time drops by about the
  CPU cost of that pass, it is CPU; if it drops by more, the GPU was the limit.

Expected cost: one round (r68). It decides how much to invest in 1 and 2 (CPU-side) versus fill-rate options
(section 4). The vertex format is 36 bytes per vertex and the texture path already lives in RSX memory with
full mip chains per the earlier texture work; resolution is 720p. Fill rate at 720p on RSX is normally not the
limit for this engine, but that is a guess until measured.

### 1. Persistent static world vertex buffer

Today every frame the visible vertices are copied (index-expanded, `expand_world_idx`) into the 32 MB ring in
36-byte vertices: 15,000 to 30,000 vertices is 0.5 to 1.1 MB per frame written through write-combined memory,
plus the PPE conversion loop. World geometry does not change per frame (`verts` is built once per map, and
smerge already draws it through `glDrawElements`). Plan: upload the whole converted world vertex array once per
map load into RSX local memory (65,536 vertices max under smerge is 2.4 MB), bind it once, and per frame write
only the index list. That removes the per-vertex conversion and most of the write traffic; per frame work is the
index copy (about 4 bytes per index).
Risks: the r30 hang class (offset into a bound array, `rsxDrawVertexArray` ignores `start`). The persistent buffer
avoids offsets because indices select vertices and the draw is `start == 0`. Edits (map editing, maps over 65,536
vertices, dynamic world changes like destroyed/moving geometry) fall back to the current path. Fallback counter
and config key (`wbuf`) as for smerge.
Gain: strips is 2.7 ms mean and about 4 to 5 ms on busy frames (r64 saw strips 4.7 ms on a heavy view); I expect
to remove half of it. Confirm with the `strips` pass at equal vertex counts.

### 2. Static map-model geometry cached in RSX memory

Chain-link fence at 1.4 ms per draw cannot be explained by drawing cost alone; it is the per-draw copy and
conversion of the model's triangles into the ring every frame. The same idea applies per model: for static,
non-animated meshes (fences, buckets, pallets, dumpsters, grates, gates, ladders) upload the converted vertex and
index data once at load and draw from it with a model matrix. Animated player and weapon models are separate
(they interpolate on the CPU) and stay on the current path.
Risks: highest of the list (shared state with the model batching code, alpha-tested textures, per-instance tint,
shadows, lighting that depends on position; instance transform currently baked into vertices vs applied by the
matrix). Needs a per-model switch (`mcache`) and a visual diff. A cheaper variant first: dedupe identical
instances in `endmodelbatches` so one conversion is shared by several draws of the same model.
Gain: map-model cost (model_render 4.1) is dominated by scenery; I expect 2 to 3 ms, the same order as the
fence/bucket/pallet figures once the copy cost is gone.

### 3. Distance and size cull of decorative models

Of 106.5 `rendermodel` calls per frame about 91 are already rejected as occluded, and 13.5 are drawn. Small
props (grass, bags, grates, crates) contribute 0.06 to 0.15 ms each. A distance cut-off by model radius
(draw only when the apparent size exceeds a threshold, with a short fade-free pop distance), plus dropping the
two worst scenery models beyond mid range, trims 3 to 5 draws. Keep the cut-off a config value so it is tuned in
play; gameplay-relevant models (cover that blocks sight) are the ones to leave alone.
Gain 0.5 to 1.5 ms, lowest risk of any model change. Confirm with PROFM and `model_render` calls per frame.

### 4. Stagger bot thinking

Bots cost 2.6 ms per displayed frame (AI 1.6, movement 0.7, items 0.1), for 11 bots, at 1.75 updates per frame.
Staggering means each bot runs its full decision step every second or third iteration (rotating), with elapsed
time passed so time-scaled aim and movement stay correct (`m_iFrameTime` and `ChangeAngle` are already
time-scaled). Cheap actions (turning, strafing along the current path) can continue every update using the last
decision. Gain about 1 ms. Risk: slightly slower bot reaction (one or two frames) and changed random draws;
visible only as slightly less twitchy bots. Confirm: `bot_ai` falls by one half, play check.
Related: waypoint scanning and `bot_items` are small; leave them.

### 5. Audio

1.15 ms per displayed frame, on the main thread: `updateaudio()` suspends and processes the OpenAL context each
iteration. Options in order of effort: (a) run it once per displayed frame, not per update iteration (about
0.5 ms); (b) run it every second frame (about 0.8 ms; sound positions lag by 16 ms, not audible); (c) move it
to its own PPU thread (the W9 SPU music branch already moved music off the main thread; positional mixing on a
thread is the same idea). (a) and (b) are minutes of work. Confirm with the `audio` pass.

### 6. Raytable

`computeraytable()` is 1.06 ms per displayed frame (1.75 calls). It builds the occlusion data used by
`rendermodel`; it only needs to run when the camera moved or at lower rate. Run it once per displayed frame
(0.46 saved), or every second frame and reuse (about 0.8 saved), accepting occlusion that is one frame old
(models near screen edges may pop for 16 ms). It is also the best **SPU candidate** in the list: it is a
compute loop over world data with a small output table, so an SPU job started at the top of the frame and joined
before model rendering would take it fully off the PPE (1.06 ms). SPU jobs have a mailbox round trip and need
the world cube data in DMA-able main memory, so this is the larger effort (the earlier culling investigation
estimated 0.5 to 1.5 ms realistic).

### 7. Settings and content levers (almost free)

Each is a config value, can be tried in one session on the same package:

- **Fog / far plane** (`fog`, default fixed by map): shortening the visible distance cuts both vertices and
  draws superlinearly on the busy frames. `ac_africa` has long sightlines; 20 percent less distance could be
  worth 1 ms on heavy frames. Gameplay effect: shorter view.
- **Dynamic shadow blobs** (`dynshadow`, 40 default): 0.35 ms (`model_shadow`). Setting 0 removes it.
- **Stencil shadows** (`stencilshadow`): confirm it is off on PS3 (not seen in PROF; a quick check).
- **Water reflection** (`waterreflect`, `reflectsize`): the reflect pass is about 0.7 ms and reflections are not
  yet drawing correctly, so it is cost with no visible gain. Disable until the reflection fix lands.
- **Particles** (`particlesize`, particle count caps): 0.3 ms, small.
- **HUD**: 0.7 ms; text draws are many tiny quads. Batch text into one draw per font (0.3 ms).
- **Bot count**: 6v6 has 11 bots; dropping to 5v5 saves about 0.25 ms of bot AI and one model each, but changes
  the game. Only as a last resort or a user setting.
- **Model LOD for players**: players are drawn at full detail; far LOD would cut vertices. Gain unknown; players
  were not in the PROFM table (it filled with scenery). Fix the table cap first, then decide.

### 8. Frame pacing and a safety valve

The 33 ms cliff is a pacing problem, not just a throughput problem. Ideas, ordered by value:

- **Adaptive quality**: if the last N frames missed 16.7 ms, scale a draw-distance/fog or model-cull factor
  down in steps (and back up slowly). It turns a 33 ms lock into small visual losses on heavy frames only, and
  is the only item here that **guarantees** stability instead of hoping for it. Medium effort, medium risk
  (visible pops; needs hysteresis).
- **Dynamic resolution**: render at 1152x648 or 1024x576 on heavy frames and scale up. Only helps if the GPU is
  the limit (measure first, item 0), and the engine's 3200x1800 virtual screen and HUD scaling add complications.
- **Frame-time smoothing via the third buffer**: already in place (FB_COUNT, bounded 8 ms wait). Nothing more to
  gain here; r67 showed that waiting earlier hurts.
- **Do not**: add a vsync-off option as a fix (tearing; the owner has already ruled it out) or move the update to the
  critical path again.

### 9. Work that runs for frames that are not drawn

Not the full `oneupd` idea (r67 hurt). The wasted work on a dropped-frame iteration that has no drawing to
overlap with is: audio (1.15), raytable (1.06), and part of bot AI. Gating just those two on "this iteration
will draw" (a flag set by `ps3video_flip_slot_free()` read, without waiting) gets most of 5 and 6 above without
moving the update. That is the same saving counted in 5 and 6; do not add them twice.

## 4. Options considered and not recommended

- **SPU vertex expansion**: the vertex ring is RSX memory that SPUs cannot write (`docs/spu-vertex-plan.md`).
  Pointless; dropped for good unless the ring moves to main memory, which the RSX then reads over FlexIO at
  reduced bandwidth (PS3 skill section 1, "RSX reading XDR"). Not worth it.
- **SPU for physics or bots**: pointer-heavy code with small data; porting cost far exceeds the 1 to 2 ms.
- **Threaded update (PPU second thread)**: the PPE has two hardware threads, so an update thread on the other
  one is plausible, but the engine's game state is a single-threaded global tangle (client, bots, physics, local
  server share state). A race would show up as rare desyncs and crashes. Highest risk; revisit only if
  everything above falls short.
- **Display-list replay merging** (r34): already done; the r64 data shows `dl` is no longer the problem.
- **Lowering texture quality**: textures already use mip chains and live in RSX memory; the fill-rate case is
  unproven until item 0.

## 5. Gaps that need more profiling

1. **GPU time** (item 0). Biggest unknown; decides CPU or GPU focus.
2. **Which model costs what for players.** The PROFM table (64 entries) filled with scenery, so players,
   weapons and hands are unmeasured. Raise the cap or sort-and-drop the cheapest entries each window.
3. **Per-draw CPU cost split**: how much of a model's 1.4 ms is vertex conversion/copy versus state setup
   versus RSX command-buffer writes. A micro-timer inside `ps3gl_submit` and the expanders gives it.
4. **`engine` bucket (2.5 ms)**: players, entities, hudgun, waypoints are not separated; PROF scopes exist for
   hudgun and entities, but the sum doesn't account for the bucket. Add scopes for player model draw and
   `renderentities`.
5. **Heavy-frame sampling**: PASS windows average 300 frames; the interesting frames are the 25 to 28 ms
   ones. Add a per-frame worst-case dump (top 3 frames per window with their pass breakdown).
6. **Same-scene A/B**: a repeatable walk (fixed spawn, fixed bot seed) would remove the "different game" noise
   that limited the r66 vs r67 comparison. A config key that records the same camera path (or plays a demo) is
   worth building before the next A/B.
7. **`loopgap` 1.1 ms and `fwait` 2.4 ms**: untracked loop time and wait; confirm what the loop gap holds
   (input, events, SDL, HUD swap).
8. **Texture count at boot**: about 1,590 tiny textures and live count near the 2,048 slot cap; not a speed
   problem, a stability risk. Separate item.

## 6. Suggested order of rounds

1. r68: measurements only plus the free settings (`gputime`, player/entity scopes, per-window worst-frame dump,
   PROFM cap raised). Config knobs for items 3, 5, 6, 7 so each can be A/B'd without a rebuild. Gain: about
   2 to 3 ms from items 3, 5, 6, 7 if they land together.
2. r69: bot stagger (item 4) and the dropped-iteration gating (item 9), based on r68's numbers.
3. r70: persistent world vertex buffer (item 1), behind a switch, with fallback counter.
4. r71 onward: static model cache (item 2) once its cost split (gap 3) says where the 1.4 ms goes.
5. Adaptive quality (item 8) in parallel as the guarantee, tuned from the same logs.

Each step uses the established protocol: gates, build, upload with checksum readback, config by FTP with
backup, one A/B on the same package and map, a note in `docs/` and lines in `docs/lessons.md`.
