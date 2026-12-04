/*
zlib_compat.c - compress()/uncompress() for the host verification build.

Why this file exists: the host dev machine has no zlib development package
(no zlib.h / libz.a for mingw).  build/Makefile.host can build zlib from a
local copy of the zlib 1.3.1 sources that happens to be on the box (Ghidra
ships them), but that copy is missing uncompr.c and compress.c, which is
exactly the convenience API the AC engine calls (uncompress() in
src/tools.cpp and src/protocol.cpp).  This file supplies those two entry
points on top of the inflate/deflate stream API, written from the zlib
documented semantics.  It is NOT part of the PS3 build: on PS3 the real
zlib from ps3libraries is linked.

This file is host-build scaffolding only.
*/

#include <zlib.h>

/*
crc32() - the local zlib copy also lacks crc32.c (Ghidra does not use it), and
the AC engine does (package/index CRC checks in src/stream.cpp).  Standard
table-driven CRC-32, identical results to zlib's, table built on first use.
*/
static unsigned long acps3_crc_table[256];
static int acps3_crc_table_ready = 0;

static void acps3_crc_table_init(void)
{
    unsigned long c;
    int n, k;

    for(n = 0; n < 256; n++)
    {
        c = (unsigned long)n;
        for(k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        acps3_crc_table[n] = c;
    }
    acps3_crc_table_ready = 1;
}

uLong ZEXPORT crc32(uLong crc, const Bytef *buf, uInt len)
{
    if(buf == Z_NULL) return 0UL;             /* zlib: crc32(0, Z_NULL, 0) == 0 */
    if(!acps3_crc_table_ready) acps3_crc_table_init();

    crc = crc ^ 0xFFFFFFFFUL;
    while(len--) crc = acps3_crc_table[(crc ^ *buf++) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFUL;
}

/* Same contract as zlib's own uncompr.c. */
int ZEXPORT uncompress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen)
{
    z_stream stream;
    int err;

    stream.next_in = (z_const Bytef *)source;
    stream.avail_in = (uInt)sourceLen;
    stream.next_out = dest;
    stream.avail_out = (uInt)(*destLen);
    stream.zalloc = (alloc_func)0;
    stream.zfree = (free_func)0;
    stream.opaque = (voidpf)0;

    err = inflateInit(&stream);
    if(err != Z_OK) return err;

    err = inflate(&stream, Z_FINISH);
    if(err != Z_STREAM_END)
    {
        inflateEnd(&stream);
        /* incomplete input, or the caller's buffer was too small */
        if(err == Z_NEED_DICT || (err == Z_BUF_ERROR && stream.avail_in == 0)) return Z_DATA_ERROR;
        return err;
    }

    *destLen = stream.total_out;
    return inflateEnd(&stream);
}

/* Same contract as zlib's own compress.c. */
int ZEXPORT compress2(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen, int level)
{
    z_stream stream;
    int err;

    stream.next_in = (z_const Bytef *)source;
    stream.avail_in = (uInt)sourceLen;
    stream.next_out = dest;
    stream.avail_out = (uInt)(*destLen);
    stream.zalloc = (alloc_func)0;
    stream.zfree = (free_func)0;
    stream.opaque = (voidpf)0;

    err = deflateInit(&stream, level);
    if(err != Z_OK) return err;

    err = deflate(&stream, Z_FINISH);
    if(err != Z_STREAM_END)
    {
        deflateEnd(&stream);
        return err == Z_OK ? Z_BUF_ERROR : err;
    }

    *destLen = stream.total_out;
    return deflateEnd(&stream);
}

int ZEXPORT compress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen)
{
    return compress2(dest, destLen, source, sourceLen, Z_DEFAULT_COMPRESSION);
}

uLong ZEXPORT compressBound(uLong sourceLen)
{
    return sourceLen + (sourceLen >> 12) + (sourceLen >> 14) + (sourceLen >> 25) + 13;
}
