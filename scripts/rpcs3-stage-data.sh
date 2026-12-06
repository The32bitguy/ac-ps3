#!/usr/bin/env bash
# rpcs3-stage-data.sh - put the user's own AssaultCube 1.3.0.2 data next to the
# client inside the emulator's emulated HDD, so RPCS3 can boot the port the way
# it is installed on a console.
#
#   scripts/rpcs3-stage-data.sh                 # stage config/ + packages/ + EBOOT.BIN
#   scripts/rpcs3-stage-data.sh --map ac_desert # ...and boot straight into ac_desert
#   scripts/rpcs3-stage-data.sh --dry-run       # print the plan, copy nothing
#   scripts/rpcs3-stage-data.sh --no-cfg        # stage without the startup settings
#   scripts/rpcs3-stage-data.sh --restore-maps  # undo --map and the startup settings
#   scripts/rpcs3-stage-data.sh -h
#
# Why this exists
# ---------------
# The client roots every engine path at its install directory
# (/dev_hdd0/game/<title>/USRDIR, src/ps3platform.h).  On the emulator that is
# <RPCS3 install>/dev_hdd0/game/<title>/USRDIR, a plain host directory.  Without
# config/ + packages/ there the client boots to `could not find core textures`
# and stops (docs/rpcs3-testing.md §3.8); with them it loads textures and a map
# (docs/renderer-integration.md §11).
#
# Media policy (README, docs/packaging.md):
#   * the data is copied INTO THE EMULATOR'S HDD ONLY -- never into this repo,
#     never into a release.  --src defaults to this checkout's vendor/AC (the
#     pristine upstream clone, which carries config/ + packages/), and the
#     destination is derived from $RPCS3_EMU_DIR, outside the working tree;
#   * the script refuses to copy if the destination would land inside the repo;
#   * no game file is ever added to git (nothing under build-ps3-logs/ either:
#     what is written there is logs and PNGs of our own client).
#
# What lands where
# ----------------
#   <RPCS3>/dev_hdd0/game/<title>/USRDIR/config/      <- <src>/config
#   <RPCS3>/dev_hdd0/game/<title>/USRDIR/packages/    <- <src>/packages
#   <RPCS3>/dev_hdd0/game/<title>/USRDIR/bot/         <- <src>/bot  (names, waypoints)
#   <RPCS3>/dev_hdd0/game/<title>/USRDIR/EBOOT.BIN    <- build/out/ps3client/ac_client.self
#   <RPCS3>/dev_hdd0/game/<title>/USRDIR/{profile,logs,screenshots}/   (empty)
#
# Startup settings
# ----------------
# Unless --no-cfg is given the script appends (and keeps up to date) a marked
# block to <USRDIR>/config/autoexec.cfg:
#
#     // ac-ps3 rpcs3-stage-data: client startup settings
#     dynshadow 0
#     fpsrange 30 200
#
# `dynshadow 0` is not cosmetic: with dynamic model shadows on (AC's default is
# 40), preload_playermodels()/preload_entmodels() call genshadows() ->
# genshadow() -> glReadPixels(GL_RED) once per animation frame per model, and
# that readback stalls the client under RPCS3 during "init: models" (W5-B,
# build-ps3-logs/w5b/; the guest stops issuing syscalls after the 4th readback).
# With the setting off the client boots to the map and renders. A real fix
# belongs to the ps3gl/rendermodel owner -- docs/renderer-integration.md §11.
#
# `fpsrange 30 200` (W8-M) is the client's *dynamic LOD budget*, not a vanity
# setting.  AC computes `changelod = fps/highfps` (src/main.cpp:1859) and feeds
# it to render_world(), which picks the mip level of the cube tree: with AC's
# shipped default of `highfps 40`, the client measures far more than 40 fps on
# the console and changelod climbs 1.0 -> 6.25, dropping the world from 9 376
# rendered cubes to 2 062 (measured, build-ps3-logs/w8l/REPORT.md §5).  On a
# real console the same thing happens, so the staged default raises the ceiling
# to 200 fps: changelod stays at 1.0 and the whole map is submitted.  The
# 30-fps floor is left at AC's default (it only *raises* detail under load).
#
# `--map NAME` makes the startup map reproducible, reversible with
# --restore-maps: it moves the other packages/maps/official/*.cgz to
# packages/maps/official.off/, so rndmapname() (src/main.cpp:1206) has exactly
# one candidate left and the client loads NAME when it connects to its own local
# server.  There is no `map` cubescript command in AC 1.3.0.2 to write into a
# startup cfg -- upstream registers none (grep the tree), and `--loadmap=<map>`
# is an argv switch the .lnk launcher cannot pass to an installed game -- so the
# map list is the only file-based lever the client offers.
#
# Environment overrides:
#   RPCS3_EMU_DIR   RPCS3 install (default %USERPROFILE%\Downloads\rspc3)
#
# Exit code: 0 = staged (or restored), 1 = a check failed, 2 = bad usage.
set -uo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/.." && pwd)"

usage() {
  sed -n '2,48p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

title="ACPS30001"          # the client (docs/packaging.md §2)
src="$root/vendor/AC"
map=""
copy_self=1
force=0
dry=0
restore=0
startup_cfg=1

while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help)      usage 0 ;;
    --title)        title="${2:-}"; shift ;;
    --title=*)      title="${1#--title=}" ;;
    --src)          src="${2:-}"; shift ;;
    --src=*)        src="${1#--src=}" ;;
    --map)          map="${2:-}"; shift ;;
    --map=*)        map="${1#--map=}" ;;
    --no-self)      copy_self=0 ;;
    --no-cfg)       startup_cfg=0 ;;
    --force)        force=1 ;;
    --dry-run)      dry=1 ;;
    --restore-maps) restore=1 ;;
    *) echo "error: unknown argument '$1' (try -h)" >&2; exit 2 ;;
  esac
  shift
done

emu="${RPCS3_EMU_DIR:-$(cygpath -w "$HOME")\\Downloads\\rspc3}"
emu_unix="$(cygpath -u "$emu" 2>/dev/null || printf '%s' "$emu")"
game="$emu_unix/dev_hdd0/game/$title"
usrdir="$game/USRDIR"

[ -d "$emu_unix" ] || { echo "error: no RPCS3 install at $emu_unix" >&2; exit 1; }

CFG_MARK='// ac-ps3 rpcs3-stage-data: client startup settings'

do_one() { # do_one <description>: print, then run unless --dry-run
  local what="$1"; shift
  if [ "$dry" = 1 ]; then printf '    would %s\n' "$what"; else "$@"; printf '    %s\n' "$what"; fi
}

# drop_cfg_block <file> -- remove our marked startup-settings block, which is
# always the *last* thing in the file (it is only ever appended).
#
# sed is not used here on purpose: CFG_MARK starts with "//", and building a sed
# script out of it needs "//" escaped, which bash's ${var//pat/rep} does not do
# the way it looks like it does ("sed: -e expression #1, char 3: unknown command
# `/'" and, worse, silently kept every old block, so autoexec.cfg grew a new
# `dynshadow 0` group on every stage run -- W7-B).
drop_cfg_block() {
  local f="$1" n
  [ -f "$f" ] || return 0
  grep -qF "$CFG_MARK" "$f" || return 0
  n=$(grep -nF "$CFG_MARK" "$f" | head -1 | cut -d: -f1)
  head -n "$((n - 1))" "$f" > "$f.w7b-tmp" && mv -f "$f.w7b-tmp" "$f"
}

# ---------------------------------------------------------------------------
# --restore-maps: only undo the --map pruning
# ---------------------------------------------------------------------------
if [ "$restore" = 1 ]; then
  off="$usrdir/packages/maps/official.off"
  echo "=== rpcs3-stage-data.sh --restore-maps ==="

  cfg="$usrdir/config/autoexec.cfg"
  if [ -f "$cfg" ] && grep -qF "$CFG_MARK" "$cfg"; then
    drop_cfg_block "$cfg"
    echo "  dropped the startup-settings block from config/autoexec.cfg"
  fi

  if [ ! -d "$off" ]; then
    echo "  no parked maps (no $off)"
    exit 0
  fi
  n=0
  for f in "$off"/*.cgz; do
    [ -f "$f" ] || continue
    do_one "move back maps/official/$(basename "$f")" mv -f "$f" "$usrdir/packages/maps/official/"
    n=$((n + 1))
  done
  rmdir "$off" 2>/dev/null || true
  echo "  restored $n map(s)"
  exit 0
fi

echo "=== rpcs3-stage-data.sh $(date -u '+%Y-%m-%dT%H:%M:%SZ') ==="
echo "  emulator : $emu_unix"
echo "  title    : $title"
echo "  dest     : $usrdir"
echo "  source   : $src"
echo "  map      : ${map:-<none: the client boots into a random official map>}"

# ---------------------------------------------------------------------------
# checks
# ---------------------------------------------------------------------------
[ -d "$src/config" ]   || { echo "error: $src/config is missing (--src <AC 1.3.0.2 install>)" >&2; exit 1; }
[ -d "$src/packages" ] || { echo "error: $src/packages is missing (--src <AC 1.3.0.2 install>)" >&2; exit 1; }

case "$usrdir/" in
  "$root"/*) echo "error: refusing to write game data inside the repo ($usrdir)" >&2; exit 1 ;;
esac

# ---------------------------------------------------------------------------
# stage
# ---------------------------------------------------------------------------
do_one "create $usrdir" mkdir -p "$usrdir"
do_one "create profile/ logs/ screenshots/" mkdir -p "$usrdir/profile" "$usrdir/logs" "$usrdir/screenshots"

if [ -d "$usrdir/config" ] && [ -d "$usrdir/packages" ] && [ "$force" = 0 ]; then
  echo "    config/ + packages/ already present (use --force to refresh)"
else
  do_one "copy config/"   cp -rf "$src/config"   "$usrdir/"
  do_one "copy packages/" cp -rf "$src/packages" "$usrdir/"
fi

# bot/ (W7-B): bot_names.txt, bot_teams.txt, bot_skill.cfg and waypoints/*.wpt.
# It is game data like config/ and packages/, and the client only finds it at the
# AC root, so without it an offline bot match runs with nameless bots that have no
# waypoints to walk ("Warning: Couldn't load bot names file", "Waypoint file
# bot/waypoints/ac_desert.wpt does not exist", every bot called "Bot").  Copied
# into the emulator's HDD only, never into the repo -- same policy as the rest.
if [ -d "$src/bot" ]; then
  if [ -d "$usrdir/bot" ] && [ "$force" = 0 ]; then
    echo "    bot/ already present (use --force to refresh)"
  else
    do_one "copy bot/ (names, teams, skills, waypoints)" cp -rf "$src/bot" "$usrdir/"
  fi
else
  echo "    warning: $src/bot is missing -- offline bots will be nameless and static"
fi

if [ "$copy_self" = 1 ]; then
  self="$root/build/out/ps3client/ac_client.self"
  if [ -f "$self" ]; then
    do_one "copy ac_client.self -> EBOOT.BIN" cp -f "$self" "$usrdir/EBOOT.BIN"
  else
    echo "    warning: $self does not exist (make -f build/Makefile.ps3client all)"
  fi
fi

# ---------------------------------------------------------------------------
# --map: leave one candidate for rndmapname()
# ---------------------------------------------------------------------------
if [ -n "$map" ]; then
  off="$usrdir/packages/maps/official.off"
  do_one "create packages/maps/official.off/" mkdir -p "$off"
  # A previous --map run may have parked the map this run asks for: bring it back
  # before parking everything else, so switching maps works without --restore.
  if [ -f "$off/$map.cgz" ] && [ ! -f "$usrdir/packages/maps/official/$map.cgz" ]; then
    do_one "unpark maps/official.off/$map.cgz" mv -f "$off/$map.cgz" "$usrdir/packages/maps/official/"
  fi
  moved=0
  for f in "$usrdir"/packages/maps/official/*.cgz; do
    [ -f "$f" ] || continue
    [ "$(basename "$f")" = "$map.cgz" ] && continue
    do_one "park maps/official/$(basename "$f")" mv -f "$f" "$off/"
    moved=$((moved + 1))
  done
  if [ ! -f "$usrdir/packages/maps/official/$map.cgz" ]; then
    echo "    error: $usrdir/packages/maps/official/$map.cgz does not exist" >&2
    exit 1
  fi
  echo "    $map is the only official map left ($moved parked; --restore-maps undoes this)"
  echo "    (AC 1.3.0.2 has no 'map' command to put in a startup cfg; the client"
  echo "     loads one official map itself -- src/main.cpp:1206 rndmapname())"
fi

# ---------------------------------------------------------------------------
# startup settings (see "Startup settings" in the header)
# ---------------------------------------------------------------------------
if [ "$startup_cfg" = 1 ]; then
  cfg="$usrdir/config/autoexec.cfg"
  if [ "$dry" = 1 ]; then
    echo "    would (re)write the startup-settings block in $cfg: dynshadow 0, fpsrange 30 200"
  else
    [ -f "$cfg" ] || : > "$cfg"
    if grep -qF "$CFG_MARK" "$cfg"; then
      drop_cfg_block "$cfg"
    fi
    {
      printf '%s
' "$CFG_MARK"
      printf 'dynshadow 0\n'
      printf 'fpsrange 30 200\n'
    } >> "$cfg"
    echo "    startup cfg: dynshadow 0, fpsrange 30 200  ($cfg)"
  fi
fi

echo
if [ "$dry" = 1 ]; then
  echo "  --dry-run: nothing was copied."
  exit 0
fi
echo "  staged.  Boot it:"
echo "    scripts/rpcs3-shot.sh /dev_hdd0/game/$title 3 420 build-ps3-logs/rpcs3-runs/w5b-shots"
echo "  (or scripts/rpcs3-run.sh /dev_hdd0/game/$title 420 <outdir> for a plain run)"
du -sh "$usrdir" 2>/dev/null | sed 's/^/  size: /'
exit 0
