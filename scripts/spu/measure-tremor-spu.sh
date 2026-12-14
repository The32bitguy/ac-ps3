#!/usr/bin/env bash
# quick size probe: compile the Tremor decoder with spu-gcc, print section totals
set -e
T=<repo>/third_party/tremor
export PATH=/opt/ps3dev/spu/bin:$PATH
O=/tmp/spuobj; rm -rf $O; mkdir -p $O
SRCS="block codebook floor0 floor1 info mapping0 mdct registry res012 sharedbook synthesis window"
for s in $SRCS; do
  spu-gcc -O2 -fno-strict-aliasing -I$T/include -I$T -c $T/$s.c -o $O/$s.o
done
spu-size -t $O/*.o | tail -20
