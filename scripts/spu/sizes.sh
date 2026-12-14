#!/usr/bin/env bash
export PATH=/opt/ps3dev/spu/bin:$PATH
cd <repo>
spu-size -t build/out/ps3client/spu/obj/*.o | sort -n | tail -18
echo "== biggest symbols"
spu-nm --size-sort --print-size build/out/ps3client/spu/spu_music.elf | tail -14
