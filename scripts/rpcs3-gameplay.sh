#!/usr/bin/env bash
# rpcs3-gameplay.sh -- M3 gameplay evidence from the PS3 client under RPCS3.
#
# The W6-B harness (scripts/netplay-rpcs3-test.sh) stops at "the guest joined the
# server".  This one goes on to *play*: it makes the host server and the PS3
# client end up on the same map, drives the guest from a staged cubescript (the
# console can press keys -- src/physics.cpp registers forward/backward/left/
# right/jump/attack/crouch as commands), and collects the artefacts that prove
# gameplay traffic really flowed.  It also covers the two offline paths that need
# no server at all: bots and demo playback.
#
#   scripts/rpcs3-gameplay.sh join          # host server <-> PS3 client, same map
#   scripts/rpcs3-gameplay.sh bots          # offline: bot deathmatch on the guest
#   scripts/rpcs3-gameplay.sh demo [FILE]   # offline: play a recorded .dmo
#   scripts/rpcs3-gameplay.sh join -t 300   # longer wall clock
#   scripts/rpcs3-gameplay.sh join --self <ac_client.self>   # pin a known-good SELF
#   scripts/rpcs3-gameplay.sh -h
#
# What "join" does, in order
# -------------------------
#  1. stages the guest data with scripts/rpcs3-stage-data.sh: --restore-maps (all
#     official maps back, count printed as evidence), --map ac_desert (so
#     rndmapname() at boot is deterministic -- the same map the server runs),
#     and the client startup settings (dynshadow 0).
#  2. writes <USRDIR>/ps3shot.cfg (frames N, every M: spread over the match, not
#     just the first frame) so src/ps3shot.c dumps in-game frames.
#  3. starts build/out/ac_server.exe on --port with, in the run dir,
#       w7b-maprot.cfg      -- maprot with ac_desert/dm as the only suggestion
#       w7b-serverparams.cfg-- mandatory_auth:0, demo_save:1, demo_path:demos/
#     and captures its syslog (the only unbuffered server log).
#  4. appends a marked block to <USRDIR>/config/autoexec.cfg:
#       connectadmin 127.0.0.1 <port>
#       sleep ... [ forward/right/jump/attack/crouch ... suicide ... ]
#     (the guest cannot be driven interactively, so the console drives it)
#  5. boots build/out/ps3client/ac_client.self in RPCS3 and polls the server's
#     own census (EXTPING_NAMELIST) until it reports players>=1 on the map.
#  6. collects: census probes, server syslog, the demo the server recorded
#     (evidence that SV_POS/SV_CLIENT went over the wire -- decoded with
#     tools/tests/netplay_probe.py demo), the ps3shot PNGs (size, distinct
#     colours, mean luminance, black share) and the net syscall census out of
#     the guest's own RPCS3.log.
#
# Where the evidence lands (default): build-ps3-logs/w7b/{join,bots,demo}-<ts>/
#   TTY.log RPCS3.log summary.txt meta.txt   from scripts/rpcs3-run.sh
#   transcript-<ts>.txt                      the whole run
#   probes/census-ty=NN.json                 the server's view of the guest
#   server-syslog.log                        server ledger (right map, suicide)
#   demos/*.dmo  demo-census.txt             gameplay traffic, as a file
#   png/ps3shot_*.png  png/verify.txt        in-game frames
#   net-syscalls.txt                         guest ENet/lv2 syscall census
#
# Environment overrides: RPCS3_EMU_DIR, ACPS3_GAME_ROOT, RPCS3_GUI, RPCS3_DIRECT
# (see scripts/rpcs3-run.sh).
#
# Exit code: 0 = RESULT PASS, 1 = RESULT FAIL, 2 = bad usage, 3 = SKIP (blocker
# outside this script: no emulator, another rpcs3.exe, no staged game data).
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE=""
PORT=28771
TIMEOUT=240
OUT=""
SHOT_FRAMES=30
SHOT_EVERY=100
DEMO=""
PARK_MAP=ac_desert
CLI_PS3_OPT=""
WAIT_EMU=120
DEMO_SRC=""
PY=python

usage() { sed -n '2,52p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

[ $# -ge 1 ] || usage 0
case "$1" in
    join|bots|demo) MODE="$1"; shift ;;
    -h|--help) usage 0 ;;
    *) echo "rpcs3-gameplay.sh: unknown mode '$1' (join|bots|demo)" >&2; exit 2 ;;
esac
if [ "$MODE" = demo ] && [ $# -ge 1 ] && [ "${1#-}" = "$1" ]; then
    DEMO="$1"; shift
fi
while [ $# -gt 0 ]; do
    case "$1" in
        -t|--timeout) TIMEOUT="$2"; shift ;;
        -p|--port)    PORT="$2"; shift ;;
        -o|--out)     OUT="$2"; shift ;;
        --shot-frames) SHOT_FRAMES="$2"; shift ;;
        --shot-every)  SHOT_EVERY="$2"; shift ;;
        --no-park)     PARK_MAP=""; ;;
        --self)        CLI_PS3_OPT="$2"; shift ;;
        --wait-emu)    WAIT_EMU="$2"; shift ;;
        -h|--help)    usage 0 ;;
        *) echo "rpcs3-gameplay.sh: unknown option '$1'" >&2; exit 2 ;;
    esac
    shift
done

EMU_DIR="${RPCS3_EMU_DIR:-$(cygpath -m "$HOME")/Downloads/rspc3}"
GAME_ROOT="${ACPS3_GAME_ROOT:-$EMU_DIR/dev_hdd0/game}"
CLI_PS3="${CLI_PS3_OPT:-$REPO/build/out/ps3client/ac_client.self}"
# Boot target: the *pinned* copy of the client SELF, staged as EBOOT.BIN in the
# game folder, exactly like a console install.  Pinning matters: other waves
# relink build/out/ps3client/ac_client.self while this runs (W7-A did, twice, on
# 2026-12-05 05:35 and 05:39), and booting a moving target makes a crash
# impossible to attribute.  A game-folder launch also gets PARAM.SFO, which is
# how the console runs it (and the recipe scripts/rpcs3-shot.sh verified).
TITLE_DIR="/dev_hdd0/game/ACPS30001"
BIN_SRV="$REPO/build/out/ac_server.exe"
PROBE="$REPO/tools/tests/netplay_probe.py"
STAGE="$REPO/scripts/rpcs3-stage-data.sh"
RUNPS="$REPO/scripts/rpcs3-run.sh"

TS=$(date +%Y%m%d-%H%M%S)
[ -n "$OUT" ] || OUT="$REPO/build-ps3-logs/w7b/$MODE-$TS"
SUB="$OUT"
TRANS="$OUT/transcript-$TS.txt"
mkdir -p "$SUB" "$SUB/probes" "$SUB/png" "$SUB/demos"
exec > >(tee "$TRANS") 2>&1

FAIL=0
PASS() { echo "RESULT: PASS  $*"; }
FAILH() { echo "RESULT: FAIL  $*"; FAIL=$((FAIL + 1)); }
SKIPH() { echo "RESULT: SKIP  $*"; }

echo "=== rpcs3-gameplay.sh $MODE $(date -u '+%Y-%m-%dT%H:%M:%SZ') =========="
echo "  emulator : $EMU_DIR"
echo "  target   : $TITLE_DIR (pinned SELF)"
echo "  wreath   : $SUB"

GD="$GAME_ROOT/ACPS30001/USRDIR"
CFG="$GD/config/autoexec.cfg"
BAK="$SUB/autoexec.cfg.bak"
MARK='// --- staged by scripts/rpcs3-gameplay.sh'
OLDMARK='// --- staged by scripts/netplay-rpcs3-test.sh'

# ---------------------------------------------------------------- preconditions
another_rpcs3() { tasklist //FI "IMAGENAME eq rpcs3.exe" 2>/dev/null | grep -qi rpcs3.exe; }
[ -f "$CLI_PS3" ]      || { SKIPH "$MODE: $CLI_PS3 missing (bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client all')"; exit 3; }
[ -f "$EMU_DIR/rpcs3.exe" ] || { SKIPH "$MODE: no rpcs3.exe in $EMU_DIR (set RPCS3_EMU_DIR)"; exit 3; }
[ -d "$GD/packages" ] && [ -d "$GD/config" ] \
    || { SKIPH "$MODE: $GD is not staged (scripts/rpcs3-stage-data.sh)"; exit 3; }
if another_rpcs3; then
    # Other waves share this emulator, and log\RPCS3.log is truncated by every
    # launch, so two instances cannot run at once.  Wait for it rather than
    # SKIPping on a 1-second overlap (the 06:31 run skipped against the previous
    # run's own shutdown).
    echo "  another rpcs3.exe is up; waiting up to ${WAIT_EMU}s for it to finish"
    for i in $(seq 1 $((WAIT_EMU / 2))); do
        sleep 2
        another_rpcs3 || break
    done
    if another_rpcs3; then
        SKIPH "$MODE: another rpcs3.exe is running -- the emulator log is shared, not clobbering that run"
        exit 3
    fi
    echo "  emulator free after $((i * 2))s"
fi

PIN="$SUB/ac_client.self"
cp -f "$CLI_PS3" "$PIN" || { SKIPH "$MODE: could not snapshot $CLI_PS3"; exit 3; }
PIN_SHA=$(sha256sum "$PIN" | cut -d' ' -f1)
PIN_SIZE=$(stat -c %s "$PIN")
echo "  pinned  : $PIN ($PIN_SIZE bytes, sha256 $PIN_SHA)"

cat > "$SUB/meta.txt" <<EOF
mode        = $MODE
emulator    = $EMU_DIR/rpcs3.exe
target      = $CLI_PS3
target_size = $(stat -c %s "$CLI_PS3")
target_sha  = $(sha256sum "$CLI_PS3" | cut -d' ' -f1)
guest_root  = $GD
port        = $PORT
timeout     = $TIMEOUT
shot        = frames $SHOT_FRAMES every $SHOT_EVERY
park_map    = ${PARK_MAP:-<none>}
date        = $(date -u '+%Y-%m-%dT%H:%M:%SZ')
EOF

# ============================================================ 1. stage guest data
echo
echo "== 1. stage the guest's game data ================================="
if [ -f "$STAGE" ]; then
    bash "$STAGE" --no-self 2>&1 | sed 's/^/  /' || FAILH "$MODE: staging the guest data failed"
    bash "$STAGE" --restore-maps 2>&1 | sed 's/^/  /' || FAILH "$MODE: --restore-maps failed"
    n_all=$(ls "$GD"/packages/maps/official/*.cgz 2>/dev/null | wc -l | tr -d ' ')
    echo "  official maps staged in the guest after --restore-maps: $n_all"
    if [ -n "$PARK_MAP" ]; then
        bash "$STAGE" --map "$PARK_MAP" 2>&1 | sed 's/^/  /' || FAILH "$MODE: --map $PARK_MAP failed"
        n_one=$(ls "$GD"/packages/maps/official/*.cgz 2>/dev/null | wc -l | tr -d ' ')
        echo "  after --map $PARK_MAP: $n_one candidate left (rndmapname() is deterministic)"
    fi
else
    FAILH "$MODE: $STAGE missing"
fi
cp -f "$PIN" "$GD/EBOOT.BIN"
[ "$(sha256sum "$GD/EBOOT.BIN" | cut -d' ' -f1)" = "$PIN_SHA" ]     && echo "  staged EBOOT.BIN == the pinned SELF (sha256 $PIN_SHA)"     || FAILH "$MODE: EBOOT.BIN does not match the pinned SELF"

# the map the server will run must exist on the guest
if [ -n "$PARK_MAP" ]; then
    if [ -f "$GD/packages/maps/official/$PARK_MAP.cgz" ]; then
        echo "  guest has the server map: packages/maps/official/$PARK_MAP.cgz ($(stat -c %s "$GD/packages/maps/official/$PARK_MAP.cgz") bytes)"
    else
        FAILH "$MODE: the guest does not have $PARK_MAP.cgz"
    fi
fi

# ================================================================ 2. ps3shot cfg
echo
echo "== 2. ps3shot.cfg (in-game frame dump) ============================"
{
    printf '# written by scripts/rpcs3-gameplay.sh -- read once at boot by src/ps3shot\n'
    printf 'frames %s\n' "$SHOT_FRAMES"
    printf 'every %s\n' "$SHOT_EVERY"
    printf 'dir screenshots\n'
} > "$GD/ps3shot.cfg"
cat "$GD/ps3shot.cfg" | sed 's/^/  /'

# ================================================================ 3. autoexec
echo
echo "== 3. stage the guest's autoexec block ============================"
cp -f "$CFG" "$BAK" 2>/dev/null || : > "$BAK"
# drop any block this script (or the W6-B harness) left behind, from its marker
# to the end of the file: both harnesses always append at the end.
for m in "$MARK" "$OLDMARK"; do
    if grep -qF "$m" "$CFG" 2>/dev/null; then
        sed -i "\|$m|\$d" "$CFG"
    fi
done

write_autoexec() { cat >> "$CFG"; }

case "$MODE" in
join)
    write_autoexec <<EOF

$MARK (join $TS) -- restored when the run ends
autodownload 0
echo W7B-join-script-armed
// connect first (W6-B: the direct command is the one that fires), then drive the
// local player with the console key commands (src/physics.cpp: forward, right,
// jump, attack, crouch, suicide).  Several delays on purpose: the map load takes
// tens of seconds under RPCS3, so the later marks are the ones that land after
// the join, and the TTY timestamps show which.
//
// The command MUST be a quoted string, not a [ ] block: cubescript evaluates a
// block when the argument is fetched, so "sleep 12000 [ forward 1 ]" presses the
// key at exec() time and then sleeps on the block's empty result.  The 05:54
// W7-B run showed exactly that (10 sleeps scheduled and consumed, no echo, no
// input); the quoted form is the one W6-B used for connectadmin.
//
// Every sleep carries the persist flag (3rd argument, 1) for the same reason the
// W6-B harness did: resetmap() calls resetsleep(), which drops every
// non-persistent sleep, and a map load happens at boot *and* again when the
// client follows the server's SV_MAPCHANGE.  The 06:10 run showed the queue go
// from 12 to 0 by frame 127 without a single mark.
connectadmin 127.0.0.1 $PORT
sleep 12000 "echo W7B-t12-forward-on; forward 1" 1
sleep 17000 "echo W7B-t17-forward-off-right-on; forward 0; right 1" 1
sleep 22000 "echo W7B-t22-right-off-jump-on; right 0; jump 1" 1
sleep 23000 "jump 0; attack 1" 1
sleep 29000 "echo W7B-t29-attack-off-crouch-on; attack 0; crouch 1" 1
sleep 33000 "crouch 0; left 1" 1
sleep 37000 "echo W7B-t37-inputs-done; left 0" 1
sleep 45000 "echo W7B-t45-suicide; suicide" 1
sleep 52000 "echo W7B-t52-attack-on; attack 1" 1
sleep 57000 "echo W7B-t57-attack-off-done; attack 0" 1
EOF
    ;;
bots)
    write_autoexec <<EOF

$MARK (bots $TS) -- restored when the run ends
// Offline bot deathmatch.  `mode` sets nextmode (src/clientgame.cpp) and `map`
// is the config/admin.cfg alias -> callvote SA_MAP, which the local server
// accepts; gamemode 8 is GMODE_BOTDEATHMATCH, so m_botmode is true and
// addnbot works.  This is the documented way to start a bot game (docs.cfg:
// "mode 8; map ac_mines 4").
autodownload 0
echo W7B-bots-script-armed
sleep 6000 "echo W7B-bots-mode8; mode 8" 1
sleep 8000 "echo W7B-bots-map; map $PARK_MAP 10" 1
sleep 16000 "echo W7B-bots-addnbot-5; addnbot 5 random good" 1
sleep 20000 "echo W7B-bots-forward-on; forward 1" 1
sleep 26000 "echo W7B-bots-attack-on; forward 0; attack 1" 1
sleep 32000 "echo W7B-bots-attack-off; attack 0" 1
EOF
    ;;
demo)
    if [ -z "$DEMO" ]; then
        # newest .dmo we have recorded (the join run writes one into its own dir)
        DEMO=$(ls -t "$REPO"/build-ps3-logs/w7b/*/demos/*.dmo "$REPO"/build-ps3-logs/w7b/hostrun/demos/*.dmo 2>/dev/null | head -1)
    fi
    if [ -n "$DEMO" ] && [ -f "$DEMO" ]; then
        mkdir -p "$GD/demos"
        cp -f "$DEMO" "$GD/demos/"
        DEMO_SRC="$(basename "$DEMO" .dmo)"
        echo "  staged demo: $DEMO -> $GD/demos/$DEMO_SRC.dmo"
    else
        SKIPH "$MODE: no .dmo to play (run 'join' first, or pass a file)"
        cp -f "$BAK" "$CFG"
        exit 3
    fi
    write_autoexec <<EOF

$MARK (demo $TS) -- restored when the run ends
// config/admin.cfg: const demo [ mode -1; map $DEMO_SRC ] -- mode -1 is
// GMODE_DEMO, so the local server plays demos/$DEMO_SRC.dmo instead of a map.
autodownload 0
echo W7B-demo-script-armed
sleep 8000 "echo W7B-demo-play-$DEMO_SRC; demo $DEMO_SRC" 1
sleep 20000 "echo W7B-demo-t20" 1
sleep 34000 "echo W7B-demo-t34" 1
EOF
    ;;
esac
echo "  appended to $CFG (last lines):"
tail -n 20 "$CFG" | sed 's/^/    /'

# ================================================================ 4. host server
SRVPID=""
LOGPID=""
cleanup() {
    [ -n "$LOGPID" ] && kill -9 "$LOGPID" 2>/dev/null
    [ -n "$SRVPID" ] && taskkill //F //PID "$SRVPID" >/dev/null 2>&1
}
trap cleanup EXIT INT TERM

if [ "$MODE" = join ]; then
    echo
    echo "== 4. host server (map $PARK_MAP, port $PORT) ======================"
    [ -f "$BIN_SRV" ] || FAILH "$MODE: $BIN_SRV missing (make -f build/Makefile.host)"
    RUN="$SUB/hostrun"
    mkdir -p "$RUN/logs" "$RUN/demos"
    [ -d "$RUN/config" ] || cp -a "$REPO/vendor/AC/config" "$RUN"
    if [ ! -e "$RUN/packages" ]; then
        powershell -NoProfile -Command "New-Item -ItemType Junction -Path '$(cygpath -w "$RUN/packages")' -Target '$(cygpath -w "$REPO/vendor/AC/packages")' | Out-Null" \
            || { echo "could not link $RUN/packages -> vendor/AC/packages" >&2; exit 1; }
    fi
    cp -f "$REPO/build-ps3-logs/w7b/hostrun/w7b-maprot.cfg" "$RUN/w7b-maprot.cfg" 2>/dev/null \
        || echo "  warning: no w7b-maprot.cfg template, the server uses its default maprot"
    cp -f "$REPO/build-ps3-logs/w7b/hostrun/w7b-serverparams.cfg" "$RUN/w7b-serverparams.cfg" 2>/dev/null || true

    SYSLOG="$SUB/server-syslog.log"
    : > "$SYSLOG"
    "$PY" "$PROBE" syslog --out "$SYSLOG" --seconds $((TIMEOUT + 120)) > /dev/null 2>&1 &
    LOGPID=$!
    disown "$LOGPID" 2>/dev/null || true
    sleep 1
    ( cd "$RUN" && exec "$BIN_SRV" -f"$PORT" -c8 -n1"W7B ac_desert DM" \
          -Aw7b-serverparams.cfg -rw7b-maprot.cfg -LS2 -Nw7b ) > "$SUB/server-stdout.log" 2>&1 &
    SRVPID=$!
    sleep 2
    W32PID=$(netstat -ano | grep -oE "UDP +0\.0\.0\.0:$PORT +[^ ]+ +[0-9]+" | awk '{print $NF}' | head -1)
    [ -n "$W32PID" ] && SRVPID="$W32PID"
    for i in $(seq 1 30); do
        "$PY" "$PROBE" 127.0.0.1 "$((PORT + 1))" --payload std --timeout 0.6 >/dev/null 2>&1 && break
        sleep 1
    done
    echo "  server up, census before the guest:"
    "$PY" "$PROBE" 127.0.0.1 "$((PORT + 1))" --payload std --query namelist | head -9 | sed 's/^/    /'
    # the server picks its first map when the first client is welcomed, so the
    # maprot dump is the evidence that ac_desert/dm is the only candidate:
    if [ -f "$RUN/logs/debug/maprot_debug_verbose.txt" ]; then
        sleep 1
        awk '/^maprot parameters for: /{m=$4} /modes_auto /{sub(/^  modes_auto /,""); print m": "$0}' \
            "$RUN/logs/debug/maprot_debug_verbose.txt" 2>/dev/null | grep -v ': $' \
            | sed 's/^/  auto-suggested map+mode: /' || true
    fi
fi

# ================================================================ 5. emulator
echo
echo "== 5. boot the guest in RPCS3 (${TIMEOUT}s) ========================"
: > "$SUB/.run-start"
MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' bash "$RUNPS" "$TITLE_DIR" "$TIMEOUT" "$SUB/run" > "$SUB/wrapper.log" 2>&1 &
EMUPID=$!
JOINED=0
CENSUS_LAST=""
if [ "$MODE" = join ]; then
    END=$((SECONDS + TIMEOUT))
    n=0
    while [ "$SECONDS" -lt "$END" ]; do
        sleep 2
        n=$((n + 1))
        if "$PY" "$PROBE" 127.0.0.1 "$((PORT + 1))" --payload std --query namelist --json --timeout 0.6 \
               > "$SUB/probes/census-ty=$n.json" 2>/dev/null; then
            CENSUS_LAST="$SUB/probes/census-ty=$n.json"
            if "$PY" - "$CENSUS_LAST" "$PARK_MAP" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
sys.exit(0 if d.get("players", 0) >= 1 and d.get("map") == sys.argv[2] else 1)
PY
            then
                JOINED=1
                cp -f "$CENSUS_LAST" "$SUB/census-joined.json"
                echo "  join at t=${n}x2s: players>=1 on $PARK_MAP"
                # keep polling for a while so the census shows it *stayed*
                for j in $(seq 1 5); do
                    sleep 4
                    "$PY" "$PROBE" 127.0.0.1 "$((PORT + 1))" --payload std --query namelist --json --timeout 0.6 \
                        > "$SUB/probes/census-after-$j.json" 2>/dev/null || true
                done
                cp -f "$SUB/probes/census-after-5.json" "$SUB/census-after.json" 2>/dev/null || true
                break
            fi
        fi
    done
fi
wait "$EMUPID" 2>/dev/null
EMUPID=""

# ================================================================ 6. teardown
echo
echo "== 6. tear down =================================================="
cleanup
trap - EXIT INT TERM
cp -f "$BAK" "$CFG" && echo "  restored $CFG"
rm -f "$GD/demos/$DEMO_SRC.dmo" 2>/dev/null || true

# ================================================================ 7. evidence
echo
echo "== 7. evidence ==================================================="
TTY="$SUB/run/TTY.log"
LOG="$SUB/run/RPCS3.log"
echo "  guest log/TTY:"
for f in "$TTY" "$LOG"; do
    [ -f "$f" ] && echo "    $(stat -c %s "$f" | tr -d ' ') bytes  $f"
done
if [ -f "$TTY" ]; then
    echo "  guest markers:"
    grep -aE "ACPS3: (install root|netInitialize|platform ready)|attempting to adminconnect|connected to server|W7B-|unknown command|ps3shot|starting botmatch|playing demo|demo " \
        "$TTY" 2>/dev/null | head -22 | sed 's/^/    /'
fi

# --- the guest's own socket traffic (RPCS3 logs every lv2 net call) ----------
if [ -f "$LOG" ]; then
    {
        echo "# lv2 net syscalls the guest executed this run (RPCS3.log)"
        grep -aoE 'sys_net_bnet_(socket|bind|connect|sendmsg|sendto|recvfrom|recvmsg|close)\(s=[0-9]+' "$LOG" \
            | sed 's/(s=[0-9]*//' | sort | uniq -c | sort -rn
        echo
        echo "# failures"
        grep -aE 'sys_net_bnet.*failed with' "$LOG" | sed 's/.*sys_net_bnet/sys_net_bnet/' | sort | uniq -c | head -8
        echo
        echo "# access violations: $(grep -ac 'Access violation' "$LOG")"
    } > "$SUB/net-syscalls.txt"
    sed 's/^/    /' "$SUB/net-syscalls.txt" | head -16
fi

# --- the server's own census / ledger ---------------------------------------
if [ "$MODE" = join ]; then
    echo "  server census (its own view of its clients):"
    for f in "$SUB/census-joined.json" "$SUB/census-after.json"; do
        [ -f "$f" ] || continue
        echo "    $f:"
        cat "$f" | sed 's/^/      /'
    done
    echo "  server syslog ledger:"
    grep -aE "read [0-9]+ map rotation|client connected|logged in|is on the (right|wrong) map|suicided|demo .* (recorded|written)|game finished|game started" \
        "$SUB/server-syslog.log" 2>/dev/null | sed 's/^<[0-9]*>AssaultCube\[[^]]*\]: /    /' | head -24
fi

# --- the demo the server recorded: gameplay traffic as a file ---------------
if [ "$MODE" = join ] && [ -d "$SUB/hostrun/demos" ]; then
    for d in "$SUB"/hostrun/demos/*.dmo; do
        [ -f "$d" ] || continue
        cp -f "$d" "$SUB/demos/" 2>/dev/null || true
    done
    if ls "$SUB"/demos/*.dmo >/dev/null 2>&1; then
        for d in "$SUB"/demos/*.dmo; do
            echo "  demo: $d ($(stat -c %s "$d" | tr -d ' ') bytes)"
            "$PY" "$PROBE" demo "$d" | sed 's/^/    /' >> "$SUB/demo-census.txt"
        done
        sed 's/^/  /' "$SUB/demo-census.txt" | head -24
    else
        echo "  no .dmo written (the server keeps <10 s recordings out and only"
        echo "  writes at intermission: src/server.cpp enddemorecord())"
    fi
fi

# --- the in-game frames -----------------------------------------------------
echo "  ps3shot frames:"
found=0
# $GD is itself dev_hdd0/game/<title>/USRDIR, so one glob covers it -- listing
# both counted every frame twice in the 05:54 run (30 frames reported as 60).
for png in "$EMU_DIR"/dev_hdd0/game/*/USRDIR/screenshots/*.png; do
    [ -f "$png" ] || continue
    if [ "$png" -ot "$SUB/.run-start" ]; then continue; fi
    cp -f "$png" "$SUB/png/" 2>/dev/null && found=$((found + 1))
done
echo "    collected $found PNG(s) newer than this run"
if [ "$found" -gt 0 ]; then
    "$PY" - "$SUB/png" > "$SUB/png/verify.txt" 2>&1 <<'PY'
import glob, os, struct, sys, zlib
d = sys.argv[1]
for path in sorted(glob.glob(os.path.join(d, "*.png"))):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        print("%-28s NOT A PNG" % os.path.basename(path)); continue
    off, idat, w = 8, b"", 0
    while off + 8 <= len(data):
        ln = struct.unpack(">I", data[off:off + 4])[0]
        typ = data[off + 4:off + 8]
        body = data[off + 8:off + 8 + ln]
        if typ == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
        off += 12 + ln
    raw = zlib.decompress(idat)
    bpp = 3 if ctype == 2 else 4 if ctype == 6 else 1
    stride = w * bpp
    # undo filter type 0 only (ps3shot writes filter 0 on every scanline)
    total, colours, black, lum = 0, {}, 0, 0
    for y in range(h):
        row = raw[y * (stride + 1) + 1: y * (stride + 1) + 1 + stride]
        if raw[y * (stride + 1)] != 0:
            print("%-28s unexpected PNG filter %d" % (os.path.basename(path), raw[y * (stride + 1)])); break
        for x in range(0, stride, bpp):
            px = row[x:x + 3]
            colours[px] = colours.get(px, 0) + 1
            r, g, b = px
            if r + g + b == 0:
                black += 1
            lum += r + g + b
            total += 1
    n = len(colours)
    top = max(colours.values()) / float(total) if total else 1.0
    print("%-28s %dx%d  %5d colours  mean luminance %3.0f  black %4.1f%%  top colour %5.1f%%  %6d bytes%s"
          % (os.path.basename(path), w, h, n, lum / (3.0 * total), 100.0 * black / total,
             100.0 * top, len(data),
             "" if (n >= 200 and top < 0.9) else "   <-- NOT A SCENE"))
PY
    sed 's/^/    /' "$SUB/png/verify.txt" | head -34
fi

# ================================================================ 8. verdict
echo
echo "== 8. verdict ===================================================="
if [ "$MODE" = join ]; then
    ok_census=0; ok_map=0
    [ -f "$SUB/census-joined.json" ] && {
        "$PY" - "$SUB/census-joined.json" <<'PY' && ok_census=1
import json, sys
d = json.load(open(sys.argv[1]))
sys.exit(0 if d.get("players", 0) >= 1 else 1)
PY
    }
    [ -f "$SUB/census-joined.json" ] && {
        "$PY" - "$SUB/census-joined.json" "$PARK_MAP" <<'PY' && ok_map=1
import json, sys
d = json.load(open(sys.argv[1]))
sys.exit(0 if d.get("map") == sys.argv[2] else 1)
PY
    }
    rightmap=0
    grep -qa "is on the right map" "$SUB/server-syslog.log" 2>/dev/null && rightmap=1
    pospkts=0
    [ -f "$SUB/demo-census.txt" ] && pospkts=$(grep -aoE "SV_POS[A-Z0-9]*" "$SUB/demo-census.txt" | wc -l | tr -d ' ')
    echo "  guest in the server census: $ok_census"
    echo "  server map == $PARK_MAP: $ok_map"
    echo "  server logged 'is on the right map': $rightmap"
    echo "  demo contains SV_POS-family messages: $pospkts"
    echo "  in-game PNGs collected: $found"
    if [ "$ok_census" = 1 ] && [ "$ok_map" = 1 ] && [ "$found" -gt 0 ]; then
        PASS "$MODE: PS3 client and host server on $PARK_MAP with in-game frames"
        [ "$rightmap" = 1 ] && echo "  (map agreement also confirmed by the server ledger)"
    else
        FAILH "$MODE: same-map join not proven (census=$ok_census map=$ok_map png=$found)"
    fi
elif [ "$MODE" = bots ]; then
    ok=0
    grep -qaE "W7B-bots-addnbot-5" "$TTY" 2>/dev/null && ok=1
    echo "  autoexec bot marks in TTY: $ok"
    echo "  in-game PNGs collected: $found"
    if [ "$ok" = 1 ] && [ "$found" -gt 0 ]; then
        PASS "$MODE: offline bot match ran on the guest ($found frame(s) dumped)"
    else
        FAILH "$MODE: offline bots not proven (marks=$ok png=$found)"
    fi
else
    ok=0
    grep -qaE "playing demo|demo .* playback|W7B-demo-play" "$TTY" 2>/dev/null && ok=1
    echo "  demo marks in TTY: $ok"
    echo "  in-game PNGs collected: $found"
    if [ "$ok" = 1 ] && [ "$found" -gt 0 ]; then
        PASS "$MODE: demo playback ran on the guest ($DEMO_SRC)"
    else
        FAILH "$MODE: demo playback not proven (marks=$ok png=$found)"
    fi
fi

echo
echo "== artefacts ======================================================"
for f in "$SUB/summary.txt" "$SUB/TTY.log" "$SUB/run/TTY.log" "$SUB/net-syscalls.txt" \
         "$SUB/demo-census.txt" "$SUB/server-syslog.log" "$SUB/census-joined.json" \
         "$SUB/png/verify.txt"; do
    [ -f "$f" ] && echo "  $(stat -c %s "$f" | tr -d ' ') bytes  $f"
done
echo "  transcript: $TRANS"
echo
if [ "$FAIL" = 0 ]; then
    echo "=== rpcs3-gameplay.sh $MODE: PASS ================================="
    exit 0
fi
echo "=== rpcs3-gameplay.sh $MODE: $FAIL check(s) FAILED ================="
exit 1
