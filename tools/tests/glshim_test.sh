#!/bin/sh
# glshim_test.sh -- build and run the ps3gl host ("null") test.
#
#   sh tools/tests/glshim_test.sh
#
# ps3gl is compiled as C with the host RSX/GCM mirrors (src/ps3gl/host), and the
# test itself is compiled as C++ on purpose: AC is C++ and includes these headers
# from src/*.cpp, so a C++-clean header set is part of the contract.
#
# Override the toolchain with CC=... CXX=... (default: the project's mingw).

set -e

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
CC=${CC:-/c/mingw64/bin/gcc}
CXX=${CXX:-/c/mingw64/bin/g++}
OUT="$ROOT/tools/tests/bin"
OBJ="$OUT/obj"

INC="-I$ROOT/src/ps3gl/host -I$ROOT/src/ps3gl/include -I$ROOT/src/ps3gl"
CFLAGS="-std=gnu99 -O1 -g -Wall -Wextra -Wno-unused-parameter -DPS3GL_HOST_NULL $INC"
CXXFLAGS="-x c++ -std=gnu++11 -O1 -g -Wall -Wextra -Wno-unused-parameter -DPS3GL_HOST_NULL $INC"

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
eval "\"$CXX\" -o \"$OUT/glshim_test\" $OBJ/glshim_test.o $OBJS -lm"
echo "   $OUT/glshim_test"

echo "== running"
echo
"$OUT/glshim_test"
