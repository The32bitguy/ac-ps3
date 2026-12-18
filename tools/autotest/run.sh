#!/usr/bin/env bash
# tools/autotest/run.sh <round> [seconds] [label]
# One automated hardware run (docs/console-test-loop.md):
#   install build-ps3-logs/w8p/<round>/stage/.../EBOOT.BIN over the console's EBOOT
#   (sha256 readback), launch the game via webMAN, let the autostart botmatch run
#   for <seconds>, fetch the boot log, exit to the XMB.
# Output: build-ps3-logs/autotest/<round>[-label]/run.log (this session only).
# CFG="mdlmerge=0 spuray=0" appends those lines to /dev_hdd0/tmp/acps3-dbg.cfg for this run
# only: the console's cfg is backed up first, readback-checked, and put back afterwards.
# ACCMD="waterreflect 0" runs those game commands at start-up for this run only (an extra
# autostart file); the player's profile/config/saved.cfg is backed up and put back after.
# CLK="700|925" sets the RSX core|VRAM clocks with webMAN /gpuclock.ps3 before launch (stock is
# "500|650"); the clocks are read back from /gpuclock.ps3 before launch and again 60 s in, and
# both readings go into steps.txt.  webMAN also shows an on-screen notification when the
# clocks change: look at OBS to double-check.
# ACMAP=ac_aqueous plays that map instead of ac_africa (the console script is swapped for this
# run and put back after; summarise.py then reports that map).
set -u
R=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
# Console address and MAC are machine-specific: put them in the git-ignored local.env
# at the repo root (see local.env.example), or pass PS3_IP / PS3_MAC in the environment.
[ -f "$R/local.env" ] && . "$R/local.env"
IP=${PS3_IP:-192.168.0.2}
# 2026-12-18: on the ICS ethernet link the PS3 takes a new DHCP address at every game start and exit.
# find_ip keeps the last address if webMAN answers there, else tries every address Windows has for the
# console's MAC (arp -a), else the ones it saw before.  Called before every step that talks to it.
PS3_MAC=${PS3_MAC:-}
find_ip() {
  local t c
  for t in 1 2 3 4 5 6 7 8 9 10 11 12; do
    curl -s --max-time 4 -o /dev/null "http://$IP/" && return 0
    for c in $([ -n "$PS3_MAC" ] && arp -a 2>/dev/null | grep -i "$PS3_MAC" | awk '{print $1}'); do
      if curl -s --max-time 4 -o /dev/null "http://$c/"; then
        [ "$c" != "$IP" ] && echo "[$(date +%H:%M:%S)] console address now $c (was $IP)" | tee -a "$OUT/steps.txt" >&2
        IP=$c; return 0
      fi
    done
    sleep 10
  done
  return 1
}
ROUND=$1; SECS=${2:-240}; LABEL=${3:-}
OUT=$R/build-ps3-logs/autotest/$ROUND${LABEL:+-$LABEL}
EBOOT=$R/build-ps3-logs/w8p/$ROUND/stage/ACPS30001/USRDIR/EBOOT.BIN
seturls() {
  GAME=ftp://$IP/dev_hdd0/game/ACPS30001/USRDIR
  CFGURL=ftp://$IP/dev_hdd0/tmp/acps3-dbg.cfg
  XURL=$GAME/config/autostart/zz_acps3_autotest_extra.cfg
  SAVURL=$GAME/profile/config/saved.cfg
  MURL=$GAME/config/autostart/zz_acps3_autotest.cfg
}
reach() { find_ip || { log "console not reachable at any known address"; exit 4; }; seturls; }
mkdir -p "$OUT"
log() { echo "[$(date +%H:%M:%S)] $*" | tee -a "$OUT/steps.txt"; }
reach

[ -f "$EBOOT" ] || { log "no $EBOOT"; exit 1; }
want=$(sha256sum "$EBOOT" | cut -d' ' -f1)
have=$(curl -s --max-time 120 "$GAME/EBOOT.BIN" | sha256sum | cut -d' ' -f1)
if [ "$have" != "$want" ]; then
  log "uploading $ROUND EBOOT.BIN"
  curl -s --max-time 300 -T "$EBOOT" "$GAME/EBOOT.BIN" || { log "upload failed"; exit 1; }
  have=$(curl -s --max-time 120 "$GAME/EBOOT.BIN" | sha256sum | cut -d' ' -f1)
fi
[ "$have" = "$want" ] || { log "EBOOT readback MISMATCH $have != $want"; exit 1; }
log "EBOOT readback MATCH ${want:0:16}"

if [ -n "${CFG:-}" ]; then
  curl -s --max-time 60 -o "$OUT/dbg.cfg.orig" "$CFGURL" || { log "cfg backup failed"; exit 1; }
  { cat "$OUT/dbg.cfg.orig"; for kv in $CFG; do echo "$kv"; done; } > "$OUT/dbg.cfg.run"
  curl -s --max-time 60 -T "$OUT/dbg.cfg.run" "$CFGURL" && curl -s --max-time 60 "$CFGURL" | cmp -s - "$OUT/dbg.cfg.run" \
    || { log "cfg upload/readback failed"; curl -s --max-time 60 -T "$OUT/dbg.cfg.orig" "$CFGURL"; exit 1; }
  log "cfg for this run: $CFG (readback MATCH)"
fi

if [ -n "${ACCMD:-}" ]; then
  curl -s --max-time 60 -o "$OUT/saved.cfg.orig" "$SAVURL" || { log "saved.cfg backup failed"; exit 1; }
  printf '// ACPS3 autotest, this run only\n%s\n' "$ACCMD" > "$OUT/extra.cfg"
  curl -s --max-time 60 -T "$OUT/extra.cfg" "$XURL" && curl -s --max-time 60 "$XURL" | cmp -s - "$OUT/extra.cfg" \
    || { log "extra cfg upload failed"; exit 1; }
  log "game commands for this run: $ACCMD (readback MATCH)"
fi

MAIN=$R/tools/autotest/zz_acps3_autotest.cfg
if [ -n "${ACMAP:-}" ]; then
  sed "s/ac_africa/$ACMAP/g" "$MAIN" > "$OUT/main.cfg"
  curl -s --max-time 60 -T "$OUT/main.cfg" "$MURL" && curl -s --max-time 60 "$MURL" | cmp -s - "$OUT/main.cfg" \
    || { log "map script upload failed"; exit 1; }
  log "map for this run: $ACMAP (readback MATCH)"
fi

clk() { curl -s --max-time 10 "http://$IP/gpuclock.ps3" | sed 's/<[^>]*>/\n/g' | grep -a "Mhz" | head -1 | tr -d '\r'; }
if [ -n "${CLK:-}" ]; then
  curl -s --max-time 10 -o /dev/null "http://$IP/gpuclock.ps3?$CLK"; sleep 3
fi
log "RSX clocks before launch: $(clk)"

# 2026-12-18: each run starts a fresh boot log (the old one becomes acps3-boot-prev.log), so a probe
# never downloads hundreds of MB and a game that never started cannot pass on an old session's frames.
curl -s --max-time 30 -Q "DELE /dev_hdd0/tmp/acps3-boot-prev.log" "ftp://$IP/" -o /dev/null 2>/dev/null
curl -s --max-time 30 -Q "RNFR /dev_hdd0/tmp/acps3-boot.log" -Q "RNTO /dev_hdd0/tmp/acps3-boot-prev.log" "ftp://$IP/" -o /dev/null 2>/dev/null
PRE=0
log "launch via webMAN /play.ps3?ACPS30001 (previous boot log kept as acps3-boot-prev.log)"
curl -s --max-time 20 -o /dev/null "http://$IP/play.ps3?ACPS30001"
# Health check 60 s in: a build that hangs the RSX shows up as a frame counter stuck near 0
# (r90: frame 2 forever, then a black screen).  Try to get the console back remotely.
sleep 60
reach
curl -s --max-time 300 -o "$OUT/probe.log" "ftp://$IP/dev_hdd0/tmp/acps3-boot.log"
PL=$(grep -an "ACPS3-BOOT: dbg cfg" "$OUT/probe.log" | tail -1 | cut -d: -f1)
if [ -z "$PL" ]; then
  rm -f "$OUT/probe.log"
  log "NOT STARTED: no new boot log 60 s after the launch request (webMAN may still be refreshing its game list); nothing rebooted"
  exit 3
fi
PF=$(tail -n +"$PL" "$OUT/probe.log" | grep -ao "^ACPS3-WD f=[0-9]*" | tail -1 | cut -d= -f2); rm -f "$OUT/probe.log"
if [ "${PF:-0}" -lt 300 ]; then
  log "HANG? frame counter ${PF:-none} after 60 s: exit to XMB, then hard reboot if needed"
  curl -s --max-time 20 -o /dev/null "http://$IP/xmb.ps3\$exit"; sleep 20
  curl -s --max-time 20 -o /dev/null "http://$IP/reboot.ps3?hard" && log "reboot sent"
  exit 2
fi
log "alive: frame $PF at 60 s; RSX clocks in game: $(clk); running $((SECS-60))s more"
sleep $((SECS-60))

log "fetch boot log"
reach
curl -s --max-time 1500 -o "$OUT/boot-all.log" "ftp://$IP/dev_hdd0/tmp/acps3-boot.log"
L=$(grep -an "ACPS3-BOOT: dbg cfg" "$OUT/boot-all.log" | tail -1 | cut -d: -f1)
tail -n +"$L" "$OUT/boot-all.log" > "$OUT/run.log"; rm -f "$OUT/boot-all.log"
log "session: $(head -1 "$OUT/run.log" | grep -o 'widx.*')"

log "exit to XMB"
curl -s --max-time 20 -o /dev/null "http://$IP/xmb.ps3\$exit"
sleep 15
reach
if [ -n "${ACMAP:-}" ]; then
  curl -s --max-time 60 -T "$MAIN" "$MURL" && curl -s --max-time 60 "$MURL" | cmp -s - "$MAIN" \
    && log "map script restored (readback MATCH)" || log "map script restore FAILED"
fi
if [ -n "${ACCMD:-}" ]; then
  curl -s --max-time 60 -Q "DELE /dev_hdd0/game/ACPS30001/USRDIR/config/autostart/zz_acps3_autotest_extra.cfg" "ftp://$IP/" -o /dev/null
  curl -s --max-time 60 -T "$OUT/saved.cfg.orig" "$SAVURL" && curl -s --max-time 60 "$SAVURL" | cmp -s - "$OUT/saved.cfg.orig" \
    && log "extra cfg removed, saved.cfg restored (readback MATCH)" || log "saved.cfg restore FAILED: put $OUT/saved.cfg.orig back"
fi
if [ -n "${CFG:-}" ]; then
  curl -s --max-time 60 -T "$OUT/dbg.cfg.orig" "$CFGURL" && curl -s --max-time 60 "$CFGURL" | cmp -s - "$OUT/dbg.cfg.orig" \
    && log "cfg restored (readback MATCH)" || log "cfg restore FAILED: put $OUT/dbg.cfg.orig back"
fi
$(command -v python3 || command -v python) "$R/tools/autotest/summarise.py" "$OUT/run.log" "${ACMAP:-ac_africa}" | tee "$OUT/summary.txt"
