#!/bin/sh
# walk_test.sh - r95 host gate: SPU walk occlusion kernel == AC's float isoccluded, bit for bit.
# Run under WSL: scripts/wsl.sh -c 'sh tools/tests/walk_test.sh'
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/out/walk-test
mkdir -p "$OUT"
for O in -O0 -O2; do
${CC:-gcc} -std=gnu99 $O -ffp-contract=off -Wall -I"$ROOT/src" -o "$OUT/walk_test" "$ROOT/tools/tests/walk_test.c" -lm
"$OUT/walk_test" ${1:-3000}
done
