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
# The archive is verified against a pinned sha256 BEFORE anything is extracted
# or executed (fail closed: no pin for the TAG -> abort; mismatch -> abort).
# See docs/security-hardening.md.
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

# ---------------------------------------------------------------- integrity (fail closed)
# security: the tarball is extracted into PREFIX and its compilers/signers are executed by the
# smoke test below, so it must match a checksum recorded in this repo before any of that happens.
# The pinned values come from docs/build-ps3.md section 10; a new TAG needs its own, recorded,
# checksum (or an explicit PS3DEV_TARBALL_SHA256 for a one-off install).
case "$TAG" in
  nightly-2026-11-16) PINNED_SHA256=${PS3DEV_TARBALL_SHA256:-1d4a518cd0afc05dd75246d71ca016d8f8aa918ba3ec452ba92b865137afe054} ;;
  *)                  PINNED_SHA256=${PS3DEV_TARBALL_SHA256:-} ;;
esac

say "--- archive integrity ---"
run ls -l "$ARCHIVE"
if [ -z "$PINNED_SHA256" ]; then
  say "[FAIL] no pinned sha256 for TAG '$TAG': refusing to extract an unverified SDK."
  say "       verify the archive by hand, then set PS3DEV_TARBALL_SHA256=<sha256> and"
  say "       record the value in docs/build-ps3.md section 10."
  exit 1
fi
ACTUAL_SHA256=$(sha256sum "$ARCHIVE" | awk '{print $1}')
say "  sha256    $ACTUAL_SHA256"
say "  expected  $PINNED_SHA256"
if [ "$ACTUAL_SHA256" != "$PINNED_SHA256" ]; then
  say "[FAIL] sha256 mismatch for $ARCHIVE: refusing to extract or execute it."
  say "       delete the cached archive, re-download, and check docs/build-ps3.md section 10."
  exit 1
fi
say "  sha256 OK"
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
