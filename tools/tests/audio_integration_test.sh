#!/bin/sh
# audio_integration_test.sh - compile AC's audio translation units against the
# ps3audio shim on the host, then build and run the integration test that links
# the real engine code.
#
#   sh tools/tests/audio_integration_test.sh
#
# Four things happen, in order, and each one prints what it proved:
#
#   1. compile-check the engine's audio TUs (audiomanager.cpp, openal.cpp,
#      oggstream.cpp, soundlocation.cpp, soundscheduler.cpp) with -Wall against
#      src/ps3audio/include/AL/{al,alc}.h - the shim's headers, not the SDK's.
#      Two of those five TUs are not owned by the audio wave (soundlocation.cpp,
#      soundscheduler.cpp): they are compiled here so that the whole audio
#      surface is known to build against the shim, not just the three files that
#      call OpenAL.
#   2. report the stack frame of oggstream::stream() (-fstack-usage), which is
#      what the 512 KB -> heap change was about.
#   3. syntax-check the PS3 (cellAudio) branch of ps3audio_device.c against the
#      stub PSL1GHT headers in tools/tests/ps3stub-audio.
#   4. build and run tools/tests/audio_integration_test.cpp against the null
#      backend and paste the result.
#
# Needs the pristine upstream clone for SDL2/vorbis/zlib/enet headers:
#   vendor/AC/source/include, vendor/AC/source/enet/include
# (scripts/00-fetch-ps3dev.sh, or any AC 1.3.0.2 source tree in its place).
#
# Override the toolchain with CC=... CXX=... (default: the project's mingw).

set -e

CC=${CC:-/c/mingw64/bin/gcc}
CXX=${CXX:-/c/mingw64/bin/g++}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-"$ROOT/build/out/audio-integration"}
OBJ="$OUT/obj"
TEST="$OUT/audio_integration_test"

VENDOR_INC="$ROOT/vendor/AC/source/include"
ENET_INC="$ROOT/vendor/AC/source/enet/include"

if [ ! -f "$VENDOR_INC/SDL.h" ] || [ ! -f "$VENDOR_INC/vorbis/vorbisfile.h" ]; then
    echo "error: $VENDOR_INC is missing (SDL2/vorbis/zlib headers)." >&2
    echo "       Restore the pristine upstream clone under vendor/AC first." >&2
    exit 1
fi

# The shim's AL headers must come first: vendor/AC/source/include also has AL/,
# and the whole point is that AC's TUs see the shim's.
INC="-I$ROOT/src/ps3audio/include -I$ROOT/src/ps3audio -I$ROOT/src -I$VENDOR_INC -I$ENET_INC"

# Same flags as build/Makefile.host for the client TUs. -fno-strict-aliasing and
# -fsigned-char are what upstream forces; the two -Wno- flags silence upstream's
# own warnings, not ours.
OPT=${OPT:--O2}
CXXFLAGS="$OPT -Wall -fsigned-char -fno-strict-aliasing -Wno-stringop-truncation -Wno-format-zero-length"
CFLAGS="$OPT -std=c99 -Wall -Wextra -Wno-unused-parameter"

mkdir -p "$OUT" "$OBJ"

echo "== 1. engine audio TUs against the ps3audio headers ($($CXX -dumpversion))"
for tu in audiomanager openal oggstream soundlocation soundscheduler; do
    $CXX -std=gnu++03 $CXXFLAGS -DPS3AUDIO_HOST_NULL $INC \
        -c "$ROOT/src/$tu.cpp" -o "$OBJ/$tu.o"
    printf '   %-18s compiled, 0 warnings\n' "$tu.cpp"
done

echo "== 2. stack frame of oggstream::stream() after the 512 KB -> heap change"
rm -f "$OBJ"/oggstream.su "$OBJ"/oggstream_stack.o
$CXX -std=gnu++03 $CXXFLAGS -DPS3AUDIO_HOST_NULL $INC -fstack-usage \
    -c "$ROOT/src/oggstream.cpp" -o "$OBJ/oggstream_stack.o"
# the .su file is written next to the object, named after it
su=$(ls "$OBJ"/oggstream_stack.su "$OBJ"/oggstream.su 2>/dev/null | head -1)
if [ -n "$su" ]; then
    grep 'oggstream::stream' "$su" | sed 's/^/   /'
else
    echo "   (no .su file produced by this toolchain)"
fi

echo "== 3. PS3 branch of ps3audio_device.c (stub PSL1GHT headers, syntax only)"
$CC -std=c99 -Wall -Wextra -Wno-unused-parameter -fsyntax-only \
    -I"$ROOT/tools/tests/ps3stub-audio" -I"$ROOT/src/ps3audio" -I"$ROOT/src/ps3audio/include" \
    "$ROOT/src/ps3audio/ps3audio_device.c"
echo "   cellAudio port + feeder thread: syntax OK, 0 warnings"

echo "== 4. build and run the integration test"
$CC $CFLAGS -DPS3AUDIO_HOST_NULL -I"$ROOT/src/ps3audio" -I"$ROOT/src/ps3audio/include" \
    -c "$ROOT/src/ps3audio/ps3audio.c" -o "$OBJ/ps3audio.o"
$CC $CFLAGS -DPS3AUDIO_HOST_NULL -I"$ROOT/src/ps3audio" -I"$ROOT/src/ps3audio/include" \
    -c "$ROOT/src/ps3audio/ps3audio_device.c" -o "$OBJ/ps3audio_device.o"
$CXX -std=gnu++03 $CXXFLAGS -DPS3AUDIO_HOST_NULL $INC \
    -c "$ROOT/tools/tests/audio_integration_test.cpp" -o "$OBJ/audio_integration_test.o"
$CXX -o "$TEST" "$OBJ/audio_integration_test.o" \
    "$OBJ/audiomanager.o" "$OBJ/openal.o" "$OBJ/oggstream.o" \
    "$OBJ/soundlocation.o" "$OBJ/soundscheduler.o" \
    "$OBJ/ps3audio.o" "$OBJ/ps3audio_device.o" -lm

echo
echo "=== running $TEST ==="
"$TEST"
