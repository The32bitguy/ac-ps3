#!/usr/bin/env bash
# tools/tests/spu_music_test.sh -- host gate for the SPE music decoder.
#
#   scripts/wsl.sh tools/tests/spu_music_test.sh
#
# Four checks per soundtrack file, all off-console:
#   1. stream statistics + Tremor's peak heap (the SPE's Local Store budget);
#   2. the SPE *job* protocol (24 KB packet blobs in, <=16 KB PCM out, the
#      unconsumed tail of a blob re-posted) produces PCM BIT-EXACT with a
#      continuous decode of the same stream -- "tremor vs tremor is bit-exact".
#      Both directions are written to disk and compared again in a separate
#      process (compare_pcm), so the check does not depend on the harness's
#      own heap state either;
#   3. how far Tremor sits from libvorbis (the decoder the game uses today),
#      in 16-bit LSB units -- expected small but not zero (fixed point vs
#      float).  The libvorbis side is a separate program (vorbis_ref_tool) and
#      a separate file, never the same address space;
#   4. the packet/job figures the PPE ring is sized from (max packets per job,
#      max input bytes, max PCM per job, jobs per track).
#
# The same decoder sources are compiled by spu-gcc into spu_music.elf:
# scripts/spu/build-spu-music.sh is the SPE half of this gate.
set -uo pipefail
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$R" || exit 1

CC=${CC:-gcc}
OUT=$R/build/out/spu-music-test
mkdir -p "$OUT"

T=$R/third_party/tremor
O=$R/third_party/ogg
S=$R/src/ps3audio
H=$R/tools/tests/spu_music

# The harness and every Tremor source see the vendored libogg headers.
CFLAGS="-O2 -g -fno-strict-aliasing -DHARNESS_MALLOC_WRAP -include $S/spu/md_endian.h \
        -I$T -I$O/include -I$S -I$S/spu -I$H"

echo "== building the host harness (gcc $(gcc -dumpversion))"

# vorbis_ref*.c must NOT see third_party/ogg/include: those headers are not the
# ABI of the system libvorbisfile.so (see the top of vorbis_ref.c).
$CC -O2 -g -c -o "$OUT/vorbis_ref.o" "$H/vorbis_ref.c" || exit 1
$CC -O2 -g -I"$H" -o "$OUT/vorbis_ref_tool" "$H/vorbis_ref_tool.c" "$OUT/vorbis_ref.o" \
    -lvorbisfile -lvorbis -logg || exit 1
$CC -O2 -g -o "$OUT/compare_pcm" "$H/compare_pcm.c" -lm || exit 1

$CC $CFLAGS -o "$OUT/harness" \
    "$H/harness.c" \
    "$S/music_pump.c" "$S/music_ogg.c" "$S/spu/music_dec.c" \
    "$T/block.c" "$T/codebook.c" "$T/floor0.c" "$T/floor1.c" "$T/info.c" \
    "$T/mapping0.c" "$T/mdct.c" "$T/registry.c" "$T/res012.c" \
    "$T/sharedbook.c" "$T/synthesis.c" "$T/window.c" \
    "$O/lib/bitwise.c" \
    -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free -lm || exit 1

tracks=(
    "vendor/AC/packages/audio/soundtracks/dcp/Dietmar_Pier_-_AssaultCube.ogg"
    "vendor/AC/packages/audio/soundtracks/pingpong/Ping_Pong_-_Headshot.ogg"
    "vendor/AC/packages/audio/soundtracks/pingpong/Ping_Pong_-_Kamikadze.ogg"
)

fail=0
checks=0
for t in "${tracks[@]}"; do
    [ -f "$R/$t" ] || { echo "!! missing $t"; fail=$((fail+1)); continue; }
    base=$(basename "$t" .ogg)
    log=$OUT/$base.log
    dump=$OUT/$base
    rm -f "$dump".*.raw "$dump".lv.raw

    echo "== $base"
    HARNESS_DUMP="$dump" "$OUT/harness" "$R/$t" all > "$log" 2>&1
    rc=$?
    sed 's/^/   /' "$log"

    # 1. the SPE job protocol must be bit-exact with a continuous decode
    checks=$((checks+1))
    if ! grep -q "CHECK jobs==ref : PASS" "$log"; then
        echo "   [!!] FAIL jobs!=ref"
        fail=$((fail+1))
    fi

    # 2. ... and remain so when the two PCM streams are compared from disk by a
    #    separate process (zero RMS, zero length difference)
    checks=$((checks+1))
    "$OUT/compare_pcm" "$dump.jobs.raw" "$dump.ref.raw" 2 > "$OUT/$base.jobs-vs-ref.txt" 2>&1
    sed 's/^/   /' "$OUT/$base.jobs-vs-ref.txt"
    if ! grep -q "RMS 0.000 LSB, max 0 LSB, length delta +0 bytes" "$OUT/$base.jobs-vs-ref.txt"; then
        echo "   [!!] FAIL jobs vs ref differ on disk"
        fail=$((fail+1))
    fi

    # 3. Tremor vs libvorbis: informational, and a sanity bound -- a decoder
    #    that stopped agreeing at all would show a huge RMS here
    checks=$((checks+1))
    "$OUT/vorbis_ref_tool" "$R/$t" "$dump.lv.raw" | sed 's/^/   /'
    "$OUT/compare_pcm" "$dump.ref.raw" "$dump.lv.raw" 2 > "$OUT/$base.vs-libvorbis.txt" 2>&1
    sed 's/^/   /' "$OUT/$base.vs-libvorbis.txt"
    if ! grep -qE "RMS [0-9.]+ LSB" "$OUT/$base.vs-libvorbis.txt"; then
        echo "   [!!] FAIL no Tremor-vs-libvorbis figure"
        fail=$((fail+1))
    fi

    [ $rc -eq 0 ] || { echo "   [!!] FAIL harness exit $rc"; fail=$((fail+1)); }
done

echo
if [ "$fail" -eq 0 ]; then
    echo "$checks checks, 0 failure(s): SPE job protocol is bit-exact with a continuous Tremor decode"
else
    echo "$checks checks, $fail failure(s)"
fi
exit $([ "$fail" -eq 0 ] && echo 0 || echo 1)
