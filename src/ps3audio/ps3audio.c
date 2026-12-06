/* ps3audio.c - the OpenAL 1.1 subset AC uses, over cellAudio, with a PPU
   software mixer.

   What this file owns: the AL object tables (buffers, sources, listener), all
   al entry points and the alc context functions from AL/al.h and AL/alc.h, and the mixing math that
   turns them into S16 stereo 48 kHz in the ring buffer of ps3audio_device.c.
   No cellAudio symbol appears here - that is the whole point of the split, it
   is what lets the mixer build and run on the host with PS3AUDIO_HOST_NULL.

   Semantics captured from src/openal.cpp, src/oggstream.cpp,
   src/audiomanager.cpp (the audit table is docs/audio-port.md):

   - one device, one context, one listener; AC's AL_GAIN on the listener is the
     master volume (audiomanager::setlistenervol) and AL_ORIENTATION/AL_POSITION
     are updated every frame from camera1.
   - sources are world emitters: AL_POSITION, AL_VELOCITY (stored only - no
     doppler, see below), AL_GAIN, AL_PITCH, AL_REFERENCE_DISTANCE=4.0,
     AL_ROLLOFF_FACTOR=1.0, AL_SOURCE_RELATIVE (music), AL_LOOPING.
   - AL_INVERSE_DISTANCE_CLAMPED is the distance model AC selects.
   - streaming is alSourceQueueBuffers / alSourceUnqueueBuffers with
     AL_BUFFERS_QUEUED / AL_BUFFERS_PROCESSED, driven by oggstream::update().
   - AL_SEC_OFFSET set/get (location::secoffset, used to seek map sounds).

   Mixing techniques taken from vendor/samples/halo-ps3-port/spu/spu_mixer.c
   (its mix_run): per-output-frame linear interpolation between two sample
   frames, a `step_whole`/`step_fraction` pair so the resample step can be
   fractional (pitch and 22050->48000 both need it), and left/right gains that
   ramp by a constant per frame (ramp_left/ramp_right) so a moving source or a
   gain change cannot zipper. Reimplemented scalar on the PPU: the SPU version
   is vectorised and DMA-fed, which is the later optimisation, not this wave.

   Deliberate gaps, all safe for AC: no doppler (AC sets AL_VELOCITY but never
   relies on pitch shift from it), no AL_PAUSED transitions (AC never pauses),
   no capture, no EFX, no extension queries beyond ALC_ENUMERATION_EXT.
*/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(PS3AUDIO_HOST_NULL)
#include <unistd.h>   /* usleep() in the console bring-up self test */
#endif

#include "AL/al.h"
#include "AL/alc.h"
#include "ps3audio.h"

#if !defined(PS3AUDIO_HOST_NULL)
/* ps3audio_device.c: cellAudio blocks the feeder has consumed.  Declared here
   rather than in ps3audio.h because it exists only in the cellAudio build (the
   host null build has no feeder) and this file is the only consumer: the feeder
   thread itself must not printf (5.33 ms deadline, ps3 skill §6/§11 #6), so its
   counters are reported from this thread. */
extern unsigned ps3audio_dev_feeder_blocks(void);
#endif

#define OUT_RATE   ((float)PS3AUDIO_RATE)

/* PCM byte order - the one assumption the mixer makes about it.

   There is no conversion anywhere in this file: alBufferData() memcpy()s the
   caller's 16-bit samples into a `short` array and the mixer reads them back as
   `short`, so whatever order the producer used is the order that reaches
   cellAudio. The producers are ov_read() in src/openal.cpp / src/oggstream.cpp,
   both called with `bigendianp = isbigendian()`, i.e. native order - which is
   exactly what a `short` is. So the assumption is only "a 16-bit sample is a
   `short`", and it is checked here at compile time instead of surfacing as
   noise out of the speakers. See docs/audio-port.md sections 4.2-4.3. */
typedef char ps3audio_staticassert_s16_is_short[(sizeof(short) == 2 && sizeof(ALshort) == 2) ? 1 : -1];

/* ---- object tables ---- */

typedef struct
{
    ALuint  id;          /* 0 = slot free */
    short  *data;        /* S16, native endian, interleaved */
    int     frames;      /* sample frames */
    int     channels;    /* 1 or 2 */
    int     rate;        /* source rate in Hz */
} ps3_buffer;

typedef struct
{
    ALuint  id;          /* 0 = slot free */
    int     state;       /* AL_INITIAL / AL_PLAYING / AL_PAUSED / AL_STOPPED */
    int     sourceRelative;
    int     looping;
    ALfloat gain;
    ALfloat pitch;
    ALfloat refdist;
    ALfloat rolloff;
    ALfloat maxdist;
    ALfloat position[3];
    ALfloat velocity[3]; /* stored, not used: doppler is off */

    ALuint  queue[PS3AUDIO_QUEUE_MAX];
    int     qstart;      /* oldest queued */
    int     qcur;        /* playing */
    int     qend;        /* one past newest */
    int     frame;       /* frame position inside the current buffer */
    float   frac;        /* interpolation fraction, 0..1 */

    float   appliedL, appliedR; /* gains actually applied at the last frame */
    int     haveApplied;
    int     allProcessed;       /* stopped/rewound: every queued buffer counts as processed */
} ps3_source;

struct ALCdevice_struct
{
    int opened;
};

struct ALCcontext_struct
{
    int suspended;
};

static ps3_buffer buffers[PS3AUDIO_MAX_BUFFERS];
static ps3_source sources[PS3AUDIO_MAX_SOURCES];

static ALCdevice  theDevice;
static ALCcontext theContext;
static ALCcontext *currentContext;

static ALenum lastError = AL_NO_ERROR;
static ALenum distanceModel = AL_INVERSE_DISTANCE_CLAMPED;

static float listenerPosition[3] = { 0.0f, 0.0f, 0.0f };
static float listenerVelocity[3] = { 0.0f, 0.0f, 0.0f };
static float listenerOrientation[6] = { 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f };
static float listenerGain = 1.0f;

static ALuint nextSourceId = 1;
static ALuint nextBufferId = 1;

/* accumulator for one mixed block */
static float mixAccum[PS3AUDIO_BLOCK_FRAMES * 2];

static void setError(ALenum error)
{
    if(lastError == AL_NO_ERROR) lastError = error;
}

/* ---- lookups ---- */

static ps3_buffer *findBuffer(ALuint id)
{
    int i;
    if(!id) return NULL;
    for(i = 0; i < PS3AUDIO_MAX_BUFFERS; i++)
        if(buffers[i].id == id) return &buffers[i];
    return NULL;
}

static ps3_source *findSource(ALuint id)
{
    int i;
    if(!id) return NULL;
    for(i = 0; i < PS3AUDIO_MAX_SOURCES; i++)
        if(sources[i].id == id) return &sources[i];
    return NULL;
}

/* The queue is a RING of PS3AUDIO_QUEUE_MAX slots addressed by the monotonically
   increasing qstart/qcur/qend cursors: alSourceQueueBuffers() writes at
   qend % MAX, alSourceUnqueueBuffers() pops at qstart % MAX, and a stream longer
   than MAX buffers (oggstream::update() unqueues and requeues one chunk per
   processed buffer, for the whole length of the music track) pushes both cursors
   past MAX. Every access therefore masks, and queueValid() proves the cursors
   still describe a queue that is inside the array. */
#define QUEUE_SLOT(i) ((i) % PS3AUDIO_QUEUE_MAX)

static int queueValid(const ps3_source *s)
{
    return s->qstart >= 0 && s->qstart <= s->qcur && s->qcur <= s->qend &&
           s->qend - s->qstart <= PS3AUDIO_QUEUE_MAX;
}

static ps3_buffer *currentBuffer(ps3_source *s)
{
    if(!queueValid(s) || s->qcur >= s->qend) return NULL;
    return findBuffer(s->queue[QUEUE_SLOT(s->qcur)]);
}

static int queuedCount(ps3_source *s)
{
    return s->qend - s->qstart;
}

/* A buffer is processed once the mixer has consumed all of it. A stopped or
   rewound source has consumed everything it holds - that is what
   source::unqueueallbuffers() and oggstream::reset() rely on when they stop a
   source and then unqueue its whole queue. A source that never played has
   processed nothing. */
static int processedCount(ps3_source *s)
{
    if(s->allProcessed) return queuedCount(s);
    if(s->qcur <= s->qstart) return 0;
    return s->qcur - s->qstart;
}

/* ---- distance model ---- */

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* AC: alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED), reference distance 4.0,
   rolloff 1.0, max distance never set (so effectively unbounded). */
static float attenuation(float distance, const ps3_source *s)
{
    float ref = s->refdist, rolloff = s->rolloff, maxd = s->maxdist, d;

    if(ref <= 0.0f) ref = 1.0e-4f;
    if(maxd <= ref) maxd = ref + 1.0e-4f;
    if(distance < 0.0f) distance = 0.0f;

    switch(distanceModel)
    {
        case AL_INVERSE_DISTANCE:
            return ref / (ref + rolloff * (distance - ref));
        case AL_INVERSE_DISTANCE_CLAMPED:
            d = clampf(distance, ref, maxd);
            return ref / (ref + rolloff * (d - ref));
        case AL_LINEAR_DISTANCE:
            return 1.0f - rolloff * (distance - ref) / (maxd - ref);
        case AL_LINEAR_DISTANCE_CLAMPED:
            d = clampf(distance, ref, maxd);
            return 1.0f - rolloff * (d - ref) / (maxd - ref);
        case AL_EXPONENT_DISTANCE:
        case AL_EXPONENT_DISTANCE_CLAMPED:
            d = distanceModel == AL_EXPONENT_DISTANCE_CLAMPED ? clampf(distance, ref, maxd) : distance;
            if(d <= 0.0f) return 1.0f;
            return (float)pow((double)(d / ref), (double)(-rolloff));
        default:
            return 1.0f;
    }
}

/* Listener right vector = at x up. AC passes at = (cos(yaw), sin(yaw), 0) and
   up = (0, 0, -1) (audiomanager::updateaudio), which yields (-sin, cos, 0): the
   source to the player's right ends up in the right channel. */
static void listenerRight(float *right)
{
    const float *at = listenerOrientation, *up = listenerOrientation + 3;
    float x = at[1] * up[2] - at[2] * up[1];
    float y = at[2] * up[0] - at[0] * up[2];
    float z = at[0] * up[1] - at[1] * up[0];
    float len = sqrtf(x * x + y * y + z * z);

    if(len < 1.0e-6f)
    {
        right[0] = 1.0f;
        right[1] = 0.0f;
        right[2] = 0.0f;
        return;
    }
    right[0] = x / len;
    right[1] = y / len;
    right[2] = z / len;
}

static void sourceTargetGains(const ps3_source *s, const float *right, float *gl, float *gr)
{
    float g = s->gain * listenerGain;
    float pan = 0.0f;

    if(!s->sourceRelative)
    {
        float dx = s->position[0] - listenerPosition[0];
        float dy = s->position[1] - listenerPosition[1];
        float dz = s->position[2] - listenerPosition[2];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);

        g *= attenuation(d, s);
        if(d > 1.0e-6f) pan = clampf((dx * right[0] + dy * right[1] + dz * right[2]) / d, -1.0f, 1.0f);
    }

    if(g < 0.0f) g = 0.0f;

    /* constant-power pan: theta = (pan+1) * pi/4 */
    {
        float theta = (pan + 1.0f) * 0.7853981634f;
        *gl = g * cosf(theta);
        *gr = g * sinf(theta);
    }
}

/* ---- the mixer ---- */

static void setState(ps3_source *s, int state)
{
    if(s->state != state)
    {
        s->state = state;
        s->haveApplied = 0;
    }
}

/* the current buffer ran out: next queued buffer, loop, or stop */
static void advanceBuffer(ps3_source *s)
{
    s->frame = 0;
    s->frac = 0.0f;

    if(s->qcur + 1 < s->qend)
    {
        s->qcur++;
        return;
    }

    if(s->looping)
    {
        s->qcur = s->qstart; /* restart the queue (a static buffer is a queue of one) */
        return;
    }

    setState(s, AL_STOPPED);
    s->haveApplied = 0;
    s->allProcessed = 1;
}

/* Mixes one source into one block. Returns nothing: the source's own state
   (frame, frac, queue cursor, state) carries across blocks, the same way
   spu_mixer.c keeps a voice's index/fraction between chunks. */
static void mixSource(ps3_source *s, float *out, int frames)
{
    float targetL, targetR, gl, gr, rampL, rampR, right[3];
    int done = 0;

    listenerRight(right);
    sourceTargetGains(s, right, &targetL, &targetR);

    if(!s->haveApplied)
    {
        /* first block after play/seek: start at the target, no fade from zero */
        s->appliedL = targetL;
        s->appliedR = targetR;
        s->haveApplied = 1;
    }

    gl = s->appliedL;
    gr = s->appliedR;
    rampL = frames > 0 ? (targetL - gl) / (float)frames : 0.0f;
    rampR = frames > 0 ? (targetR - gr) / (float)frames : 0.0f;

    while(done < frames && s->state == AL_PLAYING)
    {
        ps3_buffer *b = currentBuffer(s);
        float step, whole, fraction;
        const short *data;
        int nframes, channels;

        if(!b)
        {
            setState(s, AL_STOPPED);
            s->allProcessed = 1;
            break;
        }

        step = s->pitch * (float)b->rate / OUT_RATE;
        if(!(step > 0.0f)) step = 1.0f;
        if(step > 16.0f) step = 16.0f;
        whole = (float)(int)step;
        fraction = step - whole;

        data = b->data;
        nframes = b->frames;
        channels = b->channels;

        while(done < frames && s->frame < nframes)
        {
            float aL, aR;

            if(channels == 1)
            {
                const float a = (float)data[s->frame];
                const float next = (s->frame + 1 < nframes) ? (float)data[s->frame + 1] : a;

                aL = aR = a + (next - a) * s->frac;
            }
            else
            {
                const int i = s->frame * 2;
                const int j = (s->frame + 1 < nframes) ? i + 2 : i;
                const float l = (float)data[i], r = (float)data[i + 1];
                const float l2 = (float)data[j], r2 = (float)data[j + 1];

                aL = l + (l2 - l) * s->frac;
                aR = r + (r2 - r) * s->frac;

                if(!s->sourceRelative)
                {
                    /* a panned source has one direction: a stereo buffer bound to
                       one is summed, the only reading of AC's data that keeps a
                       moving edge audible. Music is AL_SOURCE_RELATIVE, so it is
                       never touched by this. */
                    aL = aR = (aL + aR) * 0.5f;
                }
            }

            out[done * 2]     += aL * gl;
            out[done * 2 + 1] += aR * gr;

            gl += rampL;
            gr += rampR;

            s->frame += (int)whole;
            s->frac += fraction;
            if(s->frac >= 1.0f)
            {
                s->frac -= 1.0f;
                s->frame++;
            }
            done++;
        }

        if(s->frame >= nframes) advanceBuffer(s);
    }

    s->appliedL = gl;
    s->appliedR = gr;
}

static void mixInto(float *out, int frames)
{
    int i, s;

    for(i = 0; i < frames * 2; i++) out[i] = 0.0f;

    for(s = 0; s < PS3AUDIO_MAX_SOURCES; s++)
    {
        ps3_source *src = &sources[s];
        if(src->id && src->state == AL_PLAYING) mixSource(src, out, frames);
    }
}

static void clipToS16(const float *in, short *out, int samples)
{
    int i;

    for(i = 0; i < samples; i++)
    {
        float v = in[i];
        int iv;

        if(v > 32767.0f) v = 32767.0f;
        else if(v < -32768.0f) v = -32768.0f;

        iv = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
        out[i] = (short)iv;
    }
}

int ps3audio_render(int frames)
{
    int done = 0;
    int blocks = 0;

    if(frames <= 0) return 0;

    while(done < frames)
    {
        short *dst;
        int want = frames - done;
        int got;

        if(want > PS3AUDIO_BLOCK_FRAMES) want = PS3AUDIO_BLOCK_FRAMES;

        got = ps3audio_dev_ring_begin(&dst, want);
        if(got <= 0) break;

        mixInto(mixAccum, got);
        clipToS16(mixAccum, dst, got * 2);
        ps3audio_dev_ring_end(got);

        done += got;
        blocks++;
    }

    (void)blocks;
    return done;
}

void ps3audio_pump(void)
{
    int available = ps3audio_dev_ring_available();
    int need = PS3AUDIO_MIXAHEAD_FRAMES - available;
    int written = 0;

#ifndef PS3AUDIO_HOST_NULL
    static unsigned pumps;
    static int idleWarned;
#endif

    if(need > 0) written = ps3audio_render(need);

#ifndef PS3AUDIO_HOST_NULL
    /* Console-build counter (see PS3AUDIO_PUMP_LOG_EVERY in ps3audio.h): the
       mixer side of the TTY.log proof.  Only compiled into the cellAudio build
       so the host tests' output stays byte-identical.  The first pump always
       prints: it is the one the device setup itself triggers, and on RPCS3 it is
       the only one that happens until the client reaches its first frame. */
    pumps++;
    if(pumps == 1 || (pumps % PS3AUDIO_PUMP_LOG_EVERY) == 0)
    {
        unsigned silent = 0, partial = 0;
        int s, playing = 0;

        for(s = 0; s < PS3AUDIO_MAX_SOURCES; s++)
            if(sources[s].id && sources[s].state == AL_PLAYING) playing++;

        ps3audio_dev_stats(&silent, &partial);
        /* feeder blocks: the feeder itself may not printf (5.33 ms deadline,
           ps3 skill §6/§11 #6), so the mixer answers "is the cellAudio port
           really being clocked?" from its own thread instead.  Before W8-I this
           was the feeder's "first block written" / "N blocks consumed" line. */
        printf("audio: mixer: pump %u, %d sources playing, %d/%d frames mixed, ring %d/%d ahead, feeder blocks %u, silent %u short %u\n",
               (unsigned int)pumps, playing, written, need, available,
               PS3AUDIO_MIXAHEAD_FRAMES, ps3audio_dev_feeder_blocks(), silent, partial);

        /* An empty ring with every block silent means the mixer is not being
           pumped: the engine drives it from alcProcessContext() once per frame,
           so this is the signature of a client that has not reached its frame
           loop yet (or of a dead main thread).  Said once. */
        if(!idleWarned && ps3audio_dev_ring_available() == 0 && silent == pumps)
        {
            idleWarned = 1;
            printf("audio: mixer: ring has been empty for every pump so far - the engine is not calling alcProcessContext() yet\n");
        }
    }
#else
    (void)written;
#endif
}

#if !defined(PS3AUDIO_HOST_NULL) && !defined(PS3AUDIO_NO_SELFTEST)
/* ---- console bring-up self test -----------------------------------------

   The mixer is driven by the engine's frame loop (audiomanager::updateaudio()
   -> alcProcessContext() -> ps3audio_pump()), so on a boot that never reaches
   its first frame there is nothing to hear and no proof that the last leg -
   S16 ring -> feeder S16->f32 -> cellAudio port - works.  This plays one tone
   through exactly that path during device setup: a real AL buffer and source,
   the mixer's 22050 -> 48000 resample, the ring, the feeder thread.  It also
   proves cellAudio really consumes non-silent blocks (the feeder's `silent`
   counter stops growing while it runs).

   Console build only, and only a bring-up aid: define PS3AUDIO_NO_SELFTEST to
   compile it out (a shipping build wants it out), PS3AUDIO_SELFTEST_MS to change
   the length.  The host build never sees it. */
#if !defined(PS3AUDIO_SELFTEST_MS) || (PS3AUDIO_SELFTEST_MS + 0) <= 0
#define PS3AUDIO_SELFTEST_MS 600
#endif
#define SELFTEST_RATE 22050 /* AC's shipped media rate: the resampler is the normal path */

static void selftestTone(void)
{
    ALuint buffer = 0, source = 0;
    short *pcm;
    int i, frames, pumps = 0, rendered = 0;
    unsigned silent0 = 0, partial0 = 0, silent1 = 0, partial1 = 0;

    frames = SELFTEST_RATE * PS3AUDIO_SELFTEST_MS / 1000;
    pcm = (short *)malloc((size_t)frames * sizeof(short));
    if(!pcm) return;

    for(i = 0; i < frames; i++)
    {
        /* 10 ms fade in/out so the tone itself cannot click */
        const int fade = SELFTEST_RATE / 100;
        float env = 1.0f;
        float t = (float)i / (float)SELFTEST_RATE;

        if(i < fade) env = (float)i / (float)fade;
        else if(i > frames - fade) env = (float)(frames - i) / (float)fade;

        pcm[i] = (short)(8000.0f * env * sinf(6.28318530f * 440.0f * t));
    }

    alGenBuffers(1, &buffer);
    alGenSources(1, &source);
    if(!buffer || !source)
    {
        free(pcm);
        return;
    }

    alBufferData(buffer, AL_FORMAT_MONO16, pcm, frames * (int)sizeof(short), SELFTEST_RATE);
    free(pcm);                                   /* alBufferData copies */

    alSourcei(source, AL_SOURCE_RELATIVE, AL_TRUE);
    alSourcef(source, AL_GAIN, 0.5f);
    alSourcei(source, AL_BUFFER, (ALint)buffer);

    ps3audio_dev_stats(&silent0, &partial0);
    alSourcePlay(source);

    printf("audio: selftest: %d ms 440 Hz tone, %d frames mono %d Hz -> mixer -> feeder\n",
           PS3AUDIO_SELFTEST_MS, frames, SELFTEST_RATE);

    /* 20 ms per pump with the tone's length plus a fade tail: the feeder
       consumes in real time, so this is a real playback, not a loopback. */
    for(i = 0; i < PS3AUDIO_SELFTEST_MS / 10 + 20; i++)
    {
        int before = ps3audio_dev_ring_available();
        ps3audio_pump();                          /* the frame loop's own call */
        rendered += ps3audio_dev_ring_available() - before;
        pumps++;
        usleep(10 * 1000);
    }

    alSourceStop(source);
    alSourcei(source, AL_BUFFER, 0);
    alDeleteSources(1, &source);
    alDeleteBuffers(1, &buffer);

    ps3audio_dev_stats(&silent1, &partial1);
    if(rendered < 0) rendered = 0;
    printf("audio: selftest: done, %d pumps rendered %d frames; feeder silent %u->%u short %u->%u\n",
           pumps, rendered, silent0, silent1, partial0, partial1);
}
#endif /* !PS3AUDIO_HOST_NULL && !PS3AUDIO_NO_SELFTEST */

void ps3audio_shutdown(void)
{
    int i;

    for(i = 0; i < PS3AUDIO_MAX_SOURCES; i++)
    {
        if(sources[i].id)
        {
            sources[i].id = 0;
            sources[i].state = AL_INITIAL;
        }
    }

    for(i = 0; i < PS3AUDIO_MAX_BUFFERS; i++)
    {
        if(buffers[i].id)
        {
            free(buffers[i].data);
            buffers[i].data = NULL;
            buffers[i].id = 0;
        }
    }

    nextSourceId = nextBufferId = 1;
    listenerGain = 1.0f;
    distanceModel = AL_INVERSE_DISTANCE_CLAMPED;
    lastError = AL_NO_ERROR;
}

/* ---- AL: errors, strings, distance model ---- */

ALenum alGetError(void)
{
    ALenum error = lastError;
    lastError = AL_NO_ERROR;
    return error;
}

const ALchar *alGetString(ALenum param)
{
    switch(param)
    {
        case AL_VENDOR:     return (const ALchar *)"AC-PS3 (ps3audio over cellAudio)";
        case AL_VERSION:    return (const ALchar *)"1.1 (ps3audio subset)";
        case AL_RENDERER:   return (const ALchar *)"PS3 PPU software mixer -> cellAudio";
        case AL_EXTENSIONS: return (const ALchar *)"";
        default:
            setError(AL_INVALID_ENUM);
            return (const ALchar *)"";
    }
}

void alDistanceModel(ALenum value)
{
    switch(value)
    {
        case AL_NONE:
        case AL_INVERSE_DISTANCE:
        case AL_INVERSE_DISTANCE_CLAMPED:
        case AL_LINEAR_DISTANCE:
        case AL_LINEAR_DISTANCE_CLAMPED:
        case AL_EXPONENT_DISTANCE:
        case AL_EXPONENT_DISTANCE_CLAMPED:
            distanceModel = value;
            break;
        default:
            setError(AL_INVALID_VALUE);
            break;
    }
}

/* ---- AL: buffers ---- */

void alGenBuffers(ALsizei n, ALuint *ids)
{
    int i, k;

    if(n < 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    for(k = 0; k < (int)n; k++)
    {
        int slot = -1;

        for(i = 0; i < PS3AUDIO_MAX_BUFFERS; i++)
        {
            if(!buffers[i].id)
            {
                slot = i;
                break;
            }
        }

        if(slot < 0)
        {
            setError(AL_OUT_OF_MEMORY);
            return;
        }

        memset(&buffers[slot], 0, sizeof(buffers[slot]));
        buffers[slot].id = nextBufferId++;
        ids[k] = buffers[slot].id;
    }
}

void alDeleteBuffers(ALsizei n, const ALuint *ids)
{
    int k;

    if(n < 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    for(k = 0; k < (int)n; k++)
    {
        ps3_buffer *b = findBuffer(ids[k]);

        if(!b)
        {
            setError(AL_INVALID_NAME);
            continue;
        }

        free(b->data);
        memset(b, 0, sizeof(*b));
    }
}

ALboolean alIsBuffer(ALuint buffer)
{
    return findBuffer(buffer) ? AL_TRUE : AL_FALSE;
}

void alBufferData(ALuint buffer, ALenum format, const ALvoid *data, ALsizei size, ALsizei freq)
{
    ps3_buffer *b = findBuffer(buffer);
    int channels, bits, frames, i;
    short *dst;
    const unsigned char *src = (const unsigned char *)data;

    if(!b)
    {
        setError(AL_INVALID_NAME);
        return;
    }
    if(!data || size <= 0 || freq <= 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    switch(format)
    {
        case AL_FORMAT_MONO8:    channels = 1; bits = 8;  break;
        case AL_FORMAT_MONO16:   channels = 1; bits = 16; break;
        case AL_FORMAT_STEREO8:  channels = 2; bits = 8;  break;
        case AL_FORMAT_STEREO16: channels = 2; bits = 16; break;
        default:
            setError(AL_INVALID_ENUM);
            return;
    }

    frames = size / (channels * (bits / 8));
    if(frames <= 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    dst = (short *)malloc((size_t)frames * channels * sizeof(short));
    if(!dst)
    {
        setError(AL_OUT_OF_MEMORY);
        return;
    }

    /* The mixer reads S16 only, so 8-bit formats are widened here once, at
       load/queue time instead of per playback frame. S16 and the 8-bit forms
       are native-endian, as OpenAL specifies - ov_read() in openal.cpp and
       oggstream.cpp already asks for the platform byte order. */
    for(i = 0; i < frames * channels; i++)
    {
        if(bits == 16)
        {
            short v;
            memcpy(&v, src + (size_t)i * 2, sizeof(v));
            dst[i] = v;
        }
        else dst[i] = (short)(((int)(signed char)src[i]) << 8); /* AL_FORMAT_*8 is signed */
    }

    free(b->data);
    b->data = dst;
    b->frames = frames;
    b->channels = channels;
    b->rate = (int)freq;
}

/* ---- AL: sources ---- */

void alGenSources(ALsizei n, ALuint *ids)
{
    int k, i;

    if(n < 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    for(k = 0; k < (int)n; k++)
    {
        int slot = -1;

        for(i = 0; i < PS3AUDIO_MAX_SOURCES; i++)
        {
            if(!sources[i].id)
            {
                slot = i;
                break;
            }
        }

        if(slot < 0)
        {
            setError(AL_OUT_OF_MEMORY);
            return;
        }

        memset(&sources[slot], 0, sizeof(sources[slot]));
        sources[slot].id = nextSourceId++;
        sources[slot].state = AL_INITIAL;
        sources[slot].gain = 1.0f;
        sources[slot].pitch = 1.0f;
        sources[slot].refdist = 1.0f;         /* OpenAL default */
        sources[slot].rolloff = 1.0f;
        sources[slot].maxdist = 1.0e30f;      /* "unbounded", OpenAL default is FLT_MAX */
        ids[k] = sources[slot].id;
    }
}

void alDeleteSources(ALsizei n, const ALuint *ids)
{
    int k;

    if(n < 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    for(k = 0; k < (int)n; k++)
    {
        ps3_source *s = findSource(ids[k]);

        if(!s)
        {
            setError(AL_INVALID_NAME);
            continue;
        }

        memset(s, 0, sizeof(*s));
    }
}

ALboolean alIsSource(ALuint source)
{
    return findSource(source) ? AL_TRUE : AL_FALSE;
}

static void clearQueue(ps3_source *s)
{
    s->qstart = s->qcur = s->qend = 0;
    s->frame = 0;
    s->frac = 0.0f;
    s->allProcessed = 0;
}

static void stopSource(ps3_source *s)
{
    setState(s, AL_STOPPED);
    s->frame = 0;
    s->frac = 0.0f;
    s->qcur = s->qstart;
    s->allProcessed = 1;
}

void alSourcei(ALuint source, ALenum param, ALint value)
{
    ps3_source *s = findSource(source);

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }

    switch(param)
    {
        case AL_SOURCE_RELATIVE:
            s->sourceRelative = value ? 1 : 0;
            break;

        case AL_LOOPING:
            s->looping = value ? 1 : 0;
            break;

        case AL_BUFFER:
        {
            ALuint id = (ALuint)value;

            if(s->state == AL_PLAYING)
            {
                /* OpenAL forbids rebinding a playing source; AC always stops
                   first (source::unlock/reset, oggstream::reset). */
                setError(AL_INVALID_OPERATION);
                break;
            }
            if(id && !findBuffer(id))
            {
                setError(AL_INVALID_NAME);
                break;
            }

            clearQueue(s);
            setState(s, AL_INITIAL);
            if(id)
            {
                s->queue[QUEUE_SLOT(s->qend)] = id;
                s->qend = 1;
            }
            break;
        }

        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alSourcef(ALuint source, ALenum param, ALfloat value)
{
    ps3_source *s = findSource(source);

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }

    switch(param)
    {
        case AL_GAIN:
            s->gain = value < 0.0f ? 0.0f : value;
            break;
        case AL_PITCH:
            s->pitch = value <= 0.0f ? 1.0f : value;
            break;
        case AL_REFERENCE_DISTANCE:
            s->refdist = value;
            break;
        case AL_ROLLOFF_FACTOR:
            s->rolloff = value < 0.0f ? 0.0f : value;
            break;
        case AL_MAX_DISTANCE:
            s->maxdist = value;
            break;
        case AL_SEC_OFFSET:
        case AL_SAMPLE_OFFSET:
        {
            ps3_buffer *b = currentBuffer(s);
            int frame;

            if(!b) break;
            frame = param == AL_SEC_OFFSET ? (int)(value * (float)b->rate + 0.5f) : (int)value;
            if(frame < 0) frame = 0;
            if(frame >= b->frames) frame = b->frames - 1;
            s->frame = frame;
            s->frac = 0.0f;
            break;
        }
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alSource3f(ALuint source, ALenum param, ALfloat v1, ALfloat v2, ALfloat v3)
{
    ps3_source *s = findSource(source);

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }

    switch(param)
    {
        case AL_POSITION:
            s->position[0] = v1;
            s->position[1] = v2;
            s->position[2] = v3;
            break;
        case AL_VELOCITY:
            /* stored only: AC sets a velocity for every sound it plays (a
               bullet's, a jump's) but nothing reads a doppler shift. */
            s->velocity[0] = v1;
            s->velocity[1] = v2;
            s->velocity[2] = v3;
            break;
        case AL_DIRECTION:
            break;
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alGetSourcei(ALuint source, ALenum param, ALint *value)
{
    ps3_source *s = findSource(source);

    if(!value)
    {
        setError(AL_INVALID_VALUE);
        return;
    }
    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }

    switch(param)
    {
        case AL_SOURCE_STATE:      *value = s->state; break;
        case AL_BUFFERS_QUEUED:    *value = queuedCount(s); break;
        case AL_BUFFERS_PROCESSED: *value = processedCount(s); break;
        case AL_SOURCE_TYPE:
            *value = queuedCount(s) > 1 ? AL_STREAMING : (queuedCount(s) == 1 ? AL_STATIC : AL_UNDETERMINED);
            break;
        case AL_LOOPING:           *value = s->looping; break;
        case AL_SOURCE_RELATIVE:   *value = s->sourceRelative; break;
        case AL_BUFFER:            *value = (ALint)(queueValid(s) && s->qstart < s->qend
                                                 ? s->queue[QUEUE_SLOT(s->qstart)] : 0); break;
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alGetSourcef(ALuint source, ALenum param, ALfloat *value)
{
    ps3_source *s = findSource(source);

    if(!value)
    {
        setError(AL_INVALID_VALUE);
        return;
    }
    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }

    switch(param)
    {
        case AL_GAIN:  *value = s->gain; break;
        case AL_PITCH: *value = s->pitch; break;
        case AL_REFERENCE_DISTANCE: *value = s->refdist; break;
        case AL_ROLLOFF_FACTOR:     *value = s->rolloff; break;
        case AL_MAX_DISTANCE:       *value = s->maxdist; break;
        case AL_SEC_OFFSET:
        {
            ps3_buffer *b = currentBuffer(s);
            *value = (b && b->rate > 0) ? (ALfloat)s->frame / (ALfloat)b->rate : 0.0f;
            break;
        }
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alGetSourcefv(ALuint source, ALenum param, ALfloat *values)
{
    ps3_source *s = findSource(source);

    if(!values)
    {
        setError(AL_INVALID_VALUE);
        return;
    }
    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }

    switch(param)
    {
        case AL_POSITION:
            values[0] = s->position[0];
            values[1] = s->position[1];
            values[2] = s->position[2];
            break;
        case AL_VELOCITY:
            values[0] = s->velocity[0];
            values[1] = s->velocity[1];
            values[2] = s->velocity[2];
            break;
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alSourcePlay(ALuint source)
{
    ps3_source *s = findSource(source);

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }
    if(queuedCount(s) <= 0)
    {
        setError(AL_INVALID_OPERATION);
        return;
    }

    if(s->state != AL_PLAYING)
    {
        /* playing a stopped source restarts it (source::reset() relies on this
           for looping map sounds and for oggstream replay) */
        if(s->state == AL_STOPPED || s->state == AL_INITIAL)
        {
            s->qcur = s->qstart;
            s->frame = 0;
            s->frac = 0.0f;
        }
        s->haveApplied = 0;
    }

    s->allProcessed = 0;
    setState(s, AL_PLAYING);
    ps3audio_pump();
}

void alSourceStop(ALuint source)
{
    ps3_source *s = findSource(source);

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }
    stopSource(s);
}

void alSourceRewind(ALuint source)
{
    ps3_source *s = findSource(source);

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }
    stopSource(s);
    setState(s, AL_INITIAL);
}

void alSourceQueueBuffers(ALuint source, ALsizei n, const ALuint *ids)
{
    ps3_source *s = findSource(source);
    int k;

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }
    if(n < 0)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    for(k = 0; k < (int)n; k++)
    {
        if(!findBuffer(ids[k]))
        {
            setError(AL_INVALID_NAME);
            return;
        }
        if(s->qend - s->qstart >= PS3AUDIO_QUEUE_MAX)
        {
            setError(AL_OUT_OF_MEMORY);
            return;
        }
    }

    for(k = 0; k < (int)n; k++)
    {
        int slot = QUEUE_SLOT(s->qend); /* ring of queue slots */
        s->queue[slot] = ids[k];
        s->qend++;
    }
}

void alSourceUnqueueBuffers(ALuint source, ALsizei n, ALuint *ids)
{
    ps3_source *s = findSource(source);
    int k;

    if(!s)
    {
        setError(AL_INVALID_NAME);
        return;
    }
    if(n < 0 || !ids)
    {
        setError(AL_INVALID_VALUE);
        return;
    }
    if(processedCount(s) < (int)n)
    {
        /* AC only ever unqueues AL_BUFFERS_PROCESSED (oggstream::update) or the
           whole queue right after a stop (source::unqueueallbuffers). */
        setError(AL_INVALID_VALUE);
        return;
    }

    for(k = 0; k < (int)n; k++)
    {
        ids[k] = s->queue[QUEUE_SLOT(s->qstart)];
        s->qstart++;
        if(s->qcur < s->qstart) s->qcur = s->qstart;
    }
}

/* ---- AL: listener ---- */

void alListenerf(ALenum param, ALfloat value)
{
    switch(param)
    {
        case AL_GAIN:
            listenerGain = value < 0.0f ? 0.0f : value;
            break;
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

void alListenerfv(ALenum param, const ALfloat *values)
{
    if(!values)
    {
        setError(AL_INVALID_VALUE);
        return;
    }

    switch(param)
    {
        case AL_POSITION:
            listenerPosition[0] = values[0];
            listenerPosition[1] = values[1];
            listenerPosition[2] = values[2];
            break;
        case AL_VELOCITY:
            listenerVelocity[0] = values[0];
            listenerVelocity[1] = values[1];
            listenerVelocity[2] = values[2];
            break;
        case AL_ORIENTATION:
            /* AC passes { at[3], up[3] } as one six-float block
               (audiomanager::updateaudio: at, up) */
            listenerOrientation[0] = values[0];
            listenerOrientation[1] = values[1];
            listenerOrientation[2] = values[2];
            listenerOrientation[3] = values[3];
            listenerOrientation[4] = values[4];
            listenerOrientation[5] = values[5];
            break;
        default:
            setError(AL_INVALID_ENUM);
            break;
    }
}

/* ---- ALC ---- */

ALCdevice *alcOpenDevice(const ALCchar *devicename)
{
    if(devicename && devicename[0] && strcmp(devicename, "cellAudio") != 0)
    {
        /* Only one device exists on this platform; AC's "openaldevice" alias
           must name it or the sound subsystem reports failure instead of
           silently pretending to play. */
        return NULL;
    }
    if(!ps3audio_dev_open()) return NULL;

    theDevice.opened = 1;
    return &theDevice;
}

ALCboolean alcCloseDevice(ALCdevice *device)
{
    if(!device || device != &theDevice || !device->opened) return ALC_FALSE;

    ps3audio_shutdown();
    ps3audio_dev_close();
    device->opened = 0;
    currentContext = NULL;
    theContext.suspended = 0;
    return ALC_TRUE;
}

ALCcontext *alcCreateContext(ALCdevice *device, const ALCint *attrlist)
{
    (void)attrlist; /* no ALC_FREQUENCY/ALC_REFRESH on cellAudio: 48 kHz, 256-frame blocks */

    if(!device || device != &theDevice || !device->opened) return NULL;

    ps3audio_shutdown();
    theContext.suspended = 0;
    return &theContext;
}

ALCboolean alcMakeContextCurrent(ALCcontext *context)
{
    currentContext = context;
    if(context) context->suspended = 0;
    if(context) ps3audio_pump(); /* prime the ring before the first frame */

#if !defined(PS3AUDIO_HOST_NULL) && !defined(PS3AUDIO_NO_SELFTEST)
    /* The device is fully open at this point: prove the whole chain once
       (selftestTone()), so a boot whose frame loop never starts still shows the
       mixer and the feeder doing real work in TTY.log. */
    {
        static int selftestDone;
        if(context && !selftestDone)
        {
            selftestDone = 1;
            selftestTone();
        }
    }
#endif

    return ALC_TRUE;
}

void alcDestroyContext(ALCcontext *context)
{
    if(!context || context != &theContext) return;
    if(currentContext == context) currentContext = NULL;
    context->suspended = 0;
}

void alcSuspendContext(ALCcontext *context)
{
    /* AC brackets each frame's whole sound update with suspend/process
       (audiomanager::updateaudio), so that mixing cannot observe a source
       halfway through a batch of changes.

       Here the mixer only ever runs on the calling thread - the cellAudio
       feeder thread only copies a finished block out of the ring - so this
       flag is bookkeeping, not a lock: it records that the game is
       mid-update and no rendering commits inside the bracket. Mixing on the
       audio thread instead would need a per-source lock or a snapshot, and
       the references show it also misses the 5.3 ms block deadline. */
    if(context && context == &theContext) context->suspended = 1;
}

void alcProcessContext(ALCcontext *context)
{
    if(!context || context != &theContext) return;

    context->suspended = 0; /* the bracket closes: the frame's update is done */
    if(currentContext != context) return;

    /* render what the feeder consumed since last frame - the one place the
       mixer runs, once per frame, always ahead of the playback pointer */
    ps3audio_pump();
}

ALCboolean alcIsExtensionPresent(ALCdevice *device, const ALCchar *extname)
{
    (void)device;
    if(!extname) return ALC_FALSE;
    if(strcmp(extname, "ALC_ENUMERATION_EXT") == 0) return ALC_TRUE;
    return ALC_FALSE;
}

const ALCchar *alcGetString(ALCdevice *device, ALCenum param)
{
    (void)device;

    switch(param)
    {
        case ALC_DEVICE_SPECIFIER:
        case ALC_DEFAULT_DEVICE_SPECIFIER:
            /* a null-separated list terminated by an empty string: AC walks it
               with `for(c = devices; *c; c += strlen(c)+1)` */
            return (const ALCchar *)"cellAudio\0";
        case ALC_EXTENSIONS:
            return (const ALCchar *)"ALC_ENUMERATION_EXT";
        default:
            return (const ALCchar *)"";
    }
}
