# r75: tear rule uses time since the previous present; ACPS3-FLIPLAG

r74 log: hs=2 of ~1800 flips. The rule required no flip pending, but a flip is queued every frame and completes at the next vblank, so pending is ~always 1 (WDT q-c in {1,2}); this is not evidence the handler is late (my earlier inference was wrong).
r75: late = more than `tearms` (17) ms since the previous present was queued -> that flip is HSYNC; others VSYNC. `tear=2` all HSYNC, `tear=0` off. Safety (250 ms silent handler -> VSYNC) kept.
New line every 300 frames: `ACPS3-FLIPLAG n mean max over17ms` = gcmSetFlip -> flip handler lag. ~16 ms or less = normal vsync; large over17 would mean the handler is late.
Vendor samples (halo-ps3-port/src/ps3_video.c, xash3d-platform-ps3/vid_ps3.c): 3 buffers, VSYNC, handler counter, CPU blocks (usleep 100) while queued - completed > FB_COUNT - 2, and gcmSetWaitFlip before each gcmSetFlip; no tearing or lock handling.
