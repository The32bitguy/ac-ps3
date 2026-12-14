/* spu_music.c -- the SPE music decode job (Ogg Vorbis via Tremor).
 *
 * Built by spu-gcc, embedded with bin2s, run on one lv2 SPU thread by
 * src/ps3audio/ps3music_spu.c.  The PPE posts whole chunks -- a handful of
 * Vorbis packets in, up to 16 KB of PCM out -- and never a per-frame round
 * trip.
 *
 * Why this exists: audiomanager::updateaudio() decodes the music stream on the
 * PPU inside the frame, and a 512 KB ov_read() of AssaultCube's music costs
 * 86-92 ms on the console (ACPS3-HITW audio=~90ms).  Every decoder byte of
 * state lives in Local Store across jobs, so the PPE only copies compressed
 * bytes one way and PCM the other.
 *
 * Life cycle (the halo ps3_spu.c / spu_mixer.c protocol):
 *   PPE: sysSpuThreadGroupStart -> wait echo.state == RUNNING (<=100 ms)
 *   SPU: poll the bell with mfc_getllar; job n = jobs[(n-1) & (RING-1)]
 *        (tail, head] are the jobs to run, published as echo.tail
 *   PPE: bell.head = n after lwsync; wait echo.tail >= n with a 100 ms bound
 *        and fall back to its own decoder if the bound expires
 *   PPE: bell.quit = 1 -> SPU writes echo.state = EXITED and returns
 *
 * Part of the AC-PS3 port.
 */

#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_event.h>
#include <sys/spu_thread.h>

#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "spu_music_shared.h"
#include "music_dec.h"

/* ------------------------------------------------------------------------- */
/* DMA tags.  One tag per transfer kind so a tag-status wait can name exactly  */
/* what it waits for.                                                         */
/* ------------------------------------------------------------------------- */
#define TAG_JOB  1
#define TAG_IN   2
#define TAG_OUT  3
#define TAG_ECHO 4

/* Stack reservation on top of the heap: tremor's deepest frame is a few
 * hundred bytes, 16 KB is generous (see the LS budget in the README). */
#define LS_STACK_RESERVE 16384u

/* ------------------------------------------------------------------------- */
/* Local Store statics                                                        */
/* ------------------------------------------------------------------------- */
static spu_music_bell bell __attribute__((aligned(128)));
static spu_music_echo echo __attribute__((aligned(128)));
static spu_music_job  jobs[SPU_MUSIC_RING] __attribute__((aligned(128)));

/* Compressed input of one job.  +16 so a size that is not a multiple of 16 can
 * be rounded up for the DMA (both sides of an MFC command must be aligned mod
 * 16; the PPE over-allocates the blob by the same slack). */
static unsigned char inbuf[SPU_MUSIC_IN_MAX + 16] __attribute__((aligned(128)));

/* PCM of one job: one mfc_put, so it must stay <= 16 KB. */
static unsigned char outbuf[SPU_MUSIC_OUT_MAX + 16] __attribute__((aligned(128)));

static md_dec dec;

static uint64_t bell_ea, echo_ea, jobs_ea;
static uint32_t heap_base;

/* ------------------------------------------------------------------------- */
/* DMA                                                                        */
/* ------------------------------------------------------------------------- */
static void dma_wait(uint32_t tag)
{
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

static void put_echo(void)
{
    /* mfc_putf is "put and fence": it also orders every earlier put (the PCM)
     * ahead of the echo, which is what makes `echo.tail >= n` mean "job n's
     * output is already in main memory". */
    mfc_putf(&echo, echo_ea, sizeof(echo), TAG_ECHO, 0, 0);
    dma_wait(TAG_ECHO);
}

/* bytes from ea into dst, split so no single MFC command exceeds 16 KB
 * (ps3 skill §5: a larger mfc_get fails *silently*), 16-byte rounded. */
static void dma_in(void *dst, uint64_t ea, uint32_t bytes)
{
    unsigned char *d = (unsigned char *)dst;
    uint32_t done = 0;
    while (done < bytes)
    {
        uint32_t chunk = bytes - done;
        if (chunk > 16384u) chunk = 16384u;
        mfc_get(d + done, ea + done, chunk, TAG_IN, 0, 0);
        done += chunk;
    }
    dma_wait(TAG_IN);
}

static void dma_out(uint64_t ea, const void *src, uint32_t bytes)
{
    /* one put: callers keep bytes <= 16 KB (SPU_MUSIC_OUT_MAX) */
    mfc_putf((void *)src, ea, bytes, TAG_OUT, 0, 0);
    dma_wait(TAG_OUT);
}

/* ------------------------------------------------------------------------- */
/* LS accounting                                                              */
/* ------------------------------------------------------------------------- */
static void ls_update(void)
{
    char *brk = (char *)sbrk(0);
    uint32_t used = (uint32_t)(brk - (char *)heap_base);
    if (used > echo.ls_used) echo.ls_used = used;
    echo.ls_limit = (uint32_t)(0x3fff0u - heap_base - LS_STACK_RESERVE);
}

static uint32_t be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static uint32_t round16(uint32_t n) { return (n + 15u) & ~15u; }

/* ------------------------------------------------------------------------- */
/* The M1 hello job: a byte transform with no codec.  Byte-exact against the  */
/* PPE reference in ps3music_spu.c (spu_music_hello_byte).                    */
/* ------------------------------------------------------------------------- */
static uint32_t run_hello(const spu_music_job *job)
{
    uint32_t i, n = job->in_bytes, bad = 0;

    if (n > job->out_max) n = job->out_max;
    for (i = 0; i < n; i++)
        outbuf[i] = spu_music_hello_byte(inbuf[i], i);

    /* the hello job doubles as a DMA round-trip check: compare what the PPE
     * wrote with what came back through LS */
    for (i = 0; i < n; i++)
        if (outbuf[i] != spu_music_hello_byte(inbuf[i], i)) bad++;

    if (bad) echo.hello_bad = bad;
    return n;
}

/* ------------------------------------------------------------------------- */
/* The codec job                                                              */
/* ------------------------------------------------------------------------- */
static uint32_t run_codec(const spu_music_job *job, uint32_t *packets_out, uint32_t *in_used)
{
    uint32_t pos = 0, out = 0, packets = 0;
    uint32_t worst = 0;   /* worst-case PCM one packet can still add */
    int frame = 0;

    *packets_out = 0;
    *in_used = 0;

    /* The largest block Tremor can hand back for one packet is
     * blocksize[1]/2 frames; while out + worst > out_max we stop feeding at a
     * packet boundary, and the PPE re-posts the unconsumed tail.
     *
     * frame/worst are (re)computed AFTER each feed, never before the loop:
     * the first three packets of a Vorbis stream are its headers, and until
     * they are in there is no frame size and no block size at all.  Returning
     * early on "no frame size yet" here is what made the SPE decode nothing:
     * every job fed zero packets and reported 0 PCM (the PPE-side twin of this
     * bug, and its fix, are in music_pump.c: mp_decode_packets()). */

    while (pos + 4 <= job->in_bytes && packets < job->packets)
    {
        uint32_t len = be32(inbuf + pos);
        int produced;

        if (len == 0 || pos + 4 + len > job->in_bytes) break;
        if (out != 0 && out + worst > job->out_max) break;

        if (md_feed(&dec, inbuf + pos + 4, (int)len) != MD_OK)
        {
            echo.errors++;
            echo.last_err = (uint32_t)(-dec.err);
            break;
        }

        frame = md_frame_bytes(&dec);
        worst = frame > 0
              ? (uint32_t)(vorbis_info_blocksize(&dec.vi, 1) / 2) * (uint32_t)frame
              : 0;
        if (worst == 0 || worst > SPU_MUSIC_OUT_MAX) worst = SPU_MUSIC_OUT_MAX;

        if (frame <= 0)
        {
            /* still a header packet: nothing to drain yet */
            pos += 4 + len;
            pos = (pos + 3u) & ~3u;
            packets++;
            continue;
        }

        for (;;)
        {
            if (out + (uint32_t)frame > job->out_max) break;
            produced = md_drain(&dec, outbuf + out, (int)(job->out_max - out));
            if (produced <= 0) break;
            out += (uint32_t)produced;
        }

        pos += 4 + len;
        pos = (pos + 3u) & ~3u;      /* blob records are 4-byte padded */
        packets++;
    }

    echo.hdr_state = (uint32_t)dec.headers;
    *packets_out = packets;
    *in_used = pos > job->in_bytes ? job->in_bytes : pos;
    return out;
}

static void run_job(uint32_t index)
{
    spu_music_job job;
    uint32_t pcm = 0, packets = 0, in_used = 0;

    echo.stage = SPU_MUSIC_STAGE_JOB;
    mfc_get(&job, jobs_ea + (uint64_t)(index & (SPU_MUSIC_RING - 1)) * sizeof(spu_music_job),
            sizeof(job), TAG_JOB, 0, 0);
    dma_wait(TAG_JOB);

    echo.mode = job.flags;

    if (job.flags & SPU_MUSIC_JOB_FIRST)
    {
        md_init(&dec);
        echo.hdr_state = 0;
    }

    echo.stage = SPU_MUSIC_STAGE_INPUT;
    if (job.in_bytes > SPU_MUSIC_IN_MAX) job.in_bytes = SPU_MUSIC_IN_MAX;
    if (job.in_bytes) dma_in(inbuf, job.in_ea, round16(job.in_bytes));

    echo.stage = SPU_MUSIC_STAGE_DECODE;
    if (job.flags & SPU_MUSIC_JOB_HELLO)
    {
        if (job.out_max > SPU_MUSIC_OUT_MAX) job.out_max = SPU_MUSIC_OUT_MAX;
        pcm = run_hello(&job);
    }
    else
    {
        if (job.out_max > SPU_MUSIC_OUT_MAX) job.out_max = SPU_MUSIC_OUT_MAX;
        pcm = run_codec(&job, &packets, &in_used);
    }

    echo.stage = SPU_MUSIC_STAGE_OUTPUT;
    if (pcm) dma_out(job.out_ea, outbuf, round16(pcm));

    ls_update();

    /* Publish the result *in the job record* and put it back (fenced) before
     * the echo, so echo.tail > n implies job n's out_bytes/in_used are visible
     * in main memory. */
    job.out_bytes    = pcm;
    job.in_used      = (job.flags & SPU_MUSIC_JOB_HELLO) ? (pcm ? pcm : job.in_bytes) : in_used;
    job.done_packets = packets;
    job.err          = echo.last_err;
    mfc_putf(&job, jobs_ea + (uint64_t)(index & (SPU_MUSIC_RING - 1)) * sizeof(spu_music_job),
             sizeof(job), TAG_JOB, 0, 0);
    dma_wait(TAG_JOB);

    echo.last_packets = packets;
    echo.last_in      = job.in_used;
    echo.last_pcm     = pcm;
    echo.packets     += packets;
    echo.in_bytes    += job.in_used;
    echo.pcm_bytes   += pcm;
    echo.jobs        += 1;

    echo.stage = SPU_MUSIC_STAGE_ECHO;
    echo.tail  = index + 1;
    put_echo();
}

int main(uint64_t bell_address, uint64_t echo_address, uint64_t jobs_address)
{
    uint32_t done = 0;

    bell_ea = bell_address;
    echo_ea = echo_address;
    jobs_ea = jobs_address;

    heap_base = (uint32_t)sbrk(0);

    md_init(&dec);

    echo.state   = SPU_MUSIC_RUNNING;
    echo.stage   = SPU_MUSIC_STAGE_IDLE;
    echo.mode    = 0;
    ls_update();
    echo.ls_address = (uint32_t)&echo;
    put_echo();

    spu_write_event_mask(MFC_LLR_LOST_EVENT | MFC_DECREMENTER_EVENT);
    spu_write_event_ack(MFC_LLR_LOST_EVENT | MFC_DECREMENTER_EVENT);
    spu_write_decrementer(SPU_MUSIC_DECREMENTER);

    for (;;)
    {
        uint32_t events;

        /* The reservation wakes when the PPE stores to the bell's line (its
         * `head`) -- or when it is dropped, which the mask turns into an event
         * so the loop is never asleep for more than 1 ms.  The check after
         * each reservation closes the race with a store that lands before it. */
        echo.stage = SPU_MUSIC_STAGE_BELL;
        mfc_getllar((void *)&bell, bell_ea, 0, 0);
        mfc_read_atomic_status();

        if (bell.quit)
        {
            echo.state = SPU_MUSIC_EXITED;
            put_echo();
            break;
        }
        if (bell.head != done)
        {
            done = bell.head;
            run_job(done - 1);
            continue;
        }

        events = spu_read_event_status();
        spu_write_event_ack(events);
        if (events & MFC_DECREMENTER_EVENT)
        {
            echo.throttle++;
            spu_write_decrementer(SPU_MUSIC_DECREMENTER);
        }
    }

    spu_thread_exit(0);
    return 0;
}
