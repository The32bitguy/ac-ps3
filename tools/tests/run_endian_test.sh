#!/bin/sh
# Build and run the AC-PS3 endian layer test on the host (little-endian g++).
#
#   usage: tools/tests/run_endian_test.sh [path-to-g++]
#
# The test forces the big-endian swap paths on (endianswapforcetest), so the normally dead code
# is exercised on the little-endian host build. Exits non-zero if any check fails.
set -e

CXX=${1:-/c/mingw64/bin/g++}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT="$HERE/../.."

# engine headers only - src/protocol.cpp is the one engine file the test links (for putint/getint)
INCLUDES="-I $ROOT/src -I $ROOT/vendor/AC/source/include -I $ROOT/vendor/AC/source/enet/include"
# -static keeps the test runnable without adding the mingw bin directory to PATH
FLAGS="-DSTANDALONE -std=gnu++03 -O1 -w -static"

cd "$HERE"
mkdir -p bin
rm -f bin/endian_map_legacy.bin bin/endian_map_new.bin

echo "== compiling with $CXX"
$CXX $FLAGS $INCLUDES \
    endian_test.cpp endian_test_stubs.cpp "$ROOT/src/protocol.cpp" \
    -o bin/endian_test.exe

echo "== running"
rc=0
./bin/endian_test.exe || rc=$?

echo
echo "== before/after byte comparison of a saved test map"
if cmp -s bin/endian_map_legacy.bin bin/endian_map_new.bin; then
    echo "OK: bin/endian_map_legacy.bin (unpatched code path) and bin/endian_map_new.bin"
    echo "    (endian layer with the swaps off) are byte-identical, $(wc -c < bin/endian_map_new.bin) bytes"
else
    echo "FAIL: the saved maps differ"
    cmp -l bin/endian_map_legacy.bin bin/endian_map_new.bin | head
    exit 1
fi
echo
echo "-- hexdump of the first 96 bytes (\"ACMP\", little-endian version/headersize/sfactor/numents, maptitle):"
od -A d -t x1z -N 96 bin/endian_map_new.bin
echo "-- hexdump around offset 912 (header tail: waterlevel at 916, watercolor at 920):"
od -A d -t x1z -j 912 -N 32 bin/endian_map_new.bin
echo "-- the first entity record starts at offset 980 (sizeof(header)), the cubes follow the entities."

exit $rc
