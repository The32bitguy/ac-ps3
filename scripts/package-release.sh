#!/usr/bin/env bash
# scripts/package-release.sh -- assemble the engine-only AC-PS3 release.
#
#   scripts/package-release.sh                       # client + server, writes the zip
#   scripts/package-release.sh --dry-run             # assemble + check, no zip
#   scripts/package-release.sh --self-test           # prove the media check both ways
#   scripts/package-release.sh --check-only DIR      # media check on an existing tree
#
# What it produces (default --out build/out/release, git-ignored):
#
#   build/out/release/ac-ps3-<ver>-engine-only/
#     README.txt  NOTICE.txt  SHA256SUMS.txt
#     ACPS30001/{PARAM.SFO,ICON0.PNG,PIC1.PNG,USRDIR/EBOOT.BIN}   client
#     ACPS30002/{PARAM.SFO,ICON0.PNG,PIC1.PNG,USRDIR/EBOOT.BIN}   dedicated server
#   build/out/release/ac-ps3-<ver>-engine-only.zip
#
# The two folder names are the title IDs, so the tree drops straight onto the
# console as /dev_hdd0/game/<TITLE_ID>/ (docs/packaging.md §2).
#
# MEDIA POLICY, ENFORCED HERE, NOT BY TRUST
# -----------------------------------------
# The AssaultCube engine is zlib-style licensed; its game media (maps, textures,
# sounds, models, config) is not ours to redistribute.  The release is therefore
# *assembled* from an explicit list of inputs -- our .self, a generated
# PARAM.SFO, generated icons, generated text -- and never copied from a game
# tree.  On top of that, `media_check()` walks the finished tree and fails the
# release (exit 2) if anything looks like game data:
#
#   1. path rule      -- a data directory component (packages/, textures/, maps/,
#                        config/, ...) anywhere in the path.
#   2. name rule      -- a media extension (.cgz .dds .png .ogg .md3 .cfg ...),
#                        except the two icons the XMB requires by name.
#   3. hash rule      -- a file whose SHA-256 matches any file under
#                        vendor/AC/packages, vendor/AC/config, ... i.e. game data
#                        renamed to look innocent.  Needs the pristine clone.
#                        When it is absent (.gitignore keeps vendor/AC/ out of
#                        the repo) rules 1+2 still run, and the embedded
#                        per-directory fingerprint below is reported as
#                        "not verified" rather than silently passing.
#
# The embedded fingerprint is the sha256 of the sorted "<hash> <size> <path>"
# listing of each top-level directory of the official AC 1.3.0.2 package,
# computed from vendor/AC/packages at the time this script was written
# (1762 files, 49 MB).  It is not the gate -- it is the *identity* of the tree
# the gate is talking about, so a different or tampered game tree is noticed
# instead of quietly widening the denylist.
#
# Owned by W3-D.  See docs/packaging.md (and docs/build-ps3.md for the SELF).

set -u -o pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

# --- options ---------------------------------------------------------------
VERSION="1.0.0"
CLIENT_SELF="build/out/ps3client/ac_client.self"
SERVER_SELF="build/out/ps3/ac_server.self"
OUT_DIR="build/out/release"
DRY_RUN=0
CHECK_ONLY=""
INJECT_LEAK=""
INJECT_AS_PATH=""
SELF_TEST=0

usage() { sed -n '2,40p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
  case "$1" in
    --version)       VERSION="${2:?}"; shift 2 ;;
    --client-self)   CLIENT_SELF="${2:?}"; shift 2 ;;
    --server-self)   SERVER_SELF="${2:?}"; shift 2 ;;
    --out)           OUT_DIR="${2:?}"; shift 2 ;;
    --dry-run)       DRY_RUN=1; shift ;;
    --check-only)    CHECK_ONLY="${2:?}"; shift 2 ;;
    --inject-leak)      INJECT_LEAK="${2:?}"; shift 2 ;;
    --inject-leak-as-path) INJECT_AS_PATH="${2:?}"; shift 2 ;;
    --self-test)     SELF_TEST=1; shift ;;
    -h|--help)       usage; exit 0 ;;
    *) echo "package-release: unknown option '$1' (try --help)" >&2; exit 64 ;;
  esac
done

say()  { printf '%s\n' "$*"; }
step() { printf '\n== %s\n' "$*"; }
warn() { printf 'WARN: %s\n' "$*" >&2; }
die()  { printf 'FAIL: %s\n' "$*" >&2; exit 1; }

# --- python ---------------------------------------------------------------
PYTHON="${PYTHON:-}"
if [ -z "$PYTHON" ]; then
  for c in python3 python; do
    if command -v "$c" >/dev/null 2>&1; then PYTHON="$c"; break; fi
  done
fi
[ -n "$PYTHON" ] || die "python 3 is required (scripts/make-sfo.py and the media check are python)"

# --- the embedded fingerprint of the official package ---------------------
# dir            files      bytes    sha256 of sorted "<sha256> <size> <path>"
MEDIA_MANIFEST="audio          160   16398931 36a0fb4ac96eedefb346b7acd613b5a73c1fde9574c0397613d7e081dfa28747
crosshairs      16       8623 ef3b5c5acaddde7230aae217a0c0a81721476b3e2cd06a0eb091ebd51afed1dd
maps            92    1564521 219ee5287847a8d6e67da02ff2cd269beef8443604bf0c1f8f83dbf101b433a6
misc            50    1119612 4ba6f539ddcc9b2c1907bd33e63d11cc204a422dfd44280b575ea2d2881b6575
models         928   17024374 522b70a49b8d844a8bf98fb687b0c6c526a3ad5ebf52feac3a53832f09548095
textures       516   10780238 5ddedc2c1afe3c07791bf78998806d6d80d9302dca1d12f77b76641a9baa485e"

# --- media check ----------------------------------------------------------
# media_check <dir> [quiet]
#   0 = clean, 2 = media found, 1 = usage/IO problem
media_check() {
  local dir="$1"; shift || true
  "$PYTHON" - "$dir" "$MEDIA_MANIFEST" "$ROOT" "$@" <<'PY'
import hashlib
import os
import sys

target, manifest, root = sys.argv[1], sys.argv[2], sys.argv[3]
quiet = "quiet" in sys.argv[4:]

# 1. path rule -- any of these as a *directory* component means game data.
DENY_DIRS = {
    "packages", "config", "demos", "mods", "screenshots", "bot",
    # the packages/ subdirectories, in case a game file was dropped in without
    # its parent directory name
    "textures", "models", "audio", "maps", "misc", "crosshairs",
    "servermaps", "mapmodels", "soundtracks", "voicecom",
}

# 2. name rule -- media file types.  ICON0.PNG / PIC1.PNG are the two files the
#    XMB requires by name and are generated by this script, so they are allowed.
DENY_EXT = {
    ".cgz", ".dds", ".png", ".jpg", ".jpeg", ".tga", ".bmp",
    ".ogg", ".wav", ".mp3", ".opus",
    ".md2", ".md3", ".md5", ".obj", ".blend",
    ".cfg", ".dmo", ".map", ".cfg.bak", ".wad", ".pak", ".zip",
}
ALLOW_NAMES = {"ICON0.PNG", "PIC1.PNG"}

# 3. hash rule -- the official game data, by content.
DATA_TREES = ["vendor/AC/packages", "vendor/AC/config", "vendor/AC/demos",
              "vendor/AC/mods", "vendor/AC/bot"]
game_hashes = {}
trees_seen = []
for tree in DATA_TREES:
    path = os.path.join(root, tree)
    if not os.path.isdir(path):
        continue
    trees_seen.append(tree)
    for dirpath, _dirnames, filenames in os.walk(path):
        for name in filenames:
            full = os.path.join(dirpath, name)
            try:
                with open(full, "rb") as handle:
                    game_hashes[hashlib.sha256(handle.read()).hexdigest()] = \
                        os.path.relpath(full, root).replace(os.sep, "/")
            except OSError:
                pass


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


if not os.path.isdir(target):
    sys.stderr.write("media-check: %s is not a directory\n" % target)
    sys.exit(1)

findings = []
scanned = 0
for dirpath, dirnames, filenames in os.walk(target):
    dirnames.sort()
    for name in sorted(filenames):
        full = os.path.join(dirpath, name)
        rel = os.path.relpath(full, target).replace(os.sep, "/")
        scanned += 1
        parts = rel.split("/")
        reason = None
        for comp in parts[:-1]:
            if comp.lower() in DENY_DIRS:
                reason = "path component %r is AssaultCube data" % comp
                break
        if reason is None:
            ext = os.path.splitext(name)[1].lower()
            if ext in DENY_EXT and name not in ALLOW_NAMES:
                reason = "media file type %r" % ext
        if reason is None and game_hashes:
            try:
                if sha256_file(full) in game_hashes:
                    reason = "identical to %s (game media renamed)" % \
                        game_hashes[sha256_file(full)]
            except OSError:
                pass
        if reason:
            findings.append((rel, reason))

if not quiet:
    print("   files scanned : %d" % scanned)
    print("   hash denylist : %s" % (
        "%d files from %s" % (len(game_hashes), ", ".join(trees_seen))
        if game_hashes else "NOT AVAILABLE (vendor/AC not present) - path+name rules only"))

    # identity of the game tree we are guarding against, when we have it
    packages = os.path.join(root, "vendor/AC/packages")
    for line in manifest.strip().splitlines():
        want_dir, want_files, want_bytes, want_sha = line.split()
        path = os.path.join(packages, want_dir)
        if not os.path.isdir(path):
            print("   manifest %-10s not verified (vendor/AC/packages/%s absent)"
                  % (want_dir, want_dir))
            continue
        rows = []
        for dirpath, _d, filenames in os.walk(path):
            for name in filenames:
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, packages).replace(os.sep, "/")
                rows.append((rel, sha256_file(full), os.path.getsize(full)))
        rows.sort()
        agg = hashlib.sha256()
        for rel, digest, size in rows:
            agg.update(("%s %d %s\n" % (digest, size, rel)).encode())
        ok = (len(rows) == int(want_files) and agg.hexdigest() == want_sha)
        print("   manifest %-10s %s (%d files)" % (
            want_dir, "matches" if ok else "DIFFERS from the embedded fingerprint",
            len(rows)))

if findings:
    print("   MEDIA LEAK: %d file(s) in %s are AssaultCube game data:" % (len(findings), target))
    for rel, reason in findings:
        print("     - %s  (%s)" % (rel, reason))
    sys.exit(2)
if not quiet:
    print("   PASS: no AssaultCube game media in %s" % target)
sys.exit(0)
PY
}

# --- PNG generation (no PIL: zlib + struct only) --------------------------
generate_icons() {
  local dest="$1"
  mkdir -p "$dest"
  "$PYTHON" - "$dest" <<'PY'
import os
import struct
import sys
import zlib

dest = sys.argv[1]


def chunk(tag, payload):
    return (struct.pack(">I", len(payload)) + tag + payload
            + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))


def write_png(path, width, height, rows):
    raw = b"".join(b"\x00" + row for row in rows)
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, 9))
           + chunk(b"IEND", b""))
    with open(path, "wb") as handle:
        handle.write(png)
    return len(png)


def gradient(width, height, top, bottom):
    rows = []
    for y in range(height):
        t = y / float(max(height - 1, 1))
        col = bytes(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3))
        rows.append(bytearray(col * width))
    return rows


def fill_rect(rows, x0, y0, x1, y1, colour):
    width = len(rows[0]) // 3
    x0 = max(0, x0); x1 = min(width, x1)
    for y in range(max(0, y0), min(len(rows), y1)):
        rows[y][x0 * 3:x1 * 3] = bytes(colour) * (x1 - x0)


def stroke_rect(rows, x0, y0, x1, y1, colour, thickness):
    fill_rect(rows, x0, y0, x1, y0 + thickness, colour)
    fill_rect(rows, x0, y1 - thickness, x1, y1, colour)
    fill_rect(rows, x0, y0, x0 + thickness, y1, colour)
    fill_rect(rows, x1 - thickness, y0, x1, y1, colour)


# ICON0.PNG -- 320x176, the XMB icon.  Dark slate field, an orange "crate" face
# with a darker inner panel: nothing borrowed from the game's own artwork.
icon_w, icon_h = 320, 176
rows = gradient(icon_w, icon_h, (16, 18, 24), (52, 60, 78))
stroke_rect(rows, 4, 4, icon_w - 4, icon_h - 4, (222, 124, 36), 2)
click = 88
cx = (icon_w - click) // 2
cy = (icon_h - click) // 2
fill_rect(rows, cx, cy, cx + click, cy + click, (222, 124, 36))
fill_rect(rows, cx + 10, cy + 10, cx + click - 10, cy + click - 10, (28, 30, 36))
fill_rect(rows, cx + 34, cy + 34, cx + click - 34, cy + click - 34, (222, 124, 36))
# a simple diagonal highlight so the icon does not read as a plain box
for i in range(28):
    fill_rect(rows, cx + 4 + i, cy + 4 + i, cx + 8 + i, cy + 5 + i, (255, 196, 120))
icon_size = write_png(os.path.join(dest, "ICON0.PNG"), icon_w, icon_h, rows)

# PIC1.PNG -- 1920x1080, the XMB background behind the icon.
pic_w, pic_h = 1920, 1080
rows = gradient(pic_w, pic_h, (10, 11, 15), (44, 52, 70))
stroke_rect(rows, 40, 40, pic_w - 40, pic_h - 40, (86, 92, 108), 2)
box = 420
bx = (pic_w - box) // 2
by = (pic_h - box) // 2
stroke_rect(rows, bx, by, bx + box, by + box, (222, 124, 36), 6)
stroke_rect(rows, bx + 90, by + 90, bx + box - 90, by + box - 90, (120, 66, 24), 4)
pic_size = write_png(os.path.join(dest, "PIC1.PNG"), pic_w, pic_h, rows)

print("   ICON0.PNG %d bytes (%dx%d)" % (icon_size, icon_w, icon_h))
print("   PIC1.PNG  %d bytes (%dx%d)" % (pic_size, pic_w, pic_h))
PY
}

# --- zip ----------------------------------------------------------------
build_zip() {
  local src="$1" dest="$2"
  "$PYTHON" - "$src" "$dest" <<'PY'
import os
import sys
import zipfile

src, dest = sys.argv[1], sys.argv[2]
base = os.path.basename(os.path.dirname(src))   # not used, kept for clarity
root = os.path.dirname(src)
entries = []
for dirpath, dirnames, filenames in os.walk(src):
    dirnames.sort()
    for name in sorted(filenames):
        full = os.path.join(dirpath, name)
        arc = os.path.relpath(full, root).replace(os.sep, "/")
        entries.append((arc, full))
entries.sort()

if os.path.exists(dest):
    os.remove(dest)
with zipfile.ZipFile(dest, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
    for arc, full in entries:
        info = zipfile.ZipInfo(arc, date_time=(1980, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        with open(full, "rb") as handle:
            archive.writestr(info, handle.read())
print("   %s (%d entries, %d bytes)" % (dest, len(entries), os.path.getsize(dest)))
PY
}

# --- text that ships inside the release -----------------------------------
write_readme_txt() {
  local dest="$1"
  cat > "$dest" <<TXT
AssaultCube -> PlayStation 3 (CFW/HEN) -- ENGINE-ONLY release $VERSION
=====================================================================

This package contains the ASSAULTCUBE ENGINE PORTED TO THE PS3 and NOTHING ELSE.
It does NOT contain AssaultCube's game media: no maps, no textures, no sounds,
no models, no config files.  Those are not covered by the engine's license and
are not ours to ship.

You must supply your own legally obtained copy of AssaultCube 1.3.0.2
(https://assault.cubers.net/download.html).  The port reads the game data from
its own USRDIR, next to EBOOT.BIN:

    /dev_hdd0/game/<TITLE_ID>/USRDIR/config/
    /dev_hdd0/game/<TITLE_ID>/USRDIR/packages/
    /dev_hdd0/game/<TITLE_ID>/USRDIR/demos/        (optional)
    /dev_hdd0/game/<TITLE_ID>/USRDIR/EBOOT.BIN     <- from this package

The engine resolves the relative paths it uses internally (\`./packages/...\`)
against that install root, so copying the official 1.3.0.2 folders in is enough;
no configuration is needed.


WHAT IS IN HERE
---------------
  ACPS30001   AssaultCube PS3            (client -- the game)
  ACPS30002   AssaultCube PS3 Dedicated  (server -- no renderer, no audio)

Each title directory holds PARAM.SFO, ICON0.PNG, PIC1.PNG (XMB metadata) and
USRDIR/EBOOT.BIN (the engine, already signed for CFW/HEN).


INSTALL (CFW or HEN, folder copy -- the recommended way)
--------------------------------------------------------
  1. Enable FTP on the console (webMAN, multiMAN, or any CFW/HEN file manager).
  2. Copy the two title directories to /dev_hdd0/game/:
         ACPS30001  ->  /dev_hdd0/game/ACPS30001
         ACPS30002  ->  /dev_hdd0/game/ACPS30002
     (multiMAN users can also copy them to a USB stick as
      /dev_usb000/GAMEZ/ACPS30001/... and use "Install Package Files" style
      copying, but a plain folder copy is enough.)
  3. Copy your own AssaultCube 1.3.0.2 \`config\`, \`packages\` and (optionally)
     \`demos\` directories INTO each USRDIR:
         /dev_hdd0/game/ACPS30001/USRDIR/config/
         /dev_hdd0/game/ACPS30001/USRDIR/packages/
  4. Launch "AssaultCube PS3" from the XMB game column.

No PKG and no re-signing is required.  Running from a USB stick works too: the
engine falls back to its own directory (/app_home) when /dev_hdd0/game/<ID>/
USRDIR does not exist.


NOTES
-----
* CFW: both EBOOT.BIN files are already signed, so nothing has to be signed
  again on your side.  ACPS30001 carries the client, signed with make_self
  (CEX); ACPS30002 carries the dedicated server, fake-signed with fself.  Every
  CFW with signature checks disabled accepts both.
* HEN: works the same way on HEN that allows homebrew launch; if your HEN build
  refuses the folder app, launch USRDIR/EBOOT.BIN from a file manager that loads
  SELF/ELF directly (multiMAN, webMAN).
* The dedicated server (optional) needs a writable log directory and UDP ports
  28762-28764 open on your network.  Start it from the XMB like the client; it
  has no window (log goes to /dev_hdd0/game/ACPS30002/USRDIR/logs/).
* Nothing here is affiliated with or endorsed by Sony Computer Entertainment.
  Run homebrew only on hardware you own.

Full instructions, the CFW/HEN differences and the packaging rules:
docs/packaging.md in the source repository.
TXT
}

write_notice_txt() {
  local dest="$1"
  cat > "$dest" <<'TXT'
AC-PS3 -- licenses and third-party notices
==========================================

ENGINE
  AssaultCube (CUBE engine), version 1.3.0.2.
  Copyright (C) the AssaultCube team and Cube engine authors.
  Distributed under a zlib-style license.  Clause 4 of that license forbids
  relicensing: this port keeps the engine's license and does not relicense the
  combined work.  License text: https://assault.cubers.net/docs/license.html

GAME MEDIA -- NOT INCLUDED, NOT LICENSED TO US
  Maps, textures, sounds, models, crosshairs and configuration of AssaultCube
  1.3.0.2 are the AssaultCube team's work and are not covered by the engine
  license.  This package ships none of them.  Users must obtain AssaultCube
  1.3.0.2 from the official site and use their own copy.

THIRD-PARTY COMPONENTS LINKED INTO EBOOT.BIN
  PSL1GHT / ps3dev SDK        MIT / GPL where noted (SDK, statically linked parts)
  SDL2 (SDL_PSL1GHT port)     zlib license
  RSXGL / ps3gl (GL on RSX)   MIT (xash3d-fwgs / glitchypsi lineage)
  zlib                        zlib license
  libpng                      libpng license
  libjpeg                     IJG license
  libvorbis / libogg          BSD-style (Xiph.Org)
  ENet 1.3.6                  MIT
  OpenAL subset (ps3audio)    LGPL-derived API shim, our implementation

  Full texts for the above live in the SDK (ps3libraries) and in the source
  repository under docs/ and vendor/samples/.

THIS BUILD IS UNOFFICIAL
  Not affiliated with, endorsed by or supported by Sony Computer Entertainment,
  the AssaultCube team, or the PSL1GHT maintainers.  Install homebrew only on
  hardware you own.
TXT
}

write_sums() {
  local dir="$1"
  ( cd "$dir" && "$PYTHON" - . <<'PY'
import hashlib
import os
import sys

root = "."
rows = []
for dirpath, dirnames, filenames in os.walk(root):
    dirnames.sort()
    for name in sorted(filenames):
        if name in ("SHA256SUMS.txt",):
            continue
        full = os.path.join(dirpath, name)
        rel = os.path.relpath(full, root).replace(os.sep, "/")
        digest = hashlib.sha256()
        with open(full, "rb") as handle:
            for block in iter(lambda: handle.read(1 << 20), b""):
                digest.update(block)
        rows.append((rel, digest.hexdigest(), os.path.getsize(full)))
rows.sort()
lines = ["%s  %s  (%d bytes)" % (h, p, s) for p, h, s in rows]
with open("SHA256SUMS.txt", "w", newline="\n") as handle:
    handle.write("\n".join(lines) + "\n")
print("   SHA256SUMS.txt: %d entries" % len(rows))
PY
  )
}

# --- one release build ----------------------------------------------------
# assemble <staging_parent> ; sets REL_DIR
assemble() {
  local out="$1"
  REL_DIR="$out/ac-ps3-$VERSION-engine-only"
  rm -rf "$REL_DIR"
  mkdir -p "$REL_DIR"

  step "1/5  PARAM.SFO (scripts/make-sfo.py)"
  # VERSION inside PARAM.SFO stays at the PS3 2-digit style ("01.00"), which is
  # what APP_VER/VERSION hold on a console; the release version only names the
  # zip.  Pass --version to make-sfo.py to override it.
  "$PYTHON" scripts/make-sfo.py --role client --no-content-id \
      --out "$REL_DIR/ACPS30001/PARAM.SFO" || die "make-sfo.py failed (client)"
  "$PYTHON" scripts/make-sfo.py --role server --no-content-id \
      --out "$REL_DIR/ACPS30002/PARAM.SFO" || die "make-sfo.py failed (server)"

  step "2/5  XMB artwork (generated, no third-party image assets)"
  generate_icons "$REL_DIR/ACPS30001" || die "icon generation failed"
  cp "$REL_DIR/ACPS30001/ICON0.PNG" "$REL_DIR/ACPS30001/PIC1.PNG" "$REL_DIR/ACPS30002/" \
      || die "cannot stage icons"

  step "3/5  engine binaries (.self -> EBOOT.BIN)"
  local pair
  for pair in "ACPS30001:$CLIENT_SELF" "ACPS30002:$SERVER_SELF"; do
    local title="${pair%%:*}" self="${pair#*:}"
    [ -f "$self" ] || die "missing $self (build it first: scripts/wsl.sh -c 'make -f build/Makefile.ps3client')"
    "$PYTHON" - "$self" <<'PY' || die "$self is not a SELF"
import sys
with open(sys.argv[1], "rb") as handle:
    magic = handle.read(4)
if magic != b"SCE\x00":
    sys.stderr.write("%s: bad magic %r (expected b'SCE\\x00', a signed/fake-signed SELF)\n"
                     % (sys.argv[1], magic))
    sys.exit(1)
print("   SELF ok: %s" % sys.argv[1])
PY
    mkdir -p "$REL_DIR/$title/USRDIR"
    cp "$self" "$REL_DIR/$title/USRDIR/EBOOT.BIN" || die "cannot stage $title EBOOT.BIN"
    say "   $title/USRDIR/EBOOT.BIN  <- $self ($(wc -c < "$self" | tr -d ' ') bytes)"
  done

  step "4/5  README.txt + NOTICE.txt"
  write_readme_txt "$REL_DIR/README.txt"
  write_notice_txt "$REL_DIR/NOTICE.txt"
  say "   README.txt, NOTICE.txt written"

  # test hooks: prove the media check can fail
  if [ -n "$INJECT_LEAK" ] || [ -n "$INJECT_AS_PATH" ]; then
    step "TEST HOOK: injecting game media into the release tree"
    if [ -n "$INJECT_LEAK" ]; then
      [ -f "$INJECT_LEAK" ] || die "--inject-leak: no such file $INJECT_LEAK"
      cp "$INJECT_LEAK" "$REL_DIR/ACPS30001/USRDIR/zz-leak-probe.bin"
      say "   copied $INJECT_LEAK -> ACPS30001/USRDIR/zz-leak-probe.bin (renamed, hash rule)"
    fi
    if [ -n "$INJECT_AS_PATH" ]; then
      [ -f "$INJECT_AS_PATH" ] || die "--inject-leak-as-path: no such file $INJECT_AS_PATH"
      mkdir -p "$REL_DIR/ACPS30001/USRDIR/packages"
      cp "$INJECT_AS_PATH" "$REL_DIR/ACPS30001/USRDIR/packages/$(basename "$INJECT_AS_PATH")"
      say "   copied $INJECT_AS_PATH -> ACPS30001/USRDIR/packages/ (path rule)"
    fi
  fi

  step "5/5  MEDIA POLICY CHECK (engine-only distribution)"
  local rc=0
  media_check "$REL_DIR" || rc=$?
  if [ "$rc" -eq 2 ]; then
    say ""
    say "RELEASE REFUSED: the tree contains AssaultCube game data."
    say "Engine-only policy: docs/packaging.md and README.md ('License & media policy')."
    exit 2
  elif [ "$rc" -ne 0 ]; then
    die "media check failed to run (exit $rc)"
  fi

  write_sums "$REL_DIR" || die "SHA256SUMS.txt failed"
}

# --- self test -----------------------------------------------------------
run_self_test() {
  local base="build/out/release/selftest"
  local probe="vendor/AC/packages/misc/bullethole.png"
  rm -rf "$base"
  say "SELF-TEST 1/3: clean release must pass"
  if ! "$0" --out "$base/pass" --client-self "$CLIENT_SELF" --server-self "$SERVER_SELF" >"$base.pass.log" 2>&1; then
    sed 's/^/    /' "$base.pass.log"
    die "self-test: the clean release FAILED the media check (should pass)"
  fi
  say "   ok (exit 0) -- log: $base.pass.log"

  say "SELF-TEST 2/3: a renamed game file must be caught (hash rule)"
  if "$0" --out "$base/leak-hash" --client-self "$CLIENT_SELF" --server-self "$SERVER_SELF" \
        --inject-leak "$probe" >"$base.hash.log" 2>&1; then
    sed 's/^/    /' "$base.hash.log"
    die "self-test: a renamed copy of $probe PASSED (should fail)"
  fi
  say "   ok (refused) -- log: $base.hash.log"

  say "SELF-TEST 3/3: a game file under packages/ must be caught (path rule)"
  if "$0" --out "$base/leak-path" --client-self "$CLIENT_SELF" --server-self "$SERVER_SELF" \
        --inject-leak-as-path "$probe" >"$base.path.log" 2>&1; then
    sed 's/^/    /' "$base.path.log"
    die "self-test: $probe under USRDIR/packages PASSED (should fail)"
  fi
  say "   ok (refused) -- log: $base.path.log"

  say ""
  say "SELF-TEST OK: media check passes a clean tree and refuses both leak shapes."
  say "  grep the logs for the finding:"
  grep -h "MEDIA LEAK\|  - " "$base.hash.log" "$base.path.log" | sed 's/^/    /'
  rm -rf "$base" "$base.pass.log" "$base.hash.log" "$base.path.log"
}

# --- main ---------------------------------------------------------------
if [ "$SELF_TEST" -eq 1 ]; then
  run_self_test
  exit 0
fi

if [ -n "$CHECK_ONLY" ]; then
  media_check "$CHECK_ONLY"
  exit $?
fi

step "AC-PS3 engine-only release $VERSION"
say "   repo     : $ROOT"
say "   output   : $OUT_DIR"
say "   python   : $PYTHON"

mkdir -p "$OUT_DIR"
assemble "$OUT_DIR"

if [ "$DRY_RUN" -eq 1 ]; then
  step "dry run: staging tree kept at $REL_DIR, no zip written"
  say "   files:"
  ( cd "$REL_DIR" && find . -type f | sed 's|^\./|   |' | sort )
  exit 0
fi

step "zip"
build_zip "$REL_DIR" "$OUT_DIR/ac-ps3-$VERSION-engine-only.zip" || die "zip failed"

# the archive is what users get: re-check the names it actually contains
step "post-zip check: names inside the archive"
"$PYTHON" - "$OUT_DIR/ac-ps3-$VERSION-engine-only.zip" <<'PY' || exit 2
import sys
import zipfile

DENY_DIRS = {"packages", "config", "demos", "mods", "screenshots", "bot"}
DENY_EXT = {".cgz", ".dds", ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".ogg",
            ".wav", ".mp3", ".md2", ".md3", ".md5", ".cfg", ".dmo", ".map",
            ".wad", ".pak"}
ALLOW = {"ICON0.PNG", "PIC1.PNG"}
bad = []
with zipfile.ZipFile(sys.argv[1]) as archive:
    names = archive.namelist()
for name in names:
    parts = name.split("/")
    for comp in parts[:-1]:
        if comp.lower() in DENY_DIRS:
            bad.append((name, "path component %r" % comp))
            break
    else:
        base = parts[-1]
        ext = ("." + base.rsplit(".", 1)[1].lower()) if "." in base else ""
        if ext in DENY_EXT and base not in ALLOW:
            bad.append((name, "media file type %r" % ext))
print("   %d entries inspected" % len(names))
if bad:
    for name, why in bad:
        print("   MEDIA LEAK IN ARCHIVE: %s (%s)" % (name, why))
    sys.exit(2)
print("   PASS: archive contains no game media")
PY

# Optional installable PKGs (Package Manager -> Install -> guaranteed XMB entry).
# Built with the ps3dev SDK tools when available: pkg + package_finalize.
step "pkg (installable packages for the XMB)"
pkg_tool() {
  if command -v pkg >/dev/null 2>&1; then pkg "$@";
  elif [ -x "$ROOT/scripts/wsl.sh" ]; then "$ROOT/scripts/wsl.sh" -c "pkg $*";
  else say "   SKIP: ps3dev 'pkg' tool not found (install the SDK; zip layout is unaffected)"; return 1; fi
}
fin_tool() {
  if command -v package_finalize >/dev/null 2>&1; then package_finalize "$@";
  elif [ -x "$ROOT/scripts/wsl.sh" ]; then "$ROOT/scripts/wsl.sh" -c "package_finalize $*";
  else return 1; fi
}
for title in ACPS30001 ACPS30002; do
  cid="UP0001-${title}_00-$(printf '%016d' 1)"
  # NOTE: the source dir MUST end in "/" — without it pkg stores entry names
  # as "/USRDIR/EBOOT.BIN" (leading slash), the strcmp against
  # "USRDIR/EBOOT.BIN" fails, EBOOT is packed as raw data instead of
  # NPDRM SELF, and the XMB rejects the pkg (0x80029563 / "Corrupted data").
  if pkg_tool "--contentid=$cid" "$REL_DIR/$title/" "$OUT_DIR/${title}.pkg"; then
    # package_finalize runs on the Windows-hosted copy: copy back via wsl path if needed
    if fin_tool "$OUT_DIR/${title}.pkg" 2>/dev/null || "$ROOT/scripts/wsl.sh" -c "package_finalize /mnt/c/${OUT_DIR#/c/}/${title}.pkg" 2>/dev/null; then
      say "   $title.pkg  ($(wc -c < "$OUT_DIR/${title}.pkg" | tr -d ' ') bytes, content id $cid)"
    else
      say "   $title.pkg built but package_finalize unavailable - install with a CFW that accepts unsigned-finalized pkgs, or finalize on the console SDK"
    fi
    # package_finalize writes Type=0x80000001 at offset 4 and appends a
    # trailing SHA-1 (first 0x14 bytes of the last 0x20) computed over the
    # whole file INCLUDING offset 4. Patching the Type without recomputing
    # that hash makes the console reject the pkg with 0x80029563, so: set
    # Type=0x00000001 (like known-good ioquake3_ps3.pkg) and re-hash.
    # Must run AFTER package_finalize, which rewrites the Type byte itself.
    "$PYTHON" - "$OUT_DIR/${title}.pkg" <<'PYEOF2' || true
import hashlib, sys
p = sys.argv[1]
d = bytearray(open(p, "rb").read())
if d[0:4] == bytes([0x7f]) + b"PKG" and d[4:8] == bytes([0x80, 0, 0, 1]):
    d[4:8] = bytes([0, 0, 0, 1])
    d[-0x20:-0x0C] = hashlib.sha1(bytes(d[:-0x20])).digest()
    open(p, "wb").write(bytes(d))
    print("   %s: pkg Type 0x80000001 -> 0x00000001 + trailing SHA-1 recomputed" % p.rsplit("/", 1)[-1])
PYEOF2
  fi
done

step "done"
say "   staging : $REL_DIR"
say "   archive : $OUT_DIR/ac-ps3-$VERSION-engine-only.zip"
"$PYTHON" - "$OUT_DIR/ac-ps3-$VERSION-engine-only.zip" <<'PY'
import hashlib, os, sys
path = sys.argv[1]
digest = hashlib.sha256()
with open(path, "rb") as handle:
    for block in iter(lambda: handle.read(1 << 20), b""):
        digest.update(block)
print("   sha256  : %s" % digest.hexdigest())
print("   size    : %d bytes" % os.path.getsize(path))
PY
