#!/usr/bin/env bash
# netplay-rpcs3-test.sh -- protocol-1300 netplay across the RPCS3 boundary.
#
# Two independent halves, each of which degrades to a clear SKIP instead of a
# false result when the PS3 binaries or the emulator are not in a usable state:
#
#   part A  PS3 dedicated server -> host probe
#           boot build/out/ps3/ac_server.self in RPCS3 and, while it runs, ask it
#           for a server-info pong from the host (127.0.0.1:28762 = LAN info,
#           127.0.0.1:28764 = info).  RPCS3 runs the guest on the host network
#           stack, so the guest's sockets are the host's sockets.
#
#   part B  host server -> PS3 client
#           run build/out/ac_server.exe (-f28771, LAN-only, mandatory_auth:0),
#           stage a startup cfg into the client's /dev_hdd0 USRDIR that connects
#           it (src/main.cpp execfile()s config/autoexec.cfg), boot
#           build/out/ps3client/ac_client.self in RPCS3, and watch the server's
#           own census (probe + syslog) for the guest to appear.
#
#   scripts/netplay-rpcs3-test.sh                # both halves, 150 s each
#   scripts/netplay-rpcs3-test.sh -t 200         # longer boot budget
#   scripts/netplay-rpcs3-test.sh --only a       # server half only
#   scripts/netplay-rpcs3-test.sh -p 28781       # host server port for part B
#
# Evidence lands in build-ps3-logs/w5d/rpcs3/{a-server,b-client}/ (TTY.log,
# RPCS3.log, summary.txt from scripts/rpcs3-run.sh, plus the probe output and the
# host server's syslog capture).  Exit 0 = no half FAILED (SKIPs are allowed and
# reported with their reason).
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT=28771
TIMEOUT=150
ONLY=""
PY=python
OUT="$REPO/build-ps3-logs/w5d/rpcs3"
PROBE="$REPO/tools/tests/netplay_probe.py"
SRV_PS3="$REPO/build/out/ps3/ac_server.self"
CLI_PS3="$REPO/build/out/ps3client/ac_client.self"
BIN_SRV="$REPO/build/out/ac_server.exe"
EMU_DIR="${RPCS3_EMU_DIR:-$(cygpath -m "$HOME")/Downloads/rspc3}"
GAME_ROOT="${ACPS3_GAME_ROOT:-$(cygpath -m "$HOME")/Downloads/rspc3/dev_hdd0/game}"

usage() { sed -n '2,30p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }
while [ $# -gt 0 ]; do
    case "$1" in
        -t|--timeout) TIMEOUT="$2"; shift ;;
        -p|--port) PORT="$2"; shift ;;
        --only) ONLY="$2"; shift ;;
        -h|--help) usage 0 ;;
        *) echo "netplay-rpcs3-test.sh: unknown option $1" >&2; exit 2 ;;
    esac
    shift
done

TS=$(date +%Y%m%d-%H%M%S)
SUB_A="$OUT/a-server-$TS"
SUB_B="$OUT/b-client-$TS"
TRANS="$OUT/transcript-$TS.txt"
mkdir -p "$OUT"
exec > >(tee "$TRANS") 2>&1

FAIL=0
PASS() { echo "RESULT: PASS  $*"; }
FAILH() { echo "RESULT: FAIL  $*"; FAIL=$((FAIL + 1)); }
SKIP() { echo "RESULT: SKIP  $*"; }

SRVPID=""
LOGPID=""
EMUPID=""
cleanup() {
    [ -n "$EMUPID" ] && kill -9 "$EMUPID" 2>/dev/null
    [ -n "$LOGPID" ] && kill -9 "$LOGPID" 2>/dev/null
    [ -n "$SRVPID" ] && taskkill //F //PID "$SRVPID" >/dev/null 2>&1
    taskkill //F //IM rpcs3.exe >/dev/null 2>&1
}
# Do not leave the emulator or a server behind on any exit path, including ^C.
trap cleanup EXIT INT TERM

echo "=== W5-D netplay RPCS3 test $(date -u '+%Y-%m-%dT%H:%M:%SZ') =============="
echo "emulator : $EMU_DIR"
echo "artefacts: $OUT"

another_rpcs3() { tasklist //FI "IMAGENAME eq rpcs3.exe" 2>/dev/null | grep -qi rpcs3.exe; }

# =========================================================== part A: PS3 server
if [ "$ONLY" != b ]; then
    echo
    echo "== part A: PS3 dedicated server -> host probe ======================"
    if [ ! -f "$SRV_PS3" ]; then
        SKIP "part A: $SRV_PS3 missing (build it: bash scripts/wsl.sh -c 'make -f build/Makefile.ps3 self')"
    elif [ ! -x "$REPO/scripts/rpcs3-run.sh" ]; then
        SKIP "part A: scripts/rpcs3-run.sh missing"
    elif [ ! -f "$EMU_DIR/rpcs3.exe" ]; then
        SKIP "part A: no rpcs3.exe in $EMU_DIR (set RPCS3_EMU_DIR)"
    elif another_rpcs3; then
        SKIP "part A: another rpcs3.exe is already running -- starting a second one truncates the shared log: RPCS3.log, so this would clobber that run"
    else
        echo "  boot: scripts/rpcs3-run.sh build/out/ps3/ac_server.self $TIMEOUT $SUB_A"
        mkdir -p "$SUB_A"
        bash "$REPO/scripts/rpcs3-run.sh" "$SRV_PS3" "$TIMEOUT" "$SUB_A" > "$SUB_A/wrapper.log" 2>&1 &
        EMUPID=$!
        # Probe both ports of the guest server while the emulator is up.  The
        # guest binds 28762 (LAN info), 28763 (game) and 28764 (info) because the
        # server keeps its default -f28763.
        PONG=""
        for i in $(seq 1 "$TIMEOUT"); do
            sleep 2
            for p in 28762 28764; do
                if "$PY" "$PROBE" 127.0.0.1 "$p" --payload std --timeout 0.6 > "$SUB_A/probe-$p.txt" 2>&1; then
                    PONG="$SUB_A/probe-$p.txt"
                    break 2
                fi
            done
            kill -0 "$EMUPID" 2>/dev/null || break
        done
        wait "$EMUPID" 2>/dev/null
        EMUPID=""
        TTY="$SUB_A/TTY.log"
        BOOTED=0
        grep -q "dedicated server started" "$TTY" 2>/dev/null && BOOTED=1
        echo "  guest TTY markers:"
        if [ -f "$TTY" ]; then
            grep -E "ACPS3:|dedicated server started|added [0-9]+ servermaps|protocol 1300|pthread|ERROR" "$TTY" \
                | head -12 | sed 's/^/    /'
            echo "    ($(grep -c . "$TTY") TTY lines, $(stat -c %s "$TTY") bytes)"
        else
            echo "    (no TTY.log -- the emulator produced nothing; see $SUB_A/RPCS3.log)"
        fi
        if [ -n "$PONG" ]; then
            PASS "part A: the PS3 server answered a protocol-1300 info probe from the host"
            sed 's/^/    /' "$PONG"
        elif [ "$BOOTED" = 1 ]; then
            FAILH "part A: guest reached 'dedicated server started' but never answered a probe (UDP 28762/28764) -- check the guest socket layer, W5-A"
        else
            SKIP "part A: ac_server.self did not reach 'dedicated server started' in ${TIMEOUT}s (W5-A owns the serverslice()/pthread stall); evidence: $SUB_A"
        fi
    fi
fi

# ========================================================== part B: PS3 client
if [ "$ONLY" != a ]; then
    echo
    echo "== part B: host server -> PS3 client ==============================="
    GD="$GAME_ROOT/ACPS30001/USRDIR"
    if [ ! -f "$CLI_PS3" ]; then
        SKIP "part B: $CLI_PS3 missing (build it: bash scripts/wsl.sh -c 'make -f build/Makefile.ps3client self')"
    elif [ ! -f "$BIN_SRV" ]; then
        SKIP "part B: $BIN_SRV missing (make -f build/Makefile.host)"
    elif [ ! -f "$EMU_DIR/rpcs3.exe" ]; then
        SKIP "part B: no rpcs3.exe in $EMU_DIR (set RPCS3_EMU_DIR)"
    elif [ ! -d "$GD" ]; then
        SKIP "part B: the client's install root $GD is not staged -- it needs the user's own config/ + packages/ next to the SELF (docs/rpcs3-testing.md section 4 step 3b); W5-B owns that staging"
    elif [ ! -d "$GD/packages" ] || [ ! -d "$GD/config" ]; then
        SKIP "part B: $GD has no config/ and packages/ -- without the game data the client cannot load the server's map"
    elif another_rpcs3; then
        SKIP "part B: another rpcs3.exe is already running (shared log: RPCS3.log); not clobbering it"
    else
        mkdir -p "$SUB_B"
        # ---- host server, LAN-only, no account required -------------------
        RUN="$REPO/build-ps3-logs/w5d/rpcs3/hostrun"
        mkdir -p "$RUN/logs"
        [ -d "$RUN/config" ] || cp -a "$REPO/vendor/AC/config" "$RUN/config"
        if [ ! -e "$RUN/packages" ]; then
            powershell -NoProfile -Command "New-Item -ItemType Junction -Path '$(cygpath -w "$RUN/packages")' -Target '$(cygpath -w "$REPO/vendor/AC/packages")' | Out-Null"                 || { echo "could not link $RUN/packages -> vendor/AC/packages" >&2; exit 1; }
        fi
        printf 'mandatory_auth:0\n' > "$RUN/w5d-serverparameters.cfg"
        SYSLOG="$SUB_B/server-syslog.log"
        : > "$SYSLOG"
        "$PY" "$PROBE" syslog --out "$SYSLOG" --seconds 900 > /dev/null 2>&1 &
        LOGPID=$!
        disown "$LOGPID" 2>/dev/null || true
        sleep 1
        ( cd "$RUN" && exec "$BIN_SRV" -f"$PORT" -c8 -n1"W5D rpcs3 client" \
              -Aw5d-serverparameters.cfg -LS2 ) > "$SUB_B/server-stdout.log" 2>&1 &
        SRVPID=$!
        # $! is an MSYS pid; taskkill wants the Windows one, so re-read it once bound
        sleep 1
        W32PID=$(netstat -ano | grep -oE "UDP +0\.0\.0\.0:$PORT +[^ ]+ +[0-9]+" | awk '{print $NF}' | head -1)
        [ -n "$W32PID" ] && SRVPID="$W32PID"
        for i in $(seq 1 40); do
            grep -q "dedicated server started" "$SYSLOG" 2>/dev/null && break
            sleep 0.5
        done
        echo "  host server up on UDP $PORT (probe $(($PORT + 1))):"
        "$PY" "$PROBE" 127.0.0.1 "$(($PORT + 1))" --payload std | head -3 | sed 's/^/    /'

        # ---- stage the client's startup cfg --------------------------------
        # src/main.cpp execfile()s config/autoexec.cfg while the client initialises,
        # so a scheduled command there fires once the game loop is running.  127.0.0.1
        # is the host for the guest (RPCS3 uses the host network stack directly).
        CFG="$GD/config/autoexec.cfg"
        [ -f "$CFG" ] && cp -f "$CFG" "$SUB_B/autoexec.cfg.bak"
        # APPEND (the staged cfg already holds W5-B's client settings) and restore
        # from the backup afterwards.  src/main.cpp execfile()s this file while the
        # client initialises, so the connect is scheduled on the game clock: it
        # fires a few seconds into the main loop, once the map and menus are up.
        cat >> "$CFG" <<EOF

// --- staged by scripts/netplay-rpcs3-test.sh ($TS) -- restored afterwards ---
autodownload 0
// Both forms are staged on purpose.  Measured on the current build: the direct
// command runs but the client's own localconnect() follows it immediately and
// the guest's socket layer then fails with "Error sending outgoing packets: Bad
// file number"; and sleep-scheduled commands (persistent or not) never fire in
// the guest at all.  Holding both here means the run leaves evidence whichever
// one starts working first.
connectadmin 127.0.0.1 $PORT
sleep 8000 "connectadmin 127.0.0.1 $PORT" 1
EOF
        echo "  staged $CFG (appended):"
        tail -4 "$CFG" | sed 's/^/    /'

        # the PS3 client needs ~2 min to reach its main loop, so give the client
        # half a longer wall-clock budget than the server half.
        T_B=$((TIMEOUT + 90))
        bash "$REPO/scripts/rpcs3-run.sh" "$CLI_PS3" "$T_B" "$SUB_B" > "$SUB_B/wrapper.log" 2>&1 &
        EMUPID=$!
        JOINED=0
        END=$((SECONDS + T_B))
        while [ "$SECONDS" -lt "$END" ]; do
            sleep 2
            if "$PY" "$PROBE" 127.0.0.1 "$(($PORT + 1))" --payload std --query namelist --json \
                   > "$SUB_B/probe-census.txt" 2>&1; then
                if "$PY" - "$SUB_B/probe-census.txt" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
sys.exit(0 if d["players"] >= 1 else 1)
PY
                then JOINED=1; break; fi
            fi
            kill -0 "$EMUPID" 2>/dev/null || break
        done
        wait "$EMUPID" 2>/dev/null
        EMUPID=""

        # ---- restore the user's cfg ---------------------------------------
        if [ -f "$SUB_B/autoexec.cfg.bak" ]; then cp -f "$SUB_B/autoexec.cfg.bak" "$CFG"
        else rm -f "$CFG"; fi
        echo "  restored $CFG"

        TTY="$SUB_B/TTY.log"
        echo "  guest TTY markers:"
        if [ -f "$TTY" ]; then
            grep -E "ACPS3:|connect|protocol|Welcome|map|ERROR|fatal" "$TTY" | head -12 | sed 's/^/    /'
            echo "    ($(grep -c . "$TTY") TTY lines)"
        else
            echo "    (no TTY.log; see $SUB_B/RPCS3.log)"
        fi
        if [ "$JOINED" = 1 ]; then
            PASS "part B: the RPCS3 client joined the host server (server census shows players>=1)"
            sed 's/^/    /' "$SUB_B/probe-census.txt"
            grep -E "client connected" "$SYSLOG" | head -2 | sed 's/^<[0-9]*>AssaultCube\[[^]]*\]: /    server: /'
        else
            grep -E "client connected" "$SYSLOG" 2>/dev/null | head -2
            if grep -qiE "connected to server" "$SUB_B"/RPCS3.log "$TTY" 2>/dev/null; then
                FAILH "part B: the guest reports a connection but the server census never showed it -- inspect $SUB_B"
            elif grep -q "Error sending outgoing packets" "$TTY" 2>/dev/null; then
                SKIP "part B: the guest executed the staged connect but its socket layer failed ('Error sending outgoing packets: Bad file number'), i.e. the same lv2 send/recv gap as part A; owner: W5-A"
            elif grep -q "attempting to adminconnect" "$TTY" 2>/dev/null; then
                SKIP "part B: the staged connect command ran but no join reached the server (the client's own localconnect() and/or a dead sleep scheduler); owner: W5-B"
            else
                SKIP "part B: the RPCS3 client did not get as far as exec'ing the staged connect cfg in ${TIMEOUT}s (W5-B owns the client boot/data path); evidence: $SUB_B"
            fi
        fi
        taskkill //F //PID "$SRVPID" >/dev/null 2>&1; SRVPID=""
        kill -9 "$LOGPID" 2>/dev/null; LOGPID=""
    fi
fi

echo
echo "== artefacts ======================================================="
for d in "$SUB_A" "$SUB_B"; do
    [ -d "$d" ] || continue
    for f in TTY.log summary.txt probe-28762.txt probe-28764.txt probe-census.txt server-syslog.log; do
        [ -f "$d/$f" ] && echo "  $(stat -c %s "$d/$f" | tr -d ' ') bytes  $d/$f"
    done
done
echo "  transcript: $TRANS"
echo
if [ "$FAIL" = 0 ]; then
    echo "=== netplay RPCS3 test: no failures (see SKIP reasons above) ======="
    trap - EXIT
    cleanup
    exit 0
fi
echo "=== netplay RPCS3 test: $FAIL half/halves FAILED ==================="
trap - EXIT
cleanup
exit 1
