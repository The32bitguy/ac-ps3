# Netplay: protocol 1300 on the wire (W5-D + W6-B + W7-B)

How we prove that this port really speaks AssaultCube's retail **protocol 1300**
(ext 104) — on the host today, and from an RPCS3-booted PS3 binary, which since
W6-B *joins a host server* (§11) and since W7-B *plays on it* (§12). Everything
here is a test harness: no `src/` file is patched by this document's scripts.

* Files: `tools/tests/netplay_probe.py` (probe, syslog listener, demo decoder),
  `scripts/netplay-host-test.sh`, `scripts/netplay-rpcs3-test.sh`,
  `scripts/rpcs3-gameplay.sh` (§12), this document.
* Artefacts (gitignored): `build-ps3-logs/w5d/host/**`,
  `build-ps3-logs/w5d/rpcs3/**` (written by the W5-D scripts),
  `build-ps3-logs/w6b/**` (the W6-B client bring-up, §11) and
  `build-ps3-logs/w7b/**` (the W7-B gameplay runs, §12).
* Gameplay (bots, demo playback, the M3 matrix): **`docs/gameplay.md`**.
* Related: `docs/server-port.md` §2.5 (the first hand-made pong), §6 (console
  port map), `docs/endian-audit.md` (wire byte order), `docs/host-client.md` §8
  (the account wall this document removes), `docs/rpcs3-testing.md` (emulator
  recipe and the shared-`RPCS3.log` caveat).

## 1. Status

| # | What | State | Evidence |
|---|------|-------|----------|
| 1 | host dedicated server answers the protocol-1300 info probe | **PASS** | `scripts/netplay-host-test.sh` stage 1 → `protocol 1300`, `players`, `minremain`, `map`, `desc`, `maxclients`, `pongflags` (below) |
| 2 | full host client joins that server over UDP, no game account | **PASS** | stage 2: client log `connected to server`, server census `players=1 namelist=['unarmed']`, server log `[ip] client connected` / `logged in` |
| 3 | server-side bots on the netplay server (`addbot` in a server cfg) | **NOT POSSIBLE in 1.3.0.2** | `addbot` lives in `src/bot/botmanager.cpp` and is `botmode()`-gated (offline games only); the STANDALONE server compiles no `bot/` file (§7) |
| 4 | RPCS3-booted `ac_server.self` answers a host probe | **PASS (was W5-A's)** | guest reaches `dedicated server started` and answers `127.0.0.1:28762/28764` with a valid protocol-1300 pong — `docs/server-port.md` §10.4 (M1 closed) |
| 5 | RPCS3-booted `ac_client.self` joins a host server | **PASS** | `scripts/netplay-rpcs3-test.sh --only b` → client TTY `connected to server`, server census `{"players": 1, "namelist": ["unarmed"], "map": "ac_arctic2"}`, server log `[127.0.0.1] client connected` / `unarmed logged in (default)` (§11.4) |
| 6 | RPCS3 client **on the server's map**, exchanging gameplay | **PASS (W7-B)** | `scripts/rpcs3-gameplay.sh join` → census `{"players": 1, "map": "ac_desert", "mode": 2}`, server log `unarmed is now on the right map: revision 19/12629`, recorded demo `SV_POSC2` 1 220-1 390 per round, `SV_DIED` from the console-driven `suicide` (§12, `docs/gameplay.md`) |
| 7 | cross-play with retail PC clients | **expected, unproven** | the same wire format and the same `mandatory_auth` switch a retail server uses; AC3DS ships cross-play on stock 1300 (`docs/feasibility-notes.md`) |

Stages 1–2 are re-runnable at any time on this machine; 4–5 need the emulator and
degrade to a printed SKIP with the reason, never to a silent pass. Getting 5 from
"the guest sends one packet" to "the server has it in its census" took three
separate defects, all in the *client build*; §11 is the record, in the order
they appeared.

## 2. The wire protocol, as we use it

An AC server binds three UDP sockets (`src/serverms.cpp`, `docs/server-port.md`
§6):

| port | socket | who uses it |
|------|--------|-------------|
| `28762` | `lansock` — `CUBE_SERVINFO_PORT_LAN`, **fixed, machine-wide** | a client's *server browser* ("search LAN", ENet broadcast) |
| `-f` (default `28763`) | game socket, ENet host | the game itself |
| `-f`+1 (`28764`) | `pongsock` — server info | the server browser pinging a known server |

Two quirks of the upstream code that a probe has to know (both verified here):

1. **The reply is the request plus the pong.** `serverms()` builds the answer
   *into the receive buffer after the request*
   (`ucharbuf pi(data,len), po(&data[len], ...)`), so the datagram on the wire is
   `<our request bytes><pong body>`. A client parses from offset 0 and simply
   reads its own ping id and query selector back first. That is why the 16-byte
   capture recorded by T06 — `01 01 01 01 80 14 05 00 00 0a 00 00 06 00 01 00` —
   starts with the 4-byte request instead of the protocol field.
2. **All LAN-info replies leave from `pongsock`**, even when the request arrived
   on `lansock` (the send call names `pongsock`), so a pong for
   `127.0.0.1:28762` shows up from `127.0.0.1:28764`.

Field layout of a standard pong, with the engine's variable-length integers
(`src/protocol.cpp`: one byte for −127…127, else `0x80` + 2 bytes LE, else `0x81`
+ 4 bytes LE; strings are a run of such ints terminated by a `0` int):

```
int   protocol     1300 = SERVER_PROTOCOL_VERSION for AC 1.3.0.2 (ext 104)
int   mode         GMODE_* (0 TDM, 2 DM, 5 CTF, 15 KTF ... src/protocol.h)
int   players      numclients() as the server sees it
int   minremain    minutes left in the current game
str   map          "" when no map is running
str   desc         server description
int   maxclients
int   pongflags    AC 1.3 pong flag bits
[int  query        echo of our EXTPING_* selector]
[str… query payload  EXTPING_NAMELIST: one name per authenticated client,
                     closed by an empty string]
```

**Endian note.** Every field above is written with `putint()`/`putstring()`,
i.e. explicit little-endian byte order, and ENet's own header word is
`ENET_HOST_TO_NET_32`. Nothing in the info path depends on host byte order, so
the big-endian PS3 guest produces and consumes identical datagrams — this is the
property `docs/endian-audit.md` audits for the game messages. AC3DS ships
cross-play on the same stock protocol from another big-endian console
(`docs/feasibility-notes.md`), which is the precedent we lean on.

## 3. The probe: `tools/tests/netplay_probe.py`

Pure python 3, no third-party modules, works on Windows, WSL and Linux.

```bash
python tools/tests/netplay_probe.py 127.0.0.1 28772                 # info socket of the server below
python tools/tests/netplay_probe.py 127.0.0.1 28762 --payload std   # the LAN-info socket
python tools/tests/netplay_probe.py 127.0.0.1 28772 --query namelist  # + player names
python tools/tests/netplay_probe.py 127.0.0.1 28772 --json --expect-protocol 1300
python tools/tests/netplay_probe.py 127.0.0.1 28772 --wait 20       # retry: server start-up
python tools/tests/netplay_probe.py syslog --out srv.log --seconds 300   # server log sink
```

* Default payload = the 16 bytes T06 verified (`--payload t06`); `--payload std`
  is the 4-byte request a real client sends. Only the first int matters (non-zero
  = standard pong, `0` = ext pong); both parse identically.
* Exit codes: `0` pong received (and `--expect-protocol` matched), `2` no reply,
  `3` reply that is not a pong, `4` wrong protocol, `5` usage. Scripts assert on
  the exit code, not on the text.
* `syslog` subcommand: the only **unbuffered** way to watch a running server's
  log (see §4).

## 4. Why the harness starts the server with `-A` and `-LS2`

`scripts/netplay-host-test.sh` needs two non-obvious switches. Both are
upstream features, no patching:

**`-A<file>` — the server parameter file.** `c.needsauth = usemaster ||
mandatory_auth` (`src/server.cpp` `addclient()`). A dedicated server with no
`-m` master already has `usemaster = false` (`src/serverms.cpp`
`servermsinit()`; that is the "server is LAN-only - without connection to
masterserver" line), so a LAN game only needs `mandatory_auth:0` — a documented
server parameter, default **1**, which is exactly what W3-C tripped over when its
client was dropped with *"server requires a valid game account to connect"*.
The harness writes:

```
mandatory_auth:0
```

into `build-ps3-logs/w5d/host/run/w5d-serverparameters.cfg` and passes
`-Aw5d-serverparameters.cfg`. Nothing else is needed: no `-Y` private server key
(the log's "ACTION REQUIRED: you must provide a PRIVATE SERVER KEY" line is
cosmetic for a LAN-only server — no master registration happens, so no key is
used), no `config/authprivate.cfg`, no account.

**`-LS2` — log to UDP `localhost:514` at INFO.** A release build buffers both
stdout and its log file: `src/log.cpp` only `fflush`es under `_DEBUG`, so a
running server's `logs/serverlog_*.txt` stays empty and its redirected stdout
stays empty until the buffer fills or the process exits. The syslog target is
*not* buffered — each line is `sendto()`'d immediately — so the harness runs
`netplay_probe.py syslog --out <file>` and reads the server's own log live.
(This is a property worth fixing in `src/log.cpp` someday; it also costs the PS3
bring-up its TTY evidence if stdout is ever block-buffered.)

## 5. `scripts/netplay-host-test.sh` — host ↔ host, end to end

```bash
scripts/netplay-host-test.sh              # port 28771, 40 s client session
scripts/netplay-host-test.sh -p 28781     # another port
scripts/netplay-host-test.sh --no-client  # stage 1 only (probe), ~10 s
scripts/netplay-host-test.sh -t 25 -k     # shorter session, keep the run dir
```

Run it **from Git Bash on Windows**: the dedicated server is
`build/out/ac_server.exe`, and the client is the WSL/x86-64 build
(`build/out/hostclient/ac_client`, `docs/host-client.md`) — the script re-enters
the `ps3dev` distro through `scripts/wsl.sh` for the client half.

What it does, and what passed (one real run; the map and mode in stage 2
vary between runs because the server picks the next map from `maprot`):

```
=== W5-D netplay host test 2026-12-04T21:27:31Z ===============
port 28771 (info-probe port 28772, LAN-info port 28762)

== [2] server run dir (config copy + packages junction) =============
  config  : 39 files, packages -> vendor/AC/packages (46 map packs)
  params  : .../w5d/host/run/w5d-serverparameters.cfg (mandatory_auth:0)

== [4] start dedicated server ======================================
  cd build-ps3-logs/w5d/host/run && ac_server.exe -f28771 -c8 -n1"W5D netplay test" -Aw5d-serverparameters.cfg -LS2
RESULT: PASS  server booted: 15 log line(s), 'dedicated server started' seen
    logging local AssaultCube server (version -1302, protocol 1300/104) now..
    server is LAN-only - without connection to masterserver
    LAN-only because no master is given
    dedicated server started, waiting for clients...
    added 44 servermaps
  server pid (from netstat): 33372
  listening:  UDP 0.0.0.0:28762 *:* 33372; UDP 0.0.0.0:28771 *:* 33372; UDP 0.0.0.0:28772 *:* 33372;

== [5] stage 1: protocol-1300 info probe ===========================
pong from 127.0.0.1:28772 (attempt 1, 28 bytes, request 0101010180140500000a000006000100)
  protocol   : 1300
  mode       : 0 (TDM)
  players    : 0
  minremain  : 10
  map        : ''
  desc       : ''
  maxclients : 8
  pongflags  : 0x0000
  query      : 1 (namelist)
  namelist   : 0 player(s)
  raw        : 0101010180140500000a00000600010080140500000a000008000100
RESULT: PASS  pong on 127.0.0.1:28772 reports protocol 1300
RESULT: PASS  LAN-info socket answers protocol 1300 too

== [6] stage 2: full client joins over UDP =====================
RESULT: PASS  client log: 'connected to server' (SV_SERVINFO accepted, no account)
  server census while the client is connected:
    players=1  namelist=['unarmed']  map='ac_mines'  mode=KTF
RESULT: PASS  server's own census sees the client (players>=1, name in the namelist)
  client log evidence:
    attempting to adminconnect to 172.25.16.1:28771
    connected to server
    read map packages/maps/official/ac_mines.cgz rev 19 (37 milliseconds)
    server: [172.25.30.24] client connected (XI)

=== netplay host test: ALL STAGES PASSED ===========================
```

and, from the server's own log ledger of that session
(`build-ps3-logs/w5d/host/run/logs/serverlog_*.txt`, flushed when the process
exits):

```
[172.25.30.24] client connected (XI)
[172.25.30.24] unarmed logged in (default), AC: -1302|1604
Game start: deathmatch on ac_urban, 1 players, 10 minutes, mastermode 0, (map rev 20/14434, official, 'getmap' not prepared)
[172.25.30.24] unarmed is on the wrong map: revision 0/0
[172.25.30.24] unarmed is now on the right map: revision 20/14434
```

### How the client connects without an account

Two independent facts, both required:

1. **Server side:** `mandatory_auth:0` in the parameter file (§4), so
   `SV_SERVINFO` carries `req_auth = 0` and
   `if(!sk && req_auth)` in `src/clients2c.cpp:299` does not fire. The server
   then answers `SV_SERVINFO_RESPONSE` with `wantauth = 0`, which
   `src/server.cpp` accepts (`if(!sa->wantauth) sa->success = 1;`) and marks the
   client authenticated by default — hence `logged in (default)` and the client
   appearing in the `EXTPING_NAMELIST` census.
2. **Client side:** the connect command must not be the account-gated one.
   * `connect` → `connectserv()` pops the login menu unless `sk` is set (a
     signed-in account). **No.**
   * `lanconnect` → `connectserv_(NULL)` = `ENET_HOST_BROADCAST`; authentic LAN
     behaviour, and it works host↔host, but a `255.255.255.255` datagram does not
     cross the WSL2 NAT boundary, so it never reaches the Windows server here
     (verified: "attempting to connect over LAN" → "could not connect to
     server").
   * `modconnect` → sets `modprotocol = true` → the client announces protocol
     −1300 (`CUR_PROTOCOL_VERSION`), which a stock server rejects as
     "incompatible game protocol". **No.**
   * **`connectadmin <host> <port>` → `connectserv_(host, port, "", CR_ADMIN)`
     with the normal protocol and no `sk`.** This is what the harness uses. The
     `admin` part only requests a role, which the server downgrades unless the
     admin password matches; the join itself is a plain, non-mod, unauthenticated
     client.

Address: the guest reaches the Windows host at its **default-route gateway**
(`awk '$2=="00000000"' /proc/net/route`, e.g. `172.25.16.1`), not `127.0.0.1`
(which is the guest). The script discovers it inside WSL, so it does not care
when WSL renumbers after a restart.

## 6. `scripts/netplay-rpcs3-test.sh` — across the emulator boundary

```bash
scripts/netplay-rpcs3-test.sh             # both halves, 150 s (server) / 240 s (client)
scripts/netplay-rpcs3-test.sh --only a    # PS3 server -> host probe
scripts/netplay-rpcs3-test.sh --only b -t 200
RPCS3_EMU_DIR=... ACPS3_GAME_ROOT=... scripts/netplay-rpcs3-test.sh
```

* **part A** boots `build/out/ps3/ac_server.self` with `scripts/rpcs3-run.sh`
  and, while it runs, probes `127.0.0.1:28762` and `127.0.0.1:28764` from the
  host (RPCS3 runs the guest on the host's network stack, so the guest's sockets
  *are* host sockets). Verdict: PASS on a pong; FAIL if the guest reaches
  `dedicated server started` but never answers; SKIP with the reason when the
  SELF is missing, `rpcs3.exe` is not where `RPCS3_EMU_DIR` says, or another
  `rpcs3.exe` is already running (a second start truncates the shared
  `log\RPCS3.log` and would clobber that run — other agents use the emulator).
* **part B** starts the host server (§5, `-A` + `-LS2`), stages
  `sleep 8000 "connectadmin 127.0.0.1 <port>"` into the client's install root
  `/dev_hdd0/game/ACPS30001/USRDIR/config/autoexec.cfg` (which `src/main.cpp`
  `execfile()`s during client init — `sleep` schedules on the game clock, so it
  fires once the main loop runs), boots `build/out/ps3client/ac_client.self`, and
  watches the *server's* census (`players >= 1` via the probe, plus
  `[...] client connected` in the syslog capture). The staged cfg is appended to
  a backup and restored afterwards. SKIP reasons: no client SELF, no staged
  `config/`+`packages/` under `ACPS30001/USRDIR` (W5-B owns that staging), emulator
  busy.

## 7. Bots: why stage 3 is a SKIP, not a TODO

The W5-D dispatch asked for a bot added through a server-side cfg (`addbot`) and
seen in the probe/log. In AC 1.3.0.2 that is not reachable, and the check is
purely static:

* The dedicated server is built from `build/config.mk`'s
  `SERVER_SRCS := crypto log protocol serverms server stream tools wizard`
  (used by both `build/Makefile.host` and `build/Makefile.ps3`). **No `bot/`
  translation unit is in it**, so a dedicated server has no bot code at all.
* `addbot`/`addnbot` are defined in `src/bot/botmanager.cpp` and gated by
  `botmode()` → `m_botmode`, i.e. `gamemode` 7/8/12/18–21 (`src/protocol.h:196`),
  which are *offline* game modes of the client's local game.
* A dedicated server has no command input: `src/server.cpp` `main()` has no
  stdin/script loop, and `-C<file>` only supplies more command-line parameters,
  not cubescript commands. Measured, not assumed
  (`build-ps3-logs/w5d/host/cfgtest.log`):

  ```
  $ printf 'f28779
addbot
' > cfgtest.txt && ac_server.exe -Ccfgtest.txt
  reading commandline parameters from file 'cfgtest.txt'
  unknown parameter in file 'cfgtest.txt', line 1: 'f28779'
  unknown parameter in file 'cfgtest.txt', line 2: 'addbot'
  ```

So `addbot` on a netplay server is impossible without adding engine code (a
server-side AI subsystem, which upstream never had). The harness prints the
source proof and SKIPs; nothing to "fix" in the harness. Bots themselves are
fine in the client's offline bot mode — that is a client/renderer matter, not
netplay.

## 8. PS3 netplay today (what the scripts saw)

`scripts/netplay-rpcs3-test.sh --only a -t 90`, on the current tree:

```
  guest TTY markers:
    ACPS3: platform init on PS3 (PSL1GHT), build Dec  4 2026 20:40:11
    ACPS3: install root = /dev_hdd0/game/ACPS30002/USRDIR/
    ACPS3: sysModuleLoad(SYSMODULE_NET) = 0x00000000
    ACPS3: netInitialize() = 0
    ACPS3: dedicated server: args=1, root=/dev_hdd0/game/ACPS30002/USRDIR/, ...
    ACPS3-THR: sl_createthread, pthread_create returned 0
    (88 TTY lines)
RESULT: FAIL  part A: guest reached 'dedicated server started' but never answered a probe (UDP 28762/28764) -- check the guest socket layer, W5-A
```

The guest gets that far — and further than the log excerpt shows:

```
ACPS3: step demoworkerthread created, entering serverslice()
ACPS3: pongsock 1073741848
ACPS3: lansock 1073741849
ACPS3: mastersock -1
ACPS3: sizeof(ENetSocketSet) 128
ACPS3: sizeof(fd_set) 128
ACPS3-THR: thread body entered, fn 934840
```

i.e. **all five threads run and `serverslice()` is entered** (the W4-A stall is
gone), and while the guest runs, netstat on the host shows the emulator holding
the ports:

```
  UDP    0.0.0.0:28762          *:*      21772     <- rpcs3.exe
  UDP    0.0.0.0:28763          *:*      21772
  UDP    0.0.0.0:28764          *:*      21772
```

…yet a host datagram to `:28762`, `:28763` or `:28764` gets no answer, and no
further guest line appears in 100 s. So the remaining gap is between "socket is
bound on the host" and "`serverms()` reads it and replies": the receive path
(`enet_socketset_select` → `enet_socket_receive`, i.e. lv2 `sys_net_select` /
`recvfrom` under RPCS3) is where to look. Bound-but-silent is the signature of a
`select()` that never reports readable (or of a `recvfrom` that returns 0), not
of a bad bind. `src/tools.cpp` already has the tagged-handle `fd_set` helpers
(`acps3_fdset_*`, `SOCKET_FD_MASK`-stripped indices) that this path needs;
whether RPCS3's `sys_net_select` honours them is the open question — W5-A owns
it, and this harness is the test that will flip to PASS the moment a pong comes
back.

### 8.1 The client half: one staged marker test says a lot

`config/autoexec.cfg` in the staged USRDIR really is executed by the PS3 client
(a staged `echo W5D…MARKER` appears in `TTY.log`), so the netplay harness has a
place to put its connect command. But two measurements (W5-D, kept in
`build-ps3-logs/w5d/rpcs3/`) show what happens next:

| staged command | result |
|---|---|
| `echo W5DAUTOEXEC_MARKER` | **runs** — the cfg is read (client TTY line 52) |
| `sleep 5000 "echo W5DSLEEP5000_MARKER" 1` (persistent) | **never fires** (also not with the flag off) |
| `connectadmin 127.0.0.1 <port>` (direct) | **runs**: `attempting to adminconnect to 127.0.0.1:28776`, then `init: localconnect`, then `attempting to connect...`, then `Error sending outgoing packets: Bad file number` |

So on the guest today `sleep`-scheduled commands do not fire at all (the host
client uses exactly this to connect, `src/clientgame.cpp` `updateworld()` /
`lastmillis` is the mechanism to check), and a direct connect is (a) superseded
by the client's own `localconnect()` right after and (b) blocked by the same
socket problem as part A, now with an explicit errno: `Bad file number` coming
out of ENet's send. That is the single most useful line for W5-A — bind
succeeds, send/recv fail — and part B's SKIP message now quotes it verbatim.

`scripts/netplay-rpcs3-test.sh` therefore stages **both** forms and classifies
the outcome: PASS on a server-census hit, FAIL if the guest claims a connection
the server never saw, and a SKIP naming the responsible half otherwise.

## 9. Re-using the harness

* **A new PS3/RPCS3 build**: `scripts/netplay-rpcs3-test.sh` — part A only needs
  a SELF and the emulator.
* **A console on the LAN**: the same probe (`netplay_probe.py <console-ip> 28764`)
  works against a real PS3 running `ac_server.self`, and the client-side connect
  command of §5 works against any host server (`connectadmin <host> <port>`).
* **Another port**: `-p` in both scripts. Remember `28762` is fixed and
  machine-wide: two servers on one host fight over the LAN-info socket (first
  binder wins; the pong of the *other* one still comes from its own `-f`+1).
* **Windows host + WSL guest** is the only cross-OS detail: use the gateway
  address, not `127.0.0.1`.

## 10. Open items

1. **PS3 net reply path** (§8) — **closed in W5-A** (`docs/server-port.md` §10.4:
   the RPCS3 server answers protocol-1300 probes). The same three ENet redirects
   are now in the *client* build too, which is what §11.1 is about.
2. **RPCS3 client netplay** — **closed in W6-B** (§11, the join) and **closed
   in W7-B** (§12, the gameplay on top of it). W6-B left the guest on the
   server's "wrong map" (`ac_arctic2` was not staged, `autodownload 0`), so no
   game state crossed the wire beyond SERVINFO/WELCOME/CONNECT. W7-B pins the
   *server* to a staged map with `maprot`, drives the guest from the console and
   measures the result: the census, the server ledger (`is now on the right
   map`), ~18 position packets a second in the server's recorded demo, a
   console-driven `suicide` that reaches the server, in-game `ps3shot` frames,
   plus offline bots and demo playback on the same binary. The matrix and the
   numbers are in `docs/gameplay.md`; what remains is a *second* client (for
   `SV_SOUND`/`SV_SHOOT` between players) and hardware.
3. **Account auth / master server.** A *listed* server (or one with
   `mandatory_auth:1`, the default) still requires a signed-in client: `sk` from
   `config/authprivate.cfg`, signed by the AC master server
   (`ms.cubers.net`, port 28760 in `PRODUCTION`, 28758 here because
   `PRODUCTION` is off). Nothing in this tree can create such an account
   offline, so all netplay testing stays in LAN mode with `mandatory_auth:0`.
   For a console release this is a *server operator* decision, not a port bug —
   but it does mean a retail server will reject our client unless it is
   authenticated.
4. **Bots on a netplay server** (§7) — impossible upstream; would need new engine
   code. Out of scope unless someone wants AI players for console LAN parties.
5. **LAN discovery across NAT.** `lanconnect` (broadcast) does not reach the
   Windows host from WSL, so the harness uses an explicit address. On a real LAN
   the broadcast path is the one a player uses — worth one manual check on
   hardware.
6. **Server log flushing** (§4). `-LS2` is a workaround; the file/console log
   being block-buffered in release builds also affects PS3 TTY evidence and any
   future crash triage. A one-line `fflush` in `src/log.cpp` would remove the
   workaround (not this task's file).

## 11. W6-B: the RPCS3 client joins a host server — three defects, in order

The W5-D harness was right about the *shape* of the client problem and wrong
about two of its three causes. Getting `netplay-rpcs3-test.sh --only b` from
"the guest executes the staged connect and dies" (§8.1) to **PASS** needed:

| # | symptom | cause | fix (files) |
|---|---|---|---|
| 1 | `Error sending outgoing packets: Bad file number` (EBADF), one line per connect attempt | the **client** build never got W5-A's ENet redirects: it sent `sendmsg`/`recvmsg`/`close` to the LV2 *overlay*, which hands `netSendMsg()` the tagged PSL1GHT handle (`0x4000001a`, not 26) and casts newlib's 64-bit `msghdr` to lv2's `net_msghdr`; it also never redirected `socket`/`select` | `build/Makefile.ps3client`, `build/config-client.mk` (§11.1) |
| 2 | after (1): `Error sending outgoing packets: I/O error` + a per-frame `Error receiving incoming packets: I/O error`; RPCS3 logs `-SYS_NET_ENOTCONN` / `-SYS_NET_EINVAL` and **no bind at all** | ENet's client form of `enet_host_create(NULL, …)` skips `enet_socket_bind()` (POSIX binds implicitly on the first send; **lv2 does not**), and ENet never calls `connect()` either — lv2's `netSendMsg()`/`netRecvMsg()` refuse an unbound/unconnected socket even when the msghdr names a destination | `src/client.cpp` (§11.2) |
| 3 | `sleep`-scheduled commands in `autoexec.cfg` "never fire" (W5-D §8.1) | **not a scheduler bug**: the frame loop was dead (RSX FIFO wedge) and/or the socket layer failed, so `updateworld()` was never reached often enough. Measured: scheduled commands *do* fire, and a staged `sleep 8000 "connectadmin …"` fires at the 5th frame (§11.3) | no code change; `src/clientgame.cpp` only gained the bounded `ACPS3-LOOP:` trace |

### 11.1 Defect 1: the client build was missing W5-A's ENet redirects

`build/Makefile.ps3` (server) and `build/Makefile.ps3client` (client) had drifted:
the server redirected `sendmsg`/`recvmsg`/`close` to the lv2 bridges in
`src/tools.cpp` and added `-Dsocket=acps3_enet_socket -Dselect=acps3_enet_select`;
the client still pointed those three at `scripts/enet-ps3-compat`, and had no
`socket`/`select` redirect. The client rule is now the server's list verbatim:

```make
# (a) the overlay's sockaddr fixes: sin_len, missing sendmsg/recvmsg in libnet.a
-Dbind=enet_ps3_bind -Dconnect=enet_ps3_connect -Daccept=enet_ps3_accept
-Dsendto=enet_ps3_sendto -Drecvfrom=enet_ps3_recvfrom
-Dgetsockname=enet_ps3_getsockname -Dgetpeername=enet_ps3_getpeername
# (b) W6-B / W5-A runtime fixes: these go to src/tools.cpp, not the overlay
-Dsendmsg=acps3_sendmsg -Drecvmsg=acps3_recvmsg -Dclose=acps3_socketclose
-Dsocket=acps3_enet_socket -Dselect=acps3_enet_select
```

Why each one matters is in `docs/server-port.md` §10.3 (items 6-8); the client
symptom that proved it was the `Bad file number` pair. Two checks on the built
ELF, either of which would have caught the drift:

```text
$ ppu-objdump -dr build/out/ps3client/obj/enet_unix.o | grep -E 'R_PPC64_REL24.*(acps3_|enet_ps3_)'
         f8: R_PPC64_REL24   acps3_enet_select     <- enet_socketset_select
         a0: R_PPC64_REL24   acps3_recvmsg          <- enet_socket_receive
         6c: R_PPC64_REL24   acps3_sendmsg          <- enet_socket_send
         64: R_PPC64_REL24   enet_ps3_accept
         58: R_PPC64_REL24   acps3_recvmsg
         4c: R_PPC64_REL24   acps3_enet_select      <- enet_socket_wait
         40: R_PPC64_REL24   enet_ps3_bind
         3c: R_PPC64_REL24   enet_ps3_connect
         28: R_PPC64_REL24   enet_ps3_accept
         24: R_PPC64_REL24   acps3_enet_socket      <- enet_socket_create
         14: R_PPC64_REL24   acps3_socketclose
$ ppu-nm build/out/ps3client/ac_client.elf | grep -E ' acps3_(enet_select|enet_socket|sendmsg|recvmsg|socketclose)$'
000000000031d258 T acps3_enet_select
000000000031d240 T acps3_enet_socket
000000000031d2a0 T acps3_recvmsg
000000000031d288 T acps3_sendmsg
000000000031d2b8 T acps3_socketclose
$ ppu-nm -u build/out/ps3client/ac_client.elf      # (no output: no undefined symbols)
```

The handles ENet hands to `select()` are therefore plain lv2 fds (`socket+1` is
27, not `0x4000001b`), and `FD_SET`'s `socket >> 6` indexes word 0 — the layout
`sys_net_select()` reads. `-DFD_SET=…` still cannot be used (`<sys/select.h>`
re-defines the macro after the command line), which is why the *handle* is what
gets fixed.

Three build-config changes came with it (`build/config-client.mk`):

* **`-DACPS3_POSIX_SHIMS`** — the client had no working `nanosleep()`
  (PSL1GHT's newlib stub), which matters because `src/tools.cpp`'s PS3
  semaphore path (W5-A: `sem_trywait()` + `sl_sleep(1)`) sleeps on every wait.
  It is also what pulls `<errno.h>` into `tools.cpp` through `ps3platform.h`
  (`<time.h>`/`<pthread.h>`), which that file's new lv2 bridges need and the
  client build lacked — the alternative was editing a file this wave does not
  own.
* **`PS3_CLIENT_BRINGUP_DEBUG`** (default 1) → `-DACPS3_THREAD_DEBUG`
  `-DACPS3_CLIENT_LOOP_DEBUG`: the client-side twin of the server's
  `PS3_BRINGUP_DEBUG`. It prints `ACPS3-THR:`/`ACPS3-TOD:`/`ACPS3-SEL:` lines
  from `src/tools.cpp` (write(1, …), no stdio) and the bounded `ACPS3-LOOP:`
  line from `src/clientgame.cpp`. `make … PS3_CLIENT_BRINGUP_DEBUG=0` builds the
  quiet release binary. It also happens to be required to *compile*
  `src/server.cpp` for the client: W5-A left one `acps3_debugputval()` call
  guarded only by `#ifdef PS3` (client build ⇒ undeclared).
* **`-MMD -MP`** plus a `$(CLIENT_MAKEFILE)` dependency (the *first* word of
  `MAKEFILE_LIST`): header edits now rebuild, and a `-D` change still rebuilds
  everything (the makefile is a prerequisite of every object) **without**
  rebuilding the world on every `make` — the `-include`d `.d` files land in
  `MAKEFILE_LIST`, so naming that variable would make every object depend on
  every other object's `.d` file.

### 11.2 Defect 2: lv2 needs the client's ENet socket bound *and* connected

With (1) in place the send error changed from `Bad file number` to
`I/O error`, i.e. the call now reached lv2 and came back with something the
`net_errno` table in `src/tools.cpp` does not name (its `default:` maps to
`EIO`). RPCS3's own log names it exactly (`build-ps3-logs/w6b/part-b-defect2/`):

```text
sys_net_bnet_socket(family=INET, type=DGRAM, protocol=IPPROTO_IP)
sys_net_bnet_setsockopt(s=25, …, SO_NBIO)      <- ENet: NONBLOCK, BROADCAST, RCVBUF, SNDBUF
sys_net_bnet_setsockopt(s=25, …, SO_BROADCAST)
sys_net_bnet_setsockopt(s=25, …, SO_RCVBUF)
sys_net_bnet_setsockopt(s=25, …, SO_SNDBUF)
sys_net_bnet_sendmsg(s=25, …)   -> SYS: 'sys_net_bnet_sendmsg' failed with -SYS_NET_ENOTCONN
sys_net_bnet_recvfrom(s=25, …)  -> SYS: 'sys_net_bnet_recvfrom' failed with -SYS_NET_EINVAL
                                 (and *no* sys_net_bnet_bind and no connect on s=25 at all)
```

`enet_host_create(NULL, …)` is ENet's client form and deliberately skips
`enet_socket_bind()` (POSIX binds a UDP socket implicitly on the first send);
ENet's client path never calls `connect()` either. On lv2 both matter: an
unbound socket cannot receive, and `netSendMsg()` on an unconnected one fails
even though the msghdr carries the destination. `src/client.cpp` now does
explicitly what POSIX does implicitly, under `#ifdef PS3` only:

```cpp
    ENetAddress anyaddress;            // INADDR_ANY:0 -> ENet's *server* branch,
    anyaddress.host = ENET_HOST_ANY;   // i.e. enet_socket_bind() to an ephemeral port
    anyaddress.port = 0;
    clienthost = enet_host_create(&anyaddress, 2, 3, 0, 0);
    ...
    connpeer = enet_host_connect(clienthost, &address, 3, 0);
    if(address.host != ENET_HOST_BROADCAST)
        enet_socket_connect(clienthost->socket, &address);   // default peer, UDP semantics
```

`SO_BROADCAST` is set by ENet on both branches, so `lanconnect` still builds a
broadcast host; a broadcast address cannot be `connect()`ed and is skipped
(that path is inert over the emulator's NAT anyway, §10 item 5). After the fix
the same run logs `sys_net_bnet_bind(s=25)` once, `sys_net_bnet_connect(s=25)`
twice and **14 `sys_net_bnet_sendmsg(s=25)` with no failure line** — the greps
are quoted in §11.4.

### 11.3 Defect 3: the `sleep` scheduler works; the frame loop was what died

W5-D measured "`sleep`-scheduled commands never fire in the guest" (§8.1) and
filed it against `src/clientgame.cpp updateworld()`/`lastmillis`. The bounded
trace added there answers the question in one line per frame. This is W6-A's run
of the W6-B binary, i.e. the RSX FIFO bug still present (the guest wedges on its
first rendered frame):

```text
init: mainloop
ACPS3-LOOP: frame 1 curtime 4439 lastmillis 4439 totalmillis 4439 sleeps 2
ACPS3-LOOP: frame 2 curtime 20   lastmillis 4459 totalmillis 4459 sleeps 0   <- 2 schedules FIRED
ACPS3-LOOP: frame 3 curtime 1556 lastmillis 6015 totalmillis 6015 sleeps 2
ACPS3-LOOP: frame 4 curtime 5    lastmillis 6020 totalmillis 6020 sleeps 1
[ps3gl] FIFO frame 1: ... put=6528 get=6528 ref=0xffffffff                   <- then nothing: RSX wedge
```

So `lastmillis` advances (4439 → 6020), the pending-`sleeps` counter drops
2 → 0 (those commands ran), and the loop simply **stops** a frame later, inside
`gl_drawframe()`. A `sleep 8000` scheduled at init is due once `lastmillis`
passes 8000, so it needs a loop that survives five frames — which the PASSING
run does:

```text
ACPS3-LOOP: frame 5 curtime 5758 lastmillis 8556 totalmillis 8556 sleeps 1
attempting to adminconnect to 127.0.0.1:28771      <- the staged sleep 8000, at lastmillis 8556
```

Nothing in the time path needed changing: the guest's clock is
`sysGetCurrentTime()`, reached through the `gettimeofday()` that `src/tools.cpp`
provides for ENet (`ACPS3-TOD: rc 0`, `sec 1796440547` in every run), and
`lastmillis`/`totalmillis` are driven by `SDL_GetTicks()` in the frame loop,
which works on SDL_PSL1GHT. `sysGetTimebaseFrequency()` — the call that eats
`r1` on this toolchain (`docs/server-port.md` §10.3 item 4) — is on neither path.

### 11.4 The PASS run

```bash
scripts/netplay-rpcs3-test.sh --only b -t 200
```

```text
== part B: host server -> PS3 client ===============================
  host server up on UDP 28771 (probe 28772):
    pong from 127.0.0.1:28772 (attempt 1, 16 bytes, request 01010101)   protocol 1300
  staged .../ACPS30001/USRDIR/config/autoexec.cfg (appended):
    connectadmin 127.0.0.1 28771
    sleep 8000 "connectadmin 127.0.0.1 28771" 1
  guest TTY markers:
    ACPS3: platform init on PS3 (PSL1GHT), build Dec  5 2026 02:58:46
    ACPS3:   config -> found, packages -> found
    ACPS3: netInitialize() = 0
    ACPS3: platform ready
    attempting to adminconnect to 127.0.0.1:28771
    init: localconnect
    connected to server
    (96 TTY lines)
RESULT: PASS  part B: the RPCS3 client joined the host server (server census shows players>=1)
    {"attempts": 1, "bytes": 35, "desc": "", "from": "127.0.0.1:28772",
     "hex": "01010101018014050f010a61635f617263746963320000080001756e61726d65640000",
     "map": "ac_arctic2", "maxclients": 8, "minremain": 10, "mode": 15, "mode_name": "KTF",
     "namelist": ["unarmed"], "players": 1, "pongflags": 0, "protocol": 1300,
     "query": 1, "query_name": "namelist", "request": "0101010101"}
    server: [127.0.0.1] client connected (--)
```

The `build ... 02:58:46` in the first line is the platform layer's own
`__DATE__ __TIME__` (`src/ps3platform.cpp`, which did not change); the client
translation units carrying the fixes are newer. What the census line *is*: an
`EXTPING_NAMELIST` query that the **host server answered about itself** after the
guest joined — `players: 1` (the guest), `namelist: ["unarmed"]` (its AC name),
`map: ac_arctic2`, `mode: 15` (KTF) — the server's own view of its client list,
not anything the client claimed. The server's syslog ledger of the same session
has the AC-level handshake:

```text
<182>AssaultCube[local#28771]: [127.0.0.1] client connected (--)
<182>AssaultCube[local#28771]: [127.0.0.1] unarmed logged in (default), AC: -1302|1484
<182>AssaultCube[local#28771]: [127.0.0.1] unarmed is on the wrong map: revision 0/0
```

`client connected` is the ENet CONNECT; `logged in (default)` is
`SV_SERVINFO_RESPONSE` + `SV_CONNECT` accepted with `mandatory_auth:0` (§5) — a
**complete protocol-1300 join**. `is on the wrong map` is expected and is the
next milestone, not a netplay defect: the server is running `ac_arctic2` (KTF,
from its own `maprot`) and the staged `packages/` does not contain it —

```text
could not read map packages/maps/ac_arctic2.cgz
```

— while the client's `autodownload 0` (staged by the harness) stops it fetching
the map. So the guest renders its own local map while being a full player on the
server.

The guest log's own view of the socket path (grep of that run's `RPCS3.log`;
the file is kept, gitignored, at `build-ps3-logs/w6b/part-b-pass/RPCS3.log`):

```text
$ grep -oE 'sys_net_bnet_(socket|bind|connect|sendmsg|sendto|recvfrom|close)\(s=[0-9]+' RPCS3.log | sort | uniq -c
      1 sys_net_bnet_bind(s=25        <- new: ENet's host socket is bound now
      1 sys_net_bnet_close(s=24
      2 sys_net_bnet_connect(s=25     <- new: connected to 127.0.0.1:28771
     14 sys_net_bnet_sendmsg(s=25     <- 14 protocol commands, none failed
$ grep -E 'sys_net_bnet.*failed with' RPCS3.log
·E ... sys_net_bnet_connect' failed with 0xffffffcf : -SYS_NET_EADDRNOTAVAIL [1]
$ grep -c 'Access violation' RPCS3.log
0
```

(The one failure is socket 24, the media-server/HTTP path trying to connect to
`0.0.0.0` because the guest has no DNS — pre-existing and unrelated.)

Artefacts: `build-ps3-logs/w6b/part-b-pass/` (`TTY.log`, `probe-census.txt`,
`server-syslog.log`, `summary.txt`, `transcript-*.txt`) and
`build-ps3-logs/w6b/part-b-defect2/` (the pre-fix run, same layout, i.e. the
`-SYS_NET_ENOTCONN`/`-SYS_NET_EINVAL` evidence of §11.2). The SELF that booted
in that run is `build/out/ps3client/ac_client.self`, 1 716 352 bytes, sha256
`4e17fedb3b0daca50e58825a2b940ead300e17fdc6b5f2fee5de337bcb17d09d`;
`build-ps3-logs/w6b/NOTES.md` records it together with the hashes of the
following (renderer-only) relink, so a re-run can tell whether it booted the
same binary.

### 11.5 Reproducing, and what is still open

```bash
# 1. host client + renderer (unchanged by this work, must stay green)
scripts/host-client-build.sh --no-deps && tools/tests/render_smoke.sh --no-build
scripts/netplay-host-test.sh                      # host <-> host, all stages

# 2. the two PS3 binaries
scripts/wsl.sh -c 'make -f build/Makefile.ps3 self'
scripts/wsl.sh -c 'make -f build/Makefile.ps3client all'
scripts/wsl.sh -c 'make -f build/Makefile.ps3client check'   # sections, no undefined syms

# 3. across the emulator boundary (needs the user's RPCS3 and no other instance)
scripts/netplay-rpcs3-test.sh                     # parts A + B
scripts/netplay-rpcs3-test.sh --only b -t 200     # just the client
```

Open, in the order they block a playable console game:

1. **Map agreement** (§11.4) — the server must run a map the guest has, or the
   guest must be allowed to fetch it (`autodownload 1`, plus a media server it
   can actually resolve). For test runs the cheapest fix is a server whose
   `maprot` is an official map.
2. **Gameplay on the wire** — with map agreement the next packets (`SV_POS`,
   `SV_CLIENT`, `c2sinfo`, `SV_SOUND`) start flowing; nothing has exercised them
   on the console yet. The host↔host test proves the encoding and
   `docs/endian-audit.md` audits it, but that is the first thing to watch once
   both sides share a map.
3. **Frame-loop survival** (§11.3) — W6-A's RSX FIFO work. The PASSING run
   reached frame 5 and `ps3shot` presented a frame, so the loop now survives
   longer than it did in W5-D; a run that renders continuously is what makes
   gameplay observable at all.
4. **`lanconnect` / LAN discovery over the emulator's NAT** (§10 item 5) — still
   inert; explicit `connectadmin <host> <port>` is the path that works.
5. **The ENet overlay should get W5-A's masking** in
   `scripts/enet-ps3-compat/enet_host_backend.c` (`enet_ps3_sendmsg`,
   `enet_ps3_recvmsg`, `enet_ps3_socketclose` still pass tagged handles and the
   64-bit msghdr). Both builds now bypass them, so this is cleanup for the
   overlay's owner, not a blocker.

## 12. W7-B: gameplay across the emulator boundary (M3)

W6-B stopped at "the guest is in the server's census". The next question is the
one that decides whether this is a *game*: when both sides are on the same map,
does the guest exchange gameplay, can it act, and do the offline paths work on
the same binary? `scripts/rpcs3-gameplay.sh` runs all three legs (`join`, `bots`,
`demo`) and collects the evidence; **`docs/gameplay.md`** is the full matrix and
the numbers. This section is the part that belongs to netplay.

### 12.1 Map agreement: pin the *server*, not the client

The client cannot fetch a map on the console path (`autodownload 0`, no
resolvable media server, §11.4), so the server has to run a map the guest has.
`maprot` can do that with the documented `manual` keyword
(`src/serverfiles.h`), and the server dumps its own decision to
`logs/debug/maprot_debug_verbose.txt` before any client connects:

```text
build-ps3-logs/w7b/hostrun/w7b-maprot.cfg
    * ctf|dm|htf|ktf|lss|osok|pf|surv|tdm|tktf|tlss|tosok|tpf|tsurv manual:1
    ac_desert dm manual:0 time:1 minplayers:1
```

```text
$ awk '/^maprot parameters for: /{m=$4} /modes_auto /{sub(/^  modes_auto /,""); print m": "$0}' \
      build-ps3-logs/w7b/join-20261205-061552/hostrun/logs/debug/maprot_debug_verbose.txt | grep -v ': $'
packages\maps\official\ac_desert: dm
```

44 maps scanned, one playable suggestion. `time:1` is part of the harness, not
decoration: a round has to end for the server to finish and write its demo
(`enddemorecord()` discards < 10 s of play), and that demo is the gameplay
evidence in §12.2. The guest side is `scripts/rpcs3-stage-data.sh`
(`--restore-maps` stages all 44 official maps as evidence, `--map ac_desert`
parks 43 so the client's boot map is deterministic).

With that in place the ledger reads:

```text
[127.0.0.1] client connected (--)
[127.0.0.1] unarmed logged in (default), AC: -1302|1484
[127.0.0.1] unarmed is on the wrong map: revision 0/0
[127.0.0.1] unarmed is now on the right map: revision 19/12629
```

and the server's census (an `EXTPING_NAMELIST` it answers about itself) says
`{"players": 1, "map": "ac_desert", "mode": 2 /* DM */, "protocol": 1300}`.
The `wrong map` line is now transient: it is the guest's *local* map identity
arriving before `SV_MAPCHANGE`.

### 12.2 Gameplay on the wire: the demo census

`demo_save:1` + `demo_path:demos/` (in `w7b-serverparams.cfg`) make the server
record every round; a recording is a packet-level transcript of everything the
server broadcast (`sendpacket(n<0)` → `recordpacket()`). W7-B added
`netplay_probe.py demo` to decode one, so this is checkable without the emulator:

```text
$ python tools/tests/netplay_probe.py demo \
      build-ps3-logs/w7b/join-20261205-061552/demos/20261205_0617_local_ac_desert_1min_DM.dmo
  records : 1473 over 70.0 s (31719 bytes decoded)
  messages:
    SV_POSC2               1220      <- the guest's own position, ~17/s
    SV_CLIENT               248
    SV_DIED                   1      <- the console-driven suicide
    SV_SETTEAM                1
    SV_TIMEUP                 1
    SV_WELCOME                1
    SV_DEMOCHECKSUM           1
```

The same round in the W6-B run (the guest on the wrong map) contains four
records and no gameplay at all — `SV_WELCOME`, `SV_CLIENT`, `SV_TIMEUP`,
`SV_CDIS`. That contrast is the whole of §12.2: `c2sinfo()`'s position packets,
`SV_CLIENT` state and a death event only appear once the maps agree.

The guest sees the same thing from its side (`net-syscalls.txt`, from RPCS3's
lv2 log): `sys_net_bnet_sendmsg` 5 432-6 858 per run, `bind`/`connect` once.
`SV_SOUND`/`SV_SHOOT`/`SV_DAMAGE` do **not** appear, and that is expected with a
single client: those messages exist to tell *other* players what one player did.
They need a second client (host client or a second console) — `docs/gameplay.md`
§6 item 2.

### 12.3 Driving the guest: two cubescript traps

The guest cannot be driven interactively under `--no-gui`, so the harness presses
keys from `config/autoexec.cfg` (the key commands *are* engine commands:
`src/physics.cpp` registers `forward`, `backward`, `left`, `right`, `jump`,
`attack`, `crouch`; `suicide` is a client command). Two details cost a run each:

1. **A quoted string, not a `[ ]` block**: cubescript evaluates a block when the
   argument is fetched, so `sleep 12000 [ forward 1 ]` presses the key at
   `exec()` time and then sleeps on the block's empty result. Symptom: ten sleeps
   scheduled, all consumed, no `echo`, no input (`join-20261205-055454`).
2. **The persist flag (third argument `1`)**: `resetmap()` calls
   `resetsleep()`, which drops every non-persistent sleep, and a map load happens
   at boot *and* again on the server's `SV_MAPCHANGE`. Symptom: the sleep queue
   falls from 12 to 0 by frame 127 (`join-20261205-060759`, aborted).

With both, the TTY shows `W7B-t12-forward-on … W7B-t57-attack-off-done` and the
server answers `[127.0.0.1] unarmed suicided` — a client→server gameplay packet
(`SV_SUICIDE`) that exists only because the console pressed a key, with the
resulting `SV_DIED` broadcast in the demo of that round.

### 12.4 Offline: bots and demo playback on the same binary

Neither needs a server, so both are cheap regression checks for the client:

```text
$ grep -a "Waypoints for map\|Bot connected\|playing demo\|demo playback" \
      build-ps3-logs/w7b/bots-20261205-063353/run/TTY.log.gz \
      build-ps3-logs/w7b/demo-20261205-064013/run/TTY.log.gz
Waypoints for map ac_desert loaded
Bot Deathmatch: It's every man and A.I. for themselves! Dismantle those bots!
Bot connected: Dodging_Bullet
Bot connected: Tomahawk
Bot connected: davek
Bot connected: Kaltenberg
Bot connected: zaiBan
playing demo "demos/20261205_0621_local_ac_desert_0min_DM.dmo"
demo playback finished
```

`mode 8` + `map <map> <minutes>` is the documented bot-game recipe
(`config/admin.cfg` aliases `map` to a `SA_MAP` callvote, which a local server
accepts) and `demo <name>` is the same alias with `mode -1` (`GMODE_DEMO`). One
staging gotcha, fixed in W7-B: `bot/` (`bot_names.txt`, `bot_teams.txt`,
`bot_skill.cfg`, `waypoints/*.wpt`) is game data at the AC root and has to be
staged next to `config/`+`packages/`, otherwise the match runs with five bots
called "Bot" and no waypoints.

### 12.5 Artefacts and what is left

| path (`build-ps3-logs/w7b/`) | what |
|---|---|
| `join-20261205-055454/` | same-map join, no scripted input: bright `ps3shot` frames (26 163 colours), 5 recorded rounds |
| `join-20261205-061552/` | same-map join **with** scripted input: `SV_DIED`, census, ledger, `net-syscalls.txt` |
| `join-20261205-064735/` | repeat of the previous run (PASS again), 8 frames |
| `bots-20261205-062346/` vs `bots-20261205-063353/` | bots **before** and after staging `bot/` (nameless/static vs 5 named bots with waypoints) |
| `demo-20261205-064013/` | demo playback on the guest |
| `<run>/hostrun/` | each join run's server dir: `w7b-maprot.cfg`, `w7b-serverparams.cfg`, `logs/debug/maprot_debug_verbose.txt` (the maprot dump the awk one-liner above reads) |

Open, in the order they block a playable console match:

1. **A second client** — the only way to see `SV_SOUND`, `SV_SHOOT`,
   `SV_DAMAGE`, `SV_EXPLODE` on the wire, and the only way to see a *netplay*
   kill rather than a suicide.
2. **Frame-dump freshness** — `ps3shot` dumps are valid 1280x720 scenes in one
   run and near-black in the next, and consecutive dumps inside a run are
   byte-identical, i.e. the readback returns stale content. Renderer owner
   (W7-A), `docs/gameplay.md` §4.4.
3. **Pinning the client binary** — concurrent waves relink
   `build/out/ps3client/ac_client.self`; the 05:35 relink died on boot in
   `cellGcmSetDefaultCommandBufferAndSegmentWordSize` (null import in RPCS3).
   Use `scripts/rpcs3-gameplay.sh --self <known-good.self>`; the runs above are
   sha256 `718672b4…38fe` (1 720 848 bytes).
4. **Hardware**: `cellPad` input (the console path above bypasses the pad),
   `cellAudio` for relayed sounds, a real LAN join, and `ps3shot` writing to a
   real HDD.
