// Host-side test of the AC-PS3 endian layer (see docs/endian-audit.md).
//
// The PS3's PPU is big-endian, while every AC disk/network format is little-endian. On the normal
// little-endian host build all conversions are dead code, so this test turns them on with
// endianswapforcetest(1) and plays "big-endian host".
//
// Simulating a big-endian host on a little-endian machine: a BE host holds the same *values* with
// reversed byte order in memory. So the test keeps two images of the same logical data,
//   M    - little-endian memory image (what this host has),
//   Mbe  - big-endian memory image (M with every >8bit field byte-reversed, built here by hand),
// and then checks the three properties that make the layer correct:
//   1. write(M) with swaps off  ==  write(Mbe) with swaps on       -> files are always little-endian
//   2. read(file) with swaps on ==  Mbe                            -> the BE host decodes the same values
//   3. read(write(M)) with swaps off == M                          -> the LE host is unchanged
// Property 2 uses an independently written field list (swapimage_*), so a field the production
// helper forgets (or invents) makes the test fail.
//
// Build and run with tools/tests/run_endian_test.sh.

#include "cube.h"

static int checks = 0, failures = 0;

static void checkfail(const char *what, int line)
{
    failures++;
    printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(c) do { checks++; if(!(c)) checkfail(#c, __LINE__); } while(0)
#define CHECKM(a, b) do { checks++; if((long)(a) != (long)(b)) { printf("FAIL line %d: %s = %ld, expected %s = %ld\n", __LINE__, #a, (long)(a), #b, (long)(b)); failures++; } } while(0)

// deterministic pseudo random numbers - no rand(), so failures are reproducible
static uint rngstate = 0x12345678u;
static void rngseed(uint s) { rngstate = s ? s : 1; }
static uint rnd32() { rngstate = rngstate * 1664525u + 1013904223u; return rngstate; }
static uchar rnd8() { return uchar(rnd32() >> 13); }

static void dumphex(const char *name, const uchar *p, int len)
{
    printf("%s (%d bytes):", name, len);
    for(int i = 0; i < len; i++)
    {
        if(!(i % 16)) printf("\n  %04x  ", i);
        printf("%02x ", p[i]);
    }
    printf("\n");
}

static bool filesave(const char *fn, const uchar *p, int len)
{
    FILE *f = fopen(fn, "wb");
    if(!f) { printf("could not write %s\n", fn); return false; }
    bool ok = int(fwrite(p, 1, len, f)) == len;
    fclose(f);
    return ok;
}

////////////////////////////////////////////////  part 1: primitives  ////////////////////////////////////////////////

static void test_primitives()
{
    printf("[1] byte swap primitives, little-endian accessors, struct layout\n");
    CHECKM(bswap16(0x1234), 0x3412);
    CHECKM(bswap32(0x12345678), 0x78563412);
    CHECK(bswap64(0x0123456789ABCDEFULL) == 0xEFCDAB8967452301ULL);
    CHECKM(bswap16(bswap16(0xBEEF)), 0xBEEF);
    CHECKM(bswap32(bswap32(0xDEADBEEFu)), 0xDEADBEEFu);
    CHECK(bswap64(bswap64(0x0123456789ABCDEFULL)) == 0x0123456789ABCDEFULL);
    CHECKM(bswap32(0), 0);
    CHECKM(bswap32(0xFF000000u), 0x000000FFu);
    CHECKM(bswap32(0x0000FF00u), 0x00FF0000u);

    // floats are swapped through their 32-bit pattern
    union { float f; uint u; } a, b;
    a.f = 1.5f;
    b.f = bswapf(1.5f);
    CHECKM(b.u, bswap32(a.u));
    CHECK(bswapf(bswapf(1.5f)) == 1.5f);

    // byte-order defined little-endian scalar access (used for the map header fields)
    uchar buf[8];
    putlil16(buf, 0x1234);
    CHECKM(buf[0], 0x34);
    CHECKM(buf[1], 0x12);
    CHECKM(getlil16(buf), 0x1234);
    putlil32(buf, 0x12345678);
    CHECKM(buf[0], 0x78);
    CHECKM(buf[1], 0x56);
    CHECKM(buf[3], 0x12);
    CHECKM(getlil32(buf), 0x12345678u);
    putlil64(buf, 0x0123456789ABCDEFULL);
    CHECKM(buf[0], 0xEF);
    CHECKM(buf[7], 0x01);
    CHECK(getlil64(buf) == 0x0123456789ABCDEFULL);

    // the test hook
    CHECKM(endianforcemode(), -1);                                        // not forced by the game
    CHECKM(endianswapping(), !*(const uchar *)&islittleendian);           // host detection
    endianswapforcetest(0);
    CHECK(!endianswapping());
    endianswapforcetest(1);
    CHECK(endianswapping());
    endianswapforcetest(-1);
    CHECKM(endianswapping(), !*(const uchar *)&islittleendian);

    // layout the whole layer depends on (identical on 32/64 bit, little and big endian)
    CHECKM(sizeof(header), 980);
    CHECKM(sizeof(header) - sizeof(int) * 16, 916);     // sizeof_baseheader in worldio.cpp
    CHECKM(sizeof(sqr), 16);                            // 16 fields, all 8-bit: never swapped
    CHECKM(sizeof(persistent_entity), 16);
    CHECKM(sizeof(demoheader), 428);
}

////////////////////////////////////////////////  part 2: network encoding  ////////////////////////////////////////////////

// every network encoding is byte-order defined: the bytes must not depend on the host at all.
// (a float is the only value whose in-memory representation differs, hence the swap image)
static void encode_all(vector<uchar> &out, int n, bool swaphost)
{
    putint(out, n);
    putuintn(out, (uint64_t)(uint)n | ((uint64_t)0x0102030400000000ULL), 8);
    putfloat(out, swaphost ? bswapf(float(n) / 8.0f) : float(n) / 8.0f);
    putip4(out, (enet_uint32)(0x01020304u + (uint)n));
    sendstring("endian layer", out);
}

static void check_all(ucharbuf &in, int n, bool swaphost)
{
    char str[64];
    CHECKM(getint(in), n);
    CHECK(getuintn(in, 8) == ((uint64_t)(uint)n | ((uint64_t)0x0102030400000000ULL)));
    float got = getfloat(in), exp = swaphost ? bswapf(float(n) / 8.0f) : float(n) / 8.0f;
    CHECK(!memcmp(&got, &exp, sizeof(float)));        // compare bit patterns, not floats
    enet_uint32 ip = getip4(in), eip = 0x01020304u + (enet_uint32)n;
    CHECK(!memcmp(&ip, &eip, sizeof(ip)));
    getstring(str, in, sizeof(str));
    CHECK(!strcmp(str, "endian layer"));
    CHECK(!in.overread());
}

static void test_network()
{
    printf("[2] putint/getint and the other network encodings are byte-order defined\n");
    static const int values[] = { 0, 1, -1, 7, -7, 127, -127, 128, -128, 300, -300, 32767, -32768, 65535, 0x7FFFFF, -0x7FFFFF, 0x7FFFFFFF, -0x7FFFFFFF - 1 };
    loopi(constarraysize(values))
    {
        endianswapforcetest(0);
        vector<uchar> le;
        encode_all(le, values[i], false);

        endianswapforcetest(1);
        vector<uchar> be;
        encode_all(be, values[i], true);
        CHECKM(be.length(), le.length());
        CHECK(!memcmp(be.getbuf(), le.getbuf(), le.length()));   // same bytes on both "hosts"

        endianswapforcetest(0);
        ucharbuf a(le.getbuf(), le.length());
        check_all(a, values[i], false);                          // the little-endian host decodes
        endianswapforcetest(1);
        ucharbuf b(le.getbuf(), le.length());
        check_all(b, values[i], true);                           // the big-endian host decodes the same file
        endianswapforcetest(-1);
    }

    // putuint/getuint use a 7 bit group encoding, so only its documented range round-trips
    static const uint uvalues[] = { 0, 1, 7, 127, 128, 300, 16383, 16384, 1 << 21, 1000000 };
    loopi(constarraysize(uvalues))
    {
        endianswapforcetest(0);
        vector<uchar> le;
        putuint(le, (int)uvalues[i]);
        endianswapforcetest(1);
        vector<uchar> be;
        putuint(be, (int)uvalues[i]);
        CHECKM(be.length(), le.length());
        CHECK(!memcmp(be.getbuf(), le.getbuf(), le.length()));
        ucharbuf a(le.getbuf(), le.length());
        CHECKM((uint)getuint(a), uvalues[i]);
        ucharbuf b(le.getbuf(), le.length());
        CHECKM((uint)getuint(b), uvalues[i]);
        endianswapforcetest(-1);
    }

    // putaint is byte-order defined too (getaint is not used by the engine, see docs/endian-audit.md)
    static const int avalues[] = { -300, -7, -1, 0, 5, 127, 252, 300 };
    loopi(constarraysize(avalues))
    {
        endianswapforcetest(0);
        vector<uchar> le;
        putaint(le, avalues[i]);
        endianswapforcetest(1);
        vector<uchar> be;
        putaint(be, avalues[i]);
        CHECKM(be.length(), le.length());
        CHECK(!memcmp(be.getbuf(), le.getbuf(), le.length()));
        endianswapforcetest(-1);
    }

    // the little-endian bytes of known values, checked directly
    endianswapforcetest(1);
    vector<uchar> raw;
    putint(raw, 0x01020304);
    CHECKM(raw[0], 0x81);   // marker of the 5 byte form
    CHECKM(raw[1], 0x04);
    CHECKM(raw[2], 0x03);
    CHECKM(raw[3], 0x02);
    CHECKM(raw[4], 0x01);
    vector<uchar> rawf;
    putfloat(rawf, bswapf(1.5f));   // the big-endian memory image of 1.5f
    CHECKM(rawf[0], 0x00);
    CHECKM(rawf[1], 0x00);
    CHECKM(rawf[2], 0xC0);
    CHECKM(rawf[3], 0x3F);
    endianswapforcetest(-1);

    // the packetbuf path, i.e. what the game really sends over ENet.
    // the packets are freed by the packetbuf destructors, so no manual destroy here.
    {
        endianswapforcetest(0);
        packetbuf p(64, ENET_PACKET_FLAG_RELIABLE);
        putint(p, 1000);
        putint(p, -1000);
        putfloat(p, 0.5f);
        sendstring("hi", p);
        ENetPacket *packet = p.finalize();
        CHECK(packet != NULL);

        endianswapforcetest(1);
        packetbuf p2(64, ENET_PACKET_FLAG_RELIABLE);
        putint(p2, 1000);
        putint(p2, -1000);
        putfloat(p2, bswapf(0.5f));
        sendstring("hi", p2);
        ENetPacket *packet2 = p2.finalize();
        CHECK(packet2 != NULL);
        if(packet2 && packet)
        {
            CHECKM(packet2->dataLength, packet->dataLength);
            CHECK(!memcmp(packet2->data, packet->data, packet->dataLength));
            endianswapforcetest(0);               // decode as the little-endian host that wrote it
            ucharbuf q(packet->data, (int)packet->dataLength);
            CHECKM(getint(q), 1000);
            CHECKM(getint(q), -1000);
            CHECK(getfloat(q) == 0.5f);
            char s[8];
            getstring(s, q, sizeof(s));
            CHECK(!strcmp(s, "hi"));
        }
        endianswapforcetest(-1);
    }

    // demo file header: magic/desc/plist are 8-bit, version and protocol are little-endian ints
    demoheader dh, dhmem, dhbe, back;
    memset(&dh, 0, sizeof(dh));
    memcpy(dh.magic, DEMO_MAGIC, sizeof(dh.magic));
    dh.version = DEMO_VERSION;
    dh.protocol = PROTOCOL_VERSION;
    copystring(dh.desc, "endian test demo", sizeof(dh.desc));

    uchar rawle[sizeof(demoheader)];                 // what the little-endian host writes
    memcpy(rawle, &dh, sizeof(dh));
    CHECKM(rawle[16], DEMO_VERSION & 0xFF);          // offsetof(demoheader, version) == 16
    CHECKM(rawle[17], 0);
    CHECKM(rawle[20], PROTOCOL_VERSION & 0xFF);
    CHECKM(rawle[21], (PROTOCOL_VERSION >> 8) & 0xFF);

    dhmem = dh;                                       // big-endian memory image of the same values
    endianswap(&dhmem.version, 2);                    // test side, unconditional
    dhbe = dhmem;
    endianswapforcetest(1);
    demoheader_lilswap(&dhbe);                        // production helper: writes little-endian
    CHECK(!memcmp(&dhbe, rawle, sizeof(dh)));

    memcpy(&back, rawle, sizeof(back));               // ... and reads it back
    demoheader_lilswap(&back);
    CHECK(!memcmp(&back, &dhmem, sizeof(dh)));        // == the big-endian memory image of the values
    CHECK(!memcmp(back.magic, DEMO_MAGIC, sizeof(back.magic)));
    CHECK(!strcmp(back.desc, dh.desc));
    endianswapforcetest(-1);
}

////////////////////////////////////////////////  part 3: cgz-style map block  ////////////////////////////////////////////////

// mirrors sqrdefault() from world.cpp: what a decoded cube gets for the fields the file does not
// store (map geometry never stores light/visibility, those are recomputed after loading)
static void testsqrdefault(sqr *s)
{
    memset(s, 0, sizeof(*s));
    s->r = s->g = s->b = 150;
    s->ftex = DEFAULT_FLOOR;
    s->ctex = DEFAULT_CEIL;
    s->wtex = s->utex = DEFAULT_WALL;
    s->type = SOLID;
    s->floor = 0;
    s->ceil = 16;
}

// subset of rlencodecubes() from worldio.cpp (preservesolids = false)
static void encode_cubes(vector<uchar> &f, const sqr *s, int len)
{
    const sqr *t = NULL;
    int sc = 0;
    #define SPURGE while(sc) { f.add(255); if(sc>255) { f.add(255); sc -= 255; } else { f.add(sc); sc = 0; } }
    #define CF(x) (s->x==t->x)
    while(len-- > 0)
    {
        if(SOLID(s))
        {
            if(t && CF(type) && CF(wtex) && CF(vdelta)) sc++;
            else
            {
                SPURGE;
                f.add(s->type);
                f.add(s->wtex);
                f.add(s->vdelta);
            }
        }
        else
        {
            if(t && CF(type) && CF(floor) && CF(ceil) && CF(ctex) && CF(ftex) && CF(utex) && CF(wtex) && CF(vdelta) && CF(tag)) sc++;
            else
            {
                SPURGE;
                f.add(s->type);
                f.add(s->floor);
                f.add(s->ceil);
                f.add(s->wtex);
                f.add(s->ftex);
                f.add(s->ctex);
                f.add(s->vdelta);
                f.add(s->utex);
                f.add(s->tag);
            }
        }
        t = s;
        s++;
    }
    SPURGE;
    #undef SPURGE
    #undef CF
}

// subset of rldecodecubes() from worldio.cpp for map format 10
static bool decode_cubes(ucharbuf &f, sqr *s, int len)
{
    const sqr *t = NULL;
    sqr *e = s + len;
    while(s < e)
    {
        int type = f.overread() ? -1 : f.get();
        switch(type)
        {
            case -1:
                testsqrdefault(s);
                f.forceoverread();
                break;
            case 255:
            {
                if(!t) { f.forceoverread(); continue; }
                int n = f.get();
                loopi(n) memcpy(s++, t, sizeof(sqr));
                s--;
                break;
            }
            case SOLID:
                testsqrdefault(s);
                s->type = SOLID;
                s->utex = s->wtex = f.get();
                s->vdelta = f.get();
                break;
            default:
                if(type < 0 || type >= MAXTYPE) { f.forceoverread(); continue; }
                testsqrdefault(s);
                s->type = type;
                s->floor = f.get();
                s->ceil = f.get();
                if(s->floor>=s->ceil) s->floor = s->ceil-1;
                s->wtex = f.get();
                s->ftex = f.get();
                s->ctex = f.get();
                s->vdelta = f.get();
                s->utex = f.get();
                s->tag = f.get();
                break;
        }
        s->defer = 0;
        t = s;
        s++;
    }
    return !f.overread();
}

// this is what save_world() writes: header, (header extras), entities, cubes
static void write_mapblock(vector<uchar> &out, const header &h, const persistent_entity *ents, int nents, const sqr *cubes, int ncubes)
{
    header tmp = h;
    mapheader_lilswap_base(&tmp);                  // endian layer
    mapheader_lilswap_tail(&tmp);                  // endian layer
    out.put((const uchar *)&tmp, sizeof(header));
    for(int i = 0; i < nents; i++)
    {
        persistent_entity e = ents[i];
        entity_lilswap(&e);                        // endian layer
        out.put((const uchar *)&e, sizeof(persistent_entity));
    }
    encode_cubes(out, cubes, ncubes);              // 8-bit fields only, nothing to swap
}

static bool read_mapblock(ucharbuf &in, header &h, persistent_entity *ents, int nents, sqr *cubes, int ncubes)
{
    memset(&h, 0, sizeof(h));
    if(in.get((uchar *)&h, sizeof(header)) != int(sizeof(header))) return false;
    mapheader_lilswap_base(&h);                    // endian layer
    mapheader_lilswap_tail(&h);                    // endian layer
    for(int i = 0; i < nents; i++)
    {
        if(in.get((uchar *)&ents[i], sizeof(persistent_entity)) != int(sizeof(persistent_entity))) return false;
        entity_lilswap(&ents[i]);                  // endian layer
    }
    if(!decode_cubes(in, cubes, ncubes)) return false;
    return !in.overread();
}

// unpatched AC on this host: the structs go to disk unconverted (only correct on a little-endian host)
static void write_mapblock_legacy(vector<uchar> &out, const header &h, const persistent_entity *ents, int nents, const sqr *cubes, int ncubes)
{
    out.put((const uchar *)&h, sizeof(header));
    for(int i = 0; i < nents; i++) out.put((const uchar *)&ents[i], sizeof(persistent_entity));
    encode_cubes(out, cubes, ncubes);
    sqr_lilswap(NULL, 0);                          // documented no-op for map geometry
}

// the big-endian memory image of a value (independent, hand written field list)
static void swapimage_header(header &h)
{
    endianswap(&h.version, 4);
    endianswap(&h.waterlevel, 1);
    endianswap(&h.maprevision, 4);                 // maprevision, ambient, flags, timestamp
    endianswap(h.reserved, 10);
}

static void swapimage_entity(persistent_entity &e)
{
    endianswap((short *)&e.x, 4);                  // x, y, z, attr1
    endianswap(&e.attr5, 1);
}

static void makerandom_entity(persistent_entity &e)
{
    e.x = short(rnd32());
    e.y = short(rnd32());
    e.z = short(rnd32());
    e.attr1 = short(rnd32());
    e.type = rnd8();
    e.attr2 = rnd8();
    e.attr3 = rnd8();
    e.attr4 = rnd8();
    e.attr5 = short(rnd32());
    e.attr6 = char(rnd8());
    e.attr7 = rnd8();
}

static void makerandom_cube(sqr &s)
{
    testsqrdefault(&s);
    if(rnd32() % 4 == 0) { s.type = SOLID; s.wtex = s.utex = rnd8(); s.vdelta = rnd8(); }
    else
    {
        s.type = uchar(1 + rnd32() % (MAXTYPE - 2));
        s.floor = char(rnd8());
        s.ceil = char(rnd8());
        if(s.floor >= s.ceil) s.ceil = char(s.floor + 1);
        s.wtex = rnd8(); s.ftex = rnd8(); s.ctex = rnd8(); s.utex = rnd8();
        s.vdelta = rnd8(); s.tag = rnd8();
    }
}

#define MAXENT 8
#define MAXCUBES 40

struct mapblock
{
    header h;
    persistent_entity ents[MAXENT];
    sqr cubes[MAXCUBES];
    int numents, numcubes;
};

static void make_mapblock(mapblock &m, int seed)
{
    rngseed(uint(seed));
    memset(&m, 0, sizeof(m));
    memcpy(m.h.head, "ACMP", 4);
    m.h.version = MAPVERSION;
    m.h.headersize = sizeof(header);
    m.h.sfactor = SMALLEST_FACTOR + int(rnd32() % (LARGEST_FACTOR - SMALLEST_FACTOR + 1));
    m.h.numents = m.numents = 1 + int(rnd32() % MAXENT);
    for(int i = 0; i < int(sizeof(m.h.maptitle)); i++) m.h.maptitle[i] = (i < 6 || rnd32() % 5) ? char('a' + rnd32() % 26) : 0;
    for(int t = 0; t < 3; t++) for(int i = 0; i < 256; i++) m.h.texlists[t][i] = rnd8();
    m.h.waterlevel = int(rnd32()) - int(rnd32());
    for(int i = 0; i < 4; i++) m.h.watercolor[i] = rnd8();
    m.h.maprevision = int(rnd32() >> 8);
    m.h.ambient = int(rnd32() % 256);
    m.h.flags = int(rnd32() % 0x10000);
    m.h.timestamp = int(rnd32());
    for(int i = 0; i < 10; i++) m.h.reserved[i] = 0;
    for(int i = 0; i < m.numents; i++) makerandom_entity(m.ents[i]);
    m.numcubes = 1 + int(rnd32() % MAXCUBES);
    for(int i = 0; i < m.numcubes; i++)
    {
        makerandom_cube(m.cubes[i]);
        if(i > 2 && rnd32() % 3 == 0) m.cubes[i] = m.cubes[i-1];   // runs, which is what rle is for
    }
}

static void test_mapblock()
{
    printf("[3] cgz-style map block: unchanged on little-endian, readable on big-endian\n");

    mapblock src, be;
    make_mapblock(src, 1);
    be = src;
    swapimage_header(be.h);
    loopi(src.numents) swapimage_entity(be.ents[i]);

    // (a) the normal host build: write, read back, nothing changes
    vector<uchar> le;
    endianswapforcetest(0);
    write_mapblock(le, src.h, src.ents, src.numents, src.cubes, src.numcubes);
    CHECK(le.length() > int(sizeof(header)) + src.numents * int(sizeof(persistent_entity)));

    header rh;
    persistent_entity rents[MAXENT];
    sqr rcubes[MAXCUBES];
    ucharbuf a(le.getbuf(), le.length());
    CHECK(read_mapblock(a, rh, rents, src.numents, rcubes, src.numcubes));
    CHECK(!a.overread());
    CHECK(!memcmp(&rh, &src.h, sizeof(header)));
    CHECK(!memcmp(rents, src.ents, src.numents * sizeof(persistent_entity)));
    CHECK(!memcmp(rcubes, src.cubes, src.numcubes * sizeof(sqr)));

    // byte level: the header ints really are little-endian on disk
    CHECKM(le[0], 'A');
    CHECKM(le[1], 'C');
    CHECKM(le[3], 'P');
    CHECKM(le[4], MAPVERSION & 0xFF);
    CHECKM(le[5], (MAPVERSION >> 8) & 0xFF);
    CHECKM(le[6], 0);
    CHECKM(le[7], 0);
    const int wl = 916;                             // offsetof(header, waterlevel), checked in part 1
    CHECKM(le[wl], src.h.waterlevel & 0xFF);
    CHECKM(le[wl+1], (src.h.waterlevel >> 8) & 0xFF);
    CHECKM(le[wl+2], (src.h.waterlevel >> 16) & 0xFF);
    CHECKM(le[wl+3], (src.h.waterlevel >> 24) & 0xFF);
    const int ent_off = int(sizeof(header));        // first entity record: x is a short at offset 0
    CHECKM(le[ent_off], src.ents[0].x & 0xFF);
    CHECKM(le[ent_off+1], (src.ents[0].x >> 8) & 0xFF);

    // (b) the same logical map on a big-endian host writes the same little-endian file
    endianswapforcetest(1);
    vector<uchar> bebytes;
    write_mapblock(bebytes, be.h, be.ents, be.numents, be.cubes, be.numcubes);
    CHECKM(bebytes.length(), le.length());
    CHECK(!memcmp(bebytes.getbuf(), le.getbuf(), le.length()));

    // ... and reading that file gives exactly the big-endian memory image of the values
    header bh;
    persistent_entity bents[MAXENT];
    sqr bcubes[MAXCUBES];
    ucharbuf b(le.getbuf(), le.length());
    CHECK(read_mapblock(b, bh, bents, src.numents, bcubes, src.numcubes));
    CHECK(!b.overread());
    CHECK(!memcmp(&bh, &be.h, sizeof(header)));
    CHECK(!memcmp(bents, be.ents, src.numents * sizeof(persistent_entity)));
    CHECK(!memcmp(bcubes, src.cubes, src.numcubes * sizeof(sqr)));   // cubes have no >8bit fields
    endianswapforcetest(-1);

    // (c) before/after: unpatched AC vs. the endian layer with the swaps off
    vector<uchar> legacy;
    write_mapblock_legacy(legacy, src.h, src.ents, src.numents, src.cubes, src.numcubes);
    CHECKM(legacy.length(), le.length());
    CHECK(!memcmp(legacy.getbuf(), le.getbuf(), le.length()));
    filesave("bin/endian_map_legacy.bin", legacy.getbuf(), legacy.length());
    filesave("bin/endian_map_new.bin", le.getbuf(), le.length());
    dumphex("legacy (unpatched AC, little-endian host) first 24 bytes", legacy.getbuf(), 24);
    dumphex("new    (endian layer, swaps off)              first 24 bytes", le.getbuf(), 24);
}

////////////////////////////////////////////////  part 4: mini fuzz  ////////////////////////////////////////////////

static void test_fuzz()
{
    const int iterations = 500;
    printf("[4] mini fuzz: %d random map blocks written little-endian, read back as a big-endian host\n", iterations);
    int bad = 0;
    for(int it = 0; it < iterations; it++)
    {
        mapblock m, mbe;
        make_mapblock(m, it * 7919 + 13);
        mbe = m;
        swapimage_header(mbe.h);
        for(int i = 0; i < m.numents; i++) swapimage_entity(mbe.ents[i]);

        endianswapforcetest(0);
        vector<uchar> le;
        write_mapblock(le, m.h, m.ents, m.numents, m.cubes, m.numcubes);
        header rh;
        persistent_entity rents[MAXENT];
        sqr rcubes[MAXCUBES];
        ucharbuf r0(le.getbuf(), le.length());
        bool ok = read_mapblock(r0, rh, rents, m.numents, rcubes, m.numcubes) && !r0.overread();
        ok = ok && !memcmp(&rh, &m.h, sizeof(header));
        ok = ok && !memcmp(rents, m.ents, m.numents * sizeof(persistent_entity));
        ok = ok && !memcmp(rcubes, m.cubes, m.numcubes * sizeof(sqr));

        // the big-endian host must write the very same file and read it back unchanged
        endianswapforcetest(1);
        vector<uchar> be;
        write_mapblock(be, mbe.h, mbe.ents, m.numents, mbe.cubes, m.numcubes);
        ok = ok && be.length() == le.length() && !memcmp(be.getbuf(), le.getbuf(), le.length());
        header rbh;
        persistent_entity rbents[MAXENT];
        sqr rbcubes[MAXCUBES];
        ucharbuf r1(le.getbuf(), le.length());
        ok = ok && read_mapblock(r1, rbh, rbents, m.numents, rbcubes, m.numcubes) && !r1.overread();
        ok = ok && !memcmp(&rbh, &mbe.h, sizeof(header));
        ok = ok && !memcmp(rbents, mbe.ents, m.numents * sizeof(persistent_entity));
        ok = ok && !memcmp(rbcubes, m.cubes, m.numcubes * sizeof(sqr));
        endianswapforcetest(-1);

        if(!ok)
        {
            bad++;
            if(bad < 4) printf("  mismatch in iteration %d (map \"%.31s\")\n", it, m.h.maptitle);
        }
    }
    CHECKM(bad, 0);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);   // unbuffered: no output is lost if a check crashes
    printf("endian layer test - host is %s\n\n", (*(const uchar *)&islittleendian) ? "little-endian (swaps are no-ops)" : "big-endian (swaps active)");
    test_primitives();
    test_network();
    test_mapblock();
    test_fuzz();
    printf("\n%d checks, %d failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
