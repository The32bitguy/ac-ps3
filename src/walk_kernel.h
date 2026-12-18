/* walk_kernel.h -- r95: AC's per-cube occlusion test (worldocull.cpp isoccluded) and the
 * visiting order of the world walk (worldrender.cpp render_seg_new), in portable C that
 * gives the PPU's IEEE single-precision results bit for bit on an SPU.
 *
 * Why it is exact: every single-precision operation of isoccluded() (+, -, /) is done
 * in double and rounded to single right after (wk_r).  The SPU's double unit is IEEE
 * round-to-nearest-even; for +, -, * and / of two singles, rounding first to double
 * (53 bits) and then to single (24 bits) gives the correctly rounded single result,
 * because 53 >= 2*24 + 2.  The SPU's own single-precision unit truncates and has no
 * IEEE division, so it is never used for arithmetic here.  Comparisons are done in
 * double too (exact for the finite values involved).
 * The host test (tools/tests/walk_test.c) holds this against the original float code.
 */
#ifndef WALK_KERNEL_H
#define WALK_KERNEL_H

#include <stdint.h>

#define WK_NUMRAYS   512
#define WK_MAX_MIP   5

typedef struct
{
    const uint32_t *rdist;   /* the frame's ray table, float bits */
    const uint32_t *st;      /* optional: wk_build_st() range-max table over rdist (NULL = linear scan) */
    float odist, vx, vy;     /* odist and the viewer (camera1->o.x, .y) */
} wk_view;

#define WK_ST_LEVELS 10      /* 2^9 = 512 */
#define WK_ST_WORDS  (WK_ST_LEVELS * WK_NUMRAYS)

static inline int wk_log2(uint32_t n) { int k = 0; while (n >> (k + 1)) k++; return k; }

/* Sparse table of maxima of the ray table's float *bits*: for non-negative finite floats
 * the bit patterns order like the values, so "any rdist[i] > dist over a range" is
 * "max bits over the range > dist bits".  Returns 0 (table unusable) if any entry is
 * negative or not finite. */
static inline int wk_build_st(const uint32_t *rdist, uint32_t *st)
{
    int i, k;
    for (i = 0; i < WK_NUMRAYS; i++)
    {
        if ((rdist[i] >> 31) || ((rdist[i] >> 23) & 0xffu) == 0xffu) return 0;
        st[i] = rdist[i];
    }
    for (k = 1; k < WK_ST_LEVELS; k++)
    {
        const uint32_t *a = st + (k - 1) * WK_NUMRAYS;
        uint32_t *b = st + k * WK_NUMRAYS;
        for (i = 0; i + (1 << k) <= WK_NUMRAYS; i++)
        {
            uint32_t x = a[i], y = a[i + (1 << (k - 1))];
            b[i] = x > y ? x : y;
        }
    }
    return 1;
}
static inline uint32_t wk_st_max(const uint32_t *st, int l, int r)   /* inclusive, 0 <= l <= r < 512 */
{
    int k = wk_log2((uint32_t)(r - l + 1));
    uint32_t x = st[k * WK_NUMRAYS + l], y = st[k * WK_NUMRAYS + r - (1 << k) + 1];
    return x > y ? x : y;
}

static inline float wk_r(double x) { return (float)x; }
static inline float wk_f(uint32_t b) { union { uint32_t u; float f; } c; c.u = b; return c.f; }

/* ca/ma of worldocull.cpp, each op rounded to single */
static inline float wk_ca(float x, float y)
{
    return (double)x > (double)y ? wk_r((double)y / (double)x)
                                 : wk_r(2.0 - (double)wk_r((double)x / (double)y));
}
static inline float wk_ma(float x, float y)
{
    if ((double)x == 0.0) return (double)y > 0.0 ? 2.0f : -2.0f;
    return wk_r((double)y / (double)x);
}
#define WK_ADD(a, b) wk_r((double)(a) + (double)(b))
#define WK_SUB(a, b) wk_r((double)(a) - (double)(b))
#define WK_NEG(a)    (-(a))

/* isoccluded(vx, vy, cx, cy, csize): 0 visible, 1 occluded, 2 beyond odist */
static inline int wk_isocc(const wk_view *v, float cx, float cy, float csize)
{
    const double vx = v->vx, vy = v->vy, od = v->odist;
    float xdist = 0, ydist = 0, h = 0, l = 0;
    const float cxs = WK_ADD(cx, csize), cys = WK_ADD(cy, csize);
    if ((double)cx <= vx)
    {
        if ((double)cxs < vx)
        {
            if ((double)(xdist = WK_SUB(v->vx, cxs)) > od) return 2;
            if ((double)cy <= vy)
            {
                if ((double)cys < vy) { if ((double)(ydist = WK_SUB(v->vy, cys)) > od) return 2;
                                        h = WK_ADD(wk_ca(WK_NEG(WK_SUB(cx, v->vx)), ydist), 4.0f); l = WK_ADD(wk_ca(xdist, WK_NEG(WK_SUB(cy, v->vy))), 4.0f); }
                else                  { h = WK_ADD(wk_ma(xdist, WK_NEG(WK_SUB(cys, v->vy))), 4.0f); l = WK_ADD(wk_ma(xdist, WK_NEG(WK_SUB(cy, v->vy))), 4.0f); }
            }
            else                      { if ((double)(ydist = WK_SUB(cy, v->vy)) > od) return 2;
                                        h = WK_ADD(wk_ca(WK_SUB(cys, v->vy), xdist), 2.0f); l = WK_ADD(wk_ca(ydist, WK_NEG(WK_SUB(cx, v->vx))), 2.0f); }
        }
        else
        {
            if ((double)cy <= vy)
            {
                if ((double)cys < vy) { if ((double)(ydist = WK_SUB(v->vy, cys)) > od) return 2;
                                        h = WK_ADD(wk_ma(ydist, WK_SUB(cx, v->vx)), 6.0f); l = WK_ADD(wk_ma(ydist, WK_SUB(cxs, v->vx)), 6.0f); }
                else return 0;
            }
            else                      { if ((double)(ydist = WK_SUB(cy, v->vy)) > od) return 2;
                                        h = WK_ADD(wk_ma(ydist, WK_NEG(WK_SUB(cxs, v->vx))), 2.0f); l = WK_ADD(wk_ma(ydist, WK_NEG(WK_SUB(cx, v->vx))), 2.0f); }
        }
    }
    else
    {
        if ((double)(xdist = WK_SUB(cx, v->vx)) > od) return 2;
        if ((double)cy <= vy)
        {
            if ((double)cys < vy)     { if ((double)(ydist = WK_SUB(v->vy, cys)) > od) return 2;
                                        h = WK_ADD(wk_ca(WK_NEG(WK_SUB(cy, v->vy)), xdist), 6.0f); l = WK_ADD(wk_ca(ydist, WK_SUB(cxs, v->vx)), 6.0f); }
            else                      { h = wk_ma(xdist, WK_SUB(cy, v->vy)); l = wk_ma(xdist, WK_SUB(cys, v->vy)); }
        }
        else                          { if ((double)(ydist = WK_SUB(cy, v->vy)) > od) return 2;
                                        h = wk_ca(WK_SUB(cxs, v->vx), ydist); l = wk_ca(xdist, WK_SUB(cys, v->vy)); }
    }
    {
        const float dist = WK_SUB(WK_ADD(xdist, ydist), 1.0f);
        int si = (int)((double)h * (WK_NUMRAYS / 8)) + WK_NUMRAYS;
        int ei = (int)((double)l * (WK_NUMRAYS / 8)) + WK_NUMRAYS + 1;
        int i;
        if (ei <= si) ei += WK_NUMRAYS;
        if (v->st)
        {
            union { float f; uint32_t u; } d;
            uint32_t m;
            int len = ei - si + 1, a = si & (WK_NUMRAYS - 1);
            d.f = dist;
            if (d.u >> 31) return 0;                      /* dist <= -0: every rdist (> 0) is further */
            if (len >= WK_NUMRAYS) m = wk_st_max(v->st, 0, WK_NUMRAYS - 1);
            else if (a + len <= WK_NUMRAYS) m = wk_st_max(v->st, a, a + len - 1);
            else
            {
                uint32_t m1 = wk_st_max(v->st, a, WK_NUMRAYS - 1), m2 = wk_st_max(v->st, 0, len - (WK_NUMRAYS - a) - 1);
                m = m1 > m2 ? m1 : m2;
            }
            return m > d.u ? 0 : 1;
        }
        for (i = si; i <= ei; i++)
            if ((double)dist < (double)wk_f(v->rdist[i & (WK_NUMRAYS - 1)])) return 0;
    }
    return 1;
}

/* ---- the walk's visiting order (render_seg_new) ----
 * For each render_seg_new call, in call order, the stream gets a record:
 *   uint16 x | mip << 12, uint16 y, uint16 xs, uint16 ys, then one bit per cube of the
 *   block (row-major, bit 7 of byte 0 first, 1 = occluded), padded to an even byte count.
 * The walk reproduces everything that decides which blocks are visited: the occlusion
 * of each cube, the viewer's cube forced visible, the lod rectangle, the defer flags,
 * the "occluded = 1" shortcut and the 2xN run collection.  It knows nothing about
 * floors, ceilings or walls: those do not change the visiting order. */
typedef struct wk_walk_s
{
    wk_view v;
    int sf;                                   /* sfactor */
    int lodleft, lodright, lodtop, lodbot;
    const uint8_t *defer[WK_MAX_MIP + 1];     /* mips 1..5: bit (y << (sf - mip) | x) */
    uint8_t *occ[WK_MAX_MIP + 1];             /* scratch, mips 0..5, same layout */
    uint8_t *out;
    uint32_t cap, len;
    uint32_t calls, cubes;
    int overflow;
    void (*flush)(struct wk_walk_s *);        /* optional: called after every record (SPU streaming) */
} wk_walk;

static inline int wk_bit(const uint8_t *m, uint32_t i) { return (m[i >> 3] >> (7 - (i & 7))) & 1; }
static inline void wk_set(uint8_t *m, uint32_t i, int b)
{
    uint8_t k = (uint8_t)(0x80u >> (i & 7));
    if (b) m[i >> 3] |= k; else m[i >> 3] &= (uint8_t)~k;
}

static inline void wk_seg(wk_walk *w, int mip, int x, int y, int xs, int ys)
{
    const int mf = w->sf - mip, sz = 1 << mf;
    const int ivx = (int)w->v.vx, ivy = (int)w->v.vy;
    const int vxx = (ivx + (1 << mip) / 2) >> mip, vyy = (ivy + (1 << mip) / 2) >> mip;
    const int lx = vxx - w->lodleft, ly = vyy - w->lodtop, rx = vxx + w->lodright, ry = vyy + w->lodbot;
    const float fsize = (float)(1 << mip);
    uint8_t *occ = w->occ[mip];
    const uint8_t *def = mip ? w->defer[mip] : 0;
    uint32_t n = (uint32_t)((xs - x) * (ys - y)), bytes = ((n + 7) / 8 + 1) & ~1u, k = 0;
    uint8_t *rec;
    int ox, oy, xx, yy;

    if (w->overflow || w->len + 8 + bytes > w->cap) { w->overflow = 1; return; }
    rec = w->out + w->len;
    rec[0] = (uint8_t)((x | mip << 12) >> 8); rec[1] = (uint8_t)x;
    rec[2] = (uint8_t)(y >> 8);  rec[3] = (uint8_t)y;
    rec[4] = (uint8_t)(xs >> 8); rec[5] = (uint8_t)xs;
    rec[6] = (uint8_t)(ys >> 8); rec[7] = (uint8_t)ys;
    rec += 8;
    for (k = 0; k < bytes; k++) rec[k] = 0;
    w->len += 8 + bytes;
    w->calls++;
    w->cubes += n;

    k = 0;
    for (oy = y; oy < ys; oy++)
        for (ox = x; ox < xs; ox++, k++)
        {
            int o = wk_isocc(&w->v, (float)(ox << mip), (float)(oy << mip), fsize) != 0;
            wk_set(occ, (uint32_t)(oy << mf | ox), o);
            if (o) rec[k >> 3] |= (uint8_t)(0x80u >> (k & 7));
        }
    if (w->flush) w->flush(w);
    {
        const int pvx = ivx >> mip, pvy = ivy >> mip;
        if (pvx >= 0 && pvy >= 0 && pvx < sz && pvy < sz) wk_set(occ, (uint32_t)(pvy << mf | pvx), 0);
    }
    if (!mip) return;
    for (yy = y; yy < ys; yy++)
        for (xx = x; xx < xs; xx++)
        {
            uint32_t i = (uint32_t)(yy << mf | xx);
            if (wk_bit(occ, i)) continue;
            if (wk_bit(def, i) && xx >= lx && xx < rx && yy >= ly && yy < ry)
            {
                int start = xx;
                wk_set(occ, i, 1);
                while (xx < xs - 1 && wk_bit(def, i + 1) && !wk_bit(occ, i + 1))
                {
                    xx++; i++;
                    if (xx < rx) wk_set(occ, i, 1);
                }
                wk_seg(w, mip - 1, start * 2, yy * 2, xx * 2 + 2, yy * 2 + 2);
            }
        }
}

/* the whole walk: render_seg_new(MAX_MIP, 0, 0, ssize>>MAX_MIP, ssize>>MAX_MIP) */
static inline void wk_world(wk_walk *w)
{
    w->len = 0; w->calls = 0; w->cubes = 0; w->overflow = 0;
    wk_seg(w, WK_MAX_MIP, 0, 0, (1 << w->sf) >> WK_MAX_MIP, (1 << w->sf) >> WK_MAX_MIP);
}

#endif
