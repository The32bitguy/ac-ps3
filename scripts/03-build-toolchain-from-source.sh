#!/usr/bin/env bash
# scripts/03-build-toolchain-from-source.sh -- build PPU+SPU gcc, newlib,
# PSL1GHT and ps3libraries from source into $PS3DEV.
#
#   bash scripts/03-build-toolchain-from-source.sh [PREFIX]
#
# Defaults: PREFIX=/usr/local/ps3dev-from-source
#
# This is the slow path (~40-90 min on 12 threads): binutils twice, gcc twice
# (PPU 13.2.0 + newlib 1.20, SPU 9.5.0), gdb twice, then PSL1GHT and
# ps3libraries. It drives the upstream orchestrator (ps3dev/ps3dev:
# build-all.sh) with pinned refs so the result matches a ps3dev nightly.
#
# Two faster alternatives, both handled by the same orchestrator:
#   LOCAL_TOOLCHAIN_BUILD unset -> download the prebuilt *toolchain* from
#                                  ps3dev/ps3toolchain releases, then build
#                                  PSL1GHT + ps3libraries locally
#   use scripts/02-install-prebuilt-ps3dev.sh -> whole SDK as one tarball (~2 min)
#
# NOT run in this project's toolchain-proof session; see docs/build-ps3.md
# section 2.2 for why (the machine already carried the identical source build,
# and the prebuilt path was verified instead).
#
# Logs: build-ps3-logs/12-toolchain-from-source.txt
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
LOGDIR=${BUILD_PS3_LOGDIR:-$ROOT/build-ps3-logs}
mkdir -p "$LOGDIR"
LOG=$LOGDIR/12-toolchain-from-source.txt
: > "$LOG"

PREFIX=${1:-/usr/local/ps3dev-from-source}
SRC=${PS3DEV_SRC:-/usr/local/src/ps3dev-src}
META=$SRC/ps3dev

say() { printf '%s\n' "$*" | tee -a "$LOG"; }

say "=== PS3 toolchain from source $(date -u) ==="
say "PREFIX=$PREFIX"
say "SRC=$SRC"
say ""

# ---------------------------------------------------------------- prerequisites
if command -v apt-get >/dev/null 2>&1 && [ "$(id -u)" = 0 ]; then
  say "--- apt-get install build prerequisites (running as root) ---"
  apt-get update -qq >>"$LOG" 2>&1
  DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    build-essential git curl wget ca-certificates make autoconf automake bison \
    flex patch pkg-config libtool libtool-bin texinfo libncurses-dev \
    zlib1g-dev libelf-dev libssl-dev libgmp-dev libmpfr-dev libmpc-dev \
    python3 python-is-python3 bzip2 xz-utils >>"$LOG" 2>&1
  say "  [rc=$?]"
elif command -v apt-get >/dev/null 2>&1; then
  say "--- not root: install prerequisites yourself (see docs/build-ps3.md 1.1) ---"
fi
say ""

# ---------------------------------------------------------------- sources
if [ ! -d "$META/.git" ]; then
  say "--- cloning ps3dev meta repo into $META ---"
  mkdir -p "$SRC"
  GIT_TERMINAL_PROMPT=0 git clone -q https://github.com/ps3dev/ps3dev.git "$META" >>"$LOG" 2>&1
  [ -d "$META/.git" ] || { say "clone failed, see $LOG"; exit 1; }
fi
say "meta repo HEAD: $(cd "$META" && git rev-parse HEAD)  ($(cd "$META" && git log -1 --format=%cs))"
say ""

# ---------------------------------------------------------------- build
mkdir -p "$PREFIX"
say "--- running build-all.sh (this takes 40-90 min) ---"
say "  LOCAL_TOOLCHAIN_BUILD=${LOCAL_TOOLCHAIN_BUILD:-<unset>}"
(
  cd "$META" || exit 1
  export PS3DEV=$PREFIX
  export PSL1GHT=$PREFIX
  export PATH=$PS3DEV/bin:$PS3DEV/ppu/bin:$PS3DEV/spu/bin:$PATH
  export PS3DEV_BUILD_DIR=${PS3DEV_BUILD_DIR:-$META/build}
  export LOCAL_TOOLCHAIN_BUILD=${LOCAL_TOOLCHAIN_BUILD:-1}
  export PS3TOOLCHAIN_REF=${PS3TOOLCHAIN_REF:-de85d7d5d11dc0a99d823ece3d440eea46c34d0f}
  export PSL1GHT_REF=${PSL1GHT_REF:-dd4e8c9be744e3273d665c393fa6d97a87402e2e}
  export PS3LIBRARIES_REF=${PS3LIBRARIES_REF:-f671e1158e5db2520c172bd600d55d9fce3d15d0}
  ./build-all.sh
) >>"$LOG" 2>&1
rc=$?
say "  [build-all.sh rc=$rc]"
say ""

say "--- result ---"
if [ -x "$PREFIX/ppu/bin/ppu-gcc" ]; then
  PS3DEV=$PREFIX PSL1GHT=$PREFIX PATH="$PREFIX/bin:$PREFIX/ppu/bin:$PREFIX/spu/bin:$PATH" \
    ppu-gcc --version 2>&1 | head -1 | tee -a "$LOG"
  say "  OK: $PREFIX/ppu/bin/ppu-gcc"
  say "  next: PS3DEV=$PREFIX bash scripts/10-build-hello.sh"
else
  say "  FAILED: no ppu-gcc under $PREFIX -- see $LOG"
fi
say ""
say "=== done $(date -u) ==="
exit $rc
