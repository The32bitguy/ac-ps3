#!/bin/sh
# spumix_test.sh - R78 host gate: the SPU mixer's job path (mix mode 2, the SPU's
# own kernel run on the host) against the PPU mixer (mode 0), through the real
# AL shim on the null backend.  Run under WSL: scripts/wsl.sh -c 'sh tools/tests/spumix_test.sh'
set -e
CC=${CC:-gcc}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/out/spumix-test
mkdir -p "$OUT"
CFLAGS="-std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -DPS3AUDIO_HOST_NULL -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include"
$CC $CFLAGS -c "$ROOT/src/ps3audio/ps3audio.c" -o "$OUT/ps3audio.o"
$CC $CFLAGS -c "$ROOT/src/ps3audio/ps3audio_device.c" -o "$OUT/ps3audio_device.o"
$CC $CFLAGS -c "$ROOT/tools/tests/spumix_test.c" -o "$OUT/spumix_test.o"
$CC -o "$OUT/spumix_test" "$OUT/spumix_test.o" "$OUT/ps3audio.o" "$OUT/ps3audio_device.o" -lm
"$OUT/spumix_test"
