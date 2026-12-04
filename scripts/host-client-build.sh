#!/usr/bin/env bash
# scripts/host-client-build.sh -- build the *full* AssaultCube client for the
# host (WSL2/x86-64 Linux) so renderer and gameplay bugs can be bisected without
# a console.  This is the build half of the W3-C regression harness; see
# docs/host-client.md.
#
#   scripts/host-client-build.sh              # apt deps (first run) + make -j
#   scripts/host-client-build.sh --no-deps    # skip apt, just rebuild
#   scripts/host-client-build.sh -j4          # limit parallelism
#
# Works from Git Bash on Windows (it re-enters the `ps3dev` WSL distro through
# scripts/wsl.sh) *and* directly inside WSL.  Output:
#   build/out/hostclient/ac_client    (the client; a dedicated server can be run
#                                      from the same binary with -d)
#   build/out/hostclient/libenet.a    (bundled ENet, host gcc)
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# --- are we inside the WSL distro?  /proc/version says so on WSL2. -----------
if ! grep -qi microsoft /proc/version 2>/dev/null; then
    if [ ! -x "$REPO/scripts/wsl.sh" ]; then
        echo "host-client-build.sh: not in WSL and scripts/wsl.sh is missing" >&2
        exit 1
    fi
    exec bash "$REPO/scripts/wsl.sh" scripts/host-client-build.sh "$@"
fi

cd "$REPO" || exit 1

# libx11-dev: the client links -lX11 (main.cpp drives the pointer through Xlib)
# and scripts/host-client-run.sh builds its X11 window-grab helper with it.
# fluxbox: scripts/host-client-run.sh needs a window manager inside Xvfb --
# without one the client never renders (see docs/host-client.md).
# python3-pil: decodes the screenshot for the smoke test's colour analysis.
DEPS="libsdl2-dev libsdl2-image-dev libopenal-dev libvorbis-dev libogg-dev \
libx11-dev libgl-dev mesa-common-dev zlib1g-dev libgl1-mesa-dri libglx-mesa0 \
xvfb x11-utils fluxbox python3-pil file"

NODEP=0
JOBS="$(nproc 2>/dev/null || echo 4)"
while [ $# -gt 0 ]; do
    case "$1" in
        --no-deps) NODEP=1 ;;
        -j*)       JOBS="${1#-j}" ;;
        -h|--help) sed -n '2,20p' "${BASH_SOURCE[0]}"; exit 0 ;;
        *) echo "host-client-build.sh: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done

SUDO=""
if [ "$(id -u)" -ne 0 ]; then SUDO="sudo"; fi

if [ "$NODEP" = 0 ]; then
    echo "== host deps (apt) =================================================="
    # -q -q keeps the CI log readable; the first run is ~1 min on a cold image.
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get update -q -q || exit 1
    $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y -q -q $DEPS || exit 1
fi

echo "== host client build ================================================"
g++ --version | head -1
make -f build/Makefile.hostclient -j"$JOBS" || exit 1
echo
ls -l build/out/hostclient/ac_client
