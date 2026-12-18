/* ps3audio_spu.c - PPU side of the SPU sound-effect mixer (console build only).

   Starts spu/spu_mixer.c on one lv2 SPU thread, proves it with a self test,
   posts jobs that ps3audio.c builds, and on ANY failure terminates the thread
   group and latches the SPU off for the session, after which ps3audio.c mixes
   on the PPU exactly as before.  See spumix_shared.h for the rules and why.

   Every wait here is bounded (SPUMIX_START_US, the caller's job bound).  Logging
   is from this (the main) thread only.
*/
#include "ps3audio.h"
#include "ps3audio_spu.h"
#include "spumix_shared.h"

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
extern int acps3_dbg_spumix;

/* bin2s -a 64 names the symbol after the file: spu_mixer.elf -> spu_mixer_elf[] */
extern const unsigned char spu_mixer_elf[];

#define SPUMIX_START_US 100000u   /* thread start and self test, each */

static sysSpuImage image;
static sys_spu_group_t group;
static sys_spu_thread_t thread;
static int inited, image_open, group_created, group_started, up, latched_off;

static spumix_bell *bell;
static spumix_echo *echo;
static spumix_job  *jobrec;
static spumix_seg  *segbuf;
static uint32_t posted;

static void lwsync_barrier(void)
{
    __asm__ __volatile__ ("lwsync" ::: "memory");
}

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

void spumix_fail(const char *why)
{
    acps3_bootlogf("ACPS3-SPUMIX FAIL reason=%s posted=%u tail=%u state=%u stage=%u jobs=%u chunks=%u segs=%u bad=%u last_bad=%u -> PPU mixer\n",
                   why, (unsigned)posted, echo ? (unsigned)echo->tail : 0u,
                   echo ? (unsigned)echo->state : 0u, echo ? (unsigned)echo->stage : 0u,
                   echo ? (unsigned)echo->jobs : 0u, echo ? (unsigned)echo->chunks : 0u,
                   echo ? (unsigned)echo->segs : 0u, echo ? (unsigned)echo->bad : 0u,
                   echo ? (unsigned)echo->last_bad : 0u);
    up = 0;
    latched_off = 1;
    stop_group();
}

int spumix_up(void) { return up && !latched_off; }

spumix_seg *spumix_segbuf(void) { return segbuf; }

void spumix_counters(unsigned *jobs, unsigned *chunks, unsigned *segs, unsigned *badrec)
{
    *jobs = echo ? echo->jobs : 0u;
    *chunks = echo ? echo->chunks : 0u;
    *segs = echo ? echo->segs : 0u;
    *badrec = echo ? echo->bad : 0u;
}

void spumix_post(const spumix_job *j)
{
    *jobrec = *j;
    jobrec->seq = posted + 1u;
    lwsync_barrier();
    bell->head = ++posted;
}

int spumix_done(void)
{
    return echo->tail == posted;
}

/* 1 = the posted job finished cleanly within `us` microseconds of now */
int spumix_wait(unsigned us)
{
    unsigned long long deadline = acps3_microseconds() + us;
    while (!spumix_done())
    {
        if (echo->state != SPUMIX_RUNNING) return 0;
        if (acps3_microseconds() >= deadline) return 0;
        sysUsleep(50);
    }
    lwsync_barrier();
    return 1;
}

unsigned spumix_bad(void) { return echo ? echo->bad : 0u; }

/* ---- self test: a two-chunk job on synthetic PCM into a scratch ring,
   compared with the PPU running the same kernel ---- */
static int selftest(void)
{
    enum { TEST_RING = 512, MONO_FRAMES = 4096, STEREO_FRAMES = 2048 };
    short *mono = (short *)memalign(128, MONO_FRAMES * 2 + 32);
    short *stereo = (short *)memalign(128, STEREO_FRAMES * 4 + 32);
    short *ring16 = (short *)memalign(128, TEST_RING * 4);
    float *ringf = (float *)memalign(128, TEST_RING * 8);
    uint32_t *ctr = (uint32_t *)memalign(128, 128);
    float acc[SPUMIX_CHUNK_FRAMES * 2];
    short ref16[SPUMIX_CHUNK_FRAMES * 2];
    float reff[SPUMIX_CHUNK_FRAMES * 2];
    spumix_job j;
    int i, c, maxdiff = 0, ok = 0, nsegs = 0;

    if (!mono || !stereo || !ring16 || !ringf || !ctr) goto out;
    for (i = 0; i < MONO_FRAMES; i++) mono[i] = (short)(((i * 37) % 2001 - 1000) * 12);
    for (i = 0; i < STEREO_FRAMES * 2; i++) stereo[i] = (short)(((i * 53) % 1601 - 800) * 15);
    memset(ring16, 0, TEST_RING * 4);
    memset(ringf, 0, TEST_RING * 8);
    memset(ctr, 0, 128);

    /* chunk 0: mono at 22050 Hz (step 0.459) whole chunk, stereo relative step 1.9 half chunk
       chunk 1: mono continues, stereo panned (monosum) from frame 64 */
    for (c = 0; c < 2; c++)
    {
        spumix_seg *s = &segbuf[nsegs++];
        uint64_t step = (uint64_t)(22050.0 / 48000.0 * 4294967296.0 + 0.5);
        uint64_t pos = (uint64_t)c * SPUMIX_CHUNK_FRAMES * step;
        uint32_t f0 = (uint32_t)(pos >> 32);
        uint64_t lastpos = pos + (uint64_t)(SPUMIX_CHUNK_FRAMES - 1) * step;
        uint32_t w = (uint32_t)(lastpos >> 32) - f0 + 2u;
        uintptr_t a = (uintptr_t)(mono + f0);
        memset(s, 0, sizeof(*s));
        s->src_ea = a & ~(uintptr_t)15; s->src_skip = (uint32_t)(a & 15u);
        s->src_bytes = (s->src_skip + w * 2u + 15u) & ~15u;
        s->chunk = (uint32_t)c; s->out_off = 0; s->nout = SPUMIX_CHUNK_FRAMES; s->channels = 1;
        s->valid = w; s->frac = (uint32_t)pos; s->step_whole = (uint32_t)(step >> 32); s->step_frac = (uint32_t)step;
        s->gl = 0.5f; s->gr = 0.25f; s->rl = 0.001f; s->rr = -0.0005f;

        s = &segbuf[nsegs++];
        step = (uint64_t)(1.9 * 4294967296.0);
        pos = (uint64_t)(c * 128) * step;
        f0 = (uint32_t)(pos >> 32);
        lastpos = pos + (uint64_t)(127) * step;
        w = (uint32_t)(lastpos >> 32) - f0 + 2u;
        a = (uintptr_t)(stereo + f0 * 2u);
        memset(s, 0, sizeof(*s));
        s->src_ea = a & ~(uintptr_t)15; s->src_skip = (uint32_t)(a & 15u);
        s->src_bytes = (s->src_skip + w * 4u + 15u) & ~15u;
        s->chunk = (uint32_t)c; s->out_off = c ? 64u : 0u; s->nout = 128; s->channels = 2; s->monosum = (uint32_t)c;
        s->valid = w; s->frac = (uint32_t)pos; s->step_whole = (uint32_t)(step >> 32); s->step_frac = (uint32_t)step;
        s->gl = 0.7f; s->gr = 0.7f; s->rl = 0.0f; s->rr = 0.0f;
    }

    memset(&j, 0, sizeof(j));
    j.segs_ea = (uint64_t)(uintptr_t)segbuf;
    j.ring_ea = (uint64_t)(uintptr_t)ring16;
    j.ringf_ea = (uint64_t)(uintptr_t)ringf;
    j.write_ea = (uint64_t)(uintptr_t)ctr;
    j.nchunks = 2; j.nsegs = (uint32_t)nsegs; j.flags = SPUMIX_JOB_TEST;
    j.write_start = 0; j.ring_frames = TEST_RING;
    spumix_post(&j);
    if (!spumix_wait(SPUMIX_START_US))
    {
        spumix_fail("selftest-timeout");
        goto out;
    }

    for (c = 0; c < 2; c++)
    {
        memset(acc, 0, sizeof(acc));
        for (i = 0; i < nsegs; i++)
            if (segbuf[i].chunk == (uint32_t)c)
                spumix_kernel(acc, (const short *)(uintptr_t)(segbuf[i].src_ea + segbuf[i].src_skip), &segbuf[i]);
        spumix_clip(acc, ref16, reff, SPUMIX_CHUNK_FRAMES * 2);
        for (i = 0; i < SPUMIX_CHUNK_FRAMES * 2; i++)
        {
            int d = ref16[i] - ring16[c * SPUMIX_CHUNK_FRAMES * 2 + i];
            if (d < 0) d = -d;
            if (d > maxdiff) maxdiff = d;
        }
    }
    ok = (maxdiff <= 2 && ctr[0] == 2u * SPUMIX_CHUNK_FRAMES && echo->bad == 0);
    acps3_bootlogf("ACPS3-SPUMIX selftest chunks=2 segs=%d maxdiff=%d counter=%u bad=%u ls_top=%u -> %s\n",
                   nsegs, maxdiff, (unsigned)ctr[0], (unsigned)echo->bad, (unsigned)echo->ls_top,
                   ok ? "SPU mixer on" : "PPU mixer");
    if (!ok) spumix_fail("selftest-mismatch");

out:
    free(mono); free(stereo); free(ring16); free(ringf); free(ctr);
    return ok;
}

int spumix_start(void)
{
    sysSpuThreadGroupAttribute group_attr;
    sysSpuThreadAttribute thread_attr;
    sysSpuThreadArgument args;
    unsigned long long deadline;
    s32 rc;

    if (latched_off || up) return up;
    if (!acps3_dbg_spumix) return 0;

    if (!bell)
    {
        bell = (spumix_bell *)memalign(128, sizeof(spumix_bell));
        echo = (spumix_echo *)memalign(128, sizeof(spumix_echo));
        jobrec = (spumix_job *)memalign(128, sizeof(spumix_job));
        segbuf = (spumix_seg *)memalign(128, sizeof(spumix_seg) * SPUMIX_MAX_SEGS);
        if (!bell || !echo || !jobrec || !segbuf)
        {
            acps3_bootlogf("ACPS3-SPUMIX init: out of memory -> PPU mixer\n");
            latched_off = 1;
            return 0;
        }
        memset(bell, 0, sizeof(*bell));
        memset(echo, 0, sizeof(*echo));
        memset(jobrec, 0, sizeof(*jobrec));
    }

    if (!inited)
    {
        rc = sysSpuInitialize(6, 0);
        /* an earlier initialise by someone else is not fatal: try to go on */
        acps3_bootlogf("ACPS3-SPUMIX init sysSpuInitialize(6,0)=0x%08x\n", (unsigned)rc);
        inited = 1;
    }
    if (!image_open)
    {
        rc = sysSpuImageImport(&image, spu_mixer_elf, 0);
        if (rc != 0)
        {
            acps3_bootlogf("ACPS3-SPUMIX init sysSpuImageImport=0x%08x -> PPU mixer\n", (unsigned)rc);
            latched_off = 1;
            return 0;
        }
        image_open = 1;
    }

    sysSpuThreadGroupAttributeInitialize(group_attr);
    sysSpuThreadGroupAttributeName(group_attr, "ac_mixer");
    rc = sysSpuThreadGroupCreate(&group, 1, 100, &group_attr);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPUMIX group create=0x%08x -> PPU mixer\n", (unsigned)rc);
        latched_off = 1;
        return 0;
    }
    group_created = 1;

    sysSpuThreadAttributeInitialize(thread_attr);
    sysSpuThreadAttributeName(thread_attr, "spu_mixer");
    sysSpuThreadArgumentInitialize(args);
    args.arg0 = (u64)(uintptr_t)bell;
    args.arg1 = (u64)(uintptr_t)echo;
    args.arg2 = (u64)(uintptr_t)jobrec;
    rc = sysSpuThreadInitialize(&thread, group, 0, &image, &thread_attr, &args);
    if (rc == 0) rc = sysSpuThreadGroupStart(group);
    if (rc != 0)
    {
        acps3_bootlogf("ACPS3-SPUMIX thread start=0x%08x -> PPU mixer\n", (unsigned)rc);
        stop_group();
        latched_off = 1;
        return 0;
    }
    group_started = 1;

    deadline = acps3_microseconds() + SPUMIX_START_US;
    while (echo->state != SPUMIX_RUNNING && acps3_microseconds() < deadline) sysUsleep(100);
    if (echo->state != SPUMIX_RUNNING)
    {
        spumix_fail("no-running-state");
        return 0;
    }
    up = 1;
    if (!selftest()) return 0;
    return 1;
}

void spumix_stop(void)
{
    unsigned long long deadline;
    if (group_started && bell && echo)
    {
        bell->quit = 1;
        lwsync_barrier();
        deadline = acps3_microseconds() + SPUMIX_START_US;
        while (echo->state != SPUMIX_EXITED && acps3_microseconds() < deadline) sysUsleep(100);
    }
    stop_group();
    if (image_open)
    {
        sysSpuImageClose(&image);
        image_open = 0;
    }
    up = 0;
}
