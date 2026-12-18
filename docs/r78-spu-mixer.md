# r78: sound-effect mixing on an SPU

Package `ACPS30001-r78.pkg`, 1,806,832 bytes, sha256
`fe2bbec338e055fd438399a9b6d32af6a2ae5ca2fa3003ffef0eccf17b054aa5`
(console readback byte-identical).

## What moved

The per-sample work of the AL shim (resample, gain ramps, pan, mix, clip, S16
and float output) now runs on one SPU thread. The PPU still walks every playing
source once per 256-frame chunk (same gain, ramp, buffer advance, loop and stop
rules as `mixSource()`), but only writes small "segment" records
(`src/ps3audio/spumix_shared.h`). The SPU fetches each segment's PCM window,
mixes it with `spumix_kernel()`, and writes the chunk plus the ring's write
counter straight into the device ring. The PPU does not wait: it kicks the job
and collects it at the next pump. Music decoding (Vorbis) stays on the PPU
decode thread from W9-R50.

## Against the r44-r48 mistakes

| r44-r48 failure | r78 design |
|---|---|
| Tremor decode at ~100% realtime starved | the SPU only mixes; the self test and the log show job time |
| LS heap (malloc/sbrk) overflowed and froze the console | no heap: all LS buffers are static; `build-spu-mixer.sh` fails the build if malloc/sbrk/free link in or the image reaches 128 KB (it is 25 KB) |
| guards were reactive and late | every record is validated on the SPU before any DMA (`spumix_seg_check`); bad records are skipped and counted; any count makes the PPU stop the SPU |
| delivery/read-size bugs | 256-frame chunks on 256-aligned ring slots; DMA sizes/alignments fixed by construction; counter written with a fenced put after the samples |
| never exercised off-console | `tools/tests/spumix_test.sh` runs the same jobs and the same kernel on the host (mode 2) against the PPU mixer: 49 checks |
| a hang took the game down | every wait is bounded (start 100 ms, self test 100 ms, a job 20 ms from kick); on any failure the thread group is terminated, unfinished chunks are mixed on the PPU, and the PPU mixer is latched on |

## Config

`spumix=` in `/dev_hdd0/tmp/acps3-dbg.cfg`: 1 (default) SPU; 0 the old PPU
mixer; 2 the SPU's jobs rendered on the PPU (diagnosis).

## Log lines

- `ACPS3-SPUMIX init sysSpuInitialize(6,0)=…`
- `ACPS3-SPUMIX selftest chunks=2 segs=4 maxdiff=… counter=512 bad=0 ls_top=… -> SPU mixer on`
- `ACPS3-SPUMIX mode 1 (cfg spumix=1)`
- `ACPS3-SPUMIX FAIL reason=… -> PPU mixer` (only on a failure)
- `ACPS3-AUDIO n=600 mode=… pump mean …ms max …ms | jobs … segs … | ring min … | feeder silent +… short +… | spu … fails …` every 600 pumps
- boot line ends `… wcheck=%d spumix=%d`

## Host results

- `spumix_test.sh`: 49/49. Mode 2 equals mode 0 within 0.02% RMS in 6
  scenarios (moving positional mono with pitch changes, streamed stereo at
  24 kHz, short loops, one-shots with restart/rewind/stop, a 20-source crowd,
  a 3-frame loop at pitch 8 that falls back to the PPU mixer); at 44.1 kHz
  streaming the float-vs-fixed position makes buffer ends land a frame apart,
  so that case checks energy (equal within 0.01%) and identical buffer
  accounting.
- `audio_test.sh`: all pass.
- `audio_integration_test.sh`: one failure, "oggstream::update() decoded and
  requeued the next chunk". That test counts decodes on the main thread, and
  the W9-R50 decode thread decodes ahead, so this looks older than r78 (r78
  does not touch oggstream, and mode 0 mixing is unchanged); not proven.

## Hardware result (r78) and r79

- SPU path on hardware: self test maxdiff=1, mode 1 for the whole session,
  0 bad records, 0 fails, pump 0.02-0.08 ms mean (PPU mixer took 1.1-1.2 ms in
  the `audio` bucket). Feeder underruns (ring min 0, silent blocks) happen only
  in windows where frames ran over 32 ms (the 1536-frame mix-ahead), the same
  as with the PPU mixer.
- First-play freeze: R64 texture reloads of weapon skins after a map change
  (228-429 ms each), matching the flip=228..442 ms hitches. Fixed in r79 by
  keeping non-map model skins resident.
- Crash at 384 s: the log stops with no error. r79 adds ACPS3-MUSIC lines to
  find out whether it is tied to the music stream.
