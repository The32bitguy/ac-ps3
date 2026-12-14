/* compare_pcm.c -- compare two interleaved s16be PCM files and report the
 * difference in 16-bit LSB units.
 *
 *   compare_pcm <a.raw> <b.raw> [channels]
 *
 * Used by tools/tests/spu_music_test.sh to put Tremor's output (written by the
 * harness) next to the libvorbis output: the two decoders are *not* expected to
 * be bit-identical (fixed point vs float), so the number this prints is the
 * honest measure of how far apart they are.  Done in its own process on files
 * so the result cannot be polluted by either decoder's heap state.
 */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

static unsigned char *slurp(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    unsigned char *p;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = (unsigned char *)malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
    fclose(f);
    *len = n;
    return p;
}

int main(int argc, char **argv)
{
    long la, lb, n, i, frames = 0;
    unsigned char *a, *b;
    double se = 0.0;
    int maxd = 0, ch = 2;

    if (argc < 3) { fprintf(stderr, "usage: %s a.raw b.raw [channels]\n", argv[0]); return 2; }
    if (argc > 3) ch = atoi(argv[3]);
    a = slurp(argv[1], &la);
    b = slurp(argv[2], &lb);
    if (!a || !b) { fprintf(stderr, "compare_pcm: cannot read input\n"); return 2; }

    n = la < lb ? la : lb;
    for (i = 0; i + 1 < n; i += 2)
    {
        int x = (short)((a[i] << 8) | a[i+1]);
        int y = (short)((b[i] << 8) | b[i+1]);
        int d = x - y;
        if (d < 0) d = -d;
        if (d > maxd) maxd = d;
        se += (double)d * (double)d;
        frames++;
    }
    printf("  compare_pcm : %ld frames, RMS %.3f LSB, max %d LSB, "
           "length delta %+ld bytes (%+ld frames)\n",
           frames, frames ? sqrt(se / (double)frames) : 0.0, maxd,
           la - lb, (la - lb) / (2L * (ch ? ch : 1)));
    free(a);
    free(b);
    return 0;
}
