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
#include "spumix_shared.h"
#if !defined(PS3AUDIO_HOST_NULL)
#include "ps3audio_spu.h"
#endif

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
    short  *data;        /* S16, native endian, interleaved; 16-byte aligned (R78) */
    void   *raw;         /* R78: the allocation; data + 32 bytes of slack are inside it */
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
static void quiesceJobs(void);   /* R78: wait for an SPU job before PCM is freed */
#if !defined(PS3AUDIO_HOST_NULL)
static void sndNotePlay(ps3_source *s);   /* R80: first/idle sound start log */
#endif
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

/* ---- R78: segment jobs (SPU mixer, and the same jobs rendered on the PPU) ----

   ps3audio_pump() in mix mode 1 or 2 does not mix samples itself.  For each
   256-frame chunk it walks every playing source exactly as mixSource() would
   (same gains, ramps, buffer advance, loop and stop rules) but only records
   runs of output frames ("segments", spumix_shared.h) and advances the source
   state with 0.32 fixed-point positions.  The segments are then mixed by
   spumix_kernel(): on an SPU in mode 1, on this thread in mode 2 (and in the
   recovery after an SPU failure).  Mode 0 is the pre-R78 mixer, untouched.

   A pump can always fall back to mixSource() for itself (a source with tiny
   buffers whose segment count could exceed the job's records): the source
   state is the same struct in both paths. */

#define SPUMIX_JOB_BOUND_US 20000u   /* a job is ~0.1-1 ms; 20 ms late = broken */

static int mixMode = 0;
static spumix_seg hostSegs[SPUMIX_MAX_SEGS];
static int jobInFlight;
#if !defined(PS3AUDIO_HOST_NULL)
static spumix_job curJob;
static unsigned long long jobKickUs;
static unsigned spuBadSeen;
#endif

static struct
{
    unsigned pumps, jobs, chunks, segs, segovf, oldPumps, alignRenders, fails, limited;
    unsigned totJobs, totSegs, totInvalid, totOld;
    unsigned long long mixUs, mixUsMax, waitUsMax;
    int ringMin;
} mst;

static unsigned fracToFixed(float f)
{
    double d = (double)f * 4294967296.0;
    if(!(d > 0.0)) return 0u;
    if(d >= 4294967295.0) return 0xffffffffu;
    return (unsigned)d;
}

static float sourceStep(const ps3_source *s, const ps3_buffer *b)
{
    float step = s->pitch * (float)b->rate / OUT_RATE;
    if(!(step > 0.0f)) step = 1.0f;
    if(step > 16.0f) step = 16.0f;
    return step;
}

/* upper bound of segments one source can need in one chunk (see the builder) */
static int segEstimate(ps3_source *s)
{
    int q, minFrames = 0x7fffffff, ch = 1;
    float step = 1.0f, wmax;
    ps3_buffer *b;

    if(!queueValid(s)) return 4;
    for(q = s->qstart; q < s->qend; q++)
    {
        b = findBuffer(s->queue[QUEUE_SLOT(q)]);
        if(!b) continue;
        if(b->frames < minFrames) minFrames = b->frames;
        if(b->channels > ch) ch = b->channels;
        if(sourceStep(s, b) > step) step = sourceStep(s, b);
    }
    if(minFrames == 0x7fffffff) return 4;
    wmax = (float)((SPUMIX_WIN_MAX - 16) / (ch * 2) - 3);
    return (int)((float)SPUMIX_CHUNK_FRAMES * step / (float)minFrames +
                 (float)SPUMIX_CHUNK_FRAMES * step / wmax) + 4;
}

/* mixSource() for one chunk, recording segments instead of mixing */
static void buildSource(ps3_source *s, unsigned chunk, spumix_seg *segs, int *ns, int cap)
{
    const int frames = SPUMIX_CHUNK_FRAMES;
    float targetL, targetR, gl, gr, rampL, rampR, right[3];
    int done = 0, guard = 0;

    listenerRight(right);
    sourceTargetGains(s, right, &targetL, &targetR);
    if(!s->haveApplied)
    {
        s->appliedL = targetL;
        s->appliedR = targetR;
        s->haveApplied = 1;
    }
    gl = s->appliedL;
    gr = s->appliedR;
    rampL = (targetL - gl) / (float)frames;
    rampR = (targetR - gr) / (float)frames;

    while(done < frames && s->state == AL_PLAYING && guard++ < 4096)
    {
        ps3_buffer *b = currentBuffer(s);
        unsigned long long step, pos, nend, n, ncap, end;
        unsigned f0, lastf, w, valid, ch, wmax;

        if(!b)
        {
            setState(s, AL_STOPPED);
            s->allProcessed = 1;
            break;
        }
        if(s->frame >= b->frames || s->frame < 0)
        {
            advanceBuffer(s);
            continue;
        }

        step = (unsigned long long)((double)sourceStep(s, b) * 4294967296.0 + 0.5);
        if(!step) step = 1;
        ch = (unsigned)b->channels;
        pos = ((unsigned long long)(unsigned)s->frame << 32) | fracToFixed(s->frac);
        end = (unsigned long long)(unsigned)b->frames << 32;

        nend = (end - pos + step - 1) / step;
        n = (unsigned long long)(frames - done);
        if(n > nend) n = nend;
        wmax = (SPUMIX_WIN_MAX - 16) / (ch * 2u);
        ncap = (((unsigned long long)(wmax - 2u) << 32) - (pos & 0xffffffffull)) / step + 1u;
        if(n > ncap) n = ncap;

        f0 = (unsigned)s->frame;
        lastf = (unsigned)((pos + (n - 1u) * step) >> 32);
        w = lastf - f0 + 2u;
        valid = w;
        if(valid > (unsigned)b->frames - f0) valid = (unsigned)b->frames - f0;

        if(*ns < cap)
        {
            spumix_seg *sg = &segs[(*ns)++];
            uintptr_t a = (uintptr_t)(b->data + (size_t)f0 * ch);
            memset(sg, 0, sizeof(*sg));
            sg->src_ea = (unsigned long long)(a & ~(uintptr_t)15);
            sg->src_skip = (unsigned)(a & 15u);
            sg->src_bytes = (sg->src_skip + valid * ch * 2u + 15u) & ~15u;
            sg->chunk = chunk;
            sg->out_off = (unsigned)done;
            sg->nout = (unsigned)n;
            sg->channels = ch;
            sg->monosum = (ch == 2 && !s->sourceRelative) ? 1u : 0u;
            sg->valid = valid;
            sg->frac = (unsigned)pos;
            sg->step_whole = (unsigned)(step >> 32);
            sg->step_frac = (unsigned)step;
            sg->gl = gl; sg->gr = gr; sg->rl = rampL; sg->rr = rampR;
        }
        else mst.segovf++;   /* never expected (segEstimate); these frames stay silent */

        gl += rampL * (float)n;
        gr += rampR * (float)n;
        pos += n * step;
        done += (int)n;
        s->frame = (int)(pos >> 32);
        s->frac = (float)((double)(unsigned)pos * (1.0 / 4294967296.0));
        if(s->frac >= 1.0f) s->frac = 0.99999994f;
        if(s->frame >= b->frames) advanceBuffer(s);
    }

    s->appliedL = gl;
    s->appliedR = gr;
}

/* render chunks [first, nchunks) of a job on this thread into the ring */
static void renderJobPPU(const spumix_job *j, const spumix_seg *segs, unsigned first)
{
    unsigned c;
    int i;

    for(c = first; c < j->nchunks; c++)
    {
        short *dst;
        int got;

        for(i = 0; i < SPUMIX_CHUNK_FRAMES * 2; i++) mixAccum[i] = 0.0f;
        for(i = 0; i < (int)j->nsegs; i++)
            if(segs[i].chunk != c) continue;
            else if(spumix_seg_check(&segs[i], j->nchunks)) mst.totInvalid++;
            else spumix_kernel(mixAccum, (const short *)(uintptr_t)(segs[i].src_ea + segs[i].src_skip), &segs[i]);
        got = ps3audio_dev_ring_begin(&dst, SPUMIX_CHUNK_FRAMES);
        if(got < SPUMIX_CHUNK_FRAMES) break;   /* cannot happen: space was checked at build */
        clipToS16(mixAccum, dst, SPUMIX_CHUNK_FRAMES * 2);
        ps3audio_dev_ring_end(SPUMIX_CHUNK_FRAMES);
    }
}

#if !defined(PS3AUDIO_HOST_NULL)
#ifndef ACPS3_RELEASE
extern void acps3_bootlogf(const char *fmt, ...);
#endif
extern unsigned long long acps3_microseconds(void);
extern int acps3_dbg_spumix;

/* the SPU failed: stop it, render what it did not, mix on the PPU from now on */
static void recoverJob(const char *why)
{
    short *r16; float *rf; volatile unsigned *wp; int rf_frames;
    unsigned done;

    spumix_fail(why);
    ps3audio_dev_ring_layout(&r16, &rf, &wp, &rf_frames);
    done = (*wp - curJob.write_start) / SPUMIX_CHUNK_FRAMES;
    if(done > curJob.nchunks) done = curJob.nchunks;
    renderJobPPU(&curJob, spumix_segbuf(), done);
    jobInFlight = 0;
    mixMode = 0;
    mst.fails++;
}

/* finish the job in flight; bounded by SPUMIX_JOB_BOUND_US from its kick */
static void collectJob(void)
{
    unsigned long long t0, el;
    unsigned budget;

    if(!jobInFlight) return;
    t0 = acps3_microseconds();
    el = t0 - jobKickUs;
    budget = el < SPUMIX_JOB_BOUND_US ? (unsigned)(SPUMIX_JOB_BOUND_US - el) : 0u;
    if(!spumix_done() && !spumix_wait(budget))
    {
        recoverJob("job-late");
        return;
    }
    {
        unsigned long long w = acps3_microseconds() - t0;
        if(w > mst.waitUsMax) mst.waitUsMax = w;
    }
    jobInFlight = 0;
    if(spumix_bad() != spuBadSeen)
    {
        spuBadSeen = spumix_bad();
        recoverJob("bad-record");   /* every chunk is in the ring; just stop trusting it */
    }
}
#else
static void collectJob(void) { }
#endif

/* before anything frees or rewrites PCM a job may still read */
static void quiesceJobs(void)
{
    if(jobInFlight) collectJob();
}

void ps3audio_set_mixmode(int mode)
{
    quiesceJobs();
#if defined(PS3AUDIO_HOST_NULL)
    if(mode == 1) mode = 2;   /* no SPU on the host: the same jobs on this thread */
#endif
    mixMode = mode;
}

int ps3audio_get_mixmode(void) { return mixMode; }

void ps3audio_mixstats(unsigned *jobs, unsigned *segs, unsigned *segovf, unsigned *invalid, unsigned *ppuPumps)
{
    *jobs = mst.totJobs; *segs = mst.totSegs; *segovf = mst.segovf; *invalid = mst.totInvalid; *ppuPumps = mst.totOld;
}

static void pumpJobs(int available)
{
    short *r16; float *rf; volatile unsigned *wp; int ringFrames;
    int need, chunks, est = 0, s, ns = 0, spaceChunks;
    unsigned c, misalign;
    spumix_seg *segs;
    spumix_job j;

    collectJob();
    if(mixMode == 0)   /* the collect failed over to the PPU mixer */
    {
        need = PS3AUDIO_MIXAHEAD_FRAMES - ps3audio_dev_ring_available();
        if(need > 0) ps3audio_render(need);
        return;
    }

    ps3audio_dev_ring_layout(&r16, &rf, &wp, &ringFrames);
    available = ps3audio_dev_ring_available();
    need = PS3AUDIO_MIXAHEAD_FRAMES - available;
    if(need <= 0) return;

    /* chunks must start on a 256-frame boundary of the ring */
    misalign = *wp & (SPUMIX_CHUNK_FRAMES - 1u);
    if(misalign)
    {
        ps3audio_render((int)(SPUMIX_CHUNK_FRAMES - misalign));
        mst.alignRenders++;
        need = PS3AUDIO_MIXAHEAD_FRAMES - ps3audio_dev_ring_available();
        if(need <= 0 || (*wp & (SPUMIX_CHUNK_FRAMES - 1u))) return;
    }

    for(s = 0; s < PS3AUDIO_MAX_SOURCES; s++)
        if(sources[s].id && sources[s].state == AL_PLAYING) est += segEstimate(&sources[s]);
    if(est > SPUMIX_MAX_SEGS)
    {
        ps3audio_render(need);   /* this pump only: the PPU mixer takes it */
        mst.oldPumps++;
        mst.totOld++;
        return;
    }

    chunks = (need + SPUMIX_CHUNK_FRAMES - 1) / SPUMIX_CHUNK_FRAMES;
    if(chunks > SPUMIX_MAX_CHUNKS) chunks = SPUMIX_MAX_CHUNKS;
    spaceChunks = ps3audio_dev_ring_space() / SPUMIX_CHUNK_FRAMES;
    if(chunks > spaceChunks) chunks = spaceChunks;
    if(est > 0 && chunks * est > SPUMIX_MAX_SEGS) { chunks = SPUMIX_MAX_SEGS / est; mst.limited++; }
    if(chunks <= 0) return;

#if !defined(PS3AUDIO_HOST_NULL)
    segs = mixMode == 1 ? spumix_segbuf() : hostSegs;
#else
    segs = hostSegs;
#endif
    for(c = 0; c < (unsigned)chunks; c++)
        for(s = 0; s < PS3AUDIO_MAX_SOURCES; s++)
            if(sources[s].id && sources[s].state == AL_PLAYING)
                buildSource(&sources[s], c, segs, &ns, SPUMIX_MAX_SEGS);

    memset(&j, 0, sizeof(j));
    j.segs_ea = (unsigned long long)(uintptr_t)segs;
    j.ring_ea = (unsigned long long)(uintptr_t)r16;
    j.ringf_ea = (unsigned long long)(uintptr_t)rf;
    j.write_ea = (unsigned long long)(uintptr_t)wp;
    j.nchunks = (unsigned)chunks;
    j.nsegs = (unsigned)ns;
    j.write_start = *wp;
    j.ring_frames = (unsigned)ringFrames;
    mst.jobs++;
    mst.chunks += (unsigned)chunks;
    mst.segs += (unsigned)ns;
    mst.totJobs++;
    mst.totSegs += (unsigned)ns;

#if !defined(PS3AUDIO_HOST_NULL)
    if(mixMode == 1)
    {
        curJob = j;
        jobKickUs = acps3_microseconds();
        spumix_post(&j);
        jobInFlight = 1;
        return;
    }
#endif
    renderJobPPU(&j, segs, 0);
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

#if !defined(PS3AUDIO_HOST_NULL)
    unsigned long long pumpT0 = acps3_microseconds();
#endif
    mst.pumps++;
    if(mst.pumps == 1 || available < mst.ringMin) mst.ringMin = available;
    if(mixMode != 0) pumpJobs(available);
    else if(need > 0) written = ps3audio_render(need);
#if !defined(PS3AUDIO_HOST_NULL)
    {
        unsigned long long us = acps3_microseconds() - pumpT0;
        mst.mixUs += us;
        if(us > mst.mixUsMax) mst.mixUsMax = us;
    }
    if(mst.pumps % 600u == 0u)
    {
        unsigned sl = 0, pa = 0, sj = 0, sc = 0, ss = 0, sb = 0;
        static unsigned slPrev, paPrev;
        ps3audio_dev_stats(&sl, &pa);
        spumix_counters(&sj, &sc, &ss, &sb);
        acps3_bootlogf("ACPS3-AUDIO n=600 mode=%d pump mean %.3fms max %.3fms | jobs %u chunks %u segs %u limited %u segovf %u ppu-pumps %u align %u wait max %.3fms | ring min %d | feeder silent +%u short +%u | spu jobs %u chunks %u segs %u bad %u fails %u\n",
                       mixMode, (double)mst.mixUs / 600.0 / 1000.0, (double)mst.mixUsMax / 1000.0,
                       mst.jobs, mst.chunks, mst.segs, mst.limited, mst.segovf, mst.oldPumps, mst.alignRenders,
                       (double)mst.waitUsMax / 1000.0, mst.ringMin, sl - slPrev, pa - paPrev, sj, sc, ss, sb, mst.fails);
        slPrev = sl; paPrev = pa;
        mst.mixUs = mst.mixUsMax = mst.waitUsMax = 0;
        mst.jobs = mst.chunks = mst.segs = mst.limited = mst.oldPumps = mst.alignRenders = 0;
        mst.ringMin = 0x7fffffff;
    }
#endif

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

    quiesceJobs();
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
            free(buffers[i].raw);
            buffers[i].raw = NULL;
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

        quiesceJobs();
        free(b->raw);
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
    void *raw;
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

    /* R78: 16-byte aligned with 32 bytes of slack after the samples, so an SPU
       window DMA (16-byte granules) never reads outside this allocation */
    raw = malloc((size_t)frames * channels * sizeof(short) + 48);
    dst = raw ? (short *)(((uintptr_t)raw + 15) & ~(uintptr_t)15) : NULL;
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

    quiesceJobs();
    free(b->raw);
    b->raw = raw;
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
#if !defined(PS3AUDIO_HOST_NULL)
    sndNotePlay(s);
#endif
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
#if !defined(PS3AUDIO_HOST_NULL)
    spumix_stop();
    mixMode = 0;
#endif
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
#if !defined(PS3AUDIO_HOST_NULL)
    /* R78: the SPU mixer (`spumix` in acps3-dbg.cfg: 1 = SPU, default; 0 = the
       PPU mixer as before; 2 = SPU jobs rendered on the PPU, for diagnosis) */
    {
        static int spumixTried;
        if(context && !spumixTried)
        {
            spumixTried = 1;
            if(acps3_dbg_spumix == 2) ps3audio_set_mixmode(2);
            else if(acps3_dbg_spumix == 1 && spumix_start()) ps3audio_set_mixmode(1);
            acps3_bootlogf("ACPS3-SPUMIX mode %d (cfg spumix=%d)\n", mixMode, acps3_dbg_spumix);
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

#if !defined(PS3AUDIO_HOST_NULL)
/* R80: "a brief freeze the first time a sound plays, and again after it has not
   played for a while" (the owner, r79).  Per buffer: when it was last started.  A start
   that is the buffer's first, or comes after more than 10 s idle, is logged with the
   frame it happened in and the frame after it (frame interval, ring level, pump
   time), so the log shows whether such starts line up with long frames or with an
   empty ring.  Frames longer than 50 ms are logged too.  Both capped per session. */
static unsigned long long sndLastPlay[PS3AUDIO_MAX_BUFFERS];
static struct { unsigned id; int frames, rate, ch; double idle; } sndEv[8];
static int sndNev, sndAfter, sndLines;
static unsigned long long sndPrevFrame, sndFrameNo;

volatile int acps3_snd_mark;   /* R81: read and cleared by rendergl.cpp's frame close (ACPS3-SNDF) */

static void sndNotePlay(ps3_source *s)
{
    ps3_buffer *b = currentBuffer(s);
    unsigned long long now = acps3_microseconds();
    int slot;
    if(!b) return;
    slot = (int)(b - buffers);
    if(slot < 0 || slot >= PS3AUDIO_MAX_BUFFERS) return;
    if((!sndLastPlay[slot] || now - sndLastPlay[slot] > 10000000ull) && sndNev < 8)
    {
        sndEv[sndNev].id = b->id; sndEv[sndNev].frames = b->frames;
        sndEv[sndNev].rate = b->rate; sndEv[sndNev].ch = b->channels;
        sndEv[sndNev].idle = sndLastPlay[slot] ? (double)(now - sndLastPlay[slot]) / 1e6 : -1.0;
        sndNev++;
        acps3_snd_mark = 1;
    }
    sndLastPlay[slot] = now;
}

static void sndFrameLog(unsigned long long pumpUs)
{
    unsigned long long now = acps3_microseconds();
    double frameMs = sndPrevFrame ? (double)(now - sndPrevFrame) / 1000.0 : 0.0;
    int ring = ps3audio_dev_ring_available(), i;
    unsigned sl = 0, pa = 0;
    sndPrevFrame = now;
    sndFrameNo++;
    if(sndLines >= 1500) { sndNev = 0; sndAfter = 0; return; }
    ps3audio_dev_stats(&sl, &pa);
    if(sndAfter)
    {
        acps3_bootlogf("ACPS3-SND after n=%llu frame=%.1fms ring=%d pump=%.2fms silent=%u\n", sndFrameNo, frameMs, ring, (double)pumpUs / 1000.0, sl);
        sndLines++;
        sndAfter = 0;
    }
    for(i = 0; i < sndNev; i++)
    {
        acps3_bootlogf("ACPS3-SND play n=%llu buf=%u frames=%d rate=%d ch=%d idle=%.1fs frame=%.1fms ring=%d pump=%.2fms silent=%u\n",
                       sndFrameNo, sndEv[i].id, sndEv[i].frames, sndEv[i].rate, sndEv[i].ch, sndEv[i].idle, frameMs, ring, (double)pumpUs / 1000.0, sl);
        sndLines++;
        sndAfter = 1;
    }
    sndNev = 0;
    if(frameMs > 50.0 && !sndAfter)
    {
        acps3_bootlogf("ACPS3-SND long n=%llu frame=%.1fms ring=%d pump=%.2fms silent=%u\n", sndFrameNo, frameMs, ring, (double)pumpUs / 1000.0, sl);
        sndLines++;
    }
}
#endif

void alcProcessContext(ALCcontext *context)
{
    if(!context || context != &theContext) return;

    context->suspended = 0; /* the bracket closes: the frame's update is done */
    if(currentContext != context) return;

    /* render what the feeder consumed since last frame - the one place the
       mixer runs, once per frame, always ahead of the playback pointer */
#if !defined(PS3AUDIO_HOST_NULL)
    {
        unsigned long long t0 = acps3_microseconds();
        ps3audio_pump();
        sndFrameLog(acps3_microseconds() - t0);
    }
#else
    ps3audio_pump();
#endif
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
