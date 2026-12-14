/* music_pump.c -- packet blobs for the SPE music job, and the PPU-side
 * reference/fallback decoder (see music_pump.h). */
#include <string.h>

#include "music_pump.h"
#include "spu/music_dec.h"

static uint32_t mp_round4(uint32_t n) { return (n + 3u) & ~3u; }

int music_pump_open(music_pump *p, void *ctx,
                    int (*read_fn)(void *, unsigned char *, int),
                    int (*seek_fn)(void *, long),
                    unsigned char *page, int page_cap,
                    unsigned char *pkt, int pkt_cap,
                    unsigned char *blob, int blob_cap)
{
    memset(p, 0, sizeof(*p));
    p->page = page; p->page_cap = page_cap;
    p->pkt  = pkt;  p->pkt_cap  = pkt_cap;
    (void)blob; (void)blob_cap;
    md_init(&p->ppu_dec);
    p->started = 1;
    if (mo_init(&p->ogg, ctx, read_fn, seek_fn, page, page_cap, pkt, pkt_cap) != 0)
    {
        p->err = p->ogg.err;
        return -1;
    }
    return 0;
}

void music_pump_rewind(music_pump *p)
{
    mo_rewind(&p->ogg, 0);
    md_init(&p->ppu_dec);
    p->pcm_emitted = 0;
    p->eof = 0;
    p->started = 1;
    p->err = 0;
}

int music_pump_build(music_pump *p, unsigned char *blob, int blob_cap,
                     int *packets, int *bytes, int *flags)
{
    int used = 0, count = 0;

    *packets = 0;
    *bytes = 0;
    *flags = 0;
    if (p->err) return p->err;

    if (p->started) { *flags |= SPU_MUSIC_JOB_FIRST; p->started = 0; }

    if (blob_cap > MP_BLOB_MAX) blob_cap = MP_BLOB_MAX;

    /* A packet that did not fit in the previous blob is still in pkt[]; it goes
     * first, and it is guaranteed to fit (a single packet is <= pkt_cap). */
    if (p->pending_len > 0)
    {
        int len = p->pending_len;
        int need = 4 + (int)mp_round4((uint32_t)len);
        if (need > blob_cap) { p->err = MO_ERR_BIG; return p->err; }
        blob[0] = (unsigned char)((unsigned)len >> 24);
        blob[1] = (unsigned char)((unsigned)len >> 16);
        blob[2] = (unsigned char)((unsigned)len >> 8);
        blob[3] = (unsigned char)((unsigned)len);
        memcpy(blob + 4, p->pkt, (size_t)len);
        used = need;
        count = 1;
        p->pending_len = 0;
    }

    while (count < MP_PKT_MAX && used + 4 <= blob_cap)
    {
        const unsigned char *pkt;
        int len, r, need;

        r = mo_next_packet(&p->ogg, &pkt, &len);
        if (r == 0) { p->eof = 1; break; }
        if (r < 0) { p->err = r; return r; }
        if (len <= 0) continue;

        need = 4 + (int)mp_round4((uint32_t)len);
        if (used + need > blob_cap)
        {
            /* keep it for the next job: pkt points at p->pkt, which
             * mo_next_packet() will not touch again until the next call. */
            p->pending_len = len;
            break;
        }

        blob[used + 0] = (unsigned char)((unsigned)len >> 24);
        blob[used + 1] = (unsigned char)((unsigned)len >> 16);
        blob[used + 2] = (unsigned char)((unsigned)len >> 8);
        blob[used + 3] = (unsigned char)((unsigned)len);
        memcpy(blob + used + 4, pkt, (size_t)len);
        used += need;
        count++;
    }

    *packets = count;
    *bytes = used;
    /* 1 = job ready (count may be 0 only at end of stream: a flush job) */
    return 1;
}

/* The SPE's rule, mirrored: feed a packet only while its worst-case PCM still
 * fits, then drain everything the decoder holds.
 *
 * frame/worst are recomputed after every feed because the first three packets
 * are the stream *headers*: until they are in, there is no block size and no
 * frame size at all.  A "no frame size yet, give up" early return here is what
 * silently decoded nothing (the headers are what creates the frame size). */
static int mp_decode_packets(md_dec *d, const unsigned char *blob, int bytes,
                             int packets, int feed, unsigned char *dst, int dst_cap,
                             int *in_used)
{
    uint32_t pos = 0, out = 0;
    uint32_t worst = 0;
    int frame = 0;

    *in_used = 0;
    if (!feed) return 0;

    while (pos + 4 <= (uint32_t)bytes && packets-- > 0)
    {
        uint32_t len = ((uint32_t)blob[pos] << 24) | ((uint32_t)blob[pos+1] << 16) |
                       ((uint32_t)blob[pos+2] << 8) | (uint32_t)blob[pos+3];
        int produced;

        if (len == 0 || pos + 4 + len > (uint32_t)bytes) break;
        if (frame > 0 && out != 0 && out + worst > (uint32_t)dst_cap) break;
        if (md_feed(d, blob + pos + 4, (int)len) != MD_OK) break;

        frame = md_frame_bytes(d);
        if (frame <= 0) { pos += 4 + len; pos = (pos + 3u) & ~3u; continue; }
        worst = (uint32_t)(vorbis_info_blocksize(&d->vi, 1) / 2) * (uint32_t)frame;
        if (worst == 0 || worst > (uint32_t)dst_cap) worst = (uint32_t)dst_cap;

        for (;;)
        {
            if (out + (uint32_t)frame > (uint32_t)dst_cap) break;
            produced = md_drain(d, dst + out, dst_cap - (int)out);
            if (produced <= 0) break;
            out += (uint32_t)produced;
        }
        pos += 4 + len;
        pos = (pos + 3u) & ~3u;
    }
    *in_used = (int)pos;
    return (int)out;
}

int music_pump_ppu_decode(music_pump *p, const unsigned char *blob, int bytes,
                          int packets, int feed, unsigned char *dst, int dst_cap,
                          int *in_used)
{
    int r = mp_decode_packets(&p->ppu_dec, blob, bytes, packets, feed,
                              dst, dst_cap, in_used);
    if (r > 0) p->pcm_emitted += r;
    return r;
}

int music_pump_ppu_drain(music_pump *p, unsigned char *dst, int dst_cap)
{
    int frame = md_frame_bytes(&p->ppu_dec);
    int out = 0, produced;

    if (frame <= 0) return 0;
    for (;;)
    {
        if (out + frame > dst_cap) break;
        produced = md_drain(&p->ppu_dec, dst + out, dst_cap - out);
        if (produced <= 0) break;
        out += produced;
    }
    if (out > 0) p->pcm_emitted += out;
    return out;
}

/* Peek the identification header: channels, rate, block sizes.  Runs on the PPE
 * (or the host) before the first SPE job, because on the SPE path the PPU-side
 * decoder never sees the headers. */
int music_pump_peek(void *ctx,
                    int (*read_fn)(void *, unsigned char *, int),
                    int (*seek_fn)(void *, long),
                    long start, unsigned char *page, int page_cap,
                    unsigned char *pkt, int pkt_cap,
                    int *channels, long *rate, long *blocksizes)
{
    mo_demux d;
    const unsigned char *p;
    int n, r;

    if (channels) *channels = 0;
    if (rate) *rate = 0;
    if (blocksizes) { blocksizes[0] = 0; blocksizes[1] = 0; }

    if (mo_init(&d, ctx, read_fn, seek_fn, page, page_cap, pkt, pkt_cap) != 0) return -1;
    if (start && mo_rewind(&d, start) != 0) return -1;

    r = mo_next_packet(&d, &p, &n);
    if (r != 1 || n < 30) return -1;
    /* packet_type(1) + "vorbis"(6) + version(4) + channels(1) + rate(4) ... */
    if (p[0] != 0x01 || memcmp(p + 1, "vorbis", 6) != 0) return -1;

    if (channels) *channels = p[11];
    if (rate)     *rate = (long)((unsigned)p[12] | ((unsigned)p[13] << 8) |
                                 ((unsigned)p[14] << 16) | ((unsigned)p[15] << 24));
    if (blocksizes)
    {
        blocksizes[0] = 1L << (p[28] & 0x0f);
        blocksizes[1] = 1L << (p[28] >> 4);
    }
    return 0;
}
