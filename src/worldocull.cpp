// worldocull.cpp: occlusion map and occlusion test

#include "cube.h"
#include "ps3prof.h"

#define NUMRAYBITS 9
#define NUMRAYS (1 << NUMRAYBITS)
#define NUMRAYS4 (NUMRAYS * 4)

float rdist[NUMRAYS];

bool ocull = true;
float odist = 256;

void toggleocull() { ocull = !ocull; }

COMMAND(toggleocull, "");

// constructs occlusion map: cast rays in all directions on the 2d plane and record distance.
// done exactly once per frame.

#ifdef PS3
static void rt_drop();
#endif
#ifdef PS3
static bool wk_posted = false;   /* r95: this frame's job carries a walk for the current rdist */
static void wk_report();
#endif
void disableraytable()
{
#ifdef PS3
    /* r89: the minimap render (drawminimap) disables culling, then render_world's
       isoccluded() collected the frame's pending SPU job into rdist, so the top-down
       map was culled to what the player could see: "only a small region" on the radar. */
    rt_drop();
    wk_posted = false;
#endif
    odist = 1e16f;
    loopi(NUMRAYS) rdist[i] = 1e16f;
}

static void computeraytable_ppu(float vx, float vy, float fov, float cyaw, float cpitch)
{
    static int ndist[NUMRAYS];
    if(!ocull) { disableraytable(); return; }
    odist = fog * 1.5f;

    float apitch = (float)fabs(cpitch);
    float af = fov/2+max(apitch/1.5f,4.2f);
    float byaw = (cyaw-90+af)/360*PI2;
    float syaw = (cyaw-90-af)/360*PI2;
    const bool vinside = !OUTBORD(vx, vy) && !SOLID(S(int(vx), int(vy)));

    loopj(NUMRAYS4)
    {
        int i = ((j << 2) & (NUMRAYS4 - 1)) | (j >> NUMRAYBITS), k = i / 4;  // interleaved ray calculation
        bool firstquarter = j < NUMRAYS;
        float angle = i*PI2/NUMRAYS4;
        if((apitch>45 // must be bigger if fov>120
        || (angle<byaw && angle>syaw)
        || (angle<byaw-PI2 && angle>syaw-PI2)
        || (angle<byaw+PI2 && angle>syaw+PI2)) && vinside)        // try to avoid tracing ray if outside of frustrum
        {
            float ray = i*8/(float)NUMRAYS4;
            float dx, dy;
            if(ray>1 && ray<3) { dx = -(ray-2); dy = 1; }
            else if(ray>=3 && ray<5) { dx = -1; dy = -(ray-4); }
            else if(ray>=5 && ray<7) { dx = ray-6; dy = -1; }
            else { dx = 1; dy = ray>4 ? ray-8 : ray; }
            float sx = vx;
            float sy = vy;
            if(!firstquarter)
            {
                int m = min(ndist[k], ndist[(k + 1) & (NUMRAYS - 1)]);
                if(m-- > 3)
                {
                    if(m > 100) m = 100;
                    sx += dx * m; // skip to the nearest already found wall, so the last three quarters only clean out the edges
                    sy += dy * m;
                }
            }
            for(;;)
            {
                sx += dx;
                sy += dy;
                if(SOLID(S(int(sx), int(sy))))    // 90% of time spend in this function is on this line
                {
                    float dist = (float)(fabs(sx-vx)+fabs(sy-vy));
                    if(firstquarter || dist > rdist[k]) rdist[k] = dist;
                    if(firstquarter) ndist[k] = max(iabs(sx-vx), iabs(sy-vy));
                    break;
                }
            }
        }
        else
        {
            rdist[k] = 2;
            ndist[k] = 0;
        }
    }
}

#ifdef PS3
/* R86: the table is computed on an SPU (src/ps3ray.c, src/spu/spu_raytable.c) with an
 * integer kernel that reproduces this float loop bit for bit (src/raytable_kernel.h,
 * tools/tests/raytable_test.sh).  The job is posted here and collected before the
 * frame's first occlusion test; the PPU loop above stays as the fallback and as the
 * periodic check.  `spuray=0` in acps3-dbg.cfg = the PPU loop only. */
extern "C" {
#include "ps3ray.h"
}
#include "raytable_kernel.h"
#include "ps3ray_shared.h"
extern int acps3_dbg_spuray;
static bool rt_started = false, rt_pending = false, rt_bitmap_ok = false;
static sqr *rt_world = NULL;
static int rt_sf = -1;
static float rt_vx, rt_vy, rt_fov, rt_yaw, rt_pitch;  /* the posted job's inputs: the camera can move before it is collected */
static unsigned rt_n = 0, rt_waits = 0, rt_wait_sum = 0, rt_wait_max = 0, rt_fallbacks = 0, rt_checks = 0, rt_checkbad = 0, rt_total = 0;

static void rt_bits(int x0, int y0, int xs, int ys)
{
    uint8_t *bm = ps3ray_bitmap();
    if(x0 < 0) { xs += x0; x0 = 0; }
    if(y0 < 0) { ys += y0; y0 = 0; }
    if(x0 + xs > ssize) xs = ssize - x0;
    if(y0 + ys > ssize) ys = ssize - y0;
    for(int y = y0; y < y0 + ys; y++) for(int x = x0; x < x0 + xs; x++)
    {
        uint8_t *p = &bm[((unsigned)y << sfactor | (unsigned)x) >> 3], bit = (uint8_t)(1u << (x & 7));
        uint8_t v = SOLID(S(x, y)) ? (uint8_t)(*p | bit) : (uint8_t)(*p & ~bit);
        if(v != *p) *p = v;
    }
}

/* remip() level 0 calls this for every changed block (edits, map load, dynamic lights) */
void ps3ray_world_block(int x, int y, int xs, int ys)
{
    if(!rt_bitmap_ok || world != rt_world || sfactor != rt_sf || !ps3ray_up()) return;
    rt_bits(x, y, xs, ys);
}

static void rt_collect()
{
    PROF(PF_RAYTABLE);
    uint32_t got[NUMRAYS];
    unsigned w = 0;
    rt_pending = false;
    if(!ps3ray_collect(4000, got, &w))
    {
        rt_fallbacks++;
        wk_posted = false;
        computeraytable_ppu(rt_vx, rt_vy, rt_fov, rt_yaw, rt_pitch);
        return;
    }
    memcpy(rdist, got, sizeof(rdist));
    rt_n++; rt_total++;
    if(w > 2) rt_waits++;
    rt_wait_sum += w;
    if(w > rt_wait_max) rt_wait_max = w;
    if(rt_total == 120 || rt_total % 3600 == 0)
    {
        /* periodic check against the real PPU loop on the real map: catches the kernel
           and a stale bitmap alike */
        computeraytable_ppu(rt_vx, rt_vy, rt_fov, rt_yaw, rt_pitch);
        int diffs = 0, first = -1;
        loopi(NUMRAYS) { uint32_t b; memcpy(&b, &rdist[i], 4); if(b != got[i]) { if(first < 0) first = i; diffs++; } }
        rt_checks++;
        if(diffs) { rt_checkbad++; wk_posted = false; acps3_bootlogf("ACPS3-SPURAY check FAILED diffs=%d first slot %d ppu %.4f spu %.4f\n", diffs, first, rdist[first], *(float *)&got[first]); ps3ray_fail("check-mismatch"); }
        else acps3_bootlogf("ACPS3-SPURAY check ok (frame %u)\n", rt_total);
    }
    if(rt_n >= 600)
    {
        unsigned jobs, tl, tm, ts;
        ps3ray_stats(&jobs, &tl, &tm, &ts);
        static unsigned last_ts = 0, last_jobs = 0;
        unsigned dj = jobs - last_jobs;
        acps3_bootlogf("ACPS3-SPURAY n=%u spu mean %.3fms max %.3fms | ppu wait mean %.3fms max %.3fms waited %u | fallbacks %u checks %u bad %u\n",
                       rt_n, dj ? (double)(ts - last_ts) / dj / 79800.0 : 0.0, tm / 79800.0,
                       rt_wait_sum / 1000.0 / rt_n, rt_wait_max / 1000.0, rt_waits, rt_fallbacks, rt_checks, rt_checkbad);
        last_ts = ts; last_jobs = jobs;
        rt_n = rt_waits = rt_wait_sum = rt_wait_max = 0;
        wk_report();
    }
}

static void rt_drop()
{
    if(rt_pending) rt_collect();   /* leaves the SPU idle; the caller overwrites rdist */
}

/* ---- r95: the world walk's occlusion on the SPU (src/walk_kernel.h) ----
 * The job also runs render_seg_new's visiting order with the frame's ray table and streams
 * one record per block (header + occlusion bits).  render_seg_new takes a block's bits
 * from the stream when the header matches the block it is about to test, and otherwise
 * tests the cubes itself as before, so a stream that is late, short or (dynamic lights
 * change the defer flags after the post) differently shaped only costs PPU time.
 * Header-matched bits are exactly isoccluded()'s: they depend only on the block, the
 * viewer, odist and rdist, all of which ps3walk_begin() checks.  `spuwalk=0` = off. */
extern int acps3_dbg_spuwalk;
extern void ps3walk_predict_lod(int yaw, int pitch, float fov, float changelod, int out[4]);
float acps3_next_changelod = 1.0f;   /* main.cpp sets it before computeraytable() */
static uint32_t wk_vxb, wk_vyb, wk_odb;
static int wk_lod[4], wk_sf = -1;
static sqr *wk_mapw = NULL;
static bool wk_defer_ok = false, wk_active = false;
static uint32_t wk_cursor = 0, wk_bytes = 0;
static int wk_done = 0, wk_over = 0, wk_check = 0;
static unsigned long long wk_wait_frame = 0;
/* stats, per ACPS3-SPURAY window */
static unsigned wk_frames, wk_blocks, wk_taken, wk_cubes, wk_cubes_taken, wk_waits, wk_wait_us, wk_rej_lod, wk_rej_cam, wk_rej_other, wk_checks, wk_checkbad;

static inline void wk_setbit(uint8_t *m, uint32_t i, int b)
{
    uint8_t k = (uint8_t)(0x80u >> (i & 7));
    if(b) m[i >> 3] |= k; else m[i >> 3] &= (uint8_t)~k;
}
static void wk_defer_region(int level, int x0, int y0, int xs, int ys)
{
    if(level < 1 || level > WK_MAX_MIP || !ps3ray_defer()) return;
    int c = ssize >> level;
    if(x0 < 0) { xs += x0; x0 = 0; }
    if(y0 < 0) { ys += y0; y0 = 0; }
    if(x0 + xs > c) xs = c - x0;
    if(y0 + ys > c) ys = c - y0;
    uint8_t *d = ps3ray_defer() + ps3ray_defer_off(sfactor, level);
    sqr *w = wmip[level];
    int mf = sfactor - level;
    for(int y = y0; y < y0 + ys; y++) for(int x = x0; x < x0 + xs; x++)
        wk_setbit(d, (uint32_t)(y * c + x), SWS(w, x, y, mf)->defer ? 1 : 0);
}
/* remip() calls this for every level >= 1 region it has just recomputed */
void ps3ray_defer_block(int level, int x, int y, int xs, int ys)
{
    if(!wk_defer_ok || world != wk_mapw || sfactor != wk_sf) return;
    wk_defer_region(level, x, y, xs, ys);
}
static bool wk_prepare(uint32_t vxb, uint32_t vyb, float fov)
{
    if(!acps3_dbg_spuwalk || !ps3ray_walk_up() || minimap) { ps3ray_set_walk(NULL); return false; }
    if(world != wk_mapw || sfactor != wk_sf || !wk_defer_ok)
    {
        memset(ps3ray_defer(), 0, PS3RAY_DEFER_MAX);
        wk_mapw = world; wk_sf = sfactor; wk_defer_ok = true;
        for(int m = 1; m <= WK_MAX_MIP; m++) wk_defer_region(m, 0, 0, ssize >> m, ssize >> m);
    }
    ps3ray_walkreq req;
    ps3walk_predict_lod((int)camera1->yaw, (int)camera1->pitch, fov, acps3_next_changelod, req.lod);
    memcpy(&req.odistbits, &odist, 4);
    ps3ray_set_walk(&req);
    wk_vxb = vxb; wk_vyb = vyb; wk_odb = req.odistbits;
    memcpy(wk_lod, req.lod, sizeof(wk_lod));
    return true;
}

static bool rt_try_post(float vx, float vy, float fov)
{
    if(!rt_started) { rt_started = true; ps3ray_start(); }
    if(!ps3ray_up()) return false;
    if(sfactor > RTK_MAXSFACTOR || vx < 1 || vy < 1 || vx >= ssize || vy >= ssize) return false;
    if(world != rt_world || sfactor != rt_sf || !rt_bitmap_ok)
    {
        memset(ps3ray_bitmap(), 0, RTK_BITMAP_BYTES);
        rt_world = world; rt_sf = sfactor; rt_bitmap_ok = true;
        rt_bits(0, 0, ssize, ssize);
    }
    /* which rays to trace: the PPU loop's own frustum test, evaluated identically */
    uint8_t trace[NUMRAYS4 / 8];
    memset(trace, 0, sizeof(trace));
    float apitch = (float)fabs(camera1->pitch);
    float af = fov/2+max(apitch/1.5f,4.2f);
    float byaw = (camera1->yaw-90+af)/360*PI2;
    float syaw = (camera1->yaw-90-af)/360*PI2;
    const bool vinside = !OUTBORD(vx, vy) && !SOLID(S(int(vx), int(vy)));
    if(vinside) loopi(NUMRAYS4)
    {
        float angle = i*PI2/NUMRAYS4;
        if(apitch>45 || (angle<byaw && angle>syaw) || (angle<byaw-PI2 && angle>syaw-PI2) || (angle<byaw+PI2 && angle>syaw+PI2))
            trace[i >> 3] |= (uint8_t)(1u << (i & 7));
    }
    uint32_t vxb, vyb;
    memcpy(&vxb, &vx, 4); memcpy(&vyb, &vy, 4);
    odist = fog * 1.5f;
    wk_posted = wk_prepare(vxb, vyb, fov);
    if(!ps3ray_post(sfactor, vxb, vyb, trace)) { wk_posted = false; return false; }
    rt_vx = vx; rt_vy = vy; rt_fov = fov; rt_yaw = camera1->yaw; rt_pitch = camera1->pitch;
    rt_pending = true;
    return true;
}

/* ---- r95: render_world() side ---- */
extern int lodtop, lodbot, lodleft, lodright;
void ps3walk_begin(float vx, float vy)
{
    wk_active = false;
    if(!wk_posted) return;
    if(rt_pending) rt_collect();             /* what the first isoccluded() would do */
    if(!wk_posted) return;                   /* the job failed: rdist is the PPU's */
    uint32_t a, b, c, d, o;
    memcpy(&a, &vx, 4); memcpy(&b, &vy, 4); memcpy(&c, &camera1->o.x, 4); memcpy(&d, &camera1->o.y, 4); memcpy(&o, &odist, 4);
    if(a != wk_vxb || b != wk_vyb || c != wk_vxb || d != wk_vyb) { wk_rej_cam++; return; }
    if(lodleft != wk_lod[0] || lodright != wk_lod[1] || lodtop != wk_lod[2] || lodbot != wk_lod[3]) { wk_rej_lod++; return; }
    if(o != wk_odb || minimap || world != wk_mapw || sfactor != wk_sf || !ps3ray_walk_up()) { wk_rej_other++; return; }
    wk_active = true;
    wk_cursor = 0; wk_bytes = 0; wk_done = 0; wk_over = 0;
    wk_wait_frame = 0;
    wk_frames++;
    wk_check = (rt_total == 150 || rt_total % 1800 == 0);
}
void ps3walk_end() { wk_active = false; }

static inline unsigned wk_u16(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
const unsigned char *ps3walk_take(int mip, int x, int y, int xs, int ys)
{
    wk_blocks++;
    unsigned cells = (unsigned)((xs - x) * (ys - y));
    wk_cubes += cells;
    if(!wk_active) return NULL;
    const unsigned want0 = (unsigned)(x | mip << 12);
    const uint8_t *s = ps3ray_walk_stream();
    unsigned long long t0 = 0;
    for(;;)
    {
        uint32_t bytes; int done, over;
        if(ps3ray_walk_poll(&bytes, &done, &over)) { wk_bytes = bytes; wk_done = done; wk_over = over; }
        uint32_t p = wk_cursor;
        int n = 0;
        while(p + 8 <= wk_bytes && n < 48)
        {
            const uint8_t *r = s + p;
            unsigned rx = wk_u16(r), ry = wk_u16(r + 2), rxs = wk_u16(r + 4), rys = wk_u16(r + 6);
            unsigned rc = (rxs - (rx & 0xfffu)) * (rys - ry);
            uint32_t len = 8 + ((((rc + 7) / 8) + 1) & ~1u);
            if(rxs <= (rx & 0xfffu) || rys <= ry || p + len > wk_bytes) break;
            if(rx == want0 && ry == (unsigned)y && rxs == (unsigned)xs && rys == (unsigned)ys)
            {
                wk_cursor = p + len;
                wk_taken++; wk_cubes_taken += cells;
                return r + 8;
            }
            p += len; n++;
        }
        /* not among the records so far: wait only at the stream's frontier, while the SPU is
           still walking, for about what the PPU would spend on the block, and at most 300 us
           a frame in all */
        if(wk_done || wk_over || p < wk_bytes || n >= 48) return NULL;
        unsigned long long now = acps3_microseconds();
        if(!t0) { t0 = now; wk_waits++; }
        unsigned long long waited = now - t0;
        if(waited > 10 + cells / 2 || wk_wait_frame + waited > 300) { wk_wait_frame += waited; wk_wait_us += (unsigned)waited; return NULL; }
    }
}

/* on check frames, the stream's bits against isoccluded() itself */
void ps3walk_check_block(const unsigned char *bits, int mip, int x, int y, int xs, int ys, float fsize)
{
    if(!wk_check) return;
    unsigned k = 0, bad = 0;
    for(int oy = y; oy < ys; oy++) for(int ox = x; ox < xs; ox++, k++)
    {
        int a = isoccluded(camera1->o.x, camera1->o.y, (float)(ox<<mip), (float)(oy<<mip), fsize) != 0;
        int b = (bits[k>>3] >> (7-(k&7))) & 1;
        if(a != b) bad++;
    }
    wk_checks++;
    if(bad)
    {
        wk_checkbad++;
        acps3_bootlogf("ACPS3-SPUWALK check FAILED block mip %d %d,%d-%d,%d: %u of %u cubes differ\n", mip, x, y, xs, ys, bad, k);
        ps3ray_walk_fail("check-mismatch");
        wk_active = false;
    }
}

static void wk_report()
{
    unsigned jobs, tsum, over, stoff;
    static unsigned last_jobs = 0, last_tsum = 0;
    ps3ray_walk_stats(&jobs, &tsum, &over, &stoff);
    unsigned dj = jobs - last_jobs;
    acps3_bootlogf("ACPS3-SPUWALK frames %u | blocks %u taken %u (%.0f%%) | cubes %u taken %u | spu mean %.3fms | waits %u %.3fms total | rejects cam %u lod %u other %u | checks %u bad %u | over %u st_off %u | %s\n",
                   wk_frames, wk_blocks, wk_taken, wk_blocks ? 100.0 * wk_taken / wk_blocks : 0.0, wk_cubes, wk_cubes_taken,
                   dj ? (double)(tsum - last_tsum) / dj / 79800.0 : 0.0, wk_waits, wk_wait_us / 1000.0,
                   wk_rej_cam, wk_rej_lod, wk_rej_other, wk_checks, wk_checkbad, over, stoff, ps3ray_walk_up() ? "on" : "off");
    last_jobs = jobs; last_tsum = tsum;
    wk_frames = wk_blocks = wk_taken = wk_cubes = wk_cubes_taken = wk_waits = wk_wait_us = wk_rej_lod = wk_rej_cam = wk_rej_other = wk_checks = wk_checkbad = 0;
}

void computeraytable(float vx, float vy, float fov)
{
    PROF(PF_RAYTABLE);
    if(rt_pending) rt_collect();   /* a frame that never drew: finish its job first */
    if(acps3_dbg_spuray && ocull && rt_try_post(vx, vy, fov)) return;
    computeraytable_ppu(vx, vy, fov, camera1->yaw, camera1->pitch);
}
#else
void computeraytable(float vx, float vy, float fov)
{
    PROF(PF_RAYTABLE);
    computeraytable_ppu(vx, vy, fov, camera1->yaw, camera1->pitch);
}
#endif

// test occlusion for a cube... one of the most computationally expensive functions in the engine
// as its done for every cube and entity, but its effect is more than worth it!

#ifdef __GNUC__
// GCC seems to have trouble inlining these
#define ca(xv, yv) ({ float x = (xv), y = (yv); x>y ? y/x : 2-x/y; })
#define ma(xv, yv) ({ float x = (xv), y = (yv); x==0 ? (y>0 ? 2 : -2) : y/x; })
#else
static inline float ca(float x, float y) { return x>y ? y/x : 2-x/y; }
static inline float ma(float x, float y) { return x==0 ? (y>0 ? 2 : -2) : y/x; }
#endif

int isoccluded(float vx, float vy, float cx, float cy, float csize)     // v = viewer, c = cube to test
{
#ifdef PS3
    if(rt_pending) rt_collect();
#endif
    // ABC
    // D E
    // FGH

    // - check middle cube? BG

    // find highest and lowest angle in the occlusion map that this cube spans, based on its most left and right
    // points on the border from the viewer pov... I see no easier way to do this than this silly code below

    float xdist = 0, ydist = 0, h = 0, l = 0;
    if(cx<=vx)              // ABDFG
    {
        if(cx+csize<vx)     // ADF
        {
            if((xdist = vx-(cx+csize)) > odist) return 2;
            if(cy<=vy)      // AD
            {
                if(cy+csize<vy) { if((ydist = vy-(cy+csize)) > odist) return 2; h = ca(-(cx-vx), ydist)+4; l = ca(xdist, -(cy-vy))+4; }        // A
                else            {                                               h = ma(xdist, -(cy+csize-vy))+4; l = ma(xdist, -(cy-vy))+4; }  // D
            }
            else                { if((ydist = cy-vy) > odist) return 2;         h = ca(cy+csize-vy, xdist)+2; l = ca(ydist, -(cx-vx))+2; }     // F
        }
        else                // BG
        {
            if(cy<=vy)
            {
                if(cy+csize<vy) { if((ydist = vy-(cy+csize)) > odist) return 2; h = ma(ydist, cx-vx)+6; l = ma(ydist, cx+csize-vx)+6; }        // B
                else return 0;
            }
            else                { if((ydist = cy-vy) > odist) return 2;         h = ma(ydist, -(cx+csize-vx))+2; l = ma(ydist, -(cx-vx))+2; }  // G
        }
    }
    else                    // CEH
    {
        if((xdist = cx-vx) > odist) return 2;
        if(cy<=vy)          // CE
        {
            if(cy+csize<vy) { if((ydist = vy-(cy+csize)) > odist) return 2;     h = ca(-(cy-vy), xdist)+6; l = ca(ydist, cx+csize-vx)+6; }     // C
            else            {                                                   h = ma(xdist, cy-vy); l = ma(xdist, cy+csize-vy); }            // E
        }
        else                { if((ydist = cy-vy) > odist) return 2;             h = ca(cx+csize-vx, ydist); l = ca(xdist, cy+csize-vy); }      // H
    }

    float dist = xdist+ydist-1; // 1 needed?
    int si = int(h*(NUMRAYS/8))+NUMRAYS;     // get indexes into occlusion map from angles
    int ei = int(l*(NUMRAYS/8))+NUMRAYS+1;
    if(ei<=si) ei += NUMRAYS;

    for(int i = si; i<=ei; i++)
    {
        if(dist<rdist[i&(NUMRAYS-1)]) return 0;     // if any value in this segment of the occlusion map is further away then cube is not occluded
    }

    return 1;                                       // cube is entirely occluded
}

