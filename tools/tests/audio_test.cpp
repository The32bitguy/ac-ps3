// audio_test.cpp - host test of the PS3 audio shim (src/ps3audio) with the
// null backend: no cellAudio, but the full mixer math runs and its S16 output
// is tapped out of the ring buffer the cellAudio feeder would drain on-console.
//
// Build & run, from the repo root:
//   tools/tests/audio_test.sh
// which compiles ps3audio.c and ps3audio_device.c with
//   gcc -std=c99 -Wall -Wextra -O2 -DPS3AUDIO_HOST_NULL
// links this file with g++ -std=c++03, and runs the binary. Build log and run
// output are pasted into docs/audio-port.md.
//
// Covers: device/context creation through the ALC entry points AC uses, a
// 440 Hz mono16 tone played through the mixer, the sample count and RMS of the
// rendered frames, inverse-distance attenuation with rolloff at distance 10,
// and the alSourceQueueBuffers/alSourceUnqueueBuffers streaming path with two
// buffers (what oggstream::update() does for music).

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "AL/al.h"
#include "AL/alc.h"
#include "ps3audio.h"

static int failures = 0;

static void check(bool ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if(!ok) failures++;
}

static void checkRange(double value, double lo, double hi, const char *what)
{
    bool ok = value >= lo && value <= hi;
    printf("  [%s] %s (got %.1f, want %.1f..%.1f)\n", ok ? "PASS" : "FAIL", what, value, lo, hi);
    if(!ok) failures++;
}

// ---- helpers ----

static const int TONE_FRAMES = 24000;   // 0.5 s at 48 kHz
static const int TONE_RATE = 48000;
static const double TONE_PEAK = 0.5;    // of full scale

// a 440 Hz mono16 sine, the fixture every case below plays
static short *makeTone(int frames, int rate, double hz, double peak)
{
    short *data = (short *)malloc(sizeof(short) * frames);
    int i;

    for(i = 0; i < frames; i++)
        data[i] = (short)(sin(2.0 * 3.14159265358979323846 * hz * (double)i / (double)rate) * peak * 32767.0);
    return data;
}

// drain whatever the mixer has rendered into the ring (the capture tap). This is
// the cellAudio feeder's own read: it must return every requested frame, across
// a ring wrap, or the feeder would pad a block with silence on every lap.
static int drain(short *dst, int maxframes)
{
    return ps3audio_dev_ring_read(dst, maxframes);
}

static double rmsOf(const short *pcm, int frames)
{
    double sum = 0.0;
    int i;

    for(i = 0; i < frames * 2; i++) sum += (double)pcm[i] * (double)pcm[i];
    return frames > 0 ? sqrt(sum / (double)(frames * 2)) : 0.0;
}

static int srcInt(ALuint source, ALenum param)
{
    ALint value = -12345;
    alGetSourcei(source, param, &value);
    return (int)value;
}

static int peakOf(const short *pcm, int frames)
{
    int peak = 0, i;

    for(i = 0; i < frames * 2; i++)
    {
        int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if(v > peak) peak = v;
    }
    return peak;
}

static int nonSilentSamples(const short *pcm, int frames)
{
    int n = 0, i;

    for(i = 0; i < frames * 2; i++) if(pcm[i] != 0) n++;
    return n;
}

// Plays a mono16 tone from a fresh source at `distance` along the listener's
// +y axis, renders BLOCKS 256-frame blocks, and returns the RMS of the last
// blocks (the first block is skipped: the mixer starts a source at its target
// gain, but a block boundary can still straddle a play request).
static double renderToneRms(double distance, int blocks, int *outFrames, short *out, int outMax)
{
    const int SKIP = 1;
    short *tone = makeTone(TONE_FRAMES, TONE_RATE, 440.0, TONE_PEAK);
    ALuint buffer = 0, source = 0;
    double rms = 0.0;
    int i, total = 0, rendered;

    alGenBuffers(1, &buffer);
    alBufferData(buffer, AL_FORMAT_MONO16, tone, (ALsizei)(sizeof(short) * TONE_FRAMES), TONE_RATE);
    alGenSources(1, &source);

    alSourcei(source, AL_BUFFER, (ALint)buffer);
    alSourcei(source, AL_LOOPING, AL_FALSE);
    alSourcei(source, AL_SOURCE_RELATIVE, AL_FALSE);
    alSourcef(source, AL_REFERENCE_DISTANCE, 4.0f); // src/openal.cpp: al_referencedistance/100
    alSourcef(source, AL_ROLLOFF_FACTOR, 1.0f);     // src/openal.cpp: al_rollofffactor/100
    alSourcef(source, AL_GAIN, 1.0f);
    alSourcef(source, AL_PITCH, 1.0f);
    alSource3f(source, AL_POSITION, 0.0f, (ALfloat)distance, 0.0f);
    alSource3f(source, AL_VELOCITY, 0.0f, 0.0f, 0.0f);

    drain(out, outMax); // start from an empty ring
    alSourcePlay(source);

    for(i = 0; i < blocks; i++)
    {
        rendered = ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
        total += rendered;
    }
    drain(out, outMax);

    *outFrames = total;
    if(total > SKIP * PS3AUDIO_BLOCK_FRAMES)
        rms = rmsOf(out + SKIP * PS3AUDIO_BLOCK_FRAMES * 2, total - SKIP * PS3AUDIO_BLOCK_FRAMES);

    alSourceStop(source);
    alDeleteSources(1, &source);
    alSourcei(source, AL_BUFFER, 0);
    alDeleteBuffers(1, &buffer);
    free(tone);
    return rms;
}

int main(void)
{
    ALCdevice *device;
    ALCcontext *context;
    const ALCchar *devices;
    short *capture;
    const int CAPTURE_MAX = 48000;
    int frames;

    capture = (short *)malloc(sizeof(short) * 2 * CAPTURE_MAX);
    memset(capture, 0, sizeof(short) * 2 * CAPTURE_MAX);

    printf("ps3audio host test (PS3AUDIO_HOST_NULL=%d)\n", ps3audio_host_null());

    // ---- 1. device / context, exactly as audiomanager::initsound() does ----
    printf("\n1. device + context (audiomanager::initsound)\n");

    check(alcIsExtensionPresent(NULL, "ALC_ENUMERATION_EXT") == ALC_TRUE,
          "alcIsExtensionPresent(NULL, ALC_ENUMERATION_EXT) == ALC_TRUE");

    devices = alcGetString(NULL, ALC_DEVICE_SPECIFIER);
    check(devices != NULL && devices[0] != '\0' && devices[strlen(devices) + 1] == '\0',
          "alcGetString(NULL, ALC_DEVICE_SPECIFIER) is a null-terminated device list");

    device = alcOpenDevice(NULL);
    check(device != NULL, "alcOpenDevice(NULL)");

    context = alcCreateContext(device, NULL);
    check(context != NULL, "alcCreateContext(device, NULL)");
    check(alcMakeContextCurrent(context) == ALC_TRUE, "alcMakeContextCurrent(context)");

    alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED);

    check(alGetString(AL_RENDERER) != NULL && alGetString(AL_RENDERER)[0] != '\0',
          "alGetString(AL_RENDERER) is non-empty");
    check(alGetError() == AL_NO_ERROR, "alGetError() == AL_NO_ERROR after setup");

    // listener: camera1 at the origin looking down +x, as AC's updateaudio sets it
    {
        ALfloat orientation[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f };
        ALfloat position[3] = { 0.0f, 0.0f, 0.0f };

        alListenerfv(AL_ORIENTATION, orientation);
        alListenerfv(AL_POSITION, position);
        alListenerf(AL_GAIN, 1.0f);
    }

    // ---- 2. a 440 Hz tone at the listener: sample count + RMS ----
    printf("\n2. 440 Hz mono16 tone at position (0,0,0)\n");
    {
        const int BLOCKS = 10;
        short *tone = makeTone(TONE_FRAMES, TONE_RATE, 440.0, TONE_PEAK);
        ALuint buffer = 0, source = 0;
        int rendered = 0, got, i;
        double rms, peak;
        int expectedFrames = BLOCKS * PS3AUDIO_BLOCK_FRAMES;

        alGenBuffers(1, &buffer);
        check(buffer != 0 && alIsBuffer(buffer) == AL_TRUE, "alGenBuffers/alIsBuffer");

        alBufferData(buffer, AL_FORMAT_MONO16, tone, (ALsizei)(sizeof(short) * TONE_FRAMES), TONE_RATE);
        check(alGetError() == AL_NO_ERROR, "alBufferData(MONO16, 48000)");

        alGenSources(1, &source);
        check(source != 0 && alIsSource(source) == AL_TRUE, "alGenSources/alIsSource");

        alSourcei(source, AL_BUFFER, (ALint)buffer);
        alSourcei(source, AL_LOOPING, AL_FALSE);
        alSourcef(source, AL_REFERENCE_DISTANCE, 4.0f);
        alSourcef(source, AL_ROLLOFF_FACTOR, 1.0f);
        alSourcef(source, AL_GAIN, 1.0f);
        alSource3f(source, AL_POSITION, 0.0f, 0.0f, 0.0f);
        alSourcePlay(source);

        check(srcInt(source, AL_SOURCE_STATE) == AL_PLAYING, "alGetSourcei(AL_SOURCE_STATE) == AL_PLAYING");

        drain(capture, CAPTURE_MAX);
        for(i = 0; i < BLOCKS; i++) rendered += ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
        got = drain(capture, CAPTURE_MAX);

        check(rendered == expectedFrames, "ps3audio_render() rendered the requested frames");
        check(got == expectedFrames, "the ring holds exactly one stereo pair per rendered frame");
        check(nonSilentSamples(capture, got) > got, "rendered PCM is non-silent");

        rms = rmsOf(capture, got);
        peak = (double)peakOf(capture, got);

        // 0.5 FS mono, constant-power pan at pan=0 -> 0.7071 per channel, so
        // RMS = 0.5*32767*0.7071/sqrt(2) = 8192 and peak = 11585.
        checkRange(rms, 7400.0, 9000.0, "RMS per channel of the centred tone");
        checkRange(peak, 10800.0, 12000.0, "peak per channel of the centred tone");
        check(peak < 32767, "no clipping at 0.5 FS");

        alSourceStop(source);
        check(srcInt(source, AL_SOURCE_STATE) == AL_STOPPED, "alSourceStop -> AL_STOPPED");

        alDeleteSources(1, &source);
        check(alIsSource(source) == AL_FALSE, "alDeleteSources/alIsSource");
        alDeleteBuffers(1, &buffer);
        check(alIsBuffer(buffer) == AL_FALSE, "alDeleteBuffers/alIsBuffer");
        free(tone);
    }

    // ---- 3. 22.05 kHz source: the resampler must keep the pitch ----
    printf("\n3. 22050 Hz buffer resampled to the 48 kHz port\n");
    {
        const int SRC_RATE = 22050;
        const int SRC_FRAMES = 11025; // 0.5 s
        short *tone = makeTone(SRC_FRAMES, SRC_RATE, 440.0, TONE_PEAK);
        ALuint buffer = 0, source = 0;
        double rms;
        int crossings = 0, i, rendered = 0;

        alGenBuffers(1, &buffer);
        alBufferData(buffer, AL_FORMAT_MONO16, tone, (ALsizei)(sizeof(short) * SRC_FRAMES), SRC_RATE);
        alGenSources(1, &source);
        alSourcei(source, AL_BUFFER, (ALint)buffer);
        alSourcei(source, AL_SOURCE_RELATIVE, AL_TRUE); // no attenuation, only the resampler
        alSourcePlay(source);

        drain(capture, CAPTURE_MAX);
        for(i = 0; i < 8; i++) rendered += ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
        drain(capture, CAPTURE_MAX);

        check(rendered == 8 * PS3AUDIO_BLOCK_FRAMES, "eight 256-frame blocks rendered");

        // 440 Hz over `rendered` frames at 48 kHz: 2 * 440 * rendered / 48000 crossings
        for(i = 1; i < rendered * 2; i += 2) // left channel only
        {
            // The first sample has no predecessor: reading capture[-1] here was a
            // one-short read into the malloc redzone (ASan: heap-buffer-overflow),
            // so the first iteration compares sample 0 with itself.
            int prev = i >= 2 ? i - 2 : 0;
            if((capture[prev] < 0 && capture[i] >= 0) || (capture[prev] >= 0 && capture[i] < 0)) crossings++;
        }

        rms = rmsOf(capture, rendered);
        printf("  %d zero crossings, RMS %.1f\n", crossings, rms);
        checkRange((double)crossings, 35.0, 40.0, "440 Hz kept through a 22050 -> 48000 resample");
        checkRange(rms, 7400.0, 9000.0, "resampled level matches the 48 kHz source");

        alSourceStop(source);
        alDeleteSources(1, &source);
        alDeleteBuffers(1, &buffer);
        free(tone);
    }

    // ---- 4. attenuation: same tone at distance 10 with rolloff 1.0 ----
    printf("\n4. inverse-distance-clamped attenuation at distance 10\n");
    {
        int nearFrames = 0, farFrames = 0;
        double nearRms, farRms, ratio;

        // distance 0: clamped to the reference distance 4.0 -> gain 1.0
        nearRms = renderToneRms(0.0, 6, &nearFrames, capture, CAPTURE_MAX);
        // distance 10, ref 4.0, rolloff 1.0 -> 4/(4+1*6) = 0.4
        farRms = renderToneRms(10.0, 6, &farFrames, capture, CAPTURE_MAX);

        ratio = nearRms > 0.0 ? farRms / nearRms : 0.0;

        printf("  near RMS %.1f, far RMS %.1f, ratio %.3f\n", nearRms, farRms, ratio);
        check(nearFrames == farFrames, "both renders used the same frame count");
        check(farRms < nearRms, "distance 10 is quieter than distance 0");
        checkRange(ratio, 0.36, 0.44, "gain ratio matches ref/(ref+rolloff*(d-ref)) = 0.4");
    }

    // ---- 5. streaming: two queued buffers, unqueue when processed ----
    printf("\n5. alSourceQueueBuffers / alSourceUnqueueBuffers streaming\n");
    {
        const int CHUNK = 1024; // 2 blocks per buffer at 48 kHz
        short *chunkA = makeTone(CHUNK, TONE_RATE, 440.0, TONE_PEAK);
        short *chunkB = makeTone(CHUNK, TONE_RATE, 660.0, TONE_PEAK);
        ALuint ids[2] = { 0, 0 }, source = 0, popped[2] = { 0, 0 };
        int i, rendered = 0;

        alGenBuffers(2, ids);
        alBufferData(ids[0], AL_FORMAT_MONO16, chunkA, (ALsizei)(sizeof(short) * CHUNK), TONE_RATE);
        alBufferData(ids[1], AL_FORMAT_MONO16, chunkB, (ALsizei)(sizeof(short) * CHUNK), TONE_RATE);

        alGenSources(1, &source);
        alSourcei(source, AL_SOURCE_RELATIVE, AL_TRUE); // the music path, oggstream::src
        alSource3f(source, AL_POSITION, 0.0f, 0.0f, 0.0f); // relative sources ignore it
        alSourceQueueBuffers(source, 2, ids);
        check(srcInt(source, AL_BUFFERS_QUEUED) == 2, "two buffers queued");
        check(srcInt(source, AL_BUFFERS_PROCESSED) == 0, "nothing processed before playing");

        drain(capture, CAPTURE_MAX);
        alSourcePlay(source);
        check(srcInt(source, AL_SOURCE_STATE) == AL_PLAYING, "streaming source is AL_PLAYING");

        // render both buffers exactly: 2 * CHUNK frames
        for(i = 0; i < (2 * CHUNK) / PS3AUDIO_BLOCK_FRAMES; i++)
            rendered += ps3audio_render(PS3AUDIO_BLOCK_FRAMES);

        check(rendered == 2 * CHUNK, "rendered both streaming buffers");
        check(srcInt(source, AL_BUFFERS_PROCESSED) == 2, "both buffers report as processed");
        check(srcInt(source, AL_SOURCE_STATE) == AL_STOPPED,
              "queue exhausted -> AL_STOPPED (oggstream::update refills or resets)");

        alSourceUnqueueBuffers(source, 2, popped);
        check(popped[0] == ids[0] && popped[1] == ids[1], "unqueue returns the buffers in queue order");
        check(srcInt(source, AL_BUFFERS_QUEUED) == 0, "queue is empty");

        // refill and requeue, the way oggstream::update feeds music
        alBufferData(popped[0], AL_FORMAT_MONO16, chunkA, (ALsizei)(sizeof(short) * CHUNK), TONE_RATE);
        alBufferData(popped[1], AL_FORMAT_MONO16, chunkB, (ALsizei)(sizeof(short) * CHUNK), TONE_RATE);
        alSourceQueueBuffers(source, 2, popped);
        check(srcInt(source, AL_BUFFERS_QUEUED) == 2, "refilled buffers requeued");

        alSourcePlay(source);
        drain(capture, CAPTURE_MAX);
        rendered = ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
        drain(capture, CAPTURE_MAX);
        check(rendered == PS3AUDIO_BLOCK_FRAMES && nonSilentSamples(capture, rendered) > rendered,
              "playback resumes after a refill");

        alSourceStop(source);
        alDeleteSources(1, &source);
        alDeleteBuffers(2, ids);
        free(chunkA);
        free(chunkB);
    }

    // ---- 6. alcProcessContext: the one place the mixer runs ----
    printf("\n6. alcProcessContext pumps the mixahead, alcSuspendContext brackets it\n");
    {
        short *tone = makeTone(TONE_FRAMES, TONE_RATE, 440.0, TONE_PEAK);
        ALuint buffer = 0, source = 0;

        alGenBuffers(1, &buffer);
        alBufferData(buffer, AL_FORMAT_MONO16, tone, (ALsizei)(sizeof(short) * TONE_FRAMES), TONE_RATE);
        alGenSources(1, &source);
        alSourcei(source, AL_BUFFER, (ALint)buffer);
        alSourcei(source, AL_LOOPING, AL_TRUE);
        alSourcef(source, AL_GAIN, 1.0f);
        alSource3f(source, AL_POSITION, 0.0f, 0.0f, 0.0f);
        alSourcePlay(source);

        drain(capture, CAPTURE_MAX);
        check(ps3audio_dev_ring_available() == 0, "nothing is rendered until the context is processed");

        // audiomanager::updateaudio: suspend -> touch every source -> process
        alcSuspendContext(context);
        alcProcessContext(context);
        check(ps3audio_dev_ring_available() == PS3AUDIO_MIXAHEAD_FRAMES,
              "alcProcessContext fills the ring to the mixahead");

        // a second frame that consumed nothing must not render: the mixahead is
        // a watermark, not a buffer to keep topping up
        alcSuspendContext(context);
        alcProcessContext(context);
        check(ps3audio_dev_ring_available() == PS3AUDIO_MIXAHEAD_FRAMES,
              "a frame that consumed nothing renders nothing");

        frames = drain(capture, CAPTURE_MAX);
        check(frames == PS3AUDIO_MIXAHEAD_FRAMES, "the pumped audio is readable from the ring");
        check(nonSilentSamples(capture, frames) > frames, "pumped audio is non-silent");
        check(ps3audio_dev_ring_available() == 0, "the ring is empty after the feeder drains it");

        alSourceStop(source);
        alDeleteSources(1, &source);
        alDeleteBuffers(1, &buffer);
        free(tone);
    }

    // ---- 7. the ring wraps: a block read must never come back short ----
    printf("\n7. ring wrap: block reads across the wrap boundary\n");
    {
        const int READ = 250;   // deliberately not a divisor of the 16384-frame ring
        const int ITER = 400;   // 100000 frames read, ~6 laps: every offset is hit
        short *tone = makeTone(TONE_FRAMES, TONE_RATE, 440.0, TONE_PEAK);
        ALuint buffer = 0, source = 0;
        int i, short_reads = 0, reads = 0;

        alGenBuffers(1, &buffer);
        alBufferData(buffer, AL_FORMAT_MONO16, tone, (ALsizei)(sizeof(short) * TONE_FRAMES), TONE_RATE);
        alGenSources(1, &source);
        alSourcei(source, AL_BUFFER, (ALint)buffer);
        alSourcei(source, AL_LOOPING, AL_TRUE);
        alSourcef(source, AL_GAIN, 0.25f);
        alSourcePlay(source);

        drain(capture, CAPTURE_MAX);

        // 250 frames out for every 256 rendered, so the read pointer drifts and
        // crosses the wrap at a different offset each lap. The feeder asks for a
        // whole 256-frame block this way: a read that stopped at the wrap would
        // come back short and the feeder would pad it with silence - a click per
        // ring lap, which is exactly the kind of bug that only shows up on
        // console after 341 ms of playback.
        for(i = 0; i < ITER; i++)
        {
            int rendered = ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
            int got = drain(capture, READ);

            if(rendered != PS3AUDIO_BLOCK_FRAMES) short_reads++;
            if(got != READ) short_reads++;
            reads += got;
        }

        printf("  %d reads of %d frames (%d frames, %d laps of %d)\n",
               ITER, READ, reads, (reads / PS3AUDIO_RING_FRAMES), PS3AUDIO_RING_FRAMES);
        check(short_reads == 0, "no read came back short across a wrap");
        check(reads == ITER * READ, "every requested frame was delivered");

        alSourceStop(source);
        drain(capture, CAPTURE_MAX);
        alDeleteSources(1, &source);
        alDeleteBuffers(1, &buffer);
        free(tone);
    }

    // ---- 8. security regression: a stream longer than the queue ring ----
    // The queue is a ring of PS3AUDIO_QUEUE_MAX (32) slots addressed by
    // monotonically increasing cursors, and oggstream::update() unqueues and
    // requeues one chunk per processed buffer for the whole length of a music
    // track, so qstart/qcur/qend pass 32 within seconds of playback. Every queue
    // access now masks; before the fix the mixer read queue[qcur] and
    // alGetSourcei(AL_BUFFER) read queue[qstart] unmasked, i.e. past the 32-entry
    // array (ASan: global-buffer-overflow) once 32 buffers had been consumed.
    printf("\n8. security regression: 40 queued buffers (queue ring wraps)\n");
    {
        const int CHUNK = PS3AUDIO_BLOCK_FRAMES;   // one block per buffer
        const int ROUNDS = 40;                     // > PS3AUDIO_QUEUE_MAX
        short *chunk = makeTone(CHUNK, TONE_RATE, 440.0, TONE_PEAK);
        ALuint ids[ROUNDS];
        ALuint source = 0;
        int i, unqueued = 0, badIds = 0, maxQueued = 0, rendered = 0;

        alGenBuffers(ROUNDS, ids);
        for(i = 0; i < ROUNDS; i++)
            alBufferData(ids[i], AL_FORMAT_MONO16, chunk, (ALsizei)(sizeof(short) * CHUNK), TONE_RATE);

        alGenSources(1, &source);
        alSourcei(source, AL_SOURCE_RELATIVE, AL_TRUE);

        // Fill the ring to its limit and prove the 33rd queue is refused, not
        // silently accepted (which is what would let a slot be overwritten while
        // it is still playing).
        alSourceQueueBuffers(source, PS3AUDIO_QUEUE_MAX, ids);
        check(srcInt(source, AL_BUFFERS_QUEUED) == PS3AUDIO_QUEUE_MAX,
              "PS3AUDIO_QUEUE_MAX buffers fill the queue");

        (void)alGetError();
        alSourceQueueBuffers(source, 1, &ids[PS3AUDIO_QUEUE_MAX]);
        check(alGetError() == AL_OUT_OF_MEMORY && srcInt(source, AL_BUFFERS_QUEUED) == PS3AUDIO_QUEUE_MAX,
              "the 33rd buffer is refused with AL_OUT_OF_MEMORY");

        alSourcePlay(source);
        drain(capture, CAPTURE_MAX);

        // Exactly oggstream::update(): render a block, take what was processed,
        // requeue it. One block per 256-frame buffer, so this consumes one buffer
        // per round and pushes both cursors past the ring size.
        for(i = 0; i < ROUNDS; i++)
        {
            ALuint popped = 0;
            int processed, queued, k, known = 0;

            rendered += ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
            drain(capture, CAPTURE_MAX);

            processed = srcInt(source, AL_BUFFERS_PROCESSED);
            if(processed > 0)
            {
                alSourceUnqueueBuffers(source, 1, &popped);
                for(k = 0; k < ROUNDS; k++)
                    if(ids[k] == popped) known = 1;
                if(!known) badIds++;
                else
                {
                    alSourceQueueBuffers(source, 1, &popped);
                    unqueued++;
                }
            }

            queued = srcInt(source, AL_BUFFERS_QUEUED);
            if(queued > maxQueued) maxQueued = queued;
            if(queued < 0 || queued > PS3AUDIO_QUEUE_MAX) badIds++;
        }

        printf("  %d rounds, %d buffers unqueued, %d frames rendered, %d queued at peak\n",
               ROUNDS, unqueued, rendered, maxQueued);
        check(unqueued >= ROUNDS - 1,
              "the stream kept moving: buffers were unqueued past the ring size");
        check(unqueued > PS3AUDIO_QUEUE_MAX,
              "more buffers were unqueued than the queue ring has slots (qstart > 32)");
        check(badIds == 0, "every unqueue returned a real buffer id (no out-of-queue read)");
        check(maxQueued <= PS3AUDIO_QUEUE_MAX, "the queue never reported more than it holds");
        check(srcInt(source, AL_SOURCE_STATE) == AL_PLAYING,
              "the stream is still AL_PLAYING after 40 buffers (no bogus buffer id)");

        // AL_BUFFER is the other unmasked read: it must answer with a queued
        // buffer, not with whatever follows the array in memory.
        {
            ALint head = -1;
            int k, known = 0;

            alGetSourcei(source, AL_BUFFER, &head);
            for(k = 0; k < ROUNDS; k++)
                if((ALint)ids[k] == head) known = 1;
            check(known, "alGetSourcei(AL_BUFFER) returns a buffer that is in the queue");
        }

        // AL_SEC_OFFSET walks the same masked cursor.
        {
            ALfloat offset = -1.0f;
            alGetSourcef(source, AL_SEC_OFFSET, &offset);
            check(offset >= 0.0f && offset < 1.0f,
                  "AL_SEC_OFFSET still resolves the current buffer after 40 unqueues");
        }

        // And the mixer is still producing audio: a wrong buffer id would have
        // stopped the source instead.
        drain(capture, CAPTURE_MAX);
        rendered = ps3audio_render(PS3AUDIO_BLOCK_FRAMES);
        {
            int frames = drain(capture, CAPTURE_MAX);
            check(nonSilentSamples(capture, frames) > frames,
                  "audio is still non-silent after 40 queued buffers");
        }

        alSourceStop(source);
        drain(capture, CAPTURE_MAX);
        alDeleteSources(1, &source);
        alDeleteBuffers(ROUNDS, ids);
        free(chunk);
    }

    // ---- 9. teardown, as audiomanager::soundcleanup() does ----
    printf("\n9. teardown (audiomanager::soundcleanup)\n");
    check(alcMakeContextCurrent(NULL) == ALC_TRUE, "alcMakeContextCurrent(NULL)");
    alcDestroyContext(context);
    check(alcCloseDevice(device) == ALC_TRUE, "alcCloseDevice(device)");

    free(capture);

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL TESTS PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
