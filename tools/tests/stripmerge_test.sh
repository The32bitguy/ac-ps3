#!/bin/sh
# stripmerge_test.sh - R85 host gate: merged model strips == AC's tristrip draws.
# Run under WSL: scripts/wsl.sh -c 'sh tools/tests/stripmerge_test.sh'
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/out/stripmerge-test
mkdir -p "$OUT"
${CXX:-g++} -O1 -w -I"$ROOT/src" -I"$ROOT/vendor/AC/source/enet/include" $(sdl2-config --cflags 2>/dev/null || echo -I/usr/include/SDL2) -o "$OUT/stripmerge_test" "$ROOT/tools/tests/stripmerge_test.cpp"
find "$ROOT/build/out/run/packages/models" \( -name '*.md2' -o -name '*.md3' \) -print0 | xargs -0 "$OUT/stripmerge_test"
