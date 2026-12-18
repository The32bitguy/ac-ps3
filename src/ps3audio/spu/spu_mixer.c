/* spu_mixer.c - the SPU half of the sound-effect mixer (see ../spumix_shared.h).

   Built by scripts/spu/build-spu-mixer.sh with spu-gcc, embedded in the PPU
   ELF with bin2s, started by src/ps3audio/ps3audio_spu.c on one lv2 SPU thread.

   Protocol (the bell/echo pattern of the r45 music job, which ran on hardware):
     PPU: write job record, lwsync, bell.head = n
     SPU: getllar on the bell line wakes on that store (or every ~1 ms on the
          decrementer); runs job n; after each chunk puts the S16 + float
          samples into the ring and then, fenced behind them, the ring's write
          counter; after the job puts the echo (fenced) with tail = n
     PPU: bell.quit = 1 -> SPU puts state = EXITED and returns

   Everything in Local Store is static and sized by spumix_shared.h: there is no
   heap here, so LS use cannot grow at run time.
*/
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include <stdint.h>
#include "../spumix_shared.h"

#define TAG_JOB  1
#define TAG_SEG  2
#define TAG_WIN0 3
#define TAG_OUT  5
#define TAG_ECHO 6

#define STAGE_IDLE 0u
#define STAGE_BELL 1u
#define STAGE_JOB  2u
#define STAGE_MIX  3u
#define STAGE_OUT  4u
#define STAGE_ECHO 5u

static spumix_bell bell __attribute__((aligned(128)));
static spumix_echo echo __attribute__((aligned(128)));
static spumix_job  job  __attribute__((aligned(128)));
static spumix_seg  segs[SPUMIX_SEG_BATCH] __attribute__((aligned(128)));
static unsigned char win[1][SPUMIX_WIN_MAX] __attribute__((aligned(128)));
static float acc[SPUMIX_CHUNK_FRAMES * 2] __attribute__((aligned(128)));
static short out16[SPUMIX_CHUNK_FRAMES * 2] __attribute__((aligned(128)));
static float outf[SPUMIX_CHUNK_FRAMES * 2] __attribute__((aligned(128)));
/* the ring's write counter, DMA'd as 4 bytes: LS and EA must agree mod 16 and
   the PPU keeps the counter 16-aligned, so this word is too */
static volatile uint32_t counter[4] __attribute__((aligned(16)));

static uint64_t bell_ea, echo_ea, jobs_ea;
extern char _end[];   /* linker: end of the image's static data */

static void dma_wait(uint32_t tag)
{
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

static void put_echo(void)
{
    mfc_putf(&echo, echo_ea, sizeof(echo), TAG_ECHO, 0, 0);
    dma_wait(TAG_ECHO);
}

static void bad(uint32_t code)
{
    echo.bad++;
    echo.last_bad = code;
}

/* fetch segment records [first, first+n) of the job into segs[] */
static void fetch_segs(uint32_t first, uint32_t n)
{
    mfc_get(segs, job.segs_ea + (uint64_t)first * sizeof(spumix_seg),
            n * sizeof(spumix_seg), TAG_SEG, 0, 0);
    dma_wait(TAG_SEG);
}

static void run_job(uint32_t index)
{
    uint32_t c, si = 0, batch_first = 0, batch_n = 0;

    echo.stage = STAGE_JOB;
    mfc_get(&job, jobs_ea, sizeof(job), TAG_JOB, 0, 0);
    dma_wait(TAG_JOB);

    if (job.nchunks > SPUMIX_MAX_CHUNKS || job.nsegs > SPUMIX_MAX_SEGS ||
        (job.write_start & (SPUMIX_CHUNK_FRAMES - 1u)) ||
        job.ring_frames < SPUMIX_CHUNK_FRAMES ||
        (job.ring_frames & (job.ring_frames - 1u)) ||
        (job.segs_ea & 127u) || (job.ring_ea & 127u) || (job.ringf_ea & 127u) ||
        (job.write_ea & 15u))
    {
        /* nothing is written: the PPU sees tail without progress and recovers */
        bad(100);
        job.nchunks = 0;
    }

    for (c = 0; c < job.nchunks; c++)
    {
        uint32_t i, slot;

        echo.stage = STAGE_MIX;
        for (i = 0; i < SPUMIX_CHUNK_FRAMES * 2; i++) acc[i] = 0.0f;

        for (;;)
        {
            const spumix_seg *s;
            uint32_t code;

            if (si >= job.nsegs) break;
            if (si >= batch_first + batch_n)
            {
                batch_first = si;
                batch_n = job.nsegs - si;
                if (batch_n > SPUMIX_SEG_BATCH) batch_n = SPUMIX_SEG_BATCH;
                fetch_segs(batch_first, batch_n);
            }
            s = &segs[si - batch_first];
            if (s->chunk != c)
            {
                if (s->chunk < c) { bad(1); si++; continue; } /* out of order: skip */
                break;                                         /* next chunk's     */
            }
            code = spumix_seg_check(s, job.nchunks);
            if (code) { bad(code); si++; continue; }

            mfc_get(win[0], s->src_ea, s->src_bytes, TAG_WIN0, 0, 0);
            dma_wait(TAG_WIN0);
            spumix_kernel(acc, (const short *)(win[0] + s->src_skip), s);
            echo.segs++;
            si++;
        }

        echo.stage = STAGE_OUT;
        spumix_clip(acc, out16, outf, SPUMIX_CHUNK_FRAMES * 2);
        slot = (job.write_start + c * SPUMIX_CHUNK_FRAMES) & (job.ring_frames - 1u);
        mfc_put(out16, job.ring_ea + (uint64_t)slot * 4u, sizeof(out16), TAG_OUT, 0, 0);
        mfc_put(outf, job.ringf_ea + (uint64_t)slot * 8u, sizeof(outf), TAG_OUT, 0, 0);
        counter[0] = job.write_start + (c + 1u) * SPUMIX_CHUNK_FRAMES;
        /* putf: fenced behind the two sample puts in the same tag group, so the
           feeder never sees the counter before the samples it covers */
        mfc_putf((void *)&counter[0], job.write_ea, 4, TAG_OUT, 0, 0);
        dma_wait(TAG_OUT);
        echo.chunks++;
    }

    echo.stage = STAGE_ECHO;
    echo.jobs++;
    echo.tail = index;
    put_echo();
}

int main(uint64_t bell_address, uint64_t echo_address, uint64_t jobs_address)
{
    uint32_t done = 0;

    bell_ea = bell_address;
    echo_ea = echo_address;
    jobs_ea = jobs_address;

    echo.state = SPUMIX_RUNNING;
    echo.stage = STAGE_IDLE;
    echo.ls_top = (uint32_t)(uintptr_t)_end;
    put_echo();

    spu_write_event_mask(MFC_LLR_LOST_EVENT | MFC_DECREMENTER_EVENT);
    spu_write_event_ack(MFC_LLR_LOST_EVENT | MFC_DECREMENTER_EVENT);
    spu_write_decrementer(SPUMIX_DECREMENTER);

    for (;;)
    {
        uint32_t events;

        echo.stage = STAGE_BELL;
        mfc_getllar((void *)&bell, bell_ea, 0, 0);
        mfc_read_atomic_status();

        if (bell.quit)
        {
            echo.state = SPUMIX_EXITED;
            put_echo();
            break;
        }
        if (bell.head != done)
        {
            done = bell.head;
            run_job(done);
            continue;
        }

        events = spu_read_event_status();
        spu_write_event_ack(events);
        if (events & MFC_DECREMENTER_EVENT)
        {
            echo.polls++;
            spu_write_decrementer(SPUMIX_DECREMENTER);
        }
    }

    spu_thread_exit(0);
    return 0;
}
