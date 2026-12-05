#!/usr/bin/env bash
# rpcs3-shot.sh - boot the AC-PS3 client in RPCS3 and collect the frames the
# client dumps itself.
#
# Why this exists: RPCS3 with --no-gui has no window, so the emulator has
# nothing to screenshot and no screenshot key to press (docs/rpcs3-testing.md,
# "Screenshot of a frame: still not possible headless").  src/ps3shot.c dumps
# the frame from inside the guest instead - RSX colour buffer -> PNG under the
# AC install root - and this script triggers that dump and pulls the PNGs out
# of the emulated HDD.
#
# Usage:
#   scripts/rpcs3-shot.sh [target] [frames] [timeout_sec] [outdir]
#   scripts/rpcs3-shot.sh --mapping            # print the HDD mapping and exit
#   scripts/rpcs3-shot.sh --dry-run [...]      # resolve everything, launch nothing
#   scripts/rpcs3-shot.sh --collect-only [...] # copy whatever is already there
#   scripts/rpcs3-shot.sh -h
#
#   target       a game folder (/dev_hdd0/game/ACPS30001) or a .self/.elf.
#                Default: /dev_hdd0/game/ACPS30001 when that title folder is
#                installed in the emulator, else build/out/ps3client/ac_client.self
#   frames       how many frames to capture (default 3)
#   timeout_sec  wall clock for the emulator run (default 150: the client needs
#                ~60-90 s under LLVM before it renders anything)
#   outdir       where the PNGs are copied (default
#                build-ps3-logs/rpcs3-runs/w4d-shots)
#
# ---------------------------------------------------------------------------
# How the dump is triggered (contract for the wave-5 wiring)
# ---------------------------------------------------------------------------
# Two triggers, both landing in ps3shot_capture_numbered():
#
#  1. ps3shot.cfg  -- a file in the AC install root, read once at boot.  THIS
#     SCRIPT WRITES IT, because it survives the launcher: the harness starts
#     rpcs3.exe through a .lnk opened by explorer.exe (the only launch that
#     gets past the vcruntime140.dll modal, docs/rpcs3-testing.md §2), so a
#     variable exported in this shell never reaches the guest.
#
#         # <AC root>/ps3shot.cfg      '#' starts a comment
#         frames 3                     # capture N frames after the first map
#         every  1                     # ...one in every N rendered frames
#         dir    screenshots           # engine-relative output directory
#
#  2. ACPS3_SHOT_FRAMES=N in the environment (and ACPS3_SHOT_DIR), for launches
#     that really do inherit our environment: hardware, or RPCS3_DIRECT=1 when
#     that works.  It overrides `frames` from the cfg file.
#
# On the interactive side wave 5 also binds a cubescript command:
#
#         /ps3shot          capture one frame now
#         /ps3shot 5        capture the next 5 frames
#
# all three paths call ps3shot_capture_numbered(), so the files are always
# ps3shot_<n>.png inside the configured directory.
#
# ---------------------------------------------------------------------------
# Where the PNGs land (RPCS3 HDD mapping)
# ---------------------------------------------------------------------------
# RPCS3 maps the guest's /dev_hdd0 tree to <RPCS3 install>/dev_hdd0 on the
# host - one directory per emulated device, no image file.  ps3shot writes with
# the lv2 syscalls and resolves its path with acps3_resolve_path(), so a
# relative "screenshots/ps3shot_1.png" becomes
#
#   guest  /dev_hdd0/game/ACPS30001/USRDIR/screenshots/ps3shot_1.png
#   host   <RPCS3>/dev_hdd0/game/ACPS30001/USRDIR/screenshots/ps3shot_1.png
#
# The title id in that path is whatever acps3_root() picked: ACPS3_DEFAULT_ROOT
# first (/dev_hdd0/game/ACPS300001/USRDIR in src/ps3platform.h), then
# /app_home (which PSL1GHT mounts as the running app's own USRDIR).  This
# script therefore searches every <RPCS3>/dev_hdd0/game/*/USRDIR/screenshots
# rather than guessing one, and prints what it searched when it finds nothing.
#
# Environment overrides:
#   RPCS3_EMU_DIR   RPCS3 install (default %USERPROFILE%\Downloads\rspc3)
#   RPCS3_GUI=1     do not pass --no-gui (not needed: the dump is in-guest)
#   RPCS3_DIRECT=1  plain child launch instead of the shell launch (reproduces
#                   the vcruntime140.dll modal; only useful here to get the
#                   environment through)
#
# Exit code: 0 = the run completed and at least one PNG was collected,
#            1 = the run completed but no PNG (diagnosis printed),
#            2 = the wrapper itself failed.

set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/.." && pwd)"

mapping() {
  cat <<'EOF'
AC-PS3 frame dump: where the PNGs land
======================================
guest  /dev_hdd0/...            host  <RPCS3 install>/dev_hdd0/...
                               (default install: %USERPROFILE%\Downloads\rspc3)

PS3_RSX_GetColorBuffer()         src/ps3video.c   A8R8G8B8, row 0 at the top
ps3shot_argb_to_rgb()            src/ps3shot.c    -> RGB24, alpha dropped
ps3shot_rgb_to_png()             src/ps3shot.c    -> IDAT = zlib(scanlines, filter 0)
acps3_resolve_path()             "screenshots/x.png" -> <AC root>/screenshots/x.png
sysFsOpen/sysFsWrite/sysFsClose  <AC root>/screenshots/x.png
                                 -> <RPCS3>/dev_hdd0/game/<title>/USRDIR/screenshots/x.png

AC root candidates (src/ps3platform.h): /dev_hdd0/game/ACPS300001/USRDIR, /app_home
EOF
}

usage() {
  sed -n '2,30p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

case "${1:-}" in
  -h|--help|"") usage 0 ;;
  --mapping) mapping; exit 0 ;;
esac

dry_run=0
collect_only=0
while true; do
  case "${1:-}" in
    --dry-run)      dry_run=1; shift ;;
    --collect-only) collect_only=1; shift ;;
    *) break ;;
  esac
done

emu="${RPCS3_EMU_DIR:-$(cygpath -w "$HOME")\\Downloads\\rspc3}"
emu_unix="$(cygpath -u "$emu" 2>/dev/null || printf '%s' "$emu")"
hdd="$emu_unix/dev_hdd0"

target="${1:-}"
frames="${2:-3}"
timeout_sec="${3:-150}"
outdir="${4:-$root/build-ps3-logs/rpcs3-runs/w4d-shots}"

if ! [[ "$frames" =~ ^[0-9]+$ ]] || [ "$frames" -lt 1 ]; then
  echo "error: frames must be a positive integer (got '$frames')" >&2
  exit 2
fi

if [ -z "$target" ]; then
  if [ -d "$hdd/game/ACPS30001/USRDIR" ]; then
    target="/dev_hdd0/game/ACPS30001"
  else
    target="$root/build/out/ps3client/ac_client.self"
  fi
fi

# ---------------------------------------------------------------------------
# the AC root the client will actually write into, and the cfg file
# ---------------------------------------------------------------------------
# Only a game-folder install has a writable, known USRDIR before the guest runs
# (a bare .self resolves its root at runtime and /app_home is the emulator's
# choice), so the cfg file is only placed for that case.
cfg=""
case "$target" in
  /dev_hdd0/game/*)
    title="$(basename "$target")"
    cfg="$hdd/game/$title/USRDIR/ps3shot.cfg"
    ;;
esac

echo "=== rpcs3-shot.sh $(date -u '+%Y-%m-%dT%H:%M:%SZ') ==="
echo "  emulator : $emu_unix"
echo "  target   : $target"
echo "  frames   : $frames"
echo "  timeout  : ${timeout_sec}s"
echo "  outdir   : $outdir"
echo "  cfg      : ${cfg:-<none: bare .self, use ACPS3_SHOT_FRAMES or /ps3shot>}"

if [ "$dry_run" = 1 ]; then
  echo
  echo "  --dry-run: no emulator launched."
  echo "  cfg content that would be written:"
  printf '    frames %s\n    every  1\n    dir    screenshots\n' "$frames"
  echo "  PNG search roots (globs; nothing exists until the guest writes):"
  echo "    $hdd/game/*/USRDIR/screenshots"
  echo "    $hdd/screenshots"
  echo "  copy destination: $outdir"
  exit 0
fi

if [ -n "$cfg" ] && [ "$collect_only" = 0 ]; then
  mkdir -p "$(dirname "$cfg")"
  {
    printf '# written by scripts/rpcs3-shot.sh -- read once at boot by src/ps3shot\n'
    printf 'frames %s\n' "$frames"
    printf 'every 1\n'
    printf 'dir screenshots\n'
    # ACPS3_SHOT_EXTRA: extra ps3shot.cfg lines (diagnostics, e.g. "warm 2").
    [ -n "${ACPS3_SHOT_EXTRA:-}" ] && printf '%s\n' "$ACPS3_SHOT_EXTRA"
  } > "$cfg"
  echo "  wrote $cfg"
fi

mkdir -p "$outdir"
marker="$outdir/.run-start"
: > "$marker"

# ---------------------------------------------------------------------------
# run the emulator through the one launch path that works
# ---------------------------------------------------------------------------
if [ "$collect_only" = 0 ]; then
  # ACPS3_SHOT_FRAMES/ACPS3_SHOT_DIR only reach the guest when the launch really
  # inherits our environment; the cfg file written above is the reliable trigger.
  #
  # MSYS_NO_PATHCONV: Git Bash rewrites any argument that looks like a POSIX path
  # before it reaches a native Windows program, so "/dev_hdd0/game/ACPS30001"
  # became "C:/Program Files/Git/dev_hdd0/game/ACPS30001" inside
  # scripts/rpcs3-run.ps1 and the launcher refused the target (W5-B, first run).
  MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' \
  ACPS3_SHOT_FRAMES="$frames" \
  ACPS3_SHOT_DIR="screenshots" \
    "$here/rpcs3-run.sh" "$target" "$timeout_sec" "$outdir/run"
else
  echo "  --collect-only: no emulator launched, collecting what is already on the HDD"
  require_new=0
fi

# ---------------------------------------------------------------------------
# collect the PNGs the guest wrote
# ---------------------------------------------------------------------------
found=0
copied=0
require_new=${require_new:-1}

echo
echo "=== collecting frames ==="
for d in "$hdd"/game/*/USRDIR/screenshots "$hdd"/screenshots; do
  [ -d "$d" ] || continue
  echo "  looking in $d"
  for png in "$d"/*.png; do
    [ -f "$png" ] || continue
    found=$((found + 1))
    if [ "$require_new" = 1 ] && [ "$png" -ot "$marker" ]; then
      echo "    stale (older than this run): $(basename "$png")"
      continue
    fi
    sig="$(head -c 8 "$png" | od -An -tx1 | tr -d ' \n')"
    size=$(wc -c < "$png" | tr -d ' ')
    if [ "$sig" != "89504e470d0a1a0a" ]; then
      echo "    NOT A PNG (signature $sig): $png"
      continue
    fi
    cp -f "$png" "$outdir/"
    copied=$((copied + 1))
    printf '    %-24s %8s bytes  PNG signature ok\n' "$(basename "$png")" "$size"
  done
done

echo
echo "  frames found: $found, collected: $copied -> $outdir"

if [ "$copied" -eq 0 ]; then
  echo
  echo "=== no frames collected ==="
  echo "  The dump is wired in wave 5: src/ps3shot.c exists and is tested, but"
  echo "  nothing calls ps3shot_capture_numbered() from the client yet, so a run"
  echo "  of today's binary writes no PNG.  Once the wiring lands, check in this"
  echo "  order:"
  echo "   1. did the client reach the first frame?  build-ps3-logs/.../run/summary.txt"
  echo "      and RPCS3.log ('cellGcm' init lines), docs/renderer-integration.md §8"
  echo "   2. is the cfg file where the client looks for it?  $cfg"
  echo "   3. [ps3shot] lines on stdout/TTY.log: they name the offending stage"
  echo "      (\"no colour buffer\" = no frame presented yet, \"write failed\" = sysFs)"
  echo "   4. the root the client resolved: acps3_root() logs it at boot"
  echo "   5. is this a game-folder install? a bare .self has no PARAM.SFO/USRDIR"
  exit 1
fi

exit 0
