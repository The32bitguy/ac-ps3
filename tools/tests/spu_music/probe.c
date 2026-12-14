/* probe.c -- scratch diagnostic: dump the first packets' headers and what
 * Tremor's headerin says about each.  Not part of the gate. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "music_ogg.h"
#include "spu/music_dec.h"

static int f_read(void *ctx, unsigned char *dst, int n)
{ size_t r = fread(dst,1,(size_t)n,(FILE*)ctx); if (r==0 && ferror((FILE*)ctx)) return -1; return (int)r; }
static int f_seek(void *ctx, long pos) { return fseek((FILE*)ctx,pos,SEEK_SET); }

int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    unsigned char *page = malloc(MO_MAX_PAGE), *pkt = malloc(MO_MAX_PACKET);
    mo_demux d; md_dec dec;
    int i;
    mo_init(&d, f, f_read, f_seek, page, MO_MAX_PAGE, pkt, MO_MAX_PACKET);
    md_init(&dec);
    for (i = 0; i < 6; i++)
    {
        const unsigned char *p; int n, r;
        r = mo_next_packet(&d, &p, &n);
        if (r != 1) { printf("packet %d: r=%d err=%d\n", i, r, d.err); break; }
        printf("packet %d: %d bytes, type %d, first: ", i, n, n ? p[0] : -1);
        { int k; for (k = 0; k < (n < 12 ? n : 12); k++) printf("%02x ", p[k]); }
        printf("\n");
        if (i == 0) {
            unsigned rate = (unsigned)p[12] | ((unsigned)p[13]<<8) | ((unsigned)p[14]<<16) | ((unsigned)p[15]<<24);
            printf("   channels=%d rate=%u blocksize byte=%02x (bs0=%d bs1=%d)\n",
                   p[11], rate, p[28], 1<<(p[28]&0xf), 1<<(p[28]>>4));
        }
        { int fr = md_feed(&dec, p, n);
          static unsigned char pcm[65536];
          int got, tot = 0;
          printf("   md_feed -> %d (headers now %d, err %d)\n", fr, dec.headers, dec.err);
          /* vorbis_synthesis_blockin() refuses a new block while PCM is still
           * unread, so every feed is followed by a full drain. */
          while ((got = md_drain(&dec, pcm, sizeof pcm)) > 0) tot += got;
          printf("   drained %d PCM bytes (ch %d, rate %ld, vi.rate %ld, vi.ch %d)\n",
                 tot, dec.channels, dec.rate, (long)dec.vi.rate, dec.vi.channels); }
    }
    return 0;
}
