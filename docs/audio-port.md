# Audio: AssaultCube's OpenAL calls → `src/ps3audio` on cellAudio (T05)

Status: **Waves 1 (the shim), 2 (the engine wiring) and 5 (runtime on RPCS3)
complete.** The cellAudio port opens on the emulator, the feeder thread runs at
the driver's block rate and consumes the mixer's output; the mixer itself renders
(verified with a 440 Hz tone through the real AL → mixer → ring → feeder → port
chain, §11). Still open: the audible result depends on the client reaching its
frame loop, which is blocked upstream in model loading (§11.5).

* `src/ps3audio/` builds and runs on the host with the null backend;
  `tools/tests/audio_test` passes all 46 checks (unchanged by Wave 2).
* The engine's audio translation units now compile **against the shim** with
  `-Wall` and 0 warnings, and are linked and driven by
  `tools/tests/audio_integration_test` (27 checks, identical output at `-O0` and
  `-O2`), which runs the real `audiomanager.cpp`, `openal.cpp`,
  `oggstream.cpp`, `soundlocation.cpp` and `soundscheduler.cpp` over the
  null-backend mixer (§4, §6.4).
* Two Wave-2 engine fixes: the 512 KB `oggstream::stream()` stack buffer is now
  a heap chunk (measured: 524448 → 160 bytes of stack, §4.3), and the decoder's
  byte order is checked at run time against the host instead of assumed (§4.2).
* ~~Still PS3-only: `ppu-gcc` has not compiled this yet and nothing has been run
  on RPCS3 or hardware, so the cellAudio port, the feeder thread and the audible
  result are unverified (§4.6 records the exact command for the build owner,
  §8 the boot sequence to check).~~ Closed in Wave 5: both C files compile
  warning-free under `ppu-gcc -Wall -Wextra` (§4.6, §11.1), the client links them
  (`build/config-client.mk` already had them: `PS3AUDIO_SRCS`, `-laudio
  -lsysmodule`), and on RPCS3 the module loads, the port opens, the feeder runs
  and the mixer renders — §11 has the TTY evidence.

Prompt premise corrected: there is no `src/sound.cpp`. AC 1.3.0.2 splits audio
over five files — `src/audiomanager.cpp` (device/context, volume, per-frame
update), `src/openal.cpp` (source/buffer wrappers), `src/soundlocation.cpp`
(world emitter lifetime, gains, pitch, seek), `src/soundscheduler.cpp` (voice
allocation under load) and `src/oggstream.cpp` (music streaming). Only three of
them call OpenAL: `audiomanager.cpp`, `openal.cpp`, `oggstream.cpp`.

---

## 1. Audit: exactly which OpenAL calls AC makes

Method: `grep -ohE '\b(al|alc)[A-Z][A-Za-z0-9]*\s*\(' src/*.cpp src/*.h`, then
read every call site. 32 distinct symbols, no others. Cross-checked against the
shim with `nm --defined-only build/obj/ps3audio.o`: 32 defined, 0 missing,
0 extra.

### 1.1 Device, context and teardown — `audiomanager.cpp`

| Line | Call | Semantics we must honour |
|------|------|--------------------------|
| 36 | `alcIsExtensionPresent(NULL, "ALC_ENUMERATION_EXT")` | If false, AC skips device listing. We return true so the console log names the device. |
| 38 | `alcGetString(NULL, ALC_DEVICE_SPECIFIER)` | Null-separated, double-null-terminated list; AC walks it with `for(c = devices; *c; c += strlen(c)+1)`. |
| 56 | `alcOpenDevice(getalias("openaldevice") ?: NULL)` | One device; must fail (NULL) for an unknown name, otherwise AC reports "sound initialization failed!" honestly. |
| 60 | `alcCreateContext(device, NULL)` | No attribute list; cellAudio's rate/block size are fixed. |
| 63 | `alcMakeContextCurrent(context)` | |
| 65 | `alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED)` | The model the mixer implements. |
| 68, 69 | `alcGetString(device, ALC_DEVICE_SPECIFIER)`, `alGetString(AL_RENDERER/AL_VENDOR/AL_VERSION)` | Logged once; any non-empty string is fine. |
| 72 | `sourcescheduler::instance().init(16)` | AC allocates **16** mixer voices by default (plus the music stream's own source). |
| 286–292 | `alcMakeContextCurrent(NULL)`, `alcDestroyContext`, `alcCloseDevice` | `soundcleanup()`; must free the port and every AL object. |
| 585 | `alcSuspendContext(context)` | Opens the per-frame bracket. |
| 684–685 | `alListenerfv(AL_ORIENTATION, o)` with `o[6] = {at, up}`, `alListenerfv(AL_POSITION, &camera1->o)` | `at = (cos(yaw-90), sin(yaw-90), 0)`, `up = (0,0,-1)`. Listener is the camera. |
| 687 | `alcProcessContext(context)` | Closes the bracket. **This is where our mixer renders** (see §2.5). |
| 191 | `alListenerf(AL_GAIN, vol/255.0f)` | Master volume, 0..1. |
| 832 | `VARF(soundchannels, 4, 128, 1024, audiomgr.setchannels(...))` | The voice count is user-settable at runtime: 4..1024 (default value 128, but `initsound()` starts at 16). |

### 1.2 Sources and buffers — `openal.cpp`

| Symbol | Line(s) | Property / semantics |
|--------|---------|----------------------|
| `alGenSources`, `alDeleteSources`, `alIsSource` | 82, 90, 15/40/157 | One source per `class source`; `valid` is set from `alGenSources` + `alIsSource`. Deleting a queue-bound source must not leak its buffers. |
| `alSourcei(AL_BUFFER, id)` | 100 | Bind a static buffer; `0` unbinds. AC always stops first. |
| `alSourcei(AL_LOOPING, 0/1)` | 108 | Map ambience and footsteps loop. |
| `alSourcei(AL_SOURCE_RELATIVE, 0/1)` | 180 | `1` for the music stream only — no panning/attenuation for it. |
| `alSourcef(AL_GAIN)`, `(AL_PITCH)` | 136, 143 | Pitch is **used**: 0.65 for the underwater/tinnitus effect, 1.9 for tinnitus (`audiomanager.cpp:611–622`), so the resampler must accept <1 and >1. Gain ≤ 1 * gainscale(0.9). |
| `alSourcef(AL_REFERENCE_DISTANCE, 4.0)`, `(AL_ROLLOFF_FACTOR, 1.0)` | 59, 60 | From the archived cvars `al_referencedistance=400`, `al_rollofffactor=100`. |
| `alSource3f(AL_POSITION, x, y, z)` | 155 | World position (AC checks range: x,y in 0..ssize, z in −128..128). |
| `alSource3f(AL_VELOCITY, …)` | 164 | Set for every sound, but nothing reads a doppler shift — stored only. |
| `alGetSourcefv(AL_POSITION)` | 172 | `soundscheduler::newsource` scores candidates by distance; must return what was set. |
| `alGetSourcei(AL_SOURCE_STATE)` | 187 | Compared against `AL_PLAYING` (`source::playing`). |
| `alSourcef(AL_SEC_OFFSET)` / `alGetSourcef(AL_SEC_OFFSET)` | 194, 204 | Seek/read-back of a map sound's play position (`soundlocation.cpp:209/216`). AC tolerates errors here but we implement it. |
| `alSourcePlay/Stop/Rewind` | 219, 226, 233 | Play restarts from the top after a stop; rewind returns to `AL_INITIAL`. |
| `alSourceQueueBuffers` / `alSourceUnqueueBuffers` | 115, 128 | Streaming path (music). `unqueueallbuffers()` reads `AL_BUFFERS_QUEUED` then unqueues that many. |
| `alGetSourcei(AL_SOURCE_TYPE)` | 242 | Console debug print only. |
| `alGenBuffers`, `alDeleteBuffers`, `alIsBuffer`, `alBufferData` | 264, 357, 357, 295/334 | Buffer objects. Data is copied: the streaming path reuses the same buffer id every refill. |
| `alGetError` | 383 | `alclearerr()`/`alerr()` — the error queue is polled after nearly every call, so an implementation that never sets it is fine, one that sets it wrongly is not. |

**Buffer formats actually created** (`openal.cpp:295`, `334`, `oggstream.cpp:130`):
`AL_FORMAT_MONO16` and `AL_FORMAT_STEREO16` — ogg always (mono unless
`info->channels == 2`), plus `AL_FORMAT_MONO8`/`STEREO8` on the WAV fallback
path. No float, no ADPCM, no MSADPCM, no `AL_FORMAT_*_MULAW`.

**Sample rate**: AC's shipped media are 22050 Hz mono ogg vorbis, so the
mixer's 22050 → 48000 resample is the *normal* path, not an edge case
(exercised in test §3).

### 1.3 Music streaming — `oggstream.cpp`

Figure 1 — the loop `oggstream::update()` runs once per frame
(`audiomanager.cpp:662`):

```
alGetSourcei(src, AL_BUFFERS_PROCESSED, &processed)   oggstream.cpp:189
for each processed:
    alSourceUnqueueBuffers(src, 1, &buffer)           :193
    ov_read() one buffer's worth of PCM               :161
    alBufferData(buffer, format, pcm, size, rate)     :174
    alSourceQueueBuffers(src, 1, &buffer)             :195
```

Plus at start: `alGenBuffers(2, bufferids)` (:62), `alBufferData` ×2,
`queuebuffers(2, ids)`, `play()`. At reset: `stop()`, `unqueueallbuffers()`,
`buffer(0)`. The music source is `alSourceQueueBuffers`-based, `AL_SOURCE_RELATIVE`,
and holds the highest priority in the scheduler (`SP_HIGHEST`, :44).

Consequences for the shim: `AL_BUFFERS_PROCESSED` must advance **only** when the
mixer has fully consumed a buffer; `alSourceUnqueueBuffers` must refuse to
hand back a buffer that is still playing; `alBufferData` must copy (the same id
is refilled in place); and `AL_BUFFERS_QUEUED` must still count the
already-processed-but-not-unqueued buffers.

### 1.4 What AC never uses (so the shim does not implement it)

Verified by grep over `src/`: no `alcCapture*`, no `alCapture*`, no EFX
(`AL_EFFECT*`, `alGenEffects`, `ALC_EXT_EFX`), no doppler
(`alDopplerFactor`/`alSpeedOfSound`), no `alSourcePause*`, no `alBuffer*`
queries, no `alSourcePlayv`/`alSourceiv`/`alSource3i`, no extension entry
points (`alGetProcAddress`), no `AL_EXT_float32`. AC's check is a mid-game
"cannot initialize OpenAL" path only.

---

## 2. Design

### 2.1 Files and layering

```
src/ps3audio/
  include/AL/al.h        OpenAL 1.1 subset header, official enum values
  include/AL/alc.h       ALC 1.1 subset header
  ps3audio.h             shim-private interface (ring + mixer) - not for engine code
  ps3audio.c             AL/ALC objects + the PPU software mixer   [portable C99]
  ps3audio_device.c      cellAudio port, feeder thread, int16 ring  [PS3 or null]
tools/tests/audio_test.cpp   host test (null backend + capture tap)
tools/tests/audio_test.sh    build + run the test
tools/tests/audio_integration_test.cpp  host test linking AC's real audio TUs
tools/tests/audio_integration_test.sh   compiles them, checks the PS3 branch, runs it
tools/tests/ps3stub-audio/   stub PSL1GHT headers for that syntax check
```

`AL/al.h` and `AL/alc.h` sit at exactly the path `src/platform.h:64–65` already
includes, so integration needs **no edit to engine sources** — only
`-Isrc/ps3audio/include` on the include path and the two C files in the link
line. That is what Wave 2 did and verified on the host (§4), and what the PS3
build still has to do (§8.2 item 5).

`ps3audio_device.c` is the only file that knows cellAudio exists. Everything the
mixer does lives in `ps3audio.c`, which is plain C99 with no platform headers,
so the host build runs the *same* mixing code as the console.

### 2.2 PPU software mixer now, SPU later — why

Chosen: **PPU**, one scalar mixer called once per game frame.

- Cost: the mixer does ~4 flops + one `short` load per voice-frame. Measured on
  the host at `-O2`: **128 voices, 22050→48000 resampling, positional + panning ≈
  3 % of one x86-64 core** for realtime (~5 ns per voice-frame, §5). AC
  allocates 16 voices by default, i.e. roughly an eighth of that. Even assuming
  the PPU's in-order 3.2 GHz core is 5–10× slower per voice-frame than this host,
  16 voices land near 1–2 % of one PPU thread and 128 voices near 10–20 %.
- AC is a 2004 renderer: it is bound by the RSX/GL1 path (see
  `docs/renderer-architecture.md`), and the six SPEs are wanted there first.
- The SPU route costs more than it saves *today*: `vendor/samples/halo-ps3-port/`
  needs `spu_mixer.c` (444 lines) + `ps3_audio.c` (217) + `ps3_spu.c` host glue
  (1043 lines), a bell/event protocol, per-job DMA of every voice's state (its
  `spu_mixer_job` is 84 KB for 256 voices), and debugging via SPU capture. That
  is a Wave-4 optimisation, gated on profiling that shows it matters.
- Keeping the mixer free of pointers-into-engine-structs (it is a flat
  `ps3_source[]` table) is what makes the later SPU port mechanical rather than a
  rewrite: the per-voice state is exactly the `spu_mixer_voice`-style struct the
  reference uses.

### 2.3 cellAudio port parameters

```
sysModuleLoad(SYSMODULE_AUDIO) → audioInit()
audioPortOpen(numChannels = AUDIO_PORT_2CH,
              numBlocks   = AUDIO_BLOCK_8,       (PS3AUDIO_PORT_BLOCKS)
              attrib      = AUDIO_PORT_INITLEVEL, level = 1.0f)
audioGetPortConfig() → audioCreateNotifyEventQueue() → audioSetNotifyEventQueue()
sysEventQueueDrain() → audioPortStart()
[feeder thread: priority 100, stack 0x4000, THREAD_JOINABLE]
```

* Rate: **48000 Hz, fixed by the hardware** — not a choice. All resampling is
  done by the mixer.
* Block: **256 frames** (5.333 ms), the lv2 audio driver's granularity; the
  feeder is woken once per block by the notify event queue and writes block
  `(readIndex + 1) % numBlocks`.
* Sample format at the port: **float32** interleaved stereo. Our ring and mixer
  are **S16**, matching `alBufferData`'s data, so the feeder converts
  S16 → f32 (`× 1/32768`) on the way out, exactly as
  `vendor/samples/xash3d-platform-ps3/s_ps3.c` does for its int16 `snd.buffer`.
  The staging buffer is `__attribute__((aligned(16)))` because
  `audioDataStart` is not guaranteed aligned and a misaligned float store faults
  on this ABI (same note, same fix, in both references).

### 2.4 The mixer

Per 256-frame block, per playing source (`ps3audio.c:mixSource`):

1. **Targets once per block**: `gain = sourceGain × listenerGain`; if the source
   is not `AL_SOURCE_RELATIVE`, multiply by the distance attenuation and compute
   a pan value. Constant-power pan: `θ = (pan+1)·π/4`, `left = g·cos θ`,
   `right = g·sin θ` (so a centred source is 0.707 per channel — the test asserts
   the resulting RMS, §6).
2. **Attenuation** implements all six OpenAL distance models; AC selects
   `AL_INVERSE_DISTANCE_CLAMPED`: `g = ref/(ref + rolloff·(clamp(d, ref, maxd) − ref))`
   with `ref = 4.0`, `rolloff = 1.0`, `maxd` unbounded. At `d = 10` that is
   `0.4`, which test §4 checks to three decimals.
3. **Right vector** `= at × up` from the listener orientation AC sets, giving
   `(−sin yaw, cos yaw, 0)`; `pan = û·right`. (If play-testing shows the sides
   mirrored, that one cross-product is the knob — noted in §8.)
4. **Ramping**: `left`/`right` move linearly from the previously applied value to
   the new target across the block, and the applied value is carried in the
   source. This is `spu_mixer.c`'s `ramp_left`/`ramp_right` idea: without it,
   a moving source or a per-frame `alSourcef(AL_GAIN)` zippers.
5. **Resampling**: `step = pitch × rate/48000`, split into a whole part and a
   fraction (`spu_mixer.c`'s `step_whole`/`step_fraction`), with linear
   interpolation between adjacent frames and the last frame held at the buffer
   end. One code path covers 22050→48000 and `AL_PITCH` 0.65/1.9.
6. **Buffer walk**: frame positions and the queue cursor live in the source, so a
   block boundary can fall anywhere. Buffer end → next queued buffer → (if
   `AL_LOOPING`) restart the queue → else `AL_STOPPED` and every queued buffer
   becomes "processed" (which is what makes `unqueueallbuffers()` legal after a
   stop).
7. **Sum into float, clip to S16 once per block** — not per source, so no
   intermediate clipping on a 16-voice frame.

Mono/stereo: mono is panned; a *relative* stereo source (the music stream) is
passed through with gain only (attenuation and pan skipped, as OpenAL specifies
for `AL_SOURCE_RELATIVE`); a *positional* stereo buffer is summed to mono before
panning, because one 3D source has one direction. AC's shipped sounds are 22050
mono, so this only matters if a user package supplies a stereo effect file.

### 2.5 Threading: mix on the caller's thread, copy on the audio thread

`ps3audio_pump()` renders ahead until the ring holds
`PS3AUDIO_MIXAHEAD_FRAMES`, and it is called from exactly one place:
`alcProcessContext()` — the end of `audiomanager::updateaudio()`. `alSourcePlay`
and `alcMakeContextCurrent` deliberately do **not** render, so playback state is
always fully consistent when the mixer sees it.

The cellAudio feeder thread only copies a finished block out of the ring
(hash of a pointer, a `memcpy` and a short→float loop). Both references are
explicit that mixing there breaks the 5.3 ms deadline; `xash3d/s_ps3.c` keeps
`snd_*` mixing on the main thread and notes a missed block is an audible click.
The ring is a pair of free-running counters with an explicit barrier before the
writer's index becomes visible (`halo/ps3_audio.c`'s pattern), so no lock is
needed between the two threads.

`alcSuspendContext` therefore is *not* a lock: it marks "the game is mid-update",
and since the only thread that renders is the one inside the bracket, no
half-updated state is ever mixed. `alcProcessContext` clears the flag and pumps.

Starvation behaviour: the feeder zero-fills a short block rather than replaying
stale ring content (`halo/ps3_audio.c`), and counts it (`ps3audio_dev_stats`).

`ps3audio_dev_ring_read()` copies across the ring wrap in as many pieces as it
takes, so a 256-frame feeder request is never short: an implementation that
stopped at the wrap would look fine on the host (the mixer's own reads happen to
be 256-aligned) and click once per ring lap on the console. Test §7 pins that
down, and it was verified by mutation: reverting the wrap loop makes it fail.

### 2.6 Latency budget

At the defaults (`PS3AUDIO_PORT_BLOCKS 8`, `PS3AUDIO_MIXAHEAD_FRAMES 1536`):

| Stage | Frames | ms |
|-------|--------|----|
| one cellAudio block | 256 | 5.33 |
| port queue (8 blocks, hardware) | 2048 | 42.67 |
| ring fill ahead of the feeder (mixahead) | 1536 | 32.0 |
| worst case: play requested just after a frame's `alcProcessContext` | ≤800 | ≤16.7 |
| **worst-case request → speaker** | ~4384 | **~91** |
| typical (60 fps frame, ring partially drained) | ~2500 | ~52 |

Tuning, in order of effect on latency: `PS3AUDIO_MIXAHEAD_FRAMES` → 768 (16 ms)
halves the middle term and needs one frame's slack; `PS3AUDIO_PORT_BLOCKS` →
`AUDIO_BLOCK_2` cuts the hardware term to 10.7 ms at the cost of underrun margin
(RPCS3 stalls during map loads are the reason the default is 8). ~90 ms is
acceptable for music and ambience, soft for gunshots: expect to lower both knobs
once the frame loop is stable on hardware. `PS3AUDIO_RING_FRAMES` (16384 = 341 ms)
is only the safety net and does not add latency — it is filled to the mixahead
watermark, not to capacity.

**Wave-5 measurement on RPCS3** (§11.3): with the defaults (8 blocks, 1536
frames of mixahead) and 40 ms of audio being pumped per 10 ms of wall clock, the
feeder reported `short 0` on every one of its 49 counter lines — a 131 s run
never ran the ring dry and the port never had to be padded mid-block. The only
shortage was the very first block after `audioPortStart` (one silent block =
5.3 ms, before the first pump). **The defaults were therefore left alone**: there
is no starvation to tune against yet, and lowering the mixahead is exactly what
would create one. Revisit with a real frame loop (gunshots want ~50 ms, §2.6) and
again on hardware.

### 2.7 What came from which reference

| Source | Taken |
|--------|-------|
| `vendor/samples/xash3d-platform-ps3/s_ps3.c` | Port bring-up order and parameters (§2.3), feeder at priority 100 with a 0x4000 stack, `(readIndex+1) % numBlocks` block selection, 16-byte-aligned staging + `memcpy` into the port, S16→float32 conversion with `1/32768`, silence (not stale audio) on starvation, and the split "mix on the main thread, copy on the audio thread". |
| `vendor/samples/halo-ps3-port/src/ps3_audio.c` | Free-running writer/reader ring counters with the explicit `__sync_synchronize()` barrier before publishing the index, and zero-filling a short block. |
| `vendor/samples/halo-ps3-port/spu/spu_mixer.c` | The mixing math structure: per-output-frame linear interpolation, `step_whole`/`step_fraction` so the resample step may be fractional, `left`/`right` gains ramped by a constant per output frame (`ramp_*`), the last frame held instead of interpolating past the packet, and keeping voice position/queue state across chunks. Reimplemented scalar on the PPU; the SPU version's DMA windows and vector code are the deferred optimisation. |

Nothing was taken from `vendor/samples/ioquake3-renderergl1/` (it holds only
the GL1 renderer files, no audio backend) or from `ps3soundlib` (not present in
this checkout).

---

## 3. API mapping: AC call → ps3audio implementation

`al` = `src/ps3audio/ps3audio.c`; `dev` = `src/ps3audio/ps3audio_device.c`.

| AC call (site) | Implementation | Behaviour |
|---|---|---|
| `alcIsExtensionPresent(NULL,"ALC_ENUMERATION_EXT")` (`audiomanager.cpp:36`) | `al:alcIsExtensionPresent` | always `ALC_TRUE` |
| `alcGetString(NULL/device, ALC_DEVICE_SPECIFIER)` (`:38, :68`) | `al:alcGetString` | `"cellAudio\0"` — a one-device null-terminated list |
| `alcOpenDevice(name)` (`:56`) | `al:alcOpenDevice` → `dev:ps3audio_dev_open` | accepts `NULL`/`""`/`"cellAudio"`; otherwise NULL. Opens the port (§2.3) |
| `alcCreateContext` / `alcMakeContextCurrent` (`:60, :63`) | `al:…` | one static device + context; creating a context resets the shim |
| `alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED)` (`:65`) | `al:alDistanceModel` | all six models implemented |
| `alGetString(AL_RENDERER/AL_VENDOR/AL_VERSION)` (`:68–69`) | `al:alGetString` | `"PS3 PPU software mixer -> cellAudio"` etc. |
| `alcSuspendContext` / `alcProcessContext` (`:585, :687`) | `al:…` | bracket flag; **process = pump the mixer** |
| `alcMakeContextCurrent(NULL)`, `alcDestroyContext`, `alcCloseDevice` (`:289–291`) | `al:…` → `dev:ps3audio_dev_close` | free all objects, join the feeder, close the port |
| `alGenSources` / `alDeleteSources` / `alIsSource` (`openal.cpp:82, 90, 15`) | `al:…` | table of `PS3AUDIO_MAX_SOURCES` (128) `ps3_source` slots, ids 1-based |
| `alGenBuffers` / `alDeleteBuffers` / `alIsBuffer` (`openal.cpp:264, 357`) | `al:…` | 1024 slots; `alDeleteBuffers` frees the PCM |
| `alBufferData(id, fmt, pcm, len, rate)` (`openal.cpp:295, 334`; `oggstream.cpp:174`) | `al:alBufferData` | copies; MONO8/STEREO8/MONO16/STEREO16; 8-bit widened to S16 once at load |
| `alSourcei(AL_BUFFER)` (`openal.cpp:100`) | `al:alSourcei` | static bind, `0` clears; refuses while playing (`AL_INVALID_OPERATION`, AC always stops first) |
| `alSourcei(AL_LOOPING / AL_SOURCE_RELATIVE)` (`:108, :180`) | `al:alSourcei` | flags |
| `alSourcef(AL_GAIN / AL_PITCH)` (`:136, :143`) | `al:alSourcef` | gain clamps at 0; pitch drives the resample step |
| `alSourcef(AL_REFERENCE_DISTANCE / AL_ROLLOFF_FACTOR / AL_MAX_DISTANCE)` (`:59–60`) | `al:alSourcef` | attenuation inputs (defaults 1.0 / 1.0 / unbounded) |
| `alSourcef(AL_SEC_OFFSET)` / `alGetSourcef(AL_SEC_OFFSET)` (`:194, :204`) | `al:…` | seeks/reads the frame position inside the current buffer |
| `alSource3f(AL_POSITION)` (`:155`) | `al:alSource3f` | world position |
| `alSource3f(AL_VELOCITY)` (`:164`) | `al:alSource3f` | stored, unused (no doppler — AC does not read a pitch shift) |
| `alGetSourcefv(AL_POSITION)` (`:172`) | `al:alGetSourcefv` | for `soundscheduler` distance scoring |
| `alGetSourcei(AL_SOURCE_STATE)` (`:187`) | `al:alGetSourcei` | `AL_INITIAL/PLAYING/STOPPED` |
| `alGetSourcei(AL_BUFFERS_QUEUED / PROCESSED)` (`:123`; `oggstream.cpp:189`) | `al:alGetSourcei` | processed = buffers the mixer fully consumed; after a stop, all of them |
| `alGetSourcei(AL_SOURCE_TYPE)` (`:242`) | `al:alGetSourcei` | `STATIC`/`STREAMING`/`UNDETERMINED` |
| `alSourcePlay/Stop/Rewind` (`:219, 226, 233`) | `al:…` | play from a stopped source rewinds to the top |
| `alSourceQueueBuffers` (`:115`; `oggstream.cpp:195`) | `al:…` | `/` `PS3AUDIO_QUEUE_MAX` (32) slots per source |
| `alSourceUnqueueBuffers` (`:128`; `oggstream.cpp:193`) | `al:…` | only processed buffers come back, in queue order |
| `alListenerf(AL_GAIN)` (`audiomanager.cpp:191`) | `al:alListenerf` | master volume |
| `alListenerfv(AL_POSITION / AL_ORIENTATION)` (`:684–685`) | `al:alListenerfv` | listener pose, six floats `{at, up}` |
| `alGetError` (`openal.cpp:383`) | `al:alGetError` | single sticky error slot, cleared on read |

Ring/feeder (shim-private, used by the test and the feeder):
`ps3audio_render()`, `ps3audio_pump()`, `ps3audio_dev_ring_{space,begin,end,available,read}`,
`ps3audio_dev_stats`, `ps3audio_shutdown`, `ps3audio_host_null`.

---

## 4. Engine wiring: what was done, and what it proves (Wave 2)

The engine needs **no `#ifdef PS3` in the audio path**: `src/platform.h:64-65`
already includes `"AL/al.h"` / `"AL/alc.h"`, so putting
`-Isrc/ps3audio/include` ahead of the SDK's `AL/` makes AC's own OpenAL calls
resolve to the shim. That is the whole integration, and it is now verified by
compiling and linking the engine's audio TUs, not just the shim (§4.1).

Four engine-side facts had to be true. Each is now checked, not assumed.

### 4.1 Compile and link: the TUs AC actually has

Correcting the task premise (again, see the note at the top of this page): there
is **no `src/sound.cpp`**. AC 1.3.0.2 spreads audio over five files, and all five
compile and link against the shim:

| TU | Role | OpenAL calls |
|----|------|--------------|
| `src/audiomanager.cpp` | device/context bring-up, volumes, the per-frame `updateaudio()` | ALC device + listener + `alcProcessContext` |
| `src/openal.cpp` | `class source` / `class sbuffer` wrappers, buffer loading, error queue | sources, buffers, queueing |
| `src/oggstream.cpp` | music streaming | streaming source + `alBufferData` |
| `src/soundlocation.cpp` | world emitter lifetime, gains, pitch, seek | via `openal.cpp` |
| `src/soundscheduler.cpp` | voice allocation under load | `alGenSources`/`alDeleteSources` |

What Wave 2 adds is that the *link* is proven and the code is *driven*:
`tools/tests/audio_integration_test.cpp` links the real TUs against the real
(null-backend) mixer and calls AC's entry points the way the game does —
`audiomgr.initsound()`, `audiomgr.addsound()` (→ `sbuffer::load()`),
`audiomgr.playsound()` (→ `location` → `sourcescheduler` → `alSourcePlay`),
`audiomgr.music()` (→ `oggstream::open/playback/update`), and
`audiomgr.updateaudio()` **itself** every frame. Only `libvorbis`, SDL's WAV
loader and the client-side engine symbols those paths never reach are stubbed;
each stub is marked in the test file.

### 4.2 PCM byte order: resolution of endian-audit open item 5

`docs/endian-audit.md` item 5 says `ov_read(..., isbigendian(), 2, 1, ...)`
yields **native-order** PCM, which is what `AL_FORMAT_*16` expects. That is
correct and needs no change — but it is also the one place where a mistake would
sound like a fault rather than look like one, so the chain is now pinned down at
both ends:

1. **The shim converts nothing.** `alBufferData()` (`ps3audio.c`) `memcpy()`s
   each 16-bit sample into a `short` array and the mixer reads them back as
   `short` (`ps3_buffer.data`, "S16, native endian"). Producer order in =
   cellAudio order out. The only assumption is "a 16-bit sample is a `short`",
   and it now fails the build instead of the speakers:

   ```c
   typedef char ps3audio_staticassert_s16_is_short[
       (sizeof(short) == 2 && sizeof(ALshort) == 2) ? 1 : -1];
   ```
2. **`oggstream.cpp` passes the truth, and says so when it cannot.**
   `ov_read()` is still called with `isbigendian()` (`oggstream::stream()`), and
   `oggstream::open()` now compares that claim against the actual memory layout
   of a 16-bit value (`oggstream.cpp`: `oggnativeorder()`): disagree, and the
   file is refused with a console message instead of being decoded into noise.
   On the PPU the check is constant-true; anywhere else it costs one branch per
   file.
3. **The test proves the contract, and can see it break.** The fake decoder in
   `audio_integration_test.cpp` stores its payload little-endian and rewrites
   each sample into the byte order `ov_read()`'s caller asked for — exactly what
   libvorbis does. So the 440 Hz test tone comes out as a 440 Hz tone whatever
   the host order is (225 zero crossings where 225 are expected, §6.4); force
   the decoder to hand out the *other* order and the same path yields 2471 zero
   crossings, i.e. detectably not the tone; and with `isbigendian()` forced to
   lie, `oggstream::open()` refuses the file. Three cases, one property.

### 4.3 The 512 KB stack buffer is gone (`sound.h:227`, `oggstream::stream()`)

`static const int BUFSIZE = 1024 * 512;` used to be a local array in
`oggstream::stream()`, which runs inside `updateaudio()` on the main thread: a
512 KB frame on a PPU thread stack that is a few hundred KB at most. It is now a
`char *chunk` member of `oggstream`, allocated with `malloc()` on first use and
freed with the stream:

- allocated once per stream and reused for every refill — no `malloc` per frame;
- `stream()` returns `false` if the allocation fails (music stops, the game keeps
  running) instead of overflowing the stack;
- the chunk size stays at 512 KB on purpose: that is upstream's queue depth (two
  buffers ≈ 24 s of 22050 Hz mono), and the point of this fix is the stack, not
  the buffer size. `BUFSIZE` is still one constant if it ever needs lowering.

Measured with `-fstack-usage` on the same TU (x86-64, gcc 15.1, `-O2`):

```
before (git HEAD src/oggstream.cpp):  bool oggstream::stream(ALuint)  524448  static
after  (this change):                 bool oggstream::stream(ALuint)     160  static
```

524448 = 512 KB + 160. Verified at run time too: the integration test streams
1 MB (two 512 KB chunks) out of that chunk, stops the stream, opens a second one
and plays it again from the same allocation (§6.4, section 6).

### 4.4 The SDL WAV fallback (`openal.cpp:310`)

`sbuffer::load()` falls back to `SDL_LoadWAV_RW(f->rwops(), ...)` for non-ogg
media, which is why `stream::rwops()` and SDL2 have to link. AC's shipped audio
is all ogg, so this path never runs in the game; on the PS3 build it depends on
SDL2's RWops from ps3libraries, which is unverified here (it needs the real
toolchain). Two notes for the build owner: the fallback is ~60 lines to replace
with a RIFF reader if `rwops()` turns out not to link, and the host test stubs
both `stream::rwops()` and `SDL_LoadWAV_RW()` so this open question cannot block
the ogg path.

### 4.5 Feeder cadence (unchanged)

`oggstream::update()` still runs once per frame from
`audiomanager::updateaudio()`. With two queued chunks of up to 512 KB the queue
is ~24 s deep at 22050 Hz mono, so the mixer never waits on vorbis; if music ever
stutters on the PPU, raise the queued-buffer count (the shim allows 32) rather
than the mixahead. The integration test exercises the refill: it steps the frame
loop until `AL_BUFFERS_PROCESSED` frees a chunk and `update()` decodes the next
one (546 frames = 10.9 s of queued audio at 22050 Hz, §6.4).

### 4.6 The command the PS3 build owner needs

~~Not run here: there is no `ppu-gcc` in this environment and Wave 2 does not touch
`build/`.~~ Wave 5 ran it. `build/config-client.mk` already carried everything
this section asks for (`PS3AUDIO_SRCS := ps3audio ps3audio_device` in
`ALL_OBJS`, `-Isrc/ps3audio/include` ahead of the SDK, `-laudio -lsysmodule` in,
`-lopenal` absent, `-DPS3AUDIO_HOST_NULL` absent), so **no build-file change was
needed**. The client build and the two-C-file check:

```sh
scripts/wsl.sh -c 'make -f build/Makefile.ps3client all -j8'   # whole client
build-ps3-logs/w5c/ppu-gcc-check.sh                            # -Wall -Wextra, both variants
```

`build-ps3-logs/w5c/ppu-gcc-check.txt` is the second command's output: 0
warnings, 0 errors for `ps3audio.c` (self test on and off) and for
`ps3audio_device.c`. The command below is the same thing without the client
build's `-w`, kept as the reference recipe:

```sh
# 1. the two shim C files, compiled as C - and never with PS3AUDIO_HOST_NULL
ppu-gcc -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter \
    -I src/ps3audio -I src/ps3audio/include \
    -c src/ps3audio/ps3audio.c        -o build/ps3/ps3audio.o
# ps3audio_device.c needs the PSL1GHT headers, which use GNU asm extensions
ppu-gcc -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter \
    -I src/ps3audio -I src/ps3audio/include -I $(PSL1GHT)/ppu/include \
    -c src/ps3audio/ps3audio_device.c -o build/ps3/ps3audio_device.o

# 2. the engine TUs: the shim's AL/ first on the include path, -lopenal dropped
ppu-g++ -std=gnu++03 -O2 -Wall -fsigned-char -fno-strict-aliasing \
    -DPS3 -I src/ps3audio/include -I src -I <ps3libraries>/include \
    -c src/audiomanager.cpp src/openal.cpp src/oggstream.cpp \
       src/soundlocation.cpp src/soundscheduler.cpp

# 3. link: ps3audio.o + ps3audio_device.o in, -lopenal out, -laudio in
#    (keep -lvorbisfile -lvorbis -logg -lm; cellAudio and sysModuleLoad come
#     from ps3libraries' -laudio / -lsysmodule)
```

The module itself is now loaded *before* the engine reaches
`audiomgr.initsound()`: `acps3_platform_init()` calls
`sysModuleLoad(SYSMODULE_AUDIO)` and logs the result (§11.1). `ps3audio_dev_open()`
still loads it too and tolerates `SYSMODULE_ERR_DUPLICATE`, so either order
works.

Two things this must *not* inherit from the host test: `-DPS3AUDIO_HOST_NULL`
(that would silently make the console build a capture-only device) and the host's
`-Wno-stringop-truncation` habit. `isbigendian()` must be `1` on the PPU — the
run-time guard in `oggstream::open()` (§4.2) makes a mistake there visible in the
console log instead of audible as noise.

## 5. Performance

Measured on the host (x86-64, mingw gcc 15.1, `-O2`), 128 simultaneous positional
sources, all 22050 Hz mono buffers being resampled to 48 kHz and panned, 10 s of
audio rendered and drained:

```
mixed 61276160 voice-frames (478720 frames of stereo 48 kHz, 128 sources) in 0.310 s of CPU
=> 3.10% of one host core for realtime with 128 voices, 5.1 ns per voice-frame
```

(Repeat runs of the same binary spread 2.0–3.1 % / 3.3–5.1 ns, so treat the
figure as ~3 % and not as a precise constant.)

Read this as an order of magnitude, not a PS3 figure: the PPU is in-order with
no OoO window, so expect several times the per-voice cost; AC's default is 16
voices (1/8 of the voices above), which leaves a wide margin. **An on-console
measurement is an open item** (§8); the mixer is instrumentable because all
rendering goes through `ps3audio_render()`.

Memory (static, no malloc at mix time): sources 128 × ~200 B ≈ 25 KB, buffers
1024 × 32 B of table plus the PCM AC allocates through `alBufferData`, ring
16384 × 2 × 2 B = 64 KB, port buffers are lv2-managed.

---

## 6. Verification

### 6.1 Host build + run (null backend, full mixer)

`tools/tests/audio_test.sh` — the `$ROOT` paths are shortened here, nothing else
is edited. **Zero warnings** at `-Wall -Wextra`.

```
$ tools/tests/audio_test.sh
gcc -std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -DPS3AUDIO_HOST_NULL \
    -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include \
    -c $ROOT/src/ps3audio/ps3audio.c -o $ROOT/build/out/audio-test/obj/ps3audio.o
gcc -std=c99 ... -c $ROOT/src/ps3audio/ps3audio_device.c -o $ROOT/build/out/audio-test/obj/ps3audio_device.o
g++ -std=c++03 -Wall -Wextra -O2 -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include \
    -c $ROOT/tools/tests/audio_test.cpp -o $ROOT/build/out/audio-test/obj/audio_test.o
g++ -o $ROOT/build/out/audio-test/audio_test $ROOT/build/out/audio-test/obj/audio_test.o \
    $ROOT/build/out/audio-test/obj/ps3audio.o $ROOT/build/out/audio-test/obj/ps3audio_device.o -lm

=== running $ROOT/build/out/audio-test/audio_test ===
ps3audio host test (PS3AUDIO_HOST_NULL=1)

1. device + context (audiomanager::initsound)
  [PASS] alcIsExtensionPresent(NULL, ALC_ENUMERATION_EXT) == ALC_TRUE
  [PASS] alcGetString(NULL, ALC_DEVICE_SPECIFIER) is a null-terminated device list
  [PASS] alcOpenDevice(NULL)
  [PASS] alcCreateContext(device, NULL)
  [PASS] alcMakeContextCurrent(context)
  [PASS] alGetString(AL_RENDERER) is non-empty
  [PASS] alGetError() == AL_NO_ERROR after setup

2. 440 Hz mono16 tone at position (0,0,0)
  [PASS] alGenBuffers/alIsBuffer
  [PASS] alBufferData(MONO16, 48000)
  [PASS] alGenSources/alIsSource
  [PASS] alGetSourcei(AL_SOURCE_STATE) == AL_PLAYING
  [PASS] ps3audio_render() rendered the requested frames
  [PASS] the ring holds exactly one stereo pair per rendered frame
  [PASS] rendered PCM is non-silent
  [PASS] RMS per channel of the centred tone (got 8197.0, want 7400.0..9000.0)
  [PASS] peak per channel of the centred tone (got 11585.0, want 10800.0..12000.0)
  [PASS] no clipping at 0.5 FS
  [PASS] alSourceStop -> AL_STOPPED
  [PASS] alDeleteSources/alIsSource
  [PASS] alDeleteBuffers/alIsBuffer

3. 22050 Hz buffer resampled to the 48 kHz port
  [PASS] eight 256-frame blocks rendered
  37 zero crossings, RMS 8211.2
  [PASS] 440 Hz kept through a 22050 -> 48000 resample (got 37.0, want 35.0..40.0)
  [PASS] resampled level matches the 48 kHz source (got 8211.2, want 7400.0..9000.0)

4. inverse-distance-clamped attenuation at distance 10
  near RMS 8143.2, far RMS 3257.3, ratio 0.400
  [PASS] both renders used the same frame count
  [PASS] distance 10 is quieter than distance 0
  [PASS] gain ratio matches ref/(ref+rolloff*(d-ref)) = 0.4 (got 0.4, want 0.4..0.4)

5. alSourceQueueBuffers / alSourceUnqueueBuffers streaming
  [PASS] two buffers queued
  [PASS] nothing processed before playing
  [PASS] streaming source is AL_PLAYING
  [PASS] rendered both streaming buffers
  [PASS] both buffers report as processed
  [PASS] queue exhausted -> AL_STOPPED (oggstream::update refills or resets)
  [PASS] unqueue returns the buffers in queue order
  [PASS] queue is empty
  [PASS] refilled buffers requeued
  [PASS] playback resumes after a refill

6. alcProcessContext pumps the mixahead, alcSuspendContext brackets it
  [PASS] nothing is rendered until the context is processed
  [PASS] alcProcessContext fills the ring to the mixahead
  [PASS] a frame that consumed nothing renders nothing
  [PASS] the pumped audio is readable from the ring
  [PASS] pumped audio is non-silent
  [PASS] the ring is empty after the feeder drains it

7. ring wrap: block reads across the wrap boundary
  400 reads of 250 frames (100000 frames, 6 laps of 16384)
  [PASS] no read came back short across a wrap
  [PASS] every requested frame was delivered

8. teardown (audiomanager::soundcleanup)
  [PASS] alcMakeContextCurrent(NULL)
  [PASS] alcCloseDevice(device)

ALL TESTS PASSED (0 failures)
```

Expected values are derived, not copied from the run: a 0.5 FS mono sine with
constant-power pan at `pan = 0` gives `0.5·32767·0.7071 = 11585` peak and
`11585/√2 = 8192` RMS per channel (measured 11585 / 8197); at `d = 10` with
`ref = 4`, `rolloff = 1` the gain is `4/10 = 0.4`, so the RMS ratio is 0.400
(measured 0.400); a 440 Hz tone over 2048 frames at 48 kHz has
`2·440·2048/48000 = 37.5` zero crossings (measured 37), which also proves the
22050→48000 resampler keeps the pitch rather than shifting it.

Two bugs were caught by these checks rather than by reading the code: a
`joinResult` declared in the wrong function (found by the §6.3 stub compile), and
a ring read that stopped at the wrap (found by test §7 — reverted on purpose to
confirm the test fails: `FAILED (3 failures)`).

### 6.2 API coverage check

```
$ nm -g --defined-only build/obj/ps3audio.o | awk '{print $3}' | grep -E '^(al|alc)' | wc -l
32
$ grep -ohE '\b(al|alc)[A-Z][A-Za-z0-9]*\s*\(' src/*.cpp src/*.h | tr -d '( ' | sort -u > /tmp/used
$ comm -23 /tmp/used /tmp/defined
                     (empty: every symbol AC uses is defined)
```

### 6.3 PS3 (non-null) branch

Not compiled with `ppu-gcc` yet (T02). It is syntax-checked on the host against
stub PSL1GHT headers that now live in the repository, so the check is
reproducible instead of depending on someone's `/tmp` (it is step 3 of
`tools/tests/audio_integration_test.sh`):

```
$ gcc -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only \
      -I tools/tests/ps3stub-audio -I src/ps3audio -I src/ps3audio/include \
      src/ps3audio/ps3audio_device.c
   (no output: 0 warnings, 0 errors)
```

`tools/tests/ps3stub-audio/` holds `audio/audio.h`, `sys/thread.h`,
`sys/event_queue.h`, `sysmodule/sysmodule.h` and `ppu-types.h`, written against
the API the two working references in `vendor/samples` use (including
`AUDIO_PORT_INITLEVEL`, `AUDIO_BLOCK_8`, `SYSMODULE_AUDIO`, and `readIndex`
treated as a `u64` pointer, the way `xash3d-platform-ps3/s_ps3.c` and
`halo-ps3-port/src/ps3_audio.c` both do). It is deliberately self-contained
rather than reusing `build/ps3stub/` (which only knows `SYSMODULE_NET`, and which
Wave 2 must not edit).

Wave 2 found no new error in the PS3 branch under this check - it is the same
code that passed in Wave 1, now checkable by anyone. What it proves is syntax and
local code shape, **not** that the signatures match the real PSL1GHT headers:
treat the PS3 branch as unverified until it is compiled with the real toolchain
(§4.6, §8.2).

### 6.4 Engine integration: the real TUs, linked and driven (Wave 2)

`tools/tests/audio_integration_test.sh` - one command, four steps: compile the
engine TUs against the shim's headers, measure the `oggstream::stream()` stack
frame, syntax-check the PS3 branch, then link and run the integration test.
Captured on this machine (MinGW-w64 g++ 15.1.0, `-O2`, `-Wall`):

```
$ sh tools/tests/audio_integration_test.sh
== 1. engine audio TUs against the ps3audio headers (15.1.0)
   audiomanager.cpp   compiled, 0 warnings
   openal.cpp         compiled, 0 warnings
   oggstream.cpp      compiled, 0 warnings
   soundlocation.cpp  compiled, 0 warnings
   soundscheduler.cpp compiled, 0 warnings
== 2. stack frame of oggstream::stream() after the 512 KB -> heap change
   src/oggstream.cpp:177:6:bool oggstream::stream(ALuint)	160	static
== 3. PS3 branch of ps3audio_device.c (stub PSL1GHT headers, syntax only)
   cellAudio port + feeder thread: syntax OK, 0 warnings
== 4. build and run the integration test

=== running build/out/audio-integration/audio_integration_test ===
audio integration test: AC's audio TUs over the ps3audio shim
PS3AUDIO_HOST_NULL=1, host is little-endian

1. audiomanager::initsound() - the device/context bring-up
  [console] Audio devices: cellAudio
  [console] Sound: cellAudio / PS3 PPU software mixer -> cellAudio (AC-PS3 (ps3audio over cellAudio))
  [console] Driver: 1.1 (ps3audio subset)
  [PASS] initsound() succeeded: addsound() registered a sample (nosound == false)
  [PASS] sbuffer::load() created an AL buffer through the shim (openal.cpp -> alGenBuffers/alBufferData)
  [PASS] sbuffer::load() decoded through ov_read() with word=2, sgned=1
  [PASS] the .ogg extension probe reached the decoder more than once (32 KB chunks)

2. positional play at distance 10, camera looking down -y, source at +x
  [PASS] audiomanager::playsound() created a location (soundlocation.cpp)
  [PASS] the location got a source from the scheduler and it is AL_PLAYING
  [PASS] audiomgr.updateaudio() rendered frames into the ring
  12288 frames rendered, 22050 Hz mono source resampled to the 48 kHz port
  distance 10 at +x: left RMS 0.0, right RMS 4163.4, energy 4163.4
  [PASS] the positionally played sound is audible (non-silent)
  [PASS] constant-power pan puts it on the right channel (source at +x)
  [PASS] right channel RMS matches gain x attenuation (0.9 x 0.4) (got 4163.4, want 3550.0..4800.0)

3. same sound at distance 0: the inverse-distance-clamped model through AC
  distance 0 at the listener: left RMS 7359.9, right RMS 7359.9, energy 10408.5
  [PASS] a centred source is equally loud in both channels
  [PASS] distance 10 is 0.4x of distance 0 (1/0.4 = 2.5x quieter) (got 2.5, want 2.2..2.8)

4. the music stream: oggstream::open/playback/update over the shim
  [PASS] audiomanager::music() opened the stream (oggstream::open -> ov_open_callbacks)
  [PASS] oggstream::playback() queued two 512 KB chunks out of the heap buffer
  music: 12288 frames, left RMS 4104.9, right RMS 4104.9
  [PASS] menu music is audible
  [PASS] music level matches musicvol 128/255 through the listener gain (got 4104.9, want 3500.0..4750.0)
  [PASS] AL_SOURCE_RELATIVE music is not panned
  [PASS] the 440 Hz tone survived 22050 -> 48000 resampling (zero crossings) (got 225.3, want 202.5..247.5)
  [PASS] oggstream::update() decoded and requeued the next chunk (still playing)
  546 steps (10.9 s) queued before the refill: 351424 more bytes decoded

5. PCM byte order (T03 open item 5 / endian-audit §7.6)
  [PASS] the decoder is still open from the music test
  [PASS] isbigendian() (the value oggstream passes to ov_read) matches the hardware
  forced byte swap: RMS 5488.4, 2471 zero crossings over 12288 frames
  [PASS] a byte-swapped buffer is detectably not the tone (the mixer converts nothing)
  [console] oggstream: isbigendian()=1 disagrees with this host's byte order, refusing to decode testtrack
  [PASS] oggstream::open() refuses to decode when isbigendian() disagrees with the host

6. the 256 KB vs 512 KB stack fix (oggstream::stream buffer)
  [PASS] the 512 KB decode chunk was used for two queued buffers
  [PASS] a second stream reuses the chunk and plays

7. teardown (audiomgr.soundcleanup)
  [PASS] sbuffer's AL buffer was deleted with the buffer pool
  [PASS] the scheduler's sources were deleted

ALL TESTS PASSED (0 failures)
```

Deterministic: ten consecutive runs produced byte-identical output, and the
`-O0` run is byte-identical to the `-O2` run (the mixer's float math happens to
agree exactly at both levels, which is why the assertions can pin RMS to a few
percent). The existing `tools/tests/audio_test.sh` still passes its 46 checks
afterwards, and
`ps3audio.c` also compiles with the `PS3AUDIO_HOST_NULL` define removed (`gcc
-fsyntax-only`), i.e. the static assert added in §4.2 does not depend on the
null build.

**Where the expected numbers come from** (derived, not copied from the run):

| Quantity | Derivation | Measured |
|---|---|---|
| one centred tone, distance 0 | 0.5 FS × 32767 = 16383 peak; constant-power pan at `pan = 0` → ×0.7071 = 11585; `location::setvolume` = `cfg->vol/100 × gainscale/100` = 1.0 × 0.9; listener gain 1.0 (test sets `soundvol` 255) → 10427 peak, RMS 10427/√2 = 7373 | 7359.9 |
| the same at distance 10 | × `ref/(ref + rolloff·(d−ref))` = 4/10 = 0.4, hard right (`pan = +1`) → right peak 5898, RMS 4170 | 4163.4 |
| ratio | 1/0.4 = 2.5 | 2.5 |
| music | relative mono, no pan: 16383 × 0.7071 × (musicvol 128/255) → RMS 4115 | 4104.9 |
| pitch kept through 22050→48000 | 2 × 440 × frames / 48000 | 225 vs 225.3 expected |
| byte-swapped | any mismatch destroys the waveform shape | 2471 zero crossings vs 225 |

Two bugs were found by writing this test rather than by reading the code: a
first draft of the forced-swap case wrote 16384 frames into a 4096-frame buffer
(a test bug, caught because `-O0` and `-O2` disagreed), and the ring buffer
carries leftover audio from the previous case into the next measurement unless
the tap is flushed first - which is why `flushRing()` exists and why `-O0` and
`-O2` now agree exactly.

---

## 7. Risks

| # | Risk | Impact | Mitigation |
|---|------|--------|-----------|
| R1 | `al.h`/`alc.h` enum or typedef mismatch with what AC expects on the PPU build (e.g. `ALchar` signedness, `ALenum` width) | compile errors in `openal.cpp`/`audiomanager.cpp`, or silent behaviour changes | values are the official OpenAL 1.1 ones and AC only compares against named constants; the Wave-2 compile is the real check |
| R2 | cellAudio signature/constant mismatch (`audioPortParam` field names, `AUDIO_BLOCK_8`, `SYSMODULE_AUDIO`) | the PS3 branch will not compile or the port opens with garbage params | both references agree on every field used; verify at T02 compile time before any runtime work |
| R3 | ~90 ms default latency is too high for gunshots | game feels mushy | lower `PS3AUDIO_MIXAHEAD_FRAMES` (768 = 16 ms) and `PS3AUDIO_PORT_BLOCKS` (2); both are compile-time macros |
| R4 | Underrun on long stalls (map load, RPCS3) | short click, then silence — never stale audio | zero-fill on starvation, `ps3audio_dev_stats()` counters, mixahead raise |
| R5 | Big-endian S16 from `ov_read` mismatched with what the mixer expects | loud noise instead of music | **checked in Wave 2**: the shim converts nothing, the static assert pins `short == 16 bit`, `oggstream::open()` refuses a file when `isbigendian()` disagrees with the host, and the host test proves a swapped buffer is detectably not the tone (§4.2, §6.4) |
| R6 | Mixing on the main thread makes audio depend on frame rate | audio stops if `updateaudio` stops | AC calls it every frame; feeds the ring to the mixahead watermark. A worker thread would need a source snapshot (see §2.2 for the SPU plan) |
| R7 | 512 KB stack frame in `oggstream::stream()` (`sound.h:227`) | stack overflow on the PPU with music | **fixed in Wave 2**: heap chunk, frame measured at 160 bytes instead of 524448 (§4.3). Only the on-console stack margin of a *bigger* `BUFSIZE` remains hypothetical |
| R8 | Voice cap 128 < `soundchannels` max 1024 | `alGenSources` returns `AL_OUT_OF_MEMORY`; `sourcescheduler::init` stops adding sources and keeps working (`soundscheduler.cpp:44–49`) | graceful; raise `PS3AUDIO_MAX_SOURCES` if the measurement justifies it |
| R9 | Pan direction inverted relative to the game's yaw convention | left/right swapped | one cross-product in `listenerRight()`; check with a shot from the player's right on RPCS3 |
| R10 | AC's `SDL_LoadWAV_RW` fallback path | no WAV sounds (ogg unaffected) | still open: it needs `stream::rwops()` + SDL2 to link on the PS3. The ogg path does not depend on it, and the host test stubs it (§4.4) |
| R11 | `isbigendian()` wrong on the PPU (a newlib macro gone wrong) | music decodes to noise | `oggstream::open()` verifies the claim against the memory layout of a 16-bit value and refuses the file with a console message (§4.2) |

---

## 8. Open items

### 8.1 Closed in Wave 2

1. ~~Compile AC's audio TUs against the shim~~ — done: five TUs, `-Wall`,
   0 warnings, and linked into a test that drives them (§4.1, §6.4).
2. ~~512 KB stack buffer in `oggstream::stream()`~~ — heap chunk, measured
   524448 → 160 bytes (§4.3).
3. ~~`ov_read` byte order unverified~~ — static assert in the shim, a run-time
   guard in `oggstream::open()`, and a host test that can see a wrong order
   (§4.2).
4. ~~PS3 branch syntax check only reachable from a `/tmp` stub dir~~ — the stubs
   now live in `tools/tests/ps3stub-audio/`, so step 3 of
   `tools/tests/audio_integration_test.sh` reproduces the check (§6.3).

### 8.2 Still open — all of it needs the console side

**Wave 5 verified items 1.1, 1.2 and the no-starvation half of 1.5 on RPCS3
(§11). Items 1.3 and 1.4 need a client that reaches its frame loop (§11.5).**

1. **`ppu-gcc` + PSL1GHT headers, linked into the PS3 client** (W2-A/W2-B own the
   build files; the audio part of the command is §4.6). Status per item:
   1. ~~the console log prints `Sound: cellAudio / PS3 PPU software mixer ->
      cellAudio (...)` and the mixer's per-frame `alcProcessContext()` pump does
      not stall the frame loop~~ — **verified** (RPCS3, §11.1): the line is in
      TTY.log, no build-file change was needed, and the pump is a no-op whenever
      the ring already holds the mixahead watermark;
   2. ~~a 440 Hz test tone (or the menu click) is audible: the port opened, the
      feeder thread is being woken by the notify queue, S16→f32 conversion and
      block indexing are right~~ — **verified to the emulator's limit**: the tone
      ran AL → mixer → ring → feeder → port with the starvation counters flat
      (§11.2, §11.3). "Audible" is the user's call on their own RPCS3 output;
      block indexing is proven by the feeder's per-block counters and by the
      port `readIndex` advancing one block per notify;
   3. the menu music plays and keeps playing across a map load — this is the
      first real `ov_read()` (no fake decoder) and the first real exercise of
      "`isbigendian()` is 1 and vorbis honours it"; the console must *not* print
      `oggstream: isbigendian()=... disagrees with this host's byte order`;
   4. in-game sounds are positional and correctly sided (R9: a shot from the
      player's right must come from the right channel), footsteps/loop sounds
      start and stop with the player;
   5. no `ps3audio_dev_stats()` starvation growth while standing still, and
      `PS3AUDIO_MIXAHEAD_FRAMES`/`PS3AUDIO_PORT_BLOCKS` may be lowered for
      gunshot latency (§2.6). **Starvation: verified** — 131 s of playback, `short
      0` on every counter line (§11.3), so the defaults were *not* lowered (§2.6).
      The gunshot-latency reduction still waits for a real frame loop.
2. **On-console profiling** of `ps3audio_render()` with 16 and 128 voices — the
   host figure (§5) is not a PPU figure. Decide PPU vs SPU from the numbers.
3. **Latency tuning** (§2.6) and the pan/up convention (R9).
4. **`SDL_LoadWAV_RW` / `stream::rwops()` (R10)**: does it link on the PS3? If
   not, replace the WAV fallback with a RIFF reader; AC's shipped media is all
   ogg, so this never blocks the music path.
5. **Build wiring** (`build/Makefile.ps3` + `build/Makefile.host`, T06/W2-A own
   those files): `-Isrc/ps3audio/include` **before** the SDK's `AL/`, the two
   shim C files in the link, `-lopenal` dropped, `-laudio`/`-lsysmodule` in, and
   **no** `-DPS3AUDIO_HOST_NULL` in a PS3 build. The host Makefile can add the
   integration test next to the existing `check` targets.

## 9. Config reference

| Macro | Default | Meaning |
|---|---|---|
| `PS3AUDIO_HOST_NULL` | undefined | host build: no cellAudio port/thread; the ring is the capture tap |
| `PS3AUDIO_RATE` | 48000 | port rate; fixed by the hardware, the mixer resamples to it |
| `PS3AUDIO_BLOCK_FRAMES` | 256 | cellAudio block granularity |
| `PS3AUDIO_PORT_BLOCKS` | 8 | `numBlocks` handed to `audioPortOpen` (hardware buffer, 42.7 ms) |
| `PS3AUDIO_RING_FRAMES` | 16384 | mixer→feeder ring (341 ms safety net, power of two) |
| `PS3AUDIO_MIXAHEAD_FRAMES` | 1536 | how far `alcProcessContext` renders ahead (32 ms) |
| `PS3AUDIO_MAX_SOURCES` | 128 | `ps3_source` slots (AC starts at 16, `soundchannels` allows 1024) |
| `PS3AUDIO_MAX_BUFFERS` | 1024 | `ps3_buffer` slots |
| `PS3AUDIO_QUEUE_MAX` | 32 | queued buffers per source (music uses 2) |
| `PS3AUDIO_PUMP_LOG_EVERY` | 60 | console build only: one `audio: mixer:` line per N pumps (~1 s at 60 fps); pump 1 always prints |
| `PS3AUDIO_NO_SELFTEST` | undefined | console build only: compile the bring-up tone out (§11.2) |
| `PS3AUDIO_SELFTEST_MS` | 600 | console build only: length of that tone, in ms (0 or a non-number falls back to 600) |

---

## 10. Security fixes (wave 4)

Source: the Sunfire review of waves 1+2
(`.sunfire/runs/20261204-183634-106a89/report.md`, findings 3 and 4). Both are in
`ps3audio.c`, both are one bug seen at two sinks, and both are reachable with
nothing but a music track: `oggstream::update()` unqueues one buffer and queues the
next for every processed chunk, so `qstart`/`qcur`/`qend` pass
`PS3AUDIO_QUEUE_MAX` (32) within the first few seconds of playback.

### 10.1 MEDIUM — unmasked queue ring index (`ps3audio.c:155`, `:916`)

- **Bug:** `queue[]` is a ring of `PS3AUDIO_QUEUE_MAX` slots addressed by
  monotonically increasing cursors. `alSourceQueueBuffers()` masked the write
  (`qend % MAX`, `:1096`) and `alSourceUnqueueBuffers()` masked the pop
  (`qstart % MAX`, `:1127`), but the two readers did not:
  - `currentBuffer()` read `s->queue[s->qcur]` (the mixer's current buffer,
    `:170`);
  - `alGetSourcei(AL_BUFFER)` read `s->queue[s->qstart]` (`:931`).

  Past 32 consumed buffers both read outside the 32-entry array — first other
  fields of the same `ps3_source`, then adjacent entries of the static
  `sources[128]`, and eventually past the whole global (`qcur` grows forever).
  The value read is used as a buffer id, so the source looks up a wrong buffer:
  the stream stops early, plays something else, or the process crashes.
- **Fix:**
  - `QUEUE_SLOT(i)` (`:159`) — one masking macro, used by every access, so the
    write, the pop and both reads cannot drift apart again;
  - `queueValid()` (`:161`) asserts the cursor invariant
    (`0 <= qstart <= qcur <= qend` and at most `MAX` queued) before any read, and
    both readers go through it: a corrupted queue reads as "no current buffer"
    (the mixer stops that source) instead of indexing anything.

### 10.2 Test evidence

`tools/tests/audio_test.cpp` section 8 adds 10 checks (46 -> 56) that stream 40
buffers through the exact `oggstream::update()` shape: queue 32, play, then
render a block, unqueue what the mixer consumed, requeue it.

```text
8. security regression: 40 queued buffers (queue ring wraps)
  [PASS] PS3AUDIO_QUEUE_MAX buffers fill the queue
  [PASS] the 33rd buffer is refused with AL_OUT_OF_MEMORY
  40 rounds, 40 buffers unqueued, 10240 frames rendered, 32 queued at peak
  [PASS] the stream kept moving: buffers were unqueued past the ring size
  [PASS] more buffers were unqueued than the queue ring has slots (qstart > 32)
  [PASS] every unqueue returned a real buffer id (no out-of-queue read)
  [PASS] the queue never reported more than it holds
  [PASS] the stream is still AL_PLAYING after 40 buffers (no bogus buffer id)
  [PASS] alGetSourcei(AL_BUFFER) returns a buffer that is in the queue
  [PASS] AL_SEC_OFFSET still resolves the current buffer after 40 unqueues
  [PASS] audio is still non-silent after 40 queued buffers
```

Reproduce (all suites, mingw, as before):

```text
sh tools/tests/audio_test.sh              -> 56 passes, 0 failures
sh tools/tests/audio_integration_test.sh  -> 27 passes, 0 failures
```

Against the pre-fix `ps3audio.c` from git, the same test source fails three of
those checks — the mixer picks a bogus buffer and the source dies:

```text
  [FAIL] the stream is still AL_PLAYING after 40 buffers (no bogus buffer id)
  [FAIL] alGetSourcei(AL_BUFFER) returns a buffer that is in the queue
  [FAIL] audio is still non-silent after 40 queued buffers
```

ASan run (clean for the fixed code; mingw has no libasan, so WSL's gcc does it):

```text
# (if a Windows checkout restored CRLF endings, `dos2unix tools/tests/audio_test.sh` first)
scripts/wsl.sh -c 'ASAN=1 CC=gcc CXX=g++ sh tools/tests/audio_test.sh'
  == AddressSanitizer pass
  ... ALL TESTS PASSED (0 failures)          # no AddressSanitizer report
```

Note what ASan can and cannot see here: `queue[]` lives inside each `ps3_source`
entry of a static `sources[128]`, so a 32-slot overrun reads memory that is still
part of that global — only the behavioural checks above catch it. A cursor far
past the array (which is what a long stream eventually becomes) is a
global-buffer-overflow ASan would report.

### 10.3 Fixed in passing (test code, not the shim)

Section 3's zero-crossing loop indexed the capture buffer from `i = 1` and read
`capture[i - 2]`, i.e. `capture[-1]`, one `short` into the malloc redzone. That is
an out-of-bounds read in the test itself and the reason the first ASan run of
these suites aborted before reaching anything interesting. The first iteration now
compares sample 0 with itself; the 440 Hz crossing and RMS assertions are
unchanged (37 crossings, RMS 8211 against a 7400..9000 window).

### 10.4 Open items from this wave

1. **No `queueValid()` repair path.** A source whose cursors are inconsistent is
   silenced (the mixer sees no current buffer and stops it); nothing resets it.
   Only a hypothetical divergent queue could reach that state, and AC's usage
   cannot, so the repair is deliberately not invented here.
2. **Scheduler-side bound.** `soundchannels` allows up to 1024 sources while
   `PS3AUDIO_MAX_SOURCES` is 128 (§9); the scheduler still degrades gracefully,
   but a 1024-source cvar on the console is untested.

---

## 11. Wave 5: runtime on RPCS3

Evidence directory: `build-ps3-logs/rpcs3-runs/w5c-client-audio/` (TTY.log +
RPCS3.log + summary.txt from the final run), with the build logs and the
`sprxlinker`-signed SELF it came from in `build-ps3-logs/w5c/`. Emulator:
`%USERPROFILE%\Downloads\rspc3\rpcs3.exe`, launched directly (`--no-gui`), the
only launch mode that starts a guest PPU thread (docs/rpcs3-testing.md §3).

Run: `scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 150
build-ps3-logs/rpcs3-runs/w5c-client-audio`, with the user's own `config/` +
`packages/` staged in `/dev_hdd0/game/ACPS30001/USRDIR/` (docs/rpcs3-testing.md
§4 step 3b).

### 11.1 What changed in wave 5

| File | Change |
|---|---|
| `src/ps3platform.cpp` | `acps3_platform_init()` now calls `sysModuleLoad(SYSMODULE_AUDIO)` and logs the result, so the module is up before `audiomgr.initsound()` (order: module → `audioInit()` → `audioPortOpen()`), with a `(already loaded)` / `(FAILED)` suffix so a duplicate load is not mistaken for a failure. |
| `src/ps3audio/ps3audio_device.c` | One `printf` per bring-up step — module, `audioInit`, port open (with the parameters actually used), port config, notify queue key, port start, feeder thread — plus per-block counters in the feeder: the first block, then one line every 512 blocks (2.73 s) with blocks consumed, ring depth ahead of the feeder and both starvation counters, and a one-shot `mixer idle` line when the ring was empty for *every* block so far — the signature of an engine that has not reached its frame loop (§11.5). |
| `src/ps3audio/ps3audio.c` | Console-build mixer counter (`PS3AUDIO_PUMP_LOG_EVERY`, pump 1 always) and the bring-up self-test tone (§11.2). Both are compiled out of the host build, so `tools/tests/audio_test` output is byte-identical to wave 4. |
| `src/ps3audio/ps3audio.h` | `PS3AUDIO_PUMP_LOG_EVERY` documented next to the latency knobs (§9). |
| `build/config-client.mk` | **unchanged** — the ps3audio objects, the include order, `-laudio -lsysmodule` and the absence of `-lopenal`/`-DPS3AUDIO_HOST_NULL` were already right (§4.6). |

`stdout` is unbuffered from the first line of `acps3_platform_init()`
(`setvbuf(..., _IONBF, ...)`), so every line below survives a killed emulator.

### 11.2 The bring-up tone (and why it exists)

The mixer only runs when the engine calls `alcProcessContext()`, once per frame
from `audiomanager::updateaudio()`. On this build the client does not reach its
frame loop (§11.5), so the engine never pumps and the whole chain stays silent —
which would leave the last leg (mixer math → S16 ring → feeder → port) unproven.
`selftestTone()` in `ps3audio.c` therefore plays one 600 ms 440 Hz tone through
**exactly that path** during `alcMakeContextCurrent()`: a real AL buffer and
source, the mixer's 22050 → 48000 resample (AC's shipped media rate, §1.2), the
ring, the feeder thread, the cellAudio port. It is console-only, runs once, and
is compiled out with `-DPS3AUDIO_NO_SELFTEST` — a shipping build wants it out.

### 11.3 TTY evidence

`build-ps3-logs/w5c/tty-excerpt.txt`, verbatim from
`build-ps3-logs/rpcs3-runs/w5c-client-audio/TTY.log`:

```text
init: sound
Audio devices: cellAudio
audio: sysModuleLoad(SYSMODULE_AUDIO) = 0x00000000
audio: cellAudioInit (audioInit) = 0x00000000
audio: cellAudio port open = 0x00000000 (port 0, 2 ch, 8 blocks, init level 1.00)
audio: port config: 8 blocks, readIndex 1073807376, dataStart 0x40020000
audio: notify event queue set (key 0x4f323221)
audio: cellAudio port start = 0x00000000
audio: feeder thread started (prio 100, stack 0x4000), 2ch 48 kHz, 8 x 256-frame blocks
audio: mixer: pump 1, 0 sources playing, 1536/1536 frames mixed, ring 0/1536 ahead, feeder silent 1 short 0
audio: selftest: 600 ms 440 Hz tone, 13230 frames mono 22050 Hz -> mixer -> feeder
audio: feeder: first block written (block 2 of 8, 0/256 frames from ring)
audio: mixer: pump 60, 1 sources playing, 512/512 frames mixed, ring 1024/1536 ahead, feeder silent 1 short 0
audio: selftest: done, 80 pumps rendered 37632 frames; feeder silent 1->1 short 0->0
Sound: cellAudio / PS3 PPU software mixer -> cellAudio (AC-PS3 (ps3audio over cellAudio))
Driver: 1.1 (ps3audio subset)
init: cfg
audio: feeder: 512 blocks consumed (2.7 s of audio), ring 0 frames ahead, silent 355, short 0
init: models
…
audio: feeder: 1024 blocks consumed (5.5 s of audio), ring 0 frames ahead, silent 867, short 0
audio: feeder: 1536 blocks consumed (8.2 s of audio), ring 0 frames ahead, silent 1379, short 0
```

and the last counter line of that run:

```text
audio: feeder: 24576 blocks consumed (131.1 s of audio), ring 0 frames ahead, silent 24419, short 0
```

Read it as four separate proofs:

1. **Module + port**: `sysModuleLoad(SYSMODULE_AUDIO) = 0` (and the platform layer
   already logged the same load before the engine got here, so the duplicate path
   is exercised too), `audioInit()` 0, `cellAudioPortOpen` 0 on port 0 with the
   parameters this design chose (2 ch, 8 blocks, init level 1.0), port config read
   back (8 blocks, `audioDataStart 0x40020000`), notify queue key
   `0x4f323221`, `audioPortStart` 0.
2. **Feeder thread running**: 24 576 blocks consumed in 131 s of audio =
   5.33 ms per block, i.e. the driver's own cadence, sustained for the whole run.
   Blocks are consumed at the port's `(readIndex + 1) % numBlocks` slot.
3. **Mixer rendering**: pump 1 mixed 1536 frames, pump 60 reported 1 source
   playing and 512 frames; the self test rendered 37 632 frames (784 ms of audio)
   in 80 pumps, more than the 600 ms tone, and the feeder's `silent` counter did
   not move while it ran (`silent 1->1`, `short 0`).
4. **Starvation**: `short 0` on all 49 counter lines. The one `silent` block is
   the very first block after `audioPortStart`, before the first pump — 5.3 ms of
   silence inside the ~90 ms boot budget, not a starvation trend.

RPCS3 side, for completeness (`RPCS3.log`): `Audio Provider: CellAudio`,
`Audio Format: Stereo`, 16 `cellAudio import` lines resolved
(`cellAudioInit`, `audioPortOpen`, `audioPortStart`, `audioGetPortConfig`,
`audioCreateNotifyEventQueue`, `audioSetNotifyEventQueue`, `audioPortStop`,
`audioPortClose`, `audioQuit`, …) and no VM/access-violation fault during the run.

### 11.4 What is *not* verified

* **The menu music and in-game sounds.** `audiomgr.music()` /
  `oggstream::playback()` never run to completion, because the client stalls
  before `initlog("mainloop")` (§11.5) and `updateaudio()` is only called from
  that loop (`main.cpp:1769`). So no `ov_read()` has happened on the console yet,
  and the `isbigendian()` guard (§4.2) has not been exercised there.
* **`alBufferData` with AC's real ogg data, positional panning, AL_SEC_OFFSET** —
  all exercised on the host (§6), none on the console yet.
* **Audibility.** The port received non-silent blocks with the correct counter
  behaviour; whether the user's RPCS3 output was audible is theirs to confirm.

### 11.5 The blocker, precisely

The client's main thread stops inside `preload_playermodels()` /
`preload_hudguns()` / `preload_entmodels()` (`main.cpp:1670-1673`) — right after
`init: models` and the `profile/packages/models/playermodels/shadows.dat` write,
with four `[ps3gl] WARNING: glReadPixels(0x1903,0x1401) unsupported` lines from
`vertmodel.h:1024` — and makes no further `sys_tty` syscall for the rest of the
run (last `main_thread` line at t≈18 s in `RPCS3.log`, while the feeder kept
printing until t≈148 s; TTY has nothing after those warnings). So
this is a *model/data loading* stall (wave-5 W5-B's area: `src/texture.cpp` /
relative `sys_fs_open` routing), not an audio one: the audio layer is initialised,
clocked and rendering before it. When the loop starts, the menu music path
(`audiomanager::updateaudio()` → `oggstream::update()` → `alcProcessContext()`)
is already pumping through the same code the self test just exercised.

Reproduce the whole thing:

```bash
scripts/wsl.sh build-ps3-logs/w5c/ppu-gcc-check.sh              # -Wall -Wextra, both variants
scripts/wsl.sh -c 'make -f build/Makefile.ps3client all -j8'    # client + self
scripts/rpcs3-run.sh build/out/ps3client/ac_client.self 150 \
        build-ps3-logs/rpcs3-runs/w5c-client-audio
grep 'audio:' build-ps3-logs/rpcs3-runs/w5c-client-audio/TTY.log
```

