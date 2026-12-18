/* raytable_test.c - R86 host gate: the integer ray-table kernel (src/raytable_kernel.h,
 * which the SPU runs) must give bit-identical rdist and ndist to AC's own float
 * computeraytable() loop (copied below from worldocull.cpp, with SOLID(S(x,y)) read
 * from the same bitmap), on random maps, camera positions, yaws, pitches and fovs.
 *
 * Build: cc -O2 -ffp-contract=off (IEEE single, no fused ops: what the PPU computes).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "raytable_kernel.h"

#define NUMRAYBITS RTK_NUMRAYBITS
#define NUMRAYS RTK_NUMRAYS
#define NUMRAYS4 RTK_NUMRAYS4
#define PI2 (2*3.14159265358979f)

static uint8_t bm[RTK_BITMAP_BYTES];
static int sf, ssize;

static int solidat(int x, int y)
{
    if ((unsigned)x >= (unsigned)ssize || (unsigned)y >= (unsigned)ssize) return 1;
    return (bm[((unsigned)y << sf | (unsigned)x) >> 3] >> (x & 7)) & 1;
}

static int iabs_(int n) { return n < 0 ? -n : n; }

/* AC's loop (worldocull.cpp), frustum test included, recording which rays it traced */
static void reference(float vx, float vy, float yaw, float pitch, float fov, float *rdist, int *ndist, uint8_t *trace)
{
    float apitch = (float)fabs(pitch);
    float af = fov/2 + (apitch/1.5f > 4.2f ? apitch/1.5f : 4.2f);
    float byaw = (yaw-90+af)/360*PI2;
    float syaw = (yaw-90-af)/360*PI2;
    const int vinside = !solidat((int)vx, (int)vy);
    int j;
    memset(trace, 0, NUMRAYS4/8);
    for (j = 0; j < NUMRAYS4; j++)
    {
        int i = ((j << 2) & (NUMRAYS4 - 1)) | (j >> NUMRAYBITS), k = i / 4;
        int firstquarter = j < NUMRAYS;
        float angle = i*PI2/NUMRAYS4;
        if ((apitch>45 || (angle<byaw && angle>syaw) || (angle<byaw-PI2 && angle>syaw-PI2) || (angle<byaw+PI2 && angle>syaw+PI2)) && vinside)
        {
            float ray = i*8/(float)NUMRAYS4;
            float dx, dy, sx = vx, sy = vy;
            trace[i >> 3] |= (uint8_t)(1u << (i & 7));
            if (ray>1 && ray<3) { dx = -(ray-2); dy = 1; }
            else if (ray>=3 && ray<5) { dx = -1; dy = -(ray-4); }
            else if (ray>=5 && ray<7) { dx = ray-6; dy = -1; }
            else { dx = 1; dy = ray>4 ? ray-8 : ray; }
            if (!firstquarter)
            {
                int m = ndist[k] < ndist[(k + 1) & (NUMRAYS - 1)] ? ndist[k] : ndist[(k + 1) & (NUMRAYS - 1)];
                if (m-- > 3)
                {
                    if (m > 100) m = 100;
                    sx += dx * m;
                    sy += dy * m;
                }
            }
            for (;;)
            {
                sx += dx;
                sy += dy;
                if (solidat((int)sx, (int)sy))
                {
                    float dist = (float)(fabsf(sx-vx)+fabsf(sy-vy));
                    if (firstquarter || dist > rdist[k]) rdist[k] = dist;
                    if (firstquarter) { int a = iabs_((int)(sx-vx)), b = iabs_((int)(sy-vy)); ndist[k] = a > b ? a : b; }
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

static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }
static float frnd(void) { return (rnd() & 0xffffff) / 16777216.0f; }

static void makemap(void)
{
    int x, y, n;
    memset(bm, 0, sizeof(bm));
    for (y = 0; y < ssize; y++) for (x = 0; x < ssize; x++)
        if (x < 2 || y < 2 || x >= ssize - 2 || y >= ssize - 2) bm[(y << sf | x) >> 3] |= (uint8_t)(1u << (x & 7));
    n = (int)(rnd() % 400) + 20;
    while (n--)
    {
        int bx = rnd() % ssize, by = rnd() % ssize, w = rnd() % 12 + 1, h = rnd() % 12 + 1;
        for (y = by; y < by + h && y < ssize; y++) for (x = bx; x < bx + w && x < ssize; x++)
            bm[(y << sf | x) >> 3] |= (uint8_t)(1u << (x & 7));
    }
}

int main(int argc, char **argv)
{
    int trials = argc > 1 ? atoi(argv[1]) : 3000, t, fails = 0, checks = 0;
    long long raysdiff = 0, traced = 0;
    static float rref[NUMRAYS]; static int nref[NUMRAYS];
    static uint32_t rk[NUMRAYS]; static int nk[NUMRAYS];
    static uint8_t trace[NUMRAYS4 / 8];
    for (t = 0; t < trials; t++)
    {
        float vx, vy, yaw, pitch, fov;
        int i, bad = 0;
        if (t % 50 == 0) { sf = 7 + (int)(rnd() % 3); ssize = 1 << sf; makemap(); }
        do {
            vx = 2.0f + frnd() * (ssize - 4);
            vy = 2.0f + frnd() * (ssize - 4);
            if (t % 7 == 0) { vx = floorf(vx) + 0.5f; }   /* exact halves, and ... */
            if (t % 11 == 0) { vy = floorf(vy) + 1.0f / 256; } /* positions on the step grid */
        } while (solidat((int)vx, (int)vy) && (rnd() % 8));   /* mostly inside, sometimes in a wall */
        yaw = frnd() * 360.0f; pitch = (frnd() - 0.5f) * 180.0f; fov = 75.0f + frnd() * 45.0f;
        if (t % 13 == 0) pitch = 0;
        reference(vx, vy, yaw, pitch, fov, rref, nref, trace);
        for (i = 0; i < NUMRAYS4; i++) traced += (trace[i >> 3] >> (i & 7)) & 1;
        {
            uint32_t vxb, vyb;
            memcpy(&vxb, &vx, 4); memcpy(&vyb, &vy, 4);
            rtk_table(bm, sf, vxb, vyb, trace, rk, nk);
        }
        for (i = 0; i < NUMRAYS; i++)
        {
            uint32_t rb; memcpy(&rb, &rref[i], 4);
            if (rb != rk[i] || nref[i] != nk[i]) { bad++; raysdiff++; }
        }
        checks++;
        if (bad) { fails++; if (fails <= 5) printf("FAIL trial %d sf=%d v=(%.9g,%.9g) yaw=%g pitch=%g fov=%g: %d slots differ\n", t, sf, vx, vy, yaw, pitch, fov, bad); }
    }
    printf("trials %d, rays traced %lld, differing slots %lld\n", trials, traced, raysdiff);
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
