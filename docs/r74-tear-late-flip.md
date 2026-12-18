# r74: tearing flip for frames that missed their vblank (`tear`, default ON)

Why: with vsync a frame that finishes a little after a vblank waits for the next one, so the displayed interval jumps from
16.7 to 33 ms (the 30/60 lock). The r72 logs show intervals only at ~16.7 and >=28 ms, with 16 to 56% at the long step.
the owner prefers tearing to the input latency of a deeper queue (fbq=2), so late frames are flipped at once.

History (r49 note, `build-ps3-logs/w8p/r49/README.md`, and `docs/renderer-integration.md`): the old `vsync` / `blockflip` switches were
removed in r49 for one flip model. The snap then came from an unconditional `gcmSetWaitFlip` on every frame (the RSX waits on
the previous flip), not from vsync-off flips; that wait is gone. Nothing in the notes records a hang or artefact from
`GCM_FLIP_HSYNC` itself: the only warning is in `build-ps3-logs/w8s8/PERF.md` (an unverified statement that HSYNC "breaks the
flip-handler accounting"). r74 therefore has a guard for exactly that.

What it does (`ps3video.c`, `ps3video_present()`): with `tear=1`, if no flip is pending and more than `tearms` ms (default 17)
passed since the flip handler last fired, the frame has already missed a vblank and `gcmSetFlipMode(GCM_FLIP_HSYNC)` is set before
`gcmSetFlip`; every other flip is `GCM_FLIP_VSYNC`. The mode only changes when it differs from the last one. `tear=2` = every flip
HSYNC (measurement); `tear=0` = r72/r73 behaviour. The flip handler stores a timebase value.

Safety: if the queue is full and the flip handler is silent for 250 ms, the code forces VSYNC for the rest of the session,
resyncs the flip counters and logs `ACPS3-BOOT: TEAR SAFETY ...`. `ACPS3-PACE` shows `tear=N hs=.. vs=..` (flips by mode per
window) and the 16.7/33 ms interval shares; compare with the r72/r73 baseline (see frame-budget doc).

Risks: visible tearing on late frames; per-flip `gcmSetFlipMode` calls are untested on this console; mode applies when the flip
executes, so a flip issued while another is pending keeps whichever mode is current (HSYNC is only chosen when none is pending).
