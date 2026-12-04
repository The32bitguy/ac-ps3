/*
 * ps3shot.c -- in-guest frame dump: RSX colour buffer -> PNG file.
 *
 * See ps3shot.h for the contract and the reasoning.  Three layers, top down:
 *
 *   ps3shot_capture()/ps3shot_capture_numbered()   source + write
 *   ps3shot_argb_to_rgb()                          A8R8G8B8 -> RGB24
 *   ps3shot_rgb_to_png()                           PNG encoder over zlib
 *
 * Build modes
 * -----------
 *   PS3 (build/config-client.mk defines it)   live RSX buffer + cellFs write
 *   -DPS3SHOT_HOST_NULL                       injected buffer + stdio write
 *
 * Everything below the source/write pair is identical in both modes, which is
 * the point: tools/tests/shot_test.c verifies the encoder and the conversion
 * against a decoder written from the PNG specification, not against us.
 *
 * Endianness: PNG is a big-endian format (chunk lengths and CRCs are 32-bit
 * big-endian), the PPU is big-endian too, but the encoder spells every field
 * out byte by byte anyway so the host (little-endian) produces the same bytes.
 * The RSX surface is A8R8G8B8 words; the R/G/B shifts below match
 * ps3gl_glapi.c:glReadPixels() exactly, so a screenshot and a glReadPixels()
 * of the same frame agree pixel for pixel.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps3shot.h"

#include <zlib.h>

#if defined(PS3) && !defined(PS3SHOT_HOST_NULL)
    /* The lv2 file system syscalls.  PSL1GHT has no <sys/fs.h>; this is the
     * header that declares sysFsOpen()/sysFsWrite()/sysFsClose()/sysFsMkdir()
     * (docs/build-ps3.md; src/ps3platform.cpp reaches for the same header).
     * sysFsOpen() takes five arguments here -- (path, oflags, &fd, arg, argsize)
     * -- and the open flags are SYS_O_*, not newlib's O_*. */
    #include <lv2/sysfs.h>

    /* The readback contract (and the prototype of PS3_RSX_GetColorBuffer()).
     * A C header with its own extern "C", so a C file may include it. */
    #include "ps3video.h"
#endif

/* ------------------------------------------------------------------------- */
/* build mode                                                                */
/* ------------------------------------------------------------------------- */

#if defined(PS3) && !defined(PS3SHOT_HOST_NULL)
    #define PS3SHOT_CONSOLE 1
#else
    #define PS3SHOT_CONSOLE 0
#endif

#if PS3SHOT_CONSOLE
/* src/ps3platform.h is a C++ header (it uses bool without including stdbool.h)
 * and it is included by C++ translation units only, so this C file declares
 * the one function it needs instead of including it.  Same prototype, same
 * C linkage (ps3platform.cpp defines it inside the header's extern "C"). */
extern char *acps3_resolve_path(const char *path, char *out, int outsize);
#endif

/* ------------------------------------------------------------------------- */
/* PNG constants                                                             */
/* ------------------------------------------------------------------------- */

static const uint8_t ps3shot_png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

#define PS3SHOT_PNG_BITDEPTH  8
#define PS3SHOT_PNG_COLORTYPE 2   /* truecolour RGB, no alpha: 3 bytes/pixel */
#define PS3SHOT_PNG_CMETHOD   0   /* deflate */
#define PS3SHOT_PNG_FMETHOD   0   /* adaptive filtering, but we only use 0 */
#define PS3SHOT_PNG_FILTER    0   /* "None": the scanline is stored verbatim */

/* signature + IHDR (4+4+13+4) + IDAT (4+4+data+4) + IEND (4+4+0+4) */
#define PS3SHOT_PNG_FIXED     (8 + 25 + 12 + 12)

/* ------------------------------------------------------------------------- */
/* helpers                                                                   */
/* ------------------------------------------------------------------------- */

const char *ps3shot_strerror(int err)
{
    switch (err)
    {
    case PS3SHOT_OK:      return "ok";
    case PS3SHOT_EARG:    return "bad argument";
    case PS3SHOT_ENOSRC:  return "no colour buffer";
    case PS3SHOT_ECOMP:   return "zlib compress2 failed";
    case PS3SHOT_ENOMEM:  return "out of memory";
    case PS3SHOT_ENOSPC:  return "buffer too small";
    case PS3SHOT_EIO:     return "write failed";
    case PS3SHOT_EBADSRC: return "source pitch too small";
    default:              return "unknown error";
    }
}

static void ps3shot_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* One PNG chunk: length, type, data, CRC(type+data).  Returns the position
 * after it, so the encoders below can be written as a chain of calls. */
static uint8_t *ps3shot_png_chunk(uint8_t *o, const char *type,
                                  const uint8_t *data, uint32_t len)
{
    uLong crc;

    ps3shot_put_be32(o, len);
    memcpy(o + 4, type, 4);
    crc = crc32(0L, (const Bytef *)(o + 4), 4);
    o += 8;

    if (data && len)
    {
        memcpy(o, data, (size_t)len);
        crc = crc32(crc, (const Bytef *)o, (uInt)len);
        o += len;
    }

    ps3shot_put_be32(o, (uint32_t)crc);
    return o + 4;
}

/* clamp+validate a frame geometry request */
static int ps3shot_check_geometry(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0) return PS3SHOT_EARG;
    if (width > PS3SHOT_MAX_DIM || height > PS3SHOT_MAX_DIM) return PS3SHOT_EARG;
    return PS3SHOT_OK;
}

/* ------------------------------------------------------------------------- */
/* encoder                                                                   */
/* ------------------------------------------------------------------------- */

size_t ps3shot_png_bound(uint32_t width, uint32_t height)
{
    size_t rawlen;

    if (ps3shot_check_geometry(width, height) != PS3SHOT_OK) return 0;

    /* one filter byte + width*3 colour bytes per row */
    rawlen = (size_t)height * ((size_t)width * 3 + 1);
    if (rawlen > (size_t)0x7ffffff0) return 0;   /* cannot be a valid uLong here */

    return (size_t)PS3SHOT_PNG_FIXED + (size_t)compressBound((uLong)rawlen);
}

int ps3shot_rgb_to_png(uint8_t *dst, size_t dstcap, const uint8_t *rgb,
                       uint32_t width, uint32_t height)
{
    uint8_t ihdr[13];
    uint8_t *raw, *o;
    size_t rawlen, bound, rowbytes;
    uLongf clen;
    uLong crc;
    uint32_t row;
    int rc;

    if (!dst || !rgb) return PS3SHOT_EARG;
    if (ps3shot_check_geometry(width, height) != PS3SHOT_OK) return PS3SHOT_EARG;

    bound = ps3shot_png_bound(width, height);
    if (!bound) return PS3SHOT_EARG;
    if (dstcap < bound) return PS3SHOT_ENOSPC;

    rowbytes = (size_t)width * 3;
    rawlen = (size_t)height * (rowbytes + 1);

    raw = (uint8_t *)malloc(rawlen);
    if (!raw) return PS3SHOT_ENOMEM;

    /* Filter type 0 ("None") on every scanline.  A real encoder would pick a
     * filter per row to help deflate; for a screenshot the extra pass is not
     * worth the code, and 0 keeps the stream trivially decodable in the test. */
    o = raw;
    for (row = 0; row < height; row++)
    {
        *o++ = PS3SHOT_PNG_FILTER;
        memcpy(o, rgb + (size_t)row * rowbytes, rowbytes);
        o += rowbytes;
    }

    memcpy(dst, ps3shot_png_sig, sizeof(ps3shot_png_sig));
    o = dst + sizeof(ps3shot_png_sig);

    /* IHDR: width, height, 8-bit, truecolour, deflate, filter 0, no interlace */
    ps3shot_put_be32(ihdr + 0, width);
    ps3shot_put_be32(ihdr + 4, height);
    ihdr[8]  = PS3SHOT_PNG_BITDEPTH;
    ihdr[9]  = PS3SHOT_PNG_COLORTYPE;
    ihdr[10] = PS3SHOT_PNG_CMETHOD;
    ihdr[11] = PS3SHOT_PNG_FMETHOD;
    ihdr[12] = 0;                        /* interlace: none */
    o = ps3shot_png_chunk(o, "IHDR", ihdr, 13);

    /* IDAT: compress straight into the output buffer, past the 8 bytes of
     * length+type, then fill those in and append the CRC.  One buffer, one
     * pass: on the console this halves the heap a 1080p dump needs. */
    clen = (uLongf)(dstcap - (size_t)(o - dst) - 8 - 4);
    if (clen > (uLongf)compressBound((uLong)rawlen))
        clen = (uLongf)compressBound((uLong)rawlen);

    rc = compress2(o + 8, &clen, raw, (uLong)rawlen, PS3SHOT_ZLEVEL);
    free(raw);
    if (rc != Z_OK) return PS3SHOT_ECOMP;

    ps3shot_put_be32(o, (uint32_t)clen);
    memcpy(o + 4, "IDAT", 4);
    crc = crc32(0L, (const Bytef *)(o + 4), 4);
    crc = crc32(crc, (const Bytef *)(o + 8), (uInt)clen);
    ps3shot_put_be32(o + 8 + clen, (uint32_t)crc);
    o += 8 + clen + 4;

    o = ps3shot_png_chunk(o, "IEND", NULL, 0);

    return (int)(o - dst);
}

/* ------------------------------------------------------------------------- */
/* A8R8G8B8 -> RGB24                                                         */
/* ------------------------------------------------------------------------- */

int ps3shot_argb_to_rgb(uint8_t *rgb, const void *argb, uint32_t argb_pitch,
                        uint32_t width, uint32_t height)
{
    uint32_t row, col;

    if (!rgb || !argb) return PS3SHOT_EARG;
    if (ps3shot_check_geometry(width, height) != PS3SHOT_OK) return PS3SHOT_EARG;
    if (argb_pitch < (size_t)width * 4) return PS3SHOT_EBADSRC;

    for (row = 0; row < height; row++)
    {
        const uint32_t *src = (const uint32_t *)((const uint8_t *)argb + (size_t)row * argb_pitch);
        uint8_t *dstrow = rgb + (size_t)row * (size_t)width * 3;

        for (col = 0; col < width; col++)
        {
            uint32_t px = src[col];

            dstrow[col * 3 + 0] = (uint8_t)(px >> 16);   /* R */
            dstrow[col * 3 + 1] = (uint8_t)(px >> 8);    /* G */
            dstrow[col * 3 + 2] = (uint8_t)px;           /* B */
        }
    }

    return PS3SHOT_OK;
}

/* ------------------------------------------------------------------------- */
/* frame source                                                              */
/* ------------------------------------------------------------------------- */

static const void *ps3shot_src;
static uint32_t ps3shot_src_pitch;
static uint32_t ps3shot_src_w;
static uint32_t ps3shot_src_h;

int ps3shot_set_source(const void *argb, uint32_t pitch, uint32_t width,
                       uint32_t height)
{
    if (!argb)
    {
        ps3shot_clear_source();
        return PS3SHOT_EARG;
    }
    if (ps3shot_check_geometry(width, height) != PS3SHOT_OK) return PS3SHOT_EARG;
    if (pitch < (size_t)width * 4) return PS3SHOT_EBADSRC;

    ps3shot_src       = argb;
    ps3shot_src_pitch = pitch;
    ps3shot_src_w     = width;
    ps3shot_src_h     = height;

    return PS3SHOT_OK;
}

void ps3shot_clear_source(void)
{
    ps3shot_src       = NULL;
    ps3shot_src_pitch = 0;
    ps3shot_src_w     = 0;
    ps3shot_src_h     = 0;
}

int ps3shot_has_source(void)
{
    return ps3shot_src != NULL;
}

/* Resolve where the pixels come from.  Injected buffer first (that is how the
 * host test drives the whole pipeline); otherwise the live RSX surface. */
static int ps3shot_resolve_source(const void **argb, uint32_t *pitch,
                                  uint32_t *width, uint32_t *height)
{
    if (ps3shot_src)
    {
        *argb   = ps3shot_src;
        *pitch  = ps3shot_src_pitch;
        *width  = ps3shot_src_w;
        *height = ps3shot_src_h;
        return PS3SHOT_OK;
    }

#if PS3SHOT_CONSOLE
    {
        /* The contract ps3gl_glapi.c:glReadPixels() relies on: A8R8G8B8, row 0
         * at the top, NULL before the first presented frame. */
        uint32_t p = 0, w = 0, h = 0;
        void *base = PS3_RSX_GetColorBuffer(&p, &w, &h);

        if (!base || !p || !w || !h) return PS3SHOT_ENOSRC;
        if (p < (size_t)w * 4) return PS3SHOT_EBADSRC;

        *argb   = base;
        *pitch  = p;
        *width  = w;
        *height = h;
        return PS3SHOT_OK;
    }
#else
    return PS3SHOT_ENOSRC;
#endif
}

/* ------------------------------------------------------------------------- */
/* output                                                                    */
/* ------------------------------------------------------------------------- */

#if PS3SHOT_CONSOLE

/* Make the directory part of an already resolved path, one level deep (which
 * is what "screenshots/ps3shot_1.png" needs).  Failures are ignored: if the
 * directory cannot be created, sysFsOpen() fails right after and the caller
 * gets PS3SHOT_EIO with the real error. */
static void ps3shot_mkdir_parent(const char *resolved)
{
    char dir[PS3SHOT_MAXPATH];
    char *slash;

    if (!resolved || strlen(resolved) >= sizeof(dir)) return;
    strcpy(dir, resolved);

    slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';

    sysFsMkdir(dir, 0777);
}

static int ps3shot_write_file(const char *path, const void *data, size_t size)
{
    char resolved[PS3SHOT_MAXPATH];
    s32 fd = -1;
    s32 rc;
    size_t done = 0;

    acps3_resolve_path(path, resolved, (int)sizeof(resolved));
    ps3shot_mkdir_parent(resolved);

    rc = sysFsOpen(resolved, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd, NULL, 0);
    if (rc != 0 || fd < 0)
    {
        printf("[ps3shot] sysFsOpen(%s) failed: 0x%08x\n", resolved, (unsigned)rc);
        return PS3SHOT_EIO;
    }

    while (done < size)
    {
        u64 written = 0;

        rc = sysFsWrite(fd, (const char *)data + done, (u64)(size - done), &written);
        if (rc != 0 || written == 0)
        {
            printf("[ps3shot] sysFsWrite(%s) failed: 0x%08x\n", resolved, (unsigned)rc);
            sysFsClose(fd);
            return PS3SHOT_EIO;
        }
        done += (size_t)written;
    }

    sysFsClose(fd);

    printf("[ps3shot] wrote %s (%u bytes)\n", resolved, (unsigned)size);
    return PS3SHOT_OK;
}

#else /* host-null: plain stdio, path used as given */

static int ps3shot_write_file(const char *path, const void *data, size_t size)
{
    FILE *fp = fopen(path, "wb");
    size_t done;

    if (!fp)
    {
        printf("[ps3shot] cannot open %s for writing\n", path);
        return PS3SHOT_EIO;
    }

    done = fwrite(data, 1, size, fp);
    if (done != size || fclose(fp) != 0)
    {
        printf("[ps3shot] short write to %s (%u of %u bytes)\n",
               path, (unsigned)done, (unsigned)size);
        return PS3SHOT_EIO;
    }

    printf("[ps3shot] wrote %s (%u bytes)\n", path, (unsigned)size);
    return PS3SHOT_OK;
}

#endif /* PS3SHOT_CONSOLE */

/* ------------------------------------------------------------------------- */
/* the pipeline                                                              */
/* ------------------------------------------------------------------------- */

int ps3shot_capture(const char *path)
{
    const void *argb = NULL;
    uint32_t pitch = 0, width = 0, height = 0;
    uint8_t *rgb = NULL;
    uint8_t *png = NULL;
    size_t bound, rgblen;
    int err, len;

    if (!path || !*path) return PS3SHOT_EARG;

    err = ps3shot_resolve_source(&argb, &pitch, &width, &height);
    if (err != PS3SHOT_OK)
    {
        printf("[ps3shot] %s: %s\n", path, ps3shot_strerror(err));
        return err;
    }

    err = ps3shot_check_geometry(width, height);
    if (err != PS3SHOT_OK) return err;

    rgblen = (size_t)width * (size_t)height * 3;
    bound  = ps3shot_png_bound(width, height);
    if (!bound) return PS3SHOT_EARG;

    rgb = (uint8_t *)malloc(rgblen);
    png = (uint8_t *)malloc(bound);
    if (!rgb || !png)
    {
        free(rgb);
        free(png);
        printf("[ps3shot] %s: out of memory (need %u + %u bytes)\n",
               path, (unsigned)rgblen, (unsigned)bound);
        return PS3SHOT_ENOMEM;
    }

    err = ps3shot_argb_to_rgb(rgb, argb, pitch, width, height);
    if (err == PS3SHOT_OK)
    {
        len = ps3shot_rgb_to_png(png, bound, rgb, width, height);
        if (len < 0) err = len;
        else         err = ps3shot_write_file(path, png, (size_t)len);
    }

    free(rgb);
    free(png);

    if (err != PS3SHOT_OK)
        printf("[ps3shot] %s: %s\n", path, ps3shot_strerror(err));

    return err;
}

int ps3shot_capture_numbered(const char *dir, unsigned index)
{
    char path[PS3SHOT_MAXPATH];
    int n;

    if (!dir || !*dir) dir = PS3SHOT_DEFAULT_DIR;

    n = snprintf(path, sizeof(path), "%s/ps3shot_%u.png", dir, index);
    if (n < 0 || (size_t)n >= sizeof(path)) return PS3SHOT_EARG;

    return ps3shot_capture(path);
}
