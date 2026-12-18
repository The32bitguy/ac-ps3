# r73: fbq (two flips in flight) and ACPS3-PACE timers

Already in the code since r49 (ps3video.c): three colour buffers, `gcmSetFlipHandler` incrementing `s_flip_completed`,
`s_flip_queued++` after each `gcmSetFlip`, and `frame_begin` returning 0 (drop) while `queued - completed > FB_COUNT - 2`
(= one flip in flight with three buffers). That is exactly the SKILL.md section 3 recipe; it did not remove the lock.

Measured in the r72 logs (`ACPS3-WD pace [..]` buckets, ac_africa): present-to-present intervals fall in two groups only,
~16.7 ms and >=28 ms (~33 ms), almost nothing between: widx=1 76% / 1% / 23% (12-20 / 20-28 / >=28 ms), widx=0 83% / 1% / 16%,
r71 43% / 1% / 56%. Dropped frames (`sk`) are about one per presented frame, i.e. the flip queue is full on nearly every frame_begin;
`fwait` (CPU idle waiting for a flip slot) averages 2.7 to 3.3 ms per frame. Mean frame = 0.77*16.7 + 0.23*33.3 = 20.4 ms matches
CPU busy 17.7 + idle 2.7. If the queue never blocked, frames of 17.7 ms busy would give only ~6% 33 ms intervals; 23% were seen.

r73 adds `fbq=2` (default 1 = unchanged): four colour buffers, same documented rule, so up to two flips pending
(displayed 1 + pending 2 + render target 1 = 4). Cost: +3.5 MB RSX memory (1280x720x4 at pitch 5120), one more frame of input latency.
`ACPS3-PACE n=300` every 300 presented frames: interval shares (<12, 12-20, 20-28, 28-45, >=45 ms), mean interval, frame_begin
attempts with 0/1/2/3+ flips pending, and drop count. Boot line ends `fbq=N`; `ACPS3-BOOT: colour buffers N (fbq=.., flips allowed in flight ..)`.
Not done: vsync off / flipping late frames at once (the owner removed that option in r49).
