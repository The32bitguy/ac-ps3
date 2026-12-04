/*
 * shot_test.c -- host (PS3SHOT_HOST_NULL) test for src/ps3shot.c.
 *
 * Build & run, from the repo root:
 *   tools/tests/shot_test.sh
 * which compiles src/ps3shot.c with
 *   gcc -std=gnu99 -Wall -Wextra -O2 -DPS3SHOT_HOST_NULL -Isrc
 * links it against zlib (-lz, or the bundled copy this box has), and runs the
 * binary.  Build log and run output are pasted into
 * docs/renderer-integration.md ("Frame dump / screenshots (wave 4)").
 *
 * What is verified, in the order it runs:
 *   1. ps3shot_png_bound(): the size contract capture() allocates against
 *   2. the whole pipeline -- injected A8R8G8B8 frame -> ps3shot_capture() ->
 *      PNG file -> DECODED BACK by the independent decoder below -> compared
 *      pixel for pixel against the RGB the test computes itself
 *   3. chunk-level correctness of that file: PNG signature, IHDR fields, every
 *      chunk CRC recomputed, one IDAT, IEND last, filter bytes all 0
 *   4. odd geometries (1x1, 3x2, 641x479) through ps3shot_rgb_to_png()
 *   5. the numbered helper ps3shot_capture_numbered() (wave 5's entry point)
 *   6. the failure paths (no source, bad args, short buffer, unwritable path)
 *
 * The decoder is deliberately a second implementation, written from the PNG
 * spec (chunk walk, crc32 per chunk, zlib uncompress, filter reconstruction
 * 0..4) and not from the encoder: if the encoder ever writes a wrong CRC, a
 * wrong filter prefix or a wrong IHDR, this fails.  tools/tests/shot_test.sh
 * additionally re-decodes the same files with python3's zlib, when present.
 *
 * Every produced file is listed in <outdir>/manifest.txt as
 *   <file> <width> <height> <crc32 of the decoded RGB, 8 hex digits>
 * which is what the python cross-check compares against.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "ps3shot.h"

static int failures = 0;
static int checks = 0;

static void check(int ok, const char *what)
{
    checks++;
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ------------------------------------------------------------------------- */
/* fixtures                                                                  */
/* ------------------------------------------------------------------------- */

#define ARGB(a, r, g, b) (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | \
                          ((uint32_t)(g) << 8) | (uint32_t)(b))

/* 5x7 pixel font, five bits per row (bit 4 = leftmost column).  Just enough
 * glyphs to put "ACPS3" into the frame: a real glyph shape exercises the
 * encoder differently from a smooth gradient (sharp edges, long runs, pure
 * white on pure black). */
struct glyph { char c; unsigned char rows[7]; };

static const struct glyph ps3shot_font[] = {
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { '3', { 0x1F, 0x02, 0x04, 0x0C, 0x02, 0x11, 0x0E } },
    { 0,   { 0, 0, 0, 0, 0, 0, 0 } }
};

/* Draw `text` with that font at (x0,y0), each font pixel a `scale`x`scale`
 * block, writing ARGB into the frame. */
static void draw_text(uint32_t *argb, uint32_t w, uint32_t h,
                      int x0, int y0, int scale, uint32_t ink, const char *text)
{
    int cx = x0;

    for (; *text; text++)
    {
        const struct glyph *g;
        int gy, gx;

        for (g = ps3shot_font; g->c; g++)
            if (g->c == *text) break;
        if (!g->c) { cx += 6 * scale; continue; }

        for (gy = 0; gy < 7; gy++)
        {
            for (gx = 0; gx < 5; gx++)
            {
                int sx, sy;

                if (!(g->rows[gy] & (0x10 >> gx))) continue;

                for (sy = 0; sy < scale; sy++)
                {
                    int py = y0 + gy * scale + sy;
                    uint32_t *row;

                    if (py < 0 || py >= (int)h) continue;
                    row = argb + (size_t)py * w;

                    for (sx = 0; sx < scale; sx++)
                    {
                        int px = cx + gx * scale + sx;
                        if (px < 0 || px >= (int)w) continue;
                        row[px] = ink;
                    }
                }
            }
        }

        cx += 6 * scale;      /* 5 columns + 1 of tracking */
    }
}

/* A synthetic A8R8G8B8 frame: a two-axis gradient with a varying alpha (the
 * RSX scanout is A8R8G8B8, so alpha must be ignored, not multiplied in),
 * "ACPS3" in white, and a one-pixel border. */
static uint32_t *make_frame(uint32_t w, uint32_t h)
{
    uint32_t *argb = (uint32_t *)malloc((size_t)w * h * 4);
    uint32_t x, y;

    if (!argb) return NULL;

    for (y = 0; y < h; y++)
    {
        for (x = 0; x < w; x++)
        {
            uint32_t r = (uint32_t)((x * 255u) / (w > 1 ? w - 1 : 1));
            uint32_t g = (uint32_t)((y * 255u) / (h > 1 ? h - 1 : 1));
            uint32_t b = (uint32_t)(((x + y) * 3u) & 0xFFu);
            uint32_t a = (uint32_t)((x * 7u + y * 13u) & 0xFFu);

            argb[(size_t)y * w + x] = ARGB(a, r, g, b);
        }
    }

    if (w > 2 && h > 2)
    {
        /* border: pure black, long runs of one value */
        for (x = 0; x < w; x++)
        {
            argb[x]                   = ARGB(0xFF, 0, 0, 0);
            argb[(size_t)(h - 1) * w + x] = ARGB(0xFF, 0, 0, 0);
        }
        for (y = 0; y < h; y++)
        {
            argb[(size_t)y * w]         = ARGB(0xFF, 0, 0, 0);
            argb[(size_t)y * w + (w - 1)] = ARGB(0xFF, 0, 0, 0);
        }

        draw_text(argb, w, h, 4, 4, 3, ARGB(0xFF, 0xFF, 0xFF, 0xFF), "ACPS3");
    }

    return argb;
}

/* The RGB the module is supposed to produce, computed here from the fixture by
 * the spec (A8R8G8B8 word, R in bits 16..23) rather than by calling the module. */
static uint8_t *expect_rgb(const uint32_t *argb, uint32_t w, uint32_t h)
{
    uint8_t *rgb = (uint8_t *)malloc((size_t)w * h * 3);
    uint32_t i, n = w * h;

    if (!rgb) return NULL;
    for (i = 0; i < n; i++)
    {
        rgb[i * 3 + 0] = (uint8_t)((argb[i] >> 16) & 0xFFu);
        rgb[i * 3 + 1] = (uint8_t)((argb[i] >> 8) & 0xFFu);
        rgb[i * 3 + 2] = (uint8_t)(argb[i] & 0xFFu);
    }
    return rgb;
}

/* ------------------------------------------------------------------------- */
/* independent PNG decoder (from the spec, not from the encoder)              */
/* ------------------------------------------------------------------------- */

typedef struct
{
    uint32_t w;
    uint32_t h;
    uint8_t *rgb;       /* w*h*3 */
    int      chunks;    /* chunks seen, IEND included */
    int      idat_chunks;
    int      filters_invalid;   /* scanlines whose filter byte was not 0 */
    int      filters_reconstructed;  /* scanlines decoded through filter 1..4 */
} decoded_image;

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);

    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static int png_decode(const uint8_t *png, size_t len, decoded_image *out,
                      char *why, size_t whylen)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    uint8_t *idat = NULL;
    size_t idat_len = 0, pos = 8;
    int seen_ihdr = 0, seen_iend = 0;
    uint32_t w = 0, h = 0;

    memset(out, 0, sizeof(*out));
    why[0] = '\0';

    if (len < 8 || memcmp(png, sig, 8) != 0)
    {
        snprintf(why, whylen, "not a PNG (bad signature)");
        return 0;
    }

    while (pos + 12 <= len && !seen_iend)
    {
        uint32_t clen = get_be32(png + pos);
        const uint8_t *ctype = png + pos + 4;
        const uint8_t *cdata = png + pos + 8;
        uint32_t want_crc = get_be32(cdata + clen);
        uLong crc = crc32(0L, (const Bytef *)ctype, 4);

        if (clen > len || pos + 12 + (size_t)clen > len)
        {
            snprintf(why, whylen, "chunk %u overruns the file", (unsigned)clen);
            goto fail;
        }

        crc = crc32(crc, (const Bytef *)cdata, (uInt)clen);
        if ((uint32_t)crc != want_crc)
        {
            snprintf(why, whylen, "CRC mismatch in chunk '%.4s' (got %08x want %08x)",
                     (const char *)ctype, (unsigned)crc, (unsigned)want_crc);
            goto fail;
        }

        out->chunks++;

        if (!memcmp(ctype, "IHDR", 4))
        {
            if (seen_ihdr || clen != 13)
            {
                snprintf(why, whylen, "bad IHDR (duplicate or length %u)", (unsigned)clen);
                goto fail;
            }
            w = get_be32(cdata + 0);
            h = get_be32(cdata + 4);
            if (!w || !h || w > PS3SHOT_MAX_DIM || h > PS3SHOT_MAX_DIM)
            {
                snprintf(why, whylen, "bad IHDR geometry %ux%u", (unsigned)w, (unsigned)h);
                goto fail;
            }
            if (cdata[8] != 8 || cdata[9] != 2 || cdata[10] != 0 ||
                cdata[11] != 0 || cdata[12] != 0)
            {
                snprintf(why, whylen, "IHDR not 8-bit truecolour non-interlaced "
                         "(depth %u type %u cm %u fm %u il %u)",
                         (unsigned)cdata[8], (unsigned)cdata[9], (unsigned)cdata[10],
                         (unsigned)cdata[11], (unsigned)cdata[12]);
                goto fail;
            }
            seen_ihdr = 1;
        }
        else if (!memcmp(ctype, "IDAT", 4))
        {
            uint8_t *bigger = (uint8_t *)realloc(idat, idat_len + clen);
            if (!bigger)
            {
                snprintf(why, whylen, "out of memory collecting IDAT");
                goto fail;
            }
            idat = bigger;
            memcpy(idat + idat_len, cdata, clen);
            idat_len += clen;
            out->idat_chunks++;
        }
        else if (!memcmp(ctype, "IEND", 4))
        {
            seen_iend = 1;
        }
        /* any other chunk is legal and skipped */

        pos += 12 + clen;
    }

    if (!seen_ihdr || !idat_len || !seen_iend)
    {
        snprintf(why, whylen, "missing %s%s%s chunk",
                 seen_ihdr ? "" : "IHDR ", idat_len ? "" : "IDAT ",
                 seen_iend ? "" : "IEND");
        goto fail;
    }

    {
        size_t rowbytes = (size_t)w * 3, rawlen = (size_t)h * (rowbytes + 1);
        uint8_t *raw = (uint8_t *)malloc(rawlen);
        uLongf got = (uLongf)rawlen;
        uint32_t row;

        if (!raw)
        {
            snprintf(why, whylen, "out of memory for the raw scanlines");
            goto fail;
        }
        if (uncompress(raw, &got, idat, (uLong)idat_len) != Z_OK || got != rawlen)
        {
            snprintf(why, whylen, "zlib stream did not inflate to %u bytes (%u)",
                     (unsigned)rawlen, (unsigned)got);
            free(raw);
            goto fail;
        }

        out->rgb = (uint8_t *)malloc((size_t)w * h * 3);
        if (!out->rgb)
        {
            snprintf(why, whylen, "out of memory for the decoded image");
            free(raw);
            goto fail;
        }

        for (row = 0; row < h; row++)
        {
            const uint8_t *src = raw + (size_t)row * (rowbytes + 1);
            uint8_t *dst = out->rgb + (size_t)row * rowbytes;
            const uint8_t *up = row ? dst - rowbytes : NULL;
            uint8_t filter = src[0];
            size_t i;

            src++;

            if (filter != 0) out->filters_invalid++;
            if (filter > 4)
            {
                snprintf(why, whylen, "row %u: unknown filter %u",
                         (unsigned)row, (unsigned)filter);
                free(raw);
                goto fail;
            }
            if (filter) out->filters_reconstructed++;

            for (i = 0; i < rowbytes; i++)
            {
                int x = src[i];
                int a = (i >= 3) ? dst[i - 3] : 0;
                int b = up ? up[i] : 0;
                int c = (up && i >= 3) ? up[i - 3] : 0;

                switch (filter)
                {
                case 0: break;
                case 1: x = (x + a) & 0xFF; break;
                case 2: x = (x + b) & 0xFF; break;
                case 3: x = (x + ((a + b) >> 1)) & 0xFF; break;
                case 4: x = (x + paeth(a, b, c)) & 0xFF; break;
                }
                dst[i] = (uint8_t)x;
            }
        }

        free(raw);
    }

    out->w = w;
    out->h = h;
    free(idat);
    return 1;

fail:
    free(idat);
    free(out->rgb);
    out->rgb = NULL;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* file helpers                                                              */
/* ------------------------------------------------------------------------- */

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    uint8_t *buf;
    long size;

    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    size = ftell(fp);
    if (size <= 0) { fclose(fp); return NULL; }
    rewind(fp);

    buf = (uint8_t *)malloc((size_t)size);
    if (buf && fread(buf, 1, (size_t)size, fp) != (size_t)size)
    {
        free(buf);
        buf = NULL;
    }
    fclose(fp);

    if (buf) *len = (size_t)size;
    return buf;
}

static FILE *manifest;
static const char *outdir;

static void manifest_add(const char *path, const uint8_t *rgb,
                         uint32_t w, uint32_t h)
{
    uLong crc = crc32(0L, Z_NULL, 0);

    crc = crc32(crc, (const Bytef *)rgb, (uInt)((size_t)w * h * 3));
    if (manifest)
    {
        fprintf(manifest, "%s %u %u %08x\n", path, (unsigned)w, (unsigned)h,
                (unsigned)crc);
        fflush(manifest);
    }
}

/* decode `path` and compare against `want`; prints the first difference */
static void roundtrip_file(const char *path, const uint8_t *want,
                           uint32_t w, uint32_t h)
{
    size_t len = 0;
    uint8_t *png = read_file(path, &len);
    decoded_image img;
    char why[256];

    if (!png)
    {
        printf("       cannot read %s\n", path);
        check(0, "file produced by the capture");
        return;
    }

    if (!png_decode(png, len, &img, why, sizeof(why)))
    {
        printf("       decode failed: %s\n", why);
        check(0, "PNG decodes with an independent decoder");
        free(png);
        return;
    }

    check(img.w == w && img.h == h, "IHDR geometry matches the frame");
    check(img.idat_chunks == 1, "exactly one IDAT");
    check(img.filters_invalid == 0, "every scanline uses filter type 0");
    check(img.filters_reconstructed == 0, "no filter reconstruction was needed");
    check(memcmp(png, "\x89PNG\r\n\x1a\n", 8) == 0, "PNG signature (first 8 bytes)");
    check(len >= 12 && memcmp(png + len - 12, "\0\0\0\0IEND\xae\x42\x60\x82", 12) == 0,
          "IEND is the last chunk, with the standard CRC");

    if (img.rgb)
    {
        check(memcmp(img.rgb, want, (size_t)w * h * 3) == 0,
              "decoded pixels are identical to the expected RGB");
        manifest_add(path, img.rgb, w, h);
        printf("       %s: %ux%u, %u bytes, %d chunk(s)\n",
               path, (unsigned)img.w, (unsigned)img.h, (unsigned)len, img.chunks);
        free(img.rgb);
    }
    free(png);
}

/* ------------------------------------------------------------------------- */
/* cases                                                                     */
/* ------------------------------------------------------------------------- */

static void test_bounds(void)
{
    uint32_t sizes[][2] = { { 1, 1 }, { 3, 2 }, { 64, 48 }, { 641, 479 },
                            { 1280, 720 }, { 1920, 1080 } };
    size_t i;
    int ok = 1;

    printf("\n1. ps3shot_png_bound()\n");

    check(ps3shot_png_bound(0, 10) == 0, "width 0 -> 0");
    check(ps3shot_png_bound(10, 0) == 0, "height 0 -> 0");
    check(ps3shot_png_bound(PS3SHOT_MAX_DIM + 1, 1) == 0, "oversized width -> 0");

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        uint32_t w = sizes[i][0], h = sizes[i][1];
        size_t bound = ps3shot_png_bound(w, h);
        size_t rawlen = (size_t)h * ((size_t)w * 3 + 1);
        uint8_t *rgb = (uint8_t *)calloc((size_t)w * h * 3, 1);
        uint8_t *png = (uint8_t *)malloc(bound);
        int len = ps3shot_rgb_to_png(png, bound, rgb, w, h);

        if (len < 0 || (size_t)len > bound || bound < rawlen)
        {
            printf("       %ux%u: bound %u, raw %u, encoded %d\n",
                   (unsigned)w, (unsigned)h, (unsigned)bound, (unsigned)rawlen, len);
            ok = 0;
        }
        printf("       %4ux%-4u bound %7u bytes (raw %7u)\n",
               (unsigned)w, (unsigned)h, (unsigned)bound, (unsigned)rawlen);

        free(rgb);
        free(png);
    }
    check(ok, "bound >= encoded size, and >= the raw scanline length, for every size");
}

static void test_pipeline(void)
{
    const uint32_t w = 64, h = 48;
    uint32_t *frame = make_frame(w, h);
    uint8_t *want;
    char path[512];
    int rc;

    printf("\n2. full pipeline: A8R8G8B8 frame -> ps3shot_capture() -> PNG file\n");

    if (!frame)
    {
        check(0, "fixture allocated");
        return;
    }
    want = expect_rgb(frame, w, h);
    if (!want)
    {
        check(0, "expected RGB allocated");
        free(frame);
        return;
    }

    /* the frame is injected, exactly how the null build is driven */
    check(ps3shot_has_source() == 0, "no source before injection");
    rc = ps3shot_set_source(frame, w * 4, w, h);
    check(rc == PS3SHOT_OK, "ps3shot_set_source() accepts a 64x48 A8R8G8B8 frame");
    check(ps3shot_has_source() == 1, "ps3shot_has_source() reports it");

    snprintf(path, sizeof(path), "%s/pipe_64x48.png", outdir);
    rc = ps3shot_capture(path);
    check(rc == PS3SHOT_OK, "ps3shot_capture() returns PS3SHOT_OK");
    roundtrip_file(path, want, w, h);

    ps3shot_clear_source();
    free(want);
    free(frame);
}

static void test_odd_sizes(void)
{
    struct { uint32_t w, h; } sizes[] = { { 1, 1 }, { 3, 2 }, { 641, 479 } };
    size_t i;

    printf("\n3. odd geometries through ps3shot_rgb_to_png()\n");

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        uint32_t w = sizes[i].w, h = sizes[i].h;
        size_t rgblen = (size_t)w * h * 3;
        uint8_t *rgb = (uint8_t *)malloc(rgblen);
        uint8_t *png = (uint8_t *)malloc(ps3shot_png_bound(w, h));
        uint8_t *back = NULL;
        decoded_image img;
        char why[256];
        size_t x, y;
        int len;

        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
                uint8_t *px = rgb + (y * w + x) * 3;
                px[0] = (uint8_t)(x * 37u + y * 5u);
                px[1] = (uint8_t)(y * 91u + x * 3u);
                px[2] = (uint8_t)((x * 255u) / (w > 1 ? w - 1 : 1));
            }

        len = ps3shot_rgb_to_png(png, ps3shot_png_bound(w, h), rgb, w, h);
        printf("       %ux%u -> %d bytes\n", (unsigned)w, (unsigned)h, len);

        if (len < 0 || !png_decode(png, (size_t)len, &img, why, sizeof(why)))
        {
            printf("       decode failed: %s\n", why);
            check(0, "encode + decode round trip");
        }
        else
        {
            back = img.rgb;
            check(img.w == w && img.h == h, "geometry survives the round trip");
            check(back && memcmp(back, rgb, rgblen) == 0,
                  "pixels survive the round trip byte for byte");
            check(img.idat_chunks == 1, "exactly one IDAT");
            free(back);
        }

        free(rgb);
        free(png);
    }
}

static void test_numbered(void)
{
    const uint32_t w = 32, h = 16;
    uint32_t *frame = make_frame(w, h);
    uint8_t *want;
    char path[512];

    printf("\n4. ps3shot_capture_numbered() -- the entry point wave 5 calls\n");

    if (!frame)
    {
        check(0, "fixture allocated");
        return;
    }
    want = expect_rgb(frame, w, h);
    ps3shot_set_source(frame, w * 4, w, h);

    snprintf(path, sizeof(path), "%s/numbered", outdir);
    /* shot_test.sh creates <outdir>/numbered; the helper itself only builds the
     * name (on the console the write path makes the directory). */
    check(ps3shot_capture_numbered(path, 7) == PS3SHOT_OK,
          "ps3shot_capture_numbered(dir, 7) returns PS3SHOT_OK");

    snprintf(path, sizeof(path), "%s/numbered/ps3shot_7.png", outdir);
    roundtrip_file(path, want, w, h);

    ps3shot_clear_source();
    free(want);
    free(frame);
}

static void test_failures(void)
{
    uint8_t rgb[3 * 4] = { 0 };
    uint8_t png[64];
    uint32_t frame[4] = { ARGB(0xFF, 1, 2, 3), ARGB(0xFF, 4, 5, 6),
                          ARGB(0xFF, 7, 8, 9), ARGB(0xFF, 10, 11, 12) };
    char path[512];
    int rc;

    printf("\n5. failure paths\n");

    check(ps3shot_capture(NULL) == PS3SHOT_EARG, "capture(NULL) -> EARG");
    check(ps3shot_capture("") == PS3SHOT_EARG, "capture(\"\") -> EARG");
    check(ps3shot_capture_numbered(NULL, 1) == PS3SHOT_ENOSRC,
          "capture_numbered() with no source -> ENOSRC");
    check(ps3shot_rgb_to_png(NULL, sizeof(png), rgb, 1, 1) == PS3SHOT_EARG,
          "rgb_to_png(NULL dst) -> EARG");
    check(ps3shot_rgb_to_png(png, sizeof(png), NULL, 1, 1) == PS3SHOT_EARG,
          "rgb_to_png(NULL rgb) -> EARG");
    check(ps3shot_rgb_to_png(png, sizeof(png), rgb, 0, 1) == PS3SHOT_EARG,
          "rgb_to_png(width 0) -> EARG");
    check(ps3shot_rgb_to_png(png, 10, rgb, 2, 2) == PS3SHOT_ENOSPC,
          "rgb_to_png() with a too small buffer -> ENOSPC");
    check(ps3shot_argb_to_rgb(rgb, frame, 4, 2, 2) == PS3SHOT_EBADSRC,
          "argb_to_rgb() with pitch < width*4 -> EBADSRC");
    check(ps3shot_argb_to_rgb(NULL, frame, 8, 2, 2) == PS3SHOT_EARG,
          "argb_to_rgb(NULL dst) -> EARG");
    check(ps3shot_set_source(frame, 4, 2, 2) == PS3SHOT_EBADSRC,
          "set_source() with pitch < width*4 -> EBADSRC");
    check(ps3shot_set_source(NULL, 8, 2, 2) == PS3SHOT_EARG,
          "set_source(NULL) -> EARG (and clears)");
    check(ps3shot_has_source() == 0, "the failed set_source() left no source");

    /* a valid 1x1 frame and an unwritable destination */
    ps3shot_set_source(frame, 8, 2, 2);
    snprintf(path, sizeof(path), "%s/no-such-dir/deeper/x.png", outdir);
    rc = ps3shot_capture(path);
    check(rc == PS3SHOT_EIO, "capture() into a missing directory -> EIO (host build)");
    ps3shot_clear_source();

    check(strcmp(ps3shot_strerror(PS3SHOT_OK), "ok") == 0, "strerror(OK) == \"ok\"");
    check(ps3shot_strerror(PS3SHOT_ENOSRC) != NULL && ps3shot_strerror(-999) != NULL,
          "strerror() never returns NULL");
}

/* ------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    char manifestPath[512];

    outdir = (argc > 1) ? argv[1] : "build/out/shot-test";

    printf("ps3shot host test (PS3SHOT_HOST_NULL)\n");
    printf("output directory: %s\n", outdir);

    snprintf(manifestPath, sizeof(manifestPath), "%s/manifest.txt", outdir);
    manifest = fopen(manifestPath, "w");
    if (!manifest) printf("(warning: cannot write %s)\n", manifestPath);

    test_bounds();
    test_pipeline();
    test_odd_sizes();
    test_numbered();
    test_failures();

    if (manifest)
    {
        fclose(manifest);
        manifest = NULL;
    }

    printf("\n%d checks, %d failure%s\n", checks, failures, failures == 1 ? "" : "s");
    printf("%s\n", failures ? "FAILED" : "ALL TESTS PASSED");
    return failures ? 1 : 0;
}
