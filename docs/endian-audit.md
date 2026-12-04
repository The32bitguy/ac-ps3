# Big-endian serialization audit & endian layer (T03)

Scope: every place in `src/` that writes or reads a multi-byte value to/from disk or the network,
the on-disk endianness of each format, what the current code does on the PS3's big-endian PPU, and
the conversion layer that now centralises the fix.

Owner: T03 (`docs/endian-audit.md`, `src/tools.{h,cpp}`, `src/world.h`, `src/worldio.cpp`,
`src/entities.cpp`, `src/protocol.{h,cpp}`, demo/serialization call sites in `src/client.cpp` and
`src/server.cpp`, `tools/tests/**`).

## 0. Verdict (short)

* **Every AC disk and network format is little-endian, and it must stay that way** so that maps,
  demos and protocol stay compatible with PC AssaultCube 1.3.0.2 (protocol 1300).
* Upstream AC 1.3.0.2 turns out to be *mostly* big-endian-clean already: the map header, map
  entities, demo header/records, md2/md3 models and the shadow cache all go through `lilswap()`,
  and the whole AC protocol layer is byte-order defined. The audit below documents this with file
  and line references so it can be re-checked, instead of trusting it.
* The remaining defects are small but real, and are fixed here:
  1. `tools.h` used `__builtin_bswap16/32/64` for any GCC ≥ 4 that is not Windows/Apple. The PS3
     toolchain `ppu-g++` is **GCC 4.1/4.4**, which has no `__builtin_bswap16` (added in 4.8) — the
     `>= 4` guard would have **broken the PS3 build** as soon as any big-endian swap was compiled.
  2. `header.reserved[10]` was never converted (harmless today, but not lossless for a BE host).
  3. `getint()`/`getaint()` shifted a byte into the sign bit of an `int` (UB) and `getuintn()`
     shifted an `int` by 24–56 bits, which on x86 silently reads the wrong bytes for n ≥ 5.
  4. The conversions had no single home and no way to be tested on the little-endian host build.
* **`sqr` needs no byte swapping at all**: all 16 fields are 8-bit (§3). The feasibility note's
  assumption that map geometry is dumped as raw structs is wrong for 1.3.0.2 — `rlencodecubes()`
  writes field by field, every field one byte. A compile-time check now enforces this.

## 1. The endian layer

All new conversion helpers live in `src/tools.h` (`endian layer` block, line ~854) and
`src/world.h` (`map format endian layer` block, line ~88), plus one function in `src/protocol.cpp`.

```c
// src/tools.h
inline ushort bswap16(ushort n);
inline uint bswap32(uint n);
inline uint64_t bswap64(uint64_t n);
inline float bswapf(float f);                              // via the 32-bit pattern
inline int &endianforcemode();                             // -1 = detect host, 0 = pretend LE, 1 = pretend BE
inline void endianswapforcetest(int mode);                 // test hook only
inline bool endianswapping();                              // true: LE-on-disk <-> BE-in-memory conversion needed
template<class T> inline void lilswap_if(T *buf, int len); // swap if endianswapping()
inline ushort/uint/uint64_t getlil16/32/64(const uchar *p); // byte-order defined scalar reads
inline void putlil16/32/64(uchar *p, ...);                  // byte-order defined scalar writes

// src/world.h  (the only place that knows the layout of the on-disk map structures)
inline void mapheader_lilswap_base(header *h);   // version, headersize, sfactor, numents
inline void mapheader_lilswap_tail(header *h);   // waterlevel, maprevision..timestamp, reserved
inline void entity_lilswap(persistent_entity *e); // x,y,z,attr1 (4 shorts) + attr5
inline void sqr_lilswap(sqr *s, int len);        // documented no-op: sqr is 16 × 8-bit
typedef char sqr_endiancheck[sizeof(sqr) == 16 ? 1 : -1];      // fails to compile if that changes
typedef char entity_endiancheck[sizeof(persistent_entity) == 16 ? 1 : -1];

// src/protocol.h + src/protocol.cpp
extern void demoheader_lilswap(struct demoheader *h);     // version, protocol
```

Design decisions:

* **One runtime check, not `#ifdef`s.** `endianswapping()` returns
  `!*(const uchar *)&islittleendian` on a normal build, i.e. the same expression the old `lilswap`
  templates used, so behaviour is unchanged — but it also honours `endianswapforcetest()`, which is
  what makes the BE path reachable from the host test (§5). The flag lives in a static of an inline
  function, so every translation unit shares one instance (C++03 inline-function statics).
* **Little-endian hosts execute no conversion at all.** `lilswap_if()` is `if(endianswapping())
  endianswap(...)`, and `endianswapping()` is `false` there, so the LE build emits exactly the bytes
  it emitted before (§5 proves this byte for byte). All conversion is behind that one flag; there is
  no `#ifdef` anywhere in the load/save paths.
* **The on-disk format is fixed to little-endian.** Nothing here depends on the host, and a BE host
  writes the same bytes as a PC (§5, part 3/4 of the test).
* `lilswap()` itself is left in place for the files T03 does not own (`serverfiles.h`, `md2.h`,
  `md3.h`, `vertmodel.h`) — they are correct as they are, see §4.
* `isbigendian()` (`src/tools.cpp:461`) now simply returns `endianswapping()`, so the “I am a
  big-endian client” bit that AC sends in `SV_CONNECT` (`getbuildtype()`, `src/client.cpp:497`) and
  the `xmap` endianness stamp automatically use the same source of truth.

## 2. Audit table

“BE behaviour today” = what the code as found in `vendor/AC` (1.3.0.2) does on the PPU.

| # | File / function | Format & endianness on disk | BE behaviour today | Fix applied |
|---|---|---|---|---|
| 1 | `worldio.cpp` `save_world()`, `save_world9()`, `load_world()`, `getfiledesc()` — map **header** (980 B, `struct header`) | `.cgz` (gzip-wrapped CUBE/ACMP map), **little-endian** | correct: 4 ints swapped after the base header, then `waterlevel` + `maprevision..timestamp` | converted into `mapheader_lilswap_base/tail()`; **`reserved[10]` now swapped too** (lossless on BE) |
| 2 | same files — **map entities** (`persistent_entity`, 16 B each, `numents` of them) | little-endian | correct: `lilswap((short*)&e,4)` + `lilswap(&e.attr5,1)` | `entity_lilswap()` (no raw `(short*)` cast at the call sites) |
| 3 | `worldio.cpp` `rlencodecubes()` / `rldecodecubes()` — **map geometry** (`cubicsize × sqr`) | byte stream, one field per byte | correct by construction: no field is wider than 8 bit | `sqr_lilswap()` no-op + compile-time `sizeof(sqr)==16` check |
| 4 | `worldio.cpp` `packheaderextras()` / `unpackheaderextra()` — **header extras** (HX_MAPINFO, HX_MODEINFO, HX_ARTIST, HX_CONFIG, HX_VANTAGEPOINT, HX_EDITUNDO) | lump = `putuint(len) putuint(flags) payload`; payloads are `putint`/`sendstring`/raw text/raw 32-byte tiger hash | correct: all multi-byte values use the byte-order defined `putuint`/`putint`; HX_EDITUNDO payload is `putuint` + RLE cubes (#3) | none needed (verified) |
| 5 | `worldio.cpp` `xmap::write()` / `restorexmap()` — **editing history backups** (`mapediting/xmaps/*.xmap`) | cubescript text + hex dump of the raw `header` + gzipped raw `sqr[]` + entities as text | **works only per host**: the file stamps `isbigendian()` and `sizeof(world)` and refuses anything else, so a BE host round-trips its own backups but cannot read a PC backup | intentionally unchanged (non-portable format by design); see §4 risk 3 |
| 6 | `server.cpp` `setupdemorecord()`, `writedemo()`, `demoworkerthread()`, `setupdemoplayback()`, `readdemo()`, `worldio.cpp` `getfiledesc()` — **demo files** (`.dmo`) | 428 B `demoheader` (magic[16], version, protocol, desc[80], plist[322]) + records `{int gamemillis, int chan, int len}` + payload; **little-endian** | correct: each int was swapped with `lilswap` | `demoheader_lilswap()`, `lilswap_if()` for the record stamps/timers (same code paths, one named helper) |
| 7 | `protocol.cpp` `putint/getint`, `putaint/getaint`, `putuint/getuint`, `putuintn/getuintn`, `putfloat/getfloat`, `putip4/getip4`, `sendstring/getstring`, `packetbuf` | network, **little-endian by definition** (byte-wise, host independent) | mostly correct, but `getint`/`getaint` shifted into the sign bit (UB) and `getuintn` shifted an `int` by ≥ 32 bit (wrong bytes on x86 for n ≥ 5) | `uint`/`uint64_t` arithmetic for the shifts (same results for every existing caller), `putfloat/getfloat` through `lilswap_if` |
| 8 | `entities.cpp` | — | nothing to audit: the file contains **no** file/network I/O at all (`grep` for `read(`/`write(`/`putint` finds none); entities are serialized only by #2 | none |
| 9 | `md2.h` `md2part::load()` (`rendermodel.cpp` models) | `.md2` (Quake 2), **little-endian** | correct: header ints, `glcommands`, frame scale/translate floats are swapped; vertex data is bytes | analysis only |
| 10 | `md3.h` `md3part::load()` | `.md3` (Quake 3), little-endian | correct: `lilswap(&header.version,1)`, `lilswap(&header.flags,9)`, tags (12 floats), mesh headers (10 ints), triangles, **UV floats**, vertices (4 shorts) | analysis only |
| 11 | `vertmodel.h` `genshadows()` / `loadshadows()` — shadow cache next to models | gz, `shadowheader{ushort size, frames; float height, rad}` + raw 8-bit pixels | correct: written via `putlil`, read via `lilswap` | analysis only |
| 12 | `serverfiles.h` `readmapsthread()` — map scan for the server browser | reads the same map header / entities as #1–#2 | correct: its own `lilswap` calls on the same fields | analysis only; not owned by T03 — recommendation: use the new helpers (OPEN ITEMS) |
| 13 | `main.cpp` `save_png()` | PNG, **big-endian** by spec | correct: `bigswap<uint>` for width/height, CRC/length via zlib | analysis only (not owned by T03) |
| 14 | `zip.cpp`/`autodownload.cpp` (zip containers), `texture.cpp` (png/jpg), `crypto.cpp` (tiger/sha512) | zip: little-endian by spec; images: handled by libpng/libjpeg | zip/inflate: minizip does its own byte-wise reads; tiger/sha512 use `lilswap` on the message block and on the digest words, so **demo checksums/signatures are identical on BE and LE** (`crypto.cpp:45,165,167`) | analysis only |
| 15 | `oggstream.cpp:161`, `openal.cpp:291` | OGG Vorbis PCM | `ov_read(..., bigendianp = isbigendian(), 2, 1, ...)` asks libvorbis for **native** order, which is what OpenAL's `AL_FORMAT_*16` expects — correct as written | analysis only; note for T05: the cellAudio mixer must also consume native order |

## 3. Map format field tables

Sizes/offsets were produced by a host program that prints `sizeof`/`offsetof` (see §5, part 1 of
the test asserts them); they are identical on 32-bit and 64-bit and on LE/BE, because the structs
contain no pointers and no 8-byte members.

`struct header` — **980 bytes**, written/read as one raw struct:

| Offset | Size | Type | Field | >8 bit? | Swapped by |
|---|---|---|---|---|---|
| 0 | 4 | `char[4]` | `head` (`"CUBE"`/`"ACMP"`) | no | — |
| 4 | 4 | `int` | `version` | **yes** | `mapheader_lilswap_base` |
| 8 | 4 | `int` | `headersize` (`sizeof(header)` + extras) | **yes** | `mapheader_lilswap_base` |
| 12 | 4 | `int` | `sfactor` (map size, 6..11) | **yes** | `mapheader_lilswap_base` |
| 16 | 4 | `int` | `numents` | **yes** | `mapheader_lilswap_base` |
| 20 | 128 | `char[128]` | `maptitle` | no | — |
| 148 | 768 | `uchar[3][256]` | `texlists` (texture path per slot) | no | — |
| 916 | 4 | `int` | `waterlevel` (×10 since format 10) | **yes** | `mapheader_lilswap_tail` |
| 920 | 4 | `uchar[4]` | `watercolor` (r,g,b,a) | no | — |
| 924 | 4 | `int` | `maprevision` | **yes** | `mapheader_lilswap_tail` |
| 928 | 4 | `int` | `ambient` | **yes** | `mapheader_lilswap_tail` |
| 932 | 4 | `int` | `flags` (`MHF_*`) | **yes** | `mapheader_lilswap_tail` |
| 936 | 4 | `int` | `timestamp` (UTC unixtime) | **yes** | `mapheader_lilswap_tail` |
| 940 | 40 | `int[10]` | `reserved` (unused, always 0 in 1.3.0.2) | **yes** | `mapheader_lilswap_tail` |

`load_world()` reads the file in two pieces that match this table exactly:
`sizeof_baseheader = sizeof(header) - sizeof(int)*16 = 916` bytes first (offset 0..915), then
`min(headersize, sizeof(header)) - 916` bytes into `&hdr.waterlevel` (916..979). Versions < 4 have a
shorter tail and no `waterlevel` (`hdr.waterlevel = -100000`), which is why the tail conversion is
inside the `if(hdr.version >= 4)` branch.

`struct sqr` — **16 bytes, all of them 8-bit, so the format is byte-order independent**:

| Offset | Size | Type | Field | Meaning |
|---|---|---|---|---|
| 0 | 1 | `uchar` | `type` | `SOLID`/`CORNER`/`FHF`/`CHF`/`SPACE`/`SEMISOLID` |
| 1 | 1 | `char` | `floor` | floor height, in cubes |
| 2 | 1 | `char` | `ceil` | ceiling height, in cubes |
| 3 | 1 | `uchar` | `wtex` | wall texture id |
| 4 | 1 | `uchar` | `ftex` | floor texture id |
| 5 | 1 | `uchar` | `ctex` | ceiling texture id |
| 6 | 1 | `uchar` | `r` | light, red (not stored in the file) |
| 7 | 1 | `uchar` | `g` | light, green (not stored) |
| 8 | 1 | `uchar` | `b` | light, blue (not stored) |
| 9 | 1 | `uchar` | `vdelta` | heightfield delta |
| 10 | 1 | `char` | `defer` | mipmapping state (not stored) |
| 11 | 1 | `char` | `occluded` | occlusion flag (not stored) |
| 12 | 1 | `uchar` | `utex` | upper wall texture id |
| 13 | 1 | `uchar` | `tag` | trigger/clip bits |
| 14 | 1 | `uchar` | `visible` | render visibility (not stored) |
| 15 | 1 | `uchar` | `reserved` | unused |

On disk a cube is RLE-encoded as a byte stream (`rlencodecubes`, `worldio.cpp:118`): either
`SOLID wtex vdelta` (4 bytes counting the type byte), or `type floor ceil wtex ftex ctex vdelta utex
tag`, or `255 <count>` runs of the previous cube. `r`,`g`,`b`,`defer`,`occluded`,`visible` are
recomputed/ignored on load (`sqrdefault()` + `calclight()`).

`struct persistent_entity` — **16 bytes** per map entity:

| Offset | Size | Type | Field | Swapped |
|---|---|---|---|---|
| 0 | 2 | `short` | `x` | yes |
| 2 | 2 | `short` | `y` | yes |
| 4 | 2 | `short` | `z` | yes |
| 6 | 2 | `short` | `attr1` | yes |
| 8 | 1 | `uchar` | `type` | no |
| 9 | 1 | `uchar` | `attr2` | no |
| 10 | 1 | `uchar` | `attr3` | no |
| 11 | 1 | `uchar` | `attr4` | no |
| 12 | 2 | `short` | `attr5` | yes |
| 14 | 1 | `char` | `attr6` | no |
| 15 | 1 | `uchar` | `attr7` | no |

Map format versions < 10 store only the first 12 bytes (no `attr5..attr7`, no `entscale`
multipliers); `load_world()` handles that with `oldentityformat` and `entity_lilswap()` only touches
the fields that are present in both layouts.

`struct demoheader` — **428 bytes** (2 tail padding bytes, present on every host):

| Offset | Size | Type | Field |
|---|---|---|---|
| 0 | 16 | `char[16]` | `magic` (`"ASSAULTCUBE_DEMO"`) |
| 16 | 4 | `int` | `version` (**swapped** by `demoheader_lilswap`) |
| 20 | 4 | `int` | `protocol` (**swapped**) |
| 24 | 80 | `char[80]` | `desc` |
| 104 | 322 | `char[322]` | `plist` |

A demo record is `{int gamemillis, int chan, int len}` (all **swapped**) followed by `len` raw
payload bytes; the last record is `{-1, -1, TIGERHASHSIZE+64}` followed by the tiger hash and the
server signature (`server.cpp:898`).

## 4. Remaining risks

1. **Models (md2/md3)** — audited, correct, but outside T03's ownership and never tested on real
   hardware: the swaps cover header ints, glcommands, frame scale/translate floats (`md2.h:89,106,132`)
   and md3 tags/mesh headers/triangles/**UV floats**/vertices (`md3.h:60,61,81,99,118,126,134`).
   Risk: files produced by odd exporters, not the byte order. Verification is a visible model on
   screen (M2/M3), which no host test can replace.
2. **`xmap` editing-history backups** (`worldio.cpp:1377`) are deliberately host-specific: the
   writer stamps `isbigendian()` and `sizeof(world)` and the reader refuses anything else, so a BE
   PS3 can create and restore its own backups (the raw `sqr[]` blob is byte-order independent, only
   the 980-byte header is not) but cannot read a backup made on a PC, and vice versa. Error message
   is clear (“file is from different game version”). If cross-platform restoring is ever wanted,
   the fix is small: in `restorexmap()` case 3, swap the header when the stamped flag differs from
   `endianswapping()`. Nobody needs it today; deliberately not changed.
3. **`serverfiles.h`** keeps its own copies of the header/entity swaps (lines 191, 205, 207, 268,
   270). They are correct today, but they are a second source of truth for the same format. Not
   owned by T03 (see OPEN ITEMS).
4. **Map/entity structs are dumped as raw structs.** This is safe only while the structs contain no
   pointers and no padding (`header`, `persistent_entity`, `demoheader` all qualify; `sqr` is 16
   bytes of 8-bit fields). `world.h` now carries compile-time `sizeof` checks for `sqr` and
   `persistent_entity`; if somebody adds a field, the build breaks instead of silently changing the
   map format.
5. **`putaint()`/`getaint()` are not inverses** in upstream AC (`getaint()` compares
   `((char)byte) + 125` against the `-128/-127` markers, so its own 3- and 5-byte forms cannot be
   decoded). This is *not* an endian problem — it is the same on every host — and the engine never
   calls `getaint()` (only `putaint()` is used, in `client.cpp:350`/`server.cpp:715`). Fixed
   endian-wise (byte-order defined, identical bytes on BE), left semantically alone; worth an
   upstream ticket if anybody ever needs `getaint()`.
6. **OGG/OpenAL**: `ov_read()` is asked for native byte order, so the decoded PCM is host order and
   the BE mixer must be told; no raw-struct I/O involved, but T05's `ps3audio` shim must consume
   native 16-bit samples (not LE).
7. **Byte order of ENet — verified byte-order safe**, evidence from `vendor/AC/source/enet`:
   * `include/enet/unix.h:21-29` (and `win32.h:25-29`) define `ENET_HOST_TO_NET_16/32` as
     `htons`/`htonl` and `ENET_NET_TO_HOST_16/32` as `ntohs`/`ntohl`.
   * Every multi-byte field of the ENet header and commands is converted on the way in and out:
     `protocol.c:972` (header `peerID`), `:1686` (`header->peerID` on send), `:1653` (`sentTime`),
     `:265` (`channelCount`), `:302-308` (connect parameters), `:338,374,375` (mtu/windowSize),
     `:385-395` (`verifyConnect`).
   * Command type/flags are 8-bit fields masked with `ENET_PROTOCOL_COMMAND_MASK`
     (`protocol.c:228,576,797`) — no byte order.
   * The single host-order field in ENet, the optional `host->checksum` (`protocol.c:1689-1692`),
     stays `NULL`: AC never calls `enet_host_...checksum`, and `grep -i enet.*checksum src/` finds
     no reference, so that path is dead for us.
   * AC's own payloads inside ENet packets are written with `putint`/`putuint`/`sendstring` (§2 #7),
     which are byte-wise definitions.
   Conclusion: no ENet change is required for the PS3; a BE client can talk to a PC server as long
   as it sends the same protocol bytes, which is exactly what `putint` guarantees.
8. **PS3 build/toolchain**: the `__builtin_bswap16` guard is fixed, but nothing here has been
   compiled with `ppu-g++` yet (T02 owns the toolchain). The host build and the test are the
   evidence available today.

## 5. Tests

`tools/tests/run_endian_test.sh` builds and runs `tools/tests/endian_test.cpp` with the host
`g++`; `tools/tests/endian_test_stubs.cpp` supplies the handful of engine/platform symbols that
`src/protocol.cpp` references (a functional malloc-based ENet packet layer, because the test really
exercises `packetbuf`).

How the big-endian path is tested on a little-endian host: a BE host holds the same values with the
bytes of every multi-byte field reversed in memory. The test keeps two images of the same logical
data — `M` (LE memory image, what this host has) and `Mbe` (BE memory image, built by the test's own
`swapimage_header()`/`swapimage_entity()`) — and checks:

1. `write(M)` with the swaps off **==** `write(Mbe)` with the swaps on → the file is always LE.
2. `read(file)` with the swaps on **==** `Mbe` → a BE host decodes the same values (the test's field
   list is independent of the production one, so a forgotten or invented field fails the test).
3. `read(write(M))` with the swaps off **==** `M` → the LE host is unchanged.
4. Network encodings produce identical bytes on both “hosts” and decode to the same values.
5. A 500-iteration fuzz over random headers/entities/cube blocks does 1–3 every time.
6. `bin/endian_map_legacy.bin` (upstream code path: raw struct dump, no conversion) and
   `bin/endian_map_new.bin` (the endian layer with the swaps off) are compared with `cmp`.

Run (host):

```
$ sh tools/tests/run_endian_test.sh
== compiling with /c/mingw64/bin/g++
== running
endian layer test - host is little-endian (swaps are no-ops)

[1] byte swap primitives, little-endian accessors, struct layout
[2] putint/getint and the other network encodings are byte-order defined
[3] cgz-style map block: unchanged on little-endian, readable on big-endian
legacy (unpatched AC, little-endian host) first 24 bytes (24 bytes):
  0000  41 43 4d 50 0a 00 00 00 d4 03 00 00 06 00 00 00
  0010  04 00 00 00 73 6a 63 78
new    (endian layer, swaps off)              first 24 bytes (24 bytes):
  0000  41 43 4d 50 0a 00 00 00 d4 03 00 00 06 00 00 00
  0010  04 00 00 00 73 6a 63 78
[4] mini fuzz: 500 random map blocks written little-endian, read back as a big-endian host

393 checks, 0 failure(s)

== before/after byte comparison of a saved test map
OK: bin/endian_map_legacy.bin (unpatched code path) and bin/endian_map_new.bin
    (endian layer with the swaps off) are byte-identical, 1076 bytes

-- hexdump of the first 96 bytes ("ACMP", little-endian version/headersize/sfactor/numents, maptitle):
0000000 41 43 4d 50 0a 00 00 00 d4 03 00 00 06 00 00 00  >ACMP............<
0000016 04 00 00 00 73 6a 63 78 65 78 6c 7a 00 00 66 6e  >....sjcxexlz..fn<
0000032 76 74 68 70 7a 70 6c 62 76 00 00 66 76 6a 64 72  >vthpzplbv..fvjdr<
0000048 72 6c 64 6e 68 7a 62 66 66 00 61 63 00 66 78 62  >rldnhzbff.ac.fxb<
0000064 7a 76 6e 74 66 00 00 6c 00 67 61 77 00 70 64 62  >zvntf..l.gaw.pdb<
0000080 72 00 6b 69 73 00 00 71 79 6d 00 78 64 6c 78 64  >r.kis..qym.xdlxd<
0000096
-- hexdump around offset 912 (header tail: waterlevel at 916, watercolor at 920):
0000912 15 47 00 c7 2d e5 a2 3d cc e1 1f 7c 6b 49 3b 00  >.G..-..=...|kI;.<
0000928 68 00 00 00 a7 94 00 00 da 09 55 fb 00 00 00 00  >h.........U.....<
0000944
-- the first entity record starts at offset 980 (sizeof(header)), the cubes follow the entities.
```

Reading the dump: `41 43 4d 50` = `"ACMP"`, `0a 00 00 00` = version 10, `d4 03 00 00` = headersize
980, `06 00 00 00` = sfactor 6, `04 00 00 00` = numents 4 — all little-endian, and the map ends with
`reserved[10]` written as ten zero dwords (offset 940..979, visible at the end of the 96-byte dump
window as zeros after the maptitle/texlists). The `legacy` and `new` dumps are identical: on a LE
host the layer is a no-op, byte for byte.

Compile gate used for the engine side (whole tree, client configuration, mingw g++ 15.1.0,
`-std=gnu++03`):

```
$ for f in src/*.cpp; do /c/mingw64/bin/g++ -std=gnu++03 -fsyntax-only -w \
      -I src -I vendor/AC/source/include -I vendor/AC/source/enet/include "$f"; done
(no output: every file compiles)
```

and for the files that the dedicated server build uses (`SERVER_OBJS`, which includes
`protocol-standalone`, `server-standalone`, `tools-standalone`):

```
$ /c/mingw64/bin/g++ -DSTANDALONE -std=gnu++03 -fsyntax-only -w -I src ... src/protocol.cpp src/server.cpp src/tools.cpp
(no output)
```

## 6. Change list (files touched)

| File | Change |
|---|---|
| `src/tools.h` | new `endian layer` block: `bswap16/32/64`, `bswapf`, `endianforcemode()`, `endianswapforcetest()`, `endianswapping()`, `lilswap_if()`, `getlil16/32/64`, `putlil16/32/64`; fixed the GCC `__builtin_bswap` version guard (bswap32/64 need ≥ 4.3, bswap16 needs ≥ 4.8) |
| `src/tools.cpp` | `isbigendian()` returns `endianswapping()` |
| `src/world.h` | `mapheader_lilswap_base/tail()`, `entity_lilswap()`, `sqr_lilswap()`, `sizeof` checks |
| `src/worldio.cpp` | all header/entity conversions in `save_world()`, `save_world9()`, `load_world()`, `getfiledesc()` go through the helpers; demo header uses `demoheader_lilswap()` |
| `src/protocol.h` | declares `demoheader_lilswap()` |
| `src/protocol.cpp` | implements `demoheader_lilswap()`; `putfloat/getfloat` through `lilswap_if`; `getint`/`getaint`/`getip4`/`getuintn` decode with `uint`/`uint64_t` (defined behaviour, same values) |
| `src/server.cpp` | demo call sites (record header, record stamps, end-of-demo record, playback header and record timers) use the helpers |
| `src/client.cpp` | no change needed: it contains no on-disk serialization of its own (map download and demo download move opaque bytes); the only endian-related line is the `isbigendian()` bit in `SV_CONNECT`, which now follows the layer |
| `src/entities.cpp` | no change needed: no serialization in the file (verified by grep) |
| `tools/tests/endian_test.cpp`, `tools/tests/endian_test_stubs.cpp`, `tools/tests/run_endian_test.sh` | new test + runner |

`vendor/` untouched.

## 7. Open items (for other owners)

* ~~`src/serverfiles.h` duplicates the map header/entity swaps~~ — **done in W2-B**
  (see §8): the server's map loader now calls `mapheader_lilswap_base/tail()` and
  `entity_lilswap()` from `world.h`, so the format has one field list.
* `src/rendermodel.cpp`/`md2.h`/`md3.h`/`vertmodel.h` (not T03) are audited as correct; they still
  need visual verification on the PS3 (M2/M3 milestones).
* T05 (`ps3audio`): consume **native-endian** 16-bit PCM (see §4 risk 6).
* T02 (toolchain): the `__builtin_bswap16` hazard is fixed in `tools.h`, but a `ppu-g++` compile of
  `tools.cpp`/`protocol.cpp`/`worldio.cpp` should confirm it on the real compiler.
* Optional: a `tools/cgz*` converter is **not** needed — the loader converts on the fly (design
  decision A2); the test's `bin/endian_map_*.bin` files are raw (uncompressed) map blocks, meant for
  inspection, not for the game.

## 8. Wave-2 additions (W2-B): the remaining defects from §4.9 and the PS3 build

T03 left three defects open for other owners (§4.9) plus the PS3 toolchain check.
All four are now closed, and the whole endian layer has been compiled by
`ppu-g++` 13.2.0 as part of the dedicated server (see `docs/server-port.md` §6).

### 8.1 `src/server.cpp:4806` — the 3-byte IP in extended server info

Was:

```c++
uint ip = clients[i]->peer->address.host; // only 3 byte of the ip address (privacy protected)
p.put((uchar*)&ip,3);
```

`ENetAddress.host` holds the address in **network byte order**, i.e. the first
octet is the byte at the *lowest address* of the integer. Dumping the integer's
memory therefore happens to work on a little-endian PC and — contrary to the
wave-1 note, which called it "the HIGH 3 bytes on BE" — also on a big-endian
host, because `host` is a bitwise copy of `s_addr`. It is still a bug of the
wrong kind: it depends on an undocumented bit layout and would break the day
ENet, or a replacement backend, stored `host` in host order.

Now:

```c++
uint ip = getlil32((const uchar *)&clients[i]->peer->address.host); // octet1 | octet2<<8 | octet3<<16 | octet4<<24
p.put(uchar(ip));
p.put(uchar(ip>>8));
p.put(uchar(ip>>16));
```

`getlil32()` (the layer in §1) reads the four bytes in a byte-order-defined way,
so the three octets are the same on both hosts, and the wire bytes on a PC are
**identical to before** (verified by the argument above and by the host server
still loading and serving; the extinfo path needs a client to exercise fully).

### 8.2 `src/bot/bot_waypoint.cpp` — waypoint files were never swapped

The last file in the tree with raw `int`/`float` file I/O. `.wpt` and `.exp`
files are written by the PC build, so they are little-endian, and a PS3 client
would have mis-read every coordinate (and, worse, silently written garbage back
with `wpsave`). Added at the top of the file:

```c++
static void wp_vec_lilswap(vec &v) { lilswap_if(&v.x, 3); }      // vec = 3 adjacent floats
static void wp_hdr_lilswap(waypoint_header_s &h) { /* iFileVersion, iFileFlags, iWPCount */ }
static void wp_v1_lilswap(waypoint_version_1_s &w) { /* iFlags + v_origin */ }
```

and applied at every site: header (`.wpt` read/write, `.exp` read/write),
version-1 records, `num`/`path_index`, the version-2 `from`/`flags`/`triggernr`/
`yaw` record, both path lists, and the experience file's `from`/`to`. On the
**write** side the values are copied to a local first and swapped there, so the
in-memory waypoint graph is never mutated (a `SaveWaypoints()` that swapped its
own state would corrupt the running map). Nothing swaps on a little-endian host,
so PC files stay byte-identical.

Compile-checked against the real PPU compiler in the configuration it is built
in — as client code, since `bot.h` needs `clientgame`'s `botent`:

```
$ scripts/wsl.sh -c 'make -f build/Makefile.ps3 botcheck'
check build/../src/bot/bot_waypoint.cpp
botcheck: client-only sources compile for the PPU
```

### 8.3 `src/serverfiles.h` — one field list for the map format

The server's own map loader (`servermap::load`, §2 of this document lists the
duplicated calls) had its own copies of the header/entity conversions:

| was | now |
|---|---|
| `lilswap(&h->version, 4)` | `mapheader_lilswap_base(h)` |
| `lilswap(&h->maprevision, 4); … lilswap(&h->waterlevel, 1)` | `mapheader_lilswap_tail(h)` |
| `lilswap((short *)&e, 4); … else lilswap(&e.attr5, 1)` | `entity_lilswap(&e)` |

Behaviour is unchanged (same fields, same order; `tail()` additionally converts
`reserved[10]`, which only matters for a lossless save and is a no-op on zeroed
data), and the server still reports **44 maps loaded** on the host — that log
line is the regression test for this file, since every `.cgz` goes through it.

### 8.4 `src/tools.cpp` — `<sys/shm.h>`

Guarded with `#ifndef PS3`: PSL1GHT has no SysV shared memory and the branch
never called a `shm*` function (checked: no `shmget/shmat/shmdt/shmctl` in the
tree). `build/shim-ps3/sys/shm.h` is now dead weight.

### 8.5 What the real compiler said about the layer itself

The wave-1 open item asked for a `ppu-g++` compile of `tools.cpp`/`protocol.cpp`/
`worldio.cpp`. With the dedicated server: `tools.cpp` and `protocol.cpp` are
compiled for the PS3 and link into `ac_server.elf` (0 unresolved symbols), with
`-fsigned-char` as upstream requires. The `__builtin_bswap16` hazard from §0
point 1 does not bite: the guard now requires GCC ≥ 4.8 for bswap16, and
`ppu-g++` 13.2.0 is far past that, so the builtins are used — and
`tools/tests/run_endian_test.sh` still reports **393 checks, 0 failures** on the
host after the `tools.cpp` change.

`worldio.cpp` is client-only (not in the server's object list), so it is still
only compile-checked on the host; the wave-2 client build is the place it gets
its PPU compile.

### 8.6 Still open after W2-B

1. **`src/protocol.cpp:539`** — `delete buf` on a `new char[]` from
   `newstring()`: ppu-g++ warns `-Wmismatched-new-delete`, the only warning the
   PS3 build emits. A real (upstream) bug in the same file as the protocol
   layer, for whoever owns `protocol.cpp`.
2. **`src/worldio.cpp` / md2 / md3 / shadow cache on the PPU**: audited as
   correct, still not compiled for the PS3 (client build).
3. **Runtime confirmation of every swap**: no console and no working RPCS3 run
   yet, so the BE paths are tested by the host test's forced-swap mode
   (`endianswapforcetest(1)`) rather than by hardware. The forced mode covers
   the conversion functions, not the call sites — the map loader's 44/44 map
   load is the strongest evidence for the call sites we have.

## 9. Security hardening (wave 4) — where it lives

The wave-4 parser hardening (`recordcountfits`, `safeplainfilename`,
`rlerunextend`, `firsttoken` in `src/tools.h`, the `cl_safemapcfg` map-config
gate in `src/worldio.cpp`, and the `.wpt` bounds checks in
`src/bot/bot_waypoint.cpp`) is documented separately in
[`docs/security-hardening.md`](security-hardening.md). Nothing in it changes a
disk or wire format: the new helpers only decide *whether* untrusted values may
be used, so this endian audit and its test count are unaffected
(`tools/tests/run_endian_test.sh`: **393 checks, 0 failures** after the change).
