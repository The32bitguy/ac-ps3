#!/usr/bin/env bash
# rpcs3-run.sh - boot a PS3 SELF/ELF/game folder in the user's own RPCS3.
#
# Thin wrapper: this only converts paths and forwards to scripts/rpcs3-run.ps1,
# which starts the user's rpcs3.exe from its own directory with its own config
# - exactly as a normal double-click launch would - then captures log/RPCS3.log
# and log/TTY.log and kills the emulator after a timeout.
#
# There is deliberately NO copied emulator tree, NO WMI/Task-Scheduler relaunch
# and NO rebuilt environment block here: that machinery was slow, fragile and is
# not needed (see docs/rpcs3-testing.md, W3-A section).
#
# Usage:
#   scripts/rpcs3-run.sh <file.self|file.elf|game-dir|/dev_hdd0/game/ID> [timeout_sec] [outdir]
#   scripts/rpcs3-run.sh -h
#
# Environment overrides:
#   RPCS3_EMU_DIR   RPCS3 install (default %USERPROFILE%\Downloads\rspc3)
#   RPCS3_GUI=1     do not pass --no-gui
#   RPCS3_DIRECT=1  skip the .lnk/explorer launch dodge (reproduces the
#                   vcruntime140.dll modal when the caller is an agent shell)
#
# Exit code: 0 = the run completed (read summary.txt it prints); non-zero = the
# wrapper itself failed.
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
  sed -n '2,25p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

case "${1:-}" in
  -h|--help|"") usage 0 ;;
esac

target="$1"; shift
timeout_sec="${1:-60}"; [ $# -ge 1 ] && shift
outdir="${1:-}"; [ $# -ge 1 ] && shift

# Git-Bash path ("/c/Users/...") -> Windows path for PowerShell.
winpath() {
  local p="$1"
  case "$p" in
    /dev_hdd0/*|/dev_hdd1/*) printf '%s' "$p"; return ;;   # emulator VFS path
  esac
  if [[ "$p" =~ ^/[a-zA-Z]/ ]]; then
    cygpath -w "$p"
  elif [[ "$p" != [A-Za-z]:* && "$p" != \\\\* ]]; then
    cygpath -w "$(cd "$(dirname "$p")" && pwd)/$(basename "$p")"
  else
    printf '%s' "$p"
  fi
}

ps1="$(cygpath -w "$here/rpcs3-run.ps1")"
tgt="$(winpath "$target")"

pwargs=(-NoProfile -ExecutionPolicy Bypass -File "$ps1" -Self "$tgt" -TimeoutSec "$timeout_sec")
[ -n "$outdir" ] && pwargs+=(-OutDir "$(winpath "$outdir")")
[ -n "${RPCS3_EMU_DIR:-}" ] && pwargs+=(-EmuDir "$(winpath "$RPCS3_EMU_DIR")")
[ "${RPCS3_GUI:-0}" = 1 ] && pwargs+=(-Gui)
[ "${RPCS3_DIRECT:-0}" = 1 ] && pwargs+=(-Direct)

echo "=== rpcs3-run.sh $(date -u '+%Y-%m-%dT%H:%M:%SZ') ==="
echo "  target : $tgt"
echo "  args   : ${pwargs[*]}"
powershell "${pwargs[@]}"
rc=$?
echo "=== rpcs3-run.sh done (powershell rc=$rc) ==="
exit $rc
