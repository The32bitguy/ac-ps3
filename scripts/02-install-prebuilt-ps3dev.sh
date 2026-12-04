#!/usr/bin/env bash
# scripts/02-install-prebuilt-ps3dev.sh -- install the official prebuilt PS3 SDK.
#
#   bash scripts/02-install-prebuilt-ps3dev.sh [PREFIX] [TAG]
#
# Defaults: PREFIX=/usr/local/ps3dev-verify   TAG=nightly-2026-11-16
#
# Downloads https://github.com/ps3dev/ps3dev/releases/download/<TAG>/
# ps3dev-linux-X64.tar.gz (300 MB: PPU+SPU gcc, PSL1GHT, ps3libraries
# portlibs), extracts its single top-level `ps3dev/` directory to PREFIX and
# verifies the result. Fast path -- ~2 minutes instead of ~1 hour of gcc.
#
# Logs: build-ps3-logs/15-prebuilt-install.txt
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
LOGDIR=$ROOT/build-ps3-logs
mkdir -p "$LOGDIR"
LOG=$LOGDIR/15-prebuilt-install.txt
: > "$LOG"

PREFIX=${1:-/usr/local/ps3dev-verify}
TAG=${2:-nightly-2026-11-16}
CACHE=${PS3DEV_CACHE:-/usr/local/src/ps3dev-prebuilt}
ARCHIVE=$CACHE/ps3dev-linux-X64-$TAG.tar.gz
URL=https://github.com/ps3dev/ps3dev/releases/download/$TAG/ps3dev-linux-X64.tar.gz

say() { printf '%s\n' "$*" | tee -a "$LOG"; }
run() { say "\$ $*"; "$@" >>"$LOG" 2>&1; local rc=$?; say "  [rc=$rc]"; return $rc; }

say "=== prebuilt PS3 SDK install $(date -u) ==="
say "PREFIX = $PREFIX"
say "TAG    = $TAG"
say ""

mkdir -p "$CACHE"
if [ ! -s "$ARCHIVE" ]; then
  say "--- downloading $URL ---"
  run curl -L --fail --retry 3 --retry-delay 5 -o "$ARCHIVE" "$URL" || exit 1
else
  say "--- using cached $ARCHIVE ---"
fi
say "--- archive checksum / size ---"
run ls -l "$ARCHIVE"
run sha256sum "$ARCHIVE"
say ""

say "--- extracting (top-level 'ps3dev/' -> $PREFIX) ---"
mkdir -p "$PREFIX"
run tar xzf "$ARCHIVE" -C "$PREFIX" --strip-components=1 || exit 1
say ""

say "--- installed tree ---"
run ls -1 "$PREFIX"
say ""

say "--- smoke test with PREFIX as PS3DEV ---"
(
  export PS3DEV=$PREFIX
  export PSL1GHT=$PREFIX
  export PATH=$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH

  say "\$ ppu-gcc --version";  ppu-gcc --version 2>&1 | head -1 | tee -a "$LOG"
  say "\$ ppu-g++ --version";  ppu-g++ --version 2>&1 | head -1 | tee -a "$LOG"
  say "\$ spu-gcc --version";  spu-gcc --version 2>&1 | head -1 | tee -a "$LOG"
  say "\$ ppu-ld --version";   ppu-ld  --version 2>&1 | head -1 | tee -a "$LOG"
  say "\$ ppu-objdump --version"; ppu-objdump --version 2>&1 | head -1 | tee -a "$LOG"
  say "\$ which make_self fself sprxlinker pkg sfo cgcomp"
  for t in make_self fself sprxlinker pkg sfo cgcomp ps3load; do
    printf '  %-12s %s\n' "$t" "$(command -v $t || echo MISSING)" | tee -a "$LOG"
  done
  say ""
  say "--- PSL1GHT headers/libs present? ---"
  printf '  sysutil.h : %s\n' "$(ls "$PSL1GHT/ppu/include/sysutil/sysutil.h" 2>/dev/null || echo MISSING)" | tee -a "$LOG"
  printf '  rsx.h     : %s\n' "$(ls "$PSL1GHT/ppu/include/rsx/rsx.h" 2>/dev/null || echo MISSING)" | tee -a "$LOG"
  printf '  librsx.a  : %s\n' "$(ls "$PSL1GHT/ppu/lib/librsx.a" 2>/dev/null || echo MISSING)" | tee -a "$LOG"
  printf '  portlibs  : %s\n' "$(ls -d "$PSL1GHT/portlibs/ppu/lib" 2>/dev/null || echo MISSING)" | tee -a "$LOG"
  say ""
  say "--- versions recorded by the release ---"
  cat "$PREFIX/build.txt" 2>/dev/null | tee -a "$LOG"
)
say ""
say "=== prebuilt PS3 SDK install done $(date -u) ==="
say "next: PS3DEV=$PREFIX bash scripts/10-build-hello.sh"
