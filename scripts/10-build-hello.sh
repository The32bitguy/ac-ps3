#!/usr/bin/env bash
# scripts/10-build-hello.sh -- T02 step 3: build the minimal PSL1GHT hello world
# to .elf, then sign it to .self, and verify the ELF/PPU sections.
#
#   bash scripts/10-build-hello.sh
#
# Env: PS3DEV/PSL1GHT autodetected by scripts/ps3dev-env.sh.
# Output: scripts/samples/hello/acps3-hello.{elf,self}
#         build-ps3-logs/bin/acps3-hello.{elf,self}
#         build-ps3-logs/20-hello.txt
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
LOGDIR=${BUILD_PS3_LOGDIR:-$ROOT/build-ps3-logs}
BINDIR=${BUILD_PS3_BINDIR:-$LOGDIR/bin}
mkdir -p "$LOGDIR" "$BINDIR"
LOG=$LOGDIR/20-hello.txt
: > "$LOG"

say() { printf '%s\n' "$*" | tee -a "$LOG"; }
run() { # run <cmd...> -- echo the command, append output to the log
  say "\$ $*"
  "$@" >>"$LOG" 2>&1
  local rc=$?
  say "  [rc=$rc]"
  return $rc
}

say "=== hello world build $(date -u) ==="
# shellcheck source=./ps3dev-env.sh
. "$HERE/ps3dev-env.sh" || exit 1
say "PS3DEV=$PS3DEV"
say "PSL1GHT=$PSL1GHT"
say "CC=$CC  CXX=$CXX"
say "PATH=$PATH"
say ""

run which ppu-gcc || exit 1
run ppu-gcc --version || exit 1
run ppu-ld --version || exit 1
say ""

SAMPLE=$HERE/samples/hello
cd "$SAMPLE" || exit 1
say "--- sample dir: $SAMPLE"
say ""

run make clean
# VERBOSE=1 makes ppu_rules echo every command, which is what the doc quotes.
run make VERBOSE=1 || { say "BUILD FAILED -- see $LOG"; exit 1; }
say ""

for f in acps3-hello.elf acps3-hello.self; do
  if [ -f "$SAMPLE/$f" ]; then
    say "produced: $SAMPLE/$f ($(stat -c%s "$SAMPLE/$f") bytes)"
    cp -f "$SAMPLE/$f" "$BINDIR/$f"
  else
    say "MISSING: $SAMPLE/$f"
  fi
done
say ""

say "--- ppu-objdump -f (ELF file header) ---"
run ppu-objdump -f "$SAMPLE/acps3-hello.elf"
say ""
say "--- ppu-objdump -p (program headers: LV2 PT_LOAD layout) ---"
run ppu-objdump -p "$SAMPLE/acps3-hello.elf"
say ""

say "--- ppu-objdump -h (PPU sections) ---"
run ppu-objdump -h "$SAMPLE/acps3-hello.elf"
say ""
say "--- ppu-readelf -h (PPU ELF header) ---"
run ppu-readelf -h "$SAMPLE/acps3-hello.elf"
say ""
say "--- ppu-readelf -l (program headers / segment types) ---"
run ppu-readelf -l "$SAMPLE/acps3-hello.elf"
say ""
say "--- .self header (SELF magic 0x53434500, header size 0x20) ---"
run od -A x -t x1z -v -N 64 "$SAMPLE/acps3-hello.self"
say ""
say "--- sha256 ---"
( cd "$BINDIR" && sha256sum acps3-hello.elf acps3-hello.self ) | tee -a "$LOG"
say ""
say "=== hello world build done $(date -u) ==="
