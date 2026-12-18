#!/usr/bin/env bash
# scripts/spu/build-spu-raytable.sh -- compile the SPU occlusion ray table (R86) with spu-gcc.
#
#   scripts/wsl.sh scripts/spu/build-spu-raytable.sh
#
# Produces $SPU_OUT/spu_raytable.elf (default build/out/ps3client/spu), which
# build/Makefile.ps3client embeds with `bin2s -a 64` into ac_client.elf.
#
# LS gate (lesson of r46/r47, where a run-time heap overflowed Local Store and
# froze the console): the image has no heap, so its whole LS footprint is the
# static image plus the stack.  The build FAILS unless text+data+bss stays under
# LS_IMAGE_MAX, which leaves >= 128 KB of the 256 KB Local Store for the stack.
set -e
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
S=$R/src/spu
export PATH=/opt/ps3dev/spu/bin:$PATH
OUT=${SPU_OUT:-$R/build/out/ps3client/spu}
mkdir -p "$OUT"
LS_IMAGE_MAX=131072

spu-gcc -O2 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing \
        -I/opt/ps3dev/spu/include -I"$R/src" \
        -o "$OUT/spu_raytable.elf" "$S/spu_raytable.c" -L/opt/ps3dev/spu/lib -lsputhread

# no malloc/sbrk may be linked in: the design depends on a static LS layout
if spu-nm "$OUT/spu_raytable.elf" | grep -E ' [TtW] (malloc|sbrk|_sbrk_r|free)$' >/dev/null; then
  echo "SPU LS GATE FAIL: heap functions linked into spu_raytable.elf"; exit 1
fi
total=$(spu-size -A "$OUT/spu_raytable.elf" | awk '$1 ~ /^\.(text|data|rodata|bss|ctors|dtors|eh_frame|init|fini|toe)/ {s+=$2} END {print s+0}')
echo "== $OUT/spu_raytable.elf: static image $total bytes (limit $LS_IMAGE_MAX)"
spu-size -A "$OUT/spu_raytable.elf" | grep -E "^\.(text|rodata|data|bss)" | sed 's/^/   /'
if [ "$total" -ge "$LS_IMAGE_MAX" ]; then echo "SPU LS GATE FAIL"; exit 1; fi
echo "SPU LS GATE ok"
