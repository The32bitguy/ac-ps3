/* vorbis_ref.c -- the game's *current* decoder (libvorbis via libvorbisfile),
 * isolated in its own translation unit.
 *
 * It must not see third_party/ogg/include: that directory carries the vendored
 * libogg headers the SPE build needs, and they are not the ABI of the system
 * libvorbisfile.so this links against (different ogg_sync_state/ogg_stream_state
 * layout).  Mixing them compiles fine and then hands ov_read() a struct it does
 * not understand -- the first version of this harness did exactly that and
 * decoded garbage.  tools/tests/spu_music_test.sh compiles this file without the
 * vendored include paths for that reason.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vorbis/vorbisfile.h>

#include "vorbis_ref.h"

int vorbis_ref_decode(const char *path, unsigned char **out, size_t *out_len,
                      int *channels, long *rate)
{
    FILE *f = fopen(path, "rb");
    OggVorbis_File vf;
    unsigned char *buf = NULL;
    size_t len = 0, cap = 0;
    char tmp[4096];
    int bs;
    long got;

    *out = NULL;
    *out_len = 0;
    if (!f) return -1;
    if (ov_open_callbacks(f, &vf, NULL, 0, OV_CALLBACKS_NOCLOSE) < 0) { fclose(f); return -1; }

    {
        vorbis_info *vi = ov_info(&vf, -1);
        if (channels) *channels = vi->channels;
        if (rate) *rate = vi->rate;
    }

    for (;;)
    {
        got = ov_read(&vf, tmp, (int)sizeof(tmp), 1 /* big endian, as oggstream.cpp asks */,
                      2, 1, &bs);
        if (got == 0) break;
        if (got < 0) continue;
        if (len + (size_t)got > cap)
        {
            size_t ncap = cap ? cap * 2 : (size_t)1 << 21;
            unsigned char *nb;
            while (ncap < len + (size_t)got) ncap *= 2;
            nb = (unsigned char *)realloc(buf, ncap);
            if (!nb) { free(buf); ov_clear(&vf); fclose(f); return -1; }
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + len, tmp, (size_t)got);
        len += (size_t)got;
    }

    ov_clear(&vf);
    fclose(f);
    *out = buf;
    *out_len = len;
    return 0;
}
