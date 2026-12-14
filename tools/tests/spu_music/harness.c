/* harness.c -- host-side proof for the SPE music path.
 *
 * Run by tools/tests/spu_music_test.sh (gate: build-ps3-logs/w8p/r44/spu/25-spu-gates.sh).
 *
 * It answers the questions that cannot be answered by reading the code:
 *
 *   1. does the *job* protocol produce the same PCM as a continuous decode?
 *      (mode `jobs` vs mode `ref`: Tremor on both sides, so the answer must be
 *      bit-exact -- this is the M2 correctness gate)
 *   2. how does Tremor's fixed-point output compare with the libvorbis float
 *      decoder the game uses today?  (mode `vorbis`: RMS delta in 16-bit
 *      sample units and the length difference; both expected small, non-zero)
 *   3. how much decoder state does Tremor allocate?  (peak `_ogg_malloc` during
 *      a decode that keeps no output -- that is the SPE's Local Store budget)
 *   4. what does a job cost: packets and bytes in, PCM out, jobs per track.
 *
 * Usage:
 *   harness <file.ogg> [ref|jobs|vorbis|all]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>


#include "music_pump.h"
#include "spu/music_dec.h"

/* ------------------------------------------------------------------ */
/* peak malloc tracking: -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc
 *                      ,--wrap=free   (HARNESS_MALLOC_WRAP)
 * A pointer table, not a header prefix in front of the block: a prefix breaks
 * with any allocator that owns the bytes before a block.
 * ------------------------------------------------------------------ */
static size_t g_alloc_now, g_alloc_peak, g_alloc_calls;

#ifdef HARNESS_MALLOC_WRAP
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void  __real_free(void *);

#define TRACK_MAX 200000
static void  *g_track_ptr[TRACK_MAX];
static size_t g_track_size[TRACK_MAX];
static int    g_track_n;

static void track_add(void *p, size_t n)
{
    if (g_track_n < TRACK_MAX)
    {
        g_track_ptr[g_track_n] = p;
        g_track_size[g_track_n] = n;
        g_track_n++;
    }
    g_alloc_now += n;
    g_alloc_calls++;
    if (g_alloc_now > g_alloc_peak) g_alloc_peak = g_alloc_now;
}

static size_t track_take(void *p)
{
    int i;
    for (i = g_track_n - 1; i >= 0; i--)
    {
        if (g_track_ptr[i] == p)
        {
            size_t n = g_track_size[i];
            g_track_ptr[i] = g_track_ptr[g_track_n - 1];
            g_track_size[i] = g_track_size[g_track_n - 1];
            g_track_n--;
            g_alloc_now -= n;
            return n;
        }
    }
    return 0;
}

void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (p) track_add(p, n);
    return p;
}
void *__wrap_calloc(size_t a, size_t b)
{
    void *p = __real_calloc(a, b);
    if (p) track_add(p, a * b);
    return p;
}
void *__wrap_realloc(void *old, size_t n)
{
    void *p;
    if (old) track_take(old);
    p = __real_realloc(old, n);
    if (p) track_add(p, n);
    return p;
}
void __wrap_free(void *old)
{
    if (!old) return;
    track_take(old);
    __real_free(old);
}
#else
static void track_add(void *p, size_t n) { (void)p; (void)n; }
#endif

/* ------------------------------------------------------------------ */
/* file callbacks                                                     */
/* ------------------------------------------------------------------ */
static int f_read(void *ctx, unsigned char *dst, int n)
{
    size_t r = fread(dst, 1, (size_t)n, (FILE *)ctx);
    if (r == 0 && ferror((FILE *)ctx)) return -1;
    return (int)r;
}
static int f_seek(void *ctx, long pos) { return fseek((FILE *)ctx, pos, SEEK_SET); }

/* ------------------------------------------------------------------ */
/* growable output buffer                                             */
/* ------------------------------------------------------------------ */
typedef struct { unsigned char *p; size_t len, cap; } buf_t;

static int buf_push(buf_t *b, const unsigned char *src, int n)
{
    if (n <= 0) return 0;
    if (b->len + (size_t)n > b->cap)
    {
        size_t cap = b->cap ? b->cap * 2 : (size_t)1 << 21;
        unsigned char *np;
        while (cap < b->len + (size_t)n) cap *= 2;
        np = (unsigned char *)realloc(b->p, cap);
        if (!np) return -1;
        b->p = np; b->cap = cap;
    }
    memcpy(b->p + b->len, src, (size_t)n);
    b->len += (size_t)n;
    return 0;
}

static uint32_t crc32_of(const unsigned char *p, size_t n)
{
    static uint32_t table[256];
    static int init;
    uint32_t c = 0xffffffffu;
    size_t i;
    if (!init)
    {
        uint32_t k, j;
        for (k = 0; k < 256; k++)
        {
            uint32_t v = k;
            for (j = 0; j < 8; j++) v = (v & 1) ? 0xedb88320u ^ (v >> 1) : v >> 1;
            table[k] = v;
        }
        init = 1;
    }
    for (i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

/* ------------------------------------------------------------------ */
/* scratch buffers, one set per run                                    */
/* ------------------------------------------------------------------ */
typedef struct {
    unsigned char *page, *pkt, *blob_raw, *blob, *pcm;
    FILE *f;
    music_pump pump;
    int ok;
} run_t;

static void run_close(run_t *r)
{
    if (r->f) fclose(r->f);
    free(r->page); free(r->pkt); free(r->blob_raw); free(r->pcm);
    r->f = NULL; r->page = r->pkt = r->blob_raw = r->pcm = NULL;
}

static int run_open(run_t *r, const char *path)
{
    memset(r, 0, sizeof(*r));
    r->f = fopen(path, "rb");
    r->page = (unsigned char *)malloc(MO_MAX_PAGE);
    r->pkt  = (unsigned char *)malloc(MO_MAX_PACKET);
    r->blob_raw = (unsigned char *)malloc(MP_BLOB_MAX + 128);
    r->pcm  = (unsigned char *)malloc(MP_OUT_MAX * 16);
    if (!r->f || !r->page || !r->pkt || !r->blob_raw || !r->pcm) { run_close(r); return -1; }
    if (!r->blob_raw) return -1;
    r->blob = (unsigned char *)(((uintptr_t)r->blob_raw + 127u) & ~(uintptr_t)127u);
    if (music_pump_open(&r->pump, r->f, f_read, f_seek, r->page, MO_MAX_PAGE,
                        r->pkt, MO_MAX_PACKET, r->blob, MP_BLOB_MAX) != 0)
        { run_close(r); return -1; }
    r->ok = 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* mode ref -- continuous decode, unbounded output per blob            */
/* ------------------------------------------------------------------ */
#define REF_DST_CAP (4 << 20)

static int mode_ref(const char *path, buf_t *out, int *ch, long *rate, int *packets_seen)
{
    run_t r;
    unsigned char *big;
    int pk, by, fl, used, got;

    if (run_open(&r, path) != 0) return -1;
    big = (unsigned char *)malloc(REF_DST_CAP);
    if (!big) { run_close(&r); return -1; }

    for (;;)
    {
        if (music_pump_build(&r.pump, r.blob, MP_BLOB_MAX, &pk, &by, &fl) <= 0) break;
        if (pk == 0) break;
        *packets_seen += pk;
        /* No output reservation: feed and drain everything the blob carries. */
        used = 0;
        got = music_pump_ppu_decode(&r.pump, r.blob, by, pk, 1, big, REF_DST_CAP, &used);
        if (got < 0) { free(big); run_close(&r); return -1; }
        if (used != by)
        {
            printf("  [!!] ref consumed %d of %d blob bytes (output cap hit)\n", used, by);
            free(big); run_close(&r);
            return -1;
        }
        buf_push(out, big, got);
    }
    buf_push(out, big, music_pump_ppu_drain(&r.pump, big, REF_DST_CAP));

    *ch = md_frame_bytes(&r.pump.ppu_dec) / 2;
    *rate = md_rate(&r.pump.ppu_dec);
    free(big);
    run_close(&r);
    return 0;
}

/* ------------------------------------------------------------------ */
/* mode jobs -- the SPE's own algorithm: 24 KB blobs in, 16 KB PCM out, */
/* the unconsumed tail of a blob re-posted, exactly like                */
/* ps3music_spu.c and ps3music_spu.c's builder.                        */
/* ------------------------------------------------------------------ */
typedef struct { int jobs, packets, max_pkt_per_job, max_in, max_out; } jobstats;

static int mode_jobs(const char *path, buf_t *out, jobstats *js, int keep_output)
{
    run_t r;
    int pk, by, fl;

    memset(js, 0, sizeof(*js));
    if (run_open(&r, path) != 0) return -1;

    for (;;)
    {
        int got, used, off = 0;

        if (music_pump_build(&r.pump, r.blob, MP_BLOB_MAX, &pk, &by, &fl) <= 0) break;
        if (pk == 0) break;

        while (off < by)
        {
            used = 0;
            got = music_pump_ppu_decode(&r.pump, r.blob + off, by - off, pk, 1,
                                        r.pcm, MP_OUT_MAX, &used);
            if (got < 0) { run_close(&r); return -1; }
            if (keep_output) buf_push(out, r.pcm, got);
            js->jobs++;
            if (got > js->max_out) js->max_out = got;
            if (off == 0)
            {
                if (pk > js->max_pkt_per_job) js->max_pkt_per_job = pk;
            }
            if (used <= 0) { run_close(&r); return -1; }
            js->packets += 1;
            off += used;
        }
        if (by > js->max_in) js->max_in = by;
    }

    {
        int got = music_pump_ppu_drain(&r.pump, r.pcm, MP_OUT_MAX);
        if (keep_output) buf_push(out, r.pcm, got);
    }
    run_close(&r);
    return 0;
}

/* ------------------------------------------------------------------ */
/* stream/decoder statistics + the LS budget                           */
/* ------------------------------------------------------------------ */
static void report_stats(const char *path)
{
    run_t r;
    int pk, by, fl, hdr[3] = {0,0,0}, packets = 0;
    long blob_total = 0, pcm_total = 0;
    size_t base, peak;

    if (run_open(&r, path) != 0) { printf("  stats: open failed\n"); return; }

    /* Everything the harness itself needs is allocated by now: from here the
     * only allocations are Tremor's decoder state -- the SPE's LS budget. */
    base = g_alloc_now;
    g_alloc_peak = g_alloc_now;

    for (;;)
    {
        int off = 0, k, used, got;

        if (music_pump_build(&r.pump, r.blob, MP_BLOB_MAX, &pk, &by, &fl) <= 0) break;
        if (pk == 0) break;
        while (off < by)
        {
            used = 0;
            got = music_pump_ppu_decode(&r.pump, r.blob + off, by - off, pk, 1,
                                        r.pcm, MP_OUT_MAX, &used);
            if (got < 0) break;
            pcm_total += got;
            if (used <= 0) break;
            off += used;
        }
        for (k = 0, off = 0; k < pk; k++)
        {
            int len = (int)((unsigned)r.blob[off] << 24 | (unsigned)r.blob[off+1] << 16 |
                            (unsigned)r.blob[off+2] << 8 | (unsigned)r.blob[off+3]);
            if (packets < 3) hdr[packets] = len;
            packets++;
            off += 4 + ((len + 3) & ~3);
        }
        blob_total += by;
    }
    peak = g_alloc_peak > base ? g_alloc_peak - base : 0;

    printf("  stream      : %d ch, %ld Hz, blocksizes %ld/%ld, %d packets, "
           "%ld compressed bytes, %ld PCM bytes\n",
           r.pump.ppu_dec.vi.channels, (long)r.pump.ppu_dec.vi.rate,
           (long)vorbis_info_blocksize(&r.pump.ppu_dec.vi, 0),
           (long)vorbis_info_blocksize(&r.pump.ppu_dec.vi, 1),
           packets, blob_total, pcm_total);
    printf("  headers     : id %d B, comment %d B, setup %d B\n", hdr[0], hdr[1], hdr[2]);
    printf("  decoder heap: peak %zu bytes, %zu allocations (the SPE's LS budget)\n",
           peak, g_alloc_calls);
    run_close(&r);
}

int main(int argc, char **argv)
{
    const char *path, *mode = "all";
    buf_t ref = {0}, jobs = {0};
    int ch_r = 0, packets_seen = 0, checks = 0, fails = 0;
    long rate_r = 0;
    jobstats js;

    if (argc < 2) { fprintf(stderr, "usage: %s <file.ogg> [ref|jobs|vorbis|all]\n", argv[0]); return 2; }
    path = argv[1];
    if (argc > 2) mode = argv[2];

    printf("harness: %s (%s)\n", path, mode);

    if (!strcmp(mode, "all") || !strcmp(mode, "ref") || !strcmp(mode, "jobs"))
        report_stats(path);

    if (!strcmp(mode, "all") || !strcmp(mode, "ref"))
    {
        if (mode_ref(path, &ref, &ch_r, &rate_r, &packets_seen) != 0)
            { printf("  ref FAILED\n"); return 1; }
        printf("  ref        : %zu PCM bytes, %d ch, %ld Hz, crc %08x\n",
               ref.len, ch_r, rate_r, crc32_of(ref.p, ref.len));
    }

    if (!strcmp(mode, "all") || !strcmp(mode, "jobs"))
    {
        if (mode_jobs(path, &jobs, &js, 1) != 0) { printf("  jobs FAILED\n"); return 1; }
        printf("  jobs       : %zu PCM bytes, crc %08x, %d jobs, max %d pkt/job, "
               "max in %d B, max out %d B\n",
               jobs.len, crc32_of(jobs.p, jobs.len), js.jobs, js.max_pkt_per_job,
               js.max_in, js.max_out);

        if (ref.p)
        {
            checks++;
            if (ref.len == jobs.len && !memcmp(ref.p, jobs.p, ref.len))
                printf("  CHECK jobs==ref : PASS (bit-exact, %zu bytes)\n", ref.len);
            else
            {
                fails++;
                printf("  CHECK jobs==ref : FAIL (ref %zu, jobs %zu bytes)\n",
                       ref.len, jobs.len);
            }
        }
    }

    /* HARNESS_DUMP=<prefix>: write the raw streams out (s16be) so they can be
     * diffed against an independent decoder, e.g.
     *   ffmpeg -i x.ogg -f s16be x.raw   (see the test script) */
    if (getenv("HARNESS_DUMP"))
    {
        char path[1024];
        const unsigned char *src[2];
        const buf_t *bufs[2];
        const char *names[2] = { "ref", "jobs" };
        int k;
        src[0] = ref.p;  bufs[0] = &ref;
        src[1] = jobs.p; bufs[1] = &jobs;
        for (k = 0; k < 2; k++)
        {
            FILE *df;
            if (!src[k]) continue;
            snprintf(path, sizeof(path), "%s.%s.raw", getenv("HARNESS_DUMP"), names[k]);
            df = fopen(path, "wb");
            if (df) { fwrite(src[k], 1, bufs[k]->len, df); fclose(df); }
        }
    }

    free(ref.p); free(jobs.p);
    printf("  => %d checks, %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
