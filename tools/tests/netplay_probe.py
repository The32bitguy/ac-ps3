#!/usr/bin/env python3
# netplay_probe.py -- AssaultCube network probe (protocol 1300 / ext 104).
#
# Sends the AssaultCube *server info request* over UDP to a running server and
# decodes the pong with the engine's own variable-length integer encoding
# (src/protocol.cpp putint()/getint(): 1 byte for -127..127, else 0x80 + 2 bytes
# little-endian, else 0x81 + 4 bytes little-endian; strings are a run of putint
# characters terminated by a 0 int).  It is the remote twin of what
# `src/serverms.cpp serverms()` answers on the LAN-info socket
# (CUBE_SERVINFO_PORT_LAN = 28762) and the server-info socket (port+1 = 28764):
#
#   request : <int != 0> [<int query>]...      (only the first int is required)
#   pong    : protocol  : int   SERVER_PROTOCOL_VERSION, 1300 for AC 1.3.0.2
#             mode      : int   0=DM 1=TDM ... (modenames[] in src/game.cpp)
#             players   : int   numclients() as the server sees them
#             minremain : int   minutes left in the current game
#             map       : str   current map name ("" when none is loaded yet)
#             desc      : str   server description
#             maxclients: int   configured client slots
#             pongflags : int   AC 1.3 pong flag bits
#             [query    : int   echo of the request's ext query]
#             [ext...]          EXT_ACK/EXT_VERSION block or an ext payload
#
# The bytes this probe sends by default are exactly the ones W5-D/T06 verified on
# this project (payload 't06'): 01 01 01 01 80 14 05 00 00 0a 00 00 06 00 01 00.
# Only the first int of a request matters to the engine -- the rest is the optional
# ext-query selector -- so '--payload std' (01 01 01 01) behaves the same for the
# leading fields and '--query' picks a specific ext reply.
#
# No third-party modules; python3 is enough (Linux, WSL, Windows).
#
#   tools/tests/netplay_probe.py 127.0.0.1 28771
#   tools/tests/netplay_probe.py --host 127.0.0.1 --port 28762 --expect-protocol 1300 --json
#   tools/tests/netplay_probe.py 127.0.0.1 28771 --wait 15     # retry until a pong arrives
#
# Exit codes: 0 pong received (and --expect-protocol matched, if given),
#             2 no reply / timeout, 3 reply that does not parse as a pong,
#             4 pong but wrong protocol, 5 bad command line.
import argparse
import json
import socket
import struct
import sys
import time

PROTOCOL_VERSION = 1300          # SERVER_PROTOCOL_VERSION, src/protocol.h
EXT_VERSION = 104                # src/protocol.h

# request payloads ---------------------------------------------------------
PAYLOADS = {
    # the 16 bytes recorded by T06 as a working protocol-1300 probe
    "t06": bytes([0x01, 0x01, 0x01, 0x01, 0x80, 0x14, 0x05, 0x00, 0x00, 0x0a,
                  0x00, 0x00, 0x06, 0x00, 0x01, 0x00]),
    # the minimal request used in docs/server-port.md 2.5
    "std": bytes([0x01, 0x01, 0x01, 0x01]),
}
# EXTPING_* selectors (src/protocol.h)
QUERIES = {"nop": 0, "namelist": 1, "serverinfo": 2, "maprot": 3, "uplinkstats": 4}
# the GMODE_* enum, src/protocol.h (0-based; GMODE_DEMO is -1)
MODENAMES = ["TDM", "COOPEDIT", "DM", "SURV", "TSURV", "CTF", "PF", "BOTTEAMDM",
             "BOTDM", "LSS", "OSOK", "TOSOK", "BOTOSOK", "HTF", "TKTF", "KTF",
             "TPF", "TLSS", "BOTPF", "BOTLSS", "BOTTSURV", "BOTTOSOK"]


def putint(n):
    """Engine putint(): variable-length little-endian, sign-carrying."""
    if -127 < n < 128:
        return bytes([n & 0xFF])
    if -0x8000 <= n < 0x8000:
        return bytes([0x80, n & 0xFF, (n >> 8) & 0xFF])
    return bytes([0x81]) + struct.pack("<i", n)


class Buf:
    def __init__(self, data):
        self.d = data
        self.i = 0

    def get(self):
        if self.i >= len(self.d):
            raise ValueError("buffer underrun at offset %d" % self.i)
        b = self.d[self.i]
        self.i += 1
        return b

    def getint(self):
        """Engine getint(): note the (char) cast, so 0x80 -> -128 and 0x81 -> -127."""
        c = self.get()
        s = c - 256 if c > 127 else c          # (char) cast
        if s == -128:
            lo = self.get()
            hi = self.get()
            n = lo | ((hi - 256 if hi > 127 else hi) << 8)
            return n, 3
        if s == -127:
            return struct.unpack("<i", bytes([self.get() for _ in range(4)]))[0], 5
        return s, 1

    def getstr(self):
        out = []
        while True:
            n, used = self.getint()
            if n == 0:
                return "".join(out), used
            if used != 1 or n < 0:
                raise ValueError("string character is not a printable codepoint")
            out.append(chr(n))

    def remaining(self):
        return len(self.d) - self.i


def decode_pong(data, echo=0):
    """Decode a standard (non-ext) server info pong. Returns a dict.

    Quirk of the engine (src/serverms.cpp serverms()): the reply is built *into
    the receive buffer after the request*, i.e. on the wire the answer is

        <our request bytes, verbatim> <pong body>

    so the pong body starts at offset len(request) -- that is what `echo` is.
    A client parses the same bytes from offset 0: the first ints it reads are its
    own ping id and query selector, which is why
    `01 01 01 01 80 14 05 ...` (the T06 capture) starts with the request echo.
    """
    b = Buf(data[echo:])
    res = {"bytes": len(data), "hex": data.hex(), "echo": echo}
    res["protocol"] = b.getint()[0]
    res["mode"] = b.getint()[0]
    res["players"] = b.getint()[0]
    res["minremain"] = b.getint()[0]
    if res["protocol"] < 0:
        raise ValueError("not a standard pong (leading int is %d, expected the protocol)"
                         % res["protocol"])
    res["map"], _ = b.getstr()
    res["desc"], _ = b.getstr()
    res["maxclients"] = b.getint()[0]
    res["pongflags"] = b.getint()[0]
    res["mode_name"] = (MODENAMES[res["mode"]]
                        if 0 <= res["mode"] < len(MODENAMES) else "?")
    if b.remaining():
        res["query"] = b.getint()[0]
        qname = {v: k for k, v in QUERIES.items()}.get(res["query"], str(res["query"]))
        res["query_name"] = qname
        if b.remaining():
            q = Buf(b.d[b.i:])
            if res["query"] == QUERIES["namelist"]:
                # extping_namelist() (src/server.cpp) sends one string per
                # authenticated client, in slot order, closed by an empty string;
                # there is no count, the pong's 'players' field bounds the loop.
                res["namelist"] = []
                for _ in range(max(0, res["players"])):
                    try:
                        name, _ = q.getstr()
                    except ValueError:
                        break
                    if not name:
                        break
                    res["namelist"].append(name)
            res["payload_bytes"] = b.remaining()
    return res


def probe(host, port, payload, timeout, wait=0.0):
    """Send one request; return (decoded_dict, raw_bytes, src, attempts)."""
    deadline = time.time() + max(wait, 0.0)
    attempt = 0
    while True:
        attempt += 1
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(timeout)
        try:
            s.sendto(payload, (host, port))
            data, src = s.recvfrom(4096)
            if len(data) > len(payload):
                try:
                    return decode_pong(data, len(payload)), data, src, attempt
                except ValueError:
                    pass                      # not an echo-prefixed reply; try offset 0
            return decode_pong(data, 0), data, src, attempt
        except socket.timeout:
            if time.time() >= deadline:
                return None, None, None, attempt
            time.sleep(0.25)
        except OSError as e:
            if time.time() >= deadline:
                raise
            time.sleep(0.25)
            lastwarn = e
        finally:
            s.close()


def syslog_listen(port, out, seconds):
    """Collect the server's syslog/UDP log stream (src/log.cpp: localhost:514).

    A release build buffers stdout and its log *file* (log.cpp only fflushes
    under _DEBUG), so the only unbuffered server-side log a harness can read
    from a running server is this UDP stream: start the server with
    `-LS<level>` (0=DEBUG, 2=INFO) and everything it logs at or above that level
    is datagram'd to 127.0.0.1:514 immediately.
    """
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.settimeout(1.0)
    deadline = time.time() + seconds if seconds > 0 else None
    fh = open(out, "a", buffering=1, encoding="utf-8", errors="replace") if out else None
    n = 0
    try:
        while deadline is None or time.time() < deadline:
            try:
                data, _src = s.recvfrom(4096)
            except socket.timeout:
                continue
            line = data.decode("utf-8", "replace").rstrip("\r\n")
            n += 1
            if fh:
                fh.write(line + "\n")
            else:
                print(line)
    except KeyboardInterrupt:
        pass
    finally:
        s.close()
        if fh:
            fh.close()
    print("netplay_probe: syslog listener on 127.0.0.1:%d wrote %d line(s) to %s"
          % (port, n, out or "stdout"), file=sys.stderr)
    return 0


def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    if argv and argv[0] == "syslog":
        ap2 = argparse.ArgumentParser(
            prog="netplay_probe.py syslog",
            description="collect the AssaultCube server's syslog/UDP log stream "
                        "(localhost:514) -- the only unbuffered log a running "
                        "release server emits; start the server with -LS<level>")
        ap2.add_argument("--port", type=int, default=514)
        ap2.add_argument("--out", default=None, help="append lines to this file instead of stdout")
        ap2.add_argument("--seconds", type=float, default=0, help="stop after N seconds (0 = run until killed)")
        a2 = ap2.parse_args(argv[1:])
        return syslog_listen(a2.port, a2.out, a2.seconds)

    ap = argparse.ArgumentParser(
        description="AssaultCube protocol-1300 server info probe (UDP)",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="exit: 0 pong ok, 2 no reply, 3 unparsable reply, 4 wrong protocol, 5 usage\n"
               "subcommand: netplay_probe.py syslog [--port 514] [--out FILE] [--seconds N]")
    ap.add_argument("host_pos", nargs="?", help="server address (default 127.0.0.1)")
    ap.add_argument("port_pos", nargs="?", type=int, help="server port (default 28762, the LAN-info port)")
    ap.add_argument("--host", default=None)
    ap.add_argument("--port", type=int, default=None)
    ap.add_argument("--payload", default="t06", choices=sorted(PAYLOADS) + ["hex"],
                    help="request bytes (default t06 = the 16-byte probe this project verified)")
    ap.add_argument("--hex", dest="hexbytes", default=None,
                    help="with --payload hex: the request bytes as hex, e.g. 01010101")
    ap.add_argument("--query", default=None, choices=sorted(QUERIES),
                    help="append an EXTPING_* selector to a 'std' payload")
    ap.add_argument("--timeout", type=float, default=2.0, help="per-attempt UDP timeout (s)")
    ap.add_argument("--wait", type=float, default=0.0,
                    help="keep retrying until this many seconds pass (server start-up)")
    ap.add_argument("--retries", type=int, default=None, help=argparse.SUPPRESS)
    ap.add_argument("--expect-protocol", type=int, default=None,
                    help="fail (exit 4) unless the pong reports this protocol")
    ap.add_argument("--json", action="store_true", help="print one JSON object instead of lines")
    ap.add_argument("--raw", action="store_true", help="also print the raw pong bytes")
    args = ap.parse_args(argv)

    host = args.host or args.host_pos or "127.0.0.1"
    port = args.port if args.port is not None else (args.port_pos if args.port_pos is not None else 28762)

    if args.payload == "hex":
        if not args.hexbytes:
            ap.error("--payload hex needs --hex <hexbytes>")
        try:
            payload = bytes.fromhex(args.hexbytes.replace(" ", ""))
        except ValueError:
            ap.error("--hex is not valid hex")
    else:
        payload = PAYLOADS[args.payload]
    if args.query:
        if args.payload != "std":
            ap.error("--query only combines with --payload std")
        payload = payload + putint(QUERIES[args.query])

    try:
        res, raw, src, attempts = probe(host, port, payload, args.timeout,
                                        args.wait or (0.0 if not args.retries else 0.0))
    except ValueError as e:
        print("netplay_probe: %s" % e, file=sys.stderr)
        return 3

    if res is None:
        print("netplay_probe: no reply from %s:%d after %d attempt(s) (%d bytes sent)"
              % (host, port, attempts, len(payload)), file=sys.stderr)
        return 2

    if args.json:
        res.update({"host": host, "port": port, "from": "%s:%d" % src,
                    "attempts": attempts, "request": payload.hex()})
        print(json.dumps(res, sort_keys=True))
    else:
        print("pong from %s:%d (attempt %d, %d bytes, request %s)"
              % (src[0], src[1], attempts, len(raw), payload.hex()))
        print("  protocol   : %d%s" % (res["protocol"],
                                       "" if res["protocol"] == PROTOCOL_VERSION
                                       else "   <-- NOT %d" % PROTOCOL_VERSION))
        print("  mode       : %d (%s)" % (res["mode"], res["mode_name"]))
        print("  players    : %d" % res["players"])
        print("  minremain  : %d" % res["minremain"])
        print("  map        : %r" % res["map"])
        print("  desc       : %r" % res["desc"])
        print("  maxclients : %d" % res["maxclients"])
        print("  pongflags  : 0x%04x" % (res["pongflags"] & 0xFFFF))
        if "query" in res:
            print("  query      : %d (%s)" % (res["query"], res["query_name"]))
        if "namelist" in res:
            print("  namelist   : %d player(s)%s"
                  % (len(res["namelist"]),
                     (": " + ", ".join(res["namelist"])) if res["namelist"] else ""))
        elif "payload_bytes" in res:
            print("  payload    : %d byte(s) of query %d data"
                  % (res["payload_bytes"], res["query"]))
        if args.raw:
            print("  raw        : %s" % raw.hex())

    if args.expect_protocol is not None and res["protocol"] != args.expect_protocol:
        print("netplay_probe: FAIL expected protocol %d, got %d"
              % (args.expect_protocol, res["protocol"]), file=sys.stderr)
        return 4
    return 0


if __name__ == "__main__":
    sys.exit(main())
