#!/usr/bin/env bash
set -e
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
T=$R/third_party/tremor
O=$R/third_party/ogg
S=$R/src/ps3audio
mkdir -p $R/build/out/spu-music-test
gcc -O1 -include $S/spu/md_endian.h -I$T -I$O/include -I$S -I$S/spu \
  -o $R/build/out/spu-music-test/probe $R/tools/tests/spu_music/probe.c \
  $S/music_ogg.c $S/spu/music_dec.c \
  $T/block.c $T/codebook.c $T/floor0.c $T/floor1.c $T/info.c $T/mapping0.c \
  $T/mdct.c $T/registry.c $T/res012.c $T/sharedbook.c $T/synthesis.c $T/window.c \
  $O/lib/bitwise.c -lm
$R/build/out/spu-music-test/probe "$@"
