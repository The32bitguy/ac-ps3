#!/bin/sh
# audio_test.sh - build and run the ps3audio host test (no cellAudio, the mixer
# runs into the capture ring). Run from the repo root or from anywhere.
#
# Compiles the shim's C sources with gcc (it is C, not C++), links the C++
# test with g++, then runs it. Output goes to stdout for pasting into
# docs/audio-port.md.
#
# NOTE: this file is checked in with LF endings. If a Windows checkout restored
# CRLF, strip it before running under WSL, whose sh rejects it:
#   dos2unix tools/tests/audio_test.sh

set -e

CC=${CC:-/c/mingw64/bin/gcc}
CXX=${CXX:-/c/mingw64/bin/g++}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-"$ROOT/build/out/audio-test/audio_test"}

OBJ=$(dirname "$OUT")/obj

mkdir -p "$(dirname "$OUT")"
mkdir -p "$OBJ"

CFLAGS="-std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -DPS3AUDIO_HOST_NULL -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include"
CXXFLAGS="-std=c++03 -Wall -Wextra -O2 -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include"
LDFLAGS=""

# ASAN=1 adds -fsanitize=address. mingw has no libasan, so run that pass under
# WSL's gcc, which is also what produced the wave-4 evidence in docs/audio-port.md:
#
#   scripts/wsl.sh -c 'ASAN=1 CC=gcc CXX=g++ sh tools/tests/audio_test.sh'
#
# Unlike the ps3gl host test this one is fully ASan-clean: the queue ring is a
# static array inside ps3_source, so an unmasked queue[qcur] past 32 slots stays
# inside the sources[] global and only the behavioural checks (section 8) catch
# it; an index past the whole array would be a global-buffer-overflow.
if [ "${ASAN:-0}" = "1" ]; then
    CFLAGS="$CFLAGS -fsanitize=address -fno-omit-frame-pointer"
    CXXFLAGS="$CXXFLAGS -fsanitize=address -fno-omit-frame-pointer"
    LDFLAGS="-fsanitize=address"
    echo "== AddressSanitizer pass"
fi

set -x
$CC $CFLAGS -c "$ROOT/src/ps3audio/ps3audio.c"        -o "$OBJ/ps3audio.o"
$CC $CFLAGS -c "$ROOT/src/ps3audio/ps3audio_device.c" -o "$OBJ/ps3audio_device.o"
$CXX $CXXFLAGS -c "$ROOT/tools/tests/audio_test.cpp"  -o "$OBJ/audio_test.o"
$CXX -o "$OUT" "$OBJ/audio_test.o" "$OBJ/ps3audio.o" "$OBJ/ps3audio_device.o" $LDFLAGS -lm
set +x

echo
echo "=== running $OUT ==="
"$OUT"
