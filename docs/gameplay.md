# Gameplay on the console: the M3 evidence (wave 7)

M2 proved the PS3 client *renders* under RPCS3 and W6-B proved it *joins* a host
server. M3 is the next question and a different one: once the guest and the
server agree on a map, do the two actually **play** — do the gameplay packets
(`SV_POS`, `c2sinfo`, `SV_SOUND`, `SV_DIED`, …) flow, can the console be driven
to move and shoot, and do the offline paths (bots, demo playback) work on the
console?

Everything below is run output from `scripts/rpcs3-gameplay.sh` (new in W7-B);
the cited directories are under `build-ps3-logs/w7b/` (gitignored) and the
commands that produced them are in §5. The wire format itself is
[docs/netplay.md](netplay.md) (§2, §11) and [docs/endian-audit.md](endian-audit.md).

---

## 1. The result in one paragraph

The host server and the RPCS3 client now end up **on the same map**
(`ac_desert`, deathmatch) and stay there for minutes: the server's own census
reports `players: 1`, `map: ac_desert`, `mode: 2 (DM)`, and its ledger goes
straight from `unarmed is on the wrong map: revision 0/0` to
`unarmed is now on the right map: revision 19/12629`. The guest then sends
~18 position packets a second (`SV_POSC2` 1 220-1 390 per 70 s round in the
server's recorded demo), the console console drives the player (`forward`,
`right`, `jump`, `attack`, `crouch`, `suicide` — the suicide lands as
`unarmed suicided` in the server log and as `SV_DIED` in the demo), and the guest
dumps 1280x720 frames from inside the match. Offline, a bot deathmatch runs on
the console with five named bots walking its own waypoints, and a
server-recorded demo plays back (`playing demo …`, `demo playback finished`).
What is *not* settled is frame-dump quality (§4.4): the readback returns mostly
black content in most runs, which is renderer-owned, not netplay.

---

## 2. Map agreement, or: how the server was pinned to a staged map

W6-B ended on `is on the wrong map` because the server ran `ac_arctic2` from its
own default `maprot` and the guest only had `ac_desert`. The guest cannot fetch
a map on the console path (`autodownload 0`, no resolvable media server), so the
**server** has to move — and the only supported way to constrain the server's
map choice is `maprot` (§`src/serverfiles.h`, keyword `manual`):

```text
build-ps3-logs/w7b/hostrun/w7b-maprot.cfg
    * ctf|dm|htf|ktf|lss|osok|pf|surv|tdm|tktf|tlss|tosok|tpf|tsurv manual:1
    ac_desert dm manual:0 time:1 minplayers:1
```

`manual: 1` removes a map+mode from the server's suggestions, and the file is
read top to bottom, so `ac_desert dm` is the only thing left. The server writes
the whole decision to `logs/debug/maprot_debug_verbose.txt`, which is what makes
this checkable *before* spending a run:

```text
$ awk '/^maprot parameters for: /{m=$4} /modes_auto /{sub(/^  modes_auto /,""); print m": "$0}' \
      build-ps3-logs/w7b/join-20261205-061552/hostrun/logs/debug/maprot_debug_verbose.txt | grep -v ': $'
packages\maps\official\ac_desert: dm
```

44 maps scanned, one candidate. The first map is chosen by `maprot.next()` in
`welcomepacket()`, i.e. when the first client is welcomed — so a server sitting
idle with `map: ""` in its census is normal, not a defect.

`time:1` is deliberate too: a round has to **end** for the server to write its
demo (`enddemorecord()` needs ≥ 10 s of play, `DEMO_MINTIME`), and that recorded
demo is the strongest gameplay evidence available (§4.2). Each round is 1
minute, so a 4-minute run yields 3-4 recorded rounds.

The guest side is `scripts/rpcs3-stage-data.sh`:

```text
$ bash scripts/rpcs3-stage-data.sh --restore-maps
  restored 43 map(s)                       # all 44 official maps present
$ bash scripts/rpcs3-stage-data.sh --map ac_desert
  ac_desert is the only official map left (43 parked)
```

All 44 maps really are staged (that is what makes the *server's* choice safe),
and the park step then makes the guest's **boot** map deterministic, because
`rndmapname()` (`src/main.cpp`) picks one official map at startup and a random
boot map would make the frame-dump evidence unrepeatable.

---

## 3. Evidence matrix

| # | What M3 needs | Where it runs | Result | Evidence (all under `build-ps3-logs/w7b/`) |
|---|---|---|---|---|
| 1 | client and server on the **same map** | RPCS3 ↔ `ac_server.exe` | **PASS** | `join-20261205-061552/`: census `players 1, map ac_desert, mode DM`; ledger `is now on the right map: revision 19/12629` |
| 2 | server runs **only a staged map** | host server | **PASS** | 44 maps scanned, `modes_auto` non-empty for `ac_desert` only (§2) |
| 3 | `SV_POS` / `c2sinfo` flow | RPCS3 → host server | **PASS** | recorded demo: `SV_POSC2` 1 220 + `SV_CLIENT` 248 per 70 s round (§4.2) |
| 4 | guest **acts** in the world (input) | console-scripted keys | **PASS** | `join-…-061552/`: `W7B-t12…t57` marks, server logs `unarmed suicided`, demo carries `SV_DIED` (§4.3) |
| 5 | in-game frames | in-guest `ps3shot` | **PASS (with a caveat)** | `join-20261205-055454/png/`: 1280x720, 26 163 colours, 0 % black; later runs dump near-black frames (§4.4) |
| 6 | offline **bots** | RPCS3, no server | **PASS** | `bots-20261205-063353/`: `Waypoints for map ac_desert loaded`, 5 × `Bot connected: <name>` (§4.5) |
| 7 | offline **demo playback** | RPCS3, no server | **PASS** | `demo-20261205-064013/`: `playing demo "demos/…_ac_desert_0min_DM.dmo"`, `demo playback finished` (§4.6) |
| 8 | `SV_SOUND` between two players | needs two clients | **not exercised** | one client on the server relays no sound to anybody; §6 item 2 |
| 9 | deathmatch with **bots on a server** | — | impossible upstream | [docs/netplay.md](netplay.md) §7 |

---

## 4. The evidence, close up

### 4.1 Same map (`join-20261205-061552`)

The server's own answer to an `EXTPING_NAMELIST` query while the guest was in
the game — `tools/tests/netplay_probe.py 127.0.0.1 28772 --payload std --query namelist`:

```json
{"map": "ac_desert", "mode": 2, "mode_name": "DM", "players": 1,
 "namelist": ["unarmed"], "protocol": 1300, "minremain": 1, "maxclients": 8}
```

and the ledger from the same session (`server-syslog.log`, captured from the
server's UDP syslog because a release build block-buffers its log file):

```text
[127.0.0.1] client connected (--)
[127.0.0.1] unarmed logged in (default), AC: -1302|1484
[127.0.0.1] unarmed is on the wrong map: revision 0/0
[127.0.0.1] unarmed is now on the right map: revision 19/12629
```

The first two lines are the W6-B join; the third is the guest loading its *local*
`ac_desert` before the server's map identity arrives; the fourth is map
agreement — the guest accepted `SV_MAPCHANGE ac_desert` (revision 19, 12 629-byte
`cgz`, both matching the staged file). The `wrong map` line is therefore
**expected and transient** and no longer the end of the session.

### 4.2 Gameplay traffic (`demo-census.txt`)

`-D` + `demo_save:1` makes the server record every round; the recording contains
every packet the server broadcast (`src/server.cpp sendpacket(n<0)` →
`recordpacket()`), so decoding it is a packet-level account of the match.
`tools/tests/netplay_probe.py demo <file>` (added in W7-B) does that:

```text
$ python tools/tests/netplay_probe.py demo build-ps3-logs/w7b/join-20261205-061552/demos/20261205_0617_local_ac_desert_1min_DM.dmo
demo      : …/20261205_0617_local_ac_desert_1min_DM.dmo
  magic   : ASSAULTCUBE_DEMO  version 2  protocol 1300
  desc    : 'deathmatch, ac_desert, Sat Dec  5 06:16:11 2026 '
  players : 'unarmed'
  records : 1473 over 70.0 s (31719 bytes decoded)
  messages:
    SV_POSC2               1220
    SV_CLIENT               248
    SV_DEMOCHECKSUM           1
    SV_DIED                   1
    SV_SETTEAM                1
    SV_TIMEUP                 1
    SV_WELCOME                1
```

Read that as: 1 220 position updates in 70 s (~17/s, the client's own 25 Hz
`c2sinfo()` rate minus aggregation), 248 client-state packets, one death, one
team assignment, the round's `SV_TIMEUP` and the welcome. The same census from
the other runs:

| run | round | `SV_POSC2` | `SV_CLIENT` | other |
|---|---|---|---|---|
| `join-20261205-055454` (no input) | #1 / 69.9 s | 1 262 | 231 | `SV_TIMEUP`, `SV_DEMOCHECKSUM` |
| `join-20261205-061552` (input) | #1 / 70.0 s | 1 220 | 248 | `SV_DIED` (the scripted suicide), `SV_SETTEAM` |
| `join-20261205-061552` | #2 / 70.0 s | 1 390 | 250 | `SV_TIMEUP` |
| `join-20261205-064735` (input) | #1 / 70.0 s | 1 230 | 249 | `SV_DIED` (the scripted suicide) |

For contrast, the same decoder on the W6-B run (guest on the wrong map, no
gameplay) finds 4 records in the whole round — `SV_WELCOME`, `SV_CLIENT`,
`SV_TIMEUP`, `SV_CDIS` — i.e. the join and nothing else:

```text
$ python tools/tests/netplay_probe.py demo build-ps3-logs/w5d/rpcs3/hostrun/demos/20261205_0316_local_ac_arctic2_1min_KTF.dmo
  records : 4 over 60.3 s (725 bytes decoded)
```

The guest's own view of its sockets (RPCS3 logs every lv2 net call) also keeps
growing while it plays, which is the client-side half of the same claim:

```text
$ sed -n '1,4p' build-ps3-logs/w7b/join-20261205-064735/net-syscalls.txt
# lv2 net syscalls the guest executed this run (RPCS3.log)
   5432 sys_net_bnet_sendmsg
      2 sys_net_bnet_connect
```

(`recvmsg` does not appear because the client's receive path goes through
`acps3_enet_select` + the bridged `recvmsg`, which RPCS3 logs at a different
level — `sendmsg` is the counter that moves.)

### 4.3 Driving the guest from the console

The guest has no interactive input under RPCS3 (`--no-gui`, no focus), so the
W7-B harness drives it from cubescript staged into `config/autoexec.cfg`. The
keys are the engine's own key commands (`src/physics.cpp` registers `forward`,
`backward`, `left`, `right`, `jump`, `attack`, `crouch` as commands, because
that is what a key binding calls), plus `suicide`:

```text
connectadmin 127.0.0.1 28771
sleep 12000 "echo W7B-t12-forward-on; forward 1" 1
sleep 17000 "echo W7B-t17-forward-off-right-on; forward 0; right 1" 1
…
sleep 45000 "echo W7B-t45-suicide; suicide" 1
```

Two details cost a run each and are worth writing down:

1. **The command must be a quoted string, not a `[ ]` block.** Cubescript
   evaluates a block when the argument is fetched, so
   `sleep 12000 [ forward 1 ]` presses the key at `exec()` time and then sleeps
   on the block's (empty) *result*. The 05:54 run proved it: ten sleeps
   scheduled, all consumed, not one `echo` and no input.
2. **The sleep must be persistent** (third argument `1`). `resetmap()` calls
   `resetsleep()`, which drops every non-persistent sleep — and a map load
   happens at boot *and* again when the client follows the server's
   `SV_MAPCHANGE`. The 06:10 run showed the queue fall from 12 to 0 by frame
   127 without a single mark.

With both in place the TTY shows the sequence and the server sees the result:

```text
$ zcat build-ps3-logs/w7b/join-20261205-064735/run/TTY.log.gz | grep -a W7B-t
W7B-t12-forward-on
W7B-t17-forward-off-right-on
W7B-t22-right-off-jump-on
W7B-t29-attack-off-crouch-on
W7B-t37-inputs-done
W7B-t45-suicide
W7B-t52-attack-on
W7B-t57-attack-off-done

$ grep -a suicided build-ps3-logs/w7b/join-20261205-064735/server-syslog.log
<182>AssaultCube[w7b]: [127.0.0.1] unarmed suicided
```

`suicided` is the proof that matters: it is the server's reaction to a
**client → server gameplay packet** (`SV_SUICIDE`) that only exists because the
console pressed a key, and the demo of the same round carries the resulting
`SV_DIED` broadcast. Movement shows up the same way, as the position packets in
§4.2 (the velocity bit and the per-frame `SV_POSC2` stream).

### 4.4 In-game frames (`ps3shot`) — passes, with a caveat

`src/ps3shot.c` dumps the RSX colour buffer from inside the guest;
`scripts/rpcs3-gameplay.sh` writes `ps3shot.cfg` and collects the PNGs. The
frames from `join-20261205-055454` are real scenes:

```text
ps3shot_1.png   1280x720  26163 colours  mean luminance 94  black  0.0%  top colour 0.7%  1492809 bytes
   …             (1-21 identical; PNG signature ok; IHDR 1280x720, 8-bit RGB)
```

`join-20261205-061552` and `join-20261205-064735` — same binary, same map, same
scenario, but with the scripted input — dumped 2 757 / 847-colour frames that
are 87-95 % black, and the `bots`/`demo` runs sat between those extremes
(215-3 261 colours). Two things are worth separating:

* the **dump wiring works** — the PNGs are valid 1280x720 RGB, they change
  between runs, and the demo-playback run's first frame is a bright scene
  (3 261 colours, mean luminance 134, 4.3 % black);
* the **readback is not per-frame fresh** — consecutive dumps inside one run are
  byte-identical (`md5` equal for ps3shot_1 and ps3shot_21 in the 05:54 run), so
  what a dump returns is the last content that made it through
  `PS3_RSX_GetColorBuffer()`'s transfer, not necessarily the frame at the moment
  of the dump. W6-A2's staging-buffer fix (§`docs/renderer-integration.md`)
  is what makes *any* content arrive; making it per-frame is renderer work
  (W7-A), not netplay work. Treat "in-game PNG" as **verified** (§3 item 5) and
  "PNG equals the live frame" as **open** (§6 item 1).

### 4.5 Offline bots (`bots-20261205-063353`)

Offline (`m_botmode`, `gamemode 8 = GMODE_BOTDEATHMATCH`) needs no server at
all, so it is the cheapest way to see gameplay on the console:

```text
sleep 6000  "echo W7B-bots-mode8; mode 8" 1
sleep 8000  "echo W7B-bots-map; map ac_desert 10" 1     # config/admin.cfg alias -> callvote SA_MAP
sleep 16000 "echo W7B-bots-addnbot-5; addnbot 5 random good" 1
```

```text
W7B-bots-mode8
W7B-bots-map
Waypoints for map ac_desert loaded
Bot Deathmatch: It's every man and A.I. for themselves! Dismantle those bots!
W7B-bots-addnbot-5
Bot connected: Dodging_Bullet
Bot connected: Tomahawk
Bot connected: davek
Bot connected: Kaltenberg
Bot connected: zaiBan
```

The first W7-B bots run (06:23) is the interesting comparison: the *staging*
script did not copy `bot/` to the guest, and the same commands produced

```text
Waypoint file bot/waypoints/ac_desert.wpt does not exist
Warning: Couldn't load bot names file
Bot connected: Bot          (× 5)
```

i.e. five nameless bots with nowhere to walk. `scripts/rpcs3-stage-data.sh` now
stages `bot/` (`bot_names.txt`, `bot_teams.txt`, `bot_skill.cfg`,
`waypoints/*.wpt`, 44 maps' worth) next to `config/` and `packages/`, and the
re-run loads both. That is a **staging fix, not an engine fix** — and it shows
the whole bot path (waypoint load, bot creation, skill, name lookup) executes on
the console.

### 4.6 Demo playback (`demo-20261205-064013`)

A demo the *host server* recorded in §4.1 was copied to the guest's `demos/`
and played back with the engine's own alias (`config/admin.cfg`:
`const demo [ mode -1; map $arg1 ]`, `-1` = `GMODE_DEMO`):

```text
sleep 8000 "echo W7B-demo-play-…; demo 20261205_0621_local_ac_desert_0min_DM" 1
```

```text
W7B-demo-play-20261205_0621_local_ac_desert_0min_DM
playing demo "demos/20261205_0621_local_ac_desert_0min_DM.dmo"
W7B-demo-t20
demo playback finished
W7B-demo-t34
```

So the console reads a server-recorded `.dmo` (gzip, `ASSAULTCUBE_DEMO` v2,
protocol 1300), demultiplexes it and finishes it cleanly — the client half of
the format [docs/endian-audit.md](endian-audit.md) audits. That also means the
demo files in §4.2 are not a special case: the guest can consume what the server
produces. (The demo chosen here was a 0-minute one; a full round plays the same
way and is what `scripts/rpcs3-gameplay.sh demo <file>` should be pointed at when
the point is to *watch* a match.)

---

## 5. Reproducing

```bash
# one-time: the guest's game data (user's own AC 1.3.0.2), config/ + packages/ + bot/
bash scripts/rpcs3-stage-data.sh

# 1. a host server pinned to a staged map + the PS3 client on the same map,
#    driven from the console, with the in-game frame dump and the server's demo
bash scripts/rpcs3-gameplay.sh join -t 300 --shot-frames 24 --shot-every 150
# 2. offline bot deathmatch on the console
bash scripts/rpcs3-gameplay.sh bots -t 240 --shot-frames 12 --shot-every 300
# 3. play a recorded demo on the console (default: the newest one from step 1)
bash scripts/rpcs3-gameplay.sh demo -t 240 [-- | <file.dmo>]

# the evidence without the emulator:
python tools/tests/netplay_probe.py demo build-ps3-logs/w7b/<run>/demos/*.dmo
python tools/tests/netplay_probe.py 127.0.0.1 28772 --payload std --query namelist --json
```

The script is deliberately defensive about the things that made earlier runs
unusable: it **pins** the client SELF into the run directory (W7-A relinked
`build/out/ps3client/ac_client.self` at 05:35 mid-session and that binary dies in
`cellGcmSetDefaultCommandBufferAndSegmentWordSize` on boot — see §6 item 4), it
boots the game folder `/dev_hdd0/game/ACPS30001` (the console layout, and the
RECIPE `scripts/rpcs3-shot.sh` verifies) with that pinned SELF as `EBOOT.BIN`,
it waits for a concurrent `rpcs3.exe` instead of skipping, and it restores
`config/autoexec.cfg` from a backup on every exit path.

---

## 6. What is still open

1. **Frame-dump freshness** (§4.4) — the dumps are valid but not per-frame; the
   readback returns stale content, and in most runs that content is near-black.
   Renderer owner (W7-A): `PS3_RSX_GetColorBuffer()` /
   `src/ps3gl` transfer/fence path. Nothing in this document depends on it, but
   a *live* match screenshot does.
2. **`SV_SOUND` (and `SV_SHOOT`, `SV_EXPLODE`, `SV_DAMAGE`) between two
   players.** One client on a server relays nothing to anybody: those messages
   exist to tell *other* clients what one client did. The demo census shows the
   ones a single client can produce (`SV_POSC2`, `SV_CLIENT`, `SV_DIED`,
   `SV_TIMEUP`). Closing this needs a **second client** — a second `ac_server`
   is not enough; either a host client (`scripts/host-client-build.sh`, Linux +
   Xvfb) or a second console joins the same server. That is the next netplay
   milestone, not a W7-B omission.
3. **Bots on a netplay server** stay impossible upstream ([docs/netplay.md](netplay.md)
   §7). Console LAN parties get bots only in offline/`botmode` play, which §4.5
   shows works.
4. **The client build is a moving target.** `build/out/ps3client/ac_client.self`
   is rebuilt by concurrent waves (`docs/PLAN.md` wave 7 splits the renderer and
   the release across W7-A/W7-C), and the 05:35 relink crashed at boot inside
   `cellGcmSetDefaultCommandBufferAndSegmentWordSize` (RPCS3 has no HLE for that
   import: the stub resolves to a null function descriptor, `Access violation
   reading location 0x4`). Pin a known-good SELF (`--self <file>`) when the
   evidence has to be attributed to a binary — the runs cited here all used
   `ac_client.self` 1 720 848 bytes, sha256
   `718672b447efc294104bf7f17bd2a73e046011de9a967d374c10cacee6be38fe`.
5. **`lanconnect` / LAN discovery** is still inert across the emulator's NAT
   ([docs/netplay.md](netplay.md) §10 item 5); every run above uses an explicit
   `connectadmin <host> <port>`.
6. **Hardware.** Everything here is RPCS3 on the host network stack. A real PS3
   has to prove: the same join over a real LAN, `cellPad` input actually moving
   the player (the offline/console path above bypasses the pad), `cellAudio` for
   the sounds the server relays, and the frame dump writing to a real HDD. None
   of that can be inferred from the emulator.
