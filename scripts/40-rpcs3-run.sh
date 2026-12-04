#!/usr/bin/env bash
# scripts/40-rpcs3-run.sh -- T02 step 5: boot a homebrew .self/.elf under RPCS3
# and capture what happens.
#
#   bash scripts/40-rpcs3-run.sh [artifact] [seconds]
#
# Defaults: artifact=build-ps3-logs/bin/acps3-hello.self, seconds=90
#
# Runs from a PRIVATE portable RPCS3 tree (build-ps3-logs/rpcs3-portable) whose
# config/ dir is created fresh, so the user's own RPCS3 install, games and
# settings are never touched. dev_flash (the installed PS3 firmware, required by
# RPCS3 even for homebrew) is a plain copy, RPCS3_DIR is only read.
#
# Logs: build-ps3-logs/40-rpcs3.txt (plus the emulator's own log/TTY.log snapshots)
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
LOGDIR=$ROOT/build-ps3-logs
LOG=$LOGDIR/40-rpcs3.txt
: > "$LOG"

ARTIFACT=${1:-$LOGDIR/bin/acps3-hello.self}
SECS=${2:-90}
RPCS3_SRC=${RPCS3_SRC:-$HOME/Downloads/rspc3}
PORTABLE=${RPCS3_PORTABLE:-$LOGDIR/rpcs3-portable}

say() { printf '%s\n' "$*" | tee -a "$LOG"; }

say "=== RPCS3 boot test $(date -u) ==="
say "RPCS3_SRC = $RPCS3_SRC"
say "portable  = $PORTABLE"
say "artifact  = $ARTIFACT"
say ""

if [ ! -x "$RPCS3_SRC/rpcs3.exe" ]; then
  say "FATAL: no rpcs3.exe in $RPCS3_SRC (set RPCS3_SRC=...)"
  exit 1
fi
if [ ! -f "$ARTIFACT" ]; then
  say "FATAL: artifact $ARTIFACT not found"
  exit 1
fi

# ---------------------------------------------------------------- portable tree
if [ ! -x "$PORTABLE/rpcs3.exe" ]; then
  say "--- creating private portable RPCS3 tree (user install is only read) ---"
  mkdir -p "$PORTABLE"
  cp -f "$RPCS3_SRC/rpcs3.exe" "$PORTABLE/"
  cp -f "$RPCS3_SRC"/*.dll "$PORTABLE/" 2>/dev/null
  cp -rf "$RPCS3_SRC/qt6" "$PORTABLE/" 2>/dev/null
  cp -rf "$RPCS3_SRC/fonts" "$PORTABLE/" 2>/dev/null
  # Installed PS3 firmware is required for lv2/sysutil boot in RPCS3.
  cp -rf "$RPCS3_SRC/dev_flash" "$PORTABLE/" 2>/dev/null
  cp -rf "$RPCS3_SRC/GuiConfigs" "$RPCS3_SRC/Icons" "$PORTABLE/" 2>/dev/null
  # RPCS3 does not create its own subdirectories before opening the log file:
  # without log/ it aborts with "Log file open failed ... (error 0)".
  mkdir -p "$PORTABLE/log" "$PORTABLE/config"            "$PORTABLE/dev_hdd0/game" "$PORTABLE/dev_hdd0/home"            "$PORTABLE/dev_bdvd" "$PORTABLE/savestates"            "$PORTABLE/screenshots" "$PORTABLE/captures"
  say "  copied runtime + firmware (dev_flash); config/ left empty = fresh config"
else
  say "--- reusing portable tree $PORTABLE ---"
fi
say ""

say "--- fresh config dir? ---"
if [ -d "$PORTABLE/config" ]; then
  say "  config/ exists (reused run): $(ls -1 "$PORTABLE/config" | tr '\n' ' ')"
else
  say "  config/ does not exist yet -- RPCS3 will create it from defaults"
fi
say ""

say "--- rpcs3.exe --version (GUI-subsystem binary: no stdout, may open a window) ---"
timeout --signal=KILL 15 "$PORTABLE/rpcs3.exe" --version >/dev/null 2>&1
say "  rc=$? (124 = it opened the GUI instead of answering; harmless)"
say ""

# ------------------------------------------------------------------- boot it
# RPCS3 refuses to start when a stray vcruntime140.dll is earlier on PATH than
# the system one (it pops "RPCS3: Fatal Error ... incorrectly installed"). Any
# shell that inherits a Python/Electron/agent runtime dir hits this, so launch
# with a minimal Windows-only PATH.
# Keep this shell's own tools (/usr/bin => MSYS `timeout`, `cygpath`) but drop
# any runtime dir that ships its own vcruntime140.dll.
CLEAN_PATH=$(printf '%s' "$PATH" | tr ':' '\n' | grep -vi 'le-chat-desktop\|vibe-app-server' | paste -sd:)
ART_WIN=$(cygpath -w "$(cd "$(dirname "$ARTIFACT")" && pwd)/$(basename "$ARTIFACT")")

say "--- booting $ARTIFACT with --no-gui (timeout ${SECS}s) ---"
say "  \$ PATH=<minimal windows path> $PORTABLE/rpcs3.exe --no-gui $ART_WIN"
rm -f "$PORTABLE/log/TTY.log"
PATH=$CLEAN_PATH timeout --signal=TERM --kill-after=10 "$SECS"   "$PORTABLE/rpcs3.exe" --no-gui "$ART_WIN" >>"$LOG" 2>&1
rc=$?
say "  [rpcs3 exit/rc=$rc  (124 = still running when the timeout fired, i.e. it booted and idled)]"
say ""

say "--- any modal error dialog? (RPCS3 blocks on a message box, writes no log) ---"
MSYS_NO_PATHCONV=1 powershell -NoProfile -Command '
Add-Type -AssemblyName UIAutomationClient
$p = Get-Process rpcs3 -ErrorAction SilentlyContinue
if (-not $p) { "  (rpcs3 not running)" ; exit }
$root = [System.Windows.Automation.AutomationElement]::RootElement
$cond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ProcessIdProperty, $p.Id)
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $cond)
if ($win) {
  "  DIALOG: " + $win.Current.Name
  $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition) |
    Where-Object { $_.Current.Name } | ForEach-Object { "    " + $_.Current.Name }
  $p | Stop-Process -Force
} else { "  (no dialog window)" }
' >>"$LOG" 2>&1
tail -12 "$LOG"
say ""

say "--- emulator log: first 40 lines of this boot ---"
if [ -f "$PORTABLE/log/RPCS3.log" ]; then
  head -40 "$PORTABLE/log/RPCS3.log" | tee -a "$LOG"
  say ""
  say "--- emulator log: boot / loader / fatal lines ---"
  grep -iE "boot|loader|fatal|error|exception|lv2|sys_rsx|cellGcm|E LDR|SYS: " "$PORTABLE/log/RPCS3.log" 2>/dev/null | head -60 | tee -a "$LOG"
  say ""
  say "--- emulator log: last 25 lines ---"
  tail -25 "$PORTABLE/log/RPCS3.log" | tee -a "$LOG"
  cp -f "$PORTABLE/log/RPCS3.log" "$LOGDIR/rpcs3-RPCS3.log" 2>/dev/null
else
  say "  no log/RPCS3.log produced -- RPCS3 did not reach emulation"
fi
say ""

say "--- PS3 TTY output (our printf() lands here) ---"
if [ -s "$PORTABLE/log/TTY.log" ]; then
  cat "$PORTABLE/log/TTY.log" | tee -a "$LOG"
  cp -f "$PORTABLE/log/TTY.log" "$LOGDIR/rpcs3-TTY.log"
else
  say "  (empty / missing TTY.log)"
fi
say ""

say "=== RPCS3 boot test done $(date -u) ==="
exit 0
