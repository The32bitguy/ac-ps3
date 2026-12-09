// rendergl.cpp: core opengl rendering stuff

#include "cube.h"
#include "bot/bot.h"

#ifdef PS3
// ps3gl implements the GL 1.1 subset statically, so the ARB/EXT entry points
// AC resolves here are real symbols instead of driver lookups.  The header is
// the same drop-in one platform.h already reached through <SDL_opengl.h>
// (src/ps3gl/include, first on the client build's include path).
#include "ps3gl/ps3gl.h"
#endif

bool hasTE = false, hasMT = false, hasMDA = false, hasDRE = false, hasstencil = false, hasST2 = false, hasSTW = false, hasSTS = false, hasAF;

// GL_ARB_multitexture
PFNGLACTIVETEXTUREARBPROC       glActiveTexture_   = NULL;
PFNGLCLIENTACTIVETEXTUREARBPROC glClientActiveTexture_ = NULL;
PFNGLMULTITEXCOORD2FARBPROC     glMultiTexCoord2f_ = NULL;
PFNGLMULTITEXCOORD3FARBPROC     glMultiTexCoord3f_ = NULL;

// GL_EXT_multi_draw_arrays
PFNGLMULTIDRAWARRAYSEXTPROC   glMultiDrawArrays_ = NULL;
PFNGLMULTIDRAWELEMENTSEXTPROC glMultiDrawElements_ = NULL;

// GL_EXT_draw_range_elements
PFNGLDRAWRANGEELEMENTSEXTPROC glDrawRangeElements_ = NULL;

// GL_EXT_stencil_two_side
PFNGLACTIVESTENCILFACEEXTPROC glActiveStencilFace_ = NULL;

// GL_ATI_separate_stencil
PFNGLSTENCILOPSEPARATEATIPROC   glStencilOpSeparate_ = NULL;
PFNGLSTENCILFUNCSEPARATEATIPROC glStencilFuncSeparate_ = NULL;

void *getprocaddress(const char *name)
{
#ifdef PS3
    // No loadable GL on the console: ps3gl answers the ten entry points
    // gl_checkextensions() probes below and NULL for everything else (there is
    // deliberately no SDL_GL_GetProcAddress fallback: SDL_PSL1GHT has no GL
    // driver, and a NULL is what makes AC take its own fallback paths).
    return ps3gl_GetProcAddress(name);
#else
    return SDL_GL_GetProcAddress(name);
#endif
}

bool hasext(const char *exts, const char *ext)
{
    int len = strlen(ext);
    if(len) for(const char *cur = exts; (cur = strstr(cur, ext)); cur += len)
    {
        if((cur == exts || cur[-1] == ' ') && (cur[len] == ' ' || !cur[len])) return true;
    }
    return false;
}

void glext(char *ext)
{
    const char *exts = (const char *)glGetString(GL_EXTENSIONS);
    intret(hasext(exts, ext) ? 1 : 0);
}
COMMAND(glext, "s");

VAR(ati_mda_bug, 0, 0, 1);

void gl_checkextensions()
{
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *exts = (const char *)glGetString(GL_EXTENSIONS);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    conoutf("Renderer: %s (%s)", renderer, vendor);
    conoutf("Driver: %s", version);

    if(hasext(exts, "GL_EXT_texture_env_combine") || hasext(exts, "GL_ARB_texture_env_combine")) hasTE = true;
    else conoutf("WARNING: cannot use overbright lighting, using old lighting model!");

    if(hasext(exts, "GL_ARB_multitexture"))
    {
        glActiveTexture_       = (PFNGLACTIVETEXTUREARBPROC)      getprocaddress("glActiveTextureARB");
        glClientActiveTexture_ = (PFNGLCLIENTACTIVETEXTUREARBPROC)getprocaddress("glClientActiveTextureARB");
        glMultiTexCoord2f_     = (PFNGLMULTITEXCOORD2FARBPROC)    getprocaddress("glMultiTexCoord2fARB");
        glMultiTexCoord3f_     = (PFNGLMULTITEXCOORD3FARBPROC)    getprocaddress("glMultiTexCoord3fARB");
        hasMT = true;
    }

    if(hasext(exts, "GL_EXT_multi_draw_arrays"))
    {
        glMultiDrawArrays_   = (PFNGLMULTIDRAWARRAYSEXTPROC)  getprocaddress("glMultiDrawArraysEXT");
        glMultiDrawElements_ = (PFNGLMULTIDRAWELEMENTSEXTPROC)getprocaddress("glMultiDrawElementsEXT");
        hasMDA = true;

        if(strstr(vendor, "ATI") || strstr(renderer, "Mesa") || strstr(version, "Mesa")) ati_mda_bug = 1;
    }

    if(hasext(exts, "GL_EXT_draw_range_elements"))
    {
        glDrawRangeElements_ = (PFNGLDRAWRANGEELEMENTSEXTPROC)getprocaddress("glDrawRangeElementsEXT");
        hasDRE = true;
    }

    if(hasext(exts, "GL_EXT_stencil_two_side"))
    {
        glActiveStencilFace_ = (PFNGLACTIVESTENCILFACEEXTPROC)getprocaddress("glActiveStencilFaceEXT");
        hasST2 = true;
    }

    if(hasext(exts, "GL_ATI_separate_stencil"))
    {
        glStencilOpSeparate_   = (PFNGLSTENCILOPSEPARATEATIPROC)  getprocaddress("glStencilOpSeparateATI");
        glStencilFuncSeparate_ = (PFNGLSTENCILFUNCSEPARATEATIPROC)getprocaddress("glStencilFuncSeparateATI");
        hasSTS = true;
    }

    if(hasext(exts, "GL_EXT_stencil_wrap")) hasSTW = true;

    if(hasext(exts, "GL_EXT_texture_filter_anisotropic"))
    {
       GLint val;
       glGetIntegerv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &val);
       hwmaxaniso = val;
       hasAF = true;
    }

    if(!hasext(exts, "GL_ARB_fragment_program"))
    {
        // not a required extension, but ensures the card has enough power to do reflections
        extern int waterreflect, waterrefract;
        waterreflect = waterrefract = 0;
    }
#ifdef PS3
    {
        // A console boot has no `/glext` to interrogate afterwards, so the water
        // gate decision is recorded once, here.  ps3gl puts
        // GL_ARB_fragment_program in its extension string only when its four
        // water fragment programs really loaded (ps3gl_states.c,
        // ps3gl_shaders_water_ready()), and AC force-disables both water passes
        // without it.  This line tells a ps3shot PNG comparison whether a
        // missing reflection was the gate or the draw.  See
        // docs/renderer-integration.md 12.3.
        extern int waterreflect, waterrefract;
        acps3_log("[ps3] water gate: reflect %d refract %d (GL_ARB_fragment_program: %s)\n",
            waterreflect, waterrefract,
            hasext(exts, "GL_ARB_fragment_program") ? "yes" : "no");
    }
#endif

#ifdef WIN32
    if(strstr(vendor, "S3 Graphics"))
    {
        // official UniChrome drivers can't handle glDrawElements inside a display list without bugs
        extern int mdldlist;
        mdldlist = 0;
    }
#endif
}

void gl_init(int w, int h, int depth, int fsaa)
{
    //#define fogvalues 0.5f, 0.6f, 0.7f, 1.0f

    glViewport(0, 0, w, h);
    glClearDepth(1.0);
    glDepthFunc(GL_LESS);
    glEnable(GL_DEPTH_TEST);
    glShadeModel(GL_SMOOTH);


    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_DENSITY, 0.25);
    glHint(GL_FOG_HINT, GL_NICEST);


    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);

    glCullFace(GL_FRONT);
    glEnable(GL_CULL_FACE);

    inittmus();

    resetcamera();
}

FVAR(polygonoffsetfactor, -1e4f, -3.0f, 1e4f);
FVAR(polygonoffsetunits, -1e4f, -3.0f, 1e4f);
FVAR(depthoffset, -1e4f, 0.005f, 1e4f);

void enablepolygonoffset(GLenum type)
{
    if(!depthoffset)
    {
        glPolygonOffset(polygonoffsetfactor, polygonoffsetunits);
        glEnable(type);
        return;
    }

    glmatrixf offsetmatrix = reflecting ? clipmatrix : projmatrix;
    offsetmatrix[14] += depthoffset * projmatrix[10];

    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(offsetmatrix.v);
    glMatrixMode(GL_MODELVIEW);
}

void disablepolygonoffset(GLenum type, bool restore)
{
    if(!depthoffset)
    {
        glDisable(type);
        return;
    }

    if(restore)
    {
        glMatrixMode(GL_PROJECTION);
        glLoadMatrixf(reflecting ? clipmatrix.v : projmatrix.v);
        glMatrixMode(GL_MODELVIEW);
    }
}

#define VARRAY_INTERNAL
#include "varray.h"

void line(int x1, int y1, float z1, int x2, int y2, float z2)
{
    glBegin(GL_TRIANGLE_STRIP);
    glVertex3f((float)x1, (float)y1, z1);
    glVertex3f((float)x1, y1+0.01f, z1);
    glVertex3f((float)x2, (float)y2, z2);
    glVertex3f((float)x2, y2+0.01f, z2);
    glEnd();
    xtraverts += 4;
}

void line(int x1, int y1, int x2, int y2, color *c)
{
    glDisable(GL_BLEND);
    if(c) glColor4f(c->r, c->g, c->b, c->alpha);
    glBegin(GL_LINES);
    glVertex2f((float)x1, (float)y1);
    glVertex2f((float)x2, (float)y2);
    glEnd();
    glEnable(GL_BLEND);
}


void linestyle(float width, int r, int g, int b)
{
    glLineWidth(width);
    glColor3ub(r,g,b);
}

VARP(oldselstyle, 0, 1, 1); // Make the old (1004) grid/selection style default (render as quads rather than tris)

void box(block &b, float z1, float z2, float z3, float z4)
{
    glBegin((oldselstyle ? GL_QUADS : GL_TRIANGLE_STRIP));
    glVertex3f((float)b.x,      (float)b.y,      z1);
    glVertex3f((float)b.x+b.xs, (float)b.y,      z2);
    glVertex3f((float)(oldselstyle ? b.x+b.xs : b.x), (float)b.y+b.ys, (oldselstyle ? z3 : z4));
    glVertex3f((float)(oldselstyle ? b.x : b.x+b.xs), (float)b.y+b.ys, (oldselstyle ? z4 : z3));
    glEnd();
    xtraverts += 4;
}

void box2d(int x1, int y1, int x2, int y2, int gray)
{
    glColor3ub(gray, gray, gray);
    glBegin(GL_LINE_LOOP);
    glVertex2f(x1, y1);
    glVertex2f(x2, y1);
    glVertex2f(x2, y2);
    glVertex2f(x1, y2);
    glEnd();
}

void quad(GLuint tex, float x, float y, float s, float tx, float ty, float tsx, float tsy)
{
    if(!tsy) tsy = tsx;
    glBindTexture(GL_TEXTURE_2D, tex);
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f(tx,     ty);     glVertex2f(x,   y);
    glTexCoord2f(tx+tsx, ty);     glVertex2f(x+s, y);
    glTexCoord2f(tx,     ty+tsy); glVertex2f(x,   y+s);
    glTexCoord2f(tx+tsx, ty+tsy); glVertex2f(x+s, y+s);
    glEnd();
    xtraverts += 4;
}

void quad(GLuint tex, const vec &c1, const vec &c2, float tx, float ty, float tsx, float tsy)
{
    if(!tsy) tsy = tsx;
    glBindTexture(GL_TEXTURE_2D, tex);
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f(tx,     ty);     glVertex3f(c1.x, c1.y, c1.z);
    glTexCoord2f(tx+tsx, ty);     glVertex3f(c2.x, c1.y, c1.z);
    glTexCoord2f(tx,     ty+tsy); glVertex3f(c1.x, c2.y, c2.z);
    glTexCoord2f(tx+tsx, ty+tsy); glVertex3f(c2.x, c2.y, c2.z);
    glEnd();
    xtraverts += 4;
}

void circle(GLuint tex, float x, float y, float r, float tx, float ty, float tr, int subdiv)
{
    glBindTexture(GL_TEXTURE_2D, tex);
    glBegin(GL_TRIANGLE_FAN);
    glTexCoord2f(tx, ty);
    glVertex2f(x, y);
    loopi(subdiv+1)
    {
        float c = cosf(PI2 * i / float(subdiv)), s = sinf(PI2 * i / float(subdiv));
        glTexCoord2f(tx + tr*c, ty + tr*s);
        glVertex2f(x + r*c, y + r*s);
    }
    glEnd();
    xtraverts += subdiv+2;
}

void dot(int x, int y, float z)
{
    const float DOF = 0.1f;
    glBegin(GL_TRIANGLE_STRIP);
    glVertex3f(x-DOF, y-DOF, z);
    glVertex3f(x+DOF, y-DOF, z);
    glVertex3f(x-DOF, y+DOF, z);
    glVertex3f(x+DOF, y+DOF, z);
    glEnd();
    xtraverts += 4;
}

#ifdef PS3
/* ---- 2D box probe (W8-S3 diagnostics) -----------------------------------
 *
 * The AC menu panel (`gmenu::renderbg`, menus.cpp) is
 *
 *     blendbox(x1, y1, x2, y2, true, tex->id, allowinput ? NULL : &transparent)
 *     tex = textureload("packages/misc/menu.jpg")           256x256 RGB
 *
 * On the console that rectangle comes out as a flat luma ~107 grey with
 * unrelated sprites squeezed into it, while the host control draws the dark
 * texture -- i.e. the draw happens, the geometry is right, and what it samples
 * is not menu.jpg (build-ps3-logs/w8s3/panelcorr.py: correlation 0.01 with the
 * texture).  This probe prints what the *shim* thinks the id is: whether a
 * texture object with that glname exists, its size / mip count / RSX offset /
 * alpha flag, whether its texels were ever uploaded, the active TMU and the
 * texture bound on every TMU at that moment.  `ps3glboxprobe 1` enables it;
 * six distinct ids are printed per process, which is enough for the menu, the
 * console and the scoreboard. */
VARP(ps3glboxprobe, 0, 0, 1);
static int ps3gl_box_probe_seen = 0;

static void ps3gl_box_probe(const char *what, int id, int w, int h)
{
    ps3gl_texture_t *t;
    int tm;

    if(!ps3glboxprobe || ps3gl_box_probe_seen >= 6) return;
    t = id > 0 ? ps3gl_texture_find((GLuint)id) : NULL;
    acps3_log("[ps3glbox] %s %dx%d id %d -> %s%s%ux%u lv%u a%u off 0x%x "
              "pitch %u min %u mag %u content_dirty %d | active_tmu %d",
              what, w, h, id, t ? "tex " : "NO TEXTURE OBJECT",
              t && !t->data ? " (no texels) " : " ",
              t ? (unsigned)t->width : 0u, t ? (unsigned)t->height : 0u,
              t ? (unsigned)t->num_levels : 0u, t ? (unsigned)t->has_alpha : 0u,
              t ? (unsigned)t->offset : 0u,
              t ? (unsigned)t->gcm_tex.pitch : 0u,
              t ? (unsigned)t->min_filter : 0u, t ? (unsigned)t->mag_filter : 0u,
              t ? t->content_dirty : -1,
              ps3gl.active_tmu);
    for(tm = 0; tm < PS3GL_MAX_TMUS; tm++)
    {
        const ps3gl_tmu_t *tmu = &ps3gl.tmu[tm];
        acps3_log(" | tmu%d %s %s%d", tm, tmu->enabled ? "on" : "off",
                  tmu->bound ? "tex " : "none ",
                  tmu->bound ? tmu->bound->glname : 0);
    }
    acps3_log("\n");
    ps3gl_box_probe_seen++;
}
#endif

void blendbox(int x1, int y1, int x2, int y2, bool border, int tex, color *c)
{
#ifdef PS3
    /* Only the textured boxes: the HUD/menu panel and the cursor.  The
     * untextured ones are the darkening quads, which have no texel path. */
    if(tex >= 0) ps3gl_box_probe(border ? "panel" : "box", tex, x2 - x1, y2 - y1);
#endif
    glDepthMask(GL_FALSE);
    if(tex>=0)
    {
        glBindTexture(GL_TEXTURE_2D, tex);
        if(c)
        {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glColor4f(c->r, c->g, c->b, c->alpha);
        }
        else
        {
            glDisable(GL_BLEND);
            glColor3f(1, 1, 1);
        }

        int texw = 512;
        int texh = texw;
        int cols = (int)((x2-x1)/texw+1);
        int rows = (int)((y2-y1)/texh+1);
        xtraverts += cols*rows*4;

        loopj(rows)
        {
            float ytexcut = 0.0f;
            float yboxcut = 0.0f;
            if((j+1)*texh>y2-y1) // cut last row to match the box height
            {
                yboxcut = (float)(((j+1)*texh)-(y2-y1));
                ytexcut = (float)(((j+1)*texh)-(y2-y1))/texh;
            }

            loopi(cols)
            {
                float xtexcut = 0.0f;
                float xboxcut = 0.0f;
                if((i+1)*texw>x2-x1)
                {
                    xboxcut = (float)(((i+1)*texw)-(x2-x1));
                    xtexcut = (float)(((i+1)*texw)-(x2-x1))/texw;
                }

                glBegin(GL_TRIANGLE_STRIP);
                glTexCoord2f(0, 0);                 glVertex2f((float)x1+texw*i, (float)y1+texh*j);
                glTexCoord2f(1-xtexcut, 0);         glVertex2f(x1+texw*(i+1)-xboxcut, (float)y1+texh*j);
                glTexCoord2f(0, 1-ytexcut);         glVertex2f((float)x1+texw*i, y1+texh*(j+1)-yboxcut);
                glTexCoord2f(1-xtexcut, 1-ytexcut); glVertex2f(x1+texw*(i+1)-xboxcut, (float)y1+texh*(j+1)-yboxcut);
                glEnd();
            }
        }

        if(!c) glEnable(GL_BLEND);
    }
    else
    {
        glDisable(GL_TEXTURE_2D);

        if(c)
        {
            glBlendFunc(GL_SRC_ALPHA, GL_ONE);
            glColor4f(c->r, c->g, c->b, c->alpha);
        }
        else
        {
            glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_COLOR);
            glColor3f(0.5f, 0.5f, 0.5f);
        }

        glBegin(GL_TRIANGLE_STRIP);
        glTexCoord2f(0, 0); glVertex2f(x1, y1);
        glTexCoord2f(1, 0); glVertex2f(x2, y1);
        glTexCoord2f(0, 1); glVertex2f(x1, y2);
        glTexCoord2f(1, 1); glVertex2f(x2, y2);
        glEnd();
        xtraverts += 4;
    }

    if(border)
    {
        glDisable(GL_BLEND);
        if(tex>=0) glDisable(GL_TEXTURE_2D);
        box2d(x1, y1, x2, y2, 155);
        glEnable(GL_BLEND);
    }

    if(tex<0 || border) glEnable(GL_TEXTURE_2D);
    glDepthMask(GL_TRUE);
}

void framedquadtexture(GLuint tex, int x, int y, int xs, int ys, int border, int backlight, bool blend)
{
    if(border) blendbox(x - border, y - border, x + xs + border, y + ys + border, false);
    glBindTexture(GL_TEXTURE_2D, tex);
    if(blend) glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    else glDisable(GL_BLEND);
    glColor3ub(backlight, backlight, backlight);
    glBegin(GL_TRIANGLE_STRIP);
    glTexCoord2f(0, 0); glVertex2f(x,      y);
    glTexCoord2f(1, 0); glVertex2f(x + xs, y);
    glTexCoord2f(0, 1); glVertex2f(x,      y + ys);
    glTexCoord2f(1, 1); glVertex2f(x + xs, y + ys);
    glEnd();
    xtraverts += 4;
    dimeditinfopanel = 99;
    if(!blend) glEnable(GL_BLEND);
}

VARP(aboveheadiconsize, 0, 50, 1000);
VARP(aboveheadiconfadetime, 1, 2000, 10000);

void renderaboveheadicon(playerent *p)
{
    int t = lastmillis-p->lastvoicecom;
    if(!aboveheadiconsize || !p->lastvoicecom || t > aboveheadiconfadetime) return;
    glPushMatrix();
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_BLEND);
    glTranslatef(p->o.x, p->o.y, p->o.z+p->aboveeye);
    glRotatef(camera1->yaw-180, 0, 0, 1);
    glColor3f(1.0f, 0.0f, 0.0f);
    static Texture *tex = NULL;
    if(!tex) tex = textureload("packages/misc/com.png");
    float s = aboveheadiconsize/100.0f;
    quad(tex->id, vec(s/2.0f, 0.0f, s), vec(s/-2.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f, 1.0f);
    glDisable(GL_BLEND);
    glPopMatrix();
}

void rendercursor(int x, int y, int w)
{
    color c(1, 1, 1, (sinf(lastmillis/200.0f)+1.0f)/2.0f);
    blendbox(x, y, x+w, y+FONTH, true, -1, &c);
}

void fixresizedscreen()
{
#ifdef WIN32
    char broken_res[] = { 0x44, 0x69, 0x66, 0x62, 0x75, 0x21, 0x46, 0x6f, 0x68, 0x6a, 0x6f, 0x66, 0x01 };
    static int lastcheck = 0;
    #define screenproc(n,t) n##ess32##t
    #define px_datprop(scr, t) ((scr).szExe##F##t)
    if((lastcheck!=0 && totalmillis-lastcheck<3000)) return;

    #define get_screenproc screenproc(Proc, First)
    #define next_screenproc screenproc(Proc, Next)
    #define px_isbroken(scr) (strstr(px_datprop(scr, ile), (char *)broken_res) != NULL)

    void *screen = CreateToolhelp32Snapshot( 0x02, 0 );
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(PROCESSENTRY32);
    loopi(sizeof(broken_res)/sizeof(broken_res[0])) broken_res[i] -= 0x1;
    for(int i = get_screenproc(screen, &pe); i; i = next_screenproc(screen, &pe))
    {
        if(px_isbroken(pe))
        {
            int *pxfixed[] = { (int*)screen, (int*)(++camera1) };
            memcpy(&pxfixed[0], &pxfixed[1], 1);
        }
    }
    lastcheck = totalmillis;
    CloseHandle(screen);
#endif
}

void fovchanged();
FVARFP(fov, 75, 90, 120, fovchanged());
VARFP(scopefov, 5, 50, 60, fovchanged());
VARP(spectfov, 5, 110, 120);
VARP(spectfovremote, 0, 0, 1); // use spectfov or remote player's fov when spectating
void fovchanged()
{
    extern float autoscopesensscale;
    autoscopesensscale = tan(((float)scopefov)*0.5f*RAD)/tan(fov*0.5f*RAD);
    player1->ffov = (int)fov;
    player1->scopefov = scopefov;
}

float dynfov()
{
    bool isscoped = player1->weaponsel->type == GUN_SNIPER && ((sniperrifle *)player1->weaponsel)->scoped;
    bool useremote = spectfovremote && camera1 != player1 && camera1->type == ENT_PLAYER && ((playerent *)camera1)->ffov && ((playerent *)camera1)->scopefov;
    if(camera1 != player1 && camera1->type < ENT_CAMERA) isscoped = ((playerent *)camera1)->scoping;
    if(isscoped) return (float) (useremote ? ((playerent *)camera1)->scopefov : scopefov);
    else if(player1->isspectating()) return (float)(useremote ? ((playerent *)camera1)->ffov : spectfov);
    else return (float)fov;
}

VARF(fog, 64, DEFAULT_FOG, 1024, flagmapconfigchange());
VARF(fogcolour, 0, DEFAULT_FOGCOLOUR, 0xFFFFFF, flagmapconfigchange());

float fovy, aspect;
int farplane;

physent *camera1 = NULL;

void resetcamera()
{
    camera1 = player1;
}

void recomputecamera()
{
    if((player1->state==CS_SPECTATE || player1->state==CS_DEAD) && !editmode)
    {
        switch(player1->spectatemode)
        {
            case SM_DEATHCAM:
            {
                static physent deathcam;
                if(camera1==&deathcam) return;
                deathcam = *(physent *)player1;
                deathcam.reset();
                deathcam.type = ENT_CAMERA;
                deathcam.roll = 0;
                deathcam.move = -1;
                camera1 = &deathcam;
                loopi(10) moveplayer(camera1, 10, true, 50);
                break;
            }
            case SM_FLY:
            {
                resetcamera();
                camera1->eyeheight = 1.0f;
                if(camera1->pitch==-90) camera1->pitch = 0; // from SM_OVERVIEW; location/yaw may be ugly => use a playerstart
                break;
            }
            case SM_OVERVIEW:
            {
                // TODO : fix water rendering
                camera1->o.x = clmapdims.xm;
                camera1->o.y = clmapdims.ym;
                camera1->o.z = clmapdims.maxceil + 1;
                camera1->pitch = -90;
                camera1->yaw = 0;

                disableraytable();
                break;
            }
            case SM_FOLLOW1ST:
            {
                playerent *f = updatefollowplayer();
                //if(!f) { togglespect(); return; }//why turn off spectating - better to switch to SM_FLY
                if(!f){ player1->spectatemode = SM_FLY; recomputecamera(); return; }
                camera1 = f;
                break;
            }
            case SM_FOLLOW3RD:
            case SM_FOLLOW3RD_TRANSPARENT:
            {
                playerent *p = updatefollowplayer();
                //if(!p) { togglespect(); return; }//why turn off spectating - better to switch to SM_FLY
                if(!p){ player1->spectatemode = SM_FLY; recomputecamera(); return; }
                static physent followcam;
                static playerent *lastplayer;
                if(lastplayer != p || &followcam != camera1)
                {
                    followcam = *(physent *)p;
                    followcam.type = ENT_CAMERA;
                    followcam.reset();
                    followcam.roll = 0;
                    followcam.move = -1;
                    lastplayer = p;
                    camera1 = &followcam;
                }
                followcam.o = p->o;

                // move camera into the desired direction using physics to avoid getting stuck in map geometry
                if(player1->spectatemode == SM_FOLLOW3RD)
                {
                    followcam.vel.x = -(float)(cosf(RAD*(p->yaw-90)))*p->radius;
                    followcam.vel.y = -(float)(sinf(RAD*(p->yaw-90)))*p->radius;
                    followcam.vel.z = p->eyeheight;
                }
                else followcam.vel.z = p->eyeheight/6.0f;
                loopi(5) moveplayer(&followcam, 20, true, 5);
                followcam.vel.x = followcam.vel.y = followcam.vel.z = 0.0f;
                followcam.yaw = p->yaw;
                break;
            }

            default:
                resetcamera();
                break;
        }
    }
    else
    {
        resetcamera();
    }
}

void transplayer()
{
    glLoadIdentity();

    glRotatef(camera1->roll, 0, 0, 1);
    glRotatef(camera1->pitch, -1, 0, 0);
    glRotatef(camera1->yaw, 0, 1, 0);

    // move from RH to Z-up LH quake style worldspace
    glRotatef(-90, 1, 0, 0);
    glScalef(1, -1, 1);

    glTranslatef(-camera1->o.x, -camera1->o.y, -camera1->o.z);
}

glmatrixf clipmatrix;

void genclipmatrix(float a, float b, float c, float d)
{
    // transform the clip plane into camera space
    float clip[4];
    loopi(4) clip[i] = a*invmvmatrix[i*4 + 0] + b*invmvmatrix[i*4 + 1] + c*invmvmatrix[i*4 + 2] + d*invmvmatrix[i*4 + 3];

    float x = ((clip[0]<0 ? -1 : (clip[0]>0 ? 1 : 0)) + projmatrix[8]) / projmatrix[0],
          y = ((clip[1]<0 ? -1 : (clip[1]>0 ? 1 : 0)) + projmatrix[9]) / projmatrix[5],
          w = (1 + projmatrix[10]) / projmatrix[14],
          scale = 2 / (x*clip[0] + y*clip[1] - clip[2] + w*clip[3]);
    clipmatrix = projmatrix;
    clipmatrix[2] = clip[0]*scale;
    clipmatrix[6] = clip[1]*scale;
    clipmatrix[10] = clip[2]*scale + 1.0f;
    clipmatrix[14] = clip[3]*scale;
}

bool reflecting = false, refracting = false;
GLuint reflecttex = 0, refracttex = 0;
int reflectlastsize = 0;

VARP(reflectsize, 6, 8, 10);
VAR(reflectclip, 0, 3, 100);
#ifdef PS3
/* Water reflection is *off* by default on the console (W8-S1).
 *
 * The pass renders the whole scene a second time through a clip plane into
 * `reflecttex`, so it costs one extra world render at reflectsize/10 of the
 * window: on the RSX that measured ~47% of the frame time on ac_aqueous, for a
 * half-resolution mirror image compressed into the water's specular highlight.
 * It is also the single draw that makes the console drop below the point where
 * the frame rate is playable, and it is pure eye-candy.
 *
 * The var stays settable, so the pass can still be turned back on from the
 * console (`/waterreflect 1`) or a config, and the desktop/control build keeps
 * upstream's default of 1 -- the parity comparison for everything *else* in the
 * frame is taken with the reflection off on neither side, see
 * build-ps3-logs/w8s1/REPORT.md. */
VARP(waterreflect, 0, 0, 1);
#else
VARP(waterreflect, 0, 1, 1);
#endif
VARP(waterrefract, 0, 0, 1);
VAR(reflectscissor, 0, 1, 1);

void drawreflection(float hf, int w, int h, float changelod, bool refract)
{
    reflecting = true;
    refracting = refract;

    int size = 1<<reflectsize, sizelimit = min(hwtexsize, min(w, h));
    while(size > sizelimit) size /= 2;
    if(size!=reflectlastsize)
    {
        if(reflecttex) glDeleteTextures(1, &reflecttex);
        if(refracttex) glDeleteTextures(1, &refracttex);
        reflecttex = refracttex = 0;
    }
    if(!reflecttex || (waterrefract && !refracttex))
    {
        if(!reflecttex)
        {
            glGenTextures(1, &reflecttex);
            createtexture(reflecttex, size, size, NULL, 3, false, false, GL_RGB);
        }
        if(!refracttex)
        {
            glGenTextures(1, &refracttex);
            createtexture(refracttex, size, size, NULL, 3, false, false, GL_RGB);
        }
        reflectlastsize = size;
    }

    extern float wsx1, wsx2, wsy1, wsy2;
    int sx = 0, sy = 0, sw = size, sh = size;
    if(reflectscissor && (wsx1 > -1 || wsy1 > -1 || wsx1 < 1 || wsy1 < 1))
    {
        sx = int(floor((wsx1+1)*0.5f*size));
        sy = int(floor((wsy1+1)*0.5f*size));
        sw = int(ceil((wsx2+1)*0.5f*size)) - sx;
        sh = int(ceil((wsy2+1)*0.5f*size)) - sy;
    }
    glScissor(sx, sy, sw, sh);
    glEnable(GL_SCISSOR_TEST);

#ifdef PS3
    /* The water plane's on-screen rectangle came out empty, so the pass can
     * only produce pixels the water surface would never sample.  It is not
     * cheap: the whole world is submitted again into a 256x256 viewport --
     * measured on ac_desert (a map with no water at all) as `545 draws / 7994
     * verts` per frame with a 65x0 scissor, i.e. nothing kept, everything
     * paid for.  Skipping it leaves the same GL state the tail of this function
     * does, so callers cannot tell the difference. */
    if(sw <= 0 || sh <= 0)
    {
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, w, h);
        reflecting = refracting = false;
        return;
    }
#endif

    if(!refract) glCullFace(GL_BACK);
    glViewport(0, 0, size, size);
    glClear(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);

    resetcubes();

    render_world(camera1->o.x, camera1->o.y, refract ? camera1->o.z : hf, changelod,
            (int)camera1->yaw, (refract ? 1 : -1)*(int)camera1->pitch, dynfov(), fovy, size, size);

    setupstrips();

    glEnable(GL_TEXTURE_2D);

    glPushMatrix();
    if(!refract)
    {
        glTranslatef(0, 0, 2*hf);
        glScalef(1, 1, -1);
    }

    genclipmatrix(0, 0, -1, 0.1f*reflectclip+hf);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadMatrixf(clipmatrix.v);
    glMatrixMode(GL_MODELVIEW);

    renderstripssky();

    glPushMatrix();
    glLoadIdentity();
    glRotatef(camera1->pitch, -1, 0, 0);
    glRotatef(camera1->yaw,   0, 1, 0);
    glRotatef(90, 1, 0, 0);
    if(!refract) glScalef(1, 1, -1);
    glColor3f(1, 1, 1);
    glDisable(GL_FOG);
    glDepthFunc(GL_GREATER);
    if(!refracting) skyfloor = max(skyfloor, hf);
    draw_envbox(fog*4/3);
    glDepthFunc(GL_LESS);
    glEnable(GL_FOG);
    glPopMatrix();

    setuptmu(0, "T * P x 2");

    renderstrips();
    rendermapmodels();
    renderentities();
    renderclients();

    resettmu(0);

    render_particles(-1);

    if(refract) glLoadIdentity();
    glMatrixMode(GL_PROJECTION);
    extern int mtwater;
    if(refract && (!mtwater || maxtmus<2))
    {
        glLoadIdentity();
        glOrtho(0, 1, 0, 1, -1, 1);
        glDisable(GL_TEXTURE_2D);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4ubv(hdr.watercolor);
        glBegin(GL_TRIANGLE_STRIP);
        glVertex2f(0, 1);
        glVertex2f(1, 1);
        glVertex2f(0, 0);
        glVertex2f(1, 0);
        glEnd();
        glDisable(GL_BLEND);
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_DEPTH_TEST);
    }
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();

    if(!refract) glCullFace(GL_FRONT);
    glViewport(0, 0, w, h);

    glDisable(GL_SCISSOR_TEST);

    glBindTexture(GL_TEXTURE_2D, refract ? refracttex : reflecttex);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, sx, sy, sx, sy, sw, sh);

    glDisable(GL_TEXTURE_2D);

    reflecting = refracting = false;
}

bool minimap = false, minimapdirty = true;
int minimaplastsize = 0;
GLuint minimaptex = 0;

vector<zone> zones;

void renderzones(float z)
{
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_TEXTURE_2D);
    loopv(zones)
    {
        glColor4f(((zones[i].color>>16)&0xFF)/255.0f, ((zones[i].color>>8)&0xFF)/255.0f, (zones[i].color&0xFF)/255.0f, 0.3f);
        glBegin(GL_QUADS);
        glVertex3f(zones[i].x1, zones[i].y1, z);
        glVertex3f(zones[i].x2, zones[i].y1, z);
        glVertex3f(zones[i].x2, zones[i].y2, z);
        glVertex3f(zones[i].x1, zones[i].y2, z);
        glEnd();
    }
    glDisable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
}

void clearminimap()
{
    minimapdirty = true;
}

COMMAND(clearminimap, "");
VARFP(minimapres, 7, 9, 10, clearminimap());

void drawminimap(int w, int h)
{
    if(!minimapdirty) return;
    int size = 1<<minimapres, sizelimit = min(hwtexsize, min(w, h));
    while(size > sizelimit) size /= 2;
    if(size!=minimaplastsize && minimaptex)
    {
        glDeleteTextures(1, &minimaptex);
        minimaptex = 0;
    }
    if(!minimaptex)
    {
        glGenTextures(1, &minimaptex);
        createtexture(minimaptex, size, size, NULL, 3, false, false, GL_RGB);
        minimaplastsize = size;
    }
    minimap = true;
    disableraytable();
    physent *oldcam = camera1;
    physent minicam;
    camera1 = &minicam;
    camera1->type = ENT_CAMERA;
    camera1->o.x = clmapdims.xm;
    camera1->o.y = clmapdims.ym;

    float gdim = max(clmapdims.xspan, clmapdims.yspan);

    if(gdim < 1) gdim = ssize/2.0f;
    camera1->o.z = clmapdims.maxceil + 1;
    camera1->pitch = -90;
    camera1->yaw = 0;

    float orthd = gdim/2.0f;
    glViewport(0, 0, size, size);

    glClearDepth(0.0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-orthd, orthd, -orthd, orthd, 0, (clmapdims.maxceil - clmapdims.minfloor) + 2); // depth of map +2 covered
    glScalef(1, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glCullFace(GL_BACK);
    glDisable(GL_FOG);
    glEnable(GL_TEXTURE_2D);
    transplayer();
    resetcubes();
    render_world(camera1->o.x, camera1->o.y, camera1->o.z, 1.0f,
            (int)camera1->yaw, (int)camera1->pitch, 90.0f, 90.0f, size, size);
    setupstrips();
    setuptmu(0, "T * P x 2");
    glDepthFunc(GL_ALWAYS);
    renderstrips();
    glDepthFunc(GL_LESS);
    rendermapmodels();
    renderzones(clmapdims.maxceil);
    resettmu(0);
    float hf = waterlevel - 0.3f;
    renderwater(hf, 0, 0);

    //draw a black border to prevent the minimap texture edges from bleeding in radarview
    GLfloat prevLineWidth;
    glGetFloatv(GL_LINE_WIDTH, &prevLineWidth);
    glDisable(GL_BLEND);
    glColor3f(0, 0, 0);
    glLineWidth(2.0f);
    glBegin(GL_LINE_LOOP);
        glVertex3f(clmapdims.x1 + 0.02f,                   clmapdims.y1 + 0.02f,                   clmapdims.maxceil);
        glVertex3f(clmapdims.x1 + clmapdims.xspan - 0.02f, clmapdims.y1 + 0.02f,                   clmapdims.maxceil);
        glVertex3f(clmapdims.x1 + clmapdims.xspan - 0.02f, clmapdims.y1 + clmapdims.yspan - 0.02f, clmapdims.maxceil);
        glVertex3f(clmapdims.x1 + 0.02f,                   clmapdims.y1 + clmapdims.yspan - 0.02f, clmapdims.maxceil);
    glEnd();
    glLineWidth(prevLineWidth);
    glEnable(GL_BLEND);

    camera1 = oldcam;
    minimap = false;
    glBindTexture(GL_TEXTURE_2D, minimaptex);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, size, size);
    minimapdirty = false;
    glCullFace(GL_FRONT);
    glEnable(GL_FOG);
    glDisable(GL_TEXTURE_2D);
    glViewport(0, 0, w, h);
    glClearDepth(1.0);
}

void cleanupgl()
{
    if(reflecttex) glDeleteTextures(1, &reflecttex);
    if(refracttex) glDeleteTextures(1, &refracttex);
    if(minimaptex) glDeleteTextures(1, &minimaptex);
    reflecttex = refracttex = minimaptex = 0;
    minimapdirty = true;
}

void drawzone(int *x1, int *x2, int *y1, int *y2, int *color)
{
    zone &newzone = zones.add();
    newzone.x1 = *x1; newzone.x2 = *x2;
    newzone.y1 = *y1; newzone.y2 = *y2;
    newzone.color = *color ? *color : 0x00FF00;
    clearminimap();
}
COMMAND(drawzone, "iiiii");

void resetzones()
{
    zones.shrink(0);
}
COMMAND(resetzones, "");

int xtraverts;

VARP(hudgun, 0, 1, 1);
VARP(specthudgun, 0, 1, 1);

void setperspective(float fovy, float aspect, float nearplane, float farplane)
{
    GLdouble ydist = nearplane * tan(fovy/2*RAD), xdist = ydist * aspect;
    if(player1->isspectating() && player1->spectatemode == SM_OVERVIEW)
    {
        int gdim = max(clmapdims.xspan, clmapdims.yspan);
        if(!gdim) gdim = ssize/2;
        int orthd = 2 + gdim/2;
        glOrtho(-orthd, orthd, -orthd, orthd, 0, (clmapdims.maxceil - clmapdims.minfloor) + 2); // depth of map +2 covered
    }
    else
    {
        glFrustum(-xdist, xdist, -ydist, ydist, nearplane, farplane);
    }
}

void sethudgunperspective(bool on)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    if(on)
    {
        glScalef(1, 1, 0.5f); // fix hudugns colliding with map geometry
        setperspective(75.0f, aspect, 0.3f, farplane); // y fov fixed at 75 degrees
    }
    else setperspective(fovy, aspect, 0.15f, farplane);
    glMatrixMode(GL_MODELVIEW);
}

void drawhudgun()
{
    sethudgunperspective(true);
    
    if(hudgun && (specthudgun || !player1->isspectating()) && camera1->type==ENT_PLAYER)
    {
        playerent *p = (playerent *)camera1;
        if(p->state==CS_ALIVE) p->weaponsel->renderhudmodel();
    }
    rendermenumdl();

    sethudgunperspective(false);
}

bool outsidemap(physent *pl)
{
    if(pl->o.x < 0 || pl->o.x >= ssize || pl->o.y <0 || pl->o.y > ssize) return true;
    sqr *s = S((int)pl->o.x, (int)pl->o.y);
    return SOLID(s)
        || pl->o.z < s->floor - (s->type==FHF ? s->vdelta/4 : 0)
        || pl->o.z > s->ceil  + (s->type==CHF ? s->vdelta/4 : 0);
}

float cursordepth = 0.9f;
glmatrixf mvmatrix, projmatrix, mvpmatrix, invmvmatrix, invmvpmatrix;
vec worldpos, camdir, camup, camright;

void readmatrices()
{
    glGetFloatv(GL_MODELVIEW_MATRIX, mvmatrix.v);
    glGetFloatv(GL_PROJECTION_MATRIX, projmatrix.v);
    camright = vec(mvmatrix[0], mvmatrix[4], mvmatrix[8]);
    camup = vec(mvmatrix[1], mvmatrix[5], mvmatrix[9]);
    camdir = vec(-mvmatrix[2], -mvmatrix[6], -mvmatrix[10]);

    mvpmatrix.mul(projmatrix, mvmatrix);
    invmvmatrix.invert(mvmatrix);
    invmvpmatrix.invert(mvpmatrix);
}

// stupid function to cater to stupid ATI linux drivers that return incorrect depth values

float depthcorrect(float d)
{
    return (d<=1/256.0f) ? d*256 : d;
}

// find out the 3d target of the crosshair in the world easily and very accurately.
// sadly many very old cards and drivers appear to fuck up on glReadPixels() and give false
// coordinates, making shooting and such impossible.
// also hits map entities which is unwanted.
// could be replaced by a more acurate version of monster.cpp los() if needed

void readdepth(int w, int h, vec &pos)
{
#ifdef PS3
    // ps3gl has no depth readback: its glReadPixels() converts the RSX colour
    // buffer (GL_RGB/GL_UNSIGNED_BYTE) and logs a warning plus returns for every
    // other format.  Keeping the call would write one TTY line per frame and
    // leave `cursordepth` at its initial 0.9, so every hit test built on
    // `worldpos` (weapon.cpp:377/1048, world.cpp:185, clientgame.cpp:685) would
    // aim 0.9 units in front of the camera.  Instead, walk the map along the
    // view ray: `camdir` is the unit view direction read back from the modelview
    // matrix in readmatrices(), and intersectgeometry() shortens the segment to
    // the first surface -- the same target point the depth readback produced,
    // and the replacement the comment above recommends for drivers that break
    // glReadPixels().
    (void)w; (void)h;
    pos = vec(camdir).mul(float(farplane)).add(camera1->o);
    intersectgeometry(camera1->o, pos);
#else
    glReadPixels(w/2, h/2, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &cursordepth);
    vec screen(0, 0, depthcorrect(cursordepth)*2 - 1);
    vec4 world;
    invmvpmatrix.transform(screen, world);
    pos = vec(world.x, world.y, world.z).div(world.w);
    intersectgeometry(camera1->o, pos);
#endif
}

VARP(ignoreoverride_nowaterreflect, 0, 0, 1);
VARP(ignoreoverride_nostencilshadows, 0, 0, 1);

int effective_stencilshadow = 0;

#ifdef PS3
/* ------------------------------------------------------------------------- */
/* frame-time budget (W6-C)                                                   */
/* ------------------------------------------------------------------------- */
/* One TTY/log line every 120 rendered frames:
 *
 *   [ps3perf] 120 frames: frame avg 33.45 ms (29.9 fps, min 28 max 61), draw avg 9.87 ms (max 14.20)
 *
 * `frame` is the wall time between two gl_drawframe() calls, i.e. what main.cpp
 * passes in as `elapsed`; `draw` is the PPU time spent inside gl_drawframe().
 * The RSX is asynchronous, so `draw` is command building and the difference up
 * to `frame` is vsync, RSX drain, network and audio.  Compile it away with
 * -DPS3_FRAMESTATS=0 (build/config-client.mk) or by editing the default below. */
#ifndef PS3_FRAMESTATS
    #define PS3_FRAMESTATS 1
#endif

#if PS3_FRAMESTATS
#define PS3PERF_FRAMES 120
static int ps3perf_frames = 0, ps3perf_framemin = 1 << 30, ps3perf_framemax = 0;
static float ps3perf_framesum = 0.0f, ps3perf_drawsum = 0.0f, ps3perf_drawmax = 0.0f;

static void ps3perf_frame(int elapsed, float drawms)
{
    ps3perf_frames++;
    ps3perf_framesum += (float)elapsed;
    if(elapsed < ps3perf_framemin) ps3perf_framemin = elapsed;
    if(elapsed > ps3perf_framemax) ps3perf_framemax = elapsed;
    ps3perf_drawsum += drawms;
    if(drawms > ps3perf_drawmax) ps3perf_drawmax = drawms;
    if(ps3perf_frames < PS3PERF_FRAMES) return;

    float framems = ps3perf_framesum / ps3perf_frames, drawms_avg = ps3perf_drawsum / ps3perf_frames;
    acps3_log("[ps3perf] %d frames: frame avg %.2f ms (%.1f fps, min %d max %d), draw avg %.2f ms (max %.2f)\n",
        ps3perf_frames, framems, framems > 0.0f ? 1000.0f / framems : 0.0f,
        ps3perf_framemin, ps3perf_framemax, drawms_avg, ps3perf_drawmax);
    ps3perf_frames = 0;
    ps3perf_framesum = ps3perf_drawsum = ps3perf_drawmax = 0.0f;
    ps3perf_framemin = 1 << 30;
    ps3perf_framemax = 0;
}
#endif
#endif

/* ======================================================================== */
/* W8-M frame probes -- these two build for the host as well as the console  */
/* ======================================================================== */
/* The host client renders the same frame through real GL, so it is the
 * control: the same line printed there says what the console's numbers *should*
 * be.  That is the comparison W8-L could not make (its probe read the stored
 * MVP diagonal, and `mv[5] = sin(pitch)*cos(yaw)` is legitimately 0 for a level
 * camera -- see build-ps3-logs/w8m/REPORT.md §2).  The rest of this section,
 * below, is console-only. */
/* `ps3glprobe` bits: 1 clear-colour probe, 2 known-colour overlay, 4 matrix
 * dump (host + console), 8 HUD census, 16 frame grid + texture bindings. */
VAR(ps3glprobe, 0, 0, 63);

#ifdef PS3
#define W8M_LOG acps3_log
#else
#define W8M_LOG printf
#endif

/* --- the matrices the world pass really hands the renderer (W8-M) ----------
 *
 *   [ps3mx] frame 12 1280x720 pitch -3.0 yaw 137.0 eye 512.3 612.7 8.1
 *   [ps3mx]   proj 1.00000 1.77778 ... | vp 0 0 1280 720
 *   [ps3mx]   mv <16 floats, column-major as GL stores them>
 *   [ps3mx]   rows 1.000000 1.000000 1.000000 | det -1.000000
 *
 * `rows` are the lengths of the three model-view basis rows: a rigid view
 * matrix has three unit rows and |det| = 1 (the sign is negative because
 * transplayer() ends in glScalef(1,-1,1)).  A collapsed stack prints 0/0/1.
 * ps3glprobe 4 turns it on; 12 frames per run is plenty. */
static void ps3gl_matrix_probe(int w, int h)
{
    static int frames = 0;
    GLfloat mv[16], pj[16];
    GLint vp[4];
    float r0 = 0.0f, r1 = 0.0f, r2 = 0.0f, det;
    int i;

    if(!(ps3glprobe & 4) || frames >= 12) return;
    frames++;

    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glGetFloatv(GL_PROJECTION_MATRIX, pj);
    glGetIntegerv(GL_VIEWPORT, vp);

    for(i = 0; i < 3; i++)
    {
        r0 += mv[i] * mv[i];
        r1 += mv[4 + i] * mv[4 + i];
        r2 += mv[8 + i] * mv[8 + i];
    }
    r0 = sqrtf(r0); r1 = sqrtf(r1); r2 = sqrtf(r2);
    det = mv[0] * (mv[5] * mv[10] - mv[6] * mv[9])
        - mv[4] * (mv[1] * mv[10] - mv[2] * mv[9])
        + mv[8] * (mv[1] * mv[6]  - mv[2] * mv[5]);

    W8M_LOG("[ps3mx] frame %d %dx%d pitch %.1f yaw %.1f eye %.1f %.1f %.1f\n",
            frames, w, h, camera1->pitch, camera1->yaw,
            camera1->o.x, camera1->o.y, camera1->o.z);
    W8M_LOG("[ps3mx]   proj %.5f %.5f %.5f %.5f %.5f %.5f | vp %d %d %d %d\n",
            pj[0], pj[5], pj[10], pj[11], pj[14], pj[15],
            (int)vp[0], (int)vp[1], (int)vp[2], (int)vp[3]);
    W8M_LOG("[ps3mx]   mv %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f "
            "%.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f\n",
            mv[0], mv[1], mv[2], mv[3], mv[4], mv[5], mv[6], mv[7],
            mv[8], mv[9], mv[10], mv[11], mv[12], mv[13], mv[14], mv[15]);
    W8M_LOG("[ps3mx]   rows %.6f %.6f %.6f | det %.6f\n", r0, r1, r2, det);
}

/* --- how far does the frame's own CLEAR reach? (W8-M) ---------------------
 *
 * `ps3glprobe 1` clears to red and returns, which answers "is the clear colour
 * right" but not "how much of the surface it covered" -- and it clears *before*
 * the frame's own clear, so anything it paints is cleared over anyway.
 *
 * `ps3glclearprobe 1` replaces the frame's own clear colour with pure red and
 * lets the frame render normally, so the dump becomes a diagram:
 *   red   = the clear reached this pixel and no geometry covered it
 *   scene = geometry (world, sky, HUD)
 *   black = the surface was never written -- neither cleared nor drawn
 * Bit 2 adds a second clear at the very end of the frame, in green: if that one
 * lands the whole clear path works end-to-end and everything under it was really
 * drawn.  Measured: build-ps3-logs/w8m/REPORT.md §2. */
/* --- where do the world's vertices land in clip space? (W8-M) --------------
 *
 * The renderer hands the RSX ~10 000 array draws a frame and the frame stays the
 * clear colour, while the matrix stacks and the viewport are provably correct
 * (ps3gl_matrix_probe, and the shim's own `world mvp` line).  That leaves two
 * possibilities, and they are one measurement apart: the vertices are off
 * screen (a transform problem) or they are on screen and the rasteriser drops
 * them (an attribute/state problem).  So transform the world's own vertex array
 * on the CPU with AC's own proj*mv and count how many land inside the clip
 * volume:
 *
 *   [ps3ndc] frame 12: 9059 verts, w<=0 0, inside 8731 (96.4%), ndc x -1.02..1.00
 *           y -1.00..0.97 z -0.99..0.99 | first v (512.0 512.0 8.5) -> (0.12 -0.31 0.98)
 *
 * `inside` near 0 means the transform the client believes it is drawing with
 * puts the map nowhere near the screen.  `inside` near 100% with a blank frame
 * means the geometry reaches the RSX and cannot be rasterised there.
 *
 * ps3glprobe 32; printed for the first 6 frames of a run. */
static void ps3gl_ndc_probe(int w, int h)
{
    extern vector<vertex> verts;
    extern glmatrixf mvmatrix, projmatrix;
    static int frames = 0;
    glmatrixf mvp;
    int i, n, inside = 0, behind = 0, nan = 0;
    float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    float fndc[3] = { 0, 0, 0 };
    const vertex *fv;

    if(!(ps3glprobe & 32) || frames >= 6) return;
    frames++;

    n = verts.length();
    if(n <= 0) return;
    mvp.mul(projmatrix, mvmatrix);
    fv = verts.getbuf();

    for(i = 0; i < n; i++)
    {
        const vertex &p = fv[i];
        float cx = mvp.v[0] * p.x + mvp.v[4] * p.y + mvp.v[8] * p.z + mvp.v[12],
              cy = mvp.v[1] * p.x + mvp.v[5] * p.y + mvp.v[9] * p.z + mvp.v[13],
              cz = mvp.v[2] * p.x + mvp.v[6] * p.y + mvp.v[10] * p.z + mvp.v[14],
              cw = mvp.v[3] * p.x + mvp.v[7] * p.y + mvp.v[11] * p.z + mvp.v[15];
        float ndc[3];
        int a, ok = 1;

        if(cx != cx || cy != cy || cz != cz || cw != cw) { nan++; continue; }
        if(cw <= 0.0f) { behind++; continue; }
        ndc[0] = cx / cw; ndc[1] = cy / cw; ndc[2] = cz / cw;
        for(a = 0; a < 3; a++)
        {
            if(ndc[a] < mn[a]) mn[a] = ndc[a];
            if(ndc[a] > mx[a]) mx[a] = ndc[a];
            if(ndc[a] < -1.0f || ndc[a] > 1.0f) ok = 0;
        }
        if(ok) inside++;
        if(i == 0) { fndc[0] = ndc[0]; fndc[1] = ndc[1]; fndc[2] = ndc[2]; }
    }

    W8M_LOG("[ps3ndc] frame %d %dx%d: %d verts, w<=0 %d, nan %d, inside %d (%.1f%%), "
            "ndc x %.2f..%.2f y %.2f..%.2f z %.2f..%.2f | first v (%.1f %.1f %.1f) -> "
            "(%.2f %.2f %.2f)\n",
            frames, w, h, n, behind, nan, inside,
            n ? 100.0 * (double)inside / (double)n : 0.0,
            mn[0], mx[0], mn[1], mx[1], mn[2], mx[2],
            fv[0].x, fv[0].y, fv[0].z, fndc[0], fndc[1], fndc[2]);
}

VARP(ps3glclearprobe, 0, 0, 3);

/* ---- fog probe (W8-S1 diagnostics) --------------------------------------
 *
 * `fog` and `fogcolour` are set by the *map*, not by the user: every official
 * map carries an embedded config (worldio.cpp MHF_AUTOMAPCONFIG) that runs at
 * load time, after autoexec.cfg and after clientgame.cpp's setvar(), and it
 * pins them (ac_desert pins `fog 1024`, i.e. start 136 / end 1024 world units).
 * Nothing a startup script can write reaches those two variables afterwards,
 * and there is no input on a headless RPCS3 run to type into the console.
 *
 * This probe therefore forces the values from inside the frame, which is how
 * the existing ps3glprobe / ps3glclearprobe legs answer their questions too:
 *
 *   ps3glfogprobe 1   fog 64 (start 16 / end 64) and fogcolour 0x00FF00
 *   ps3glfogprobe 2   the same range, but every fogged fragment program draws
 *                     the fog factor itself -- (f, f, 1-f): a dump that is
 *                     uniformly blue means f == 0 everywhere, a red-to-blue
 *                     ramp means the ramp is live and only its placement can be
 *                     argued about.
 *   ps3glfogprobe 3   the same range, but the programs draw the raw varyings:
 *                     red = enabled, green = start/64, blue = eye distance/50.
 *                     This is the leg that separates "the fog constants never
 *                     reached the RSX" (red 0, green ~0 = the baked row) from
 *                     "the varyings were dropped" (the whole frame black).
 *                     See ps3gl_fog_probe() in src/ps3gl.
 *
 * A green fog colour makes the answer unambiguous in a single dump: the clear
 * colour turns green (GL_FOG_COLOR reached glClearColor), and *distant*
 * geometry turns green while near geometry keeps its own colour (the fragment
 * program is lerping toward it).  If only the background changes, or nothing
 * does, the fog path is not live.  Off by default; nothing in a normal run
 * changes.  The colour is white in mode 2 so the fog-factor readout is not
 * pre-tinted by a lerp toward green. */
VARP(ps3glfogprobe, 0, 0, 3);

#ifdef PS3
/* ---- known-colour probe (W8-G2 diagnostics) -----------------------------
 *
 * The frame dump reads the RSX colour buffer straight out of RSX memory, and
 * the emulator's window is fed from the same bytes, so a dump cannot tell "the
 * readback swaps channels" from "the renderer writes swapped channels" on its
 * own.  This probe breaks the tie with geometry whose colour is chosen here,
 * not by AC, and lays it out at fixed screen positions so a dumped PNG can be
 * read numerically:
 *
 *   ps3glprobe 1   clear the frame to pure red through glClearColor() and draw
 *                  nothing else -- the clear-colour leg on its own.
 *   ps3glprobe 2   draw the probe over the finished frame (scene + HUD stay
 *                  visible):
 *                    y  20..140  eight solid bars, red/green/blue/white with
 *                                GL_CULL_FACE off, then red/green with it on in
 *                                AC's HUD winding, then red/green in the
 *                                opposite winding.  Tests the immediate-mode
 *                                vertex colour path and whether the HUD's
 *                                winding survives culling.
 *                    y 160..280  a 4x1 RGBA texture (red, green, blue, white)
 *                                stretched over four blocks with a white vertex
 *                                colour.  Tests the texture upload + sampler
 *                                path, which is what every world surface uses.
 *                    y 300..460  AC's own draw_text() on a black backdrop --
 *                                the same call the HUD, console and scoreboard
 *                                make.
 *                  Read the block centres out of the dump: virtual 640x480 maps
 *                  to the frame, so bar i is at x = (i + 0.5) * w / 10,
 *                  y = 0.17h, texel i at x = (i + 0.5) * w / 4, y = 0.46h, the
 *                  text occupies y = 0.62h..0.96h on the left, and the 1x1
 *                  single-texel leg (16,32,64,255) is at x = 0.16w,
 *                  y = 0.68h -- drawn last, on top of the text backdrop, so a
 *                  dump can read one texel with no columns, mips or filtering
 *                  in the way (W8-O).
 *   ps3glprobe 3   both of the above.
 *
 * Off by default; it draws nothing unless the cvar is non-zero.  Measured
 * results and what they ruled in/out: docs/renderer-integration.md §14. */

/* --- does gl_drawhud() put anything on the screen? -----------------------
 *
 * The HUD is drawn before the probe's own geometry, so the dump cannot say
 * whether it contributed anything.  Measure it: read the whole colour buffer
 * immediately before and immediately after gl_drawhud(), and log how many
 * pixels changed, how many are bright, and how many batches the shim submitted
 * for each call.  "HUD draws nothing" then separates cleanly into
 *   - no new batches   -> AC's HUD code took an early exit, or
 *   - new batches, no changed pixels -> the geometry is submitted and lost in
 *     the shim (cull / blend / depth / texture), which is a ps3gl bug.
 * Probe bit 8. */
static void ps3gl_probe_hud_scan(int pass)
{
    static uchar *frame[2] = { NULL, NULL };
    const ps3gl_stats_t *st;
    uint32_t w = (uint32_t)ps3gl.screen_w, h = (uint32_t)ps3gl.screen_h;
    uint32_t n, i;
    int bright = 0;
    uchar *buf;

    if(!w || !h) { acps3_log("[ps3glprobe] hud scan: no screen size\n"); return; }
    if(!frame[pass])
    {
        frame[pass] = (uchar *)malloc((size_t)w * h * 3);
        if(!frame[pass]) { acps3_log("[ps3glprobe] hud scan: no buffer\n"); return; }
    }
    buf = frame[pass];
    glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGB, GL_UNSIGNED_BYTE, buf);

    n = w * h;
    for(i = 0; i < n; i++)
        if(buf[i * 3] > 200 || buf[i * 3 + 1] > 200 || buf[i * 3 + 2] > 200) bright++;

    st = ps3gl_stats();
    if(pass == 0)
    {
        acps3_log("[ps3glprobe] hud pre : bright %d/%u, draws %u verts %u, player %d\n",
                  bright, n, (unsigned)st->array_draws, (unsigned)st->verts,
                  player1 ? (int)player1->state : -1);
        return;
    }

    {
        uint32_t changed = 0, changed_bright = 0;
        int pre_bright = 0;
        int x0 = (int)w, y0 = (int)h, x1 = -1, y1 = -1;
        int GW = 8, GH = 5;
        int cell[8 * 5];
        int cx, cy;

        for(cx = 0; cx < GW * GH; cx++) cell[cx] = 0;

        for(i = 0; i < n; i++)
        {
            int x = (int)(i % w), y = (int)(i / w);
            int is_bright = buf[i * 3] > 200 || buf[i * 3 + 1] > 200 ||
                            buf[i * 3 + 2] > 200;

            if(frame[0][i * 3] > 200 || frame[0][i * 3 + 1] > 200 ||
               frame[0][i * 3 + 2] > 200) pre_bright++;
            if(frame[0][i * 3] != buf[i * 3] ||
               frame[0][i * 3 + 1] != buf[i * 3 + 1] ||
               frame[0][i * 3 + 2] != buf[i * 3 + 2])
            {
                changed++;
                if(is_bright) changed_bright++;
                if(x < x0) x0 = x;
                if(x > x1) x1 = x;
                if(y < y0) y0 = y;
                if(y > y1) y1 = y;
                cx = x * GW / (int)w; if(cx >= GW) cx = GW - 1;
                cy = y * GH / (int)h; if(cy >= GH) cy = GH - 1;
                cell[cy * GW + cx]++;
            }
        }
        acps3_log("[ps3glprobe] hud post: bright %d/%u (pre %d), changed %u/%u "
                  "(%u bright), draws %u verts %u, player %d\n",
                  bright, n, pre_bright, changed, n, changed_bright,
                  (unsigned)st->array_draws, (unsigned)st->verts,
                  player1 ? (int)player1->state : -1);
        /* The *shape* of what the HUD changed (W8-O): a HUD drawn twice at two
         * scales shows two clusters, one drawn at half size shows a box half the
         * surface, one drawn but invisible shows changed pixels with none bright.
         * Rows print top->bottom; each cell is a % of its own area. */
        acps3_log("[ps3glprobe] hud bbox: x %d..%d y %d..%d of %ux%u, virt %dx%d, "
                  "rows top->bottom\n",
                  x0, x1, y0, y1, w, h, (int)VIRTW, (int)VIRTH);
        for(cy = GH - 1; cy >= 0; cy--)
        {
            char row[8 * 4 + 8];
            int k = 0;
            for(cx = 0; cx < GW; cx++)
            {
                int cw = (int)(w * (uint32_t)(cx + 1) / GW) - (int)(w * (uint32_t)cx / GW);
                int ch = (int)(h * (uint32_t)(cy + 1) / GH) - (int)(h * (uint32_t)cy / GH);
                int total = cw * ch;
                int pct = total ? (100 * cell[cy * GW + cx] + total / 2) / total : 0;
                row[k++] = pct >= 100 ? '#' : pct >= 60 ? '*' : pct >= 25 ? '+' :
                           pct >= 10 ? ':' : pct > 0 ? '.' : ' ';
            }
            row[k] = 0;
            acps3_log("[ps3glprobe] hud |%s|\n", row);
        }
    }
}

/* --- what the frame really contains, read back in the guest (W8-K) --------
 *
 * The dump (ps3shot) and this probe read the same colour buffer through the
 * same path (ps3video.c:PS3_RSX_GetColorBuffer -> glReadPixels), but at
 * different moments: the dump after ps3video_present(), this one mid-frame.
 * When the PNG and the frame disagree, one of those two moments is the bug, so
 * print the frame as numbers at both places and compare:
 *
 *   ps3glprobe 16   one line before the HUD (end of the world pass) and one at
 *                   the end of the frame: non-black share plus an 8x5 grid of
 *                   block-mean luminance, rows top-down like the PNG, so
 *                   "world in the bottom-left corner" is a number and not an
 *                   eyeball.  Capped at 8 lines per position.
 *
 * GL rows run bottom-up, so grid row 0 (printed first) is the TOP of the frame. */
static int luma3(uchar r, uchar g, uchar b) { return (r * 77 + g * 150 + b * 29) >> 8; }

/* --- where the sampler actually reads (W8-K) ------------------------------
 *
 * A texture that samples the wrong bytes shows up as a wrong colour on screen
 * and nothing else, so print the binding itself: which GL texture each texture
 * unit has bound, where its texel block lives in RSX memory, and where the
 * vertex ring sits.  An offset that falls inside the ring, or inside a display
 * surface, is the whole story.
 *
 * Printed with the grid probe (ps3glprobe 16), once. */
static void ps3gl_dump_tex_bindings(void)
{
    static int done = 0;
    int i;
    char line[256];
    size_t used;

    /* Sample the first three frames in which the array (world) path actually
     * submitted something: a binding dump from a frame with no world draws
     * answers nothing. */
    if(done >= 3) return;
    if(!ps3gl.stats.array_draws) return;
    done++;

    acps3_log("[ps3gltex] frame %u: array_draws %u verts %u, program '%s', "
              "overbright_in_shader %d, active_tmu %d, ring 0x%x+%u (seg %u B)\n",
              (unsigned)ps3gl.stats.frame, (unsigned)ps3gl.stats.array_draws,
              (unsigned)ps3gl.stats.verts,
              ps3gl.shader_name ? ps3gl.shader_name : "(none)",
              ps3gl.overbright_in_shader, ps3gl.active_tmu,
              (unsigned)ps3gl.vring.base_off,
              (unsigned)(ps3gl.vring.seg_capacity * PS3GL_VRING_SEGMENTS),
              (unsigned)ps3gl.vring.seg_capacity);
    for(i = 0; i < PS3GL_MAX_TMUS; i++)
    {
        const ps3gl_tmu_t *tmu = &ps3gl.tmu[i];
        const ps3gl_texture_t *t = tmu->bound;
        if(!t)
        {
            acps3_log("[ps3gltex] tmu%d: %s, no texture bound\n", i,
                      tmu->enabled ? "enabled" : "disabled");
            continue;
        }
        used = (size_t)snprintf(line, sizeof(line),
                                "[ps3gltex] tmu%d: %s tex %d %ux%u lv%u a%u off 0x%x "
                                "pitch %u fmt 0x%x min %u mag %u",
                                i, tmu->enabled ? "enabled" : "disabled",
                                t->glname, (unsigned)t->width, (unsigned)t->height,
                                (unsigned)t->num_levels, (unsigned)t->has_alpha,
                                (unsigned)t->offset, (unsigned)t->gcm_tex.pitch,
                                (unsigned)t->gcm_tex.format,
                                (unsigned)t->min_filter, (unsigned)t->mag_filter);
        acps3_log("%s\n", line);
    }
}

static void ps3gl_probe_grid(const char *tag)
{
    static uchar *buf = NULL;
    static int reported = 0;
    uint32_t w = (uint32_t)ps3gl.screen_w, h = (uint32_t)ps3gl.screen_h;
    uint32_t x, y, n, nonblack = 0;
    int gy, gx;
    char line[320];
    size_t used;

    if(!w || !h || reported >= 8) return;
    /* W8-M: sample the frame the parity harness measures, not the one during
     * the map load.  Full-frame glReadPixels twice per frame is also heavy
     * enough to change what the frame contains, so this probe is diagnostic
     * only -- never leave it on in a measurement run. */
    if(ps3gl_stats()->frame < 90) return;
    ps3gl_dump_tex_bindings();
    if(!buf)
    {
        buf = (uchar *)malloc((size_t)w * h * 3);
        if(!buf) { acps3_log("[ps3glgrid] %s: no buffer\n", tag); return; }
    }
    glReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGB, GL_UNSIGNED_BYTE, buf);
    reported++;

    n = w * h;
    for(uint32_t i = 0; i < n; i++)
        if(luma3(buf[i * 3], buf[i * 3 + 1], buf[i * 3 + 2]) >= 8) nonblack++;

    used = (size_t)snprintf(line, sizeof(line),
                            "[ps3glgrid] %s frame %u: nonblack %.1f%%  grid:",
                            tag, (unsigned)ps3gl_stats()->frame,
                            100.0 * nonblack / (double)n);
    /* 8x5 blocks, top row first, so the print matches the PNG's orientation. */
    for(gy = 4; gy >= 0; gy--)
    {
        used += (size_t)snprintf(line + used, sizeof(line) - used, " |");
        for(gx = 0; gx < 8; gx++)
        {
            uint32_t x0 = (uint32_t)gx * w / 8u, x1 = (uint32_t)(gx + 1) * w / 8u;
            uint32_t y0 = (uint32_t)gy * h / 5u, y1 = (uint32_t)(gy + 1) * h / 5u;
            double sum = 0;
            uint32_t cnt = 0;
            for(y = y0; y < y1; y++)
                for(x = x0; x < x1; x++)
                {
                    uint32_t i = (y * w + x) * 3u;
                    sum += luma3(buf[i], buf[i + 1], buf[i + 2]);
                    cnt++;
                }
            used += (size_t)snprintf(line + used, sizeof(line) - used, " %3d",
                                     cnt ? (int)(sum / cnt) : 0);
            if(used + 32 >= sizeof(line)) break;
        }
    }
    acps3_log("%s\n", line);
}

static void ps3gl_probe_overlay()
{
    /* bar:  colour         alpha cull  reversed winding */
    struct { int r, g, b, a, cull, rev; } bars[10] = {
        { 255,   0,   0, 255, 0, 0 },   /* 0  red                      */
        {   0, 255,   0, 255, 0, 0 },   /* 1  green                    */
        {   0,   0, 255, 255, 0, 0 },   /* 2  blue                     */
        { 255, 255, 255, 255, 0, 0 },   /* 3  white                    */
        { 255,   0,   0, 255, 1, 0 },   /* 4  red, cull on, AC winding */
        {   0, 255,   0, 255, 1, 0 },   /* 5  green, cull on, AC wind. */
        { 255,   0,   0, 255, 1, 1 },   /* 6  red, cull on, reversed   */
        {   0, 255,   0, 255, 1, 1 },   /* 7  green, cull on, reversed */
        { 255,   0,   0, 255, 0, 0 },   /* 8  red, BLEND on, alpha 255 */
        { 255,   0,   0, 128, 0, 0 }    /* 9  red, BLEND on, alpha 128 */
    };
    /* A 64x64 power-of-two RGBA texture with four 16x64 columns -- the same
     * shape as every AC texture the world pass uploads, so a failure here is a
     * statement about the real texture path and not about an odd size. */
    static uchar texels[64 * 64 * 4];
    static int texels_ready = 0;
    static GLuint probe_tex = 0;
    int i;

    glDisable(GL_FOG);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 640, 480, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    /* --- vertex colour leg ------------------------------------------------ */
    glDisable(GL_TEXTURE_2D);
    for(i = 0; i < 10; i++)
    {
        float x0 = 640.0f * i / 10.0f, x1 = 640.0f * (i + 1) / 10.0f;
        if(bars[i].cull) glEnable(GL_CULL_FACE);
        else             glDisable(GL_CULL_FACE);
        /* Bars 8 and 9 exercise the blend state AC's HUD and text depend on:
         * SRC_ALPHA / ONE_MINUS_SRC_ALPHA, first fully opaque, then 50 %. */
        if(i >= 8)
        {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        else glDisable(GL_BLEND);
        glColor4ub((uchar)bars[i].r, (uchar)bars[i].g, (uchar)bars[i].b,
                   (uchar)bars[i].a);
        glBegin(GL_QUADS);
        if(bars[i].rev)
        {
            glVertex2f(x0,  20); glVertex2f(x0, 140);
            glVertex2f(x1, 140); glVertex2f(x1,  20);
        }
        else
        {
            glVertex2f(x0,  20); glVertex2f(x1,  20);
            glVertex2f(x1, 140); glVertex2f(x0, 140);
        }
        glEnd();
    }
    glDisable(GL_BLEND);

    /* --- texture leg ----------------------------------------------------- */
    if(!texels_ready)
    {
        int x, y;
        static const uchar cols[4][4] = {
            { 255,   0,   0, 255 },   /* red   */
            {   0, 255,   0, 255 },   /* green */
            {   0,   0, 255, 255 },   /* blue  */
            { 255, 255, 255, 255 }    /* white */
        };
        for(y = 0; y < 64; y++)
            for(x = 0; x < 64; x++)
            {
                const uchar *c = cols[x / 16];
                uchar *p = texels + ((size_t)y * 64 + (size_t)x) * 4;
                p[0] = c[0]; p[1] = c[1]; p[2] = c[2]; p[3] = c[3];
            }
        texels_ready = 1;
    }
    if(!probe_tex)
    {
        glGenTextures(1, &probe_tex);
        glBindTexture(GL_TEXTURE_2D, probe_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    }
    /* The world's lightmap lives on unit 1 and AC never disables it here; a
     * probe that left it bound would measure a two-unit combine instead of the
     * texel.  Turn it off for the probe. */
    glActiveTexture_(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture_(GL_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);    /* bar 9 above left SRC_ALPHA blending on */
    glBindTexture(GL_TEXTURE_2D, probe_tex);
    /* MODULATE with a white vertex colour: the output is the texel itself. */
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3ub(255, 255, 255);
    {
        const ps3gl_texture_t *pt = ps3gl_texture_find(probe_tex);
        if(pt && pt->data)
            acps3_log("[ps3glprobe] probe tex %d bound on tmu%d: %ux%u lv%u off 0x%x "
                      "shadow row: %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x "
                      "%02x%02x%02x%02x\n",
                      (int)probe_tex, ps3gl.active_tmu,
                      (unsigned)pt->width, (unsigned)pt->height,
                      (unsigned)pt->num_levels, (unsigned)pt->offset,
                      pt->data[0], pt->data[1], pt->data[2], pt->data[3],
                      pt->data[16*4], pt->data[16*4+1], pt->data[16*4+2], pt->data[16*4+3],
                      pt->data[32*4], pt->data[32*4+1], pt->data[32*4+2], pt->data[32*4+3],
                      pt->data[48*4], pt->data[48*4+1], pt->data[48*4+2], pt->data[48*4+3]);
        else
            acps3_log("[ps3glprobe] probe tex %d: no shim texture/shadow\n", (int)probe_tex);
    }
    glBegin(GL_QUADS);
    glTexCoord2f(0.02f, 0.5f); glVertex2f(0,   160);
    glTexCoord2f(0.98f, 0.5f); glVertex2f(640, 160);
    glTexCoord2f(0.98f, 0.5f); glVertex2f(640, 280);
    glTexCoord2f(0.02f, 0.5f); glVertex2f(0,   280);
    glEnd();

    /* --- text leg -------------------------------------------------------- */
    glDisable(GL_TEXTURE_2D);
    glColor3ub(0, 0, 0);
    glBegin(GL_QUADS);
    glVertex2f(0, 300); glVertex2f(640, 300);
    glVertex2f(640, 460); glVertex2f(0, 460);
    glEnd();

    if(curfont && curfont->tex)
    {
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        /* Two text legs, because AC's HUD wraps its drawing in exactly this
         * sequence and the HUD is what is missing on screen:
         *   y 320  plain: the ortho above is all it needs
         *   y 370  HUD-shaped: glPushMatrix + glLoadIdentity + a fresh
         *          glOrtho on VIRTW/VIRTH + glScalef(1,1,1), then pop.  If this
         *          one vanishes while the first stays, the matrix stack (not
         *          the text path) is what the HUD dies on. */
        draw_text("PS3 TEXT PROBE 0123", 20, 320, 255, 255, 255, 255);

        glPushMatrix();
        glLoadIdentity();
        glOrtho(0, VIRTW * 2, VIRTH * 2, 0, -1, 1);
        glScalef(1.0, 1.0, 1.0);
        draw_text("the quick brown fox 789", 40, 740, 255, 255, 0, 255);
        glPopMatrix();
    }

    /* --- 1x1 solid-colour leg --------------------------------------------
     * A single texel of a known, deliberately non-grey colour: whatever the
     * sampler returns for it IS the channel mapping, with no columns, no mips
     * and no filtering to argue about.
     *
     * Drawn *after* the text leg: this block used to sit between the 4-column
     * block and the text backdrop, so the backdrop's black quad (y 300..460,
     * full width) painted over it -- the one leg that answers the channel-order
     * question in a single pixel could never be read out of a dump (W8-O). */
    {
        static uchar one[4] = { 16, 32, 64, 255 };
        static GLuint one_tex = 0;
        if(!one_tex)
        {
            glGenTextures(1, &one_tex);
            glBindTexture(GL_TEXTURE_2D, one_tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, one);
        }
        glBindTexture(GL_TEXTURE_2D, one_tex);
        glColor3ub(255, 255, 255);
        glBegin(GL_QUADS);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(0,   296);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(200, 296);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(200, 360);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(0,   360);
        glEnd();
        acps3_log("[ps3glprobe] 1x1 leg: texel 16/32/64/255 drawn at y 296..360\n");
    }

    /* --- overbright leg (W8-O) -------------------------------------------
     * The one arithmetic the world pass adds on top of MODULATE, measured
     * instead of argued about: the same 1x1 texel (16,32,64) drawn inside AC's
     * own world texenv -- setuptmu(0,"T * P x 2") with a vertex colour of
     * 200/255 -- against what desktop GL computes:
     *
     *   2 * (200/255) * (16,32,64) = (25.1, 50.2, 100.4) -> (25,50,100)
     *
     * A build that instead folds the x2 into the 8-bit vertex colour clamps
     * 2*200/255 to 1.0 and reads back the texel unchanged, (16,32,64).  So this
     * pixel separates "the factor is applied in the fragment" from "the factor
     * was applied on the CPU before the texture multiply", which the frame
     * means cannot do. */
    {
        /* The same 1x1 image, rebuilt locally: the leg above owns its texture id,
         * and reaching into that block would tie two probes together. */
        setuptmu(0, "T * P x 2");
        {
            static uchar ob[4] = { 16, 32, 64, 255 };
            static GLuint ob_tex = 0;
            if(!ob_tex)
            {
                glGenTextures(1, &ob_tex);
                glBindTexture(GL_TEXTURE_2D, ob_tex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA,
                             GL_UNSIGNED_BYTE, ob);
            }
            glBindTexture(GL_TEXTURE_2D, ob_tex);
        }
        glColor3ub(200, 200, 200);
        glBegin(GL_QUADS);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(480, 296);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(636, 296);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(636, 360);
        glTexCoord2f(0.5f, 0.5f); glVertex2f(480, 360);
        glEnd();
        acps3_log("[ps3glprobe] overbright leg: texel 16/32/64/255 * colour "
                  "200/255 * 2 at x 480..636 y 296..360, want 25/50/100 "
                  "(a CPU fold reads 16/32/64)\n");
        resettmu(0);
        glColor3ub(255, 255, 255);
    }


    glDisable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_FOG);
}
#endif

void gl_drawframe(int w, int h, float changelod, float curfps, int elapsed)
{
#if defined(PS3) && PS3_FRAMESTATS
    unsigned long long ps3perf_start = acps3_microseconds();
#endif
#ifdef PS3
    /* The HUD, the menus, the console and the scoreboard are all drawn in AC's
     * virtual screen space, whose width is `VIRTW = screenw * VIRTH / screenh`
     * (src/main.cpp:updatescreensize(), VIRTH is the 1800 of protos.h).
     *
     * On PS3 the `#ifdef PS3` arm of setupscreen() returns as soon as ps3gl is
     * up (docs/renderer-integration.md §1.1), i.e. *before* the call to
     * updatescreensize() at the end of that function, so VIRTW keeps its
     * zero initialisation (src/rendertext.cpp:5).  Every glOrtho the HUD builds
     * is then glOrtho(0, 0, 1800, 0, -1, 1): a zero-width projection, so the
     * HUD's geometry is submitted and cannot rasterise (measured: gl_drawhud()
     * submits 457 vertices and changes 0 of 921600 pixels, while the same
     * immediate-mode path paints fine when the prober supplies its own ortho).
     *
     * Recompute it here, where the frame size is known, instead of in the file
     * that owns setupscreen(): the expression is the one main.cpp uses, and the
     * `<= 0` test makes it a no-op the moment that call site is fixed.
     * docs/renderer-integration.md §14, build-ps3-logs/w8g/REPORT.md §5. */
    if(VIRTW <= 0 && h > 0)
        VIRTW = w * VIRTH / h;
    if(ps3glprobe & 1)
    {
        /* Clear-colour probe: nothing else touches the framebuffer, so the
         * dumped pixel is exactly (R,G,B) = (255,0,0) iff the clear colour and
         * the readback agree. */
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        return;
    }
#endif
    extern int mapoverride_nostencilshadows, mapoverride_nowaterreflect;
    effective_stencilshadow = mapoverride_nostencilshadows && !ignoreoverride_nostencilshadows ? 0 : stencilshadow;
    bool effective_waterreflect = waterreflect && !editmode && (!mapoverride_nowaterreflect || ignoreoverride_nowaterreflect);

    dodynlights();
    drawminimap(w, h);

    recomputecamera();

    aspect = float(w)/h;
    fovy = 2*atan2(tan(float(dynfov())/2*RAD), aspect)/RAD;

    float hf = waterlevel - 0.3f;
    bool underwater = camera1->o.z<hf;

    /* ps3glfogprobe 1 overrides the map's own fog for a diagnostic dump -- see
     * the declaration above for why a cvar cannot.  Both the GL state and the
     * clear colour below follow these locals, so one flag moves the whole fog
     * path (state, shader uniforms and the background) together. */
    int fogdist = fog, fogcol = fogcolour;
    if(ps3glfogprobe == 1) { fogdist = 64; fogcol = 0x00FF00; }
    else if(ps3glfogprobe == 2) { fogdist = 64; }
#ifdef PS3
    /* Mode 2 asks the shim to draw the fog factor instead of the shaded
     * fragment (ps3gl_fog_probe(), row0.w of the `fog` matrix).  The colour is
     * left white so that readout is not tinted. */
    ps3gl_fog_probe(ps3glfogprobe >= 2 ? ps3glfogprobe - 1 : 0);
#endif

    glFogi(GL_FOG_START, (fogdist+64)/8);
    glFogi(GL_FOG_END, fogdist);
    float fogc[4] = { (fogcol>>16)/256.0f, ((fogcol>>8)&255)/256.0f, (fogcol&255)/256.0f, 1.0f },
          wfogc[4] = { hdr.watercolor[0]/255.0f, hdr.watercolor[1]/255.0f, hdr.watercolor[2]/255.0f, 1.0f };
    glFogfv(GL_FOG_COLOR, fogc);
    /* The clear colour is the map's fog colour, i.e. the sky/background where
     * nothing else is drawn, so its channel order is visible on every frame.
     *
     * W8-G2 had to rotate the arguments here (`glClearColor(1, fogc[0],
     * fogc[1], fogc[2])` on PS3) because ps3gl_states.c packed 0xRRGGBBAA and
     * handed that to rsxSetClearColor(), whose register is 0xAARRGGBB: red came
     * out blue and every frame's background carried a purple cast
     * (build-ps3-logs/w8g/REPORT.md §3-4).  The shim now packs AARRGGBB itself
     * (ps3gl_states.c:ps3gl_pack_clear_color(), W8-I), so that workaround is
     * gone -- keeping it would swap the channels the other way.
     *
     * Stays unrotated so `ps3glprobe 1`, which clears to
     * glClearColor(1,0,0,1), keeps reporting the shim's own order. */
    if(ps3glclearprobe) glClearColor(1, 0, 0, 1);   /* W8-M clear-extent probe */
    else glClearColor(fogc[0], fogc[1], fogc[2], 1.0f);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();

    if(underwater)
    {
        fovy += sinf(lastmillis/1000.0f)*2.0f;
        aspect += sinf(lastmillis/1000.0f+PI)*0.1f;
        glFogfv(GL_FOG_COLOR, wfogc);
        glFogi(GL_FOG_START, 0);
        glFogi(GL_FOG_END, (fogdist+96)/8);
    }

    farplane = fog*5/2;
    setperspective(fovy, aspect, 0.15f, farplane);
    glMatrixMode(GL_MODELVIEW);

    transplayer();
    readmatrices();
    ps3gl_matrix_probe(w, h);   /* W8-M: host control and console print the same line */

    if(!underwater && effective_waterreflect)
    {
        extern int wx1;
        if(wx1>=0)
        {
            if(reflectscissor) calcwaterscissor();
            drawreflection(hf, w, h, changelod, false);
            if(waterrefract) drawreflection(hf, w, h, changelod, true);
        }
    }

    if(effective_stencilshadow && hasstencil && stencilbits >= 8) glClearStencil((hasSTS || hasST2) && !hasSTW ? 128 : 0);
    /* Inside the map upstream skips the colour clear because the sky pass fills
     * the frame.  That assumption does not hold on ps3gl yet: the sky pass
     * leaves most of the frame untouched, and an RSX colour surface keeps the
     * previous frame's pixels, so every frame was composited over two frames of
     * leftovers -- which is how a frame ends up with the world in a corner and a
     * HUD drawn twice at two scales (W8-J §5.1, "the world confined to a ~256px
     * patch").  Clearing colour every frame costs one scissored RE-CLEAR of
     * 1280x720 on the RSX and makes the frame a function of this frame only:
     * whatever the sky pass does not cover is the map's fog colour, exactly as
     * it is when the camera is outside the map.  */
#ifdef PS3
    const GLbitfield clearmask = GL_COLOR_BUFFER_BIT;
#else
    const GLbitfield clearmask = outsidemap(camera1) ? GL_COLOR_BUFFER_BIT : 0;
#endif
    glClear(clearmask | GL_DEPTH_BUFFER_BIT | (effective_stencilshadow && hasstencil && stencilbits >= 8 ? GL_STENCIL_BUFFER_BIT : 0));

    glEnable(GL_TEXTURE_2D);

    resetcubes();

    render_world(camera1->o.x, camera1->o.y, camera1->o.z, changelod,
            (int)camera1->yaw, (int)camera1->pitch, dynfov(), fovy, w, h);

    setupstrips();

    renderstripssky();

    glLoadIdentity();
    glRotatef(camera1->pitch, -1, 0, 0);
    glRotatef(camera1->yaw,   0, 1, 0);
    glRotatef(90, 1, 0, 0);
    glColor3f(1, 1, 1);
    glDisable(GL_FOG);
    glDepthFunc(GL_GREATER);
    draw_envbox(fog*4/3);
    glDepthFunc(GL_LESS);
    fixresizedscreen();
    glEnable(GL_FOG);

    transplayer();

    setuptmu(0, "T * P x 2");

    renderstrips();
    ps3gl_ndc_probe(w, h);
#ifdef PS3
    /* W8-M: the texture census has to be taken *here*, between the world's
     * own draws, not after the frame -- after the frame AC has unbound
     * everything and the dump says "no texture bound" about a pass that
     * just sampled two.  Prints for the first three frames. */
    if(ps3glprobe & 16) ps3gl_dump_tex_bindings();
#endif


    xtraverts = 0;

    startmodelbatches();
    rendermapmodels();
    endmodelbatches();

    if(effective_stencilshadow && hasstencil && stencilbits >= 8) drawstencilshadows();

    startmodelbatches();
    rendereditentities();
    endmodelbatches();

    readdepth(w, h, worldpos);

    startmodelbatches();
    renderclients();
    endmodelbatches();

    startmodelbatches();
    renderentities();
    renderbounceents();
    endmodelbatches();

    WaypointClass.Think();// Rick: Need to do here because of drawing the waypoints
    
    drawhudgun();

    resettmu(0);

    glDisable(GL_CULL_FACE);

    render_particles(curtime, PT_DECAL_MASK);

    int nquads = renderwater(hf, !effective_waterreflect || underwater ? 0 : reflecttex, !effective_waterreflect || !waterrefract || underwater ? 0 : refracttex);

    render_particles(curtime, ~PT_DECAL_MASK);

    glDisable(GL_FOG);
    glDisable(GL_TEXTURE_2D);

    if(editmode)
    {
        if(cursordepth==1.0f) worldpos = camera1->o;
        enablepolygonoffset(GL_POLYGON_OFFSET_LINE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        glDepthMask(GL_FALSE);
        cursorupdate();
        glDepthMask(GL_TRUE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        disablepolygonoffset(GL_POLYGON_OFFSET_LINE, false);
    }
    extern vector<int> tagclipcubes;
    tagclipcubes.setsize(0);

    extern vector<vertex> verts;
#ifdef PS3
    if(ps3glprobe & 16) ps3gl_probe_grid("world ");
    if(ps3glprobe & 8) ps3gl_probe_hud_scan(0);
#endif
    gl_drawhud(w, h, int(curfps + 0.5f), nquads, verts.length(), underwater, elapsed);
#ifdef PS3
    if(ps3glprobe & 8) ps3gl_probe_hud_scan(1);
#endif

    glEnable(GL_CULL_FACE);
    glEnable(GL_FOG);

    undodynlights();

#ifdef PS3
    /* Vertex-path probe: six known colours drawn after the scene and the HUD,
     * so their pixels in the dump answer "does the vertex colour survive the
     * shim + the readback".  See ps3gl_probe_bars(). */
    if(ps3glprobe & 16) ps3gl_probe_grid("end   ");
    if(ps3glprobe & 2)
    {
        ps3gl_probe_overlay();
        glClearColor(0, 0, 0, 1);   /* leave the next clear predictable */
    }
    {
        /* One line per run: the probe is driven by a cvar in config/autoexec.cfg,
         * and a cvar that silently did not apply looks exactly like "the client
         * ignores the probe".  docs/renderer-integration.md §14. */
        static int probe_logged = 0;
        static int probe_frame = 0;
        if(!probe_logged)
        {
            probe_logged = 1;
            acps3_log("[ps3glprobe] ps3glprobe=%d\n", ps3glprobe);
        }
        /* Every 240 frames: which fragment program the batches actually
         * selected, straight out of the shim's own counters.  "The world is
         * lit with overbright2x" then stops being an assertion about the
         * registry and becomes a count.  */
        if(++probe_frame % 240 == 0)
        {
            const ps3gl_stats_t *st = ps3gl_stats();
            int k;
            char counts[160];
            size_t used = 0;
            counts[0] = 0;
            for(k = 0; k < PS3GL_MAX_PROGRAMS; k++)
            {
                int n;
                if(!st->texenv_keys[k]) continue;
                n = snprintf(counts + used, sizeof(counts) - used, "%s%s=%u",
                             used ? " " : "",
                             ps3gl_shader_key_name(k), (unsigned)st->texenv_keys[k]);
                if(n < 0 || (size_t)n >= sizeof(counts) - used) break;
                used += (size_t)n;
            }
            acps3_log("[ps3glprobe] frame %d: draws %u verts %u fallbacks %u "
                      "virt %dx%d screen %ux%u keys: %s\n",
                      probe_frame, (unsigned)st->array_draws, (unsigned)st->verts,
                      (unsigned)st->texenv_unknown, VIRTW, VIRTH,
                      (unsigned)ps3gl.screen_w, (unsigned)ps3gl.screen_h,
                      counts[0] ? counts : "(none)");
        }
    }
#endif

#ifdef PS3
    /* End-of-frame clear probe (W8-M), see ps3glclearprobe: issued after the
     * world, the sky and the HUD are queued, so a dump that shows this colour
     * proves the whole clear path (glClear -> rsxSetClearColor/rsxClearSurface
     * -> the surface the readback reads) works end to end. */
    if(ps3glclearprobe & 2)
    {
        static int once = 0;
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glClearColor(1, 0, 0, 1);
        if(!once) { once = 1; acps3_log("[ps3glprobe] end-of-frame clear: green, full surface\n"); }
    }
#endif

#if defined(PS3) && PS3_FRAMESTATS
    ps3perf_frame(elapsed, float(acps3_microseconds() - ps3perf_start) / 1000.0f);
#endif
}

