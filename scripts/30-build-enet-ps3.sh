#!/usr/bin/env bash
# scripts/30-build-enet-ps3.sh -- cross-builds AC's bundled ENet for the PS3.
#
#   bash scripts/30-build-enet-ps3.sh [OUTDIR]
#
# Produces libenet.a (PPU, big-endian, LV2) from the pristine
# vendor/AC/source/enet sources -- no copies, no edits, only an include-path
# overlay (scripts/enet-ps3-compat) plus two -D defines.
#
# Mapping done by the overlay (see the headers for the reasoning):
#   <sys/socket.h>  -> <net/socket.h> + <net/select.h>   (PSL1GHT names)
#   <arpa/inet.h>   -> <netinet/in.h>
#   <sys/ioctl.h>   -> FIONBIO/ioctl() implemented over SO_NBIO
#   -DHAS_SOCKLEN_T   PSL1GHT already typedefs socklen_t (u32)
#   -DSOMAXCONN=128   not provided by <net/socket.h>
#
# Logs: build-ps3-logs/25-enet.txt
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
LOGDIR=$ROOT/build-ps3-logs
mkdir -p "$LOGDIR"
LOG=$LOGDIR/25-enet.txt
: > "$LOG"

ENET_SRC=${ENET_SRC:-$ROOT/vendor/AC/source/enet}
COMPAT=$HERE/enet-ps3-compat
OUT=${1:-$LOGDIR/enet-build}

say() { printf '%s\n' "$*" | tee -a "$LOG"; }

say "=== ENet cross-build for PS3 $(date -u) ==="
# shellcheck source=./ps3dev-env.sh
. "$HERE/ps3dev-env.sh" || exit 1
say "PS3DEV=$PS3DEV"
say "ENET_SRC=$ENET_SRC  ($(grep -m1 ENET_VERSION_MAJOR "$ENET_SRC/include/enet/enet.h" | tr -d ' ') etc.)"
say "OUT=$OUT"
say ""

rm -rf "$OUT"
mkdir -p "$OUT"
cd "$OUT" || exit 1

INC="-I$ENET_SRC/include -I$COMPAT -I$PSL1GHT/ppu/include -I$PSL1GHT/ppu/include/simdmath"
CFLAGS="-O2 -std=gnu99 -mcpu=cell $INC -DHAS_SOCKLEN_T -DSOMAXCONN=128"

ok=0
fail=0
for src in "$ENET_SRC"/*.c; do
  base=$(basename "$src" .c)
  [ "$base" = "win32" ] && continue
  say "\$ ppu-gcc $CFLAGS -c $base.c"
  if ppu-gcc $CFLAGS -c "$src" -o "$base.o" >>"$LOG" 2>&1; then
    ok=$((ok + 1))
    say "  ok"
  else
    fail=$((fail + 1))
    say "  FAILED"
  fi
done

say ""
say "compiled: ok=$ok fail=$fail"
if [ "$fail" -ne 0 ]; then
  say "see $LOG"
  exit 1
fi

say ""
say "\$ ppu-ar rcs libenet.a *.o"
ppu-ar rcs libenet.a ./*.o >>"$LOG" 2>&1
say "  [rc=$?]"
say ""
say "--- archive contents ---"
ppu-ar t libenet.a | tee -a "$LOG"
say ""
say "--- symbols exported (sample) ---"
ppu-nm --defined-only libenet.a 2>/dev/null | grep -E " T " | head -12 | tee -a "$LOG"
say ""
say "--- size / sha256 ---"
ls -l libenet.a | tee -a "$LOG"
sha256sum libenet.a | tee -a "$LOG"
say ""
say "=== ENet cross-build done $(date -u) ==="
