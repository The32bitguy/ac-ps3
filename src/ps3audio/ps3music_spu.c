/* ps3music_spu.c -- the PPE side of the SPE music decoder (PS3 only).
 *
 * The problem this solves, with the numbers that were measured on hardware:
 * src/oggstream.cpp reads the music in BUFSIZE = 512 KB bites with ov_read(),
 * inside audiomanager::updateaudio() on the frame thread.  libvorbis takes
 * 86-92 ms for one such bite (ACPS3-HITW audio=~90ms, about 3 times a minute),
 * while the actual voice mixing is 0.1 ms.  One SPE decodes the same bytes in
 * whole chunks while the frame thread only copies PCM.
 *
 * Protocol (copied from vendor/samples/halo-ps3-port/src/ps3_spu.c and
 * build-ps3-logs/w8p/mayo/.../ps3gl_spu.c; the structures are in
 * src/ps3audio/spu/spu_music_shared.h):
 *
 *   PPE                                    SPE
 *   ---                                    ---
 *   fill jobs[posted & 3] (128 B)          poll the bell with mfc_getllar
 *   lwsync                                 job n = jobs[n-1 & 3]
 *   bell.head = posted + 1   ------------->  DMA the packet blob in (<= 16 KB)
 *                                            Tremor decodes into its LS output
 *                                            DMA <= 16 KB PCM out
 *   bounded (100 ms) wait on echo.tail <----  putf the job record, putf the echo
 *
 * No mailbox, no event queue: the bell is a cache line of ordinary memory and
 * `echo.tail` is the acknowledgement.  A job is 12-16 KB of PCM (about a
 * quarter second of music), never a per-frame round trip -- the ioq3 PS3 port
 * measured that per-frame SPU jobs cost more than they save.
 *
 * Decode-ahead: the SPE fills a ring of PCM_SLOTS x 16 KB in main memory, and
 * the frame thread only memcpy()s out of it.  ps3music_service() keeps the ring
 * topped up without blocking; ps3music_read() blocks (bounded) only when the
 * ring is empty, which is the starvation case.
 *
 * Fallback, because correctness comes before speed: if the bounded wait
 * expires, the SPE reports EXITED with jobs outstanding, or its Local Store
 * heap is nearly exhausted, the SPE is latched off for the rest of the run, the
 * group is terminated, and the PPE decodes the same packets with the same
 * decoder (music_pump.c).  A mid-stream fallback replays the stream from the
 * beginning without emitting PCM, so playback continues from the right place.
 */
#include "ps3music_spu.h"

#ifdef PS3

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ppu-types.h>
#include <sys/spu.h>
#include <lv2/spu.h>       /* sysSpuImageImport/Close (liblv2, not a syscall) */
#include <sys/systime.h>
#include <sys/thread.h>

#include "ps3platform.h"
#include "music_pump.h"

/* bin2s -a 64 names the symbol after the file: spu_music.elf -> spu_music_elf[]
 * (build/Makefile.ps3client embeds scripts/spu/build-spu-music.sh's output). */
extern const unsigned char spu_music_elf[];

#define JOB_TIMEOUT_MICROSECONDS   100000L  /* halo's bound: a job this slow is dead */
#define READ_TIMEOUT_MICROSECONDS  100000L  /* one starvation wait                   */
/* Upper bound for topping one mixer buffer up to the ring's worth of PCM.  Only
 * paid at the start of a stream (the ring is normally full by the time the
 * mixer asks), and it replaces a much worse failure: a starved OpenAL source
 * that stops the music for good. */
#define READ_FILL_MICROSECONDS     200000L
#define PCM_SLOTS      16                   /* ring depth, in jobs                   */
#define PCM_SLOT_BYTES SPU_MUSIC_OUT_MAX    /* 16 KB = 8 192 stereo frames           */
#define PCM_RING_BYTES ((size_t)PCM_SLOTS * PCM_SLOT_BYTES)
#define RING_HIGH_WATER (PCM_SLOTS - 4)     /* decode ahead to here                 */
#define MAX_POSTS_PER_SERVICE 2

#define PAGE_BYTES MO_MAX_PAGE
#define PKT_BYTES  MO_MAX_PACKET

struct ps3music {
    spu_music_bell  *bell;
    spu_music_echo  *echo;
    spu_music_job   *jobs;
    unsigned char   *blob;
    unsigned char   *pcm;

    music_pump       pump;
    ps3music_io      io;
    void            *ctx;
    unsigned char   *page;
    unsigned char   *pkt;

    unsigned posted;                 /* jobs committed to the bell          */
    unsigned consumed;               /* jobs whose PCM has been read out    */
    unsigned slot_have[PCM_SLOTS];   /* PCM bytes still unread in each slot */
    unsigned slot_off[PCM_SLOTS];    /* read offset inside the slot         */
    unsigned slot_len[PCM_SLOTS];    /* PCM bytes a job produced            */
    int      eof;                    /* the demuxer has no more packets     */
    int      flush_posted;           /* the final (empty) flush job is out   */
    int      eos_logged;             /* the end-of-stream line was written    */
    unsigned next_stat;              /* echo->jobs value for the next status   */

    int      spe;                    /* 1 = the SPE decodes this stream     */
    long     rate;
    int      channels;
};

/* ------------------------------------------------------------------ */
/* process-wide SPE bring-up                                          */
/* ------------------------------------------------------------------ */
static sysSpuImage image;
static sys_spu_group_t group;
static sys_spu_thread_t thread;
static int image_open, group_created, group_started;
static int spu_inited;
static int spu_latched_off;
static uint64_t tb_freq;

static uint64_t ticks_from_us(uint64_t us)
{
    if (!tb_freq) tb_freq = sysGetTimebaseFrequency();
    return tb_freq / 1000000ull * us;
}

static uint64_t now_ticks(void)
{
    return sysGetSystemTime();
}

static void lwsync_barrier(void)
{
    __asm__ __volatile__ ("lwsync" ::: "memory");
}

int ps3music_up(void)
{
    return group_started && !spu_latched_off;
}

int ps3music_init(void)
{
    s32 rc;

    if (spu_latched_off) return 0;
    if (!acps3_dbg_spu) return 0;
    if (!spu_inited)
    {
        /* one SPE for the music; no raw SPUs (ps3 skill §1: 6 are usable) */
        rc = sysSpuInitialize(1, 0);
        if (rc != 0)
        {
            acps3_bootlogf("ACPS3-SPU init sysSpuInitialize(1,0)=0x%08x -> PPE decode\n",
                           (unsigned)rc);
            spu_latched_off = 1;
            return 0;
        }
        spu_inited = 1;
    }
    if (!image_open)
    {
        rc = sysSpuImageImport(&image, spu_music_elf, 0);
        if (rc != 0)
        {
            acps3_bootlogf("ACPS3-SPU init sysSpuImageImport=0x%08x -> PPE decode\n",
                           (unsigned)rc);
            spu_latched_off = 1;
            return 0;
        }
        image_open = 1;
    }
    return 1;
}

void ps3music_shutdown(void)
{
    u32 cause = 0, status = 0;
    if (group_started)
    {
        sysSpuThreadGroupTerminate(group, 0);
        sysSpuThreadGroupJoin(group, &cause, &status);
        group_started = 0;
    }
    if (group_created)
    {
        sysSpuThreadGroupDestroy(group);
        group_created = 0;
    }
    if (image_open)
    {
        sysSpuImageClose(&image);
        image_open = 0;
    }
}

/* ------------------------------------------------------------------ */
/* failure: latch the SPE off, log what it was doing                  */
/* ------------------------------------------------------------------ */
static void music_spe_fail(ps3music *m, const char *reason)
{
    u32 cause = 0, status = 0;
    acps3_bootlogf("ACPS3-SPU FAIL reason=%s head=%u tail=%u stage=%u jobs=%u "
                   "pkts=%u ls=%u/%u err=%u -> PPE decode\n",
                   reason,
                   m ? m->bell->head : 0, m ? m->echo->tail : 0,
                   m ? m->echo->stage : 0, m ? m->echo->jobs : 0,
                   m ? m->echo->packets : 0,
                   m ? m->echo->ls_used : 0, m ? m->echo->ls_limit : 0,
                   m ? m->echo->last_err : 0);

    spu_latched_off = 1;
    if (group_started)
    {
        sysSpuThreadGroupTerminate(group, 0);
        sysSpuThreadGroupJoin(group, &cause, &status);
        group_started = 0;
    }
}

/* ------------------------------------------------------------------ */
/* ring arithmetic                                                     */
/* ------------------------------------------------------------------ */
static unsigned jobs_done(const ps3music *m)   { return m->echo->tail; }
static unsigned jobs_flight(const ps3music *m) { return m->posted - jobs_done(m); }

static int ring_free(const ps3music *m)
{
    int used = (int)(m->posted - m->consumed);
    return PCM_SLOTS - used;
}

/* ------------------------------------------------------------------ */
/* M1 self-test: one hello job, byte-exact against the PPE reference   */
/* ------------------------------------------------------------------ */
/* Posting a HELLO job is the cheapest end-to-end proof that the SPE really
 * runs *this* image: the PPE writes a deterministic 1 KB pattern, the SPE
 * DMAs it into Local Store, transforms it with spu_music_hello_byte(), DMAs it
 * back and echoes; the PPE recomputes the same transform and compares.  It
 * proves bring-up, both DMA directions, the bell, the echo and the job record
 * round trip -- everything the codec job needs that is not Tremor.  A
 * mismatch (or a timeout) latches the SPE off exactly like a decode failure
 * would: correctness first, the PPE decodes.
 *
 * The log line is the one the W9 task asks for: "ACPS3-SPU hello bytes=1024
 * mismatches=0".  It is emitted once per stream, from the PPE, never from the
 * SPE (no formatting on the SPE side).
 */
static int music_spe_selftest(ps3music *m)
{
    const unsigned n = 1024;
    unsigned i, bad = 0, out_bytes;
    unsigned seq = m->posted;
    spu_music_job *job;
    uint64_t deadline;

    for (i = 0; i < n; i++) m->blob[i] = (unsigned char)(i * 37u + 11u);

    job = &m->jobs[seq % SPU_MUSIC_RING];
    memset(job, 0, sizeof(*job));
    job->in_ea    = (uint64_t)(uintptr_t)m->blob;
    job->in_bytes = n;
    job->packets  = 0;
    job->out_ea   = (uint64_t)(uintptr_t)m->pcm;   /* slot 0 is reused later */
    job->out_max  = SPU_MUSIC_OUT_MAX;
    job->flags    = SPU_MUSIC_JOB_HELLO;
    job->seq      = seq;

    lwsync_barrier();
    m->bell->head = ++m->posted;

    deadline = now_ticks() + ticks_from_us(JOB_TIMEOUT_MICROSECONDS);
    while (jobs_done(m) <= seq && m->echo->state != SPU_MUSIC_EXITED &&
           now_ticks() < deadline)
        sysUsleep(100);

    if (jobs_done(m) <= seq)
    {
        acps3_bootlogf("ACPS3-SPU hello TIMEOUT state=%u head=%u tail=%u stage=%u "
                       "-> PPE decode\n",
                       (unsigned)m->echo->state, (unsigned)m->bell->head,
                       (unsigned)m->echo->tail, (unsigned)m->echo->stage);
        music_spe_fail(m, "hello-timeout");
        return 0;
    }

    out_bytes = m->jobs[seq % SPU_MUSIC_RING].out_bytes;
    if (out_bytes > n) out_bytes = n;
    for (i = 0; i < out_bytes; i++)
        if (m->pcm[i] != spu_music_hello_byte(m->blob[i], (uint32_t)i)) bad++;
    if (out_bytes != n) bad += n - out_bytes;

    /* the hello job occupies job slot seq and PCM slot seq % PCM_SLOTS; it
     * carries no music, so account it as consumed and forget its contents */
    m->consumed = m->posted;
    m->slot_len[seq % PCM_SLOTS]  = 0;
    m->slot_have[seq % PCM_SLOTS] = 0;
    m->slot_off[seq % PCM_SLOTS]  = 0;

    acps3_bootlogf("ACPS3-SPU hello bytes=%u mismatches=%u ls=%u/%u err=%u -> %s\n",
                   n, bad, (unsigned)m->echo->ls_used,
                   (unsigned)m->echo->ls_limit, (unsigned)m->echo->last_err,
                   bad ? "PPE decode" : "codec on");

    if (bad)
    {
        music_spe_fail(m, "hello-mismatch");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* the SPE thread for this stream                                      */
/* ------------------------------------------------------------------ */
static int music_spe_start(ps3music *m)
{
    sysSpuThreadGroupAttribute group_attr;
    sysSpuThreadAttribute thread_attr;
    sysSpuThreadArgument args;
    s32 rc;
    uint64_t deadline;

    sysSpuThreadGroupAttributeInitialize(group_attr);
    sysSpuThreadGroupAttributeName(group_attr, "ac_music");
    rc = sysSpuThreadGroupCreate(&group, 1, 100, &group_attr);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPU group create=0x%08x -> PPE decode\n", (unsigned)rc);
        return 0;
    }
    group_created = 1;

    sysSpuThreadAttributeInitialize(thread_attr);
    sysSpuThreadAttributeName(thread_attr, "spu_music");
    sysSpuThreadArgumentInitialize(args);
    args.arg0 = (u64)(uintptr_t)m->bell;
    args.arg1 = (u64)(uintptr_t)m->echo;
    args.arg2 = (u64)(uintptr_t)m->jobs;
    rc = sysSpuThreadInitialize(&thread, group, 0, &image, &thread_attr, &args);
    if (rc == 0) rc = sysSpuThreadGroupStart(group);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPU thread start=0x%08x -> PPE decode\n", (unsigned)rc);
        sysSpuThreadGroupDestroy(group);
        group_created = 0;
        return 0;
    }
    group_started = 1;

    deadline = now_ticks() + ticks_from_us(JOB_TIMEOUT_MICROSECONDS);
    while (m->echo->state != SPU_MUSIC_RUNNING && now_ticks() < deadline)
        sysUsleep(100);

    if (m->echo->state != SPU_MUSIC_RUNNING)
    {
        music_spe_fail(m, "no-running-state");
        return 0;
    }
    acps3_bootlogf("ACPS3-SPU up jobs=%u echo_ls=%u in=%u out=%u pcm_ring=%u\n",
                   (unsigned)SPU_MUSIC_RING, (unsigned)m->echo->ls_address,
                   (unsigned)SPU_MUSIC_IN_MAX, (unsigned)SPU_MUSIC_OUT_MAX,
                   (unsigned)PCM_RING_BYTES);

    /* M1: prove the SPE runs this image before any music is trusted to it */
    if (!music_spe_selftest(m)) return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* open / close                                                        */
/* ------------------------------------------------------------------ */
ps3music *ps3music_open(ps3music_io ops, void *ctx)
{
    ps3music *m;

    if (!acps3_dbg_spu) return NULL;          /* spu=0: the A/B switch, silent */
    /* Lazy bring-up: the first stream that is opened starts the SPE.  Doing it
     * here rather than at boot keeps a session with no music from paying for a
     * thread group (and keeps the spu=0 path from touching the SPU manager at
     * all).  ps3music_init() is idempotent and latches off on failure. */
    if (!spu_latched_off && !image_open) ps3music_init();
    if (spu_latched_off || !image_open || !ops.read) return NULL;

    m = (ps3music *)memalign(128, sizeof(*m));
    if (!m) return NULL;
    memset(m, 0, sizeof(*m));
    m->io = ops;
    m->ctx = ctx;

    m->bell = (spu_music_bell *)memalign(128, sizeof(spu_music_bell));
    m->echo = (spu_music_echo *)memalign(128, sizeof(spu_music_echo));
    m->jobs = (spu_music_job *)memalign(128, sizeof(spu_music_job) * SPU_MUSIC_RING);
    m->blob = (unsigned char *)memalign(128, SPU_MUSIC_IN_MAX + 128);
    m->pcm  = (unsigned char *)memalign(128, PCM_RING_BYTES);
    m->page = (unsigned char *)memalign(64, PAGE_BYTES);
    m->pkt  = (unsigned char *)memalign(64, PKT_BYTES);

    if (!m->bell || !m->echo || !m->jobs || !m->blob || !m->pcm || !m->page || !m->pkt)
    {
        acps3_bootlogf("ACPS3-SPU open: out of memory (ring %u B) -> PPE decode\n",
                       (unsigned)PCM_RING_BYTES);
        ps3music_close(m);
        return NULL;
    }
    memset(m->bell, 0, sizeof(*m->bell));
    memset(m->echo, 0, sizeof(*m->echo));
    memset(m->jobs, 0, sizeof(spu_music_job) * SPU_MUSIC_RING);

    /* The identification header decides two things the SPE cannot: the AL
     * buffer format (rate/channels) and whether the SPE build has a window
     * table for this stream's large block size (ACPS3_SPU_WIN_TRIM keeps the
     * tables up to a large block of 4096, i.e. 96 kHz is the only thing that
     * falls back to the PPE). */
    {
        long bs[2];
        if (music_pump_peek(ctx, ops.read, ops.seek, 0, m->page, PAGE_BYTES,
                            m->pkt, PKT_BYTES, &m->channels, &m->rate, bs) != 0)
        {
            ps3music_close(m);
            return NULL;
        }
        if (bs[1] <= 0 || bs[1] > 4096)
        {
            acps3_bootlogf("ACPS3-SPU open: block size %ld unsupported by this SPE "
                           "build -> PPE decode\n", bs[1]);
            ps3music_close(m);
            return NULL;
        }
        acps3_bootlogf("ACPS3-SPU stream: %d ch %ld Hz blocks %ld/%ld\n",
                       m->channels, m->rate, bs[0], bs[1]);
    }

    /* The peek above walked the demuxer to the end of the identification
     * packet.  The decoder -- and therefore music_pump_open() -- has to start
     * at byte 0, where the id header (and, behind it, the setup header) lives.
     * Without this rewind the pump opens mid-stream, decodes nothing and the
     * first ps3music_read() reports end-of-stream. */
    if (ops.seek && ops.seek(ctx, 0) != 0)
    {
        acps3_bootlogf("ACPS3-SPU open: rewind failed -> PPE decode\n");
        ps3music_close(m);
        return NULL;
    }

    if (music_pump_open(&m->pump, ctx, ops.read, ops.seek, m->page, PAGE_BYTES,
                        m->pkt, PKT_BYTES, m->blob, SPU_MUSIC_IN_MAX) != 0)
    {
        ps3music_close(m);
        return NULL;
    }

    if (!music_spe_start(m))
    {
        ps3music_close(m);
        return NULL;
    }
    m->spe = 1;
    return m;
}

void ps3music_close(ps3music *m)
{
    u32 cause = 0, status = 0;

    if (!m) return;
    if (m->spe && m->echo)
        /* One line per finished stream: the hardware A/B reads this to see
         * whether the SPE (jobs/pkts/pcm > 0) or the PPE fallback did the work,
         * and it is the only place the SPE's own counters survive. */
        acps3_bootlogf("ACPS3-SPU done: jobs=%u pkts=%u pcm=%u in=%u errs=%u "
                       "ls=%u/%u err=%u\n",
                       (unsigned)m->echo->jobs, (unsigned)m->echo->packets,
                       (unsigned)m->echo->pcm_bytes, (unsigned)m->echo->in_bytes,
                       (unsigned)m->echo->errors, (unsigned)m->echo->ls_used,
                       (unsigned)m->echo->ls_limit, (unsigned)m->echo->last_err);
    if (m->spe && m->bell && group_started)
    {
        uint64_t deadline;
        m->bell->quit = 1;
        lwsync_barrier();
        deadline = now_ticks() + ticks_from_us(JOB_TIMEOUT_MICROSECONDS);
        while (m->echo->state != SPU_MUSIC_EXITED && now_ticks() < deadline)
            sysUsleep(100);
        sysSpuThreadGroupTerminate(group, 0);
        sysSpuThreadGroupJoin(group, &cause, &status);
        group_started = 0;
    }
    if (group_created)
    {
        sysSpuThreadGroupDestroy(group);
        group_created = 0;
    }
    free(m->bell); free(m->echo); free(m->jobs); free(m->blob);
    free(m->pcm); free(m->page); free(m->pkt);
    free(m);
}

/* ------------------------------------------------------------------ */
/* job posting                                                        */
/* ------------------------------------------------------------------ */
static void post_job(ps3music *m, int flush)
{
    int pk = 0, by = 0, flags = 0;
    unsigned slot;
    spu_music_job *job;

    if (jobs_flight(m) >= SPU_MUSIC_RING) return;
    if (ring_free(m) <= 0) return;

    if (!flush)
    {
        if (music_pump_build(&m->pump, m->blob, SPU_MUSIC_IN_MAX, &pk, &by, &flags) <= 0)
        {
            m->eof = 1;
            return;
        }
        if (pk == 0)
        {
            m->eof = 1;
            return;
        }
    }

    slot = m->posted % PCM_SLOTS;
    m->slot_len[slot] = 0;
    m->slot_have[slot] = 0;
    m->slot_off[slot] = 0;

    job = &m->jobs[m->posted % SPU_MUSIC_RING];
    memset(job, 0, sizeof(*job));
    job->in_ea    = (uint64_t)(uintptr_t)m->blob;
    job->in_bytes = flush ? 0u : (uint32_t)by;
    job->packets  = flush ? 0u : (uint32_t)pk;
    job->out_ea   = (uint64_t)(uintptr_t)(m->pcm + (size_t)slot * PCM_SLOT_BYTES);
    job->out_max  = PCM_SLOT_BYTES;
    job->flags    = (uint32_t)flags & (SPU_MUSIC_JOB_FIRST | SPU_MUSIC_JOB_HELLO);
    job->seq      = m->posted;

    lwsync_barrier();
    m->bell->head = ++m->posted;
    if (flush) m->flush_posted = 1;
}

/* One destination slot's PCM: fill as much of `dst` as it can, returning bytes. */
static int drain_slot(ps3music *m, unsigned job_index, unsigned char *dst, int want)
{
    unsigned slot = job_index % PCM_SLOTS;
    unsigned have, take;
    unsigned char *base = m->pcm + (size_t)slot * PCM_SLOT_BYTES;

    if (m->slot_len[slot] == 0 && m->slot_have[slot] == 0)
    {
        /* first time we look at this job: read its length from the record */
        m->slot_len[slot]  = m->jobs[job_index % SPU_MUSIC_RING].out_bytes;
        m->slot_have[slot] = m->slot_len[slot];
        m->slot_off[slot]  = 0;
    }
    have = m->slot_have[slot];
    if (have == 0)
    {
        m->consumed = job_index + 1;
        return 0;
    }
    take = (unsigned)want < have ? (unsigned)want : have;
    memcpy(dst, base + m->slot_off[slot], take);
    m->slot_off[slot]  += take;
    m->slot_have[slot] -= take;
    if (m->slot_have[slot] == 0) m->consumed = job_index + 1;
    return (int)take;
}

/* Wait (bounded) until `jobs_done() > m->consumed`, latching off on timeout. */
static int wait_for_pcm(ps3music *m)
{
    uint64_t deadline = now_ticks() + ticks_from_us(READ_TIMEOUT_MICROSECONDS);

    for (;;)
    {
        unsigned done = jobs_done(m);
        if (done > m->consumed) return 1;
        if (!m->spe) return 0;
        if (m->echo->state == SPU_MUSIC_EXITED)
        {
            music_spe_fail(m, "exited-with-jobs");
            m->spe = 0;
            return 0;
        }
        if (now_ticks() >= deadline)
        {
            music_spe_fail(m, "job-timeout");
            m->spe = 0;
            return 0;
        }
        sysUsleep(50);
    }
}

/* After an SPE failure: bring the PPE decoder to the same stream position by
 * replaying from the start with the output discarded.  Correctness first; this
 * is the failure path, it never runs on a healthy SPE. */
static void ppu_catch_up(ps3music *m)
{
    unsigned target = m->consumed;
    unsigned n = 0;
    int pk, by, fl, used, got;

    music_pump_rewind(&m->pump);
    md_init(&m->pump.ppu_dec);

    while (n < target)
    {
        int off = 0;
        if (music_pump_build(&m->pump, m->blob, SPU_MUSIC_IN_MAX, &pk, &by, &fl) <= 0) break;
        if (pk == 0) break;
        while (off < by)
        {
            used = 0;
            got = music_pump_ppu_decode(&m->pump, m->blob + off, by - off, pk, 1,
                                        m->pcm, PCM_SLOT_BYTES, &used);
            if (got < 0 || used <= 0) break;
            off += used;
        }
        n++;
    }
    m->consumed = m->posted;
    m->flush_posted = 1;
    acps3_bootlogf("ACPS3-SPU fallback: PPE decoder caught up over %u jobs\n", n);
}

/* ------------------------------------------------------------------ */
/* the frame-thread API                                               */
/* ------------------------------------------------------------------ */
void ps3music_service(ps3music *m)
{
    int i;

    if (!m || !m->spe) return;

    if (m->echo->state == SPU_MUSIC_EXITED && jobs_flight(m) > 0)
    {
        music_spe_fail(m, "exited-with-jobs");
        m->spe = 0;
        return;
    }
    if (m->echo->ls_limit && m->echo->ls_used > (m->echo->ls_limit * 17u) / 20u)
    {
        music_spe_fail(m, "ls-pressure");
        m->spe = 0;
        return;
    }

    /* Throughput evidence for the hardware A/B, rate limited to one line per
     * 200 SPE jobs (a job is ~16 KB of PCM, i.e. roughly 0.09 s of 44.1 kHz
     * stereo, so this is about one line every 18 s of music).  frames= is jobs
     * done, pcm= what the SPE wrote, so pcm/jobs ~ PCM_SLOT_BYTES means the
     * SPE, not the fallback, is feeding the ring. */
    /* the first line comes early (8 jobs) so even a short smoke shows that the
     * SPE, not the PPE, is producing PCM; then every 200 jobs */
    if (!m->next_stat) m->next_stat = 8;
    if (m->echo->jobs >= m->next_stat)
    {
        m->next_stat = m->echo->jobs + 200;
        acps3_bootlogf("ACPS3-SPU status: jobs=%u pkts=%u pcm=%u in=%u errs=%u "
                       "ls=%u/%u\n",
                       (unsigned)m->echo->jobs, (unsigned)m->echo->packets,
                       (unsigned)m->echo->pcm_bytes, (unsigned)m->echo->in_bytes,
                       (unsigned)m->echo->errors, (unsigned)m->echo->ls_used,
                       (unsigned)m->echo->ls_limit);
    }

    for (i = 0; i < MAX_POSTS_PER_SERVICE; i++)
    {
        int ready;
        if (!m->spe) break;
        ready = (int)(jobs_done(m) - m->consumed);
        if (ready >= RING_HIGH_WATER) break;
        if (m->flush_posted) break;
        post_job(m, 0);
        if (m->eof && !m->flush_posted && ring_free(m) > 0)
        {
            post_job(m, 1);       /* flush the decoder's tail */
            break;
        }
    }
}

int ps3music_read(ps3music *m, unsigned char *dst, int want)
{
    int out = 0, target;
    uint64_t fill_deadline = 0;

    if (!m) return -1;
    if (want <= 0) return 0;

    /* Fill a whole mixer buffer rather than "whatever happens to be decoded
     * right now".  oggstream::update() only asks for a new buffer when a queued
     * one has been *played*, so answering with 16 KB (0.09 s of 44.1 kHz
     * stereo) leaves the OpenAL source with ~0.2 s of slack; one slow frame and
     * it runs dry, OpenAL stops the source, `playing()` turns false and
     * update() never refills again -- that is the "plays a fraction of a second
     * and then stops for good" failure.  The SPE ring is the natural granule:
     * up to PCM_RING_BYTES (~1.5 s), which is the same order as the 512 KB the
     * libvorbis path hands over.
     *
     * In the steady state this wait is not taken: ps3music_service() has been
     * keeping the ring full all along, so the data is already there.  It only
     * waits at the start of a stream, where the ring is still filling, and then
     * never longer than READ_FILL_MICROSECONDS. */
    target = want < (int)PCM_RING_BYTES ? want : (int)PCM_RING_BYTES;
    if (m->spe) fill_deadline = now_ticks() + ticks_from_us(READ_FILL_MICROSECONDS);

    for (;;)
    {
        /* drain whatever is ready, in job order */
        while (out < target && m->consumed < jobs_done(m))
        {
            int got = drain_slot(m, m->consumed, dst + out, target - out);
            out += got;
        }
        if (out > 0 && (out >= target || !m->spe || m->flush_posted ||
                        now_ticks() >= fill_deadline))
        {
            break;
        }

        if (m->spe)
        {
            int done = (int)jobs_done(m);
            if (m->flush_posted && done <= (int)m->consumed)
            {
                if (!m->eos_logged)
                {
                    m->eos_logged = 1;
                    acps3_bootlogf("ACPS3-SPU eos: jobs=%u pkts=%u pcm=%u "
                                   "pump_eof=%d ogg_err=%d post=%u done=%u\n",
                                   (unsigned)m->echo->jobs,
                                   (unsigned)m->echo->packets,
                                   (unsigned)m->echo->pcm_bytes,
                                   m->pump.eof, m->pump.err,
                                   m->posted, jobs_done(m));
                }
                if (out > 0) break;                                      /* short tail */
                return 0;                                                /* EOS */
            }
            if (jobs_flight(m) == 0 && !m->flush_posted)
            {
                post_job(m, 0);
                if (m->eof && !m->flush_posted) post_job(m, 1);
                if (!jobs_flight(m) && m->flush_posted)
                {
                    if (!m->eos_logged)
                    {
                        m->eos_logged = 1;
                        acps3_bootlogf("ACPS3-SPU eos (no jobs in flight): "
                                       "jobs=%u pkts=%u pcm=%u pump_eof=%d "
                                       "ogg_err=%d\n",
                                       (unsigned)m->echo->jobs,
                                       (unsigned)m->echo->packets,
                                       (unsigned)m->echo->pcm_bytes,
                                       m->pump.eof, m->pump.err);
                    }
                    if (out > 0) break;
                    return 0;
                }
            }
            if (!wait_for_pcm(m))
            {
                if (!m->spe) { ppu_catch_up(m); continue; }
                /* Latching off with PCM already in hand would throw that PCM
                 * away for nothing: hand back what we have, the next read
                 * takes the PPE path. */
                if (out > 0) break;
                return -1;
            }
            continue;
        }

        /* PPE fallback: the same decoder, one blob at a time */
        {
            int pk, by, fl, used = 0, got;
            if (music_pump_build(&m->pump, m->blob, SPU_MUSIC_IN_MAX, &pk, &by, &fl) <= 0)
                return 0;
            if (pk == 0)
            {
                if (!m->eof) continue;
                return music_pump_ppu_drain(&m->pump, dst, want);
            }
            got = music_pump_ppu_decode(&m->pump, m->blob, by, pk, 1, dst, want, &used);
            if (got < 0) return -1;
            if (got > 0) return got;
            if (m->pump.eof && pk == 0) return music_pump_ppu_drain(&m->pump, dst, want);
        }
    }

    /* Only the SPE branch breaks out of the loop with PCM in hand.
     *
     * rate/channels come from the stream's identification header, read by
     * music_pump_peek() in ps3music_open() -- NOT from the PPE fallback decoder:
     * while the SPE does the work that decoder has never seen a packet, so it
     * reports 0 channels and 0 Hz, and oggstream::stream() then handed
     * alBufferData() MONO16 instead of STEREO16 and the mixer finished the
     * buffer immediately (the music stopped after the first buffers).  The
     * fallback values are only used to fill a genuine hole. */
    if (!m->rate)     m->rate     = md_rate(&m->pump.ppu_dec);
    if (!m->channels) m->channels = md_frame_bytes(&m->pump.ppu_dec) / 2;
    return out;
}

void ps3music_rewind(ps3music *m)
{
    if (!m) return;

    /* Let jobs that are still in flight finish before the stream is restarted:
     * they write their PCM and their job record (jobs[seq & 3]) back, and the
     * first job of the restarted stream may reuse the same ring slot.  Bounded,
     * exactly like every other wait on this path. */
    if (m->spe && jobs_flight(m) > 0)
    {
        uint64_t deadline = now_ticks() + ticks_from_us(JOB_TIMEOUT_MICROSECONDS);
        while (jobs_flight(m) > 0 && m->echo->state != SPU_MUSIC_EXITED &&
               now_ticks() < deadline)
            sysUsleep(50);
        if (m->echo->state == SPU_MUSIC_EXITED) m->spe = 0;
    }

    music_pump_rewind(&m->pump);
    m->eof = 0;
    m->flush_posted = 0;
    m->eos_logged = 0;
    /* everything posted is now stale; the next job carries FIRST so the SPE
     * drops its decoder state */
    m->consumed = m->posted;
}

int  ps3music_using_spe(const ps3music *m) { return m ? m->spe : 0; }
long ps3music_rate(const ps3music *m)       { return m ? m->rate : 0; }
int  ps3music_channels(const ps3music *m)   { return m ? m->channels : 0; }
unsigned ps3music_jobs(const ps3music *m)   { return m ? m->echo->jobs : 0; }

void ps3music_ring(const ps3music *m, int *ready_slots, int *free_slots)
{
    if (!m) { if (ready_slots) *ready_slots = 0; if (free_slots) *free_slots = 0; return; }
    if (ready_slots) *ready_slots = (int)(jobs_done(m) - m->consumed);
    if (free_slots)  *free_slots  = ring_free(m);
}

#endif /* PS3 */
