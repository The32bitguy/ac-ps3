/* music_ogg.c -- minimal Ogg page/packet demuxer for one Vorbis stream. */
#include <string.h>

#include "music_ogg.h"

static int mo_fill(mo_demux *d, unsigned char *dst, int n)
{
    int got = 0;
    while (got < n)
    {
        int r = d->read ? d->read(d->ctx, dst + got, n - got) : -1;
        if (r < 0) { d->err = MO_ERR_IO; return -1; }
        if (r == 0) break;              /* EOF */
        got += r;
    }
    d->pos += got;
    return got;
}

int mo_init(mo_demux *d, void *ctx,
            int (*read_fn)(void *, unsigned char *, int),
            int (*seek_fn)(void *, long),
            unsigned char *scratch, int scratch_cap,
            unsigned char *pktbuf, int pkt_cap)
{
    memset(d, 0, sizeof(*d));
    d->ctx = ctx;
    d->read = read_fn;
    d->seek = seek_fn;
    d->page = scratch;
    d->page_cap = scratch_cap;
    d->pkt = pktbuf;
    d->pkt_cap = pkt_cap;
    d->serial = -1;
    d->pos = 0;
    if (!scratch || scratch_cap < MO_MAX_PAGE || !pktbuf || pkt_cap < 4096)
        { d->err = MO_ERR_PAGE; return -1; }
    return 0;
}

int mo_rewind(mo_demux *d, long offset)
{
    if (d->seek && d->seek(d->ctx, offset) != 0) { d->err = MO_ERR_IO; return -1; }
    d->pos = offset;
    d->page_loaded = 0;
    d->page_len = d->page_seg = d->page_nseg = 0;
    d->page_payload_pos = 0;
    d->pkt_len = 0;
    d->eos = 0;
    d->err = 0;
    return 0;
}

/* Read one whole page (header + lacing + payload) into d->page[]. */
static int mo_load_page(mo_demux *d)
{
    unsigned char *p;
    int nseg, i, payload;
    int got;

    d->page_loaded = 0;
    d->page_seg = 0;
    d->page_payload_pos = 0;

    for (;;)
    {
        /* header: capture "OggS"(4) version(1) flags(1) granule(8) serial(4)
         *         seq(4) crc(4) nseg(1)                                    */
        got = mo_fill(d, d->page, 27);
        if (got == 0) { d->eos = 1; return 0; }
        if (got < 27) { d->err = MO_ERR_PAGE; return -1; }
        if (memcmp(d->page, "OggS", 4) != 0) { d->err = MO_ERR_PAGE; return -1; }

        nseg = d->page[26];
        got = mo_fill(d, d->page + 27, nseg);
        if (got < nseg) { d->err = MO_ERR_PAGE; return -1; }

        payload = 0;
        for (i = 0; i < nseg; i++) payload += d->page[27 + i];

        if (27 + nseg + payload > d->page_cap) { d->err = MO_ERR_BIG; return -1; }
        got = mo_fill(d, d->page + 27 + nseg, payload);
        if (got < payload) { d->err = MO_ERR_PAGE; return -1; }

        d->page_len     = 27 + nseg + payload;
        d->page_nseg    = nseg;
        d->page_payload = 27 + nseg;

        {   /* one logical stream only; a different serial ends the stream. */
            int serial = (int)((unsigned)d->page[14] << 24 | (unsigned)d->page[15] << 16 |
                               (unsigned)d->page[16] << 8  | (unsigned)d->page[17]);
            if (d->serial < 0) d->serial = serial;
            else if (serial != d->serial) { d->eos = 1; return 0; }
        }
        d->page_loaded = 1;
        return 1;
    }
}

int mo_next_packet(mo_demux *d, const unsigned char **pkt, int *bytes)
{
    if (d->err) return d->err;

    d->pkt_len = 0;

    for (;;)
    {
        int lacing;

        if (!d->page_loaded)
        {
            int r = mo_load_page(d);
            if (r <= 0) return r;                 /* 0 = EOF, <0 = error */
            if (d->page_nseg == 0) { d->page_loaded = 0; continue; }
        }

        if (d->page_seg >= d->page_nseg) { d->page_loaded = 0; continue; }

        lacing = d->page[27 + d->page_seg];
        d->page_seg++;

        if (d->pkt_len + lacing > d->pkt_cap) { d->err = MO_ERR_BIG; return d->err; }

        if (lacing > 0)
        {
            if (d->page_payload_pos + lacing > d->page_len - d->page_payload)
                { d->err = MO_ERR_PAGE; return d->err; }
            memcpy(d->pkt + d->pkt_len, d->page + d->page_payload + d->page_payload_pos, lacing);
            d->pkt_len += lacing;
            d->page_payload_pos += lacing;
        }

        if (lacing < 255)
        {
            /* packet complete */
            *pkt = d->pkt;
            *bytes = d->pkt_len;
            return 1;
        }
        /* else: segment count 255 -> packet continues (possibly into the next
         * page, which the loop above will load; the continued flag is implied
         * by the previous page's last lacing value being 255). */
    }
}
