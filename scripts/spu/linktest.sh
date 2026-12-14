#!/usr/bin/env bash
# Link the Tremor decoder for the SPU and report LS usage (text+data+bss).
set -e
R=<repo>
T=$R/third_party/tremor
O=$R/third_party/ogg
export PATH=/opt/ps3dev/spu/bin:$PATH
B=/tmp/spulink; rm -rf $B; mkdir -p $B
CFLAGS="-O2 -fno-strict-aliasing -include $R/src/ps3audio/spu/md_endian.h -I$T -I$O/include"
for s in block codebook floor0 floor1 info mapping0 mdct registry res012 sharedbook synthesis window; do
  spu-gcc $CFLAGS -c $T/$s.c -o $B/$s.o
done
spu-gcc $CFLAGS -c $O/lib/bitwise.c -o $B/bitwise.o
spu-gcc $CFLAGS -c $R/src/ps3audio/spu/music_dec.c -o $B/music_dec.o
spu-gcc $CFLAGS -c $R/src/ps3audio/spu/spu_music.c -o $B/spu_music.o
spu-gcc -Wl,--gc-sections -o $B/music.elf $B/*.o -lm
spu-size -A $B/music.elf | grep -E "^\.(text|rodata|data|bss|spu_|heap)|Total"
echo "--- sections ---"
spu-readelf -SW $B/music.elf | grep -E "Name|text|rodata|data|bss"
