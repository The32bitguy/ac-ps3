// rendercubes.cpp: sits in between worldrender.cpp and rendergl.cpp and fills the vertex array for different cube surfaces.

#include "cube.h"
#ifdef PS3
#include "ps3platform.h"
#include "ps3gl/ps3gl.h"
#endif

vector<vertex> verts;

void finishstrips();

void setupstrips()
{
    finishstrips();

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);

    vertex *buf = verts.getbuf();
    glVertexPointer(3, GL_FLOAT, sizeof(vertex), &buf->x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vertex), &buf->r);
    glTexCoordPointer(2, GL_FLOAT, sizeof(vertex), &buf->u);
}

struct strips { vector<GLint> first; vector<GLsizei> count; };

struct stripbatch
{
    int tex;
    strips tris, tristrips, quads;
};

stripbatch skystrips = { DEFAULT_SKY };
stripbatch stripbatches[256];
uchar renderedtex[256];
int renderedtexs = 0;

extern int ati_mda_bug;

#define RENDERSTRIPS(strips, type) \
    if(strips.first.length()) \
    { \
        if(hasMDA && !ati_mda_bug) glMultiDrawArrays_(type, strips.first.getbuf(), strips.count.getbuf(), strips.first.length()); \
        else loopv(strips.first) glDrawArrays(type, strips.first[i], strips.count[i]); \
        strips.first.setsize(0); \
        strips.count.setsize(0); \
    }

#ifdef PS3
/* r102 `skysel`: the sky box (draw_envbox, depth test GREATER) can only pass on pixels the sky
   strips above wrote depth to, so its draw is scissored to the window rectangle those strips cover,
   and skipped when there are none.  Pixel-identical by construction; it saves the RSX rejecting a
   whole screen of sky box fragments (r101b: ~0.8 ms for 1-8% of a screen drawn). */
int ps3_sky_any = 0, ps3_sky_full = 0, ps3_sky_rect[4];
static void ps3_sky_bbox_runs(const strips &s, const float *m, int vx, int vy, int vw, int vh,
                              float &x0, float &y0, float &x1, float &y1)
{
    loopv(s.first) for(int k = 0; k < s.count[i]; k++)
    {
        const vertex &v = verts[s.first[i] + k];
        float cx = m[0]*v.x + m[4]*v.y + m[8]*v.z + m[12], cy = m[1]*v.x + m[5]*v.y + m[9]*v.z + m[13],
              cw = m[3]*v.x + m[7]*v.y + m[11]*v.z + m[15];
        ps3_sky_any = 1;
        if(cw < 1e-3f) { ps3_sky_full = 1; continue; }   // at or behind the eye: no safe projection
        float sx = vx + (cx / cw * 0.5f + 0.5f) * vw, sy = vy + (cy / cw * 0.5f + 0.5f) * vh;
        x0 = min(x0, sx); y0 = min(y0, sy); x1 = max(x1, sx); y1 = max(y1, sy);
    }
}
static void ps3_sky_bbox()
{
    float mv[16], pr[16], m[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    loopi(4) loopj(4) { float s = 0; loopk(4) s += pr[k*4 + j] * mv[i*4 + k]; m[i*4 + j] = s; }
    int vx = ps3gl.rs.vp_x, vy = ps3gl.rs.vp_y, vw = ps3gl.rs.vp_w, vh = ps3gl.rs.vp_h;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    ps3_sky_any = ps3_sky_full = 0;
    ps3_sky_bbox_runs(skystrips.tris, m, vx, vy, vw, vh, x0, y0, x1, y1);
    ps3_sky_bbox_runs(skystrips.tristrips, m, vx, vy, vw, vh, x0, y0, x1, y1);
    ps3_sky_bbox_runs(skystrips.quads, m, vx, vy, vw, vh, x0, y0, x1, y1);
    int ix0 = max(vx, (int)floorf(x0) - 2), iy0 = max(vy, (int)floorf(y0) - 2),
        ix1 = min(vx + vw, (int)ceilf(x1) + 2), iy1 = min(vy + vh, (int)ceilf(y1) + 2);
    if(ps3_sky_full || ix1 <= ix0 || iy1 <= iy0) { ps3_sky_full = 1; ix0 = vx; iy0 = vy; ix1 = vx + vw; iy1 = vy + vh; }
    ps3_sky_rect[0] = ix0; ps3_sky_rect[1] = iy0; ps3_sky_rect[2] = ix1 - ix0; ps3_sky_rect[3] = iy1 - iy0;
}
#endif

void renderstripssky()
{
#ifdef PS3
    ps3_sky_bbox();
#endif
    if(skystrips.tris.first.empty() && skystrips.tristrips.first.empty() && skystrips.quads.first.empty()) return;
    glDisable(GL_TEXTURE_2D);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    RENDERSTRIPS(skystrips.tris, GL_TRIANGLES);
    RENDERSTRIPS(skystrips.tristrips, GL_TRIANGLE_STRIP);
    RENDERSTRIPS(skystrips.quads, GL_QUADS);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_TEXTURE_2D);
}

#ifdef PS3
// R65: draw submission is the cost, not the vertices.  Each run used to be its own draw (about
// 2 us each in librsx and the FIFO; 1400-2200 runs a frame).  Here a texture's triangle runs and
// its triangle strips (unrolled into triangles with the GL winding) go out as ONE indexed
// GL_TRIANGLES draw, and its quad runs as ONE indexed GL_QUADS draw (quads are not split, so the
// diagonal and the vertex-colour shading stay exactly as before).  Same order as before: triangles,
// strips, quads.  The draw is the ordinary glDrawElements(start 0) path, so no new RSX behaviour:
// the r30 hangs came from offsetting inside a bound array, which this never does.
// One draw is capped at PS3_SM_MAXIDX indices so the FIFO reserve in ps3gl stays far larger than
// the command words one draw can need (about 1 word per 256 vertices).
#define PS3_SM_MAXIDX 6144          // multiple of both 3 and 4

static vector<unsigned int> ps3_sm_tri, ps3_sm_quad;
static int ps3_sm_calls = 0, ps3_sm_runs = 0, ps3_sm_draws = 0, ps3_sm_idx = 0, ps3_sm_fallback = 0;

static void ps3_sm_flush(vector<unsigned int> &list, GLenum mode)
{
    int n = list.length();
    if(n >= 3)
    {
        glDrawElements(mode, n, GL_UNSIGNED_INT, list.getbuf());
        ps3_sm_draws++;
        ps3_sm_idx += n;
    }
    list.setsize(0);
}

static inline void ps3_sm_addtri(unsigned int a, unsigned int b, unsigned int c)
{
    ps3_sm_tri.add(a); ps3_sm_tri.add(b); ps3_sm_tri.add(c);
    if(ps3_sm_tri.length() >= PS3_SM_MAXIDX) ps3_sm_flush(ps3_sm_tri, GL_TRIANGLES);
}

/* r101 diagnostic (cfg rdiag=1 with gputs=1): one experiment per ACPS3-GPUP window, on the
   world strips only.  0/7 normal, 1 fragment program without the fog probes, 2 the same in half
   precision, 3 a 1x1 texture, 4 colour writes off, 5 scissor to the middle quarter of the screen,
   6 = 1+3+4 (about the cheapest a strip fragment can be), 8 (rdiag=2) publish the FIFO after every
   texture batch, so the RSX draws while the CPU is still building the rest. */
static GLuint ps3_diag_flat = 0;
static int ps3_diag_flatmode()
{
    int m = acps3_dbg_rdiag == 1 ? acps3_rdiag_mode : 0;
    return m == 3 || m == 6;
}
static GLuint ps3_diag_tex(GLuint id)
{
    if(!ps3_diag_flatmode()) return id;
    if(!ps3_diag_flat)
    {
        static const uchar white[4] = { 255, 255, 255, 255 };
        glGenTextures(1, &ps3_diag_flat);
        glBindTexture(GL_TEXTURE_2D, ps3_diag_flat);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    return ps3_diag_flat;
}
static void ps3_diag_begin()
{
    int m = acps3_dbg_rdiag == 1 ? acps3_rdiag_mode : 0;
    if(m == 1 || m == 6) ps3gl_prog_override = 13;   /* PS3GL_PROG_LEAN2X */
    if(m == 2) ps3gl_prog_override = 14;             /* PS3GL_PROG_LEAN2X_H */
    if(m == 4 || m == 6) glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    if(m == 5) { glEnable(GL_SCISSOR_TEST); glScissor(screenw / 4, screenh / 4, screenw / 2, screenh / 2); }
}
static void ps3_diag_end()
{
    int m = acps3_dbg_rdiag == 1 ? acps3_rdiag_mode : 0;
    ps3gl_prog_override = -1;
    if(m == 4 || m == 6) glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if(m == 5) glDisable(GL_SCISSOR_TEST);
}

static void ps3_renderstrips_merged()
{
    ps3_sm_tri.setsize(0);
    ps3_sm_quad.setsize(0);
    // R70: convert this frame's vertices once; the draws below then carry only 16-bit indices (widx=1).
    int ps3_sm_set = ps3gl_idxset_begin(verts.length());
    loopj(renderedtexs)
    {
        stripbatch &sb = stripbatches[j];
        glBindTexture(GL_TEXTURE_2D, ps3_diag_tex(ps3_texid(lookupworldtexture(sb.tex))));
        ps3_sm_runs += sb.tris.first.length() + sb.tristrips.first.length() + sb.quads.first.length();
        loopv(sb.tris.first)
        {
            unsigned int f = (unsigned int)sb.tris.first[i];
            int n = sb.tris.count[i];
            for(int k = 0; k + 2 < n; k += 3) ps3_sm_addtri(f + k, f + k + 1, f + k + 2);
        }
        loopv(sb.tristrips.first)
        {
            unsigned int f = (unsigned int)sb.tristrips.first[i];
            int n = sb.tristrips.count[i];
            for(int k = 0; k + 2 < n; k++)
            {
                if(k & 1) ps3_sm_addtri(f + k + 1, f + k, f + k + 2);
                else ps3_sm_addtri(f + k, f + k + 1, f + k + 2);
            }
        }
        ps3_sm_flush(ps3_sm_tri, GL_TRIANGLES);
        loopv(sb.quads.first)
        {
            unsigned int f = (unsigned int)sb.quads.first[i];
            int n = sb.quads.count[i] & ~3;
            for(int k = 0; k < n; k++)
            {
                ps3_sm_quad.add(f + k);
                if(ps3_sm_quad.length() >= PS3_SM_MAXIDX) ps3_sm_flush(ps3_sm_quad, GL_QUADS);
            }
        }
        ps3_sm_flush(ps3_sm_quad, GL_QUADS);
        /* r102 `stripsend`: publish each texture batch at once, so the RSX draws while the CPU builds
           the rest (r101b: strips segment 4.55 -> 4.09 ms) */
        if(acps3_stripsend_on()) { ps3gl_flush_imm(); ps3gl_fifo_flush("strips-batch"); }
        sb.tris.first.setsize(0); sb.tris.count.setsize(0);
        sb.tristrips.first.setsize(0); sb.tristrips.count.setsize(0);
        sb.quads.first.setsize(0); sb.quads.count.setsize(0);
    }
    if(ps3_sm_set) ps3gl_idxset_end();
    if(++ps3_sm_calls >= 600)
    {
        acps3_bootlogf("ACPS3-SMERGE calls=%d runs=%d draws=%d indices=%d fallback=%d\n",
                       ps3_sm_calls, ps3_sm_runs, ps3_sm_draws, ps3_sm_idx, ps3_sm_fallback);
        ps3_sm_calls = ps3_sm_runs = ps3_sm_draws = ps3_sm_idx = ps3_sm_fallback = 0;
    }
}
#endif

void renderstrips()
{
#ifdef PS3
    // ps3gl validates an index against 65536 vertices (PS3GL_MAX_ARRAY_VERTS); a bigger frame
    // takes the per-run path, never a dropped draw.
    ps3_diag_begin();
    if(acps3_dbg_smerge && verts.length() <= 65536) ps3_renderstrips_merged();
    else
    {
        if(acps3_dbg_smerge) ps3_sm_fallback++;
#endif
    loopj(renderedtexs)
    {
        stripbatch &sb = stripbatches[j];
        glBindTexture(GL_TEXTURE_2D,
#ifdef PS3
                      ps3_diag_tex(
#endif
                      ps3_texid(lookupworldtexture(sb.tex))
#ifdef PS3
                      )
#endif
                      );
        RENDERSTRIPS(sb.tris, GL_TRIANGLES);
        RENDERSTRIPS(sb.tristrips, GL_TRIANGLE_STRIP);
        RENDERSTRIPS(sb.quads, GL_QUADS);
    }
#ifdef PS3
    }
    ps3_diag_end();
#endif
    renderedtexs = 0;

    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
}

void addstrip(int type, int tex, int start, int n)
{
    stripbatch *sb = NULL;
    if(tex==DEFAULT_SKY)
    {
        if(minimap) return;
        sb = &skystrips;
        loopi(n) skyfloor = min(skyfloor, verts[start + i].z);
    }
    else
    {
        sb = &stripbatches[renderedtex[tex]];
        if(sb->tex!=tex || sb>=&stripbatches[renderedtexs])
        {
            sb = &stripbatches[renderedtex[tex] = renderedtexs++];
            sb->tex = tex;
        }
    }
    strips &s = (type==GL_QUADS ? sb->quads : (type==GL_TRIANGLES ? sb->tris : sb->tristrips));
    if(type!=GL_TRIANGLE_STRIP && s.first.length() && s.first.last()+s.count.last() == start)
    {
        s.count.last() += n;
        return;
    }
    s.first.add(start);
    s.count.add(n);
}

// generating the actual vertices is done dynamically every frame and sits at the
// leaves of all these functions, and are part of the cpu bottleneck on really slow
// machines, hence the macros.

#define vert(v1, v2, v3, ls, t1, t2) \
{ \
    vertex &v = verts.add(); \
    v.u = t1; v.v = t2; \
    v.x = (float)(v1); v.y = (float)(v2); v.z = (float)(v3); \
    v.r = ls->r; v.g = ls->g; v.b = ls->b; v.a = 255; \
}

enum
{
    STRIP_FLOOR = 1,
    STRIP_DELTA,
    STRIP_WALL
};

int nquads;

// for testing purpose. UNDOME on release.
const float texturescale = 32.0f;
//VARP(texturescale, 16, 32, 64);

#define TEXTURESCALE (float(texturescale) * ((uniformtexres && t->scale>1.0f) ? 1.0f : t->scale))

int striptype = 0, striptex, oh, oy, ox, odir;                         // the o* vars are used by the stripification
int ol1r, ol1g, ol1b, ol2r, ol2g, ol2b;
float ofloor, oceil;
bool ohf;
int firstindex;
bool showmipstats = false, showeditfocus = false;

COMMANDF(showmip, "",() { showmipstats = !showmipstats; });
COMMANDF(showfocuscubedetails, "",() { showeditfocus = !showeditfocus; });

const char *cubetypenames[] = {"SOLID", "CORNER", "FHF", "CHF", "SPACE", ""};
const char *cubetypename(int t) { return t >= 0 && t < SEMISOLID ? cubetypenames[t] : "unknown"; }

void mipstats(const int a[]) { if(showmipstats && !showeditfocus) hudeditf(HUDMSG_MIPSTATS, "1x1/2x2/4x4/8x8: %d / %d / %d / %d", a[0], a[1], a[2], a[3]); }

bool editfocusdetails(sqr *s)
{
    if(showeditfocus)
    {
        const char *g = SOLID(s) ? "\f4" : "";
        hudeditf(HUDMSG_EDITFOCUS, "%s: \fs%s%d..%d\fr W:%d \fs%sU:%d F:%d C:%d v:%d t:0x%X (%02X%02X%02X)\fr", cubetypename(s->type), g, s->floor, s->ceil, s->wtex, g, s->utex, s->ftex, s->ctex, s->vdelta, s->tag, s->r, s->g, s->b);
        return true;
    }
    return false;
}

VAR(mergestrips, 0, 1, 1);

#define stripend(verts) \
    if(striptype) \
    { \
        int type = GL_TRIANGLE_STRIP, len = verts.length()-firstindex; \
        if(mergestrips) switch(len) \
        { \
            case 3: type = GL_TRIANGLES; break; \
            case 4: type = GL_QUADS; swap(verts.last(), verts[verts.length()-2]); break; \
        } \
        addstrip(type, striptex, firstindex, len); \
        striptype = 0; \
    }

void finishstrips() { stripend(verts); }

sqr sbright, sdark;
VARP(lighterror, 1, 4, 100);

void render_flat(int wtex, int x, int y, int size, int h, sqr *l1, sqr *l4, sqr *l3, sqr *l2, bool isceil)  // floor/ceil quads
{
    if(showmipstats) { l3 = l1 = &sbright; l4 = l2 = &sdark; }

    Texture *t = lookupworldtexture(wtex);
    float xf = TEXTURESCALE/t->xs;
    float yf = TEXTURESCALE/t->ys;
    float xs = size*xf;
    float ys = size*yf;
    float xo = xf*x;
    float yo = yf*y;

    bool first = striptype!=STRIP_FLOOR || x!=ox+size || striptex!=wtex || h!=oh || y!=oy;

    if(first)       // start strip here
    {
        stripend(verts);
        firstindex = verts.length();
        striptex = wtex;
        oh = h;
        oy = y;
        striptype = STRIP_FLOOR;
        if(isceil)
        {
            vert(x, y,      h, l1, xo, yo);
            vert(x, y+size, h, l2, xo, yo+ys);
        }
        else
        {
            vert(x, y+size, h, l2, xo, yo+ys);
            vert(x, y,      h, l1, xo, yo);
        }
        ol1r = l1->r;
        ol1g = l1->g;
        ol1b = l1->b;
        ol2r = l2->r;
        ol2g = l2->g;
        ol2b = l2->b;
    }
    else        // continue strip
    {
        int lighterr = lighterror*2;
        if((iabs(ol1r-l3->r)<lighterr && iabs(ol2r-l4->r)<lighterr        // skip vertices if light values are close enough
        &&  iabs(ol1g-l3->g)<lighterr && iabs(ol2g-l4->g)<lighterr
        &&  iabs(ol1b-l3->b)<lighterr && iabs(ol2b-l4->b)<lighterr) || !wtex)
        {
            verts.setsize(verts.length()-2);
            nquads--;
        }
        else
        {
            uchar *p1 = (uchar *)(&verts[verts.length()-1].r);
            ol1r = p1[0];
            ol1g = p1[1];
            ol1b = p1[2];
            uchar *p2 = (uchar *)(&verts[verts.length()-2].r);
            ol2r = p2[0];
            ol2g = p2[1];
            ol2b = p2[2];
        }
    }

    if(isceil)
    {
        vert(x+size, y,      h, l4, xo+xs, yo);
        vert(x+size, y+size, h, l3, xo+xs, yo+ys);
    }
    else
    {
        vert(x+size, y+size, h, l3, xo+xs, yo+ys);
        vert(x+size, y,      h, l4, xo+xs, yo);
    }

    ox = x;
    nquads++;
}

void render_flatdelta(int wtex, int x, int y, int size, float h1, float h4, float h3, float h2, sqr *l1, sqr *l4, sqr *l3, sqr *l2, bool isceil)  // floor/ceil quads on a slope
{
    if(showmipstats) { l3 = l1 = &sbright; l4 = l2 = &sdark; }

    Texture *t = lookupworldtexture(wtex);
    float xf = TEXTURESCALE/t->xs;
    float yf = TEXTURESCALE/t->ys;
    float xs = size*xf;
    float ys = size*yf;
    float xo = xf*x;
    float yo = yf*y;

    bool first = striptype!=STRIP_DELTA || x!=ox+size || striptex!=wtex || y!=oy;

    if(first)
    {
        stripend(verts);
        firstindex = verts.length();
        striptex = wtex;
        oy = y;
        striptype = STRIP_DELTA;
        if(isceil)
        {
            vert(x, y,      h1, l1, xo, yo);
            vert(x, y+size, h2, l2, xo, yo+ys);
        }
        else
        {
            vert(x, y+size, h2, l2, xo, yo+ys);
            vert(x, y,      h1, l1, xo, yo);
        }
    }

    if(isceil)
    {
        vert(x+size, y,      h4, l4, xo+xs, yo);
        vert(x+size, y+size, h3, l3, xo+xs, yo+ys);
    }
    else
    {
        vert(x+size, y+size, h3, l3, xo+xs, yo+ys);
        vert(x+size, y,      h4, l4, xo+xs, yo);
    }

    ox = x;
    nquads++;
}

void render_2tris(sqr *h, sqr *s, int x1, int y1, int x2, int y2, int x3, int y3, sqr *l1, sqr *l2, sqr *l3)   // floor/ceil tris on a corner cube
{
    stripend(verts);

    Texture *t = lookupworldtexture(h->ftex);
    float xf = TEXTURESCALE/t->xs;
    float yf = TEXTURESCALE/t->ys;
    vert(x1, y1, h->floor, l1, xf*x1, yf*y1);
    vert(x2, y2, h->floor, l2, xf*x2, yf*y2);
    vert(x3, y3, h->floor, l3, xf*x3, yf*y3);
    addstrip(mergestrips ? GL_TRIANGLES : GL_TRIANGLE_STRIP, h->ftex, verts.length()-3, 3);

    t = lookupworldtexture(h->ctex);
    xf = TEXTURESCALE/t->xs;
    yf = TEXTURESCALE/t->ys;

    vert(x3, y3, h->ceil, l3, xf*x3, yf*y3);
    vert(x2, y2, h->ceil, l2, xf*x2, yf*y2);
    vert(x1, y1, h->ceil, l1, xf*x1, yf*y1);
    addstrip(mergestrips ? GL_TRIANGLES : GL_TRIANGLE_STRIP, h->ctex, verts.length()-3, 3);
    nquads++;
}

void render_tris(int x, int y, int size, bool topleft,
                 sqr *h1, sqr *h2, sqr *s, sqr *t, sqr *u, sqr *v)
{
    if(topleft)
    {
        if(h1) render_2tris(h1, s, x+size, y+size, x, y+size, x, y, u, v, s);
        if(h2) render_2tris(h2, s, x, y, x+size, y, x+size, y+size, s, t, v);
    }
    else
    {
        if(h1) render_2tris(h1, s, x, y, x+size, y, x, y+size, s, t, u);
        if(h2) render_2tris(h2, s, x+size, y, x+size, y+size, x, y+size, t, u, v);
    }
}

void render_square(int wtex, float floor1, float floor2, float ceil1, float ceil2, int x1, int y1, int x2, int y2, int size, sqr *l1, sqr *l2, bool flip, int dir)   // wall quads
{
    if(showmipstats) { l1 = &sbright; l2 = &sdark; }

    Texture *t = lookupworldtexture(wtex);
    float xf = TEXTURESCALE/t->xs;
    float yf = -TEXTURESCALE/t->ys;
    float xs = size*xf;
    float xo = xf*(x1==x2 ? min(y1,y2) : min(x1,x2));

    bool first = striptype!=STRIP_WALL || striptex!=wtex || ox!=x1 || oy!=y1 || ofloor!=floor1 || oceil!=ceil1 || odir!=dir,
         hf = floor1!=floor2 || ceil1!=ceil2;

    if(first)
    {
        stripend(verts);
        firstindex = verts.length();
        striptex = wtex;
        striptype = STRIP_WALL;

        if(!flip)
        {
            vert(x1, y1, ceil1,  l1, xo, yf*ceil1);
            vert(x1, y1, floor1, l1, xo, yf*floor1);
        }
        else
        {
            vert(x1, y1, floor1, l1, xo, yf*floor1);
            vert(x1, y1, ceil1,  l1, xo, yf*ceil1);
        }
        ol1r = l1->r;
        ol1g = l1->g;
        ol1b = l1->b;
    }
    else        // continue strip
    {
        int lighterr = lighterror*2;
        if((!hf && !ohf)
        && ((iabs(ol1r-l2->r)<lighterr && iabs(ol1g-l2->g)<lighterr && iabs(ol1b-l2->b)<lighterr) || !wtex))       // skip vertices if light values are close enough
        {
            verts.setsize(verts.length()-2);
            nquads--;
        }
        else
        {
            uchar *p1 = (uchar *)(&verts[verts.length()-1].r);
            ol1r = p1[0];
            ol1g = p1[1];
            ol1b = p1[2];
        }
    }

    if(!flip)
    {
        vert(x2, y2, ceil2,  l2, xo+xs, yf*ceil2);
        vert(x2, y2, floor2, l2, xo+xs, yf*floor2);
    }
    else
    {
        vert(x2, y2, floor2, l2, xo+xs, yf*floor2);
        vert(x2, y2, ceil2,  l2, xo+xs, yf*ceil2);
    }

    ox = x2;
    oy = y2;
    ofloor = floor2;
    oceil = ceil2;
    odir = dir;
    ohf = hf;
    nquads++;
}

void resetcubes()
{
    verts.setsize(0);

    striptype = 0;
    nquads = 0;

    sbright.r = sbright.g = sbright.b = 255;
    sdark.r = sdark.g = sdark.b = 0;

    resetwater();
}

struct shadowvertex { float u, v, x, y, z; };
vector<shadowvertex> shadowverts;

static void resetshadowverts()
{
    shadowverts.setsize(0);

    striptype = 0;
}

static void rendershadowstrips()
{
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);

    shadowvertex *buf = shadowverts.getbuf();
    glVertexPointer(3, GL_FLOAT, sizeof(shadowvertex), &buf->x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(shadowvertex), &buf->u);

    loopj(renderedtexs)
    {
        stripbatch &sb = stripbatches[j];
        RENDERSTRIPS(sb.tris, GL_TRIANGLES);
        RENDERSTRIPS(sb.tristrips, GL_TRIANGLE_STRIP);
        RENDERSTRIPS(sb.quads, GL_QUADS);
    }
    renderedtexs = 0;

    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);

    xtraverts += shadowverts.length();
}

#define shadowvert(v1, v2, v3) \
{ \
    shadowvertex &v = shadowverts.add(); \
    v.x = (float)(v1); v.y = (float)(v2); v.z = (float)(v3); \
}

void rendershadow_tri(sqr *h, int x1, int y1, int x2, int y2, int x3, int y3)   // floor tris on a corner cube
{
    stripend(shadowverts);

    shadowvert(x1, y1, h->floor);
    shadowvert(x2, y2, h->floor);
    shadowvert(x3, y3, h->floor);
    addstrip(mergestrips ? GL_TRIANGLES : GL_TRIANGLE_STRIP, DEFAULT_FLOOR, shadowverts.length()-3, 3);
}

void rendershadow_tris(int x, int y, bool topleft, sqr *h1, sqr *h2)
{
    if(topleft)
    {
        if(h1) rendershadow_tri(h1, x+1, y+1, x, y+1, x, y);
        if(h2) rendershadow_tri(h2, x, y, x+1, y, x+1, y+1);
    }
    else
    {
        if(h1) rendershadow_tri(h1, x, y, x+1, y, x, y+1);
        if(h2) rendershadow_tri(h2, x+1, y, x+1, y+1, x, y+1);
    }
}

static void rendershadow_flat(int x, int y, int h) // floor quads
{
    bool first = striptype!=STRIP_FLOOR || x!=ox+1 || h!=oh || y!=oy;

    if(first)       // start strip here
    {
        stripend(shadowverts);
        firstindex = shadowverts.length();
        striptex = DEFAULT_FLOOR;
        oh = h;
        oy = y;
        striptype = STRIP_FLOOR;
        shadowvert(x, y+1, h);
        shadowvert(x, y,   h);
    }
    else        // continue strip
    {
        shadowverts.setsize(shadowverts.length()-2);
    }

    shadowvert(x+1, y+1, h);
    shadowvert(x+1, y,   h);

    ox = x;
}

static void rendershadow_flatdelta(int x, int y, float h1, float h4, float h3, float h2)  // floor quads on a slope
{
    bool first = striptype!=STRIP_DELTA || x!=ox+1 || y!=oy;

    if(first)
    {
        stripend(shadowverts);
        firstindex = shadowverts.length();
        striptex = DEFAULT_FLOOR;
        oy = y;
        striptype = STRIP_DELTA;
        shadowvert(x, y+1, h2);
        shadowvert(x, y,   h1);
    }

    shadowvert(x+1, y+1, h3);
    shadowvert(x+1, y,   h4);

    ox = x;
}

void rendershadow(int x, int y, int xs, int ys, const vec &texgenS, const vec &texgenT)
{
    x = max(x, 1);
    y = max(y, 1);
    xs = min(xs, ssize-1);
    ys = min(ys, ssize-1);

    resetshadowverts();

    #define df(x) s->floor-(x->vdelta/4.0f)

    sqr *w = wmip[0];
    for(int yy = y; yy<ys; yy++) for(int xx = x; xx<xs; xx++)
    {
        sqr *s = SW(w,xx,yy);
        if(s->type==SPACE || s->type==CHF)
        {
            rendershadow_flat(xx, yy, s->floor);
        }
        else if(s->type==FHF)
        {
            sqr *t = SW(s,1,0), *u = SW(s,1,1), *v = SW(s,0,1);
            rendershadow_flatdelta(xx, yy, df(s), df(t), df(u), df(v));
        }
        else if(s->type==CORNER)
        {
            sqr *t = SW(s,1,0), *v = SW(s,0,1), *w = SW(s,0,-1), *z = SW(s,-1,0);
            bool topleft = true;
            sqr *h1 = NULL, *h2 = NULL;
            if(SOLID(z))
            {
                if(SOLID(w))      { h2 = s; topleft = false; }
                else if(SOLID(v)) { h2 = s; }
            }
            else if(SOLID(t))
            {
                if(SOLID(w))      { h1 = s; }
                else if(SOLID(v)) { h1 = s; topleft = false; }
            }
            else
            {
                bool wv = w->ceil-w->floor < v->ceil-v->floor;
                if(z->ceil-z->floor < t->ceil-t->floor)
                {
                    if(wv) { h1 = s; h2 = v; topleft = false; }
                    else   { h1 = s; h2 = w; }
                }
                else
                {
                    if(wv) { h2 = s; h1 = v; }
                    else   { h2 = s; h1 = w; topleft = false; }
                }
            }
            rendershadow_tris(xx, yy, topleft, h1, h2);
        }
    }

    stripend(shadowverts);

    for(shadowvertex *v = shadowverts.getbuf(), *end = &v[shadowverts.length()]; v < end; v++)
    {
        float vx = v->x, vy = v->y;
        v->u = vx*texgenS.x + vy*texgenS.y + texgenS.z;
        v->v = vx*texgenT.x + vy*texgenT.y + texgenT.z;
    }

    rendershadowstrips();
}
