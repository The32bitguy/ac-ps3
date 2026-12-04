#!/usr/bin/env bash
# tools/tests/render_smoke.sh -- host renderer smoke test (W3-C).
#
#   tools/tests/render_smoke.sh                 # build + run + assert
#   tools/tests/render_smoke.sh --no-build      # reuse an existing binary
#   tools/tests/render_smoke.sh -m ac_mineshaft # different map
#   tools/tests/render_smoke.sh -c 400          # require >= 400 distinct colours
#
# What it proves: the *current* src/ tree compiles for a normal host, starts,
# loads one of the official maps out of vendor/AC/packages, and renders it --
# i.e. the GL path the PS3 port touches still works on a reference GL
# implementation, so a renderer regression can be attributed to the port and not
# to the engine.
#
# Assertions (all must pass):
#   1. the client exits (or is stopped) without a fatal()/abort
#   2. the screenshot PNG exists and is > 20000 bytes (a black 640x480 PNG is
#      ~1 KB, so this alone rules out "handed in an empty file")
#   3. the PNG has the 8-byte PNG signature (not truncated / not a BMP rename)
#   4. the image has >= N distinct colours (default 256) and no single colour
#      covers more than 90% of it: a real map frame, not a black screen, not a
#      single-colour clear
#   5. the client log shows the map was actually read
#
# Runs inside the `ps3dev` WSL distro; from Git Bash it re-execs itself through
# scripts/wsl.sh.  See docs/host-client.md.
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

if ! grep -qi microsoft /proc/version 2>/dev/null; then
    if [ ! -x "$REPO/scripts/wsl.sh" ]; then
        echo "render_smoke.sh: not in WSL and scripts/wsl.sh is missing" >&2
        exit 1
    fi
    exec bash "$REPO/scripts/wsl.sh" tools/tests/render_smoke.sh "$@"
fi

cd "$REPO" || exit 1

MAP="ac_desert"
MINCOLORS=256
NOBUILD=0
while [ $# -gt 0 ]; do
    case "$1" in
        -m) MAP="$2"; shift ;;
        -c) MINCOLORS="$2"; shift ;;
        --no-build) NOBUILD=1 ;;
        -h|--help) sed -n '2,30p' "${BASH_SOURCE[0]}"; exit 0 ;;
        *) echo "render_smoke.sh: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done

SHOT="ac_client_smoke"
LOGS="$REPO/build-ps3-logs/host-client"
PNG="$LOGS/$SHOT.png"
FAIL=0
ok()   { echo "  PASS  $*"; }
bad()  { echo "  FAIL  $*"; FAIL=1; }

echo "== 1/5 build ======================================================="
if [ "$NOBUILD" = 1 ]; then
    echo "  skipped (--no-build)"
else
    bash scripts/host-client-build.sh --no-deps || { echo "BUILD FAILED"; exit 1; }
fi

echo "== 2/5 run (headless, Xvfb + Mesa software rasteriser) =============="
rm -f "$PNG"
bash scripts/host-client-run.sh -m "$MAP" -n "$SHOT"
RUN_RC=$?
echo "  host-client-run.sh exit: $RUN_RC"

echo "== 3/5 artefact ===================================================="
if [ ! -f "$PNG" ]; then
    bad "no screenshot at $PNG"
else
    SIZE=$(stat -c %s "$PNG")
    if [ "$SIZE" -gt 20000 ]; then ok "PNG exists, $SIZE bytes (> 20000)"; else bad "PNG is only $SIZE bytes"; fi
    # 89 50 4e 47 0d 0a 1a 0a
    SIG=$(od -An -tx1 -N8 "$PNG" | tr -d ' \n')
    if [ "$SIG" = "89504e470d0a1a0a" ]; then ok "PNG signature ok"; else bad "PNG signature is $SIG"; fi
fi

echo "== 4/5 image content ==============================================="
if [ -f "$PNG" ]; then
    if command -v python3 >/dev/null 2>&1 && python3 -c 'import PIL' 2>/dev/null; then
        python3 - "$PNG" "$MINCOLORS" <<'PY'
import sys
from PIL import Image
path, mincolors = sys.argv[1], int(sys.argv[2])
im = Image.open(path).convert('RGB')
w, h = im.size
cols = im.getcolors(maxcolors=1 << 22)
if cols is None:
    print(f"  PASS  {w}x{h}, > 4M distinct colours"); sys.exit(0)
cols.sort(reverse=True)
n = len(cols)
top_share = cols[0][0] / float(w * h)
print(f"  image: {w}x{h}, {n} distinct colours, most common colour "
      f"{cols[0][1]} covers {top_share*100:.1f}% of the frame")
ok = True
if n < mincolors:
    print(f"  FAIL  only {n} distinct colours, need >= {mincolors}"); ok = False
else:
    print(f"  PASS  {n} distinct colours (>= {mincolors})")
if top_share > 0.90:
    print(f"  FAIL  one colour covers {top_share*100:.1f}% -- looks like a blank/black screen"); ok = False
else:
    print(f"  PASS  no single colour dominates ({top_share*100:.1f}%)")
sys.exit(0 if ok else 1)
PY
        [ $? -eq 0 ] || FAIL=1
    else
        echo "  (python3-PIL not available: falling back to size/signature checks only)"
        python3 -c 'print("needs python3-pil")' 2>/dev/null || true
    fi
else
    bad "nothing to analyse"
fi

echo "== 5/5 log ========================================================="
LOG=$(ls -t "$LOGS"/run-*.log 2>/dev/null | head -1)
if [ -z "${LOG:-}" ]; then
    bad "no run log in $LOGS"
else
    echo "  log: $LOG"
    if grep -q "read map packages/maps/official/$MAP.cgz" "$LOG"; then
        ok "map $MAP was loaded"
    else
        bad "no \"read map packages/maps/official/$MAP.cgz\" in the log"
    fi
    if grep -q "Renderer: " "$LOG"; then
        echo "  renderer: $(grep -m1 'Renderer: ' "$LOG" | sed 's/^.*Renderer: //')"
    fi
    if grep -qiE "fatal|aborted|segmentation|assert" "$LOG"; then
        bad "fatal/abort/assert in the log:"; grep -iE "fatal|aborted|segmentation|assert" "$LOG" | head -5 | sed 's/^/        /'
    else
        ok "no fatal/abort/segfault in the log"
    fi
fi

echo "===================================================================="
if [ "$FAIL" = 0 ]; then
    echo "RESULT: PASS  ($PNG)"
    exit 0
else
    echo "RESULT: FAIL  (see $LOGS)"
    exit 1
fi
