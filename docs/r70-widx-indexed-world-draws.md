# r70: indexed world draws from one converted vertex set (`widx`)

Why: r69's `ACPS3-VTX` showed the world strips cost 0.26 microseconds per vertex and about 2.3 ms per frame
(10,000 expanded vertices a frame), because every index of every draw was expanded to a full 36-byte ring vertex.
r69's `vfast` (lookup table + prefetch) changed nothing at the frame level and was removed.

Important correction to the "persistent world buffer" idea: `verts` (rendercubes.cpp) is **rebuilt every frame** by
`render_world()` (`resetcubes()` empties it), so nothing about the world vertices can persist across frames.
What can be shared is the vertex set *within* a frame: the indices point into `verts`, which holds each vertex once.

What changed:
- `rendercubes.cpp`, `ps3_renderstrips_merged()`: brackets its draws in `ps3gl_idxset_begin(verts.length())` /
  `ps3gl_idxset_end()`.
- `ps3gl_draw.c`: begin converts the n bound world vertices once into the ring (same conversion as before,
  `expand_world_seq`). Each `glDrawElements` inside the bracket validates its indices against n, copies them as 16-bit
  into the ring (128-byte aligned carve) and draws with `rsxDrawIndexArray(..., GCM_INDEX_TYPE_16B, GCM_LOCATION_RSX)`
  with the vertex attributes bound at the set's carve (start 0, no offset into a bound array: the r30 hang class).
  A `sync` orders the stores before the draw (same as the halo and xash samples).
- Anything unusual (other layout, overbright changed, index outside the set, ring full, a display list compiling,
  more than 65,535 vertices) falls back to the old per-draw expansion, which stays bound and valid.

Switches (`/dev_hdd0/tmp/acps3-dbg.cfg`, copied into ps3gl each frame by ps3video.c): `widx=1` on (default **0**);
`wcheck=N` (default 600): for the first N set draws of up to 8,192 indices, the same draw is also expanded the old way
and compared vertex by vertex with the set; on a mismatch the draw takes the old path, the set is disabled and
`[ps3gl] WCHECK MISMATCH` is logged. `WCHECK done` is logged when the N are compared. This checks the data; it cannot
check what the RSX draws, so look at the picture too.

Log: `ACPS3-VTX` gained ` | widx=1 sets x/f unique Nv/f idx N/f draws N/f fb refused chk bad`:
unique vertices converted per frame against indices drawn per frame is the saving (the ratio), `fb` = draws that fell
back, `refused` = sets not built. Compare `wi` ms/frame, `expand`, `ring=KB` in `ACPS3-GPU` and the `sub` value against an r69/r68 run.

Revert: `widx=0` (no rebuild). Remove: delete the R70 blocks in ps3gl_draw.c (submit_impl indexed branch,
`ps3gl_submit_indexed`, the idxset block and its hook), the three lines in rendercubes.cpp, the keys in
ps3platform.cpp/.h and the copy in ps3video.c, the host test section 12b and the GCM index constants in
src/ps3gl/host/rsx/rsx.h.

Risk: new RSX behaviour (indexed draws). If the console freezes or the world looks wrong, set `widx=0` in the config.
