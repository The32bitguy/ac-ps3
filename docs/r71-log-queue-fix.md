# r71: boot-log queue fix + dropped-line counter

Found while chasing r70: both r70 runs (widx=1 and widx=0) logged nothing after "first frame presented", yet the game ran
~15 minutes and quit cleanly. High-rate lines (ACPS3-WD/WDT/PASS/GPU/VTX, texture census) go through a 128-slot queue
drained by a writer thread (ps3platform.cpp). `acps3_logq_push` did the fetch-and-add first and dropped the line if the
queue was full, leaving a claimed slot that was never marked ready. The writer stops at the first not-ready slot, so one
overflow wedged all later lines. Urgent lines (ACPS3-BOOT, quit) bypass the queue, which is why only those appeared.

Fix: claim a slot with compare-and-swap only when there is room; otherwise drop the line and count it.
`ACPS3-WDT ... ld=N` (once a second, from the watchdog thread) now shows lines dropped so far.

Not done: free system memory in the heartbeat (no verified API in the installed headers). The existing 1 s WDT line already
carries frame, render stage, FIFO put/get, flip queued/completed and FIFO use; with the queue fixed it survives into the log
until the freeze. r71 = r70 code with `widx` off by default; the console config has widx=0.
This does not fix the long-game freeze, it makes it visible.
