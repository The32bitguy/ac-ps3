// Host-side security regression test for the wave-4 untrusted-input hardening
// (see docs/security-hardening.md and .sunfire/runs/20261204-183634-106a89/report.md).
//
// The parsers that were fixed run in client/server translation units that the host build does not
// compile (bot_waypoint.cpp, worldio.cpp) or in code that needs the whole engine to link
// (server.cpp, serverfiles.h), so this test drives the *production* guards those parsers now use -
// they live inline in src/tools.h exactly so that this file can exercise the same code - on the same
// crafted bytes a hostile server or file feeds them:
//
//   finding 11  .wpt header with iWPCount = 100000            -> recordcountfits() refuses it
//   finding 16  .wpt link with path_index = 5000 / -1         -> recordcountfits() refuses it
//   finding 15/17/18  "../../x", "a/b", "C:\x", "/x" stems    -> safeplainfilename() refuses them
//   finding 12  cgz case-255 run of 255 cubes at the last cube -> rlerunextend() refuses, memory
//                                                                around the layout stays untouched
//   finding 19  "addgban <5000 chars>" off the master socket   -> firsttoken() truncates, canary
//                                                                bytes around the buffer survive
//
// Everything is read/written through the engine's own little-endian helpers (getlil32) and the
// buffers carry sentinel canaries, so an out-of-bounds write shows up as a failed check even
// without a sanitizer. Build and run with tools/tests/security_test.sh (it additionally re-runs
// this file under -fsanitize=address,undefined when a Linux g++ is available).

#include "cube.h"

static int checks = 0, failures = 0;

static void checkfail(const char *what, int line)
{
    failures++;
    printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(c) do { checks++; if(!(c)) checkfail(#c, __LINE__); } while(0)
#define CHECKM(a, b) do { checks++; if((long)(a) != (long)(b)) { printf("FAIL line %d: %s = %ld, expected %s = %ld\n", __LINE__, #a, (long)(a), #b, (long)(b)); failures++; } } while(0)

////////////////////////////////////////////////////////  crafted .wpt images  ////////////////////////////////////////////////////////

// waypoint_header_s as it sits on disk: szFileType[10], iFileVersion, iFileFlags, iWPCount,
// szMapName[32] (src/bot/bot_waypoint.h), all wider fields little-endian.
#define WPT_HDR_SIZE (10 + 3*4 + 32)
// a version-1 record is the origin, iFlags and the (never loaded) link bookkeeping; only the prefix
// matters for the count/link checks: iFlags, vec origin
#define WPT_V1_REC_PREFIX (4 + 3*4)

static void putwptheader(uchar *buf, int version, int wpcount, const char *map)
{
    memset(buf, 0, WPT_HDR_SIZE);
    memcpy(buf, "cube_bot", 8);
    putlil32(buf + 10, (uint)version);
    putlil32(buf + 14, 0);                 // iFileFlags
    putlil32(buf + 18, (uint)wpcount);     // iWPCount
    copystring((char *)buf + 22, map, 32);
}

// the production guard, given the count the loader read out of the file
static bool wptcountaccepted(const uchar *header, int capacity)
{
    return recordcountfits((int)getlil32(header + 18), capacity);
}

// a version-1 link record: short count, then `count` int link indexes (little-endian)
static int wptputlink(uchar *buf, const int *indexes, int count)
{
    int n = 0;
    buf[n++] = uchar(count & 0xff);
    buf[n++] = uchar((count >> 8) & 0xff);
    for(int i = 0; i < count; i++, n += 4) putlil32(buf + n, (uint)indexes[i]);
    return n;
}

// the production guard for a link, given the number of records actually loaded
static bool wptlinkaccepted(const uchar *links, int loaded, int which)
{
    int path_index = (int)getlil32(links + 2 + which*4);
    return recordcountfits(path_index, loaded - 1);
}

////////////////////////////////////////////////////////  crafted cgz geometry  ////////////////////////////////////////////////////////

// One pass of the geometry loop of servermap::load() (src/serverfiles.h) for a single
// run-length block, driven exactly like the loader drives it: `ss` walks the layout buffer, `ee`
// is its end, and a run that does not fit aborts the load.
static bool load255run(uchar *layout, int layoutelems, int elembytes, int *used, int run)
{
    uchar *ss = layout + (size_t)(*used) * elembytes, *ee = layout + (size_t)layoutelems * elembytes;
    uchar *ns = rlerunextend(ss, layout, run, ee, elembytes);   // src == layout is enough: the guard
    if(!ns) return false;                                       // must decide before copying
    *used = (int)((ns - layout) / elembytes);
    return true;
}

////////////////////////////////////////////////////////  crafted master-server line  //////////////////////////////////////////////////////////

// processmasterinput()'s bounded parse (src/server.cpp): first token of the line after "addgban "
static bool masteraddgban(const char *line, char *val, size_t valsize)
{
    static const char cmd[] = "addgban ";
    if(strncmp(line, cmd, sizeof(cmd)-1)) return false;
    return firsttoken(line + sizeof(cmd)-1, val, valsize);
}

////////////////////////////////////////////////////////  checks  //////////////////////////////////////////////////////////

static void checkwaypointcounts(void)
{
    printf("[finding 11/16] waypoint file counts and link indexes\n");
    uchar header[WPT_HDR_SIZE];

    // the attack from the report: a version-1 file claiming 100000 waypoints
    putwptheader(header, 1, 100000, "ac_desert");
    CHECK(!wptcountaccepted(header, 1024));
    // 1024 is the size of the loader's array, so it still fits; 1025 does not
    putwptheader(header, 1, 1024, "ac_desert");
    CHECK(wptcountaccepted(header, 1024));
    putwptheader(header, 1, 1025, "ac_desert");
    CHECK(!wptcountaccepted(header, 1024));
    // 0 waypoints is a legal (if useless) file; a negative count is not
    putwptheader(header, 1, 0, "ac_desert");
    CHECK(wptcountaccepted(header, 1024));
    putwptheader(header, 1, -1, "ac_desert");
    CHECK(!wptcountaccepted(header, 1024));
    putwptheader(header, 1, 0x7fffffff, "ac_desert");
    CHECK(!wptcountaccepted(header, 1024));

    // link records: only indexes inside [0, loaded) may reach WPs[]
    int idx[3];
    uchar links[2 + 3*4];
    idx[0] = 0; idx[1] = 5000; idx[2] = -1;
    wptputlink(links, idx, 3);
    CHECK(wptlinkaccepted(links, 1024, 0));      // index 0: fine
    CHECK(!wptlinkaccepted(links, 1024, 1));     // index 5000: past the loaded records
    CHECK(!wptlinkaccepted(links, 1024, 2));     // index -1: before the array
    idx[0] = 1023; idx[1] = 1024; idx[2] = 0;
    wptputlink(links, idx, 3);
    CHECK(wptlinkaccepted(links, 1024, 0));      // last valid element
    CHECK(!wptlinkaccepted(links, 1024, 1));     // one past the end
    // with a truncated file (fewer records loaded than the header claimed) the range shrinks
    CHECK(!wptlinkaccepted(links, 3, 0));
    CHECK(!wptlinkaccepted(links, 1023, 0));     // index 1023 needs 1024 loaded records
    CHECK(!wptlinkaccepted(links, 0, 0));        // nothing loaded: even index 0 is out of range
}

static void checkfilenames(void)
{
    printf("[findings 15/17/18] server-supplied names that become file paths\n");
    // map/demo names that try to leave bot/waypoints/ or demos/
    CHECK(!safeplainfilename("../../x", 64));
    CHECK(!safeplainfilename("..", 64));
    CHECK(!safeplainfilename("../..", 64));
    CHECK(!safeplainfilename("sub/../../../etc/passwd", 64));
    CHECK(!safeplainfilename("a/b", 64));
    CHECK(!safeplainfilename("a\\b", 64));
    CHECK(!safeplainfilename("/abs/path", 64));
    CHECK(!safeplainfilename("C:\\windows\\system32\\x", 64));
    CHECK(!safeplainfilename("c:x", 64));
    CHECK(!safeplainfilename("", 64));
    CHECK(!safeplainfilename(NULL, 64));
    CHECK(!safeplainfilename("a..b", 64));            // ".." inside a name
    CHECK(!safeplainfilename("ac_desert\n", 64));     // control character from a packet
    CHECK(!safeplainfilename("ac_desert\tx", 64));
    // the length bound: a stem must leave room for "name.wpt" in the destination buffer
    CHECK(!safeplainfilename("0123456789abcdef", 16));    // 16 chars + terminator = 17 > 16
    CHECK(safeplainfilename("0123456789abcde", 16));      // 15 + terminator = 16: fits
    CHECK(!safeplainfilename("0123456789abcde", 15));

    // legitimate names must still pass (no over-blocking)
    CHECK(safeplainfilename("ac_desert", 64));
    CHECK(safeplainfilename("ac_snow-2", 64));
    CHECK(safeplainfilename("ac_desert2_tdm", 64));
    CHECK(safeplainfilename("1.3.0.2", 64));
    CHECK(safeplainfilename("ac_desert_2026-12-04_19.00.00", 64));
    CHECK(safeplainfilename("official_my_map.v2", 64));
    CHECK(safeplainfilename(".hidden", 64));
}

static void checkrleruns(void)
{
    printf("[finding 12] map geometry run-length blocks (serverfiles.h case 255, worldio.cpp)\n");
    const int elems = 16, bytes = 4;                  // a miniature layout: 16 cubes of 4 bytes
    const int guard = 8;
    uchar *buf = new uchar[elems*bytes + 2*guard];
    memset(buf, 0xAA, elems*bytes + 2*guard);         // canaries on both sides
    uchar *layout = buf + guard;

    // 1. a run that fits: 4 cubes from an empty layout
    int used = 0;
    memset(layout, 0xAA, elems*bytes);
    CHECK(load255run(layout, elems, bytes, &used, 4));
    CHECKM(used, 4);

    // 2. the attack: a 255-cube run when 1 cube is left (sfactor 10 layout, near ee)
    used = elems - 1;
    memset(layout, 0xAA, elems*bytes);
    CHECK(!load255run(layout, elems, bytes, &used, 255));
    CHECKM(used, elems - 1);                          // still where it was: nothing was written
    CHECK(layout[elems*bytes - 1] == 0xAA);           // the last cube was not touched
    for(int i = 0; i < guard; i++)
    {
        CHECK(buf[i] == 0xAA);                        // leading canary
        CHECK(buf[guard + elems*bytes + i] == 0xAA);  // trailing canary (the OOB write of the report)
    }

    // 3. exactly filling the layout is still legal, one more cube is not
    used = elems - 4;
    memset(layout, 0xAA, elems*bytes);
    CHECK(load255run(layout, elems, bytes, &used, 4));
    CHECKM(used, elems);
    CHECK(!load255run(layout, elems, bytes, &used, 1));

    // 4. a full 255-run at the end of a size-10 layout (1<<20 cubes) is refused, not wrapped
    const int big = 1 << 20;
    uchar *bigbuf = new uchar[big*bytes + 2*guard];
    memset(bigbuf, 0xAA, big*bytes + 2*guard);
    int bigused = big - 1;
    CHECK(!load255run(bigbuf + guard, big, bytes, &bigused, 255));
    CHECK(bigused == big - 1);
    CHECK(bigbuf[0] == 0xAA && bigbuf[guard + big*bytes] == 0xAA);
    delete[] bigbuf;

    // 5. degenerate runs: 0 copies nothing, a negative run is refused
    used = 0;
    memset(layout, 0xAA, elems*bytes);
    CHECK(load255run(layout, elems, bytes, &used, 0));
    CHECKM(used, 0);
    CHECK(!load255run(layout, elems, bytes, &used, -1));

    delete[] buf;
}

static void checkmasterline(void)
{
    printf("[finding 19] master-server 'addgban' line\n");
    char val[260 + 8];
    memset(val, 0x5A, sizeof(val));

    // a normal line
    CHECK(masteraddgban("addgban 123.45.67.89\n", val, 260));
    CHECK(!strcmp(val, "123.45.67.89"));
    CHECK(val[260] == 0x5A);                          // canary behind the buffer

    // the attack: 5000 characters of argument
    char *line = new char[5010];
    strcpy(line, "addgban ");
    for(int i = 0; i < 5000; i++) line[8 + i] = 'a';
    line[5008] = '\n';
    line[5009] = '\0';
    memset(val, 0x5A, sizeof(val));
    CHECK(masteraddgban(line, val, 260));
    CHECKM(strlen(val), 259);                         // truncated, not overflowed
    for(int i = 0; i < 259; i++) CHECK(val[i] == 'a');
    CHECK(val[259] == 0);   // the truncation itself: terminator, not file data
    for(int i = 260; i < (int)sizeof(val); i++) CHECK(val[i] == 0x5A);  // canary intact
    delete[] line;

    // no token at all: no gban, and val stays empty
    CHECK(!masteraddgban("addgban\n", val, 260));
    CHECK(!masteraddgban("addgban    \t \r\n", val, 260));
    // a different command is not parsed as one
    CHECK(!masteraddgban("cleargbans\n", val, 260));
    // leading blanks are skipped, the first token wins
    CHECK(masteraddgban("addgban     10.0.0.0 20.0.0.0\n", val, 260));
    CHECK(!strcmp(val, "10.0.0.0"));
}

int main(void)
{
    printf("AC-PS3 untrusted-input hardening test (docs/security-hardening.md)\n\n");
    checkwaypointcounts();
    checkfilenames();
    checkrleruns();
    checkmasterline();
    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
