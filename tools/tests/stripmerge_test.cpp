// stripmerge_test.cpp - R85 host gate: the merged single-strip model draw must
// produce exactly the triangles (same order, same winding) as AC's original
// tristrip draw list, for every md2/md3 model shipped in packages/models.
//
// For each model surface: feed its triangles to tristrip::buildstrips() exactly
// as vertmodel::mesh::genstrips() does, expand those draws to triangles (the
// reference), merge them the way genstrips() does on the PS3 (stripmerge.h),
// expand the merged strip, drop zero-area (repeated-index) triangles from both,
// and compare.  Also reports the draw and index counts before and after.
//
// Usage: stripmerge_test <model files...>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <stdint.h>
#include <stdarg.h>
#include <time.h>
#include <limits.h>
#include <zlib.h>
#include <SDL.h>
#include "enet/enet.h"
#include <math.h>
#include <ctype.h>
#include "tools.h"

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLsizei;
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define VAR(name, lo, def, hi) int name = def
static void conoutf(const char *, ...) {}
#include "tristrip.h"
#include "stripmerge.h"

struct tri { ushort vert[3]; };
struct t3 { ushort a, b, c; };

static void expand(GLenum type, const ushort *idx, int n, vector<t3> &out)
{
    if(type == GL_TRIANGLES)
    {
        for(int i = 0; i + 2 < n; i += 3) { t3 t = { idx[i], idx[i+1], idx[i+2] }; out.add(t); }
        return;
    }
    for(int k = 0; k + 2 < n; k++)
    {
        t3 t;
        if(k & 1) { t.a = idx[k+1]; t.b = idx[k]; } else { t.a = idx[k]; t.b = idx[k+1]; }
        t.c = idx[k+2];
        out.add(t);
    }
}

static void canon(vector<t3> &v)   // drop degenerates, rotate each so the smallest index leads (keeps winding)
{
    vector<t3> o;
    loopv(v)
    {
        t3 t = v[i];
        if(t.a == t.b || t.b == t.c || t.a == t.c) continue;
        while(t.a > t.b || t.a > t.c) { ushort x = t.a; t.a = t.b; t.b = t.c; t.c = x; }
        o.add(t);
    }
    v.setsize(0);
    loopv(o) v.add(o[i]);
}

static int checks = 0, failures = 0;
static long long drawsbefore = 0, drawsafter = 0, idxbefore = 0, idxafter = 0;

static void checksurface(const char *name, int si, tri *tris, int numtris)
{
    if(numtris <= 0) return;
    tristrip ts;
    ts.addtriangles(tris, numtris);
    vector<ushort> idxs;
    vector<tristrip::drawcall> draws;
    ts.buildstrips(idxs, draws);

    vector<t3> ref, got;
    loopv(draws) expand(draws[i].type, &idxs[draws[i].start], draws[i].count, ref);

    ushort *m = new ushort[stripmerge_bound(idxs.length(), idxs.length())];
    int len = 0;
    loopv(draws)
    {
        const tristrip::drawcall &d = draws[i];
        if(d.type == GL_TRIANGLE_STRIP) len = stripmerge_append(m, len, &idxs[d.start], d.count);
        else for(int j = 0; j + 2 < (int)d.count; j += 3) len = stripmerge_append(m, len, &idxs[d.start + j], 3);
    }
    expand(GL_TRIANGLE_STRIP, m, len, got);
    delete[] m;

    canon(ref); canon(got);
    bool ok = ref.length() == got.length();
    for(int i = 0; ok && i < ref.length(); i++)
        ok = ref[i].a == got[i].a && ref[i].b == got[i].b && ref[i].c == got[i].c;
    checks++;
    if(!ok) { failures++; printf("FAIL %s surface %d: ref %d tris, merged %d tris\n", name, si, ref.length(), got.length()); }
    drawsbefore += draws.length(); drawsafter += len ? 1 : 0;
    idxbefore += idxs.length(); idxafter += len;
}

static unsigned char *readfile(const char *path, long &size)
{
    FILE *f = fopen(path, "rb");
    if(!f) return NULL;
    fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = new unsigned char[size];
    if(fread(b, 1, size, f) != (size_t)size) { delete[] b; b = NULL; }
    fclose(f);
    return b;
}
static int le32(const unsigned char *p) { return p[0] | (p[1]<<8) | (p[2]<<16) | (p[3]<<24); }
static int le16(const unsigned char *p) { return p[0] | (p[1]<<8); }

int main(int argc, char **argv)
{
    int models = 0;
    for(int a = 1; a < argc; a++)
    {
        long size = 0;
        unsigned char *b = readfile(argv[a], size);
        if(!b || size < 64) { delete[] b; continue; }
        if(!memcmp(b, "IDP2", 4))
        {
            int numtris = le32(b + 32), ofstris = le32(b + 52);
            if(ofstris + numtris*12 <= size)
            {
                tri *t = new tri[numtris];
                for(int i = 0; i < numtris; i++) for(int j = 0; j < 3; j++) t[i].vert[j] = (ushort)le16(b + ofstris + i*12 + j*2);
                checksurface(argv[a], 0, t, numtris);
                delete[] t;
                models++;
            }
        }
        else if(!memcmp(b, "IDP3", 4))
        {
            int numsurf = le32(b + 84), ofs = le32(b + 100);
            for(int s = 0; s < numsurf && ofs + 108 <= size; s++)
            {
                const unsigned char *h = b + ofs;
                int numtris = le32(h + 84), ofstris = le32(h + 88), ofsend = le32(h + 104);
                if(ofs + ofstris + numtris*12 <= size)
                {
                    tri *t = new tri[numtris];
                    for(int i = 0; i < numtris; i++) for(int j = 0; j < 3; j++) t[i].vert[j] = (ushort)le32(h + ofstris + i*12 + j*4);
                    checksurface(argv[a], s, t, numtris);
                    delete[] t;
                }
                if(ofsend <= 0) break;
                ofs += ofsend;
            }
            models++;
        }
        delete[] b;
    }
    printf("models %d surfaces %d: draws %lld -> %lld, indices %lld -> %lld (+%.1f%%)\n", models, checks,
           drawsbefore, drawsafter, idxbefore, idxafter, idxbefore ? 100.0*(idxafter - idxbefore)/idxbefore : 0.0);
    printf("%d checks, %d failures\n", checks, failures);
    return failures || !checks ? 1 : 0;
}
