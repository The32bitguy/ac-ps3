/* music_pump.h -- the PPE side of the SPE music job: turn a music file into job
 * descriptors (packet blobs) and, when the SPE is unavailable, decode the same
 * packets with the same decoder on the PPU.
 *
 * This file is portable C on purpose: tools/tests/spu_music/harness.c compiles
 * it for the host, which is how the job batching is proven to be PCM-identical
 * to a straight decode of the same stream (tremor vs tremor, byte-exact).
 *
 * Port of the halo ps3_spu.c / ioquake3 ps3gl_spu.c pattern; see
 * build-ps3-logs/w8p/r44/agent-spu-music.md.
 */
#ifndef ACPS3_MUSIC_PUMP_H
#define ACPS3_MUSIC_PUMP_H

#include "music_ogg.h"
#include "spu/music_dec.h"
#include "spu/spu_music_shared.h"

#define MP_PKT_MAX      192                  /* packets per job at most        */
#define MP_BLOB_MAX     SPU_MUSIC_IN_MAX     /* 24 KB: two 16 KB MFC commands  */
#define MP_OUT_MAX      SPU_MUSIC_OUT_MAX    /* 16 KB PCM per job             */
#define MP_BLOB_SLACK   256                  /* DMA rounds up to 16 B          */

typedef struct music_pump {
    mo_demux ogg;

    /* decoder used when the SPE path is off or has been latched off */
    md_dec   ppu_dec;

    /* scratch (caller-owned, main memory) */
    unsigned char *page;      int page_cap;      /* MO_MAX_PAGE                */
    unsigned char *pkt;       int pkt_cap;       /* MO_MAX_PACKET              */

    long pcm_emitted;         /* bytes handed to the caller since rewind     */
    int  pending_len;         /* a packet that did not fit in the last blob, it
                               * is still in pkt[] and goes first next time   */
    int  eof;                 /* stream exhausted                            */
    int  started;             /* SPU_MUSIC_JOB_FIRST is pending              */
    int  err;
} music_pump;

/* `read_fn`/`seek_fn` read the container; `page`/`pkt` are scratch of
 * MO_MAX_PAGE / MO_MAX_PACKET bytes.  Returns 0 on success. */
int  music_pump_open(music_pump *p, void *ctx,
                     int (*read_fn)(void *, unsigned char *, int),
                     int (*seek_fn)(void *, long),
                     unsigned char *page, int page_cap,
                     unsigned char *pkt, int pkt_cap,
                     unsigned char *blob, int blob_cap);

/* Restart at the beginning of the file, discarding all decoder state (music
 * loop).  The next job carries SPU_MUSIC_JOB_FIRST. */
void music_pump_rewind(music_pump *p);

/* Read just the Vorbis identification header: channels, rate and the two block
 * sizes, then seek back to `start`.  The PPE needs those before the first job
 * (the AL buffer format needs the rate, and the SPE build has window tables
 * only up to a large block of 4096) -- on the SPE path the PPE decoder never
 * sees the headers, so they have to be peeked.
 * Returns 0 on success, < 0 when the stream is not Ogg Vorbis. */
int  music_pump_peek(void *ctx,
                     int (*read_fn)(void *, unsigned char *, int),
                     int (*seek_fn)(void *, long),
                     long start, unsigned char *page, int page_cap,
                     unsigned char *pkt, int pkt_cap,
                     int *channels, long *rate, long *blocksizes);

/* Fill `blob` (MP_BLOB_MAX bytes) with whole packets, and *packets / *bytes
 * with what was written.  Returns 1 when a job is ready, 0 at end of stream
 * (a final empty job flushes the decoder's tail), <0 on error.
 * `flags` receives SPU_MUSIC_JOB_FIRST on the first job after open/rewind. */
int  music_pump_build(music_pump *p, unsigned char *blob, int blob_cap,
                      int *packets, int *bytes, int *flags);

/* PPE fallback + reference path: decode the same packets the job would carry.
 * Writes interleaved BE16 PCM into dst, at most dst_cap bytes, appending to
 * whatever the decoder still holds.  *in_used returns the blob bytes consumed
 * (so a caller can re-post the remainder). */
int  music_pump_ppu_decode(music_pump *p, const unsigned char *blob, int bytes,
                           int packets, int feed, unsigned char *dst, int dst_cap,
                           int *in_used);

/* Drain PCM the PPU decoder still holds (end-of-stream tail). */
int  music_pump_ppu_drain(music_pump *p, unsigned char *dst, int dst_cap);

#endif /* ACPS3_MUSIC_PUMP_H */
