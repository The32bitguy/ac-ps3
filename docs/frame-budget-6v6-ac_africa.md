# Frame budget on a 6v6 ac_africa: r72 widx=0, r72 widx=1, r71 widx=0

All times are ms per displayed frame from the `ACPS3-PASS` buckets, which partition the frame (each mark books the time since the previous
one; sample windows summed to within 0.2 ms of `frame=`). Windows are 300 frames; load windows (first two of the map, server slice above 5 ms)
are excluded. "p90" is the 90th percentile over windows per row, so it does not add up. "matched" columns use only windows with the reflection
pass under 1.5 ms and 14,000 to 22,000 vertices per window, so both widx settings are compared at similar load.

## Table

| Contributor | r72 widx=0 | r72 widx=1 | r71 widx=0 | r72 widx=0 matched | r72 widx=1 matched |
|---|---|---|---|---|---|
| Update (bots, physics, game logic) | 2.94 (p90 3.40) | 3.04 (p90 3.80) | 3.31 (p90 4.00) | 3.04 | 2.65 |
| Audio | 1.18 (p90 1.50) | 1.19 (p90 1.60) | 1.45 (p90 1.80) | 1.27 | 1.05 |
| Input | 0.29 (p90 0.30) | 0.27 (p90 0.30) | 0.30 (p90 0.30) | 0.28 | 0.25 |
| World: setup, sky, world, strips | 4.66 (p90 6.00) | 4.37 (p90 5.80) | 5.75 (p90 7.20) | 5.43 | 4.16 |
|   of which strips (where widx acts) | 2.45 (p90 3.10) | 1.96 (p90 2.50) | 3.01 (p90 3.80) | 2.87 | 1.92 |
| Scenery models | 2.53 (p90 4.20) | 3.91 (p90 4.90) | 3.45 (p90 4.60) | 2.53 | 4.17 |
| Players | 1.85 (p90 3.40) | 1.16 (p90 1.80) | 1.29 (p90 1.90) | 2.06 | 1.12 |
| Items | 0.27 (p90 0.40) | 0.24 (p90 0.30) | 0.28 (p90 0.50) | 0.27 | 0.23 |
| Hud gun | 0.17 (p90 0.40) | 0.38 (p90 0.90) | 0.03 (p90 0.00) | 0.21 | 0.24 |
| Water reflection pass | 0.23 (p90 0.70) | 0.82 (p90 2.30) | 4.74 (p90 9.80) | 0.29 | 0.17 |
| Particles, water | 0.27 (p90 0.40) | 0.28 (p90 0.40) | 0.34 (p90 0.50) | 0.28 | 0.28 |
| HUD, menu | 0.98 (p90 1.40) | 0.88 (p90 1.30) | 1.09 (p90 1.40) | 0.85 | 0.96 |
| Flip, present, small | 0.10 (p90 0.10) | 0.13 (p90 0.20) | 0.04 (p90 0.10) | 0.16 | 0.24 |
| Loop gap | 0.96 (p90 1.00) | 0.98 (p90 1.10) | 1.06 (p90 1.20) | 0.95 | 0.89 |
| **CPU busy (rows summed, no fwait)** | **16.42** | **17.65** | **23.13** | **17.62** | **16.43** |
| Idle waiting for a display buffer | 2.91 | 2.73 | 3.33 | 3.04 | 1.52 |
| **Frame time** | **19.48** | **20.47** | **26.60** | **20.82** | **18.02** |
| Gap: busy minus 16.67 | -0.25 | +0.98 | +6.46 | +0.95 | -0.25 |
| vertices per 300-frame window | 14695 | 17859 | 24177 | 16778 | 16284 |
| draws per frame | 670 | 858 | 1093 | 752 | 728 |
| submit `sub` ms | 11.04 | 12.09 | 17.04 | 12.03 | 11.40 |
| windows used | 45 | 35 | 111 | 26 | 16 |

Running sums are the rows added top to bottom (not shown as columns here; the "CPU busy" row is the total). Idle is not work.

## Seconds at each frame rate (from `ACPS3-WD`)

| run | seconds | mean fps | at 59+ | at 30 or less |
|---|---|---|---|---|
| r72 widx=0 | 233 | 53.3 | 55% | 0% |
| r72 widx=1 | 185 | 50.9 | 50% | 4% |
| r71 widx=0 | 566 | 41.9 | 29% | 46% |

## What this says about widx

- Overall the widx=0 run looks better (53.3 fps against 50.9) because its game was lighter: 14,700 against 17,900 vertices and 670 against 858 draws per frame. That comparison is not fair.
- At matched load (26 widx=0 windows, 16 widx=1 windows): strips 2.87 against 1.92 ms, CPU busy 17.77 against 16.50 ms, `sub` 12.03 against 11.40 ms.
  A line fitted over all windows gives strips 3.37 against 2.09 ms at 20,000 vertices. That is a saving of about 1 ms in the strips bucket, in two independent estimates.
- Confidence: moderate. Same map and the same settings but different games, small samples, and window to window noise of about 1 ms. The direction (less strips cost) agrees in both estimates;
  the size is about 1 ms, not 3.
- No mismatch, no hang, no fallback with widx=1.
- The remaining gap to 60 fps (CPU busy at 16.5 to 17.8 ms against 16.67) is not mainly the world strips any more: scenery models, update and the loop gap are each as large.

## Measured and not measured

Measured: all PASS buckets, GPU lag and `sub`, vertices, draws, fps seconds. Row attribution is by mark position. The hud gun row in r71 is unreliable (reads 0.03 ms
against 0.3 to 0.4 ms in the model timer). Free memory is not logged. Which row holds bots and raytable is inferred.

## Added after r75 (tear experiment, later reverted): r75 widx=0, 17 windows, ac_africa

Heavier game than the r72 runs (21,246 vertices per window, 1,122 draws per frame, reflection 1.69 ms) so not comparable to the r72 columns without the matched-load caveat.
Frame 20.08 ms, idle waiting for a display buffer 1.49, so CPU busy about 18.6 ms. Rows: update 2.56, audio 1.08, input 0.10, setup+sky+world 2.77, strips 3.06,
models 3.26, clients (players) 1.74, ents 0.26, particles 0.31, hud+menu 0.73, loop gap 0.78, reflection 1.69. Sub-timers (`ACPS3-PROF`): bots 2.42 (bot_ai 1.47, bot_move 0.76),
phys_step 0.89, part 1.00, raytable 0.77, model_render 4.47 (scenery plus players), model_shadow 0.42, endbatches 4.91. GPU lag 2.2 ms, sub 13.9 ms.
Source revert: r76 is the r72 source tree (ELF identical to r72 except the build date string).
