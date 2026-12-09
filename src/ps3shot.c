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
 *   PS3 (build/config-client.mk defines it)   live RSX buffer + sysLv2Fs write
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
    /* The lv2 file system syscalls.  <sys/file.h> is the PSL1GHT header that
     * declares the RAW lv2 wrappers -- sysLv2FsOpen()/Write()/Close()/Mkdir(),
     * i.e. the "sc" syscall 801/803/804/811 with a hand-written argument
     * marshalling -- and it pulls <lv2/sysfs.h> in for the SYS_O_* flags.
     *
     * W8-R18: this file used to call the libsysfs family (sysFsOpen() &
     * friends, declared in <lv2/sysfs.h> and implemented in libsysfs.a as
     * import stubs).  That family is what PSL1GHT#19 records as fatal on a
     * PS3HEN console ("sysFs* crash the ps3 when used ... however the sysLv2Fs*
     * syscall equivalents work fine"), so every file call in this file is the
     * raw syscall now.  The flag values are unchanged: SYS_O_* *are* the
     * CELL_FS_O_* values the syscall takes.
     *
     * One signature difference to keep in mind: the lv2 open takes SIX
     * arguments -- (path, oflags, &fd, mode, arg, argsize) -- where the
     * libsysfs wrapper took five (path, oflags, &fd, arg, argsize).  mode is 0
     * and (arg, argsize) is (NULL, 0), which is what the wrapper passed on. */
    #include <sys/file.h>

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
 * directory cannot be created, sysLv2FsOpen() fails right after and the caller
 * gets PS3SHOT_EIO with the real error.  (sysLv2FsMkdir(), the raw syscall:
 * the libsysfs sysFsMkdir() this used to be is the family PSL1GHT#19 reports
 * as fatal on PS3HEN.  mode 0777 is passed through unchanged -- lv2 ignores
 * most of it on /dev_hdd0.) */
static void ps3shot_mkdir_parent(const char *resolved)
{
    char dir[PS3SHOT_MAXPATH];
    char *slash;

    if (!resolved || strlen(resolved) >= sizeof(dir)) return;
    strcpy(dir, resolved);

    slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';

    sysLv2FsMkdir(dir, 0777);
}

static int ps3shot_write_file(const char *path, const void *data, size_t size)
{
    char resolved[PS3SHOT_MAXPATH];
    s32 fd = -1;
    s32 rc;
    size_t done = 0;

    acps3_resolve_path(path, resolved, (int)sizeof(resolved));
    ps3shot_mkdir_parent(resolved);

    /* Six arguments, not five: the lv2 syscall has a mode word between &fd and
     * the open-parameters blob.  0 / NULL / 0 is what sysFsOpen() passed on. */
    rc = sysLv2FsOpen(resolved, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &fd,
                      0, NULL, 0);
    if (rc != 0 || fd < 0)
    {
        printf("[ps3shot] sysLv2FsOpen(%s) failed: 0x%08x\n", resolved, (unsigned)rc);
        return PS3SHOT_EIO;
    }

    while (done < size)
    {
        u64 written = 0;

        rc = sysLv2FsWrite(fd, (const char *)data + done, (u64)(size - done), &written);
        if (rc != 0 || written == 0)
        {
            printf("[ps3shot] sysLv2FsWrite(%s) failed: 0x%08x\n", resolved, (unsigned)rc);
            sysLv2FsClose(fd);
            return PS3SHOT_EIO;
        }
        done += (size_t)written;
    }

    sysLv2FsClose(fd);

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

/* ------------------------------------------------------------------------- */
/* automatic trigger (wave 5)                                                */
/* ------------------------------------------------------------------------- */
/*
 * What the client does every frame (src/main.cpp, right after
 * ps3video_present()):
 *
 *     ps3shot_tick(getclientmap()[0] != 0);      // 1 = a map is loaded
 *
 * The first call reads the configuration, every later call just counts frames.
 * Configuration, in the order that wins (docs/renderer-integration.md §10.6):
 *
 *     ACPS3_SHOT_FRAMES / ACPS3_SHOT_DIR   environment (hardware, RPCS3_DIRECT=1)
 *     <AC root>/ps3shot.cfg                written by scripts/rpcs3-shot.sh,
 *                                          the only trigger that survives the
 *                                          .lnk/explorer launch, which gives
 *                                          the emulator explorer's environment
 *
 * cfg format, every key optional, '#' starts a comment:
 *
 *     frames 3                how many frames to dump in total (0 = off)
 *     every  1                ...one in every N presented frames
 *     dir    screenshots      engine-relative output directory
 *
 * Nothing is dumped before a map has loaded: the frames before that are the
 * loading screen, and there is no point spending 2.8 MB of PNG on them.
 */

#if PS3SHOT_CONSOLE

#define PS3SHOT_CFG_NAME   "ps3shot.cfg"
#define PS3SHOT_CFG_FRAMES "ACPS3_SHOT_FRAMES"
#define PS3SHOT_CFG_DIR    "ACPS3_SHOT_DIR"
#define PS3SHOT_CFG_LINE   160

typedef struct
{
    int  loaded;      /* configuration read (once) */
    int  frames;      /* dumps wanted after a map is up, 0 = off */
    int  every;       /* one dump per N presented frames */
    int  warm;        /* dumps to take before a map is up (diagnostics) */
    int  warmdone;    /* ...already taken */
    int  armed;       /* a map loaded: the dump window is open */
    int  captured;    /* dumps that reached the disk */
    int  failed;      /* dumps that errored out */
    unsigned frame;   /* frames seen since arming */
    unsigned seen;    /* frames presented since the first tick */
    unsigned index;   /* ps3shot_<index>.png */
    char dir[PS3SHOT_MAXPATH];
} ps3shot_trigger;

static ps3shot_trigger ps3shot_trig = { 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, PS3SHOT_DEFAULT_DIR };

/* Strip the line terminator and trailing blanks, in place. */
static void ps3shot_trim(char *s)
{
    size_t n = strlen(s);

    while (n > 0)
    {
        char c = s[n - 1];
        if (c != '\r' && c != '\n' && c != ' ' && c != '\t') break;
        s[--n] = '\0';
    }
}

/* One "key value" line from ps3shot.cfg.  Unknown keys are ignored on purpose:
 * a future key must not stop an older client from dumping. */
static void ps3shot_cfg_line(char *line)
{
    char *p = line, *key, *val;

    while (*p == ' ' || *p == '\t') p++;
    if (!*p || *p == '#') return;

    key = p;
    while (*p && *p != ' ' && *p != '\t' && *p != '=' && *p != '\r' && *p != '\n') p++;

    val = p;
    if (*val) *val++ = '\0';          /* terminate the key */
    while (*val == ' ' || *val == '\t' || *val == '=') val++;
    ps3shot_trim(val);

    if (!strcmp(key, "frames"))      ps3shot_trig.frames = atoi(val);
    else if (!strcmp(key, "every"))  ps3shot_trig.every  = atoi(val);
    else if (!strcmp(key, "warm"))   ps3shot_trig.warm   = atoi(val);
    else if (!strcmp(key, "dir"))    { if (*val) snprintf(ps3shot_trig.dir, sizeof(ps3shot_trig.dir), "%s", val); }

    if (ps3shot_trig.every < 1) ps3shot_trig.every = 1;
    if (ps3shot_trig.frames < 0) ps3shot_trig.frames = 0;
    if (ps3shot_trig.warm < 0) ps3shot_trig.warm = 0;
}

/* Read the configuration once.  The env vars win over the file, so a harness
 * that really does pass its environment through can override what it wrote. */
static void ps3shot_load_cfg(void)
{
    char resolved[PS3SHOT_MAXPATH];
    char line[PS3SHOT_CFG_LINE];
    const char *env;
    FILE *fp;
    int lines = 0;

    ps3shot_trig.loaded = 1;

    acps3_resolve_path(PS3SHOT_CFG_NAME, resolved, (int)sizeof(resolved));
    fp = fopen(resolved, "rb");
    if (fp)
    {
        while (lines++ < 64 && fgets(line, (int)sizeof(line), fp))
            ps3shot_cfg_line(line);
        fclose(fp);
        printf("[ps3shot] read %s: frames %d, every %d, warm %d, dir %s\n",
               resolved, ps3shot_trig.frames, ps3shot_trig.every,
               ps3shot_trig.warm, ps3shot_trig.dir);
    }

    env = getenv(PS3SHOT_CFG_FRAMES);
    if (env && *env)
    {
        ps3shot_trig.frames = atoi(env);
        if (ps3shot_trig.frames < 0) ps3shot_trig.frames = 0;
        printf("[ps3shot] %s=%s -> frames %d\n",
               PS3SHOT_CFG_FRAMES, env, ps3shot_trig.frames);
    }

    env = getenv(PS3SHOT_CFG_DIR);
    if (env && *env)
    {
        snprintf(ps3shot_trig.dir, sizeof(ps3shot_trig.dir), "%s", env);
        printf("[ps3shot] %s=%s\n", PS3SHOT_CFG_DIR, ps3shot_trig.dir);
    }

    if (!ps3shot_trig.frames)
        printf("[ps3shot] frame dump off (no frames requested)\n");
}

void ps3shot_tick(int mapready)
{
    int err;

    if (!ps3shot_trig.loaded) ps3shot_load_cfg();
    if (ps3shot_trig.frames <= 0 && ps3shot_trig.warm <= 0) return;

    /* Heartbeat: how many frames the client has presented, and whether a map is
     * up.  Twenty lines a minute instead of one per frame, and it is what tells
     * "the emulator froze on frame 7" from "the client never drew at all". */
    if (++ps3shot_trig.seen % 120 == 1)
        printf("[ps3shot] %u frame(s) presented, map %s\n",
               ps3shot_trig.seen, mapready ? "loaded" : "not loaded");

    /* `warm N` (diagnostics): dump the first N frames even before a map is up,
     * so the present/dump pipeline can be proved on a client that cannot get a
     * map onto the screen.  Off by default. */
    if (!mapready)
    {
        if (ps3shot_trig.warmdone >= ps3shot_trig.warm) return;
        ps3shot_trig.warmdone++;
        err = ps3shot_capture_numbered(ps3shot_trig.dir, ++ps3shot_trig.index);
        if (err == PS3SHOT_OK) ps3shot_trig.captured++;
        else                   ps3shot_trig.failed++;
        if (err != PS3SHOT_OK)
            printf("[ps3shot] warm dump %d: %s\n", ps3shot_trig.warmdone,
                   ps3shot_strerror(err));
        return;
    }

    if (ps3shot_trig.frames <= 0) return;
    if (ps3shot_trig.captured + ps3shot_trig.failed >= ps3shot_trig.frames) return;

    if (!ps3shot_trig.armed)
    {
        ps3shot_trig.armed = 1;
        printf("[ps3shot] armed: %d frame(s), every %d, dir %s\n",
               ps3shot_trig.frames, ps3shot_trig.every, ps3shot_trig.dir);
    }

    ps3shot_trig.frame++;
    if ((ps3shot_trig.frame % (unsigned)ps3shot_trig.every) != 0) return;

    err = ps3shot_capture_numbered(ps3shot_trig.dir, ++ps3shot_trig.index);
    if (err == PS3SHOT_OK) ps3shot_trig.captured++;
    else                   ps3shot_trig.failed++;

    if (ps3shot_trig.captured + ps3shot_trig.failed >= ps3shot_trig.frames)
        printf("[ps3shot] done: %d written, %d failed (frames seen: %u)\n",
               ps3shot_trig.captured, ps3shot_trig.failed, ps3shot_trig.frame);
}

#else /* host-null: nothing to trigger, nothing to read */

void ps3shot_tick(int mapready)
{
    (void)mapready;
}

#endif /* PS3SHOT_CONSOLE */
