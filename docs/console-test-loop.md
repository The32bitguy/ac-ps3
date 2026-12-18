# Automated console test loop

How a build is tested on the PS3 without anyone at the controller. Steps first,
then the details and gotchas found while setting it up (2026-12-17).

## Steps

1. **Build** the round as usual (`build-ps3-logs/w8p/rNN/00-gates.sh`, `20-build.sh`). The
   EBOOT to test is `build-ps3-logs/w8p/rNN/stage/ACPS30001/USRDIR/EBOOT.BIN`.
2. **Console at the XMB.** `curl http://<ps3-ip>/cpursx.ps3` shows `MEM: ... (XMB)` when no
   game is running. If a game is running: `curl 'http://<ps3-ip>/xmb.ps3$exit'`.
3. **Run:** `bash tools/autotest/run.sh rNN [seconds] [label]` (Git Bash). It:
   - uploads the EBOOT over FTP to `/dev_hdd0/game/ACPS30001/USRDIR/EBOOT.BIN` only if the
     console's copy differs, and refuses to go on unless the sha256 readback matches;
   - launches the game with webMAN: `http://<ps3-ip>/play.ps3?ACPS30001`;
   - checks the boot log 60 s in; if the frame counter is still below 300 it treats the build
     as hung, sends `/xmb.ps3$exit` and then `/reboot.ps3?hard`, and stops (exit 2);
   - waits `seconds` (default 240) while the autostart script plays the botmatch;
   - fetches `/dev_hdd0/tmp/acps3-boot.log`, keeps only the last session
     (from the last `ACPS3-BOOT: dbg cfg` line) as
     `build-ps3-logs/autotest/rNN[-label]/run.log`;
   - exits to the XMB (`/xmb.ps3$exit`) and prints `tools/autotest/summarise.py`'s
     ac_africa frame-time table (also saved as `summary.txt`).
4. **Compare** the `summary.txt` files of two runs. Only compare runs of this same scripted
   match: same map, bots, length and spectating, which is the point of the loop.
5. **Look at the picture** if needed: the console's HDMI capture is shown on the host in OBS
   Studio's "Windowed Projector (Preview)" window.

## The scripted match

`tools/autotest/zz_acps3_autotest.cfg` lives on the console in
`USRDIR/config/autostart/` (AC executes every `.cfg` there at start-up, after the
others in name order). 15 s after start it loads a 15-minute Bot Team Deathmatch
(`mode 7`) on ac_africa, adds 6 RVSF and 6 CLA "good" bots, and puts the local player
in first-person spectating (`spectate`, `spectatemode 2`), so the camera follows bots
through real fights, and closes the start-up main menu (runs before 2026-12-17 15:35,
r84 to r88, had it open: about 0.5 ms of `menu` per frame). **Delete that file from the console to get normal start-up back.**

- The start-up menu map (a random map, e.g. ac_wasteland) loads a few seconds after the
  script runs. A 5 s `sleep` fired first and that map then replaced ours; a plain 15 s `sleep`
  never fired at all, because a map load clears pending sleeps. The fix is `sleep 15000 [...] 1`:
  the third argument keeps the sleep across map changes.
- Script output (`echo`) goes to `USRDIR/profile/clientlog.txt`, not the boot log; fetch it
  to see whether the script ran.

## Other webMAN commands (webMAN MOD 1.47.48, wiki "Web-Commands")

- `/play.ps3?<TITLEID>` start an installed HDD game; `/xmb.ps3$exit` exit game to XMB;
  `/xmb.ps3$reloadgame` restart the game.
- `/restart.ps3` restart the console (VSH), `/reboot.ps3?soft|hard`, `/shutdown.ps3`.
- `/popup.ps3/<text>` show a message on screen.
- `/pad.ps3?<buttons>` virtual pad (cross, circle, start, analogL_up, ...; `hold`, `release`,
  `|<seconds>|` waits). Not yet tried in-game.
- Memory dumps: webMAN can dump memory regions. A dump takes a few minutes, lands in the
  root of `/dev_hdd0/`, and is complete only when the file has reached the full size of the
  region (e.g. 256 MB): check the size before fetching it.

## Rules that still apply

- Only builds that passed their gates go on the console; every upload is checked by sha256
  readback. The EBOOT that was on the console before the first automated run is kept at
  `build-ps3-logs/autotest/console-EBOOT.BIN.orig`.
- When the console's FTP doesn't answer, stop and say so; don't hammer it.

## RSX clocks

Runs up to 2026-12-17 16:37 (r84 to r93 stock-clock 1080p) are at the stock RSX clock
(500 MHz core / 650 MHz memory). From 2026-12-17 16:38 the owner runs the RSX overclocked to
700/950, his maximum stable clock. Label every run with the clock; numbers from the two
clocks are not comparable. Runs at 700/950 carry `-oc` in their label.

Setting the clocks: webMAN `/gpuclock.ps3?<core>|<vram>` (MHz, e.g. `700|925`; stock `500|650`),
read back with `/gpuclock.ps3` (or the GPU line of `/cpursx.ps3`). `run.sh` does both when given
`CLK="700|925"`, and reads them again 60 s into the run. webMAN also pops an on-screen
notification when the clocks change, so a look at OBS confirms the change applied.
The overclock the owner uses is 700/925 (stated 700/950 once; 700/925 is the one to use).
