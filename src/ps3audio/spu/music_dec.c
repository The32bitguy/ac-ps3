/* music_dec.c -- Tremor packet decoder wrapper (SPE + host reference).
 *
 * Nothing here is platform specific: it is plain integer C over Tremor's public
 * decode API, and it is the ONE decoder both the SPE job and the reference
 * harness run.  See music_dec.h for why that matters.
 */
#include <string.h>

#include "music_dec.h"
#include "misc.h"       /* MULT31/CLIP_TO_15, the same helpers vorbisfile.c uses */

/* libogg's oggpack reader (third_party/ogg/lib/bitwise.c) is part of the link;
 * ogg_packet is the only libogg type we touch. */
#include "ogg/ogg.h"

int md_init(md_dec *d)
{
    /* A re-init (music loop, or a new stream on the same SPE) must release
     * what Tremor allocated, or the SPE's Local Store heap leaks a whole
     * decoder per loop.  `magic` tells a fresh struct from an initialised one;
     * the SPE job keeps one decoder for its whole life. */
    if (d->magic == MD_MAGIC)
    {
        if (d->inited)
        {
            vorbis_dsp_clear(&d->vd);
            vorbis_block_clear(&d->vb);
        }
        vorbis_info_clear(&d->vi);
        vorbis_comment_clear(&d->vc);
    }

    memset(d, 0, sizeof(*d));
    /* vorbis_synthesis_headerin() requires an initialised vorbis_info (it
     * writes through vi->codec_setup) and vorbis_comment (it tests vc->vendor
     * to spot a repeated comment header) -- omitting these two is the classic
     * "OV_EBADHEADER on the identification header" bug. */
    vorbis_info_init(&d->vi);
    vorbis_comment_init(&d->vc);
    d->magic = MD_MAGIC;
    return MD_OK;
}

int md_frame_bytes(const md_dec *d)
{
    /* Read through vorbis_info rather than the cached copies: the info header
     * is the single source of truth for channels/rate, and nothing can go
     * stale between a re-init and the first decoded block. */
    return d->inited ? d->vi.channels * 2 : 0;
}

long md_rate(const md_dec *d)
{
    return d->vi.rate;
}

int md_feed(md_dec *d, const unsigned char *data, int bytes)
{
    ogg_packet op;

    if (!data || bytes <= 0) { d->err = MD_ERR_SYNTH; return d->err; }

    memset(&op, 0, sizeof(op));
    op.packet = (unsigned char *)data;
    op.bytes  = (long)bytes;
    op.b_o_s  = d->headers == 0 ? 1 : 0;
    op.e_o_s  = 0;
    op.granulepos = -1;
    op.packetno   = d->headers;

    if (d->headers < 3)
    {
        /* identification / comment / setup */
        if (vorbis_synthesis_headerin(&d->vi, &d->vc, &op) < 0)
        {
            d->err = MD_ERR_HEADER;
            return d->err;
        }
        d->headers++;

        if (d->headers == 3)
        {
            if (vorbis_synthesis_init(&d->vd, &d->vi) != 0)
            {
                d->err = MD_ERR_INIT;
                return d->err;
            }
            if (vorbis_block_init(&d->vd, &d->vb) != 0)
            {
                d->err = MD_ERR_INIT;
                return d->err;
            }
            d->inited   = 1;
        }
        return MD_OK;
    }

    if (!d->inited) { d->err = MD_ERR_INIT; return d->err; }

    if (vorbis_synthesis(&d->vb, &op) != 0)      { d->err = MD_ERR_SYNTH;   return d->err; }
    if (vorbis_synthesis_blockin(&d->vd, &d->vb) != 0) { d->err = MD_ERR_BLOCKIN; return d->err; }
    return MD_OK;
}

int md_drain(md_dec *d, unsigned char *dst, int max_bytes)
{
    ogg_int32_t **pcm;
    long samples;
    int  ch, j, frame;
    unsigned char *out = dst;

    if (!d->inited || max_bytes <= 0) return 0;

    samples = vorbis_synthesis_pcmout(&d->vd, &pcm);
    if (samples <= 0) return 0;

    frame = d->vi.channels * 2;
    if (samples > max_bytes / frame) samples = max_bytes / frame;
    if (samples <= 0) return 0;

    /* Written as explicit big-endian bytes rather than `*(short *)out = ...`:
     * on the SPE and on a PowerPC host that is the identical byte sequence, and
     * on an x86 reference host it is *still* the identical byte sequence, so
     * the comparison in tools/tests/spu_music is a codec comparison. */
    for (ch = 0; ch < d->vi.channels; ch++)
    {
        ogg_int32_t *src = pcm[ch];
        unsigned char *p = out + ch * 2;
        for (j = 0; j < (int)samples; j++)
        {
            ogg_int32_t v = CLIP_TO_15(src[j] >> 9);
            unsigned int u = (unsigned int)v;
            p[0] = (unsigned char)(u >> 8);
            p[1] = (unsigned char)(u & 0xff);
            p += frame;
        }
    }

    vorbis_synthesis_read(&d->vd, (int)samples);
    return (int)samples * frame;
}
