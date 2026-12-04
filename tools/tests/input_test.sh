#!/bin/sh
# input_test.sh - build and run the PS3 input layer host test (src/ps3input.cpp).
# Run from the repo root or from anywhere.
#
# The module has no device dependency off PS3 (the PSL1GHT readers are behind
# #ifdef PS3), so the same source the console build uses is compiled here with
# the host g++ and exercised with synthetic raw reports.  Output goes to stdout
# for pasting into docs/input.md.

set -e

CXX=/c/mingw64/bin/g++
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-"$ROOT/build/out/input-test/input_test"}
OBJ=$(dirname "$OUT")/obj

mkdir -p "$(dirname "$OUT")"
mkdir -p "$OBJ"

CXXFLAGS="-std=c++03 -Wall -Wextra -O2 -I$ROOT/src"

set -x
$CXX $CXXFLAGS -c "$ROOT/src/ps3input.cpp"       -o "$OBJ/ps3input.o"
$CXX $CXXFLAGS -c "$ROOT/tools/tests/input_test.cpp" -o "$OBJ/input_test.o"
$CXX -o "$OUT" "$OBJ/input_test.o" "$OBJ/ps3input.o"
set +x

"$OUT"
