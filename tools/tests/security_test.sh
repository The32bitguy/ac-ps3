#!/bin/sh
# Build and run the AC-PS3 untrusted-input hardening test on the host, then (when a Linux g++ is
# reachable through WSL) re-run it under AddressSanitizer + UndefinedBehaviorSanitizer.
#
#   usage: tools/tests/security_test.sh [path-to-g++]
#
# Covers the wave-4 fixes listed in docs/security-hardening.md: .wpt record counts and link indexes,
# the map-geometry case-255 run-length block, the master-server "addgban" line, and the traversal
# filter for server-supplied map/demo names. This host's MinGW g++ has no ASan/UBSan runtime
# (-lasan/-lubsan do not exist), which is why the sanitizer pass runs the same source through the
# `ps3dev` WSL distro used by the PS3 builds.
set -e

CXX=${1:-/c/mingw64/bin/g++}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT="$HERE/../.."
WSL_DISTRO=${WSL_DISTRO:-ps3dev}

INCLUDES="-I $ROOT/src -I $ROOT/vendor/AC/source/include -I $ROOT/vendor/AC/source/enet/include"
# -static keeps the test runnable without adding the mingw bin directory to PATH
FLAGS="-DSTANDALONE -std=gnu++03 -O1 -w -static"

cd "$HERE"
mkdir -p bin

echo "== compiling with $CXX"
$CXX $FLAGS $INCLUDES security_test.cpp -o bin/security_test.exe

echo "== running"
rc=0
./bin/security_test.exe || rc=$?

# ---------------------------------------------------------------------------------------------
# wiring: the test above exercises the guards themselves (they are inline in src/tools.h), so it
# cannot notice a call site that stopped using its guard. These greps do: each fixed parser must
# still route the untrusted value through the guard, and the old unsafe idioms must be gone.
# ---------------------------------------------------------------------------------------------
echo
echo "== call-site wiring"
wire=0
need() { # file pattern description
    if grep -q -- "$2" "$ROOT/$1"; then
        echo "  ok      $1 uses $3"
    else
        echo "  MISSING $1 does not use $3"
        wire=1
    fi
}
gone() { # file pattern description
    if grep -q -- "$2" "$ROOT/$1"; then
        echo "  UNSAFE  $1 still contains $3"
        wire=1
    else
        echo "  ok      $1 no longer has $3"
    fi
}
need src/bot/bot_waypoint.cpp "recordcountfits(header.iWPCount, 1024)" "the .wpt record-count bound"
need src/bot/bot_waypoint.cpp "recordcountfits(path_index, m_iWaypointCount - 1)" "the .wpt link-index bound"
need src/bot/bot_waypoint.cpp "safeplainfilename(m_szMapName" "the .wpt/.exp map-name sanitizer"
need src/serverfiles.h "rlerunextend(" "the bounded case-255 run-length copy"
need src/worldio.cpp "rlerunextend(" "the bounded case-255 run-length copy (client)"
need src/worldio.cpp "trustedmapcfg" "the cl_safemapcfg map-config gate"
need src/server.cpp "firsttoken(args, val, sizeof(val))" "the bounded addgban parse"
need src/server.cpp "safeplainfilename(sg->smapname" "the demo-name traversal check"
gone src/server.cpp 'sscanf(cmd, "addgban %s"' 'the unbounded sscanf("%s")'
gone src/serverfiles.h "loopi(n) memcpy(ss++, tt" 'the unbounded run-length copy'
[ "$wire" -eq 0 ] || rc=1

echo
echo "== sanitizer pass (ASan + UBSan) in WSL distro '$WSL_DISTRO'"
asan_rc=0
if command -v wsl.exe >/dev/null 2>&1 && MSYS_NO_PATHCONV=1 wsl.exe -d "$WSL_DISTRO" -- true >/dev/null 2>&1; then
    WSL_ROOT="/mnt/c${ROOT#/c}"
    MSYS_NO_PATHCONV=1 wsl.exe -d "$WSL_DISTRO" -- bash -c \
        "cd '$WSL_ROOT/tools/tests' && mkdir -p bin && \
         g++ -DSTANDALONE -std=gnu++03 -g -O1 -w -fsanitize=address,undefined \
             -fno-sanitize-recover=all -fno-omit-frame-pointer \
             -I '$WSL_ROOT/src' -I '$WSL_ROOT/vendor/AC/source/include' \
             -I '$WSL_ROOT/vendor/AC/source/enet/include' \
             security_test.cpp -o bin/security_test_asan && \
         ASAN_OPTIONS=detect_leaks=1 ./bin/security_test_asan" || asan_rc=$?
    if [ "$asan_rc" -eq 0 ]; then
        echo "== sanitizer pass: clean (no ASan/UBSan report)"
    fi
else
    echo "(skipped: WSL distro '$WSL_DISTRO' is not available on this machine)"
fi

echo
if [ "$rc" -eq 0 ] && [ "$asan_rc" -eq 0 ]; then
    echo "security_test: OK"
else
    echo "security_test: FAILED (host rc=$rc, sanitizer rc=$asan_rc)"
fi
[ "$rc" -eq 0 ] && [ "$asan_rc" -eq 0 ]
