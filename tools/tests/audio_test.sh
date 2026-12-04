#!/bin/sh
# audio_test.sh - build and run the ps3audio host test (no cellAudio, the mixer
# runs into the capture ring). Run from the repo root or from anywhere.
#
# Compiles the shim's C sources with gcc (it is C, not C++), links the C++
# test with g++, then runs it. Output goes to stdout for pasting into
# docs/audio-port.md.

set -e

CC=/c/mingw64/bin/gcc
CXX=/c/mingw64/bin/g++
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-"$ROOT/build/out/audio-test/audio_test"}

OBJ=$(dirname "$OUT")/obj

mkdir -p "$(dirname "$OUT")"
mkdir -p "$OBJ"

CFLAGS="-std=c99 -Wall -Wextra -Wno-unused-parameter -O2 -DPS3AUDIO_HOST_NULL -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include"
CXXFLAGS="-std=c++03 -Wall -Wextra -O2 -I$ROOT/src/ps3audio -I$ROOT/src/ps3audio/include"

set -x
$CC $CFLAGS -c "$ROOT/src/ps3audio/ps3audio.c"        -o "$OBJ/ps3audio.o"
$CC $CFLAGS -c "$ROOT/src/ps3audio/ps3audio_device.c" -o "$OBJ/ps3audio_device.o"
$CXX $CXXFLAGS -c "$ROOT/tools/tests/audio_test.cpp"  -o "$OBJ/audio_test.o"
$CXX -o "$OUT" "$OBJ/audio_test.o" "$OBJ/ps3audio.o" "$OBJ/ps3audio_device.o" -lm
set +x

echo
echo "=== running $OUT ==="
"$OUT"
