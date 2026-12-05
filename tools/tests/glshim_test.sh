#!/bin/sh
# glshim_test.sh -- build and run the ps3gl host ("null") test.
#
#   sh tools/tests/glshim_test.sh
#
# NOTE: this file is checked in with LF endings. If a Windows checkout
# restored CRLF, strip it before running under WSL, whose sh rejects it:
#   dos2unix tools/tests/glshim_test.sh
#
# ps3gl is compiled as C with the host RSX/GCM mirrors (src/ps3gl/host), and the
# test itself is compiled as C++ on purpose: AC is C++ and includes these headers
# from src/*.cpp, so a C++-clean header set is part of the contract.
#
# Override the toolchain with CC=... CXX=... (default: the project's mingw).
#
# ASAN=1 adds -fsanitize=address. The mingw toolchain has no libasan, so run that
# pass under WSL's gcc (the test and the shim need nothing but a C/C++ compiler):
#
#   scripts/wsl.sh -c 'ASAN=1 CC=gcc CXX=g++ sh tools/tests/glshim_test.sh'
#
# KNOWN BLOCKER, not in this test: the host RSX mirror's allocator writes its
# bookkeeping word at `aligned - sizeof(void *)`, which is before the block when
# the malloc happens to be within 8 bytes of the requested alignment, so ASan
# reports a heap-buffer-overflow inside src/ps3gl/host/rsx/rsx.h:196 during
# ps3gl_init() before any ps3gl code runs. Fix is one line there (allocate
# size + align + sizeof(void *)). Until then the gl shim's memory evidence comes
# from the arithmetic and sentinel checks in this test (section 13c), which do not
# depend on the allocator - see docs/renderer-architecture.md, wave-4 section.

set -e

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CC=${CC:-/c/mingw64/bin/gcc}
CXX=${CXX:-/c/mingw64/bin/g++}
OUT="$ROOT/tools/tests/bin"
# mingw's g++ appends ".exe" to a suffix-less output name, so the binary this
# script must run is $BIN: on Windows "$OUT/glshim_test" would still be an old
# Linux (WSL/ASan) binary, and bash fails on it with
#   cannot execute binary file: Exec format error
BIN="$OUT/glshim_test"
case "$(uname -s 2>/dev/null)" in
    MINGW*|MSYS*|CYGWIN*) BIN="$BIN.exe" ;;
esac
OBJ="$OUT/obj"

INC="-I$ROOT/src/ps3gl/host -I$ROOT/src/ps3gl/include -I$ROOT/src/ps3gl"
CFLAGS="-std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-parameter -DPS3GL_HOST_NULL $INC"
CXXFLAGS="-x c++ -std=gnu++11 -O1 -g -Wall -Wextra -Wno-unused-parameter -DPS3GL_HOST_NULL $INC"
LDFLAGS=""

if [ "${ASAN:-0}" = "1" ]; then
    CFLAGS="$CFLAGS -fsanitize=address -fno-omit-frame-pointer"
    CXXFLAGS="$CXXFLAGS -fsanitize=address -fno-omit-frame-pointer"
    LDFLAGS="-fsanitize=address"
    echo "== AddressSanitizer pass"
fi

mkdir -p "$OUT" "$OBJ"

echo "== compiling ps3gl (C, null build)"
OBJS=""
for src in "$ROOT"/src/ps3gl/*.c; do
    base=$(basename "$src" .c)
    out="$OBJ/$base.o"
    "$CC" $CFLAGS -c "$src" -o "$out"
    printf '   %-24s ok\n' "$base.c"
    OBJS="$OBJS \"$out\""
done

echo "== compiling the test (C++)"
"$CXX" $CXXFLAGS -c "$ROOT/tools/tests/glshim_test.c" -o "$OBJ/glshim_test.o"
echo "   glshim_test.c          ok"

if command -v python3 >/dev/null 2>&1; then
echo "== header/definition completeness"
# Every gl* prototype in the drop-in header must have a definition, or AC's link
# fails later with no clue why. Cheap static check, no toolchain needed.
python3 - "$ROOT" <<'PY'
import glob, os, re, sys
root = sys.argv[1]
proto = open(os.path.join(root, "src/ps3gl/include/GL/gl.h")).read()
pat = r'^(?:void|GLuint|GLboolean|GLenum|const GLubyte \*)\s+(gl[A-Za-z0-9_]+)\s*\('
protos = set(re.findall(pat, proto, re.M))
defs = set()
for f in glob.glob(os.path.join(root, "src/ps3gl/*.c")):
    defs |= set(re.findall(pat, open(f).read(), re.M))
missing = sorted(protos - defs)
if missing:
    print("   MISSING DEFINITIONS: " + ", ".join(missing))
    sys.exit(1)
print("   %d declared GL entry points, all defined" % len(protos))
PY
else
    echo "== header/definition completeness: skipped (no python3)"
fi

echo "== linking"
eval "\"$CXX\" -o \"$BIN\" $OBJ/glshim_test.o $OBJS $LDFLAGS -lm"
echo "   $BIN"

echo "== running"
echo
"$BIN"
