# Netplay: protocol 1300 on the wire (W5-D)

How we prove that this port really speaks AssaultCube's retail **protocol 1300**
(ext 104) — on the host today, and against an RPCS3-booted PS3 binary as those
bring-ups land. Everything here is a test harness: no `src/` file is patched by
this document's scripts.

* Files: `tools/tests/netplay_probe.py`, `scripts/netplay-host-test.sh`,
  `scripts/netplay-rpcs3-test.sh`, this document.
* Artefacts (gitignored): `build-ps3-logs/w5d/host/**`,
  `build-ps3-logs/w5d/rpcs3/**`.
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
| 4 | RPCS3-booted `ac_server.self` answers a host probe | **FAIL (owner: W5-A)** | guest reaches `dedicated server started`, binds 28762/63/64 on the host, but never answers: `probe-28762.txt` "no reply" (§8) |
| 5 | RPCS3-booted `ac_client.self` joins a host server | **prepared, blocked** | part B stages the connect cfg (exec'd: marker test §8.1) and watches the server census; the guest's own socket send then fails with `Error sending outgoing packets: Bad file number` — same lv2 gap as #4 (W5-A), plus a dead `sleep` scheduler (W5-B) |
| 6 | cross-play with retail PC clients | **expected, unproven** | the same wire format and the same `mandatory_auth` switch a retail server uses; AC3DS ships cross-play on stock 1300 (`docs/feasibility-notes.md`) |

Stages 1–2 are re-runnable at any time on this machine; 4–5 depend on the PS3
bring-up (waves 4/5) and degrade to a printed SKIP with the reason, never to a
silent pass.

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

1. **PS3 net reply path** (§8) — the one blocking item for console netplay; W5-A.
   Bound ports, no pong. The probe, the script and the expected output are ready.
2. **RPCS3 client netplay** — prepared (part B) but unproven, and now pinned
   to two concrete defects (§8.1): the guest's `sleep` scheduler never fires a
   scheduled command, and its socket send fails with `Bad file number`. The data
   staging (`config/`+`packages/` under `/dev_hdd0/game/ACPS30001/USRDIR`) is in
   place and `config -> found, packages -> found` is logged.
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
