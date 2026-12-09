#!/bin/sh
# shot_test.sh -- build and run the src/ps3shot.c host ("null") test, then
# cross-check the PNGs it produced with a second, independent decoder.
#
#   sh tools/tests/shot_test.sh
#
# What runs:
#   1. tools/tests/shot_test.c + src/ps3shot.c compiled with gcc
#        -std=gnu99 -DPS3SHOT_HOST_NULL
#      (the null build: the frame comes from ps3shot_set_source() instead of the
#      RSX, and the file goes out through stdio instead of sysFs) and linked
#      against zlib.
#   2. the test binary: encode -> decode -> compare pixel by pixel, odd sizes,
#      the numbered helper, the failure paths.
#   3. python3, when present, re-decodes every <outdir>/manifest.txt entry with
#      its own chunk walk + zlib.crc32 + zlib.decompress and compares the pixel
#      CRC.  Two independent decoders, so a systematic mistake in one shows up.
#   4. the PS3 branch is syntax-checked against stub PSL1GHT headers generated
#      under <outdir>/ps3stub (the tools/tests/ps3stub-audio pattern: prove the
#      code shape against the SDK's real signatures, not the ABI).
#
# zlib: uses a system zlib when the compiler can find one, otherwise the
# bundled copy this machine has (build/out/libz.a + build/out/zsrc/zlib.h,
# produced by build/Makefile.host), otherwise builds one from ZLIB_SRC_DIR.
#
# Override the toolchain with CC=... AR=..., the output dir with OUT=...

set -e

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CC=${CC:-/c/mingw64/bin/gcc}
AR=${AR:-/c/mingw64/bin/ar}
OUT=${OUT:-"$ROOT/build/out/shot-test"}
SRC="$ROOT/src"
TEST="$ROOT/tools/tests/shot_test.c"

CFLAGS="-std=gnu99 -O2 -g -Wall -Wextra -Wno-unused-parameter -DPS3SHOT_HOST_NULL -I$SRC"

mkdir -p "$OUT" "$OUT/numbered" "$OUT/obj"

# --- zlib -------------------------------------------------------------------
ZLIB_CFLAGS=""
ZLIB_LIBS="-lz"
cat > "$OUT/obj/zprobe.c" <<'EOF'
#include <zlib.h>
int main(void)
{
    Bytef in[1] = { 0 };
    Bytef out[16];
    uLongf n = sizeof(out);
    uLong c = crc32(0L, in, 1);
    (void)c;
    return compress2(out, &n, in, 1, 6) == Z_OK ? 0 : 1;
}
EOF

if "$CC" "$OUT/obj/zprobe.c" -o "$OUT/obj/zprobe" -lz >/dev/null 2>&1; then
    echo "== zlib: system (-lz)"
elif [ -f "$ROOT/build/out/libz.a" ] && [ -f "$ROOT/build/out/zsrc/zlib.h" ]; then
    echo "== zlib: bundled ($ROOT/build/out/libz.a)"
    ZLIB_CFLAGS="-I$ROOT/build/out/zsrc"
    ZLIB_LIBS="$ROOT/build/out/libz.a"
else
    ZLIB_SRC_DIR=${ZLIB_SRC_DIR:-/c/Program\ Files/ghidra_12.0.4_PUBLIC_20260303/ghidra_12.0.4_PUBLIC/Ghidra/Features/Decompiler/src/decompile/zlib}
    if [ ! -f "$ZLIB_SRC_DIR/zlib.h" ]; then
        echo "error: no zlib - set ZLIB_SRC_DIR to a zlib source tree," >&2
        echo "       or install zlib development files (build/Makefile.host documents this)." >&2
        exit 1
    fi
    echo "== zlib: building from $ZLIB_SRC_DIR"
    mkdir -p "$OUT/zlib"
    cp "$ZLIB_SRC_DIR"/*.h "$OUT/zlib/" 2>/dev/null || true
    for f in adler32 deflate inflate inffast inftrees trees zutil; do
        [ -f "$ZLIB_SRC_DIR/$f.c" ] && cp "$ZLIB_SRC_DIR/$f.c" "$OUT/zlib/"
    done
    objs=""
    for f in adler32 deflate inflate inffast inftrees trees zutil; do
        "$CC" -O2 -w -I"$OUT/zlib" -c "$OUT/zlib/$f.c" -o "$OUT/zlib/$f.o"
        objs="$objs $OUT/zlib/$f.o"
    done
    "$CC" -O2 -w -I"$OUT/zlib" -c "$ROOT/build/zlib_compat.c" -o "$OUT/zlib/zlib_compat.o"
    "$AR" rcs "$OUT/zlib/libz.a" $objs "$OUT/zlib/zlib_compat.o"
    ZLIB_CFLAGS="-I$OUT/zlib"
    ZLIB_LIBS="$OUT/zlib/libz.a"
fi

# --- build ------------------------------------------------------------------
echo "== compiling src/ps3shot.c (host null build)"
"$CC" $CFLAGS $ZLIB_CFLAGS -c "$SRC/ps3shot.c" -o "$OUT/obj/ps3shot.o"
echo "   ps3shot.c              ok"

echo "== compiling tools/tests/shot_test.c"
"$CC" $CFLAGS $ZLIB_CFLAGS -c "$TEST" -o "$OUT/obj/shot_test.o"
echo "   shot_test.c            ok"

echo "== linking"
"$CC" -o "$OUT/shot_test" "$OUT/obj/shot_test.o" "$OUT/obj/ps3shot.o" $ZLIB_LIBS
echo "   $OUT/shot_test"

echo "== running"
echo
rm -rf "$OUT/numbered"
mkdir -p "$OUT/numbered"
"$OUT/shot_test" "$OUT"

# --- python3 cross-check ----------------------------------------------------
if command -v python3 >/dev/null 2>&1; then
    echo
    echo "== python3 cross-check of the produced PNGs (independent decoder)"
    python3 - "$OUT" <<'PY'
import os, sys, zlib

outdir = sys.argv[1]
manifest = os.path.join(outdir, "manifest.txt")

if not os.path.exists(manifest):
    print("   FAIL no manifest.txt")
    sys.exit(1)

def unfilter(raw, w, h, bpp=3):
    stride = w * bpp
    out = bytearray(h * stride)
    prev = bytearray(stride)
    pos = 0
    for y in range(h):
        f = raw[pos]; pos += 1
        row = bytearray(raw[pos:pos + stride]); pos += stride
        if f == 0:
            pass
        elif f == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif f == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 0xFF
        else:
            raise SystemExit("row %d: bad filter %d" % (y, f))
        out[y * stride:(y + 1) * stride] = row
        prev = row
    return out

def decode(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise SystemExit("%s: bad signature" % path)
    pos, idat, w, h, chunks = 8, b"", 0, 0, 0
    while pos + 12 <= len(data):
        clen = int.from_bytes(data[pos:pos + 4], "big")
        ctype = data[pos + 4:pos + 8]
        cdata = data[pos + 8:pos + 8 + clen]
        ccrc = int.from_bytes(data[pos + 8 + clen:pos + 12 + clen], "big")
        if zlib.crc32(ctype + cdata) & 0xFFFFFFFF != ccrc:
            raise SystemExit("%s: CRC mismatch in %s" % (path, ctype))
        chunks += 1
        if ctype == b"IHDR":
            w = int.from_bytes(cdata[0:4], "big")
            h = int.from_bytes(cdata[4:8], "big")
            if cdata[8:13] != bytes([8, 2, 0, 0, 0]):
                raise SystemExit("%s: IHDR not 8-bit RGB non-interlaced" % path)
        elif ctype == b"IDAT":
            idat += cdata
        elif ctype == b"IEND":
            pos += 12 + clen
            break
        pos += 12 + clen
    raw = zlib.decompress(idat)
    if len(raw) != h * (w * 3 + 1):
        raise SystemExit("%s: inflated %d bytes, expected %d" % (path, len(raw), h * (w * 3 + 1)))
    return w, h, unfilter(raw, w, h), chunks

bad = 0
lines = [l.split() for l in open(manifest) if l.strip()]
for name, w, h, want in lines:
    w, h, want = int(w), int(h), int(want, 16)
    dw, dh, rgb, chunks = decode(name)
    got = zlib.crc32(bytes(rgb)) & 0xFFFFFFFF
    ok = (dw, dh, got) == (w, h, want)
    print("   [%s] %s %ux%u %d chunk(s) crc %08x" % ("PASS" if ok else "FAIL",
          os.path.basename(name), dw, dh, chunks, got))
    bad += 0 if ok else 1
print("   %d file(s) re-decoded with python3 zlib, %d mismatch(es)" % (len(lines), bad))
sys.exit(1 if bad else 0)
PY
else
    echo
    echo "== python3 cross-check: skipped (no python3)"
fi

# --- third-party sanity check ----------------------------------------------
# ffmpeg/ffprobe is a decoder nobody here wrote: if it reports the geometry and
# decodes the raw frame, the file is a PNG by somebody else's reading too.
if command -v ffprobe >/dev/null 2>&1 && [ -f "$OUT/pipe_64x48.png" ]; then
    echo
    echo "== ffprobe cross-check (third-party decoder)"
    ffprobe -hide_banner -v error -show_entries stream=codec_name,width,height,pix_fmt \
            -of default=nw=1 "$OUT/pipe_64x48.png"
    bytes=$(ffmpeg -hide_banner -v error -i "$OUT/pipe_64x48.png" -f rawvideo \
                   -pix_fmt rgb24 - 2>/dev/null | wc -c)
    echo "   ffmpeg decoded $bytes bytes of rgb24 (want 9216 = 64*48*3)"
    [ "$bytes" -eq 9216 ] || { echo "   FAIL decoded size mismatch"; exit 1; }
else
    echo
    echo "== ffprobe cross-check: skipped (no ffprobe)"
fi

# --- PS3 branch syntax check ------------------------------------------------
# Stubs mirror PSL1GHT's real signatures (read out of
# /opt/ps3dev/ppu/include/lv2/sysfs.h); they are generated here rather than
# committed so this script stays the only thing that needs updating.
echo
echo "== PS3 branch syntax check (stub PSL1GHT headers)"
mkdir -p "$OUT/ps3stub/lv2"
cat > "$OUT/ps3stub/ppu-types.h" <<'EOF'
#ifndef ACPS3_STUB_SHOT_PPU_TYPES_H
#define ACPS3_STUB_SHOT_PPU_TYPES_H
#include <stdint.h>
typedef uint8_t u8;   typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t  s8;   typedef int16_t  s16; typedef int32_t  s32; typedef int64_t  s64;
#endif
EOF
cat > "$OUT/ps3stub/lv2/sysfs.h" <<'EOF'
#ifndef ACPS3_STUB_SHOT_LV2_SYSFS_H
#define ACPS3_STUB_SHOT_LV2_SYSFS_H
#include <ppu-types.h>
#define SYS_O_RDONLY 000000
#define SYS_O_WRONLY 000001
#define SYS_O_RDWR   000002
#define SYS_O_CREAT  000100
#define SYS_O_TRUNC  001000
s32 sysFsOpen(const char *path, s32 oflags, s32 *fd, const void *arg, u64 argsize);
s32 sysFsClose(s32 fd);
s32 sysFsWrite(s32 fd, const void *ptr, u64 size, u64 *written);
s32 sysFsMkdir(const char *path, s32 mode);
s32 sysFsStat(const char *path, void *stat);
#endif
EOF
# W8-R18: ps3shot.c writes through the RAW lv2 wrappers (sysLv2Fs*), declared in
# <sys/file.h> -- the libsysfs family (sysFs*, declared in the stub above) is
# what PSL1GHT#19 reports as fatal on PS3HEN and is no longer called.  The
# prototypes below are copied argument for argument from the SDK's own header,
# /opt/ps3dev/ppu/include/sys/file.h, so this check still proves the code shape
# against the real syscall signature (note the `mode` word the wrapper lacks).
mkdir -p "$OUT/ps3stub/sys"
cat > "$OUT/ps3stub/sys/file.h" <<'EOF'
#ifndef ACPS3_STUB_SHOT_SYS_FILE_H
#define ACPS3_STUB_SHOT_SYS_FILE_H
#include <ppu-types.h>
#include <lv2/sysfs.h>
s32 sysLv2FsOpen(const char *path, s32 oflags, s32 *fd, u32 mode,
                 const void *arg, u64 argsize);
s32 sysLv2FsClose(s32 fd);
s32 sysLv2FsRead(s32 fd, void *ptr, u64 len, u64 *read);
s32 sysLv2FsWrite(s32 fd, const void *ptr, u64 len, u64 *written);
s32 sysLv2FsMkdir(const char *path, s32 mode);
s32 sysLv2FsFsync(s32 fd);
#endif
EOF
"$CC" -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter -DPS3 -fsyntax-only \
      -I"$OUT/ps3stub" -I"$SRC" $ZLIB_CFLAGS "$SRC/ps3shot.c"
echo "   src/ps3shot.c          ok (-DPS3, sysLv2Fs* + PS3_RSX_GetColorBuffer path)"

echo
echo "== done: $OUT/shot_test"
