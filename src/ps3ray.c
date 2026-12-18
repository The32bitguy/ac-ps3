/* ps3ray.c - R86: PPU side of the SPU occlusion ray table (console build only).
 *
 * Starts src/spu/spu_raytable.c on one lv2 SPU thread in its own group, proves
 * it with a self test against the same kernel on the PPU, and then once per frame
 * posts the ray table that worldocull.cpp's computeraytable() would compute.
 * worldocull.cpp collects it before the frame's first occlusion test.  Any failure
 * (start, self test, a bad record, a wait past its bound, a periodic check that
 * does not match) terminates the group and latches the SPU off for the session;
 * worldocull.cpp then computes the table on the PPU exactly as before.
 *
 * Logging is from the main thread only.
 */
#include "ps3ray.h"
#include "ps3ray_shared.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include <ppu-types.h>
#include <sys/spu.h>
#include <lv2/spu.h>
#include <sys/systime.h>
#include <sys/thread.h>

#ifndef ACPS3_RELEASE
extern void acps3_bootlogf(const char *fmt, ...);
#endif
extern unsigned long long acps3_microseconds(void);
extern int acps3_dbg_spuray;

extern const unsigned char spu_raytable_elf[];

#define PS3RAY_START_US 100000u

static sysSpuImage image;
static sys_spu_group_t group;
static sys_spu_thread_t thread;
static int image_open, group_created, group_started, up, latched_off;

static ps3ray_bell *bell;
static ps3ray_echo *echo;
static ps3ray_job  *jobrec;
static uint8_t     *bitmap;      /* the solid map, RTK_BITMAP_BYTES */
static uint32_t    *outbuf;      /* the SPU's rdist[] */
static uint32_t posted;
/* r95: walk */
static uint8_t         *deferbuf;
static uint8_t         *woutbuf;
static volatile ps3ray_walkprog *wprog;   /* written by the SPU: every read must load */
static ps3ray_walkreq   wreq;
static int              wreq_on, walk_ok, walk_latched, last_walk, walk_testing;   /* last_walk: the last posted job carried a walk */

static void lwsync_barrier(void) { __asm__ __volatile__ ("lwsync" ::: "memory"); }

static void stop_group(void)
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
}

void ps3ray_fail(const char *why)
{
    acps3_bootlogf("ACPS3-SPURAY FAIL reason=%s posted=%u tail=%u state=0x%08x jobs=%u bad=%u last_bad=%u -> PPU ray table\n",
                   why, (unsigned)posted, echo ? (unsigned)echo->tail : 0u, echo ? (unsigned)echo->state : 0u,
                   echo ? (unsigned)echo->jobs : 0u, echo ? (unsigned)echo->bad : 0u,
                   echo ? (unsigned)echo->last_bad : 0u);
    up = 0;
    latched_off = 1;
    stop_group();
}

int ps3ray_up(void) { return up && !latched_off; }

uint8_t *ps3ray_bitmap(void) { return bitmap; }

int ps3ray_walk_up(void) { return ps3ray_up() && (walk_ok || walk_testing) && !walk_latched; }
void ps3ray_walk_fail(const char *why)
{
    if (!walk_latched)
        acps3_bootlogf("ACPS3-SPUWALK FAIL reason=%s -> PPU occlusion for the walk (ray table unchanged)\n", why);
    walk_latched = 1;
}
uint8_t *ps3ray_defer(void) { return deferbuf; }
const uint8_t *ps3ray_walk_stream(void) { return woutbuf; }
void ps3ray_set_walk(const ps3ray_walkreq *req)
{
    wreq_on = req != NULL;
    if (req) wreq = *req;
}
int ps3ray_walk_poll(uint32_t *bytes, int *done, int *over)
{
    uint32_t b, d, o;
    if (!wprog || wprog->seq != posted) return 0;
    d = wprog->done; o = wprog->over; b = wprog->bytes;
    __asm__ __volatile__ ("lwsync" ::: "memory");   /* the stream bytes after the progress word */
    if (wprog->seq != posted) return 0;
    *bytes = b > PS3RAY_WALK_CAP ? PS3RAY_WALK_CAP : b; *done = (int)d; *over = (int)o;
    return 1;
}
void ps3ray_walk_stats(unsigned *jobs, unsigned *ticks_sum, unsigned *over, unsigned *st_off)
{
    *jobs = echo ? echo->walk_jobs : 0u; *ticks_sum = echo ? echo->walk_ticks_sum : 0u;
    *over = echo ? echo->walk_over : 0u; *st_off = echo ? echo->walk_st_off : 0u;
}

int ps3ray_post(int sfactor, uint32_t vxbits, uint32_t vybits, const uint8_t *trace)
{
    if (!ps3ray_up()) return 0;
    /* r95: the table is released before the walk runs, so the previous job may still be
       walking; it is long done by the next frame, but wait (bounded) rather than assume */
    if (last_walk && echo->tail == posted && wprog && wprog->seq == posted && !wprog->done)
    {
        unsigned long long t0 = acps3_microseconds();
        while (!wprog->done && acps3_microseconds() - t0 < 4000ull) ;
        if (!wprog->done) { ps3ray_fail("walk-overran"); return 0; }
    }
    if (echo->tail != posted) { ps3ray_fail("post-while-busy"); return 0; }
    jobrec->bitmap_ea = (uint64_t)(uintptr_t)bitmap;
    jobrec->out_ea = (uint64_t)(uintptr_t)outbuf;
    jobrec->sfactor = (uint32_t)sfactor;
    jobrec->vxbits = vxbits;
    jobrec->vybits = vybits;
    jobrec->walk = 0;
    last_walk = 0;
    if (wreq_on && ps3ray_walk_up())
    {
        jobrec->walk = 1;
        memcpy(jobrec->lod, wreq.lod, sizeof(jobrec->lod));
        jobrec->odistbits = wreq.odistbits;
        jobrec->defer_ea = (uint64_t)(uintptr_t)deferbuf;
        jobrec->wout_ea = (uint64_t)(uintptr_t)woutbuf;
        jobrec->prog_ea = (uint64_t)(uintptr_t)wprog;
        last_walk = 1;
    }
    wreq_on = 0;
    memcpy(jobrec->trace, trace, sizeof(jobrec->trace));
    jobrec->seq = posted + 1u;
    lwsync_barrier();
    bell->head = ++posted;
    return 1;
}

static inline unsigned long long tb(void)
{
    unsigned long long t;
    __asm__ __volatile__ ("mftb %0" : "=r"(t));
    return t;
}

/* 1 = the posted job finished cleanly within `us`; rdist (RTK_NUMRAYS words) filled.
 * Spins: the wait is expected to be short (the job runs while the frame is set up). */
int ps3ray_collect(unsigned us, uint32_t *rdist, unsigned *waited_us)
{
    unsigned long long t0 = tb(), limit = (unsigned long long)us * 80ull;   /* 79.8 MHz timebase */
    unsigned bad0 = echo->bad;
    *waited_us = 0;
    while (echo->tail != posted)
    {
        if (echo->state != PS3RAY_RUNNING) { ps3ray_fail("not-running"); return 0; }
        if (tb() - t0 >= limit) { ps3ray_fail("timeout"); return 0; }
    }
    lwsync_barrier();
    *waited_us = (unsigned)((tb() - t0) / 80ull);
    if (echo->bad != bad0 || echo->bad) { ps3ray_fail("bad-record"); return 0; }
    memcpy(rdist, outbuf, RTK_NUMRAYS * sizeof(uint32_t));
    return 1;
}

void ps3ray_stats(unsigned *jobs, unsigned *ticks_last, unsigned *ticks_max, unsigned *ticks_sum)
{
    *jobs = echo ? echo->jobs : 0u;
    *ticks_last = echo ? echo->ticks : 0u;
    *ticks_max = echo ? echo->ticks_max : 0u;
    *ticks_sum = echo ? echo->ticks_sum_lo : 0u;
}

/* self test: a synthetic 128x128 map, two camera positions, against rtk_table on the PPU */
static int selftest(void)
{
    static uint32_t ref[RTK_NUMRAYS], got[RTK_NUMRAYS];
    static int nd[RTK_NUMRAYS];
    uint8_t trace[RTK_NUMRAYS4 / 8];
    const int sf = 7, ss = 1 << sf;
    int x, y, t, diffs = 0, ok = 1;
    unsigned w = 0;
    float pos[2][2] = { { 40.37f, 77.81f }, { 100.5f, 20.00390625f } };

    memset(bitmap, 0, RTK_BITMAP_BYTES);
    for (y = 0; y < ss; y++) for (x = 0; x < ss; x++)
        if (x < 2 || y < 2 || x >= ss - 2 || y >= ss - 2 || ((x * 7 + y * 13) % 29 == 0) || (x > 60 && x < 64 && y > 10 && y < 90))
            bitmap[(y << sf | x) >> 3] |= (uint8_t)(1u << (x & 7));
    for (t = 0; t < 2; t++)
    {
        uint32_t vx, vy;
        int i;
        memcpy(&vx, &pos[t][0], 4); memcpy(&vy, &pos[t][1], 4);
        for (i = 0; i < (int)sizeof(trace); i++) trace[i] = (uint8_t)(t ? 0xff : (i < 128 ? 0xff : 0x0f));
        rtk_table(bitmap, sf, vx, vy, trace, ref, nd);
        if (!ps3ray_post(sf, vx, vy, trace) || !ps3ray_collect(PS3RAY_START_US, got, &w)) { ok = 0; break; }
        for (i = 0; i < RTK_NUMRAYS; i++) if (ref[i] != got[i]) diffs++;
    }
    memset(bitmap, 0, RTK_BITMAP_BYTES);
    ok = ok && !diffs;
    acps3_bootlogf("ACPS3-SPURAY selftest diffs=%d spu_us=%u ls_top=%u -> %s\n", diffs,
                   echo ? (unsigned)(echo->ticks / 80u) : 0u, echo ? (unsigned)echo->ls_top : 0u,
                   ok ? "SPU ray table on" : "PPU ray table");
    if (!ok && ps3ray_up()) ps3ray_fail("selftest-mismatch");
    return ok;
}

/* r95: walk self test on the same synthetic map: the SPU's stream against wk_world on the PPU */
static int selftest_walk(void)
{
    static uint32_t got[RTK_NUMRAYS], st[WK_ST_WORDS];
    static uint8_t occ[PS3RAY_DEFER_MAX], occ0[RTK_BITMAP_BYTES], ref[PS3RAY_WALK_CAP];
    uint8_t trace[RTK_NUMRAYS4 / 8];
    const int sf = 7, ss = 1 << sf;
    int x, y, m, t, ok = 1, bad = 0;
    unsigned w = 0;
    uint32_t bytes = 0, refbytes = 0;
    float pos[2][2] = { { 40.37f, 77.81f }, { 100.5f, 20.00390625f } };

    memset(bitmap, 0, RTK_BITMAP_BYTES);
    for (y = 0; y < ss; y++) for (x = 0; x < ss; x++)
        if (x < 2 || y < 2 || x >= ss - 2 || y >= ss - 2 || ((x * 7 + y * 13) % 29 == 0) || (x > 60 && x < 64 && y > 10 && y < 90))
            bitmap[(y << sf | x) >> 3] |= (uint8_t)(1u << (x & 7));
    memset(deferbuf, 0, PS3RAY_DEFER_MAX);
    for (m = 1; m <= WK_MAX_MIP; m++)
    {
        int c = ss >> m;
        uint8_t *d = deferbuf + ps3ray_defer_off(sf, m);
        for (y = 0; y < c; y++) for (x = 0; x < c; x++)
            if ((x * 5 + y * 3 + m) % 4 != 0) d[(y * c + x) >> 3] |= (uint8_t)(0x80u >> ((y * c + x) & 7));
    }
    for (t = 0; t < 2 && ok; t++)
    {
        uint32_t vx, vy;
        int i, done = 0, over = 0;
        unsigned long long t0;
        ps3ray_walkreq req;
        wk_walk ww;
        memcpy(&vx, &pos[t][0], 4); memcpy(&vy, &pos[t][1], 4);
        for (i = 0; i < (int)sizeof(trace); i++) trace[i] = 0xff;
        req.lod[0] = 20 + t * 30; req.lod[1] = 40; req.lod[2] = 2 + t * 8; req.lod[3] = 60;
        { float od = t ? 1e16f : 90.0f; memcpy(&req.odistbits, &od, 4); }
        ps3ray_set_walk(&req);
        if (!ps3ray_post(sf, vx, vy, trace) || !ps3ray_collect(PS3RAY_START_US, got, &w)) { ok = 0; break; }
        t0 = acps3_microseconds();
        while (!(ps3ray_walk_poll(&bytes, &done, &over) && done) && acps3_microseconds() - t0 < PS3RAY_START_US) sysUsleep(50);
        if (!done) { bad = -1; ok = 0; break; }
        memset(&ww, 0, sizeof(ww));
        ww.v.rdist = got; ww.v.st = wk_build_st(got, st) ? st : NULL;
        memcpy(&ww.v.odist, &req.odistbits, 4); ww.v.vx = pos[t][0]; ww.v.vy = pos[t][1];
        ww.sf = sf;
        ww.lodleft = req.lod[0]; ww.lodright = req.lod[1]; ww.lodtop = req.lod[2]; ww.lodbot = req.lod[3];
        ww.occ[0] = occ0;
        for (m = 1; m <= WK_MAX_MIP; m++) { ww.defer[m] = deferbuf + ps3ray_defer_off(sf, m); ww.occ[m] = occ + ps3ray_defer_off(sf, m); }
        ww.out = ref; ww.cap = PS3RAY_WALK_CAP;
        wk_world(&ww);
        refbytes = ww.len;
        if (over || ww.overflow || bytes != refbytes || memcmp(ref, woutbuf, refbytes)) { bad++; ok = 0; }
    }
    memset(bitmap, 0, RTK_BITMAP_BYTES);
    memset(deferbuf, 0, PS3RAY_DEFER_MAX);
    acps3_bootlogf("ACPS3-SPUWALK selftest bad=%d stream %u/%u bytes spu_us=%u -> %s\n", bad, (unsigned)bytes, (unsigned)refbytes,
                   echo ? (unsigned)(echo->walk_ticks / 80u) : 0u, ok ? "SPU walk on" : "PPU walk");
    walk_ok = ok;
    return ok;
}

int ps3ray_start(void)
{
    sysSpuThreadGroupAttribute group_attr;
    sysSpuThreadAttribute thread_attr;
    sysSpuThreadArgument args;
    unsigned long long deadline;
    s32 rc;

    if (latched_off || up) return up;
    if (!acps3_dbg_spuray) { latched_off = 1; return 0; }

    bell = (ps3ray_bell *)memalign(128, sizeof(ps3ray_bell));
    echo = (ps3ray_echo *)memalign(128, sizeof(ps3ray_echo));
    jobrec = (ps3ray_job *)memalign(128, sizeof(ps3ray_job));
    bitmap = (uint8_t *)memalign(128, RTK_BITMAP_BYTES);
    outbuf = (uint32_t *)memalign(128, RTK_NUMRAYS * sizeof(uint32_t));
    deferbuf = (uint8_t *)memalign(128, PS3RAY_DEFER_MAX);
    woutbuf = (uint8_t *)memalign(128, PS3RAY_WALK_CAP);
    wprog = (volatile ps3ray_walkprog *)memalign(128, sizeof(ps3ray_walkprog));
    if (deferbuf) memset(deferbuf, 0, PS3RAY_DEFER_MAX);
    if (wprog) memset((void *)wprog, 0, sizeof(*wprog));
    if (!bell || !echo || !jobrec || !bitmap || !outbuf || !deferbuf || !woutbuf || !wprog)
    {
        acps3_bootlogf("ACPS3-SPURAY init: out of memory -> PPU ray table\n");
        latched_off = 1;
        return 0;
    }
    memset(bell, 0, sizeof(*bell));
    memset(echo, 0, sizeof(*echo));
    memset(jobrec, 0, sizeof(*jobrec));
    memset(bitmap, 0, RTK_BITMAP_BYTES);

    rc = sysSpuInitialize(6, 0);   /* already done by the SPU mixer: not fatal */
    acps3_bootlogf("ACPS3-SPURAY init sysSpuInitialize(6,0)=0x%08x\n", (unsigned)rc);
    rc = sysSpuImageImport(&image, spu_raytable_elf, 0);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPURAY init sysSpuImageImport=0x%08x -> PPU ray table\n", (unsigned)rc);
        latched_off = 1;
        return 0;
    }
    image_open = 1;

    sysSpuThreadGroupAttributeInitialize(group_attr);
    sysSpuThreadGroupAttributeName(group_attr, "ac_ray");
    rc = sysSpuThreadGroupCreate(&group, 1, 100, &group_attr);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPURAY group create=0x%08x -> PPU ray table\n", (unsigned)rc);
        latched_off = 1;
        return 0;
    }
    group_created = 1;

    sysSpuThreadAttributeInitialize(thread_attr);
    sysSpuThreadAttributeName(thread_attr, "spu_raytable");
    sysSpuThreadArgumentInitialize(args);
    args.arg0 = (u64)(uintptr_t)bell;
    args.arg1 = (u64)(uintptr_t)echo;
    args.arg2 = (u64)(uintptr_t)jobrec;
    rc = sysSpuThreadInitialize(&thread, group, 0, &image, &thread_attr, &args);
    if (rc == 0) rc = sysSpuThreadGroupStart(group);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPURAY thread start=0x%08x -> PPU ray table\n", (unsigned)rc);
        stop_group();
        latched_off = 1;
        return 0;
    }
    group_started = 1;

    deadline = acps3_microseconds() + PS3RAY_START_US;
    while (echo->state != PS3RAY_RUNNING && acps3_microseconds() < deadline) sysUsleep(100);
    if (echo->state != PS3RAY_RUNNING)
    {
        ps3ray_fail("no-running-state");
        return 0;
    }
    up = 1;
    if (!selftest()) return 0;
    {
        extern int acps3_dbg_spuwalk;
        if (acps3_dbg_spuwalk) { walk_testing = 1; selftest_walk(); walk_testing = 0; }
        else acps3_bootlogf("ACPS3-SPUWALK off (spuwalk=0)\n");
    }
    return 1;
}

void ps3ray_stop(void)
{
    unsigned long long deadline;
    if (group_started && bell && echo)
    {
        bell->quit = 1;
        lwsync_barrier();
        deadline = acps3_microseconds() + PS3RAY_START_US;
        while (echo->state != PS3RAY_EXITED && acps3_microseconds() < deadline) sysUsleep(100);
    }
    stop_group();
    if (image_open)
    {
        sysSpuImageClose(&image);
        image_open = 0;
    }
    up = 0;
}
