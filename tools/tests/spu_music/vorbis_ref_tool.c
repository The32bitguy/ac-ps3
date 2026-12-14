/* vorbis_ref_tool.c -- decode an .ogg with libvorbisfile (the decoder the game
 * uses today) and write interleaved s16 big-endian PCM.
 *
 *   vorbis_ref_tool <in.ogg> <out.raw>
 *
 * Kept as its own program rather than a mode of the harness so that the
 * comparison in tools/tests/spu_music_test.sh is between two independent
 * processes and two files on disk -- nothing one decoder does to its heap can
 * colour the other's result.
 */
#include <stdio.h>
#include <stdlib.h>

#include "vorbis_ref.h"

int main(int argc, char **argv)
{
    unsigned char *pcm = NULL;
    size_t len = 0;
    int ch = 0;
    long rate = 0;
    FILE *f;

    if (argc < 3) { fprintf(stderr, "usage: %s <in.ogg> <out.raw>\n", argv[0]); return 2; }
    if (vorbis_ref_decode(argv[1], &pcm, &len, &ch, &rate) != 0)
    {
        fprintf(stderr, "vorbis_ref_tool: cannot decode %s\n", argv[1]);
        return 1;
    }
    f = fopen(argv[2], "wb");
    if (!f) { free(pcm); return 1; }
    fwrite(pcm, 1, len, f);
    fclose(f);
    printf("  libvorbis  : %zu PCM bytes, %d ch, %ld Hz -> %s\n", len, ch, rate, argv[2]);
    free(pcm);
    return 0;
}
