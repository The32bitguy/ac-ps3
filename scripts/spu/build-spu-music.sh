#!/usr/bin/env bash
# scripts/spu/build-spu-music.sh -- compile the SPE music job with spu-gcc.
#
#   scripts/wsl.sh scripts/spu/build-spu-music.sh            # build
#   scripts/wsl.sh scripts/spu/build-spu-music.sh sizes      # build + LS report
#
# Produces build/out/ps3client/spu/spu_music.elf, which
# build/Makefile.ps3client embeds with `bin2s -a 64` into ac_client.elf.
#
# The Tremor + libogg-bitwise sources are compiled HERE, for the SPU only; they
# appear in no PPU object.
set -e
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
T=$R/third_party/tremor
O=$R/third_party/ogg
S=$R/src/ps3audio/spu
export PATH=/opt/ps3dev/spu/bin:$PATH
OUT=${SPU_OUT:-$R/build/out/ps3client/spu}
OBJ=$OUT/obj
mkdir -p "$OBJ"

# tremor_prefix.h renames Tremor's global symbols to ac_*.  The SPE image needs
# no renaming (nothing else is linked into it), but it is applied here anyway so
# that the SPE code and the PPE fallback are the *same* compilation of Tremor,
# symbol for symbol -- that equality is what "tremor vs tremor is bit-exact"
# rests on.  src/ps3audio/spu/tremor_prefix.h explains the collision.
COMMON="-Os -DACPS3_SPU_WIN_TRIM -fno-strict-aliasing -ffunction-sections -fdata-sections \
        -include $S/md_endian.h -include $S/tremor_prefix.h \
        -I$T -I$O/include -I$S -I/opt/ps3dev/spu/include"

DEC_SRCS="block codebook floor0 floor1 info mapping0 mdct registry res012 sharedbook synthesis window"

objs=""
for s in $DEC_SRCS; do
  spu-gcc $COMMON -c "$T/$s.c" -o "$OBJ/dec_$s.o"
  objs="$objs $OBJ/dec_$s.o"
done
spu-gcc $COMMON -c "$O/lib/bitwise.c" -o "$OBJ/ogg_bitwise.o"
spu-gcc $COMMON -c "$S/music_dec.c"   -o "$OBJ/music_dec.o"
spu-gcc $COMMON -c "$S/spu_music.c"   -o "$OBJ/spu_music.o"

spu-gcc -Wl,--gc-sections -o "$OUT/spu_music.elf" \
        $objs "$OBJ/ogg_bitwise.o" "$OBJ/music_dec.o" "$OBJ/spu_music.o" \
        -L/opt/ps3dev/spu/lib -lsputhread -lm

echo "== $OUT/spu_music.elf"
spu-size -A "$OUT/spu_music.elf" | grep -E "^\.(text|rodata|data|bss)|Total" | sed 's/^/   /'
if [ "${1:-}" = "sizes" ]; then
  echo "== per-object (text+rodata+data+bss)"
  spu-size -t "$OBJ"/*.o | sort -n | tail -25 | sed 's/^/   /'
  echo "== largest .rodata tables"
  spu-nm --size-sort --print-size "$OUT/spu_music.elf" 2>/dev/null | tail -12 | sed 's/^/   /'
fi
