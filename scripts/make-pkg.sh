#!/usr/bin/env bash
# make-pkg.sh: build an installable ACPS30001 package for the PS3.
#
#   scripts/make-pkg.sh --elf <ac_client.elf> [--ac-data <folder>] [--out <file.pkg>]
#                       [--title "<XMB title>"] [--xmb-art <folder>] [--engine-only]
#
# By default this makes an all-in-one package: EBOOT.BIN plus a copy of the
# AssaultCube game data, so the game works straight after install.  The game
# data is NOT in this repository; point --ac-data (or AC_DATA_DIR in local.env)
# at your own copy of the AssaultCube repository or release folder, e.g. the
# unpacked https://github.com/assaultcube/AC archive.  It must contain config/
# and packages/.  The folder is copied unmodified, then data-ps3/ (the PS3 menu
# changes) is laid over it.
#
# --xmb-art <folder> (or XMB_ART_DIR in local.env) holds background.*, icon.*
# and title.* images; scripts/make-xmb-art.py turns them into PIC1.PNG, ICON0.PNG
# and PIC0.PNG.  Without it a plain text icon is drawn.  The art is not in this
# repository either.
#
# --engine-only leaves the data out (EBOOT.BIN only), for updating a console
# that already has the data installed.
#
# Runs inside the PSL1GHT environment (WSL2/Linux): scripts/wsl.sh -c '...'.
set -euo pipefail
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
[ -f "$R/local.env" ] && . "$R/local.env"

ELF="" OUT="" TITLE="AssaultCube" ENGINE_ONLY=0
AC_DATA="${AC_DATA_DIR:-}"
XMB_ART="${XMB_ART_DIR:-}"
TITLE_ID=ACPS30001
CID=UP0001-ACPS30001_00-0000000000000000

die() { echo "make-pkg: $*" >&2; exit 2; }
while [ $# -gt 0 ]; do
  case "$1" in
    --elf) ELF=$2; shift 2;;
    --ac-data) AC_DATA=$2; shift 2;;
    --out) OUT=$2; shift 2;;
    --title) TITLE=$2; shift 2;;
    --xmb-art) XMB_ART=$2; shift 2;;
    --engine-only) ENGINE_ONLY=1; shift;;
    -h|--help) sed -n '2,25p' "$0"; exit 0;;
    *) die "unknown argument: $1 (see --help)";;
  esac
done

[ -n "$ELF" ] || die "--elf <ac_client.elf> is required"
[ -f "$ELF" ] || die "ELF not found: $ELF"
OUT=${OUT:-$R/build/out/$TITLE_ID.pkg}

# A Windows path (C:\... or C:/...) works too.
topath() { case "$1" in [A-Za-z]:[\\/]*) wslpath -u "$1" 2>/dev/null || echo "$1";; *) echo "$1";; esac; }

if [ "$ENGINE_ONLY" = 0 ]; then
  if [ -z "$AC_DATA" ]; then
    printf 'Path to your copy of the AssaultCube repository (has config/ and packages/): '
    read -r AC_DATA || true
  fi
  [ -n "$AC_DATA" ] || die "no AssaultCube data folder given (--ac-data, AC_DATA_DIR in local.env, or --engine-only)"
  AC_DATA=$(topath "$AC_DATA")
  [ -d "$AC_DATA" ] || die "AssaultCube data folder not found: $AC_DATA"
  # an archive unpacked one level deep (AC-master/...) is fine too
  if [ ! -d "$AC_DATA/packages" ] && [ "$(ls -d "$AC_DATA"/*/packages 2>/dev/null | wc -l)" = 1 ]; then
    AC_DATA=$(dirname "$(ls -d "$AC_DATA"/*/packages)")
  fi
  for need in config packages packages/maps/official packages/audio config/menus.cfg; do
    [ -e "$AC_DATA/$need" ] || die "$AC_DATA does not look like AssaultCube: missing $need"
  done
fi

command -v make_self_npdrm >/dev/null || . "$R/scripts/ps3dev-env.sh"
for t in ppu-strip sprxlinker make_self_npdrm pkg python3; do
  command -v "$t" >/dev/null || die "$t not found: run inside the PSL1GHT environment"
done

W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
S=$W/$TITLE_ID
mkdir -p "$S/USRDIR"
ppu-strip "$ELF" -o "$W/app.elf"
sprxlinker "$W/app.elf" >/dev/null
make_self_npdrm "$W/app.elf" "$S/USRDIR/EBOOT.BIN" "$CID" >/dev/null
python3 "$R/scripts/make-sfo.py" --title-id "$TITLE_ID" --title "$TITLE" --parental-level 0 \
  --no-content-id --out "$S/PARAM.SFO" >/dev/null

if [ -n "$XMB_ART" ]; then
  XMB_ART=$(topath "$XMB_ART")
  [ -d "$XMB_ART" ] || die "XMB art folder not found: $XMB_ART"
  python3 "$R/scripts/make-xmb-art.py" "$XMB_ART" "$S"
fi

# ICON0.PNG: 320x176; without --xmb-art icon, a plain text one is drawn
[ -f "$S/ICON0.PNG" ] || python3 - "$S/ICON0.PNG" <<'EOF'
import sys
from PIL import Image, ImageDraw, ImageFont
im = Image.new("RGB", (320, 176), (24, 28, 24))
d = ImageDraw.Draw(im)
def font(size):
    for name in ("DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"):
        try: return ImageFont.truetype(name, size)
        except OSError: pass
    return ImageFont.load_default()
for text, size, y, col in (("AssaultCube", 40, 48, (230, 200, 90)), ("PS3", 30, 102, (200, 200, 200))):
    f = font(size); w = d.textbbox((0, 0), text, font=f)[2]
    d.text(((320 - w) // 2, y), text, font=f, fill=col)
im.save(sys.argv[1])
EOF

if [ "$ENGINE_ONLY" = 0 ]; then
  # the whole folder, unmodified, minus version-control metadata and dangling links
  (cd "$AC_DATA" && tar --exclude=.git --exclude=.github -cf - .) | (cd "$S/USRDIR" && tar -xf -)
  find "$S/USRDIR" -xtype l -delete
  cp -rf "$R/data-ps3/." "$S/USRDIR/"
  echo "game data: $(find "$S/USRDIR" -type f | wc -l) files, $(du -sh "$S/USRDIR" | cut -f1)"
fi

# PSL1GHT's pkg tool holds at most 1024 entries (MAX_FILES in sfo_pkg/pkg.c)
# and crashes past that; the game data is ~2,400 files.  Build a copy of the
# same tool with a larger table from the SDK's own source when it is needed.
PKGTOOL=pkg
if [ "$(find "$S" | wc -l)" -gt 1000 ]; then
  PKGTOOL=$R/build/out/tools/pkg-big
  if [ ! -x "$PKGTOOL" ]; then
    SRC=${PSL1GHT_SRC:-/usr/local/src/ps3dev-src/psl1ght}/tools/sfo_pkg
    [ -f "$SRC/pkg.c" ] || die "need the PSL1GHT source (tools/sfo_pkg/pkg.c) to build a pkg tool for >1024 files; set PSL1GHT_SRC"
    T=$W/pkgsrc; mkdir -p "$T" "$(dirname "$PKGTOOL")"
    cp "$SRC/pkg.c" "$SRC/sha1.c" "$SRC/sha1.h" "$T/"
    sed -i 's/#define MAX_FILES 1024/#define MAX_FILES 8192/' "$T/pkg.c"
    gcc -O2 -w -o "$PKGTOOL" "$T/pkg.c" "$T/sha1.c"
  fi
  ulimit -s unlimited 2>/dev/null || ulimit -s 65536   # the tool keeps its file lists on the stack
fi
mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
"$PKGTOOL" --contentid="$CID" "$S/" "$OUT" >/dev/null
echo "$OUT $(stat -c%s "$OUT") bytes sha256 $(sha256sum "$OUT" | cut -d' ' -f1)"
