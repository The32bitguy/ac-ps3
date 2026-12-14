/* music_ogg.h -- minimal Ogg page/packet demuxer (PPU side only).
 *
 * The SPE never sees Ogg framing: the PPE splits the file into Vorbis packets
 * and hands the SPE whole packets (see spu_music_shared.h).  This is the
 * splitter.  Deliberately NOT libogg's framing.c: the demuxer needs no CRC, no
 * seeking table and no multiple logical streams -- it reads one sequential
 * Vorbis stream -- so this is ~150 lines instead of 1200, and it keeps the
 * whole container layer off the SPE where Local Store is the scarce resource.
 *
 * Usage:
 *   mo_init(&d, ctx, read_cb, seek_cb, buf, sizeof buf);
 *   while ((r = mo_next_packet(&d, &pkt, &len)) == 1) { ... pkt/len ... }
 *   r == 0 end of stream, r < 0 error.
 */
#ifndef ACPS3_MUSIC_OGG_H
#define ACPS3_MUSIC_OGG_H

#define MO_MAX_PACKET   (64 * 1024)   /* one Vorbis setup header is < 8 KB in practice */
#define MO_MAX_PAGE     (27 + 255 + 255 * 255)

typedef struct mo_demux {
    long pos;

    void *ctx;
    /* read: returns bytes read (0 = EOF, <0 = error); seek: 0 = ok. */
    int (*read)(void *ctx, unsigned char *dst, int n);
    int (*seek)(void *ctx, long pos);

    /* caller-owned scratch: MO_MAX_PAGE bytes for one whole page + packets */
    unsigned char *page;
    int            page_cap;

    int  page_len;        /* bytes valid in page[] (header+table+payload)   */
    int  page_seg;        /* segments already consumed                      */
    int  page_nseg;
    int  page_payload;    /* offset of payload inside page[]                */
    long page_payload_pos;/* bytes of payload consumed                      */
    int  page_loaded;
    int  serial;          /* logical stream serial (-1 = not chosen yet)    */

    /* packet being assembled */
    unsigned char *pkt;
    int            pkt_cap;
    int            pkt_len;

    int eos;
    int err;
} mo_demux;

/* Returns 0 on success.  `scratch` must hold MO_MAX_PAGE bytes, `pktbuf`
 * MO_MAX_PACKET bytes. */
int  mo_init(mo_demux *d, void *ctx,
             int (*read_fn)(void *, unsigned char *, int),
             int (*seek_fn)(void *, long),
             unsigned char *scratch, int scratch_cap,
             unsigned char *pktbuf, int pkt_cap);

/* Reposition to an absolute file offset (also clears the assembly state). */
int  mo_rewind(mo_demux *d, long offset);

/* 1 = a packet was produced, 0 = end of stream, < 0 = error. */
int  mo_next_packet(mo_demux *d, const unsigned char **pkt, int *bytes);

#define MO_ERR_IO    (-1)
#define MO_ERR_PAGE  (-2)
#define MO_ERR_BIG   (-3)   /* packet larger than pkt_cap           */
#define MO_ERR_DESYNC (-4)  /* continuation bit disagrees           */

#endif /* ACPS3_MUSIC_OGG_H */
