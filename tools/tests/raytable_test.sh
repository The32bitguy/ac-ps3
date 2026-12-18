#!/bin/sh
# raytable_test.sh - R86 host gate: integer ray-table kernel == AC's float loop, bit for bit.
# Run under WSL: scripts/wsl.sh -c 'sh tools/tests/raytable_test.sh'
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/out/raytable-test
mkdir -p "$OUT"
${CC:-gcc} -std=c99 -O2 -ffp-contract=off -Wall -I"$ROOT/src" -o "$OUT/raytable_test" "$ROOT/tools/tests/raytable_test.c" -lm
"$OUT/raytable_test" ${1:-3000}
