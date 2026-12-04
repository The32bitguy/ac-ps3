#!/bin/bash
#
# build/ps3compat/shaders-build-check.sh -- recompile every checked-in shader
# from its .vcg/.fcg source into a scratch directory and diff the result against
# the blobs in src/ps3gl/shaders/.
#
#   scripts/wsl.sh build/ps3compat/shaders-build-check.sh
#
# Why it exists: it is the evidence for "the fragment programs in this tree are
# reproducible with the documented toolchain" (docs/renderer-integration.md
# §6.1). The seven q3_fp_* blobs must come out byte-identical; the vertex
# program is expected to differ, because it is *not* rebuilt by
# compile_shaders.sh (the shipped .vpo is the hardware-validated blob).
#
# Needs: cgcomp (ps3dev) + cgc + libCg (apt: nvidia-cg-toolkit).

set -u

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SH="$REPO/src/ps3gl/shaders"
WORK="${TMPDIR:-/tmp}/acps3-shadercheck"

CGCOMP="${PS3DEV:-/opt/ps3dev}/bin/cgcomp"
[ -x "$CGCOMP" ] || CGCOMP="$(command -v cgcomp || true)"
CGC="$(command -v cgc || true)"
if [ -z "$CGC" ]; then
    echo "cgc not found: install nvidia-cg-toolkit (see docs/renderer-integration.md 6.1)" >&2
    exit 1
fi
if [ -z "$CGCOMP" ] || [ ! -x "$CGCOMP" ]; then
    echo "cgcomp not found: set PS3DEV or install ps3dev" >&2
    exit 1
fi
if [ -z "${LD_LIBRARY_PATH:-}" ] && [ -e /usr/lib/x86_64-linux-gnu/libCg.so ]; then
    export LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu
fi

rm -rf "$WORK"; mkdir -p "$WORK"

fail=0

echo "== fragment programs (must be byte-identical)"
for fp in q3_fp_coloronly q3_fp_modulate q3_fp_replace q3_fp_decal q3_fp_add \
          q3_fp_blend q3_fp_modulate2 ac_fp_overbright ac_fp_mod_alpha4 \
          ac_fp_interp_const ac_fp_interp_refl ac_fp_interp_const_t0 \
          ac_fp_interp_refl_t0; do
    if ! "$CGC" -profile fp40 -o "$WORK/$fp.asm" "$SH/$fp.fcg" >/dev/null 2>&1; then
        echo "   cgc FAILED  $fp"; fail=1; continue
    fi
    if ! "$CGCOMP" -a -f "$WORK/$fp.asm" "$WORK/$fp.fpo" >/dev/null 2>&1; then
        echo "   cgcomp FAILED $fp"; fail=1; continue
    fi
    if cmp -s "$WORK/$fp.fpo" "$SH/$fp.fpo"; then
        echo "   identical   $fp.fpo"
    else
        echo "   DIFFERS     $fp.fpo"
        fail=1
    fi
done

echo "== vertex program (informational: the shipped .vpo is NOT rebuilt)"
"$CGC" -profile vp40 -o "$WORK/q3_vp.asm" "$SH/q3_vp.vcg" >/dev/null 2>&1 &&
    "$CGCOMP" -a -v "$WORK/q3_vp.asm" "$WORK/q3_vp.vpo" >/dev/null 2>&1
if cmp -s "$WORK/q3_vp.vpo" "$SH/q3_vp.vpo"; then
    echo "   identical   q3_vp.vpo"
else
    echo "   differs     q3_vp.vpo (expected with Cg 3.1.0013 on Linux; blob kept)"
fi

if [ "$fail" -ne 0 ]; then
    echo "FAILED: a fragment program did not reproduce" >&2
    exit 1
fi
echo "OK: all fragment programs reproduce byte-identically"
