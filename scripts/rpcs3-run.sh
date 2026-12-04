#!/usr/bin/env bash
# rpcs3-run.sh - boot a PS3 homebrew SELF/ELF under RPCS3 on this machine.
#
# Git Bash mangles argv / path-converts arguments when it exec()s a native
# Windows exe, so all of the real work happens inside a PowerShell script
# (scripts/rpcs3-run.ps1): clean emulator copy + scrubbed environment block +
# timeout + log capture.
#
# The one machine-specific trap: a process launched from this shell's process
# tree pulls dbghelp.dll/VCRUNTIME140.dll out of the Electron runtime directory
# (le-chat-desktop ... vibe-app-server/_internal) and RPCS3 then aborts with
# a MODAL dialog "Found incorrectly installed module: 'vcruntime140.dll'".
# Scrubbing PATH
# does NOT help - the pollution travels with process ancestry - so the ps1
# re-launches itself through WMI (-Launcher wmi, default) or Task Scheduler
# (-Launcher schtasks) and the emulator is started from there.
# Details + evidence: docs/rpcs3-testing.md.
#
# Usage:
#   scripts/rpcs3-run.sh <file.self|file.elf|game-dir> [timeout_sec] [outdir]
#   scripts/rpcs3-run.sh -h
#
# Environment overrides:
#   RPCS3_EMU_SRC   source RPCS3 install (default: %USERPROFILE%\Downloads\rspc3)
#   RPCS3_WORKDIR   clean emulator tree     (default: C:\rpcs3clean)
#   RPCS3_LAUNCHER  wmi (default, headless-capable) | schtasks (interactive
#                   desktop, needed for GUI/screenshots) | direct (diagnosis)
#   RPCS3_GUI=1     keep the RPCS3 window (no --no-gui)
#   RPCS3_SHOT=1    with RPCS3_GUI=1: also grab screenshot.png
#   RPCS3_REBUILD=1 rebuild the clean emulator tree
#   RPCS3_FRESH_CONFIG=1  wipe config/ before the run
#   RPCS3_NO_FIRMWARE=1   do not copy dev_flash (firmware-less experiment)
#
# Exit code: 0 = the PowerShell run completed (read the summary it prints);
#            non-zero = the harness itself failed.
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

usage() {
  sed -n '2,30p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

case "${1:-}" in
  -h|--help|"") usage 0 ;;
esac

target="$1"
[[ $# -ge 1 ]] && shift
timeout_sec="${1:-60}"
[[ $# -ge 1 ]] && shift
outdir="${1:-}"
[[ $# -ge 1 ]] && shift

# Normalise a Git-Bash path ("/c/Users/...") into a Windows path for PowerShell.
winpath() {
  local p="$1"
  if [[ "$p" =~ ^/[a-zA-Z]/ ]]; then
    p="$(cygpath -w "$p")"
  elif [[ "$p" != [A-Za-z]:* && "$p" != \\\\* ]]; then
    p="$(cygpath -w "$(cd "$(dirname "$p")" && pwd)/$(basename "$p")")"
  fi
  printf '%s' "$p"
}

ps1="$(cygpath -w "$here/rpcs3-run.ps1")"
tgt="$(winpath "$target")"
out=""
[[ -n "$outdir" ]] && out="$(winpath "$outdir")"

pwargs=(-NoProfile -ExecutionPolicy Bypass -File "$ps1" -Self "$tgt" -TimeoutSec "$timeout_sec")
[[ -n "${RPCS3_LAUNCHER:-}" ]] && pwargs+=(-Launcher "$RPCS3_LAUNCHER")
[[ -n "$out" ]] && pwargs+=(-OutDir "$out")
[[ -n "${RPCS3_EMU_SRC:-}" ]] && pwargs+=(-EmuSrc "$(winpath "$RPCS3_EMU_SRC")")
[[ -n "${RPCS3_WORKDIR:-}" ]] && pwargs+=(-WorkDir "$(winpath "$RPCS3_WORKDIR")")
[[ "${RPCS3_GUI:-0}" = 1 ]] && pwargs+=(-Gui)
[[ "${RPCS3_SHOT:-0}" = 1 ]] && pwargs+=(-Screenshot)
[[ "${RPCS3_REBUILD:-0}" = 1 ]] && pwargs+=(-Rebuild)
[[ "${RPCS3_FRESH_CONFIG:-0}" = 1 ]] && pwargs+=(-FreshConfig)
[[ "${RPCS3_NO_FIRMWARE:-0}" = 1 ]] && pwargs+=(-NoFirmware)

# Keep the caller's cwd (PowerShell resolves relative -Self/-OutDir against it).
echo "=== rpcs3-run.sh $(date -u '+%Y-%m-%dT%H:%M:%SZ') ==="
echo "  target : $tgt"
echo "  ps1    : $ps1"
echo "  args   : ${pwargs[*]}"
echo
powershell "${pwargs[@]}"
rc=$?
echo
echo "=== rpcs3-run.sh done (powershell rc=$rc) ==="
exit $rc
