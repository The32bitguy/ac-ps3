# Audio off the main thread: staged plan (not built)

Today (docs/audio-port.md 2.2, 2.5): `alcProcessContext()` at the end of `updateaudio()` renders the mixer on the main thread
(`ps3audio_pump`: 16 voices by default, resample 22050 to 48000, gain, pan, into a ring; cellAudio feeder thread only copies blocks).
Music: Ogg decode in `oggstream.cpp` on its own PPU decode thread since r50. Measured cost on the main thread: `audio` bucket 1.1-1.2 ms per frame.
The SPU music decode (r44-r47) was removed in r48: a 22,050 Hz track starved, and a 44,100 Hz track overflowed the SPE local store and froze the console
(`build-ps3-logs/w8p/r48/README.md`, patch archived).

Reference: halo-ps3-port mixes on an SPU job (`spu/spu_mixer.c` 444 lines, `src/ps3_spu.c` 1043 lines of host glue), driven by a mixer thread that
keeps the port ring 43 ms ahead; ADPCM decode and mix are the SPU job, gains are computed on the PPE; if a job takes over 100 ms the PPE mixes from then on.

Stage 1, mixer thread on the PPU (expected save 0.9-1.0 ms of the main thread, risk low-medium): move `ps3audio_pump` to a thread that runs ahead of the feeder;
the main thread only publishes a snapshot of voice state (position, gain, pitch, state) per frame into a double buffer. Needs care with start/stop ordering and buffer lifetime.
Stage 2, SPU mixer job (extra gain small unless the PPE is contended; risk medium-high): the thread of stage 1 hands 256-frame chunks to an SPU (voice table DMA in, mixed block out to the ring).
Music decode stays on the PPU decode thread; SPU Vorbis is what failed before. "All audio on SPU" is therefore effects mixing only.
Measure: ACPS3-PASS `audio`, feeder `silent_blocks`/`partial_blocks` (starvation), and a listening test for clicks.
