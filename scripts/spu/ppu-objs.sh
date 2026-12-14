#!/usr/bin/env bash
set -e
export PATH=/opt/ps3dev/ppu/bin:/opt/ps3dev/spu/bin:$PATH
cd <repo>
. scripts/ps3dev-env.sh
O=build/out/ps3client/obj
T="block codebook floor0 floor1 info mapping0 mdct registry res012 sharedbook synthesis window"
TGT=""
for s in $T; do TGT="$TGT $O/tremor_$s.o"; done
make -f build/Makefile.ps3client -j8 $TGT $O/oggbitwise.o $O/spu_music_elf.o $O/ps3audio_music_pump.o $O/ps3audio_music_ogg.o $O/ps3audio_ps3music_spu.o 2>&1 | grep -E "error|Error|ICE|internal compiler" | head -20
echo "== objs:"
ls -l $O/tremor_*.o $O/oggbitwise.o $O/spu_music_elf.o 2>&1 | tail -5
