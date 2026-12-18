// implementation of generic tools

#include "cube.h"

extern bool isdedicated;

#ifdef NO_POSIX_R
char *strtok_r(char *s, const char *delim, char **b)
{
    if(s) *b = s;
    *b += strspn(*b, delim);
    if(!**b) return NULL;
    s = *b;
    *b += strcspn(s, delim);
    if(**b) *(*b)++ = '\0';
    return s;
}
#endif

string _timestringbuffer = "";

const char *timestring(time_t t, bool local, const char *fmt, char *buf)
{
#ifdef NO_POSIX_R
    struct tm *timeinfo;
    timeinfo = local ? localtime(&t) : gmtime (&t);
#else
    struct tm *timeinfo, b;
    timeinfo = local ? localtime_r(&t, &b) : gmtime_r(&t, &b);
#endif
    strftime(buf, sizeof(string) - 1, fmt && *fmt ? fmt : "%Y%m%d_%H.%M.%S", timeinfo); // sortable time for filenames
    return buf;
}

const char *asctimestr()
{
    return timestring(true, "%c");
}

const char *numtime()
{
    static string numt;
    time_t t = time(NULL);
    int t1 = t / 1000000, t2 = t % 1000000;
    formatstring(numt)("%d%06d", t1, t2);
    return numt + strspn(numt, "0");
}

static const uchar transformenttab[] = {
            /* mapformat     1..5                               6..7     */
            /*  0 */   /* NOTUSED        */ NOTUSED,      /* NOTUSED     */ NOTUSED,
            /*  1 */   /* LIGHT          */ LIGHT,        /* LIGHT       */ LIGHT,
            /*  2 */   /* PLAYERSTART    */ PLAYERSTART,  /* PLAYERSTART */ PLAYERSTART,
            /*  3 */   /* I_SHELLS       */ I_AMMO,       /* I_CLIPS     */ I_CLIPS,
            /*  4 */   /* I_BULLETS      */ I_AMMO,       /* I_AMMO      */ I_AMMO,
            /*  5 */   /* I_ROCKETS      */ I_AMMO,       /* I_GRENADE   */ I_GRENADE,
            /*  6 */   /* I_ROUNDS       */ I_AMMO,       /* I_HEALTH    */ I_HEALTH,
            /*  7 */   /* I_HEALTH       */ I_HEALTH,     /* I_ARMOUR    */ I_ARMOUR,
            /*  8 */   /* I_BOOST        */ I_HEALTH,     /* I_AKIMBO    */ I_AKIMBO,
            /*  9 */   /* I_GREENARMOUR  */ I_HELMET,     /* MAPMODEL    */ MAPMODEL,
            /* 10 */   /* I_YELLOWARMOUR */ I_ARMOUR,     /* CARROT      */ CARROT,
            /* 11 */   /* I_QUAD         */ I_AKIMBO,     /* LADDER      */ LADDER,
            /* 12 */   /* TELEPORT       */ NOTUSED,      /* CTF_FLAG    */ CTF_FLAG,
            /* 13 */   /* TELEDEST       */ NOTUSED,      /* SOUND       */ SOUND,
            /* 14 */   /* MAPMODEL       */ MAPMODEL,     /* CLIP        */ CLIP,
            /* 15 */   /* MONSTER        */ NOTUSED,      /* PLCLIP      */ PLCLIP,
            /* 16 */   /* CARROT         */ NOTUSED,                        16,
            /* 17 */   /* JUMPPAD        */ NOTUSED,                        17      };

void transformoldentitytypes(int mapversion, uchar &enttype)
{
    const uchar *usetab = transformenttab + (mapversion > 5 ? 1 : 0);
    if(mapversion < 8 && enttype < 18) enttype = usetab[enttype * 2];
}

int fixmapheadersize(int version, int headersize)   // we can't trust hdr.headersize for file versions < 10 (thx flow)
{
    if(version < 4) return sizeof(header) - sizeof(int) * 16;
    else if(version == 7 || version == 8) return sizeof(header) + sizeof(char) * 128;  // mediareq
    else if(version < 10 || headersize < int(sizeof(header))) return sizeof(header);
    return headersize;
}

header *peekmapheader(uchar *data, int len) // extract the header from an in-memory mapfile (doesn't process all values: only used to get the map revision and timestamp)
{
    static header h;
    uLongf rawsize = (int)sizeof(header);
    if(uncompress((Bytef*)&h, &rawsize, data, len) == Z_BUF_ERROR && (!strncmp(h.head, "CUBE", 4) || !strncmp(h.head, "ACMP",4)))
    {
        lilswap(&h.version, 4); // version, headersize, sfactor, numents
        if(h.version < 4) memset(&h.waterlevel, 0, sizeof(int) * 16);
        else lilswap(&h.maprevision, 4); // maprevision, ambient, flags, timestamp
        return &h;
    }
    return NULL;
}

// map geometry statistics

servsqr *createservworld(const sqr *s, int _cubicsize) // create a server-style floorplan on the client, to use same statistics functions on client and server
{
    servsqr *res = new servsqr[_cubicsize], *d = res;
    loopirev(_cubicsize)
    {
        d->type = s->type == SOLID ? SOLID : ((s->type & TAGTRIGGERMASK) | (s->tag & ~TAGTRIGGERMASK)); // guaranteed to not have tagclips on SOLID cubes - so we can check for SOLID without masks
        d->ceil = s->ceil;
        d->floor = s->floor;
        d->vdelta = s->vdelta;
        d++;
        s++;
    }
    return res;
}

int calcmapdims(mapdim_s &md, const servsqr *s, int _ssize)
{
    int res = 0;
    md.x1 = md.y1 = _ssize;
    md.x2 = md.y2 = 0;
    md.minfloor = 127; md.maxceil = -128;
    for(int y = 0; y < _ssize; y++) for(int x = 0; x < _ssize; x++)
    {
        if((s->type & TAGTRIGGERMASK) != SOLID)
        {
            if(x < md.x1) md.x1 = x;
            if(x > md.x2) md.x2 = x;
            if(y < md.y1) md.y1 = y;
            md.y2 = y;
            if(s->floor < md.minfloor) md.minfloor = s->floor;
            if(s->ceil > md.maxceil) md.maxceil = s->ceil;
        }
        s++;
    }
    if(md.x2 < md.x1 || md.y2 < md.y1)
    { // map is completely solid -> default to empty map values
        md.x1 = md.y1 = 2;
        md.x2 = md.y2 = _ssize - 3;
        md.minfloor = 0;
        md.maxceil = 16;
        res = -1; // reject map on servers
    }
    if(md.x1 < MINBORD || md.y1 < MINBORD || md.x2 >= _ssize - MINBORD || md.y2 >= _ssize - MINBORD) res = -2; // reject map because of world border violation
    md.xspan = md.x2 - md.x1 + 1;
    md.yspan = md.y2 - md.y1 + 1;
    md.xm = md.x1 + md.xspan / 2.0f;
    md.ym = md.y1 + md.yspan / 2.0f;
    return res;
}

int calcmapareastats(mapareastats_s &ms, servsqr *_servworld, int _ssize, const mapdim_s &md)
{
    memset(&ms, 0, sizeof(ms));

    // count steep FHF and CHF
    int linegap = _ssize - md.xspan;
    #ifndef STANDALONE
    int totalmax = 0;
    #endif
    servsqr *bb = _servworld + _ssize * md.y1 + md.x1, *ss = bb;
    for(int j = md.yspan; j > 0; j--, ss += linegap) loopirev(md.xspan)
    {
        int type = ss->type & TAGTRIGGERMASK;
        if(type == FHF || type == CHF) // only CHF and FHF use vdelta
        {
            servsqr *r[3] = { ss + 1, ss + _ssize, ss + _ssize + 1 };
            int min = ss->vdelta, max = min;
            loopi(3)
            {
                if(r[i]->vdelta < min) min = r[i]->vdelta;
                else if(r[i]->vdelta > max) max = r[i]->vdelta;
            }
            max -= min;
            #ifndef STANDALONE
            if(max > totalmax)
            {
                ms.steepest = int(ss - _servworld);
                totalmax = max;
            }
            #endif
            int d = max / MAS_VDELTA_QUANT;
            ASSERT(d >= 0);
            if(d >= MAS_VDELTA_TABSIZE) d = MAS_VDELTA_TABSIZE - 1;
            ms.vdd[d]++;
        }
        ss++;
    }
    loopirev(MAS_VDELTA_TABSIZE) ms.vdds = (ms.vdds << 2) | ((ms.vdd[i] > MAS_VDELTA_THRES) << 1) | (ms.vdd[i] > 0);

    // check occlusion by SOLIDs (destroys vdelta values)
    ss = bb;
    for(int j = md.yspan; j > 0; j--, ss += linegap) loopirev(md.xspan) (ss++)->vdelta = 0; // reset all vdelta values
    int xc = (md.xspan + MAS_GRID / 2) / (MAS_GRID + 1), yc = (md.yspan + MAS_GRID / 2) / (MAS_GRID + 1);
    if(md.x1 + MAS_GRID * xc >= _ssize || md.y1 + MAS_GRID * yc >= _ssize) return -1; // malformed map
    int xb = min(md.x1 + xc, _ssize - MAS_GRID * xc - md.x1 - 1) / 2, yb = min(md.y1 + yc, _ssize - MAS_GRID * yc - md.y1 - 1) / 2; // make sure, all tp points are inside the map area
    int tgx = min(xb, max(3, xc / 3)), tgy = min(yb, max(3, yc / 3)) * _ssize, tp[8] = { tgx, -tgx, tgy, -tgy, 2 * tgx + 2 * tgy, -2 * tgx - 2 * tgy, -2 * tgx + 2 * tgy, 2 * tgx - 2 * tgy }; // 8 positions to try, if the stariing point is solid
    uchar epoch = 1;
    servsqr *s = bb + xc + yc * _ssize; ss = s;
    vector<threeint> tab;
    threeint pp;
    for(int y = 0; y < MAS_GRID; y++, ss = s += _ssize * yc) for(int x = 0; x < MAS_GRID; x++, ss += xc) // measure visible area in MAS_GRID x MAS_GRID probe points
    { // calculate MAS_GRID^2 probe points (with a low-res version of computeraytable()
        servsqr *r = ss, *rr;
        if(SOLID(r)) loopi(8)
        { // if initial position is SOLID, we try 8 points around that spot
            if(!SOLID(r + tp[i]))
            {
                r += tp[i];
                break;
            }
        }
        pp.val2 = int(r - _servworld);
        int area = 0, volume = 0, frac;
        loopk(MAS_RESOLUTION)
        {
            #define RAYS(da, db) \
                rr = r; frac = 0; \
                for(;;) \
                { \
                    if((frac += k) >= MAS_RESOLUTION) rr += da, frac -= MAS_RESOLUTION; \
                    rr += db; \
                    if(SOLID(rr)) break; \
                    if(rr->vdelta != epoch) { area += 1; volume += rr->ceil - rr->floor; } \
                    rr->vdelta = epoch; \
                }
            RAYS(_ssize, 1);
            RAYS(_ssize, -1);
            RAYS(-_ssize, 1);
            RAYS(-_ssize, -1);
            RAYS(1, _ssize);
            RAYS(1, -_ssize);
            RAYS(-1, _ssize);
            RAYS(-1, -_ssize);
            #undef RAYS
        }
        pp.val1 = volume;
        pp.key = area;
        tab.add(pp);
        if(area) epoch++;
        if(!epoch) epoch++;
    }
    ss = bb;
    for(int j = md.yspan; j > 0; j--, ss += linegap) loopirev(md.xspan)
    {
        if(!SOLID(ss))
        {
            ms.total++;
            if(!ss->vdelta) ms.rest++; // count all cubes not in view of one of the probe points
        }
        ss++;
    }
    ASSERT(tab.length() == MAS_GRID2);
    tab.sort(cmpintdesc);
    loopv(tab)
    { // sort probe poiints in descending order of area
        ms.ppv[i] = tab[i].val1;
        ms.ppa[i] = tab[i].key;
        #ifndef STANDALONE
        ms.ppp[i] = tab[i].val2;
        #endif
    }
    return 0;
}

int lastflagdistancewarning = 0;
void calcentitystats(entitystats_s &es, const persistent_entity *pents, int pentsize)
{
#ifndef STANDALONE
    vector<persistent_entity> _pents;
    if(!pents)
    { // use regular ents list
        loopv(ents) _pents.add() = ents[i];
        pentsize = _pents.length();
        if(pentsize) pents = &_pents[0];
    }
#endif
    memset(&es, 0, sizeof(es));
    loopi(MAXENTTYPES) es.first[i] = pentsize;
    vector<int> picks;
    loopi(pentsize)
    {
        const persistent_entity &e = pents[i];
        if(e.type < MAXENTTYPES)
        {
            es.entcnt[e.type]++;
            if(es.first[e.type] == pentsize) es.first[e.type] = i;
            es.last[e.type] = i;
            if(e.type == PLAYERSTART) switch(e.attr2)
            {
                case 0:   es.spawns[0]++; break;
                case 1:   es.spawns[1]++; break;
                case 100: es.spawns[2]++; break;
                default: es.unknownspawns++; break;
            }
            if(e.type == CTF_FLAG) switch(e.attr2)
            {
                case 0:
                case 1:
                    es.flags[e.attr2]++;
                    es.flagents[e.attr2] = i;
                    break;
                default:
                    es.unknownflags++;
                    break;
            }
            if(isitem(e.type)) picks.add(i);
        }
    }
    es.hasffaspawns = es.spawns[2] >= MINSPAWNS;
    es.hasteamspawns = es.spawns[0] >= MINSPAWNS && es.spawns[1] >= MINSPAWNS;
    if(es.flags[0] == 1 && es.flags[1] == 1)
    {
        vec fd(pents[es.flagents[0]].x - pents[es.flagents[1]].x, pents[es.flagents[0]].y - pents[es.flagents[1]].y, 0);
        es.flagentdistance = fd.magnitude();
        #ifndef STANDALONE
        // the clientgame:server calls this too, so we need to check we didn't just warn already.
        if(es.flagentdistance < MINFLAGDISTANCE && (lastflagdistancewarning==0 || (lastmillis - lastflagdistancewarning) > 1000))
        {
            hudoutf("\f2flags \f3too close\f5! \f4[%d<%d]", es.flagentdistance, MINFLAGDISTANCE);
            lastflagdistancewarning = lastmillis;
        }
        #endif // STANDALONE
        es.hasflags = es.flagentdistance >= MINFLAGDISTANCE;
    }
    int r = 0;
    loopvjrev(picks) loopirev(j)
    { // calculate the distances between all pickups (takes n^2/2 calculations - which should be fine for any sane map)
        double d = pow2(pents[picks[i]].x - pents[picks[j]].x) + pow2(pents[picks[i]].y - pents[picks[j]].y); // deltaX^2 + deltaY^2
        frexp(d, &r);
        r /= 2; // sqrt ;)
        if(r > LARGEST_FACTOR) r = LARGEST_FACTOR;
        es.pickupdistance[r]++;
    }
    es.pickups = picks.length();
    es.modes_possible = gmode_possible(es.hasffaspawns, es.hasteamspawns, es.hasflags);
}
#if 0
const char *rateentitystats(entitystats_s &es)
{
    static char res[LARGEST_FACTOR + 1];


}
#endif

int cmpintasc(const int *a, const int *b) { return *a - *b; } // leads to ascending sort order
int cmpintdesc(const int *a, const int *b) { return *b - *a; } // leads to descending sort order
int stringsort(const char **a, const char **b) { return strcmp(*a, *b); }
int stringsortrev(const char **a, const char **b) { return strcmp(*b, *a); }
int stringsortignorecase(const char **a, const char **b) { return strcasecmp(*a, *b); }
int stringsortignorecaserev(const char **a, const char **b) { return strcasecmp(*b, *a); }

///////////////////////// debugging ///////////////////////

#if defined(WIN32) && !defined(_DEBUG) && !defined(__GNUC__)
void stackdumper(unsigned int type, EXCEPTION_POINTERS *ep)
{
    if(!ep) fatal("unknown type");
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CONTEXT *context = ep->ContextRecord;
    string out, t;
    formatstring(out)("Win32 Exception: 0x%x [0x%x]\n\n", er->ExceptionCode, er->ExceptionCode==EXCEPTION_ACCESS_VIOLATION ? er->ExceptionInformation[1] : -1);
    STACKFRAME sf = {{context->Eip, 0, AddrModeFlat}, {}, {context->Ebp, 0, AddrModeFlat}, {context->Esp, 0, AddrModeFlat}, 0};
    SymInitialize(GetCurrentProcess(), NULL, TRUE);

    while(::StackWalk(IMAGE_FILE_MACHINE_I386, GetCurrentProcess(), GetCurrentThread(), &sf, context, NULL, ::SymFunctionTableAccess, ::SymGetModuleBase, NULL))
    {
        struct { IMAGEHLP_SYMBOL sym; string n; } si = { { sizeof( IMAGEHLP_SYMBOL ), 0, 0, 0, sizeof(string) } };
        IMAGEHLP_LINE li = { sizeof( IMAGEHLP_LINE ) };
        DWORD off;
        if(SymGetSymFromAddr(GetCurrentProcess(), (DWORD)sf.AddrPC.Offset, &off, &si.sym) && SymGetLineFromAddr(GetCurrentProcess(), (DWORD)sf.AddrPC.Offset, &off, &li))
        {
            char *del = strrchr(li.FileName, '\\');
            formatstring(t)("%s - %s [%d]\n", si.sym.Name, del ? del + 1 : li.FileName, li.LineNumber);
            concatstring(out, t);
        }
    }
#if !defined(STANDALONE)
    if(clientlogfile) clientlogfile->printf("%s\n", out);
#endif
    fatal("%s", out);
}
#elif defined(linux) || defined(__linux) || defined(__linux__)

#include <execinfo.h>

// stack dumping on linux, inspired by Sachin Agrawal's sample code

struct signalbinder
{
    static void stackdumper(int sig)
    {
        printf("stacktrace:\n");
#if !defined(STANDALONE)
        if(clientlogfile) clientlogfile->printf("stacktrace\n");
#endif
        const int BTSIZE = 25;
        void *array[BTSIZE];
        int n = backtrace(array, BTSIZE);
        char **symbols = backtrace_symbols(array, n);
        for(int i = 0; i < n; i++)
        {
            printf("%s\n", symbols[i]);
#if !defined(STANDALONE)
            if(clientlogfile) clientlogfile->printf("%s\n", symbols[i]);
#endif
        }
        free(symbols);

        fatal("AssaultCube error (%d)", sig);

    }

    signalbinder()
    {
        // register signals to dump the stack if they are raised,
        // use constructor for early registering
        signal(SIGSEGV, stackdumper);
        signal(SIGFPE, stackdumper);
        signal(SIGILL, stackdumper);
        signal(SIGBUS, stackdumper);
        signal(SIGSYS, stackdumper);
        signal(SIGABRT, stackdumper);
    }
};

signalbinder sigbinder;

#endif


///////////////////////// misc tools ///////////////////////

bool cmpb(void *b, int n, enet_uint32 c)
{
    ENetBuffer buf;
    buf.data = b;
    buf.dataLength = n;
    return enet_crc32(&buf, 1)==c;
}

bool cmpf(char *fn, enet_uint32 c)
{
    int n = 0;
    char *b = loadfile(fn, &n);
    bool r = cmpb(b, n, c);
    delete[] b;
    return r;
}

enet_uint32 adler(unsigned char *data, size_t len)
{
    enet_uint32 a = 1, b = 0;
    while (len--)
    {
        a += *data++;
        b += a;
    }
    return b;
}

bool isbigendian()
{
    return endianswapping();   // endian layer (tools.h): host detection, overridable by endianswapforcetest()
}

void strtoupper(char *t, const char *s)
{
    if(!s) s = t;
    while(*s)
    {
        *t = toupper(*s);
        t++; s++;
    }
    *t = '\0';
}

const char *atoip(const char *s, enet_uint32 *ip)
{
    unsigned int d[4];
    int n;
    if(!s) return NULL;
    if(sscanf(s, "%u.%u.%u.%u%n", d, d + 1, d + 2, d + 3, &n) != 4)
    {
        *ip = strtoul(s, (char **)&s, 0); // try single-integer IPs
        return *ip > 0xffffff ? s : NULL; // require first octet to be non-zero to avoid misinterpreting faulty dotted IPs
    }
    *ip = 0;
    loopi(4)
    {
        if(d[i] > 255) return NULL;
        *ip = (*ip << 8) + d[i];
    }
    return s + n;
}

const char *atoipr(const char *s, iprange *ir)
{
    if((s = atoip(s, &ir->lr)) == NULL) return NULL;
    ir->ur = ir->lr;
    s += strspn(s, " \t");
    if(*s == '-')
    {
        if(!(s = atoip(s + 1, &ir->ur)) || ir->lr > ir->ur) return NULL;
    }
    else if(*s == '/')
    {
        int m, n;
        if(sscanf(s + 1, "%d%n", &m, &n) != 1 || m < 0 || m > 32) return NULL;
        unsigned long bm = (1 << (32 - m)) - 1;
        ir->lr &= ~bm;
        ir->ur |= bm;
        s += 1 + n;
    }
    return s;
}

const char *iptoa(const enet_uint32 ip, char *b)
{
    formatstring(b)("%d.%d.%d.%d", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    return b;
}

const char *iprtoa(const struct iprange &ipr, char *b)
{
    if(ipr.lr == ipr.ur) return iptoa(ipr.lr, b);
    else formatstring(b)("%d.%d.%d.%d-%d.%d.%d.%d", (ipr.lr >> 24) & 255, (ipr.lr >> 16) & 255, (ipr.lr >> 8) & 255, ipr.lr & 255, (ipr.ur >> 24) & 255, (ipr.ur >> 16) & 255, (ipr.ur >> 8) & 255, ipr.ur & 255);
    return b;
}

char *formatdemofilename(const char *demoformat, const char *timestampformat, const char *map, int mode, int srvclock, int secondsplayed, int secondsremaining, enet_uint32 ip, char *buf)
{
    vector<char> d;
    // we use the following internal mapping of formatchars:
    // %g : gamemode (int)      %G : gamemode (chr)             %F : gamemode (full)
    // %m : minutes remaining   %M : minutes played
    // %s : seconds remaining   %S : seconds played
    // %h : IP of server        %H : hostname of server (client only)
    // %n : mapName
    // %w : timestamp "when"
    bool did_map = false, did_mode = false, did_ts = false;
    for(const char *s = demoformat; *s; s++)
    {
        if(*s == '%')
        {
            switch(*++s)
            {
                case 'F': cvecconcat(d, fullmodestr(mode)); did_mode = true; break;
                case 'g': cvecprintf(d, "%d", mode); did_mode = true; break;
                case 'G': cvecconcat(d, acronymmodestr(mode)); did_mode = true; break;
                case 'H':
                    if(!isdedicated)
                    {
#ifndef STANDALONE
                        ENetAddress a = { htonl(ip), 0 };
                        cvecconcat(d, !enet_address_get_host(&a, buf, MAXSTRLEN) ? buf : "unknown");
                        break;
#endif
                    } // fallthrough to "IP" on dedicated servers
                case 'h': cvecconcat(d, ip ? iptoa(ip, buf) : "local"); break;
                case 'm': cvecprintf(d, "%d", secondsremaining / 60); break;
                case 'M': cvecprintf(d, "%d", secondsplayed / 60); break;
                case 'n': cvecconcat(d, map); did_map = true; break;
                case 's': cvecprintf(d, "%d", secondsremaining); break;
                case 'S': cvecprintf(d, "%d", secondsplayed); break;
                case 'w':
                {
                    time_t t = ((time_t) srvclock) * 60;
                    bool utc = *timestampformat == 'U';
                    cvecconcat(d, timestring(t, !utc, timestampformat + int(utc), buf));
                    did_ts = true;
                    break;
                }
                default:
                    if(*s) d.add(*s);
                    break;
            }
        }
        else d.add(*s);
    }
    d.add('\0');
    filtertext(buf, d.getbuf(), FTXT__DEMONAME);
    return did_map && did_mode && did_ts ? buf : formatdemofilename("%w_%h_%n_%G", "%Y%m%d_%H%M", map, mode, srvclock, secondsplayed, secondsremaining, ip, buf);
}

int cmpiprange(const struct iprange *a, const struct iprange *b)
{
    if(a->lr < b->lr) return -1;
    if(a->lr > b->lr) return 1;
    return 0;
}

int cmpipmatch(const struct iprange *a, const struct iprange *b)
{
    return - (a->lr < b->lr) + (a->lr > b->ur);
}

char *concatformatstring(char *d, const char *s, ...)
{
    static defvformatstring(temp, s, s);
    return concatstring(d, temp);
}

int cvecprintf(vector<char> &v, const char *s, ...)
{
    defvformatstring(temp, s, s);
    int len = strlen(temp);
    if(len) v.put(temp, len);
    return len;
}

int cvecconcat(vector<char> &v, const char *s)
{
    int len = strlen(s);
    if(len) v.put(s, len);
    return len;
}

const char *hiddenpwd(const char *pwd, int showchars)
{
    static int sc = 3;
    static string text;
    copystring(text, pwd);
    if(showchars > 0) sc = showchars;
    for(int i = (int)strlen(text) - 1; i >= sc; i--) text[i] = '*';
    return text;
}

int getlistindex(const char *key, const char *list[], bool acceptnumeric, int deflt)
{
    int max = 0;
    while(list[max] && list[max][0]) if(!strcasecmp(key, list[max])) return max; else max++;
    if(acceptnumeric && isdigit(key[0]))
    {
        int i = (int)strtol(key, NULL, 0);
        if(i >= 0 && i < max) return i;
    }
#if !defined(STANDALONE) && defined(_DEBUG)
    char *opts = conc(list, -1, true);
    if(!isdedicated && *key) clientlogf("warning: unknown token \"%s\" (not in list [%s])", key, opts);
    delstring(opts);
#endif
    return deflt;
}

//////////////// geometry utils ////////////////

static inline float det2x2(float a, float b, float c, float d) { return a*d - b*c; }
static inline float det3x3(float a1, float a2, float a3,
                           float b1, float b2, float b3,
                           float c1, float c2, float c3)
{
    return a1 * det2x2(b2, b3, c2, c3)
         - b1 * det2x2(a2, a3, c2, c3)
         + c1 * det2x2(a2, a3, b2, b3);
}

float glmatrixf::determinant() const
{
    float a1 = v[0], a2 = v[1], a3 = v[2], a4 = v[3],
          b1 = v[4], b2 = v[5], b3 = v[6], b4 = v[7],
          c1 = v[8], c2 = v[9], c3 = v[10], c4 = v[11],
          d1 = v[12], d2 = v[13], d3 = v[14], d4 = v[15];

    return a1 * det3x3(b2, b3, b4, c2, c3, c4, d2, d3, d4)
         - b1 * det3x3(a2, a3, a4, c2, c3, c4, d2, d3, d4)
         + c1 * det3x3(a2, a3, a4, b2, b3, b4, d2, d3, d4)
         - d1 * det3x3(a2, a3, a4, b2, b3, b4, c2, c3, c4);
}

void glmatrixf::adjoint(const glmatrixf &m)
{
    float a1 = m.v[0], a2 = m.v[1], a3 = m.v[2], a4 = m.v[3],
          b1 = m.v[4], b2 = m.v[5], b3 = m.v[6], b4 = m.v[7],
          c1 = m.v[8], c2 = m.v[9], c3 = m.v[10], c4 = m.v[11],
          d1 = m.v[12], d2 = m.v[13], d3 = m.v[14], d4 = m.v[15];

    v[0]  =  det3x3(b2, b3, b4, c2, c3, c4, d2, d3, d4);
    v[1]  = -det3x3(a2, a3, a4, c2, c3, c4, d2, d3, d4);
    v[2]  =  det3x3(a2, a3, a4, b2, b3, b4, d2, d3, d4);
    v[3]  = -det3x3(a2, a3, a4, b2, b3, b4, c2, c3, c4);

    v[4]  = -det3x3(b1, b3, b4, c1, c3, c4, d1, d3, d4);
    v[5]  =  det3x3(a1, a3, a4, c1, c3, c4, d1, d3, d4);
    v[6]  = -det3x3(a1, a3, a4, b1, b3, b4, d1, d3, d4);
    v[7]  =  det3x3(a1, a3, a4, b1, b3, b4, c1, c3, c4);

    v[8]  =  det3x3(b1, b2, b4, c1, c2, c4, d1, d2, d4);
    v[9]  = -det3x3(a1, a2, a4, c1, c2, c4, d1, d2, d4);
    v[10] =  det3x3(a1, a2, a4, b1, b2, b4, d1, d2, d4);
    v[11] = -det3x3(a1, a2, a4, b1, b2, b4, c1, c2, c4);

    v[12] = -det3x3(b1, b2, b3, c1, c2, c3, d1, d2, d3);
    v[13] =  det3x3(a1, a2, a3, c1, c2, c3, d1, d2, d3);
    v[14] = -det3x3(a1, a2, a3, b1, b2, b3, d1, d2, d3);
    v[15] =  det3x3(a1, a2, a3, b1, b2, b3, c1, c2, c3);
}

bool glmatrixf::invert(const glmatrixf &m, float mindet)
{
    float a1 = m.v[0], b1 = m.v[4], c1 = m.v[8], d1 = m.v[12];
    adjoint(m);
    float det = a1*v[0] + b1*v[1] + c1*v[2] + d1*v[3]; // float det = m.determinant();
    if(fabs(det) < mindet) return false;
    float invdet = 1/det;
    loopi(16) v[i] *= invdet;
    return true;
}

// multithreading and ipc tools wrapper for the server
// all embedded servers and all standalone servers except on linux use SDL
// the standalone linux version uses native linux libraries - and also makes use of shared memory

#ifdef AC_USE_SDL_THREADS
    #include "SDL_timer.h"
    #include "SDL_thread.h"      // also fetches SDL_mutex.h
#else
    #include <pthread.h>
    #include <semaphore.h>
    #ifndef PS3
        // only the linux build ever used sysv shared memory and nothing in this file
        // calls shm*(); PSL1GHT has no <sys/shm.h> at all, so the ps3 build skips it
        // (see docs/server-port.md).
        #include <sys/shm.h>
    #endif
#endif

static int sl_sem_errorcountdummy = 0;

// Bring-up diagnostics for the PS3 server (docs/server-port.md §8).  On RPCS3
// the guest prints its banner and then stops somewhere in the thread/semaphore
// wrappers below, so the only way to see *where* is to say so from inside them.
// The lines are built by hand and written with a raw write() on fd 1 - no
// printf, no snprintf: a diagnostic must neither take a newlib stdio lock (it
// would hang with the thing it is meant to report) nor be lost to one.
// Compiled out unless the PS3 build asks for it (-DACPS3_THREAD_DEBUG).
#ifdef ACPS3_THREAD_DEBUG
    #include <unistd.h>

    void acps3_debugput(const char *what)
    {
        char buf[192];
        int n = 0;
        while(*what && n < (int)sizeof(buf) - 2) buf[n++] = *what++;
        buf[n++] = '\n';
        if(write(1, buf, (size_t)n) < 0) {} // TTY only: a lost line must not matter
    }

    void acps3_debugputval(const char *what, long val)
    {
        char buf[192], digits[24];
        unsigned long u = (unsigned long)val;
        int n = 0, d = 0;

        while(*what && n < (int)sizeof(buf) - 28) buf[n++] = *what++;
        buf[n++] = ' ';
        if(val < 0) { buf[n++] = '-'; u = 0 - u; }
        do { digits[d++] = (char)('0' + (int)(u % 10)); u /= 10; } while(u);
        while(d) buf[n++] = digits[--d];
        buf[n++] = '\n';
        if(write(1, buf, (size_t)n) < 0) {}
    }
#endif

#ifdef AC_USE_SDL_THREADS
sl_semaphore::sl_semaphore(int init, int *ecnt)
{
    data = (void *)SDL_CreateSemaphore(init);
    errorcount = ecnt ? ecnt : &sl_sem_errorcountdummy;
    if(data == NULL) (*errorcount)++;
}

sl_semaphore::~sl_semaphore()
{
    if(data) SDL_DestroySemaphore((SDL_sem *) data);
}

void sl_semaphore::wait()
{
    if(SDL_SemWait((SDL_sem *) data) != 0) (*errorcount)++;
}

int sl_semaphore::trywait()
{
    return SDL_SemTryWait((SDL_sem *) data);
}

int sl_semaphore::timedwait(int howlongmillis)
{
    return SDL_SemWaitTimeout((SDL_sem *) data, howlongmillis);
}

int sl_semaphore::getvalue()
{
    return SDL_SemValue((SDL_sem *) data);
}

void sl_semaphore::post()
{
    if(SDL_SemPost((SDL_sem *) data) != 0) (*errorcount)++;
}
#else
sl_semaphore::sl_semaphore(int init, int *ecnt)
{
    errorcount = ecnt ? ecnt : &sl_sem_errorcountdummy;
#ifdef ACPS3_THREAD_DEBUG
    acps3_debugputval("ACPS3-THR: sem_init value", init);
#endif
    data = (void *) new sem_t;
    int rc = data == NULL ? -1 : sem_init((sem_t *) data, 0, init);
#ifdef ACPS3_THREAD_DEBUG
    acps3_debugputval("ACPS3-THR: sem_init rc", rc);
#endif
    if(data == NULL || rc != 0) (*errorcount)++;
}

sl_semaphore::~sl_semaphore()
{
    if(data)
    {
        if(sem_destroy((sem_t *) data) != 0) (*errorcount)++;
        delete (sem_t *)data;
    }
}

void sl_semaphore::wait()
{
#ifdef PS3
    // PSL1GHT's pthread-emb-ps3 (libpthread.a) has no blocking LV2 wait behind
    // sem_wait(): it locks the semaphore's mutex, decrements, and if the value
    // went negative calls pte_cancellable_wait(), which polls
    // sys_semaphore_trywait() + sys_semaphore_get_value() + sys_ppu_thread_yield()
    // as fast as the CPU allows (disassembly of sem_wait.o/psl1ght_osal.o, and
    // ~4 000 000 syscalls/s measured under RPCS3 - docs/server-port.md §8).
    // Three guest threads doing that is what starved the server's startup here;
    // polling with a 1 ms sleep keeps the same semantics (AC's semaphores are
    // only ever used for wakeups and thread hand-offs, never for sub-millisecond
    // latency) and leaves the PPU to the thread that has work to do.
    while(sem_trywait((sem_t *) data) != 0) sl_sleep(1);
#else
    if(sem_wait((sem_t *) data) != 0) (*errorcount)++;
#endif
}

int sl_semaphore::trywait()
{
    return sem_trywait((sem_t *) data);
}

int sl_semaphore::timedwait(int howlongmillis)
{
    struct timespec t;
    if(clock_gettime(CLOCK_REALTIME, &t))
    {
        (*errorcount)++;
        return sem_trywait((sem_t *) data);
    }
    howlongmillis += t.tv_nsec / 1000000;
    t.tv_nsec = (howlongmillis % 1000) * 1000000;
    t.tv_sec += howlongmillis / 1000;
    return sem_timedwait((sem_t *) data, &t);
}

int sl_semaphore::getvalue()
{
    int ret;
    if(sem_getvalue((sem_t *) data, &ret) != 0) (*errorcount)++;
    return ret;
}

void sl_semaphore::post()
{
    if(sem_post((sem_t *) data) != 0) (*errorcount)++;
}
#endif

// (wrapping threads is slightly ugly, since SDL threads use a different return value (int) than pthreads (void *) - and that can't be solved with a typecast)
#ifdef AC_USE_SDL_THREADS
struct sl_threadinfo { int (*fn)(void *); void *data; SDL_Thread *handle; volatile char done; };

static int sl_thread_indir(void *info)
{
    int res = (*((sl_threadinfo*)info)->fn)(((sl_threadinfo*)info)->data);
    ((sl_threadinfo*)info)->done = 1;
    return res;
}

void *sl_createthread(int (*fn)(void *), void *data, const char *name)
{
    sl_threadinfo *ti = new sl_threadinfo;
    ti->data = data;
    ti->fn = fn;
    ti->done = 0;
    ti->handle = SDL_CreateThread(sl_thread_indir, name, ti);
    return (void *) ti;
}

int sl_waitthread(void *ti)
{
    int res;
    SDL_WaitThread(((sl_threadinfo *)ti)->handle, &res);
    delete (sl_threadinfo *) ti;
    return res;
}

static vector<sl_threadinfo *> oldthreads;
static sl_semaphore sem_oldthreads(1, NULL);

void sl_detachthread(void *ti) // SDL can't actually detach threads, so this is manual cleanup
{
    if(ti && sl_pollthread(ti))
    {
        SDL_WaitThread(((sl_threadinfo *)ti)->handle, NULL);
        delete (sl_threadinfo *) ti;
        ti = NULL;
    }
    if(ti || sem_oldthreads.getvalue() > 0)
    {
        sem_oldthreads.wait();
        if(ti) oldthreads.add((sl_threadinfo *)ti);
        loopvrev(oldthreads)
        {
            if(oldthreads[i]->done)
            {
                SDL_WaitThread(oldthreads[i]->handle, NULL);
                delete oldthreads.remove(i);
            }
        }
        sem_oldthreads.post();
    }
}

static SDL_threadID mainthreadid = SDL_ThreadID();
bool ismainthread() { return mainthreadid == SDL_ThreadID(); }

#else
struct sl_threadinfo { int (*fn)(void *); void *data; pthread_t handle; int res; volatile char done; };

static void *sl_thread_indir(void *info)
{
    sl_threadinfo *ti = (sl_threadinfo*) info;
#ifdef ACPS3_THREAD_DEBUG
    acps3_debugputval("ACPS3-THR: thread body entered, fn", (long)(size_t)ti->fn);
#endif
    ti->res = (ti->fn)(ti->data);
    ti->done = 1;
    return &ti->res;
}

void *sl_createthread(int (*fn)(void *), void *data, const char *name)
{
    sl_threadinfo *ti = new sl_threadinfo;
    ti->data = data;
    ti->fn = fn;
    ti->done = 0;
#ifdef ACPS3_THREAD_DEBUG
    acps3_debugputval("ACPS3-THR: sl_createthread, calling pthread_create for", (long)(size_t)fn);
#endif
    int rc = pthread_create(&(ti->handle), NULL, sl_thread_indir, ti);
#ifdef ACPS3_THREAD_DEBUG
    acps3_debugputval("ACPS3-THR: sl_createthread, pthread_create returned", rc);
#endif
    if(name) pthread_setname_np(ti->handle, name);
    return (void *) ti;
}

int sl_waitthread(void *ti)
{
    void *res;
    pthread_join(((sl_threadinfo *)ti)->handle, &res);
    int ires = *((int *)res);
    delete (sl_threadinfo *) ti;
    return ires;
}

static vector<sl_threadinfo *> oldthreads;
static sl_semaphore sem_oldthreads(1, NULL);

void sl_detachthread(void *ti)
{
    if(ti) pthread_detach(((sl_threadinfo *)ti)->handle);
    if(ti || sem_oldthreads.getvalue() > 0)
    {
        sem_oldthreads.wait();
        if(ti) oldthreads.add((sl_threadinfo *)ti);
        loopvrev(oldthreads) if(oldthreads[i]->done) delete oldthreads.remove(i);
        sem_oldthreads.post();
    }
}

static pthread_t mainthreadid = pthread_self();
bool ismainthread() { return pthread_equal(mainthreadid, pthread_self()) != 0; }

#endif

bool sl_pollthread(void *ti)
{
    return ((sl_threadinfo*)ti)->done != 0;
}

// platform dependent stuff not covered by enet (use POSIX or, if possible, SDL)
#ifdef AC_USE_SDL_THREADS
void sl_sleep(int duration)
{
    SDL_Delay(duration);
}
#else
void sl_sleep(int duration)
{
    struct timespec t = { duration / 1000, (duration % 1000) * 1000000 };
    nanosleep(&t, NULL);
}
#endif

void parseupdatelist(hashtable<const char *, int> &ht, char *buf, const char *prefix, const char *suffix)
{
    for(char *d = buf; *d; d++) if(!isalnum(*d) && !strchr("._-() /\n", *d)) *d = ' '; // allowed chars in media path strings (except ' ')
    char *p, *l = buf, *m;
    int rev, *revp, plen = prefix ? (int)strlen(prefix) : 0, slen = suffix ? (int)strlen(suffix) : 0;
    do
    {
        if((p = strchr(l, '\n'))) *p = '\0'; // break into single lines
        l += strspn(l, " "); // skip leading spaces
        if((m = strchr(l, ' ')) && (rev = atoi(m + 1))) // string has a space and a number != 0 after it
        {
            *m = '\0';
            if((!plen || !strncmp(l, prefix, plen)) && // prefix is either not required or present
               (!slen || (m - l > slen && !strcmp(m - slen, suffix)))) // suffix is either not required or present
            {
                l += plen; // skip prefix
                m[-slen] = '\0'; // cut suffix
                revp = ht.access(l);
                if(revp) *revp = rev;
                else ht.access(newstring(l), rev);
            }
        }
        l = p + 1;
    }
    while(p);
}

#ifdef PS3
// fd_set helpers for the tagged LV2 socket handles (see src/tools.h) - a 32-bit
// word bitmap, indexed by the handle with PSL1GHT's SOCKET_FD_MASK stripped, so
// that AC's/ENet's FD_SET/FD_ISSET agree with lv2's sys_net_select.  Bounds are
// checked: a bad handle must not take the process down.
enum { ACPS3_FDSET_FDS = 1024 };

void acps3_fdset_set(int fd, void *set)
{
    int f = fd & ~SOCKET_FD_MASK;
    if(f < 0 || f >= ACPS3_FDSET_FDS) return;
    ((unsigned int *)set)[f / 32] |= 1U << (f % 32);
}

void acps3_fdset_clear(int fd, void *set)
{
    int f = fd & ~SOCKET_FD_MASK;
    if(f < 0 || f >= ACPS3_FDSET_FDS) return;
    ((unsigned int *)set)[f / 32] &= ~(1U << (f % 32));
}

int acps3_fdset_isset(int fd, void *set)
{
    int f = fd & ~SOCKET_FD_MASK;
    if(f < 0 || f >= ACPS3_FDSET_FDS) return 0;
    return (((unsigned int *)set)[f / 32] >> (f % 32)) & 1U;
}

// socket() for ENet (build/Makefile.ps3 -Dsocket=acps3_enet_socket).  ENet keeps
// its own fd_set with newlib's FD_SET()/FD_ISSET() and those macros cannot be
// redirected (-D loses to the #define in <sys/select.h>), so the handle has to
// be untagged instead: with a plain 26, `socket >> 6` is word 0 and bit 26, which
// is exactly what lv2's sys_net_select reads.  psl1ght's own bind/sendto/recvfrom
// take either form.
int acps3_enet_socket(int domain, int type, int protocol)
{
    int fd = socket(domain, type, protocol);
    if(fd < 0) return fd;
    return fd & ~SOCKET_FD_MASK;
}

// select() for ENet (build/Makefile.ps3 -Dselect=acps3_enet_select).  ENet calls
// `select (socket + 1, ...)` with the tagged handle, so nfds arrives as
// 0x4000001b; lv2 only walks fds 0..nfds-1, so the tag has to come off or the
// call is nonsense.  The sets themselves are already 32-bit-word bitmaps (AC's
// shim / ENet's FD_SET redirect), which is the layout sys_net_select reads.
int acps3_enet_select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout)
{
#ifdef ACPS3_THREAD_DEBUG
    static int dbg = 0;
    if(dbg < 2)
    {
        dbg++;
        acps3_debugputval("ACPS3-SEL: enter nfds", nfds);
        acps3_debugputval("ACPS3-SEL: readset word0", readfds ? (long)((unsigned int *)readfds)[0] : 0L);
        acps3_debugputval("ACPS3-SEL: timeout ms", timeout ? (long)(timeout->tv_sec * 1000 + timeout->tv_usec / 1000) : -1L);
    }
#endif
    nfds &= ~SOCKET_FD_MASK;
    if(nfds < 0) nfds = 0;
    if(nfds > ACPS3_FDSET_FDS) nfds = ACPS3_FDSET_FDS;
    // lv2's sys_fd_set covers ACPS3_FDSET_FDS bits (128 bytes) and
    // sys_net_select writes the whole thing back, while newlib's fd_set in
    // enet_socket_wait() is only 64 bytes: the write-back ran over the saved
    // r29/r31 of that frame and enet_host_service then stored through
    // host == 0 - `VM: Access violation writing location 0x40`.  Bounce through
    // full-size buffers so nothing outside the caller's set is ever touched.
    enum { ACPS3_FDSET_WORDS = ACPS3_FDSET_FDS / 32 };
    unsigned int rbuf[ACPS3_FDSET_WORDS], wbuf[ACPS3_FDSET_WORDS], ebuf[ACPS3_FDSET_WORDS];
    int i;
    for(i = 0; i < ACPS3_FDSET_WORDS; i++) rbuf[i] = wbuf[i] = ebuf[i] = 0;
    for(i = 0; i < 16; i++)   // 64 bytes = newlib fd_set / sizeof(unsigned int)
    {
        if(readfds) rbuf[i] = ((unsigned int *)readfds)[i];
        if(writefds) wbuf[i] = ((unsigned int *)writefds)[i];
        if(exceptfds) ebuf[i] = ((unsigned int *)exceptfds)[i];
    }
    int rc = select(nfds, readfds ? (fd_set *)rbuf : NULL, writefds ? (fd_set *)wbuf : NULL,
                    exceptfds ? (fd_set *)ebuf : NULL, timeout);
    if(rc > 0)
    {
        for(i = 0; i < 16; i++)
        {
            if(readfds) ((unsigned int *)readfds)[i] = rbuf[i];
            if(writefds) ((unsigned int *)writefds)[i] = wbuf[i];
            if(exceptfds) ((unsigned int *)exceptfds)[i] = ebuf[i];
        }
    }
#ifdef ACPS3_THREAD_DEBUG
    if(dbg > 0 && dbg < 3)
    {
        acps3_debugputval("ACPS3-SEL: select rc", rc);
        acps3_debugputval("ACPS3-SEL: readset word0 after", readfds ? (long)((unsigned int *)readfds)[0] : 0L);
    }
#endif
    return rc;
}
#endif

#ifdef PS3
// ---------------------------------------------------------------------------
// gettimeofday() for ENet's clock (docs/server-port.md §9)
// ---------------------------------------------------------------------------
// ENet 1.3.6 measures every timeout with gettimeofday() (enet/unix.c:getTime),
// and on PSL1GHT that resolves to newlib's generic syscall stub
// (newlib/libc/syscalls/sysgettod.c -> _gettimeofday_r, which only sets ENOSYS).
// The `struct timeval` enet_host_service() passes is therefore left untouched
// and the loop runs on stack garbage - on RPCS3 the first serverms() died with
// `VM: Access violation reading location 0xd4100130` inside enet_time_get().
// The platform layer already owns the one time source (acps3_microseconds(),
// one mftb), so this is just the POSIX shape of it.
#include <sys/systime.h>

extern "C" int gettimeofday(struct timeval *tv, void *tz)
{
    u64 sec = 0, nsec = 0;
    if(tz) {} // struct timezone is obsolete and AC/ENet always pass NULL
    // sysGetCurrentTime() is the syscall src/ps3platform.cpp's clock_gettime()
    // already uses successfully.  acps3_microseconds() would be the obvious
    // source of time here, but its sysGetTimebaseFrequency() is a PSL1GHT
    // LV2_INLINE in sys/systime.h that clobbers r1 on this toolchain: the
    // caller then continues with r1 | 0x40000000 and the next stack store
    // faults (`VM: Access violation ... 0xd4100130`, exactly r1+176 with
    // r1 = 0xd4100080 - see docs/server-port.md �9).
#ifdef ACPS3_THREAD_DEBUG
    static int dbgtod = 0;
    if(dbgtod < 2) acps3_debugput("ACPS3-TOD: calling sysGetCurrentTime");
#endif
    int gt = sysGetCurrentTime(&sec, &nsec);
#ifdef ACPS3_THREAD_DEBUG
    if(dbgtod < 2)
    {
        dbgtod++;
        acps3_debugputval("ACPS3-TOD: rc", gt);
        acps3_debugputval("ACPS3-TOD: sec", (long)sec);
    }
#endif
    if(gt != 0) return -1;
    if(tv)
    {
        tv->tv_sec = (long)sec;
        tv->tv_usec = (long)(nsec / 1000ULL);
    }
    return 0;
}
#endif

#ifdef PS3
// ---------------------------------------------------------------------------
// sendmsg()/recvmsg()/close() for LV2 sockets (docs/server-port.md §9)
// ---------------------------------------------------------------------------
// PSL1GHT hands out socket handles tagged with SOCKET_FD_MASK (0x4000001a, not
// 26) and its lv2-level struct net_msghdr carries 32-bit *addresses*
// (net/net.h), while newlib's struct msghdr carries 64-bit pointers.  Handing
// either of them to netSendMsg()/netRecvMsg() unchanged is what killed the
// first serverms() on RPCS3: RPCS3 logged
//   sys_net_bnet_recvmsg(s=1073741850, ...)          <- 0x4000001a, the tagged fd
// and then faulted reading a garbage iovec (VM AV at 0xd4100130).  These three
// bridges are the whole fix: strip the tag, widen nothing (the guest's own
// iovec array is a guest address below 4 GB, so it fits the u32 fields), set
// sin_len on outgoing addresses and translate lv2's net_errno.
//
// NOTE: scripts/enet-ps3-compat/enet_host_backend.c has the same three calls
// without the masking/widening; build/Makefile.ps3 points the ENet redirects at
// these instead (its owner should get the same fix - see §9 of the doc).
#include <net/net.h>

static void acps3_errno_from_net_errno()
{
    switch(net_errno)
    {
        case NET_EAGAIN:      errno = EWOULDBLOCK; break; // == EAGAIN
        case NET_EINPROGRESS: errno = EINPROGRESS; break;
        case NET_EINTR:       errno = EINTR; break;
        case NET_EBADF:       errno = EBADF; break;
        case NET_ENOMEM:      errno = ENOMEM; break;
        case NET_EMSGSIZE:    errno = EMSGSIZE; break;
        default:              errno = EIO; break;
    }
}

// lv2 fails a destination whose sockaddr_in.sin_len is 0 (docs/server-port.md §4)
static void acps3_fix_sin_len(const struct sockaddr *sa, socklen_t len)
{
    if(sa && len >= (socklen_t)sizeof(struct sockaddr_in) && sa->sa_family == AF_INET)
        ((struct sockaddr_in *)(void *)sa)->sin_len = (u8)sizeof(struct sockaddr_in);
}

static void acps3_net_msghdr(struct net_msghdr &out, const struct msghdr *msg)
{
    memset(&out, 0, sizeof(out));
    out.msg_name       = (u32)(size_t)msg->msg_name;
    out.msg_namlen     = (socklen_t)msg->msg_namelen;
    out.msg_iov        = (u32)(size_t)msg->msg_iov;
    out.msg_iovlen     = (s32)msg->msg_iovlen;
    out.msg_control    = (u32)(size_t)msg->msg_control;
    out.msg_controllen = (socklen_t)msg->msg_controllen;
    out.msg_flags      = (s32)msg->msg_flags;
}

extern "C" ssize_t acps3_sendmsg(int fd, const struct msghdr *msg, int flags)
{
    struct net_msghdr nm;
    struct sockaddr *to = NULL;
    socklen_t tolen = 0;
    ssize_t result;

    if(msg == NULL) { errno = EINVAL; return -1; }
    if(msg->msg_name && msg->msg_namelen)
    {
        acps3_fix_sin_len((const struct sockaddr *)msg->msg_name, (socklen_t)msg->msg_namelen);
        to = (struct sockaddr *)msg->msg_name;
        tolen = (socklen_t)msg->msg_namelen;
    }
    // r112: ENet hands a datagram over as several iovecs (header + commands);
    // gather them and send one buffer through sendto(), the call that works on
    // real lv2 (netSendMsg() with several iovecs only ever ran on RPCS3).
    const void *data;
    size_t len;
    static unsigned char gather[4096];
    (void)nm;
    if(msg->msg_iovlen == 1) { data = msg->msg_iov[0].iov_base; len = msg->msg_iov[0].iov_len; }
    else
    {
        len = 0;
        for(int i = 0; i < (int)msg->msg_iovlen; i++)
        {
            size_t n = msg->msg_iov[i].iov_len;
            if(len + n > sizeof(gather)) { errno = EMSGSIZE; return -1; }
            memcpy(gather + len, msg->msg_iov[i].iov_base, n);
            len += n;
        }
        data = gather;
    }
    result = sendto(fd, data, len, flags, to, tolen);
    int e1 = result < 0 ? net_errno : 0;
    if(result < 0 && to)
    {   // a connect()ed lv2 socket may refuse an explicit destination (BSD EISCONN)
        result = sendto(fd, data, len, flags, NULL, 0);
    }
    static int sendlog = 0;
    if((result < 0 || sendlog < 4) && sendlog < 24)
    {
        sendlog++;
        const struct sockaddr_in *sin = (const struct sockaddr_in *)to;
        acps3_bootlogf("ACPS3-NET sendto fd=%d len=%d to=%08x:%d first_errno=%d retry=%d errno=%d\n", fd, (int)len,
                       sin ? (unsigned)sin->sin_addr.s_addr : 0u, sin ? (int)ntohs(sin->sin_port) : 0, e1, (int)result, result < 0 ? net_errno : 0);
    }
    if(result < 0) acps3_errno_from_net_errno();
    return result;
}

extern "C" ssize_t acps3_recvmsg(int fd, struct msghdr *msg, int flags)
{
    struct net_msghdr nm;
    ssize_t result;

    if(msg == NULL) { errno = EINVAL; return -1; }
    if(msg->msg_iovlen == 1)
    {   // see acps3_sendmsg(): one iovec per packet, so recvfrom() is enough and
        // avoids lv2's net_msghdr/iovec ABI (which has 32-bit *addresses*)
        socklen_t fromlen = (socklen_t)msg->msg_namelen;
        result = recvfrom(fd, msg->msg_iov[0].iov_base, msg->msg_iov[0].iov_len, flags,
                          (struct sockaddr *)msg->msg_name, msg->msg_name ? &fromlen : NULL);
        if(result < 0)
        {
            static int recvlog = 0;
            if(net_errno != NET_EAGAIN && recvlog < 20) { recvlog++; acps3_bootlogf("ACPS3-NET recvfrom fd=%d errno=%d\n", fd, net_errno); }
            acps3_errno_from_net_errno(); return result;
        }
        if(msg->msg_name) msg->msg_namelen = fromlen;
        msg->msg_flags = 0;
        return result;
    }
    memset(&nm, 0, sizeof(nm));
    acps3_net_msghdr(nm, msg);
    result = netRecvMsg(fd & ~SOCKET_FD_MASK, &nm, flags);
    if(result < 0) { acps3_errno_from_net_errno(); return result; }
    msg->msg_namelen    = (socklen_t)nm.msg_namlen;
    msg->msg_controllen = (socklen_t)nm.msg_controllen;
    msg->msg_flags      = (int)nm.msg_flags;
    return (ssize_t)result;
}

extern "C" int acps3_socketclose(int fd)
{
    int result;
    if(fd < 0) return 0;
    result = netClose(fd & ~SOCKET_FD_MASK);
    if(result < 0) acps3_errno_from_net_errno();
    return result;
}
#endif
