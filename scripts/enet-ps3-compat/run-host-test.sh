#!/usr/bin/env bash
# scripts/enet-ps3-compat/run-host-test.sh -- build and run the host unit test
# for the portable half of the ENet LV2 backend.
#
#   bash scripts/enet-ps3-compat/run-host-test.sh
#
# Uses the mingw g++/gcc that build/Makefile.host uses (C:/mingw64) or, on any
# other machine, $CC. Nothing is written outside build/out/enetcompat.
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=$ROOT/build/out/enetcompat

MINGW=${MINGW:-C:/mingw64}
if [ -x "$MINGW/bin/gcc.exe" ]; then CC=$MINGW/bin/gcc.exe; elif command -v gcc >/dev/null 2>&1; then CC=gcc; else CC=cc; fi

mkdir -p "$OUT"

echo "=== compiling $HERE/enet_host_backend.c (portable half) + test ==="
echo "\$ $CC -O2 -Wall -Wextra -I$HERE -o $OUT/enet_host_backend_test.exe ..."
"$CC" -O2 -Wall -Wextra -I"$HERE" \
    -o "$OUT/enet_host_backend_test.exe" \
    "$HERE/enet_host_backend_test.c" "$HERE/enet_host_backend.c" || {
    echo "BUILD FAILED"; exit 1; }
echo "  built $OUT/enet_host_backend_test.exe"
echo

"$OUT/enet_host_backend_test.exe"
rc=$?

echo
if [ "$rc" -eq 0 ]; then echo "=== host test OK ==="; else echo "=== host test FAILED (rc=$rc) ==="; fi
exit "$rc"
