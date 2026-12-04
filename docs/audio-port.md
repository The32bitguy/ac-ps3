# Audio: AssaultCube's OpenAL calls → `src/ps3audio` on cellAudio (T05)

Status: **Wave 1 complete.** `src/ps3audio/` builds and runs on the host with the
null backend, and `tools/tests/audio_test` passes all 46 checks. The PS3 branch
(real cellAudio port + feeder thread) compiles clean against stub headers but has
**not** been built with `ppu-gcc` or run on RPCS3/console yet — that is Wave 3,
and it waits on the T02 toolchain.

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
```

`AL/al.h` and `AL/alc.h` sit at exactly the path `src/platform.h:64–65` already
includes, so integration needs **no edit to engine sources** — only
`-Isrc/ps3audio/include` on the include path and the two C files in the link
line (§10).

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

## 4. Ogg streaming integration (Wave 2 — `oggstream.cpp` is not edited in this wave)

`oggstream.cpp` needs **no change** if the shim is correct: it is already a
model streaming client of exactly the four calls the shim implements. What has
to be true on the engine side, in order of risk:

1. **Include path** (`src/platform.h:64–65`, unchanged): `-Isrc/ps3audio/include`
   before any OpenAL include directory makes `#include "AL/al.h"` +
   `#include "AL/alc.h"` resolve to the shim. No `#ifdef` needed.
2. **`ov_read` byte order** (`oggstream.cpp:161`, `openal.cpp:291`): AC passes
   `isbigendian()` as the `bigendian` argument, which is `1` on the PPU, so
   vorbis emits big-endian S16 — and our `alBufferData` keeps whatever the
   platform gave it (native-endian S16, which on the PPU is the same thing
   cellAudio and our mixer want). Nothing to change, but it is the one place a
   byte-order mistake would show up as loud noise rather than as a bug in the
   shim: verify with one music file on RPCS3 before touching anything else.
3. **`SDL_LoadWAV_RW` / `f->rwops()`** (`openal.cpp:310`): the WAV fallback path
   needs SDL2's RWops over AC's `stream`. ps3libraries ships SDL2, so this
   should link; if it does not, the fallback can be replaced by a tiny RIFF
   reader without touching the ogg path (AC's shipped audio is all ogg).
4. **`BUFSIZE` = 512 KB per chunk** (`sound.h:227`, `oggstream.cpp:156–161`): the
   stack frame in `oggstream::stream()` is 512 KB on a 256 KB-ish PPU thread
   stack — this is a Wave-2 fix (heap or a smaller chunk, e.g. 64 KB). It is an
   engine-source change, so it is deliberately *not* made here.
5. **Feeder cadence**: `oggstream::update()` runs once per frame from
   `audiomanager::updateaudio()`. With 2 queued buffers of up to 512 KB, the
   queue is deep enough that the mixer never waits on vorbis; if music stutters
   on the PPU, raise the queued buffer count (the shim allows 32) rather than
   the mixahead.

---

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

Not compiled with `ppu-gcc` yet (T02). It *was* syntax-checked on the host
against minimal stub headers for `sysmodule/sysmodule.h`, `sys/thread.h`,
`sys/event_queue.h`, `audio/audio.h`, `sys/types.h`:

```
$ gcc -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only \
      -I/tmp/ps3stubs -Isrc/ps3audio -Isrc/ps3audio/include src/ps3audio/ps3audio_device.c
PS3 (non-null) path: syntax OK against stubs (0 warnings)
```

That check found one real bug (`joinResult` declared in the wrong function) —
it proves syntax and local code shape, **not** that the call signatures match
PSL1GHT. Treat the PS3 branch as unverified until T02 lands and it is compiled
with the real headers.

---

## 7. Risks

| # | Risk | Impact | Mitigation |
|---|------|--------|-----------|
| R1 | `al.h`/`alc.h` enum or typedef mismatch with what AC expects on the PPU build (e.g. `ALchar` signedness, `ALenum` width) | compile errors in `openal.cpp`/`audiomanager.cpp`, or silent behaviour changes | values are the official OpenAL 1.1 ones and AC only compares against named constants; the Wave-2 compile is the real check |
| R2 | cellAudio signature/constant mismatch (`audioPortParam` field names, `AUDIO_BLOCK_8`, `SYSMODULE_AUDIO`) | the PS3 branch will not compile or the port opens with garbage params | both references agree on every field used; verify at T02 compile time before any runtime work |
| R3 | ~90 ms default latency is too high for gunshots | game feels mushy | lower `PS3AUDIO_MIXAHEAD_FRAMES` (768 = 16 ms) and `PS3AUDIO_PORT_BLOCKS` (2); both are compile-time macros |
| R4 | Underrun on long stalls (map load, RPCS3) | short click, then silence — never stale audio | zero-fill on starvation, `ps3audio_dev_stats()` counters, mixahead raise |
| R5 | Big-endian S16 from `ov_read` mismatched with what the mixer expects | loud noise instead of music | `ov_read(bigendian = isbigendian())` matches native-endian S16; verify with one music file first (§4.2) |
| R6 | Mixing on the main thread makes audio depend on frame rate | audio stops if `updateaudio` stops | AC calls it every frame; feeds the ring to the mixahead watermark. A worker thread would need a source snapshot (see §2.2 for the SPU plan) |
| R7 | 512 KB stack frame in `oggstream::stream()` (`sound.h:227`) | stack overflow on the PPU with music | Wave-2 engine fix (§4.4), not in this wave |
| R8 | Voice cap 128 < `soundchannels` max 1024 | `alGenSources` returns `AL_OUT_OF_MEMORY`; `sourcescheduler::init` stops adding sources and keeps working (`soundscheduler.cpp:44–49`) | graceful; raise `PS3AUDIO_MAX_SOURCES` if the measurement justifies it |
| R9 | Pan direction inverted relative to the game's yaw convention | left/right swapped | one cross-product in `listenerRight()`; check with a shot from the player's right on RPCS3 |
| R10 | AC's `SDL_LoadWAV_RW` fallback path | no WAV sounds (ogg unaffected) | replace with a ~60-line RIFF reader in Wave 2 if SDL RWops do not link |

---

## 8. Open items (Wave 2+)

1. **Compile with `ppu-gcc` + PSL1GHT headers, link into the PS3 client**, then
   run on RPCS3: first ○ confirm the port opens (log line), then a 440 Hz tone,
   then AC's music menu, then in-game sounds.
2. **On-console profiling** of `ps3audio_render()` with 16 and 128 voices (the
   host figure in §5 is not a PPU figure); decide PPU vs SPU from the numbers.
3. **Latency tuning** (§2.6) on real hardware, and confirmation that the pan
   direction (R9) and the `up = (0,0,-1)` convention are right in-game.
4. **`oggstream.cpp` fixes that belong to the engine, not the shim**: 512 KB
   stack buffer, SDL WAV fallback (§4.4–4.5). These are engine-source edits and
   were deliberately left out of this wave.
5. **Build wiring** (`build/Makefile.ps3`, `build/Makefile.host` — T06 owns
   those): add `-Isrc/ps3audio/include` and the two C files; drop `-lopenal`;
   do **not** add `-DPS3AUDIO_HOST_NULL` to a PS3 build.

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
