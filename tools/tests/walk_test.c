/* walk_test.c - r95 host gate: walk_kernel.h's wk_isocc == worldocull.cpp's isoccluded (float), bit for bit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "walk_kernel.h"

#define NUMRAYS 512
static float rdist[NUMRAYS];
static float odist;

/* worldocull.cpp, verbatim apart from the rt_pending line */
#define ca(xv, yv) ({ float x = (xv), y = (yv); x>y ? y/x : 2-x/y; })
#define ma(xv, yv) ({ float x = (xv), y = (yv); x==0 ? (y>0 ? 2 : -2) : y/x; })
static int isoccluded(float vx, float vy, float cx, float cy, float csize)
{
    float xdist = 0, ydist = 0, h = 0, l = 0;
    if(cx<=vx)
    {
        if(cx+csize<vx)
        {
            if((xdist = vx-(cx+csize)) > odist) return 2;
            if(cy<=vy)
            {
                if(cy+csize<vy) { if((ydist = vy-(cy+csize)) > odist) return 2; h = ca(-(cx-vx), ydist)+4; l = ca(xdist, -(cy-vy))+4; }
                else            {                                               h = ma(xdist, -(cy+csize-vy))+4; l = ma(xdist, -(cy-vy))+4; }
            }
            else                { if((ydist = cy-vy) > odist) return 2;         h = ca(cy+csize-vy, xdist)+2; l = ca(ydist, -(cx-vx))+2; }
        }
        else
        {
            if(cy<=vy)
            {
                if(cy+csize<vy) { if((ydist = vy-(cy+csize)) > odist) return 2; h = ma(ydist, cx-vx)+6; l = ma(ydist, cx+csize-vx)+6; }
                else return 0;
            }
            else                { if((ydist = cy-vy) > odist) return 2;         h = ma(ydist, -(cx+csize-vx))+2; l = ma(ydist, -(cx-vx))+2; }
        }
    }
    else
    {
        if((xdist = cx-vx) > odist) return 2;
        if(cy<=vy)
        {
            if(cy+csize<vy) { if((ydist = vy-(cy+csize)) > odist) return 2;     h = ca(-(cy-vy), xdist)+6; l = ca(ydist, cx+csize-vx)+6; }
            else            {                                                   h = ma(xdist, cy-vy); l = ma(xdist, cy+csize-vy); }
        }
        else                { if((ydist = cy-vy) > odist) return 2;             h = ca(cx+csize-vx, ydist); l = ca(xdist, cy+csize-vy); }
    }
    float dist = xdist+ydist-1;
    int si = (int)(h*(NUMRAYS/8))+NUMRAYS;
    int ei = (int)(l*(NUMRAYS/8))+NUMRAYS+1;
    if(ei<=si) ei += NUMRAYS;
    for(int i = si; i<=ei; i++) if(dist<rdist[i&(NUMRAYS-1)]) return 0;
    return 1;
}

static uint32_t rng = 12345u;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float frnd(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xffffff) / 16777216.0f; }

/* ---- walk order: worldrender.cpp render_seg_new's control flow, verbatim, on a toy sqr ---- */
typedef struct { char occluded, defer; } tsqr;
#define SWS(w,x,y,s) (&(w)[((y)<<(s))+(x)])
static tsqr *twmip[6];
static int tsfactor, lodleft, lodright, lodtop, lodbot;
static float cam_x, cam_y;
static uint8_t refstream[1 << 22]; static uint32_t reflen;
static void ref_seg(float vx, float vy, int mip, int x, int y, int xs, int ys)
{
    tsqr *w = twmip[mip];
    int mfactor = tsfactor - mip;
    int sz = 1<<mfactor;
    int vxx = ((int)vx+(1<<mip)/2)>>mip;
    int vyy = ((int)vy+(1<<mip)/2)>>mip;
    int lx = vxx-lodleft, ly = vyy-lodtop, rx = vxx+lodright, ry = vyy+lodbot;
    float fsize = (float)(1<<mip);
    uint8_t *rec = refstream + reflen; uint32_t n = (uint32_t)((xs-x)*(ys-y)), bytes = ((n+7)/8+1)&~1u, k = 0;
    rec[0]=(uint8_t)((x|mip<<12)>>8); rec[1]=(uint8_t)x; rec[2]=(uint8_t)(y>>8); rec[3]=(uint8_t)y;
    rec[4]=(uint8_t)(xs>>8); rec[5]=(uint8_t)xs; rec[6]=(uint8_t)(ys>>8); rec[7]=(uint8_t)ys; rec += 8;
    memset(rec, 0, bytes); reflen += 8 + bytes;
    for(int oy = y; oy<ys; oy++)
    {
        tsqr *s = SWS(w,x,oy,mfactor);
        for(int ox = x; ox<xs; ox++, s++, k++) { s->occluded = isoccluded(cam_x, cam_y, (float)(ox<<mip), (float)(oy<<mip), fsize); if(s->occluded) rec[k>>3] |= (uint8_t)(0x80u >> (k&7)); }
    }
    int pvx = (int)vx>>mip;
    int pvy = (int)vy>>mip;
    if(pvx>=0 && pvy>=0 && pvx<sz && pvy<sz) SWS(w, pvx, pvy, mfactor)->occluded = 0;
    for(int yy = y; yy<ys; yy++) { tsqr *s = SWS(w,x,yy,mfactor);
    for(int xx = x; xx<xs; xx++, s++) { if(s->occluded) continue;
        if(s->defer && mip && xx>=lx && xx<rx && yy>=ly && yy<ry)
        {
            s->occluded = 1;
            int start = xx;
            while(xx<xs-1 && s[1].defer && !s[1].occluded) {xx++; s++; if(xx<rx) s->occluded = 1;}
            ref_seg(vx, vy, mip-1, start*2, yy*2, xx*2+2, yy*2+2);
            continue;
        }
    }}
}

static uint8_t kout[1 << 22];
static int walk_tests(long n)
{
    long bad = 0, recs = 0;
    uint32_t rbits[NUMRAYS];
    for(long frame = 0; frame < n; frame++)
    {
        int sf = 6 + (int)(rnd() % 4), sz = 1 << sf;
        tsfactor = sf;
        static tsqr pool[6][1 << 18];
        static uint8_t defb[6][1 << 15], occb[6][1 << 15];
        int density = (int)(rnd() % 100);
        for(int m = 0; m <= 5; m++)
        {
            int c = sz >> m; twmip[m] = pool[m];
            memset(defb[m], 0, sizeof(defb[m]));
            for(int i = 0; i < c*c; i++)
            {
                pool[m][i].occluded = (char)(rnd() & 1);
                pool[m][i].defer = m && (int)(rnd() % 100) < density;
                if(pool[m][i].defer) defb[m][i >> 3] |= (uint8_t)(0x80u >> (i & 7));
            }
        }
        for(int i = 0; i < NUMRAYS; i++)
        {
            uint32_t k = rnd() % 6;
            rdist[i] = k == 0 ? 2.0f : k == 1 ? 1e16f : frnd(1.0f, (float)sz);
            memcpy(&rbits[i], &rdist[i], 4);
        }
        odist = (frame & 3) == 0 ? 1e16f : frnd(16.0f, 400.0f);
        cam_x = frnd(1.0f, (float)sz - 0.001f); cam_y = frnd(1.0f, (float)sz - 0.001f);
        lodleft = 2 + (int)(rnd() % 250); lodright = 2 + (int)(rnd() % 250); lodtop = 2 + (int)(rnd() % 250); lodbot = 2 + (int)(rnd() % 250);
        if(frame & 1) { lodleft = lodright = lodtop = lodbot = 2 + (int)(rnd() % 60); }
        reflen = 0;
        ref_seg(cam_x, cam_y, 5, 0, 0, sz >> 5, sz >> 5);
        wk_walk w;
        memset(&w, 0, sizeof(w));
        static uint32_t wst[WK_ST_WORDS];
        w.v.rdist = rbits; w.v.st = (frame & 1) && wk_build_st(rbits, wst) ? wst : NULL; w.v.odist = odist; w.v.vx = cam_x; w.v.vy = cam_y; w.sf = sf;
        w.lodleft = lodleft; w.lodright = lodright; w.lodtop = lodtop; w.lodbot = lodbot;
        for(int m = 0; m <= 5; m++) { w.defer[m] = defb[m]; w.occ[m] = occb[m]; }
        w.out = kout; w.cap = sizeof(kout);
        wk_world(&w);
        recs += w.calls;
        if(w.overflow || w.len != reflen || memcmp(kout, refstream, reflen))
        {
            if(bad < 5) printf("WALK MISMATCH frame %ld sf=%d len ref %u kernel %u overflow %d\n", frame, sf, reflen, w.len, w.overflow);
            bad++;
        }
    }
    printf("walk_test: %ld walks, %ld blocks, %ld mismatches\n", n, recs, bad);
    return bad != 0;
}

int main(int argc, char **argv)
{
    long n = argc > 1 ? atol(argv[1]) : 2000, tests = 0, bad = 0, occ = 0, far = 0;
    uint32_t rbits[NUMRAYS];
    wk_view v;
    for(long frame = 0; frame < n; frame++)
    {
        int sf = 6 + (int)(rnd() % 4), sz = 1 << sf;
        for(int i = 0; i < NUMRAYS; i++)
        {
            uint32_t k = rnd() % 10;
            rdist[i] = k == 0 ? 2.0f : k == 1 ? 1e16f : frnd(1.0f, (float)sz);
            if(k == 2) rdist[i] = (float)(int)rdist[i];   /* integer-ish distances, like the real table */
            memcpy(&rbits[i], &rdist[i], 4);
        }
        odist = (frame & 7) == 0 ? 1e16f : frnd(16.0f, 400.0f);
        float vx = frnd(1.0f, (float)sz - 0.001f), vy = frnd(1.0f, (float)sz - 0.001f);
        if((frame & 3) == 1) { vx = (float)(int)vx + 0.5f; vy = (float)(int)vy; }   /* exact-boundary viewers */
        memset(&v, 0, sizeof(v)); v.rdist = rbits; v.odist = odist; v.vx = vx; v.vy = vy;
        for(int mip = 0; mip <= 5; mip++)
        {
            int cells = sz >> mip;
            for(int t = 0; t < 400; t++)
            {
                int ox = (int)(rnd() % (uint32_t)cells), oy = (int)(rnd() % (uint32_t)cells);
                if(t < 40) { ox = ((int)vx >> mip) + (int)(rnd() % 5) - 2; oy = ((int)vy >> mip) + (int)(rnd() % 5) - 2; }
                float cx = (float)(ox << mip), cy = (float)(oy << mip), cs = (float)(1 << mip);
                int a = isoccluded(vx, vy, cx, cy, cs), b = wk_isocc(&v, cx, cy, cs);
                { static uint32_t st[WK_ST_WORDS]; wk_view v2 = v; if(wk_build_st(rbits, st)) { v2.st = st; if(wk_isocc(&v2, cx, cy, cs) != b) b = 99; } else b = 98; }
                tests++;
                if(a == 1) occ++;
                if(a == 2) far++;
                if(a != b) { if(bad < 10) printf("MISMATCH vx=%a vy=%a cx=%g cy=%g cs=%g odist=%a ref=%d kernel=%d\n", vx, vy, cx, cy, cs, odist, a, b); bad++; }
            }
        }
    }
    printf("walk_test: %ld tests, %ld occluded, %ld beyond odist, %ld mismatches\n", tests, occ, far, bad);
    return (walk_tests(n / 4) || bad) ? 1 : 0;
}
