#!/usr/bin/env bash
# scripts/00-fetch-ps3dev.sh -- clone the ps3dev sources at pinned commits.
#
#   bash scripts/00-fetch-ps3dev.sh [SRC_DIR]
#
# SRC_DIR defaults to $PS3DEV_SRC, then /usr/local/src/ps3dev-src (WSL/CI) or
# $HOME/src/ps3dev-src. Records every checked-out commit hash to
# build-ps3-logs/10-repos.txt (and to $SRC_DIR/COMMITS.txt).
#
# Pinning: the `ps3dev` meta repo pins ps3toolchain / psl1ght / ps3libraries as
# submodules; the hashes below are the ones verified for this project (see
# docs/build-ps3.md section 10).
#
# ps3dev/ps3keys is NOT cloned: the repository does not exist publicly any more
# (GitHub returns 404 / asks for credentials). The signing tools ship inside
# PSL1GHT's tools/ directory instead (fself, geohot's make_self,
# make_self_npdrm, package_finalize) and are installed into $PS3DEV/bin by
# PSL1GHT's `make install`. The script records that fact rather than failing.
set -uo pipefail

SRC_DIR=${1:-${PS3DEV_SRC:-/usr/local/src/ps3dev-src}}
LOGDIR=${BUILD_PS3_LOGDIR:-$(cd "$(dirname "$0")/.." && pwd)/build-ps3-logs}
mkdir -p "$SRC_DIR" "$LOGDIR"
LOG="$LOGDIR/10-repos.txt"
: > "$LOG"

echo "=== ps3dev source checkout $(date -u) ===" | tee -a "$LOG"
echo "SRC_DIR=$SRC_DIR" | tee -a "$LOG"

# Fallback pins (verified working on Ubuntu 24.04 with a gcc 13 host).
PIN_PS3TOOLCHAIN=${PIN_PS3TOOLCHAIN:-de85d7d5d11dc0a99d823ece3d440eea46c34d0f}
PIN_PSL1GHT=${PIN_PSL1GHT:-dd4e8c9be744e3273d665c393fa6d97a87402e2e}
PIN_PS3LIBRARIES=${PIN_PS3LIBRARIES:-f671e1158e5db2520c172bd600d55d9fce3d15d0}

clone_repo() { # url dir pin
  local url=$1 dir=$2 pin=$3
  if [ -d "$SRC_DIR/$dir/.git" ]; then
    echo "  [keep] $dir (already cloned)" | tee -a "$LOG"
  else
    echo "  [clone] $url -> $dir" | tee -a "$LOG"
    GIT_TERMINAL_PROMPT=0 git clone -q "$url" "$SRC_DIR/$dir" 2>&1 | tee -a "$LOG"
    if [ ! -d "$SRC_DIR/$dir/.git" ]; then
      echo "  [skip] $dir could not be cloned (see message above)" | tee -a "$LOG"
      return 0
    fi
  fi
  (
    cd "$SRC_DIR/$dir" || exit 0
    if [ -n "$pin" ] && git rev-parse --verify -q "$pin" >/dev/null 2>&1; then
      git checkout -q "$pin"
    elif [ -n "$pin" ]; then
      git fetch -q origin 2>/dev/null
      git checkout -q "$pin" 2>/dev/null || echo "  [warn] pin $pin not found in $dir, keeping default branch" | tee -a "$LOG"
    fi
    printf '%-18s %s  %s  %s\n' "$dir" "$(git rev-parse HEAD)" \
      "$(git log -1 --format=%cs)" "$(git rev-parse --abbrev-ref HEAD)" | tee -a "$LOG"
  )
}

clone_repo https://github.com/ps3dev/ps3dev.git           ps3dev           ""
clone_repo https://github.com/ps3dev/ps3toolchain.git     ps3toolchain     "$PIN_PS3TOOLCHAIN"
clone_repo https://github.com/ps3dev/psl1ght.git          psl1ght          "$PIN_PSL1GHT"
clone_repo https://github.com/ps3dev/ps3libraries.git     ps3libraries     "$PIN_PS3LIBRARIES"
clone_repo https://github.com/ps3dev/ps3dev.github.io.git ps3dev.github.io ""

echo | tee -a "$LOG"
echo "--- ps3dev meta repo build.txt (authoritative pin list of a release) ---" | tee -a "$LOG"
cat "$SRC_DIR/ps3dev/build.txt" 2>/dev/null | sed 's/^/  /' | tee -a "$LOG" || true
echo | tee -a "$LOG"
echo "--- ps3dev/ps3keys: intentionally not cloned ---" | tee -a "$LOG"
echo "  https://github.com/ps3dev/ps3keys -> 404 (not public)." | tee -a "$LOG"
echo "  Signing tools come from psl1ght/tools (fself, geohot/make_self*, package_finalize)." | tee -a "$LOG"
if [ -d "$SRC_DIR/psl1ght/tools" ]; then
  ls -1 "$SRC_DIR/psl1ght/tools" | sed 's/^/  psl1ght\/tools\//' | tee -a "$LOG"
fi

echo | tee -a "$LOG"
{
  echo "# ps3dev pins used by AC-PS3 (generated $(date -u))"
  for d in ps3dev ps3toolchain psl1ght ps3libraries ps3dev.github.io; do
    [ -d "$SRC_DIR/$d/.git" ] && ( cd "$SRC_DIR/$d" && echo "$d $(git rev-parse HEAD)" )
  done
} > "$SRC_DIR/COMMITS.txt"
echo "--- $SRC_DIR/COMMITS.txt ---" | tee -a "$LOG"
cat "$SRC_DIR/COMMITS.txt" | tee -a "$LOG"
