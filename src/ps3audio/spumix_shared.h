/* spumix_shared.h - the SPU sound-effect mixer: job layout and mixing kernel.

   Included by three compilations: the SPU program (spu/spu_mixer.c, spu-gcc),
   the PPU glue and mixer (ps3audio_spu.c, ps3audio.c, ppu-gcc) and the host
   tests (gcc).  The kernel below is the ONLY code that turns PCM into mixed
   samples on the SPU path, and the PPU runs the very same function when it
   renders a job itself (spumix=2, the self test, and the recovery after an SPU
   failure), so the host tests exercise the SPU's arithmetic.

   Design rules, each one a lesson of the r44-r48 SPU music attempt
   (build-ps3-logs/w8p/r47/README.md, r48/README.md):

   1. The SPU only MIXES.  No codec runs on it (Tremor at ~100 % of realtime
      starved the 22 kHz track); a chunk is ~256 x voices multiply-adds, a few
      percent of one SPU.
   2. No heap, no sbrk, no malloc on the SPU.  Every Local Store buffer is a
      static array of a size fixed here, so LS use is known at link time and
      the build checks it (scripts/spu/build-spu-mixer.sh).  r46/r47 froze the
      console when Tremor's heap walked past its LS limit at run time.
   3. The SPU validates every field it is given before it uses it as an index
      or a DMA size; a bad record is skipped and counted, never trusted.
   4. The PPU never waits without a bound, and any failure (no start, self test
      mismatch, a job late, a bad record) terminates the SPU thread group and
      the PPU mixes from then on.  No audio is lost: the job's segments are
      self-contained, so the PPU renders whatever chunks the SPU did not.
   5. Per-chunk progress is published through the ring's own write counter, so
      the feeder sees each 256-frame chunk as soon as it is mixed.
*/
#ifndef SPUMIX_SHARED_H
#define SPUMIX_SHARED_H

#include <stdint.h>

#define SPUMIX_CHUNK_FRAMES 256     /* one cellAudio block                        */
#define SPUMIX_MAX_CHUNKS   8       /* 2048 frames = 42.7 ms per job at most       */
#define SPUMIX_MAX_SEGS     512     /* segment records per job                     */
#define SPUMIX_WIN_MAX      8192    /* bytes of PCM one segment may read (one DMA) */
#define SPUMIX_SEG_BATCH    64      /* segment records fetched per DMA             */
#define SPUMIX_DECREMENTER  79800   /* ~1 ms of SPU decrementer: bell poll sleep   */

#define SPUMIX_RUNNING 1u
#define SPUMIX_EXITED  2u

#define SPUMIX_JOB_TEST 0x0001u     /* self test: same work, scratch destination   */

/* Doorbell: the PPU stores head after lwsync; the SPU holds a reservation on
   this line (getllar), so the store wakes it. */
typedef struct __attribute__((aligned(128)))
{
    volatile uint32_t head;   /* jobs posted                                 */
    volatile uint32_t quit;   /* 1 = exit                                    */
    uint32_t pad[30];
} spumix_bell;

/* Echo: the SPU's state, put (fenced) to main memory after each job. */
typedef struct __attribute__((aligned(128)))
{
    volatile uint32_t state;     /* RUNNING / EXITED                           */
    volatile uint32_t tail;      /* jobs whose output is in main memory        */
    volatile uint32_t jobs;      /* jobs run                                   */
    volatile uint32_t chunks;    /* chunks mixed                               */
    volatile uint32_t segs;      /* segments mixed                             */
    volatile uint32_t bad;       /* records skipped because a field was invalid */
    volatile uint32_t last_bad;  /* code of the last invalid field              */
    volatile uint32_t polls;     /* bell polls that slept                       */
    volatile uint32_t ls_top;    /* highest LS address the image uses (static)  */
    volatile uint32_t stage;     /* where the SPU is (diagnostics)              */
    uint32_t pad[22];
} spumix_echo;

/* One job: up to SPUMIX_MAX_CHUNKS consecutive 256-frame chunks of the ring. */
typedef struct __attribute__((aligned(128)))
{
    uint64_t segs_ea;      /*   0 segment records, sorted by chunk           */
    uint64_t ring_ea;      /*   8 S16 ring (stereo frames)                   */
    uint64_t ringf_ea;     /*  16 float mirror of the ring                   */
    uint64_t write_ea;     /*  24 the ring's write counter (u32, 16-aligned)  */
    uint32_t seq;          /*  32 job number, echoed as tail                 */
    uint32_t nchunks;      /*  36 <= SPUMIX_MAX_CHUNKS                        */
    uint32_t nsegs;        /*  40 <= SPUMIX_MAX_SEGS                          */
    uint32_t flags;        /*  44 SPUMIX_JOB_*                               */
    uint32_t write_start;  /*  48 counter value of chunk 0 (multiple of 256) */
    uint32_t ring_frames;  /*  52 power of two, multiple of 256              */
    uint32_t pad[18];
} spumix_job;

/* One run of output frames from one source reading one PCM window. */
typedef struct __attribute__((aligned(16)))
{
    uint64_t src_ea;     /*  0 16-aligned address of the window              */
    uint32_t src_bytes;  /*  8 bytes to DMA: multiple of 16, <= WIN_MAX       */
    uint32_t src_skip;   /* 12 bytes from src_ea to the first frame (even)    */
    uint32_t chunk;      /* 16 chunk index within the job                    */
    uint32_t out_off;    /* 20 first output frame in the chunk               */
    uint32_t nout;       /* 24 output frames                                 */
    uint32_t channels;   /* 28 1 or 2                                        */
    uint32_t monosum;    /* 32 stereo PCM summed to mono (panned source)     */
    uint32_t valid;      /* 36 frames readable in the window (next-frame clamp) */
    uint32_t frac;       /* 40 start position fraction, 0.32 fixed point      */
    uint32_t step_whole; /* 44 step, integer part                            */
    uint32_t step_frac;  /* 48 step, 0.32 fraction                           */
    uint32_t pad0;       /* 52                                               */
    float    gl, gr;     /* 56 gains at the first frame                      */
    float    rl, rr;     /* 64 per-frame gain ramp                           */
    uint32_t pad1, pad2; /* 72                                               */
} spumix_seg;            /* 80 */

typedef char spumix_layout_bell[sizeof(spumix_bell) == 128 ? 1 : -1];
typedef char spumix_layout_echo[sizeof(spumix_echo) == 128 ? 1 : -1];
typedef char spumix_layout_job[sizeof(spumix_job) == 128 ? 1 : -1];
typedef char spumix_layout_seg[sizeof(spumix_seg) == 80 ? 1 : -1];

/* 0 when the record is safe to mix with a window of `have` bytes; otherwise a
   code naming the first bad field.  The SPU calls it on every record; the PPU
   builder never makes a record that fails it (the host test checks that). */
static inline uint32_t spumix_seg_check(const spumix_seg *s, uint32_t nchunks)
{
    uint32_t fb;
    if (s->chunk >= nchunks) return 1;
    if (s->nout == 0 || s->out_off >= SPUMIX_CHUNK_FRAMES ||
        s->nout > SPUMIX_CHUNK_FRAMES - s->out_off) return 2;
    if (s->channels != 1 && s->channels != 2) return 3;
    if ((s->src_ea & 15u) || (s->src_bytes & 15u) || s->src_bytes == 0 ||
        s->src_bytes > SPUMIX_WIN_MAX) return 4;
    if ((s->src_skip & 1u) || s->src_skip > 15u) return 5;
    fb = s->channels * 2u;
    if (s->valid == 0 || s->src_skip + s->valid * fb > s->src_bytes) return 6;
    return 0;
}

/* Mix one segment into a chunk accumulator (interleaved stereo float).
   `win` points at the segment's first frame.  Linear interpolation between a
   frame and the next, the next clamped to the last readable frame, exactly as
   the PPU mixer's mixSource() does at the end of a buffer.  The position is
   0.32 fixed point, so the PPU builder can compute where a segment ends with
   integer arithmetic and both sides agree on every frame index. */
static inline void spumix_kernel(float *acc, const short *win, const spumix_seg *s)
{
    float *o = acc + s->out_off * 2u;
    const uint32_t last = s->valid - 1u;
    const uint32_t sw = s->step_whole, sf = s->step_frac, n = s->nout;
    const float rl = s->rl, rr = s->rr;
    uint32_t f = 0, frac = s->frac, i;
    float gl = s->gl, gr = s->gr;

    if (s->channels == 1)
    {
        for (i = 0; i < n; i++)
        {
            uint32_t ff = f < last ? f : last, nf;
            float a = (float)win[ff];
            float nx = ff < last ? (float)win[ff + 1u] : a;
            float t = (float)(frac >> 8) * (1.0f / 16777216.0f);
            float v = a + (nx - a) * t;
            o[i * 2u]      += v * gl;
            o[i * 2u + 1u] += v * gr;
            gl += rl;
            gr += rr;
            nf = frac + sf;
            f += sw + (nf < frac ? 1u : 0u);
            frac = nf;
        }
    }
    else
    {
        for (i = 0; i < n; i++)
        {
            uint32_t ff = f < last ? f : last, nf;
            uint32_t a = ff * 2u, b = ff < last ? a + 2u : a;
            float t = (float)(frac >> 8) * (1.0f / 16777216.0f);
            float l = (float)win[a], r = (float)win[a + 1u];
            float vl = l + ((float)win[b] - l) * t;
            float vr = r + ((float)win[b + 1u] - r) * t;
            if (s->monosum) vl = vr = (vl + vr) * 0.5f;
            o[i * 2u]      += vl * gl;
            o[i * 2u + 1u] += vr * gr;
            gl += rl;
            gr += rr;
            nf = frac + sf;
            f += sw + (nf < frac ? 1u : 0u);
            frac = nf;
        }
    }
}

/* The accumulator to the ring's two formats, identical to the PPU mixer's
   clipToS16() + ps3audio_dev_ring_end()'s float mirror. */
static inline void spumix_clip(const float *acc, short *out16, float *outf, uint32_t samples)
{
    uint32_t i;
    for (i = 0; i < samples; i++)
    {
        float v = acc[i];
        int iv;
        if (v > 32767.0f) v = 32767.0f;
        else if (v < -32768.0f) v = -32768.0f;
        iv = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
        out16[i] = (short)iv;
        outf[i] = (float)(short)iv * (1.0f / 32768.0f);
    }
}

#endif /* SPUMIX_SHARED_H */
