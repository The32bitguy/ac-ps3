#!/usr/bin/env bash
# list global symbols our Tremor/libogg objects define that portlibs' libvorbis/
# libogg/libvorbisfile also define (the ELF links both, so they must be renamed)
set -u
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
NM=/opt/ps3dev/ppu/bin/ppu-nm
O=$R/build/out/ps3client/obj
mine=$($NM --defined-only -g $O/tremor_*.o $O/oggbitwise.o $O/music_dec.o 2>/dev/null | awk 'NF>=3 && $2 ~ /^[TDBRVW]$/ {print $3}' | sort -u)
theirs=$($NM --defined-only -g /opt/ps3dev/portlibs/ppu/lib/libvorbis.a /opt/ps3dev/portlibs/ppu/lib/libogg.a /opt/ps3dev/portlibs/ppu/lib/libvorbisfile.a 2>/dev/null | awk 'NF>=3 && $2 ~ /^[TDBRVW]$/ {print $3}' | sort -u)
comm -12 <(echo "$mine") <(echo "$theirs")
