#!/usr/bin/env bash
# scripts/20-build-ps3gl-sample.sh -- T02 step 4: build the ps3gl sample.
#
# Compiles the UNMODIFIED ps3gl sources from vendor/samples/ps3gl-xash plus a
# standalone main() (scripts/samples/ps3gl-triangle) into
#   acps3-ps3gl-tri.elf   (PPU ELF)
#   acps3-ps3gl-tri.self  (signed, CEX)
# and verifies the ELF's LV2 sections/program headers.
#
#   bash scripts/20-build-ps3gl-sample.sh
#
# Logs: build-ps3-logs/30-ps3gl.txt
# Binaries copied to: build-ps3-logs/bin/
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
LOGDIR=${BUILD_PS3_LOGDIR:-$ROOT/build-ps3-logs}
BINDIR=${BUILD_PS3_BINDIR:-$LOGDIR/bin}
mkdir -p "$LOGDIR" "$BINDIR"
LOG=$LOGDIR/30-ps3gl.txt
: > "$LOG"

say() { printf '%s\n' "$*" | tee -a "$LOG"; }
run() {
  say "\$ $*"
  "$@" >>"$LOG" 2>&1
  local rc=$?
  say "  [rc=$rc]"
  return $rc
}

say "=== ps3gl sample build $(date -u) ==="
# shellcheck source=./ps3dev-env.sh
. "$HERE/ps3dev-env.sh" || exit 1

# ps3gl sources: the pristine vendor copy. Override to build another checkout.
export PS3GL_DIR=${PS3GL_DIR:-$ROOT/vendor/samples/ps3gl-xash}

say "PS3DEV=$PS3DEV"
say "PSL1GHT=$PSL1GHT"
say "PS3GL_DIR=$PS3GL_DIR"
say ""

SAMPLE=$HERE/samples/ps3gl-triangle
cd "$SAMPLE" || exit 1

say "--- ps3gl sources under test ---"
run make ps3gl-check
say ""
say "--- offline shaders checked in next to the sources (no cgcomp at build time) ---"
run bash -c 'ls -1 "$1/shaders"' _ "$PS3GL_DIR"
say ""
say "--- ps3gl_shader_data.h (embeds the .vpo/.fpo blobs) ---"
run bash -c 'ls -l "$1/ps3gl_shader_data.h"; head -8 "$1/ps3gl_shader_data.h"' _ "$PS3GL_DIR"
say ""
say "--- cgcomp, only needed to regenerate shaders from .vcg/.fcg ---"
say "\$ command -v cgcomp"
if command -v cgcomp >/dev/null 2>&1; then
  say "  $(command -v cgcomp)"
  run bash -c 'cgcomp 2>&1 | head -4'
else
  say "  (not installed)"
fi
say ""

run make clean
# VERBOSE=1 shows the full ppu-gcc command lines, which is what the doc quotes.
run make VERBOSE=1 || { say "BUILD FAILED -- see $LOG"; exit 1; }
say ""

for f in acps3-ps3gl-tri.elf acps3-ps3gl-tri.self; do
  if [ -f "$SAMPLE/$f" ]; then
    say "produced: $SAMPLE/$f ($(stat -c%s "$SAMPLE/$f") bytes)"
    cp -f "$SAMPLE/$f" "$BINDIR/$f"
  else
    say "MISSING: $SAMPLE/$f"
  fi
done
say ""

say "--- ppu-objdump -f ---"
run ppu-objdump -f "$SAMPLE/acps3-ps3gl-tri.elf"
say ""
say "--- ppu-objdump -h (LV2 sections) ---"
run ppu-objdump -h "$SAMPLE/acps3-ps3gl-tri.elf"
say ""
say "--- ppu-readelf -h ---"
run ppu-readelf -h "$SAMPLE/acps3-ps3gl-tri.elf"
say ""
say "--- .self magic (first 64 bytes) ---"
run od -A x -t x1z -v -N 64 "$SAMPLE/acps3-ps3gl-tri.self"
say ""
say "--- unresolved symbols (must be empty) ---"
say "\$ ppu-nm -u $SAMPLE/acps3-ps3gl-tri.elf"
ppu-nm -u "$SAMPLE/acps3-ps3gl-tri.elf" 2>&1 | tee -a "$LOG"
say ""
say "--- sha256 ---"
( cd "$BINDIR" && sha256sum acps3-ps3gl-tri.elf acps3-ps3gl-tri.self ) | tee -a "$LOG"
say ""
say "=== ps3gl sample build done $(date -u) ==="
