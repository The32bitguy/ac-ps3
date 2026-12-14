/* music_dec.h -- Tremor (fixed-point Vorbis) packet decoder wrapper.
 *
 * One implementation, compiled from the identical source by:
 *   * spu-gcc, inside the SPE music job   (src/ps3audio/spu/spu_music.c)
 *   * the host reference harness          (tools/tests/spu_music/harness.c)
 *   * the PPU-side fallback/reference     (src/ps3audio/music_pump.c)
 * That is what makes "tremor vs tremor is bit-exact" a checkable statement
 * rather than a hope: the SPE and the reference run the same integer code and
 * the wrapper writes PCM as explicit big-endian bytes, so nothing depends on
 * the host's byte order.
 *
 * Decoder state lives wherever the caller put the md_dec struct (SPE: Local
 * Store; host/PPU: heap).  Tremor allocates its own working set through
 * _ogg_malloc (ogg/os_types.h), i.e. newlib malloc on the SPE -- see the LS
 * budget in build-ps3-logs/w8p/r44/agent-spu-music.md.
 *
 * Contract: after every md_feed() that decoded an audio packet, call md_drain()
 * until it returns 0.  Tremor's vorbis_synthesis_blockin() refuses a new block
 * while PCM is still unread, so a missed drain turns into MD_ERR_BLOCKIN.
 */
#ifndef ACPS3_MUSIC_DEC_H
#define ACPS3_MUSIC_DEC_H

#include "ivorbiscodec.h"

#define MD_MAGIC 0x4d644431u  /* 'MdD1': md_init() has zeroed + initialised */
#define MD_HEADERS 3          /* identification, comment, setup            */

#define MD_OK 0
#define MD_ERR_SYNTH   (-1)   /* vorbis_synthesis() refused the packet      */
#define MD_ERR_BLOCKIN (-2)   /* vorbis_synthesis_blockin() failed          */
#define MD_ERR_HEADER  (-3)   /* vorbis_synthesis_headerin() rejected       */
#define MD_ERR_INIT    (-4)   /* vorbis_synthesis_init() failed             */
#define MD_ERR_NOMEM   (-5)   /* an allocation failed (SPE heap exhausted)  */

typedef struct {
    vorbis_info      vi;
    vorbis_comment   vc;
    vorbis_dsp_state vd;
    vorbis_block     vb;

    unsigned magic;   /* MD_MAGIC once md_init() ran on this struct        */
    int      headers; /* header packets accepted so far (0..MD_HEADERS)     */
    int      inited;  /* vorbis_synthesis_init() ran (all headers seen)     */
    int      err;     /* last MD_ERR_*                                      */
} md_dec;

/* Zero the state (releasing a previous stream's allocations) and make it ready
 * to accept the three header packets.  Returns MD_OK. */
int md_init(md_dec *d);

/* Feed exactly one Vorbis packet (its payload, no Ogg framing).  The first
 * three packets of the stream are the identification, comment and setup
 * headers; md_feed() sorts that out from d->headers.
 * Returns MD_OK or MD_ERR_*. */
int md_feed(md_dec *d, const unsigned char *data, int bytes);

/* Drain whatever PCM the decoder holds, as interleaved signed 16-bit
 * BIG-ENDIAN samples (the byte order the AL layer's S16 buffers use on this
 * platform, and the byte order a `short` store produced on a PowerPC).
 * Returns bytes written (<= max_bytes, a multiple of the frame size), 0 when
 * the decoder has nothing left. */
int md_drain(md_dec *d, unsigned char *dst, int max_bytes);

/* Bytes per PCM frame (2 * channels); 0 before the headers are in. */
int md_frame_bytes(const md_dec *d);

/* The stream's sample rate; 0 before the headers are in. */
long md_rate(const md_dec *d);

#endif /* ACPS3_MUSIC_DEC_H */
