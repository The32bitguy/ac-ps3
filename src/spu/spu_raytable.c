/* spu_raytable.c - R86: the SPU half of the occlusion ray table (see ../ps3ray_shared.h).
 *
 * Built by scripts/spu/build-spu-raytable.sh, embedded with bin2s, started by
 * src/ps3ray.c on one lv2 SPU thread in its own group.  All Local Store use is
 * static: the job record, the solid bitmap (<= 32 KB), the output table.
 */
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include <stdint.h>
#include "../ps3ray_shared.h"

#define TAG_JOB  1
#define TAG_BMP  2
#define TAG_OUT  3
#define TAG_WALK 4

static ps3ray_bell bell __attribute__((aligned(128)));
static ps3ray_echo echo __attribute__((aligned(128)));
static ps3ray_job  job  __attribute__((aligned(128)));
static uint8_t  bitmap[RTK_BITMAP_BYTES] __attribute__((aligned(128)));
static uint32_t rdist[RTK_NUMRAYS] __attribute__((aligned(128)));
static int      ndist[RTK_NUMRAYS] __attribute__((aligned(128)));
/* r95: the walk.  `bitmap` (the solid map) is free once the table is done and becomes
   the mip-0 occlusion scratch (32 KB = 512 x 512 bits). */
static uint8_t  defer[PS3RAY_DEFER_MAX] __attribute__((aligned(128)));
static uint8_t  occhi[PS3RAY_DEFER_MAX] __attribute__((aligned(128)));   /* mips 1..5 */
static uint8_t  wout[PS3RAY_WALK_CAP] __attribute__((aligned(128)));
static uint32_t st[WK_ST_WORDS] __attribute__((aligned(128)));
static ps3ray_walkprog prog __attribute__((aligned(128)));
static uint32_t wflushed;

static uint64_t bell_ea, echo_ea, job_ea;
extern char _end[];

static void dma_wait(uint32_t tag)
{
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

static void put_echo(void)
{
    mfc_putf(&echo, echo_ea, sizeof(echo), TAG_OUT, 0, 0);
    dma_wait(TAG_OUT);
}

/* after every record: put the new stream bytes, then (fenced) the progress line, and wait,
   so the progress buffer is never rewritten while its put is in flight */
static void walk_flush(wk_walk *w)
{
    uint32_t from = wflushed & ~15u, to = (w->len + 15u) & ~15u;
    if (to > from) mfc_put(wout + from, job.wout_ea + from, to - from, TAG_WALK, 0, 0);
    wflushed = w->len;
    prog.bytes = w->len;
    prog.over = (uint32_t)w->overflow;
    mfc_putf(&prog, job.prog_ea, sizeof(prog), TAG_WALK, 0, 0);
    dma_wait(TAG_WALK);
}

static void run_walk(uint32_t index)
{
    static wk_walk w;
    uint32_t t0 = spu_read_decrementer(), dt, total, off;
    const int sf = (int)job.sfactor;
    int m;

    prog.seq = index; prog.bytes = 0; prog.done = 0; prog.over = 0;
    mfc_putf(&prog, job.prog_ea, sizeof(prog), TAG_WALK, 0, 0);
    total = ps3ray_defer_off(sf, WK_MAX_MIP + 1);
    for (off = 0; off < total; off += 16384u)
    {
        uint32_t n = total - off < 16384u ? total - off : 16384u;
        mfc_get(defer + off, job.defer_ea + off, n, TAG_WALK, 0, 0);
    }
    dma_wait(TAG_WALK);

    w.v.rdist = rdist;
    w.v.st = wk_build_st(rdist, st) ? st : 0;
    if (!w.v.st) echo.walk_st_off++;
    w.v.odist = wk_f(job.odistbits);
    w.v.vx = wk_f(job.vxbits);
    w.v.vy = wk_f(job.vybits);
    w.sf = sf;
    w.lodleft = job.lod[0]; w.lodright = job.lod[1]; w.lodtop = job.lod[2]; w.lodbot = job.lod[3];
    w.defer[0] = 0;
    w.occ[0] = bitmap;
    for (m = 1; m <= WK_MAX_MIP; m++)
    {
        w.defer[m] = defer + ps3ray_defer_off(sf, m);
        w.occ[m] = occhi + ps3ray_defer_off(sf, m);
    }
    w.out = wout;
    w.cap = PS3RAY_WALK_CAP;
    w.flush = walk_flush;
    wflushed = 0;
    wk_world(&w);
    walk_flush(&w);
    prog.done = 1;
    mfc_putf(&prog, job.prog_ea, sizeof(prog), TAG_WALK, 0, 0);
    dma_wait(TAG_WALK);

    dt = t0 - spu_read_decrementer();
    echo.walk_ticks = dt;
    echo.walk_ticks_sum += dt;
    echo.walk_jobs++;
    if (w.overflow) echo.walk_over++;
    (void)index;
}

static void run_job(uint32_t index)
{
    uint32_t code, bytes, off, t0, t1, dt;

    t0 = spu_read_decrementer();
    mfc_get(&job, job_ea, sizeof(job), TAG_JOB, 0, 0);
    dma_wait(TAG_JOB);

    code = ps3ray_job_check(&job);
    if (code)
    {
        /* nothing is written: the PPU sees tail without a good table and falls back */
        echo.bad++;
        echo.last_bad = code;
    }
    else
    {
        bytes = ((1u << job.sfactor) * (1u << job.sfactor)) / 8u;
        if (bytes < 16u) bytes = 16u;
        for (off = 0; off < bytes; off += 16384u)
        {
            uint32_t n = bytes - off < 16384u ? bytes - off : 16384u;
            mfc_get(bitmap + off, job.bitmap_ea + off, n, TAG_BMP, 0, 0);
        }
        dma_wait(TAG_BMP);

        rtk_table(bitmap, (int)job.sfactor, job.vxbits, job.vybits, job.trace, rdist, ndist);

        mfc_put(rdist, job.out_ea, sizeof(rdist), TAG_OUT, 0, 0);
    }

    t1 = spu_read_decrementer();
    dt = t0 - t1;                       /* the decrementer counts down */
    echo.ticks = dt;
    if (dt > echo.ticks_max) echo.ticks_max = dt;
    echo.ticks_sum_lo += dt;
    echo.jobs++;
    echo.tail = index;
    put_echo();                         /* putf: fenced behind the table put */

    /* r95: the walk runs after the table is released to the PPU, which streams the
       records as they arrive (ps3ray_walkprog) and does any block that is not there
       yet itself */
    if (!code && job.walk && job.defer_ea && job.wout_ea && job.prog_ea
        && !(job.defer_ea & 127u) && !(job.wout_ea & 127u) && !(job.prog_ea & 127u))
    {
        run_walk(index);
        put_echo();
    }
}

int main(uint64_t bell_address, uint64_t echo_address, uint64_t job_address)
{
    uint32_t done = 0;

    bell_ea = bell_address;
    echo_ea = echo_address;
    job_ea = job_address;

    echo.state = PS3RAY_RUNNING;
    echo.ls_top = (uint32_t)(uintptr_t)_end;
    put_echo();

    spu_write_event_mask(MFC_LLR_LOST_EVENT | MFC_DECREMENTER_EVENT);
    spu_write_event_ack(MFC_LLR_LOST_EVENT | MFC_DECREMENTER_EVENT);
    spu_write_decrementer(PS3RAY_DECREMENTER);

    for (;;)
    {
        uint32_t events;

        mfc_getllar((void *)&bell, bell_ea, 0, 0);
        mfc_read_atomic_status();

        if (bell.quit)
        {
            echo.state = PS3RAY_EXITED;
            put_echo();
            break;
        }
        if (bell.head != done)
        {
            done = bell.head;
            /* the decrementer doubles as the job timer: restart it high so a job
               never sees it wrap, then re-arm the idle poll afterwards */
            spu_write_decrementer(0x7fffffffu);
            run_job(done);
            spu_write_decrementer(PS3RAY_DECREMENTER);
            continue;
        }

        events = spu_read_event_status();
        spu_write_event_ack(events);
        if (events & MFC_DECREMENTER_EVENT)
            spu_write_decrementer(PS3RAY_DECREMENTER);
    }

    spu_thread_exit(0);
    return 0;
}
