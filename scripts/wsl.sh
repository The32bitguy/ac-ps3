#!/usr/bin/env bash
# scripts/wsl.sh -- run a command inside the `ps3dev` WSL2 distro from Git Bash.
#
#   scripts/wsl.sh -c 'command string'     run inline command
#   scripts/wsl.sh script.sh [args...]     run a script file (repo-relative or /mnt/... path)
#
# Why this wrapper: from Git Bash, wsl.exe needs MSYS_NO_PATHCONV=1 and the
# non-default distro name (`-d ps3dev`); the default `Ubuntu` distro on this
# machine has a broken VHD. All PS3 cross-builds go through this.
set -u
REPO_WIN="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO_MNT="/mnt/c${REPO_WIN#/c}"
export MSYS_NO_PATHCONV=1
if [ "${1:-}" = "-c" ]; then
  shift
  exec wsl -d ps3dev -- bash -c "$*"
elif [ $# -gt 0 ]; then
  f="$1"; shift
  case "$f" in /*) ;; *) f="$REPO_MNT/$f";; esac
  exec wsl -d ps3dev -- bash "$f" "$@"
else
  exec wsl -d ps3dev -- bash
fi
