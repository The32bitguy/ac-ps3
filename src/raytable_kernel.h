/* raytable_kernel.h -- R86: AC's occlusion ray table (worldocull.cpp computeraytable)
 * computed with integer arithmetic that reproduces the PPU's IEEE single-precision
 * results bit for bit, so the same code can run on an SPU (whose own float unit
 * truncates instead of rounding to nearest) and give exactly the table the PPU
 * would have.  Portable C: the host test (tools/tests/raytable_test.c), the PPU
 * fallback check and the SPU program (src/spu/spu_raytable.c) all include it.
 *
 * Why the emulation is cheap: a ray's step (dx, dy) is a multiple of 1/256 with
 * |d| <= 1 (ray = i*8/2048), and positions stay in [0, 512) (sfactor <= 9 on PS3).
 * A position is held exactly as (integer part, 32-bit fraction).  Adding a step is
 * then exact, and IEEE rounding can only change the result when the integer part
 * crosses UP into a power of two 2^k (the float's spacing doubles there); at that
 * moment the fraction is rounded, ties to even, to 23-k bits.  Every other add is
 * exactly representable, so it rounds to itself.  The one multi-step skip and the
 * distance at the hit are rounded with a general 24-bit round (rtk_round).
 *
 * Preconditions (checked by the caller, which otherwise uses the float path):
 * 1 <= vx, vy < 2^sfactor, sfactor <= 9.
 */
#ifndef RAYTABLE_KERNEL_H
#define RAYTABLE_KERNEL_H

#include <stdint.h>

#define RTK_NUMRAYBITS 9
#define RTK_NUMRAYS    (1 << RTK_NUMRAYBITS)
#define RTK_NUMRAYS4   (RTK_NUMRAYS * 4)
#define RTK_MAXSFACTOR 9
#define RTK_BITMAP_BYTES ((1u << RTK_MAXSFACTOR) * (1u << RTK_MAXSFACTOR) / 8u)
#define RTK_FLOAT_TWO  0x40000000u   /* 2.0f: AC's "outside the view" distance */

static inline int rtk_clz64(uint64_t v)
{
    int n = 0;
    if (!(v >> 32)) { n += 32; v <<= 32; }
    if (!(v >> 48)) { n += 16; v <<= 16; }
    if (!(v >> 56)) { n += 8;  v <<= 8;  }
    if (!(v >> 60)) { n += 4;  v <<= 4;  }
    if (!(v >> 62)) { n += 2;  v <<= 2;  }
    if (!(v >> 63)) { n += 1; }
    return n;
}

/* A non-negative value F * 2^-32 (F < 2^63), rounded to nearest-even single
 * precision, returned as IEEE float bits.  F == 0 gives +0. */
static inline uint32_t rtk_round(uint64_t F)
{
    int msb, shift;
    uint32_t e;
    if (!F) return 0;
    msb = 63 - rtk_clz64(F);
    if (msb > 23)
    {
        uint64_t rem, half;
        shift = msb - 23;
        rem = F & ((1ull << shift) - 1);
        half = 1ull << (shift - 1);
        F >>= shift;
        if (rem > half || (rem == half && (F & 1))) F++;
        if (F >> 24) { F >>= 1; shift++; }
        e = (uint32_t)(23 + shift - 32 + 127);
    }
    else
    {
        F <<= (23 - msb);
        e = (uint32_t)(msb - 32 + 127);
    }
    return (e << 23) | ((uint32_t)F & 0x7fffffu);
}

/* float bits (positive, normal) -> F with value F * 2^-32; exact for values in
 * [2^-9, 2^31). */
static inline uint64_t rtk_tofix(uint32_t bits)
{
    int e = (int)((bits >> 23) & 0xff) - 127;
    uint64_t m = (bits & 0x7fffffu) | 0x800000u;
    int sh = e + 32 - 23;
    if (!bits) return 0;
    return sh >= 0 ? m << sh : m >> -sh;
}

/* |a - b| of two exact positions, IEEE-rounded, as float bits */
static inline uint32_t rtk_absdiff(uint64_t a, uint64_t b)
{
    return rtk_round(a >= b ? a - b : b - a);
}

/* IEEE single a + b of two positive float bit patterns */
static inline uint32_t rtk_add(uint32_t a, uint32_t b)
{
    return rtk_round(rtk_tofix(a) + rtk_tofix(b));
}

/* truncation of a positive float to int (the iabs() of AC's ndist) */
static inline int rtk_trunc(uint32_t bits)
{
    int e = (int)((bits >> 23) & 0xff) - 127;
    uint32_t m = (bits & 0x7fffffu) | 0x800000u;
    if (!bits || e < 0) return 0;
    return e >= 23 ? (int)(m << (e - 23)) : (int)(m >> (23 - e));
}

/* One position coordinate: exact integer part and 32-bit fraction. */
typedef struct { int32_t ip; uint32_t fr; } rtk_pos;

/* p += d (d in 1/256 units, |d| <= 256), with IEEE single rounding. */
static inline void rtk_step(rtk_pos *p, int32_t d8)
{
    int32_t oldip = p->ip;
    uint32_t addfr = ((uint32_t)d8 & 255u) << 24;
    uint32_t fr = p->fr + addfr;
    int32_t ip = oldip + (d8 >> 8) + (fr < addfr ? 1 : 0);
    if (ip > oldip && ip > 0 && !(ip & (ip - 1)))
    {
        /* crossed up into 2^k: keep 23-k fraction bits, round to nearest even */
        int k = 31 - __builtin_clz((unsigned)ip);
        int drop = 9 + k;   /* k <= 9 here, so drop <= 18 */
        uint32_t unit = 1u << drop, rem = fr & (unit - 1u), half = unit >> 1;
        fr &= ~(unit - 1u);
        if (rem > half || (rem == half && (fr & unit)))
        {
            uint32_t nf = fr + unit;
            if (nf < fr) ip++;
            fr = nf;
        }
    }
    p->ip = ip;
    p->fr = fr;
}

static inline uint64_t rtk_fix(const rtk_pos *p) { return ((uint64_t)(uint32_t)p->ip << 32) | p->fr; }
static inline void rtk_setfix(rtk_pos *p, uint64_t F) { p->ip = (int32_t)(F >> 32); p->fr = (uint32_t)F; }

/* d in 1/256 units for ray i (AC: ray = i*8/NUMRAYS4, then four octant cases) */
static inline void rtk_dir(int i, int32_t *dx8, int32_t *dy8)
{
    if (i > 256 && i < 768)        { *dx8 = 512 - i;  *dy8 = 256; }
    else if (i >= 768 && i < 1280) { *dx8 = -256;     *dy8 = 1024 - i; }
    else if (i >= 1280 && i < 1792){ *dx8 = i - 1536; *dy8 = -256; }
    else                           { *dx8 = 256;      *dy8 = i > 1024 ? i - 2048 : i; }
}

/* sx + d*m with one IEEE rounding (m <= 100) */
static inline void rtk_skip(rtk_pos *p, int32_t d8, int m)
{
    int64_t F = (int64_t)rtk_fix(p) + ((int64_t)d8 * m) * (1ll << 24);
    rtk_setfix(p, F > 0 ? rtk_tofix(rtk_round((uint64_t)F)) : 0);
}

/* The whole table.  solid: bit (y << sfactor | x) set = SOLID cube.  trace: bit i
 * set = ray i is traced (in the view and the viewer inside the map), else the
 * ray's slot gets 2.0.  Output: rdist[k] float bits.  Exactly AC's loop order. */
static inline void rtk_table(const uint8_t *solid, int sfactor, uint32_t vxbits, uint32_t vybits,
                             const uint8_t *trace, uint32_t *rdist, int *ndist)
{
    const int ssize = 1 << sfactor;
    const uint64_t vxF = rtk_tofix(vxbits), vyF = rtk_tofix(vybits);
    int j;
    for (j = 0; j < RTK_NUMRAYS4; j++)
    {
        int i = ((j << 2) & (RTK_NUMRAYS4 - 1)) | (j >> RTK_NUMRAYBITS), k = i / 4;
        int firstquarter = j < RTK_NUMRAYS;
        if (trace[i >> 3] & (1u << (i & 7)))
        {
            int32_t dx8, dy8;
            rtk_pos sx, sy;
            rtk_dir(i, &dx8, &dy8);
            rtk_setfix(&sx, vxF);
            rtk_setfix(&sy, vyF);
            if (!firstquarter)
            {
                int m = ndist[k] < ndist[(k + 1) & (RTK_NUMRAYS - 1)] ? ndist[k] : ndist[(k + 1) & (RTK_NUMRAYS - 1)];
                if (m-- > 3)
                {
                    if (m > 100) m = 100;
                    rtk_skip(&sx, dx8, m);
                    rtk_skip(&sy, dy8, m);
                }
            }
            for (;;)
            {
                int x, y;
                rtk_step(&sx, dx8);
                rtk_step(&sy, dy8);
                x = sx.ip; y = sy.ip;
                if ((unsigned)x >= (unsigned)ssize || (unsigned)y >= (unsigned)ssize ||
                    (solid[((unsigned)y << sfactor | (unsigned)x) >> 3] & (1u << (x & 7))))
                {
                    uint32_t ax = rtk_absdiff(rtk_fix(&sx), vxF), ay = rtk_absdiff(rtk_fix(&sy), vyF);
                    uint32_t dist = rtk_add(ax, ay);
                    if (firstquarter || dist > rdist[k]) rdist[k] = dist;
                    if (firstquarter)
                    {
                        int nx = rtk_trunc(ax), ny = rtk_trunc(ay);
                        ndist[k] = nx > ny ? nx : ny;
                    }
                    break;
                }
            }
        }
        else
        {
            rdist[k] = RTK_FLOAT_TWO;
            ndist[k] = 0;
        }
    }
}

#endif
