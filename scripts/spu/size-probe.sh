#!/usr/bin/env bash
# measure the SPU link with different optimisation levels / options
set -e
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
T=$R/third_party/tremor; O=$R/third_party/ogg; S=$R/src/ps3audio/spu
export PATH=/opt/ps3dev/spu/bin:$PATH
for OPT in "-O2" "-Os" "-O2 -fno-tree-vectorize" "-Os -fno-tree-vectorize"; do
  B=/tmp/spusz; rm -rf $B; mkdir -p $B
  C="$OPT -fno-strict-aliasing -ffunction-sections -fdata-sections -include $S/md_endian.h -I$T -I$O/include -I$S -I/opt/ps3dev/spu/include"
  ok=1
  for s in block codebook floor0 floor1 info mapping0 mdct registry res012 sharedbook synthesis window; do
    spu-gcc $C -c $T/$s.c -o $B/$s.o || ok=0
  done
  spu-gcc $C -c $O/lib/bitwise.c -o $B/bitwise.o
  spu-gcc $C -c $S/music_dec.c -o $B/music_dec.o
  spu-gcc $C -c $S/spu_music.c -o $B/spu_music.o
  spu-gcc -Wl,--gc-sections -o $B/m.elf $B/*.o -L/opt/ps3dev/spu/lib -lsputhread -lm
  printf "%-30s " "$OPT"
  spu-size -A $B/m.elf | awk '$1==".text"||$1==".rodata"||$1==".data"||$1==".bss"{s+=$2; printf "%s=%s ", $1, $2} END{printf "| static=%d\n", s}'
done
