# REVERTED in r70: this fast path was tried, measured no frame-level gain, and was removed (the ACPS3-VTX timers stay).

r69 result: 3,000 compared draws had 0 mismatches, but CPU submission stayed at 0.528 ms per 1,000 vertices (r68: 0.525) and both sessions ran 46.5 fps. The world vertices cost 0.26 microseconds each even with the lookup table and prefetch, so the cost is reading the large world vertex array (memory), not the colour arithmetic. Kept for the record below; none of this code is in r70.

# r69: cheaper vertex expansion (`vfast`)

Why: r68 fitted CPU draw submission at about 3.0 ms + 0.53 ms per 1,000 vertices on screen.

What changed (src/ps3gl/ps3gl_draw.c, `expand_impl()` and the `vtx_*` helpers):
- Overbright colour scaling: the old code converted each colour channel int to float and back through memory (load-hit-store stalls on the in-order PPE). The fast path uses a 256-byte table built by `ps3gl_scale_color()` itself, so every output byte is identical by construction.
- Indexed world draws prefetch the source vertex of index i+8 while vertex i is written.
- The general (model) loops use the same table for ubyte colours.

Switches (acps3-dbg.cfg, copied into ps3gl each frame by ps3video.c): `vfast=1` on (default 0), `vcheck=N` (default 3000): with `vfast=1` the first N draws of up to 8,192 vertices run both paths into scratch memory, compare the bytes, and send the reference output to the ring, so a mismatch cannot reach the screen. Log lines: `[ps3gl] VCHECK done: ... mismatches` and, on a mismatch, `VCHECK MISMATCH`.

Timers (always on, cost about two timebase reads per draw): `ACPS3-VTX` every 300 frames, next to `ACPS3-GPU`:
`wi/ws` = world layout indexed/sequential, `gi/gs` = general layout (models etc.) indexed/sequential, each with vertices per frame, draws per frame, ms per frame and **us per vertex**; then `expand`, `alloc` (vertex ring carve) and `submit` ms per frame.

How to read the A/B: same package, same map; `vfast=0` against `vfast=1`: compare us/v per class, `expand` ms/frame and the `sub` value in `ACPS3-GPU`.

Revert: set `vfast=0` (no rebuild). To remove: delete the `R69` blocks in ps3gl_draw.c, the `vfast`/`vcheck` keys in ps3platform.cpp/.h, and the copies in ps3video.c.

Host test: `tools/tests/glshim_test.c` section 12b compares both paths byte for byte (4 scales x 4 draw kinds x 2 layouts).
