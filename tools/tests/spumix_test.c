/* spumix_test.c - R78 host gate for the SPU sound-effect mixer.

   Runs the same game-like scenarios twice through the real AL shim
   (src/ps3audio, null backend): mix mode 0 (the PPU mixer, mixSource) and mix
   mode 2 (the segment jobs mixed by spumix_kernel(), the SPU's own function,
   rendered on this thread).  The rendered rings must agree, and every segment
   record the builder made must pass the SPU's own validation.

   The two paths step through PCM differently (float fraction vs 0.32 fixed
   point), so samples are compared by RMS of the difference against the RMS of
   the signal, not bit for bit; source states and processed-buffer counts must
   match exactly at the end of each scenario.
*/
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "AL/al.h"
#include "AL/alc.h"
#include "ps3audio.h"

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
}

#define CAP_FRAMES (48000 * 6)
static short cap[2][CAP_FRAMES * 2];
static int capn[2];

static short *tone(int frames, int channels, int rate, double hz, double peak)
{
    short *p = (short *)malloc((size_t)frames * channels * sizeof(short));
    int i, c;
    for (i = 0; i < frames; i++)
        for (c = 0; c < channels; c++)
            p[i * channels + c] = (short)(peak * 32767.0 * sin(2.0 * 3.14159265358979 * (hz + c * 110.0) * i / rate));
    return p;
}

static void drain(int run, int frames)
{
    int got;
    if (capn[run] + frames > CAP_FRAMES) frames = CAP_FRAMES - capn[run];
    if (frames <= 0) return;
    got = ps3audio_dev_ring_read(cap[run] + capn[run] * 2, frames);
    capn[run] += got;
}

static int musicRate = 24000;
static ALCcontext *ctx;
static ALCdevice *dev;

static void frame(int run)
{
    /* 768 = 3 x 256: the feeder ate about one 60 Hz frame.  A multiple of 256
       keeps both modes rendering the same block boundaries, so a parameter
       change lands on the same sample in both and the outputs are comparable. */
    drain(run, 768);
    alcSuspendContext(ctx);
    alcProcessContext(ctx);        /* the mixer's one call per frame */
}

typedef struct { int state, processed, queued; } srcinfo;

/* scenario: returns the number of sources whose end state it reports */
static int scenario(int which, int run, srcinfo *info)
{
    ALuint src[24], buf[64];
    int i, n = 0, f;
    short *p;

    switch (which)
    {
    case 0: /* positional mono 22050 Hz, moving source, turning listener, pitch changes */
        alGenSources(1, src); alGenBuffers(1, buf);
        p = tone(22050 * 3, 1, 22050, 440.0, 0.5);
        alBufferData(buf[0], AL_FORMAT_MONO16, p, 22050 * 3 * 2, 22050); free(p);
        alSourcef(src[0], AL_REFERENCE_DISTANCE, 4.0f);
        alSourcef(src[0], AL_ROLLOFF_FACTOR, 1.0f);
        alSourcei(src[0], AL_BUFFER, (ALint)buf[0]);
        alSource3f(src[0], AL_POSITION, 10.0f, 0.0f, 0.0f);
        alSourcePlay(src[0]);
        for (f = 0; f < 200; f++)
        {
            float a = f * 0.05f, o[6] = { cosf(a), sinf(a), 0.0f, 0.0f, 0.0f, -1.0f };
            alListenerfv(AL_ORIENTATION, o);
            alSource3f(src[0], AL_POSITION, 10.0f - f * 0.1f, 5.0f * sinf(a), 0.0f);
            if (f == 60) alSourcef(src[0], AL_PITCH, 0.65f);
            if (f == 120) alSourcef(src[0], AL_PITCH, 1.9f);
            alSourcef(src[0], AL_GAIN, 0.5f + 0.4f * sinf(a * 0.7f));
            frame(run);
        }
        n = 1;
        break;

    case 1: /* streamed stereo music: queue 4, unqueue processed, refill, requeue */
    {
        int next = 0;
        alGenSources(1, src); alGenBuffers(4, buf);
        alSourcei(src[0], AL_SOURCE_RELATIVE, AL_TRUE);
        for (i = 0; i < 4; i++)
        {
            p = tone(musicRate / 10, 2, musicRate, 220.0 + 30.0 * next++, 0.4);
            alBufferData(buf[i], AL_FORMAT_STEREO16, p, musicRate / 10 * 4, musicRate); free(p);
        }
        alSourceQueueBuffers(src[0], 4, buf);
        alSourcePlay(src[0]);
        for (f = 0; f < 240; f++)
        {
            ALint processed = 0;
            alGetSourcei(src[0], AL_BUFFERS_PROCESSED, &processed);
            while (processed-- > 0)
            {
                ALuint b;
                alSourceUnqueueBuffers(src[0], 1, &b);
                p = tone(musicRate / 10, 2, musicRate, 220.0 + 30.0 * (next++ % 9), 0.4);
                alBufferData(b, AL_FORMAT_STEREO16, p, musicRate / 10 * 4, musicRate); free(p);
                alSourceQueueBuffers(src[0], 1, &b);
            }
            if (getenv("SPUMIX_DEBUG") && f < 12)
            {
                ALint st = 0, pr = 0, q = 0; ALfloat off = 0;
                alGetSourcei(src[0], AL_SOURCE_STATE, &st);
                alGetSourcei(src[0], AL_BUFFERS_PROCESSED, &pr);
                alGetSourcei(src[0], AL_BUFFERS_QUEUED, &q);
                alGetSourcef(src[0], AL_SEC_OFFSET, &off);
                printf("    run %d frame %d: state 0x%x processed %d queued %d offset %.5f\n", run, f, st, pr, q, off);
            }
            frame(run);
        }
        n = 1;
        break;
    }

    case 2: /* short looping buffers: 300 frames at 48 kHz, pitch 1.0 and 1.3, one stereo panned */
        alGenSources(3, src); alGenBuffers(2, buf);
        p = tone(300, 1, 48000, 480.0, 0.3);
        alBufferData(buf[0], AL_FORMAT_MONO16, p, 300 * 2, 48000); free(p);
        p = tone(300, 2, 48000, 320.0, 0.3);
        alBufferData(buf[1], AL_FORMAT_STEREO16, p, 300 * 4, 48000); free(p);
        for (i = 0; i < 3; i++)
        {
            alSourcei(src[i], AL_BUFFER, (ALint)buf[i == 2 ? 1 : 0]);
            alSourcei(src[i], AL_LOOPING, AL_TRUE);
            alSource3f(src[i], AL_POSITION, 3.0f * i - 3.0f, 2.0f, 0.0f);
        }
        alSourcef(src[1], AL_PITCH, 1.3f);
        for (i = 0; i < 3; i++) alSourcePlay(src[i]);
        for (f = 0; f < 120; f++) frame(run);
        n = 3;
        break;

    case 3: /* one-shots that end mid chunk, a restart, a rewind, a stop */
        alGenSources(2, src); alGenBuffers(2, buf);
        p = tone(5000, 1, 22050, 660.0, 0.6);
        alBufferData(buf[0], AL_FORMAT_MONO16, p, 5000 * 2, 22050); free(p);
        p = tone(7777, 1, 44100, 330.0, 0.6);
        alBufferData(buf[1], AL_FORMAT_MONO16, p, 7777 * 2, 44100); free(p);
        alSourcei(src[0], AL_BUFFER, (ALint)buf[0]);
        alSourcei(src[1], AL_BUFFER, (ALint)buf[1]);
        alSource3f(src[1], AL_POSITION, -6.0f, 1.0f, 0.0f);
        alSourcePlay(src[0]);
        for (f = 0; f < 150; f++)
        {
            if (f == 10 || f == 70) alSourcePlay(src[1]);
            if (f == 40) alSourcePlay(src[0]);
            if (f == 90) alSourceRewind(src[1]);
            if (f == 95) alSourcePlay(src[1]);
            if (f == 100) alSourceStop(src[0]);
            frame(run);
        }
        n = 2;
        break;

    case 4: /* a crowd: 20 sources, mixed rates and pitches, staggered starts */
        alGenSources(20, src); alGenBuffers(20, buf);
        for (i = 0; i < 20; i++)
        {
            int rate = (i % 3 == 0) ? 22050 : (i % 3 == 1) ? 44100 : 48000;
            int len = 2000 + i * 900;
            p = tone(len, 1, rate, 200.0 + 37.0 * i, 0.15);
            alBufferData(buf[i], AL_FORMAT_MONO16, p, len * 2, rate); free(p);
            alSourcei(src[i], AL_BUFFER, (ALint)buf[i]);
            alSourcef(src[i], AL_PITCH, 0.7f + 0.05f * i);
            alSource3f(src[i], AL_POSITION, (float)(i % 5) * 4.0f - 8.0f, (float)(i / 5) * 3.0f, 0.0f);
            if (i % 4 == 0) alSourcei(src[i], AL_LOOPING, AL_TRUE);
        }
        for (f = 0; f < 160; f++)
        {
            if (f < 20) alSourcePlay(src[f]);
            frame(run);
        }
        n = 20;
        break;

    case 5: /* a pathological 3-frame looping buffer at pitch 8: more segments than a job holds,
               so those pumps must fall back to the PPU mixer cleanly */
        alGenSources(1, src); alGenBuffers(1, buf);
        p = (short *)malloc(3 * sizeof(short));
        p[0] = 8000; p[1] = -4000; p[2] = 6000;
        alBufferData(buf[0], AL_FORMAT_MONO16, p, 3 * 2, 48000); free(p);
        alSourcei(src[0], AL_BUFFER, (ALint)buf[0]);
        alSourcei(src[0], AL_LOOPING, AL_TRUE);
        alSourcef(src[0], AL_PITCH, 8.0f);
        alSourcePlay(src[0]);
        for (f = 0; f < 60; f++) frame(run);
        n = 1;
        break;
    }

    for (i = 0; i < n; i++)
    {
        ALint st = 0, pr = 0, q = 0;
        alGetSourcei(src[i], AL_SOURCE_STATE, &st);
        alGetSourcei(src[i], AL_BUFFERS_PROCESSED, &pr);
        alGetSourcei(src[i], AL_BUFFERS_QUEUED, &q);
        info[i].state = st; info[i].processed = pr; info[i].queued = q;
    }
    return n;
}

static double rms(const short *a, int n)
{
    double s = 0.0; int i;
    for (i = 0; i < n; i++) s += (double)a[i] * a[i];
    return n ? sqrt(s / n) : 0.0;
}

int main(void)
{
    static const char *names[] = { "positional mono, moving, pitch changes", "streamed stereo music at 24000 Hz (queue/unqueue)",
                                   "short looping buffers", "one-shots, restart, rewind, stop",
                                   "20-source crowd", "3-frame loop at pitch 8 (fallback path)",
                                   "streamed stereo music at 44100 Hz (inexact step: energy check)" };
    int sc;

    for (sc = 0; sc < 7; sc++)
    {
        srcinfo info[2][24];
        int n[2], run, i, maxd = 0, nonsilent = 0;
        double dsum = 0.0, sig, drms;
        unsigned jobs = 0, segs = 0, ovf = 0, inval = 0, ppu = 0;
        char what[200];

        printf("\nscenario %d: %s\n", sc, names[sc]);
        musicRate = sc == 6 ? 44100 : 24000;
        for (run = 0; run < 2; run++)
        {
            dev = alcOpenDevice(NULL);
            ctx = alcCreateContext(dev, NULL);
            alcMakeContextCurrent(ctx);
            ps3audio_set_mixmode(run == 0 ? 0 : 2);
            capn[run] = 0;
            {
                unsigned j0, s0, o0, i0, p0;
                ps3audio_mixstats(&j0, &s0, &o0, &i0, &p0);
                n[run] = scenario(sc == 6 ? 1 : sc, run, info[run]);
                ps3audio_mixstats(&jobs, &segs, &ovf, &inval, &ppu);
                if (run == 1) { jobs -= j0; segs -= s0; ovf -= o0; inval -= i0; ppu -= p0; }
            }
            ps3audio_set_mixmode(0);
            alcMakeContextCurrent(NULL);
            alcDestroyContext(ctx);
            alcCloseDevice(dev);
        }

        check(capn[0] == capn[1] && capn[0] > 40000, "both modes rendered the same number of frames (> 0.8 s)");
        for (i = 0; i < capn[0] * 2 && i < capn[1] * 2; i++)
        {
            int d = cap[0][i] - cap[1][i];
            if (d < 0) d = -d;
            if (d > maxd) maxd = d;
            dsum += (double)d * d;
            if (cap[0][i]) nonsilent++;
        }
        for (i = 0; i < capn[0] * 2; i++)
            if (abs(cap[0][i] - cap[1][i]) > 64) { printf("  first large difference at sample %d (frame %d): %d vs %d\n", i, i / 2, cap[0][i], cap[1][i]); break; }
        sig = rms(cap[0], capn[0] * 2);
        drms = capn[0] ? sqrt(dsum / (capn[0] * 2)) : 0.0;
        printf("  signal rms %.1f, difference rms %.2f (%.3f%%), max %d; jobs %u segs %u ppu-pumps %u\n",
               sig, drms, sig > 0 ? 100.0 * drms / sig : 0.0, maxd, jobs, segs, ppu);
        check(nonsilent > capn[0] / 2, "the reference is mostly not silent");
        if (sc == 6)
        {
            /* the PPU mixer accumulates its fraction in float, the job path in exact fixed point, so at
               a 44100 Hz step (0.91875, not a binary fraction) they cross buffer ends a frame apart and
               the waveforms shift; the same audio must still come out: equal energy within 2 %, and the
               exact same buffer accounting (the state check below) */
            double sig2 = rms(cap[1], capn[1] * 2);
            snprintf(what, sizeof(what), "same energy within 2%% (%.1f vs %.1f)", sig, sig2);
            check(sig > 0 && fabs(sig2 - sig) <= 0.02 * sig, what);
        }
        else
        {
            snprintf(what, sizeof(what), "difference rms <= 1%% of signal rms (%.3f%%)", sig > 0 ? 100.0 * drms / sig : 0.0);
            check(sig > 0 && drms <= 0.01 * sig, what);
        }
        check(inval == 0, "every segment record passes the SPU's validation (spumix_seg_check)");
        check(ovf == 0, "no segment record overflow");
        if (sc == 5) check(ppu > 0, "the pathological buffer made those pumps fall back to the PPU mixer");
        else check(jobs > 0 && segs > 0 && ppu == 0, "mode 2 mixed through jobs, no PPU fallback pumps");
        {
            int same = n[0] == n[1];
            for (i = 0; same && i < n[0]; i++)
                same = info[0][i].state == info[1][i].state && info[0][i].processed == info[1][i].processed &&
                       info[0][i].queued == info[1][i].queued;
            check(same, "source states and processed/queued counts identical at the end");
        }
    }

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
