#!/usr/bin/env python3
# scripts/make-sfo.py -- write a PS3 PARAM.SFO (PSF) for the AC-PS3 release.
#
#   ./scripts/make-sfo.py --role client --out build/pkg/ACPS30001/PARAM.SFO
#   ./scripts/make-sfo.py --role server --out build/pkg/ACPS30002/PARAM.SFO
#   ./scripts/make-sfo.py --dump build/pkg/ACPS30001/PARAM.SFO   # verify one
#   ./scripts/make-sfo.py --list-roles
#
# Why not the SDK's `sfo` tool: it needs $PS3DEV on the host (or WSL) and an XML
# file.  This script is pure Python 3 standard library, so PARAM.SFO can be
# produced and *verified* on any machine, including the one that only zips the
# release.  The byte layout is the one PSL1GHT's `sfo` writes (scripts/samples,
# /opt/ps3dev/bin/sfo.xml) and the one a retail console parses:
#
#   header   20 bytes, little-endian:
#             0x00  magic        "\0PSF"
#             0x04  version      0x00000101
#             0x08  key_table   offset of the key table
#             0x0c  data_table  offset of the value table
#             0x10  count       number of entries
#   entry    16 bytes each, little-endian:
#             +0  key_offset  (u16, into the key table)
#             +2  fmt         (u16, 0x0204 = UTF-8 string, 0x0404 = integer)
#             +4  len         (u32, bytes actually used, NUL included for strings)
#             +8  max_len     (u32, bytes reserved)
#             +c  data_offset (u32, into the data table)
#   key table  NUL-terminated ASCII keys, in entry order
#   data table values, 4-byte aligned; integers are 4-byte LITTLE-endian
#
# Integer endianness is the one thing every PSF writer gets to argue about.
# It is little-endian, verified against a retail PSN PARAM.SFO (NPEB00342,
# "resident evil 4": BOOTABLE 01 00 00 00, PARENTAL_LEVEL 09 00 00 00,
# RESOLUTION 37 00 00 00 -> 1, 9, 55) and against PSL1GHT's own `sfo -f`
# (/opt/ps3dev/bin/sfo.xml -> RESOLUTION 3f 00 00 00 = 63).  The SDK tool's
# *reader* (`sfo -l`) prints those same bytes as big-endian numbers, which is
# why a file written BE "looks fine" there and would still be wrong on the
# console; docs/packaging.md §6 records the check.
#
# The writer is deterministic (no timestamps, keys sorted) so two runs on the
# same input produce byte-identical PARAM.SFO files.  --dump re-parses the file
# from disk and prints every field, which is how the release script verifies
# what it just wrote instead of trusting it.
#
# Owned by W3-D.  See docs/packaging.md.

import argparse
import os
import struct
import sys

SFO_MAGIC = b"\x00PSF"
SFO_VERSION = 0x00000101

# entry format codes
FMT_UTF8 = 0x0204      # NUL-terminated string
FMT_INT = 0x0404       # 4-byte little-endian integer

ALIGN = 4


def align(n, a=ALIGN):
    return (n + (a - 1)) // a * a


# ---------------------------------------------------------------------------
# roles: which title a given build installs as
# ---------------------------------------------------------------------------
#
# PLATFORM DECISION (docs/packaging.md §2): the port installs as TWO titles,
# because the XMB cannot pass command-line arguments to an installed app:
#
#   client  ACPS30001  "AssaultCube PS3"            ac_client.self -> EBOOT.BIN
#   server  ACPS30002  "AssaultCube PS3 Dedicated"  ac_server.self -> EBOOT.BIN
#
# CATEGORY is HG ("homebrew game"), which is what PSL1GHT's own template
# (/opt/ps3dev/bin/sfo.xml) and every homebrew PKG use.  GD marks *game data*
# (a non-bootable disc-game data folder), so it is wrong for an app the XMB has
# to launch.  --category GD exists for experiments, not for releases.
ROLES = {
    "client": {
        "title_id": "ACPS30001",
        "title": "AssaultCube PS3",
    },
    "server": {
        "title_id": "ACPS30002",
        "title": "AssaultCube PS3 Dedicated",
    },
}

DEFAULT_APP_VER = "01.00"
DEFAULT_VERSION = "01.00"
DEFAULT_CATEGORY = "HG"
DEFAULT_PARENTAL_LEVEL = 0   # every hardware-verified sample PKG (ioquake3, Mayo's) uses 0; 3 bounces to XMB on consoles with parental control enabled
DEFAULT_RESOLUTION = 63          # 1080p / all modes, what PSL1GHT uses
DEFAULT_SOUND_FORMAT = 279       # LPCM 2ch 48kHz + AC3/DTS bits, SDK default
# 01.8000 like the hardware-verified ioquake3 homebrew PKGs: a higher value
# (e.g. 04.9300) makes the XMB flag the installed entry as "Corrupted Data"
# on consoles running older firmware (HEN supports < 4.93).
DEFAULT_PS3_SYSTEM_VER = "01.8000"
DEFAULT_ATTRIBUTE = 0
DEFAULT_BOOTABLE = 1

LICENSE_TEXT = (
    "AssaultCube PS3 engine-only port. The AssaultCube engine (AssaultCube "
    "1.3.0.2) is distributed under a zlib-style license; the game media "
    "(maps, textures, sounds, models) is NOT included and must come from the "
    "user's own legally obtained AssaultCube 1.3.0.2 installation. See "
    "README.txt in this package and https://assault.cubers.net/docs/license.html"
)


def content_id(title_id, region="UP0001"):
    """CONTENTID for NPDRM/PKG builds: <region>-<titleid>_00-<16 chars>."""
    return "%s-%s_00-%s" % (region, title_id, "0" * 16)


# ---------------------------------------------------------------------------
# writer
# ---------------------------------------------------------------------------
def build_sfo(fields):
    """fields: list of (key, fmt, value) -> PARAM.SFO bytes.

    value is `str` for FMT_UTF8, `int` for FMT_INT.
    """
    entries = []
    for key, fmt, value in sorted(fields, key=lambda f: f[0]):
        if fmt == FMT_UTF8:
            raw = value.encode("utf-8") + b"\0"
        elif fmt == FMT_INT:
            raw = struct.pack("<I", value & 0xFFFFFFFF)
        else:
            raise ValueError("unknown format 0x%04x for %s" % (fmt, key))
        entries.append((key, fmt, raw))

    # key table
    keys = bytearray()
    key_offsets = []
    for key, _, _ in entries:
        key_offsets.append(len(keys))
        keys += key.encode("ascii") + b"\0"

    key_table_off = 20 + 16 * len(entries)
    data_table_off = key_table_off + len(keys)
    data_table_off = align(data_table_off)
    keys += b"\0" * (data_table_off - key_table_off - len(keys))

    # data table.  maxlen is the RESERVED size (Sony's fixed per-key maximums,
    # as in retail and working homebrew SFOs), not the aligned used length --
    # e.g. TITLE reserves 0x80, TITLE_ID 0x10, LICENSE 0x200.  Data is padded
    # to the reserved size, so the next entry's offset follows it.
    UTF8_MAX = {
        "APP_VER": 0x08, "CATEGORY": 0x04, "LICENSE": 0x200,
        "PS3_SYSTEM_VER": 0x08, "TITLE": 0x80, "TITLE_ID": 0x10,
        "VERSION": 0x08,
    }
    data = bytearray()
    index = bytearray()
    for (key, fmt, raw), koff in zip(entries, key_offsets):
        doff = len(data)
        maxlen = 4 if fmt == FMT_INT else UTF8_MAX.get(key, align(len(raw)))
        if len(raw) > maxlen:
            raise ValueError("value of %s (%d bytes) exceeds reserved max %d" % (key, len(raw), maxlen))
        data += raw
        data += b"\0" * (maxlen - len(raw))
        index += struct.pack("<HHIII", koff, fmt, len(raw), maxlen, doff)

    header = SFO_MAGIC + struct.pack("<IIII", SFO_VERSION, key_table_off,
                                     data_table_off, len(entries))
    out = header + bytes(index) + bytes(keys) + bytes(data)
    assert len(out) == data_table_off + len(data)
    return out


def parse_sfo(blob):
    """Parse PARAM.SFO bytes -> list of (key, fmt, raw_value_bytes)."""
    if len(blob) < 20 or blob[:4] != SFO_MAGIC:
        raise ValueError("not a PARAM.SFO (bad magic)")
    version, key_off, data_off, count = struct.unpack("<IIII", blob[4:20])
    if version != SFO_VERSION:
        # warn but keep going; other 0x0101xxxx revisions share the layout
        sys.stderr.write("warning: unexpected PSF version 0x%08x\n" % version)
    fields = []
    for i in range(count):
        base = 20 + 16 * i
        koff, fmt, used, maxlen, doff = struct.unpack("<HHIII", blob[base:base + 16])
        end = blob.index(b"\0", key_off + koff)
        key = blob[key_off + koff:end].decode("ascii")
        raw = blob[data_off + doff:data_off + doff + used]
        if len(raw) != used:
            raise ValueError("entry %d (%s) runs past end of file" % (i, key))
        fields.append((key, fmt, raw))
    return fields


def describe(fmt, raw):
    if fmt == FMT_INT:
        if len(raw) != 4:
            return "<bad integer length %d>" % len(raw)
        value = struct.unpack("<I", raw)[0]
        return "%d (0x%08x)" % (value, value)
    if fmt == FMT_UTF8:
        return raw.rstrip(b"\0").decode("utf-8", "replace")
    return "<fmt 0x%04x> %r" % (fmt, raw)


def dump(path, show_raw=False):
    with open(path, "rb") as f:
        blob = f.read()
    try:
        fields = parse_sfo(blob)
    except ValueError as exc:
        print("FAIL %s: %s" % (path, exc))
        return 1
    version, key_off, data_off, count = struct.unpack("<IIII", blob[4:20])
    print("%s" % path)
    print("  size %d bytes, %d entries, PSF version 0x%08x, "
          "key table @0x%x, data table @0x%x" % (len(blob), count, version, key_off, data_off))
    print("  %-18s %-21s %-6s %s" % ("KEY", "VALUE", "FMT", "LEN/MAX"))
    ok = True
    for key, fmt, raw in fields:
        maxlen = None
        for i in range(count):
            base = 20 + 16 * i
            koff, f2, used, mlen, doff = struct.unpack("<HHIII", blob[base:base + 16])
            if f2 == fmt and used == len(raw):
                end = blob.index(b"\0", key_off + koff)
                if blob[key_off + koff:end].decode("ascii") == key:
                    maxlen = mlen
                    break
        fmtname = {FMT_UTF8: "utf8", FMT_INT: "int"}.get(fmt, "0x%04x" % fmt)
        print("  %-18s %-21s %-6s %d/%s" % (key, describe(fmt, raw)[:21], fmtname,
                                            len(raw), maxlen))
        if maxlen is not None and maxlen < len(raw):
            ok = False
        if fmt == FMT_INT and len(raw) != 4:
            ok = False
        if show_raw:
            print("      raw: %s" % raw.hex())
    print("  layout: %s" % ("OK" if ok else "BROKEN"))
    return 0 if ok else 1


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main(argv):
    ap = argparse.ArgumentParser(
        description="Write (or verify) a PS3 PARAM.SFO for the AC-PS3 port.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__)
    ap.add_argument("--role", choices=sorted(ROLES), default="client",
                    help="which title to describe (default: client)")
    ap.add_argument("--title-id", help="override TITLE_ID (9 chars, e.g. ACPS30001)")
    ap.add_argument("--title", help="override TITLE")
    ap.add_argument("--app-ver", default=DEFAULT_APP_VER)
    ap.add_argument("--version", dest="app_version", default=DEFAULT_VERSION)
    ap.add_argument("--category", default=DEFAULT_CATEGORY,
                    help="CATEGORY, default HG (homebrew game)")
    ap.add_argument("--attribute", type=int, default=DEFAULT_ATTRIBUTE)
    ap.add_argument("--bootable", type=int, default=DEFAULT_BOOTABLE)
    ap.add_argument("--parental-level", type=int, default=DEFAULT_PARENTAL_LEVEL)
    ap.add_argument("--resolution", type=int, default=DEFAULT_RESOLUTION)
    ap.add_argument("--sound-format", type=int, default=DEFAULT_SOUND_FORMAT)
    ap.add_argument("--ps3-system-ver", default=DEFAULT_PS3_SYSTEM_VER)
    ap.add_argument("--license-text", default=LICENSE_TEXT)
    ap.add_argument("--content-id", help="CONTENTID (default derived from TITLE_ID)")
    ap.add_argument("--no-content-id", action="store_true",
                    help="omit CONTENT_ID (folder installs only)")
    ap.add_argument("--region", default="UP0001", help="CONTENTID region prefix")
    ap.add_argument("-o", "--out", help="PARAM.SFO to write (default: stdout is avoided; "
                                        "use --dump for a bare check)")
    ap.add_argument("--print", dest="print_after", action="store_true",
                    help="print the parsed result after writing")
    ap.add_argument("--dump", metavar="FILE", help="parse and print an existing PARAM.SFO")
    ap.add_argument("--raw", action="store_true", help="with --dump: also print raw bytes")
    ap.add_argument("--list-roles", action="store_true")
    args = ap.parse_args(argv)

    if args.list_roles:
        for name in sorted(ROLES):
            print("%-7s TITLE_ID=%-9s TITLE=%s" % (name, ROLES[name]["title_id"],
                                                   ROLES[name]["title"]))
        return 0

    if args.dump:
        return dump(args.dump, args.raw)

    role = ROLES[args.role]
    title_id = args.title_id or role["title_id"]
    title = args.title or role["title"]
    if len(title_id) != 9:
        ap.error("TITLE_ID must be exactly 9 characters (%r is %d)"
                 % (title_id, len(title_id)))

    fields = [
        ("APP_VER", FMT_UTF8, args.app_ver),
        ("ATTRIBUTE", FMT_INT, args.attribute),
        ("BOOTABLE", FMT_INT, args.bootable),
        ("CATEGORY", FMT_UTF8, args.category),
        ("LICENSE", FMT_UTF8, args.license_text),
        ("PARENTAL_LEVEL", FMT_INT, args.parental_level),
        ("PS3_SYSTEM_VER", FMT_UTF8, args.ps3_system_ver),
        ("RESOLUTION", FMT_INT, args.resolution),
        ("SOUND_FORMAT", FMT_INT, args.sound_format),
        ("TITLE", FMT_UTF8, title),
        ("TITLE_ID", FMT_UTF8, title_id),
        ("VERSION", FMT_UTF8, args.app_version),
    ]
    if not args.no_content_id:
        cid = args.content_id or content_id(title_id, args.region)
        if len(cid) != 36:
            ap.error("CONTENT_ID must be 36 characters (%r is %d)" % (cid, len(cid)))
        fields.append(("CONTENT_ID", FMT_UTF8, cid))

    blob = build_sfo(fields)

    if not args.out:
        ap.error("nothing to do: give --out PATH (write) or --dump FILE (verify)")

    outdir = os.path.dirname(os.path.abspath(args.out))
    if outdir and not os.path.isdir(outdir):
        os.makedirs(outdir)
    with open(args.out, "wb") as f:
        f.write(blob)

    # never trust the writer: parse the bytes back off disk before claiming OK
    with open(args.out, "rb") as f:
        back = parse_sfo(f.read())
    got = dict((k, describe(fmt, raw)) for k, fmt, raw in back)
    for key, fmt, value in fields:
        want = describe(fmt, value.encode("utf-8") + b"\0" if fmt == FMT_UTF8
                        else struct.pack("<I", value & 0xFFFFFFFF))
        if got.get(key) != want:
            sys.stderr.write("FAIL %s: wrote %r, read back %r\n" % (key, want, got.get(key)))
            return 1

    print("wrote %s (%d bytes, %d fields) role=%s TITLE_ID=%s TITLE=%r"
          % (args.out, len(blob), len(fields), args.role, title_id, title))
    if args.print_after:
        return dump(args.out, args.raw)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
