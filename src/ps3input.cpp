// ps3input.cpp - PS3 input layer for AssaultCube (wave-2 module W2-E).
//
// Three sources, one event queue:
//
//   raw PSL1GHT  io/kb.h (USB keyboard, HID usages in KB_RMODE_PACKET)
//                io/mouse.h (USB mouse, mouseDataList)
//                io/pad.h (DS3/Sixaxis)                -> #ifdef PS3 readers
//   SDL2         SDL_PSL1GHT's own SDL_Event stream   -> PS3INPUT_WITH_SDL
//   the test     hand-built ps3input_*report structs  -> always
//
// Everything above the "#ifdef PS3" line is pure: tables plus edge detection,
// no devices, no globals outside the module's own queue.  tools/tests/
// input_test.cpp drives exactly those functions on the host.
//
// Keycode space: AC's keypress() takes SDL2 SDLK_* values (see ps3input.h) and
// negative values for mouse buttons (src/cube.h SDL_AC_BUTTON_*).  Nothing here
// invents a new key space.

#include "ps3input.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>   // W8-S5: the one-line device diagnostic in ps3input_init()

#ifdef PS3
// io/pad.h, io/kb.h and io/mouse.h declare ioPadInit() instead of
// ioPadInit(void) in places; that only matters for the C sample code, so
// nothing is suppressed here (a -Wstrict-prototypes pragma is invalid in C++
// and only produced -Wpragmas noise).
#include <io/pad.h>
#include "ps3platform.h"   /* W8-R44: acps3_dbg_inlog, acps3_microseconds(), acps3_bootlogf() */
#include <io/kb.h>
#include <io/mouse.h>
// On-screen keyboard (wave 3): the same sysutil/osk API
// vendor/samples/xash3d-platform-ps3/ps3_osk.c uses.  sys/memory.h is the 4 MB
// container the firmware loads the panel into.
#include <sysutil/sysutil.h>
#include <sysutil/osk.h>
#include <sys/memory.h>
#endif

// IO_* error codes from io/kb.h + io/mouse.h: 0 = OK.  Named here so the PS3
// readers read the same as the sample code.
#define PS3INPUT_KB_CODE_MASK 0xC000  // KB_RAWDAT | KB_KEYPAD
#define PS3INPUT_KB_PORTS     7       // MAX_KB_PORT_NUM
#define PS3INPUT_PAD_PORTS    7       // MAX_PORT_NUM

// ---------------------------------------------------------------------------
// Keyboard tables
//
// USB HID usage id (what io/kb.h's KB_RAWKEY_* macros are, and what SDL's
// scancodes are for the standard key set) -> AC keycode + the two printable
// forms on a US-101 layout.  ch == 0 means "not printable".
// ---------------------------------------------------------------------------
struct ps3input_keyrow
{
    unsigned short hid;
    int key;
    unsigned char ch, shiftch;
};

static const struct ps3input_keyrow s_keyrows[] =
{
    { 0x04, PS3K_a,          'a', 'A' },
    { 0x05, PS3K_b,          'b', 'B' },
    { 0x06, PS3K_c,          'c', 'C' },
    { 0x07, PS3K_d,          'd', 'D' },
    { 0x08, PS3K_e,          'e', 'E' },
    { 0x09, PS3K_f,          'f', 'F' },
    { 0x0A, PS3K_g,          'g', 'G' },
    { 0x0B, PS3K_h,          'h', 'H' },
    { 0x0C, PS3K_i,          'i', 'I' },
    { 0x0D, PS3K_j,          'j', 'J' },
    { 0x0E, PS3K_k,          'k', 'K' },
    { 0x0F, PS3K_l,          'l', 'L' },
    { 0x10, PS3K_m,          'm', 'M' },
    { 0x11, PS3K_n,          'n', 'N' },
    { 0x12, PS3K_o,          'o', 'O' },
    { 0x13, PS3K_p,          'p', 'P' },
    { 0x14, PS3K_q,          'q', 'Q' },
    { 0x15, PS3K_r,          'r', 'R' },
    { 0x16, PS3K_s,          's', 'S' },
    { 0x17, PS3K_t,          't', 'T' },
    { 0x18, PS3K_u,          'u', 'U' },
    { 0x19, PS3K_v,          'v', 'V' },
    { 0x1A, PS3K_w,          'w', 'W' },
    { 0x1B, PS3K_x,          'x', 'X' },
    { 0x1C, PS3K_y,          'y', 'Y' },
    { 0x1D, PS3K_z,          'z', 'Z' },

    { 0x1E, PS3K_1,          '1', '!' },
    { 0x1F, PS3K_2,          '2', '@' },
    { 0x20, PS3K_3,          '3', '#' },
    { 0x21, PS3K_4,          '4', '$' },
    { 0x22, PS3K_5,          '5', '%' },
    { 0x23, PS3K_6,          '6', '^' },
    { 0x24, PS3K_7,          '7', '&' },
    { 0x25, PS3K_8,          '8', '*' },
    { 0x26, PS3K_9,          '9', '(' },
    { 0x27, PS3K_0,          '0', ')' },

    { 0x28, PS3K_RETURN,     0, 0 },
    { 0x29, PS3K_ESCAPE,     0, 0 },
    { 0x2A, PS3K_BACKSPACE,  0, 0 },
    { 0x2B, PS3K_TAB,        0, 0 },
    { 0x2C, PS3K_SPACE,     ' ', ' ' },
    { 0x2D, PS3K_MINUS,     '-', '_' },
    { 0x2E, PS3K_EQUALS,    '=', '+' },
    { 0x2F, PS3K_LEFTBRACKET, '[', '{' },
    { 0x30, PS3K_RIGHTBRACKET, ']', '}' },
    { 0x31, PS3K_BACKSLASH, '\\', '|' },
    { 0x32, PS3K_BACKSLASH, 0, 0 },   // non-US # ~: keep it reachable as backslash
    { 0x33, PS3K_SEMICOLON, ';', ':' },
    { 0x34, PS3K_QUOTE,     '\'', '"' },
    { 0x35, PS3K_BACKQUOTE, '`', '~' },
    { 0x36, PS3K_COMMA,     ',', '<' },
    { 0x37, PS3K_PERIOD,    '.', '>' },
    { 0x38, PS3K_SLASH,     '/', '?' },
    { 0x39, PS3K_CAPSLOCK,   0, 0 },

    { 0x3A, PS3K_F1,         0, 0 },
    { 0x3B, PS3K_F2,         0, 0 },
    { 0x3C, PS3K_F3,         0, 0 },
    { 0x3D, PS3K_F4,         0, 0 },
    { 0x3E, PS3K_F5,         0, 0 },
    { 0x3F, PS3K_F6,         0, 0 },
    { 0x40, PS3K_F7,         0, 0 },
    { 0x41, PS3K_F8,         0, 0 },
    { 0x42, PS3K_F9,         0, 0 },
    { 0x43, PS3K_F10,        0, 0 },
    { 0x44, PS3K_F11,        0, 0 },
    { 0x45, PS3K_F12,        0, 0 },
    { 0x46, PS3K_PRINTSCREEN, 0, 0 },
    { 0x47, PS3K_SCROLLLOCK, 0, 0 },
    { 0x48, PS3K_PAUSE,      0, 0 },
    { 0x49, PS3K_INSERT,     0, 0 },
    { 0x4A, PS3K_HOME,       0, 0 },
    { 0x4B, PS3K_PAGEUP,     0, 0 },
    { 0x4C, PS3K_DELETE,     0, 0 },
    { 0x4D, PS3K_END,        0, 0 },
    { 0x4E, PS3K_PAGEDOWN,   0, 0 },
    { 0x4F, PS3K_RIGHT,      0, 0 },
    { 0x50, PS3K_LEFT,       0, 0 },
    { 0x51, PS3K_DOWN,       0, 0 },
    { 0x52, PS3K_UP,         0, 0 },
    { 0x53, PS3K_NUMLOCKCLEAR, 0, 0 },
    { 0x54, PS3K_KP_DIVIDE,  0, 0 },
    { 0x55, PS3K_KP_MULTIPLY, 0, 0 },
    { 0x56, PS3K_KP_MINUS,   0, 0 },
    { 0x57, PS3K_KP_PLUS,    0, 0 },
    { 0x58, PS3K_KP_ENTER,   0, 0 },
    { 0x59, PS3K_KP_1,       0, 0 },
    { 0x5A, PS3K_KP_2,       0, 0 },
    { 0x5B, PS3K_KP_3,       0, 0 },
    { 0x5C, PS3K_KP_4,       0, 0 },
    { 0x5D, PS3K_KP_5,       0, 0 },
    { 0x5E, PS3K_KP_6,       0, 0 },
    { 0x5F, PS3K_KP_7,       0, 0 },
    { 0x60, PS3K_KP_8,       0, 0 },
    { 0x61, PS3K_KP_9,       0, 0 },
    { 0x62, PS3K_KP_0,       0, 0 },
    { 0x63, PS3K_KP_PERIOD,  0, 0 },
    { 0x64, PS3K_BACKSLASH,  0, 0 },  // non-US \ |
    { 0x65, PS3K_UNKNOWN,    0, 0 },  // Application: AC has no code for it
    { 0x66, PS3K_UNKNOWN,    0, 0 },  // Power
    { 0x67, PS3K_EQUALS,     0, 0 },  // KP =

    { 0xE0, PS3K_LCTRL,      0, 0 },
    { 0xE1, PS3K_LSHIFT,     0, 0 },
    { 0xE2, PS3K_LALT,       0, 0 },
    { 0xE3, PS3K_LGUI,       0, 0 },
    { 0xE4, PS3K_RCTRL,      0, 0 },
    { 0xE5, PS3K_RSHIFT,     0, 0 },
    { 0xE6, PS3K_RALT,       0, 0 },
    { 0xE7, PS3K_RGUI,       0, 0 }
};

static const int s_keyrowcount = (int)(sizeof(s_keyrows) / sizeof(s_keyrows[0]));

static const struct ps3input_keyrow *keyrow_for(unsigned int hid)
{
    int i;
    for(i = 0; i < s_keyrowcount; i++)
        if(s_keyrows[i].hid == hid) return &s_keyrows[i];
    return NULL;
}

int ps3input_hid_to_key(unsigned int hid)
{
    const struct ps3input_keyrow *row = keyrow_for(hid);
    return row ? row->key : PS3K_UNKNOWN;
}

int ps3input_hid_to_scancode(unsigned int hid)
{
    // SDL2 builds its SDL_SCANCODE_* enum out of the same USB usage ids, so the
    // identity is correct for everything this table knows about.
    return hid < PS3INPUT_HID_MAX && keyrow_for(hid) ? (int)hid : 0;
}

int ps3input_hid_to_char(unsigned int hid, int shift, int caps)
{
    const struct ps3input_keyrow *row = keyrow_for(hid);
    if(!row || !row->ch) return 0;
    if(row->ch >= 'a' && row->ch <= 'z')
        return (shift ? !caps : caps) ? row->shiftch : row->ch;   // Caps Lock swaps the pair
    return shift ? row->shiftch : row->ch;
}

int ps3input_char_to_hid(int c)
{
    int i;
    for(i = 0; i < s_keyrowcount; i++)
        if(s_keyrows[i].ch && (s_keyrows[i].ch == c || s_keyrows[i].shiftch == c))
            return s_keyrows[i].hid;
    return 0;
}

int ps3input_mkey_to_mod(int mkey)
{
    switch(mkey)
    {
        case PS3KB_MKEY_LCTRL:  return PS3K_MOD_LCTRL;
        case PS3KB_MKEY_LSHIFT: return PS3K_MOD_LSHIFT;
        case PS3KB_MKEY_LALT:   return PS3K_MOD_LALT;
        case PS3KB_MKEY_LWIN:   return PS3K_MOD_LGUI;
        case PS3KB_MKEY_RCTRL:  return PS3K_MOD_RCTRL;
        case PS3KB_MKEY_RSHIFT: return PS3K_MOD_RSHIFT;
        case PS3KB_MKEY_RALT:   return PS3K_MOD_RALT;
        case PS3KB_MKEY_RWIN:   return PS3K_MOD_RGUI;
        default:                return 0;
    }
}

// ---------------------------------------------------------------------------
// DS3 / Sixaxis layout.  This table is the single source of truth: the core
// dispatches from it and docs/input.md's table is generated from it, so the doc
// cannot drift from the code.
//
// The AC side were chosen from config/resetbinds.cfg's defaults, so a pad alone
// is playable without touching config.cfg: SPACE=jump, MOUSE1=attack,
// MOUSE2=altaction, MOUSE3=key_knifeattack, R=reload, 1=primary, 2=secondary,
// 3=grenades, 4=melee, LALT=key_showmap, LSHIFT=crouch, TAB=key_showscores,
// B=key_showmenuweapons, G=quicknadethrow, ESCAPE=key_escape,
// arrows=forward/backward/left/right, W/A/S/D=same.
//
// R56 changes (hardware feedback from the owner):
//   * D-pad up sends the UP arrow again (forward).  The minimap moved to R3.
//   * R2 also sends key 2 (pistol).  Pressing it selects the pistol, and it fires
//     when the pistol is already out (R2 still sends MOUSE1).
//   * TRIANGLE now sends key 1 (rifle, primary).
//   * R3 sends LALT (key_showmap, full minimap).  R3 no longer sends G, so the
//     pad has no quick-grenade button; `g` still works on the keyboard.
//
// W8-R21 changes, from hardware feedback:
//   * TRIANGLE used to send Q (key_prevweapon).  With the usual primary/pistol/
//     knife loadout "previous weapon" from the rifle lands on the KNIFE, so the
//     pad had two knife buttons (CIRCLE = MOUSE3 = key_knifeattack) and no way
//     to reach the pistol directly.  It now sends the '2' key, which
//     config/resetbinds.cfg binds to `secondary` -- the pistol, directly.
//   * The D-pad up button was `forward`, which the left stick already does.
//     It now sends LALT, the key bound to `key_showmap` (bind LALT key_showmap
//     -> `showscores 0; toggleshowmap`), so the big minimap finally has a
//     button.  D-pad down/left/right keep their arrow bindings for players who
//     prefer them.
// ---------------------------------------------------------------------------
const struct ps3input_padmap ps3input_padmap[] =
{
    { PS3PAD_CROSS,    PS3K_SPACE,               "CROSS",    "jump" },
    { PS3PAD_CIRCLE,   PS3INPUT_MOUSE_MIDDLE,    "CIRCLE",   "key_knifeattack (MOUSE3)" },
    { PS3PAD_SQUARE,   PS3K_r,                   "SQUARE",   "reload" },
    { PS3PAD_TRIANGLE, PS3K_1,                   "TRIANGLE", "primary (rifle, key 1) -- R56" },
    { PS3PAD_L1,       PS3K_LSHIFT,              "L1",       "crouch" },
    { PS3PAD_R1,       PS3INPUT_MOUSE_LEFT,      "R1",       "attack (MOUSE1)" },
    { PS3PAD_L2,       PS3INPUT_MOUSE_RIGHT,     "L2",       "altaction (MOUSE2)" },
    { PS3PAD_R2,       PS3INPUT_MOUSE_LEFT,      "R2",       "attack (MOUSE1)" },
    { PS3PAD_R2,       PS3K_2,                   "R2",       "secondary (pistol, key 2) -- R56: selects the pistol; fires it when out" },
    { PS3PAD_L3,       PS3K_b,                   "L3",       "key_showmenuweapons" },
    { PS3PAD_R3,       PS3K_LALT,                "R3",       "key_showmap (full minimap) -- R56" },
    { PS3PAD_START,    PS3K_ESCAPE,              "START",    "key_escape" },
    { PS3PAD_SELECT,   PS3K_TAB,                 "SELECT",   "key_showscores" },
    { PS3PAD_UP,       PS3K_UP,                  "D-pad up",    "forward -- R56" },
    { PS3PAD_DOWN,     PS3K_DOWN,                "D-pad down",  "backward" },
    { PS3PAD_LEFT,     PS3K_LEFT,                "D-pad left",  "left" },
    { PS3PAD_RIGHT,    PS3K_RIGHT,               "D-pad right", "right" }
};

const int ps3input_padmap_count = (int)(sizeof(ps3input_padmap) / sizeof(ps3input_padmap[0]));

// The distinct AC keys the pad can hold down (R1 and R2 share MOUSE1, so an
// aggregate press count per key is needed: releasing one of two holders must not
// release the key).  Bounded by the pad table size; PS3INPUT_PADKEYS lives in
// ps3input.h because the core struct sizes an array with it.

struct ps3input_padkey
{
    int key;
    int row[4];         // pad map rows that produce this key
    int rows;
};

static struct ps3input_padkey s_padkeys[PS3INPUT_PADKEYS];
static int s_padkeycount = 0;
static int s_padkeys_ready = 0;

static void padkeys_init(void)
{
    int i, j;
    if(s_padkeys_ready) return;
    s_padkeycount = 0;
    for(i = 0; i < ps3input_padmap_count && s_padkeycount < PS3INPUT_PADKEYS; i++)
    {
        for(j = 0; j < s_padkeycount; j++)
            if(s_padkeys[j].key == ps3input_padmap[i].key) break;
        if(j == s_padkeycount)
        {
            s_padkeys[j].key = ps3input_padmap[i].key;
            s_padkeys[j].rows = 0;
            s_padkeycount++;
        }
        if(s_padkeys[j].rows < 4) s_padkeys[j].row[s_padkeys[j].rows++] = i;
    }
    s_padkeys_ready = 1;
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------
void ps3input_config_defaults(ps3input_config *cfg)
{
    cfg->move_threshold = 56;
    cfg->move_release = 40;
    cfg->look_deadzone = 20;
    cfg->look_release = 8;
    cfg->look_speed = 24;
    cfg->invert_look_y = 0;
    cfg->pad_enabled = 1;
    cfg->mouse_scale = 1;
    cfg->text_mode = 1;
    cfg->kbm_enabled = 1;
    cfg->key_repeat_delay = 400;
    cfg->key_repeat_interval = 50;
    cfg->osk = 1;
}

// ---------------------------------------------------------------------------
// Core
// ---------------------------------------------------------------------------
#ifdef PS3
/* W8-R44: event census for the verbose input log.  Counted on every emit, so
   the per-poll ACPS3-IN line can say how many events this frame produced and
   how much stick motion they carried; the ACPS3-IE line logs the event itself. */
static unsigned s_ev_total, s_ev_key, s_ev_motion, s_ev_btn, s_ev_other, s_ev_log;
static int s_mot_dx, s_mot_dy;
#endif

static void emit(ps3input_sink *sink, const ps3input_event *ev)
{
#ifdef PS3
    if(acps3_dbg_inlog)
    {
        int ismot = ev->type == PS3INPUT_EV_MOUSEMOTION;
        s_ev_total++;
        switch(ev->type)
        {
            case PS3INPUT_EV_KEYDOWN: case PS3INPUT_EV_KEYUP: s_ev_key++; break;
            case PS3INPUT_EV_MOUSEMOTION: s_ev_motion++; s_mot_dx += ev->dx; s_mot_dy += ev->dy; break;
            case PS3INPUT_EV_MOUSEBUTTONDOWN: case PS3INPUT_EV_MOUSEBUTTONUP: s_ev_btn++; break;
            default: s_ev_other++; break;
        }
        /* Motion fires every frame; sample it instead of logging all of it. */
        if(s_ev_log < 4000 && (!ismot || (s_ev_total % 30) == 0))
        {
            s_ev_log++;
            acps3_bootlogf("ACPS3-IE n=%u t=%u type=%d key=%d sc=%d mods=%d down=%d rep=%d dx=%d dy=%d wh=%d txt=%s\n",
                           s_ev_total, (unsigned)ev->timestamp, (int)ev->type, ev->key, ev->scancode,
                           ev->mods, (int)ev->down, (int)ev->repeat, ev->dx, ev->dy, ev->wheel, ev->text);
        }
    }
#endif
    if(sink && sink->emit) sink->emit(sink->user, ev);
}

// Bounded copy into an event's text field (no strncpy: it warns on truncation).
static void copytext(char *dst, const char *src)
{
    int i = 0;
    if(src) while(i < PS3INPUT_TEXT_MAX - 1 && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void emit_keyex(ps3input_core *core, ps3input_sink *sink, int type, int key, int scancode, int mods, int repeat)
{
    ps3input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.key = key;
    ev.scancode = scancode;
    ev.mods = mods;
    ev.down = type == PS3INPUT_EV_KEYDOWN;
    ev.repeat = repeat;
    ev.timestamp = core->now;
    emit(sink, &ev);
}

static void emit_key(ps3input_core *core, ps3input_sink *sink, int type, int key, int scancode, int mods)
{
    emit_keyex(core, sink, type, key, scancode, mods, 0);
}

static void emit_text(ps3input_core *core, ps3input_sink *sink, int ch)
{
    ps3input_event ev;
    if(ch <= 0 || ch > 127) return;
    memset(&ev, 0, sizeof(ev));
    ev.type = PS3INPUT_EV_TEXT;
    ev.text[0] = (char)ch;
    ev.text[1] = '\0';
    ev.timestamp = core->now;
    emit(sink, &ev);
}

static void emit_motion(ps3input_core *core, ps3input_sink *sink, int dx, int dy, int x, int y)
{
    ps3input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = PS3INPUT_EV_MOUSEMOTION;
    ev.dx = dx;
    ev.dy = dy;
    ev.x = x;
    ev.y = y;
    ev.timestamp = core->now;
    emit(sink, &ev);
}

static void emit_button(ps3input_core *core, ps3input_sink *sink, int acbutton, int down)
{
    ps3input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = down ? PS3INPUT_EV_MOUSEBUTTONDOWN : PS3INPUT_EV_MOUSEBUTTONUP;
    ev.key = acbutton;
    ev.down = down;
    ev.timestamp = core->now;
    emit(sink, &ev);
}

static int core_mods(const ps3input_core *core)
{
    int mods = 0;
    if(core->shift) mods |= PS3K_MOD_LSHIFT;
    if(core->ctrl) mods |= PS3K_MOD_LCTRL;
    if(core->alt) mods |= PS3K_MOD_LALT;
    if(core->caps) mods |= PS3K_MOD_CAPS;
    if(core->num) mods |= PS3K_MOD_NUM;
    return mods;
}

static void core_reset_if_needed(ps3input_core *core)
{
    if(!core->cfg.move_threshold) core->cfg.move_threshold = 56;
}

void ps3input_core_init(ps3input_core *core, const ps3input_config *cfg)
{
    memset(core, 0, sizeof(*core));
    if(cfg) core->cfg = *cfg;
    else ps3input_config_defaults(&core->cfg);
    padkeys_init();
    core_reset_if_needed(core);
}

// Release everything the core believes is held, so AC does not keep a key stuck
// down after a focus loss or a device disconnect (the pad path especially).
void ps3input_core_reset(ps3input_core *core, ps3input_sink *sink)
{
    int i, hid;

    for(hid = 1; hid < PS3INPUT_HID_MAX; hid++)
    {
        int key;
        core->kbnextrepeat[hid] = 0;
        if(!core->kbheld[hid]) continue;
        core->kbheld[hid] = 0;
        key = ps3input_hid_to_key(hid);
        if(key) emit_key(core, sink, PS3INPUT_EV_KEYUP, key, ps3input_hid_to_scancode(hid), 0);
    }
    for(i = 0; i < PS3INPUT_PADKEYS; i++)
    {
        core->padnextrepeat[i] = 0;
        if(!core->padkeyheld[i]) continue;
        core->padkeyheld[i] = 0;
        emit_key(core, sink, PS3INPUT_EV_KEYUP, s_padkeys[i].key, 0, 0);
    }
    core->movedir = 0;
    if(core->mousebtn)
    {
        static const int acbuttons[3] = { PS3INPUT_MOUSE_LEFT, PS3INPUT_MOUSE_RIGHT, PS3INPUT_MOUSE_MIDDLE };
        for(i = 0; i < 3; i++)
            if(core->mousebtn & (1 << i)) emit_button(core, sink, acbuttons[i], 0);
        core->mousebtn = 0;
    }
    core->lookaccx = core->lookaccy = 0;
    core->lookactivex = core->lookactivey = 0;
    core->shift = core->ctrl = core->alt = 0;
}

void ps3input_core_kb(ps3input_core *core, const ps3input_kbreport *report, ps3input_sink *sink)
{
    unsigned char cur[PS3INPUT_HID_MAX];
    int i, hid, mods;

    if(!report) return;
    if(!core->cfg.kbm_enabled) return;
    if(report->count < 0) return;   // io/kb.h PACKET mode: "no change", not "all up"

    if(report->count > PS3INPUT_KBCODES_MAX) i = PS3INPUT_KBCODES_MAX;
    else i = report->count;

    memset(cur, 0, sizeof(cur));
    for(int n = 0; n < i; n++)
    {
        unsigned int code = report->code[n];
        if(report->raw)
        {
            code &= ~((unsigned int)PS3INPUT_KB_CODE_MASK);
            if(code > 0 && code < PS3INPUT_HID_MAX) cur[code] = 1;
        }
        else
        {
            // ASCII code type (ioKbSetCodeType(KB_CODETYPE_ASCII)): fold back onto
            // HID so both paths share one table and one text path.
            int asciihid = ps3input_char_to_hid((int)(code & 0xFF));
            if(asciihid > 0 && asciihid < PS3INPUT_HID_MAX) cur[asciihid] = 1;
        }
    }

    // io/kb.h reports the modifiers only in mkey, and only in a packet.
    core->shift = (report->mkeys & (PS3KB_MKEY_LSHIFT | PS3KB_MKEY_RSHIFT)) != 0;
    core->ctrl  = (report->mkeys & (PS3KB_MKEY_LCTRL | PS3KB_MKEY_RCTRL)) != 0;
    core->alt   = (report->mkeys & (PS3KB_MKEY_LALT | PS3KB_MKEY_RALT)) != 0;
    core->caps  = report->caps;
    core->num   = report->num;
    mods = core_mods(core);

    for(hid = 1; hid < PS3INPUT_HID_MAX; hid++)
    {
        int key, ch;
        if(cur[hid] == core->kbheld[hid]) continue;
        core->kbheld[hid] = cur[hid];
        key = ps3input_hid_to_key(hid);
        if(!key) continue;
        if(cur[hid])
        {
            // Arm the auto-repeat: core_repeat() re-emits this key once it has
            // been held for key_repeat_delay ms (0 disables it).
            core->kbnextrepeat[hid] = core->cfg.key_repeat_delay > 0 ? core->now + core->cfg.key_repeat_delay : 0;
            emit_key(core, sink, PS3INPUT_EV_KEYDOWN, key, ps3input_hid_to_scancode(hid), mods);
            if(core->cfg.text_mode)
            {
                ch = ps3input_hid_to_char(hid, core->shift, core->caps);
                if(ch) emit_text(core, sink, ch);
            }
        }
        else
        {
            core->kbnextrepeat[hid] = 0;
            emit_key(core, sink, PS3INPUT_EV_KEYUP, key, ps3input_hid_to_scancode(hid), mods);
        }
    }
}

void ps3input_core_mouse(ps3input_core *core, const ps3input_mousereport *report, ps3input_sink *sink)
{
    static const int acbuttons[3] = { PS3INPUT_MOUSE_LEFT, PS3INPUT_MOUSE_RIGHT, PS3INPUT_MOUSE_MIDDLE };
    int i, dx, dy, now;

    if(!report) return;
    if(!core->cfg.kbm_enabled) return;

    dx = report->dx * core->cfg.mouse_scale;
    dy = report->dy * core->cfg.mouse_scale;
    if(dx || dy) emit_motion(core, sink, dx, dy, report->absolute ? report->x : -1, report->absolute ? report->y : -1);

    now = report->buttons & 7;
    for(i = 0; i < 3; i++)
    {
        int bit = 1 << i;
        if((now ^ core->mousebtn) & bit) emit_button(core, sink, acbuttons[i], (now & bit) != 0);
    }
    core->mousebtn = now;

    if(report->wheel > 0)
    {
        ps3input_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = PS3INPUT_EV_MOUSEWHEEL;
        ev.wheel = 1;
        ev.key = PS3INPUT_MOUSE_WHEELUP;
        ev.timestamp = core->now;
        emit(sink, &ev);
    }
    else if(report->wheel < 0)
    {
        ps3input_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = PS3INPUT_EV_MOUSEWHEEL;
        ev.wheel = -1;
        ev.key = PS3INPUT_MOUSE_WHEELDOWN;
        ev.timestamp = core->now;
        emit(sink, &ev);
    }
}

// One right-stick axis -> AC mouse delta.  Dead zone with hysteresis, then a
// sub-unit remainder so a gently deflected stick still produces motion instead
// of rounding to zero every poll.
//
// W8-R28: the delta is scaled by the frame time, so the stick produces the same
// degrees per *second* whatever the loop rate is.  Before this, one poll was
// worth a fixed number of mouse units, so a 100 fps loop aimed 1.7x faster than
// a 60 fps one -- and with vsync off (`vsync=0`, src/ps3video.c) the loop rate
// is no longer pinned to the display.  `dt60` is dt in units of 1/100 of a
// 60 Hz frame: it is dt*6 for dt in milliseconds (6/100 = 1/16.667), and the
// accumulator works in 1/100 of a mouse unit so the scaling costs no precision
// -- at a steady 60 Hz the emitted delta is exactly what it was before.
static int stick_look(ps3input_core *core, int v, int *active, int *acc, int dt60)
{
    int dead, span, a, mag, out;
    int dz = core->cfg.look_deadzone, rel = core->cfg.look_release;

    if(dz < 0) dz = 0;
    if(rel < 0) rel = 0;
    dead = *active ? dz - rel : dz;
    if(dead < 0) dead = 0;

    a = v < 0 ? -v : v;
    if(a <= dead)
    {
        *active = 0;
        return 0;
    }
    *active = 1;

    span = 127 - dead;
    if(span <= 0) span = 1;
    mag = (a - dead) * 127 / span;
    if(mag > 127) mag = 127;

    *acc += (v < 0 ? -mag : mag) * core->cfg.look_speed * dt60;
    out = *acc / (128 * 100);
    *acc -= out * (128 * 100);
    return out;
}

static void pad_move(ps3input_core *core, ps3input_sink *sink, int bit, int key, int on, int mods)
{
    if(on) emit_key(core, sink, PS3INPUT_EV_KEYDOWN, key, 0, mods);
    else emit_key(core, sink, PS3INPUT_EV_KEYUP, key, 0, mods);
    core->movedir = on ? (core->movedir | bit) : (core->movedir & ~bit);
}

void ps3input_core_pad(ps3input_core *core, const ps3input_padreport *report, ps3input_sink *sink)
{
    unsigned char count[PS3INPUT_PADKEYS];
    unsigned int buttons;
    int lx, ly, rx, ry, i, j, mods, dir, thr;

    if(!report) return;

    buttons = core->cfg.pad_enabled ? report->buttons : 0;
    lx = core->cfg.pad_enabled ? report->lx : 0;
    ly = core->cfg.pad_enabled ? report->ly : 0;
    rx = core->cfg.pad_enabled ? report->rx : 0;
    ry = core->cfg.pad_enabled ? report->ry : 0;
    mods = core_mods(core);
    padkeys_init();

    // 1. buttons -> AC keys, aggregated per key (R1 and R2 both hold MOUSE1).
    memset(count, 0, sizeof(count));
    for(j = 0; j < ps3input_padmap_count; j++)
    {
        if(!(buttons & ps3input_padmap[j].bit)) continue;
        for(i = 0; i < s_padkeycount; i++)
        {
            int r;
            for(r = 0; r < s_padkeys[i].rows; r++)
                if(s_padkeys[i].row[r] == j) { count[i]++; break; }
        }
    }
    for(i = 0; i < s_padkeycount; i++)
    {
        if(count[i] && !core->padkeyheld[i])
        {
            core->padnextrepeat[i] = core->cfg.key_repeat_delay > 0 ? core->now + core->cfg.key_repeat_delay : 0;
            emit_key(core, sink, PS3INPUT_EV_KEYDOWN, s_padkeys[i].key, 0, mods);
        }
        else if(!count[i] && core->padkeyheld[i])
        {
            core->padnextrepeat[i] = 0;
            emit_key(core, sink, PS3INPUT_EV_KEYUP, s_padkeys[i].key, 0, mods);
        }
        core->padkeyheld[i] = count[i];
    }

    // 2. left stick -> W/A/S/D, with per-axis hysteresis.
    dir = 0;
    thr = (core->movedir & (PS3MOVE_LEFT | PS3MOVE_RIGHT)) ? core->cfg.move_release : core->cfg.move_threshold;
    if(thr < 1) thr = 1;
    if(lx <= -thr) dir |= PS3MOVE_LEFT;
    else if(lx >= thr) dir |= PS3MOVE_RIGHT;
    thr = (core->movedir & (PS3MOVE_FORWARD | PS3MOVE_BACK)) ? core->cfg.move_release : core->cfg.move_threshold;
    if(thr < 1) thr = 1;
    if(ly <= -thr) dir |= PS3MOVE_FORWARD;
    else if(ly >= thr) dir |= PS3MOVE_BACK;

    if((dir & PS3MOVE_FORWARD) != (core->movedir & PS3MOVE_FORWARD)) pad_move(core, sink, PS3MOVE_FORWARD, PS3K_w, (dir & PS3MOVE_FORWARD) != 0, mods);
    if((dir & PS3MOVE_BACK) != (core->movedir & PS3MOVE_BACK)) pad_move(core, sink, PS3MOVE_BACK, PS3K_s, (dir & PS3MOVE_BACK) != 0, mods);
    if((dir & PS3MOVE_LEFT) != (core->movedir & PS3MOVE_LEFT)) pad_move(core, sink, PS3MOVE_LEFT, PS3K_a, (dir & PS3MOVE_LEFT) != 0, mods);
    if((dir & PS3MOVE_RIGHT) != (core->movedir & PS3MOVE_RIGHT)) pad_move(core, sink, PS3MOVE_RIGHT, PS3K_d, (dir & PS3MOVE_RIGHT) != 0, mods);

    // 3. right stick -> mouse motion (AC's mousemove(dx, dy)).
    {
        // W8-R28: one frame time, in 1/100 of a 60 Hz frame (dt * 6 for dt in
        // ms).  core->dt is 0 only before the first ps3input_poll() or in a
        // host test that drives the core directly; 17 ms (one 50-60 Hz frame)
        // keeps those paths behaving exactly as they did before this round.
        int dt60 = (core->dt > 0 ? core->dt : 17) * 6;
        int dx = stick_look(core, rx, &core->lookactivex, &core->lookaccx, dt60);
        int dy = stick_look(core, ry, &core->lookactivey, &core->lookaccy, dt60);
        if(core->cfg.invert_look_y) dy = -dy;
        if(dx || dy) emit_motion(core, sink, dx, dy, -1, -1);
    }
}

void ps3input_core_quit(ps3input_core *core, ps3input_sink *sink)
{
    ps3input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = PS3INPUT_EV_QUIT;
    ev.timestamp = core->now;
    emit(sink, &ev);
}

// Key auto-repeat (wave 3): SDL semantics, i.e. the event says repeat = 1 and AC
// decides.  src/main.cpp:926 only forwards a repeat while keyrepeatmask is set,
// and console.cpp/menus.cpp set that mask exactly for the console and the menus
// (console.cpp:331 keyrepeat(KR_CONSOLE), menus.cpp:17 keyrepeat(KR_MENU)), so a
// held arrow walks the console history and the menu lists while the game keeps
// seeing one press per physical press.  Keys that a menu wants and the game does
// not (ESC, START) are covered by the same mask.
void ps3input_core_repeat(ps3input_core *core, ps3input_sink *sink)
{
    int interval = core->cfg.key_repeat_interval > 0 ? core->cfg.key_repeat_interval : 1;
    int i, hid;

    if(core->cfg.key_repeat_delay <= 0) return;     // disabled: never synthesise

    for(hid = 1; hid < PS3INPUT_HID_MAX; hid++)
    {
        int key;
        if(!core->kbheld[hid] || !core->kbnextrepeat[hid]) continue;
        if(core->now < core->kbnextrepeat[hid]) continue;
        key = ps3input_hid_to_key(hid);
        if(!key) continue;
        // Reschedule from the due time, not from "now", so a slow frame cannot
        // stretch the interval; if the frame was longer than one interval, keep
        // exactly one repeat pending instead of emitting a burst.
        core->kbnextrepeat[hid] = (core->kbnextrepeat[hid] + interval > core->now ? core->kbnextrepeat[hid] + interval : core->now + interval);
        emit_keyex(core, sink, PS3INPUT_EV_KEYDOWN, key, ps3input_hid_to_scancode(hid), core_mods(core), 1);
    }

    for(i = 0; i < s_padkeycount; i++)
    {
        if(!core->padkeyheld[i] || !core->padnextrepeat[i]) continue;
        if(core->now < core->padnextrepeat[i]) continue;
        core->padnextrepeat[i] = (core->padnextrepeat[i] + interval > core->now ? core->padnextrepeat[i] + interval : core->now + interval);
        emit_keyex(core, sink, PS3INPUT_EV_KEYDOWN, s_padkeys[i].key, 0, core_mods(core), 1);
    }
}

// ---------------------------------------------------------------------------
// Module state: the queue and the sink the core writes into
// ---------------------------------------------------------------------------
static ps3input_core s_core;
static ps3input_event s_queue[PS3INPUT_QUEUE_MAX];
static int s_qhead = 0, s_qcount = 0;
static int s_inited = 0;
static int s_devices = 0;
static unsigned int s_dropped = 0;

static void queue_emit(void *user, const ps3input_event *ev)
{
    (void)user;
    if(s_qcount >= PS3INPUT_QUEUE_MAX)
    {
        // A frame that overflows is already lost; drop the newest so the oldest
        // (the ones the main loop would have seen first) stay ordered.
        s_dropped++;
        return;
    }
    s_queue[(s_qhead + s_qcount) % PS3INPUT_QUEUE_MAX] = *ev;
    s_qcount++;
}

static ps3input_sink s_sink = { NULL, queue_emit };

ps3input_sink *ps3input_queue_sink(void)
{
    return &s_sink;
}

int ps3input_pending(void)
{
    return s_qcount;
}

int ps3input_next(ps3input_event *ev)
{
    if(s_qcount <= 0) return 0;
    if(ev) *ev = s_queue[s_qhead];
    s_qhead = (s_qhead + 1) % PS3INPUT_QUEUE_MAX;
    s_qcount--;
    return 1;
}

void ps3input_flush(void)
{
    s_qhead = 0;
    s_qcount = 0;
}

int ps3input_devices(void)
{
    return s_devices;
}

unsigned int ps3input_dropped(void)
{
    return s_dropped;
}

const ps3input_core *ps3input_state(void)
{
    return &s_core;
}

// ---------------------------------------------------------------------------
// System on-screen keyboard (PS3 only)
//
// A DS3-only player has no keyboard, so the firmware panel stands in for one.
// The flow is the xash3d PS3 sample's
// (vendor/samples/xash3d-platform-ps3/ps3_osk.c), reduced to what AC needs:
//
//   AC textinput(on, TI_CONSOLE)  -> ps3input_osk_textinput()
//       idle -> OPEN     oskLoadAsync()          (4 MB container, full key panel)
//       OPEN -> RUNNING  SYSUTIL_OSK_LOADED      (panel is up, pad navigates it)
//       RUNNING -> DONE  SYSUTIL_OSK_DONE / _INPUT_CANCELED
//       DONE -> CLOSING  oskUnloadAsync()        (returns the text)
//       CLOSING -> IDLE  SYSUTIL_OSK_UNLOADED    (text -> PS3INPUT_EV_TEXT)
//
// The text then travels the exact same path a USB keyboard's text takes
// (PS3INPUT_EV_TEXT -> AC's textinputmask/textinputtime gate ->
// processtextinput()), so no AC file needs an OSK special case.
//
// Two console-specific notes:
//
//  * sysutil delivery.  The xash3d port registers its OSK statuses on the same
//    slot as the XMB exit handler (sys_ps3.c:244 "Native OSK shares
//    SYSUTIL_EVENT_SLOT0").  Slot 0 belongs to src/ps3platform.cpp here, so this
//    module claims the free SYSUTIL_EVENT_SLOT1 and ALSO accepts explicit
//    forwarding through ps3input_osk_sysutil() - whichever path the platform
//    provides (see docs/input.md, "Wave 3").
//  * The panel must never be able to wedge the game: the sysutil queue is
//    pumped from ps3input_poll() while a panel is up, and a panel that has seen
//    no status for PS3INPUT_OSK_TIMEOUT ms is aborted.
// ---------------------------------------------------------------------------
#define PS3INPUT_OSK_CONTAINER (4 * 1024 * 1024)    // firmware recommends 4 MB
#define PS3INPUT_OSK_TIMEOUT   120000               // ms; gives up on a stuck panel

// Panel lifecycle, in the order the sysutil statuses arrive.
enum
{
    PS3OSK_IDLE = 0,        // nothing loaded
    PS3OSK_OPEN,            // oskLoadAsync() issued, waiting for _LOADED
    PS3OSK_RUNNING,         // panel up, the pad (and any keyboard) drives it
    PS3OSK_DONE,            // user confirmed/cancelled, text available
    PS3OSK_CLOSING          // oskUnloadAsync() issued, waiting for _UNLOADED
};

#ifdef PS3
static int s_osk_state = PS3OSK_IDLE;
// r110: edit mode (a menu text field opened with X): the whole result replaces the field, so it is
// kept here for ps3input_osk_take_edit() instead of being typed in as TEXT events + RETURN.
static int s_osk_edit = 0, s_osk_edit_ready = 0, s_osk_idle_at = 0;
static char s_osk_edit_text[PS3INPUT_OSK_TEXT];
static int s_osk_container_ok = 0;
static int s_osk_registered = 0;
static int s_osk_opened = 0;
static sys_mem_container_t s_osk_container;
static u16 s_osk_prompt[PS3INPUT_OSK_TEXT];
static u16 s_osk_start[PS3INPUT_OSK_TEXT];
static u16 s_osk_result[PS3INPUT_OSK_TEXT];
static oskCallbackReturnParam s_osk_return;

// Same small state machine the sample uses: only a status that matches the
// current state moves it, so a duplicate or unexpected event cannot unload a
// panel twice.
static void ps3_osk_advance(u64 status)
{
    switch(status)
    {
        case SYSUTIL_OSK_LOADED:
            if(s_osk_state == PS3OSK_OPEN) s_osk_state = PS3OSK_RUNNING;
            break;

        case SYSUTIL_OSK_DONE:
        case SYSUTIL_OSK_INPUT_CANCELED:
            if(s_osk_state == PS3OSK_RUNNING) s_osk_state = PS3OSK_DONE;
            break;

        case SYSUTIL_OSK_INPUT_ENTERED:
            break;

        case SYSUTIL_OSK_UNLOADED:
            if(s_osk_state == PS3OSK_CLOSING) s_osk_state = PS3OSK_IDLE;
            break;

        default:
            break;
    }
}

// UCS-2 result -> AC TEXT events.  US-ASCII only (the mapping core and AC's
// console are byte-oriented); anything outside 32..126 is dropped rather than
// mangled, see docs/input.md.
static int ps3_osk_queue_text(const u16 *str, int len)   // returns characters queued
{
    ps3input_event ev;
    int i, n = 0, total = 0;

    if(!str || len <= 0) return 0;
    memset(&ev, 0, sizeof(ev));
    ev.type = PS3INPUT_EV_TEXT;
    ev.timestamp = s_core.now;
    for(i = 0; i < len; i++)
    {
        int ch = (int)str[i];
        if(!ch) break;
        if(ch < 32 || ch > 126) continue;
        ev.text[n++] = (char)ch;
        if(n >= PS3INPUT_TEXT_MAX - 1)          // AC takes SDL_TEXTINPUT-sized chunks
        {
            ev.text[n] = '\0';
            queue_emit(NULL, &ev);
            total += n;
            memset(ev.text, 0, sizeof(ev.text));
            n = 0;
        }
    }
    if(n)
    {
        ev.text[n] = '\0';
        queue_emit(NULL, &ev);
        total += n;
    }
    return total;
}

static void ps3_osk_callback(u64 status, u64 param, void *userdata)
{
    (void)userdata;
    ps3input_osk_sysutil((unsigned long long)status, (unsigned long long)param);
}

// Called from ps3input_poll() while a panel is up: drain the sysutil queue (this
// is what delivers the _LOADED/_DONE/_UNLOADED statuses to the callback above)
// and give up on a panel that has stopped talking to us.
static void ps3_osk_pump(int now)
{
    sysUtilCheckCallback();
    if(s_osk_state != PS3OSK_IDLE && s_osk_opened && now - s_osk_opened > PS3INPUT_OSK_TIMEOUT)
    {
        oskAbort();                     // never let a stuck panel wedge the game
        s_osk_state = PS3OSK_IDLE;
        s_osk_edit = 0;
        s_osk_idle_at = now;
    }
}
#endif // PS3

int ps3input_osk_init(void)
{
#ifdef PS3
    s32 ret;

    if(s_osk_container_ok) return 0;
    s_osk_state = PS3OSK_IDLE;
    ret = sysMemContainerCreate(&s_osk_container, PS3INPUT_OSK_CONTAINER);
    if(ret != 0) return -1;
    s_osk_container_ok = 1;
    // Best effort: if the platform layer ever occupies SLOT1 too, forwarding
    // through ps3input_osk_sysutil() still works (docs/input.md).
    if(sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT1, ps3_osk_callback, NULL) == 0) s_osk_registered = 1;
    return 0;
#else
    return -1;      // no OSK off the console; callers treat this as "unavailable"
#endif
}

void ps3input_osk_shutdown(void)
{
#ifdef PS3
    if(s_osk_state != PS3OSK_IDLE)
    {
        oskAbort();
        s_osk_state = PS3OSK_IDLE;
    }
    if(s_osk_registered)
    {
        sysUtilUnregisterCallback(SYSUTIL_EVENT_SLOT1);
        s_osk_registered = 0;
    }
    if(s_osk_container_ok)
    {
        sysMemContainerDestroy(s_osk_container);
        s_osk_container_ok = 0;
    }
#endif
}

int ps3input_osk_open(const char *prompt, const char *starttext)
{
#ifdef PS3
    oskParam param;
    oskInputFieldInfo input;
    int i;

    if(s_osk_state != PS3OSK_IDLE) return 0;            // already up
    if(!s_osk_container_ok && ps3input_osk_init() != 0) return -1;
    s_osk_edit = 0;

    memset(s_osk_prompt, 0, sizeof(s_osk_prompt));
    memset(s_osk_start, 0, sizeof(s_osk_start));
    memset(s_osk_result, 0, sizeof(s_osk_result));
    if(!prompt) prompt = "Enter text";
    for(i = 0; i < PS3INPUT_OSK_TEXT - 1 && prompt[i]; i++) s_osk_prompt[i] = (u16)(unsigned char)prompt[i];
    for(i = 0; i < PS3INPUT_OSK_TEXT - 1 && starttext && starttext[i]; i++) s_osk_start[i] = (u16)(unsigned char)starttext[i];

    memset(&input, 0, sizeof(input));
    input.message = s_osk_prompt;
    input.startText = s_osk_start;
    input.maxLength = PS3INPUT_OSK_TEXT - 1;

    memset(&param, 0, sizeof(param));
    param.allowedPanels = OSK_PANEL_TYPE_ALPHABET | OSK_PANEL_TYPE_NUMERAL | OSK_PANEL_TYPE_URL;
    param.firstViewPanel = OSK_PANEL_TYPE_ALPHABET;
    param.controlPoint.x = 0.0f;
    param.controlPoint.y = 0.0f;
    param.prohibitFlags = 0;

    oskSetKeyLayoutOption(OSK_FULLKEY_PANEL);
    oskSetInitialInputDevice(OSK_DEVICE_PAD);   // pad-driven; a USB keyboard works in the panel too
    oskDisableDimmer();                         // the game keeps rendering behind it

    if(oskLoadAsync(s_osk_container, &param, &input) != 0) return -1;
    s_osk_state = PS3OSK_OPEN;                  // waiting for SYSUTIL_OSK_LOADED
    s_osk_opened = s_core.now;
    return 0;
#else
    (void)prompt;
    (void)starttext;
    return -1;
#endif
}

void ps3input_osk_close(void)
{
#ifdef PS3
    if(s_osk_state == PS3OSK_IDLE) return;
    oskAbort();
    s_osk_state = PS3OSK_IDLE;
    s_osk_edit = 0;
    s_osk_idle_at = s_core.now;
#endif
}

int ps3input_osk_edit(const char *prompt, const char *starttext)
{
#ifdef PS3
    if(s_osk_state != PS3OSK_IDLE) return -1;
    s_osk_edit_ready = 0;
    if(ps3input_osk_open(prompt, starttext) != 0 || s_osk_state == PS3OSK_IDLE) return -1;
    s_osk_edit = 1;
    return 0;
#else
    (void)prompt; (void)starttext;
    return -1;
#endif
}

const char *ps3input_osk_take_edit(void)
{
#ifdef PS3
    if(!s_osk_edit_ready) return NULL;
    s_osk_edit_ready = 0;
    return s_osk_edit_text;
#else
    return NULL;
#endif
}

int ps3input_osk_idle_ms(void)
{
#ifdef PS3
    if(s_osk_state != PS3OSK_IDLE) return 0;
    return s_core.now - s_osk_idle_at;
#else
    return 1 << 30;
#endif
}

int ps3input_osk_active(void)
{
#ifdef PS3
    return s_osk_state != PS3OSK_IDLE ? 1 : 0;
#else
    return 0;
#endif
}

void ps3input_osk_textinput(int on, const char *prompt)
{
    if(!on)
    {
        ps3input_osk_close();
        return;
    }
    if(!s_core.cfg.osk) return;                                             // 0 = never
    if(s_core.cfg.osk == 1 && (s_devices & PS3INPUT_DEV_KEYBOARD)) return;  // 1 = auto: a keyboard is better
    ps3input_osk_open(prompt, NULL);
}

void ps3input_osk_sysutil(unsigned long long status, unsigned long long param)
{
#ifdef PS3
    (void)param;
    ps3_osk_advance((u64)status);
    if(s_osk_state == PS3OSK_DONE)      // confirmed or cancelled: fetch the text, unload
    {
        memset(&s_osk_return, 0, sizeof(s_osk_return));
        s_osk_return.str = s_osk_result;
        s_osk_return.len = PS3INPUT_OSK_TEXT;
        oskUnloadAsync(&s_osk_return);
        s_osk_state = PS3OSK_CLOSING;
        return;
    }
    if((u64)status == SYSUTIL_OSK_UNLOADED && s_osk_state == PS3OSK_IDLE && s_osk_edit)
    {
        // edit mode: confirmed text (possibly empty) replaces the field; cancel leaves it alone
        s_osk_edit = 0;
        s_osk_idle_at = s_core.now;
        if(s_osk_return.res == OSK_OK)
        {
            int i, n = 0;
            for(i = 0; i < (int)s_osk_return.len && i < PS3INPUT_OSK_TEXT - 1 && s_osk_result[i]; i++)
            {
                int ch = (int)s_osk_result[i];
                if(ch >= 32 && ch <= 126) s_osk_edit_text[n++] = (char)ch;
            }
            s_osk_edit_text[n] = '\0';
            s_osk_edit_ready = 1;
        }
        memset(&s_osk_return, 0, sizeof(s_osk_return));
        return;
    }
    if((u64)status == SYSUTIL_OSK_UNLOADED && s_osk_state == PS3OSK_IDLE)
    {
        int typed = 0;
        s_osk_idle_at = s_core.now;
        if(s_osk_return.res == OSK_OK && s_osk_return.len > 0) typed = ps3_osk_queue_text(s_osk_return.str, (int)s_osk_return.len);
        if(typed)
        {
            // Commit as well: the pad map has no RETURN, so a player who typed
            // with the panel could otherwise never execute the command line or
            // confirm a text field.  A real keyboard's RETURN does the same.
            emit_keyex(&s_core, &s_sink, PS3INPUT_EV_KEYDOWN, PS3K_RETURN, 0, 0, 0);
            emit_keyex(&s_core, &s_sink, PS3INPUT_EV_KEYUP, PS3K_RETURN, 0, 0, 0);
        }
        memset(&s_osk_return, 0, sizeof(s_osk_return));
    }
#else
    (void)status;
    (void)param;
#endif
}

// ---------------------------------------------------------------------------
// Raw PSL1GHT device readers (PS3 only)
// ---------------------------------------------------------------------------
#ifdef PS3
// Ports get re-enumerated when a USB device is replugged or a BT pad wakes up,
// so the active port is re-selected every poll and kept while it stays valid.
static int s_kb_port = -1, s_mouse_port = -1, s_pad_port = -1;
static padData s_pad_data;

static void ps3_poll_keyboard(int probe)
{
    KbInfo info;
    KbData data;
    ps3input_kbreport report;
    int i, port, n;

    /* W8-R29: a device class that is absent is re-probed only every 30th
       frame (~0.5 s at 60 fps) instead of paying the info syscall every frame.
       A hot-plug is therefore noticed within half a second, and the held-key
       release below still fires on the probe that sees the disconnect. */
    if(!(s_devices & PS3INPUT_DEV_KEYBOARD) && !probe) return;
    if(ioKbGetInfo(&info) != 0) return;
    if(!info.connected || !info.max)
    {
        if(s_devices & PS3INPUT_DEV_KEYBOARD)
        {
            // Keyboard gone: hand the core an empty press set so held keys release.
            memset(&report, 0, sizeof(report));
            report.raw = 1;
            report.count = 0;
            ps3input_core_kb(&s_core, &report, &s_sink);
        }
        s_devices &= ~PS3INPUT_DEV_KEYBOARD;
        s_kb_port = -1;
        return;
    }

    port = s_kb_port;
    if(port < 0 || port >= (int)PS3INPUT_KB_PORTS || !info.status[port])
    {
        port = -1;
        for(i = 0; i < (int)PS3INPUT_KB_PORTS; i++)
            if(info.status[i]) { port = i; break; }
        if(port < 0) return;
        // Order is load-bearing (ps3 skill §4, entry "USB keyboard gives no
        // input at all"): ioKbSetCodeType(RAW) MUST come before
        // ioKbSetReadMode(PACKET).  Reversed, the read mode is latched against
        // the default code type and every ioKbRead() comes back empty, i.e. the
        // USB keyboard is silently dead while the pad keeps working.  Both
        // reference ports in vendor/samples do it in this order
        // (halo-ps3-port/src/ps3_input.c:282-283,
        // xash3d-platform-ps3/in_ps3.c:605-606); this port had them inverted.
        ioKbSetCodeType(port, KB_CODETYPE_RAW);
        ioKbSetReadMode(port, KB_RMODE_PACKET);
        ioKbClearBuf(port);
        s_kb_port = port;
    }
    s_devices |= PS3INPUT_DEV_KEYBOARD;

    if(ioKbRead(port, &data) != 0) return;

    // W8-S5 diagnostic: the first few non-empty cellKb packets, verbatim.  This
    // is what tells "LV2 gave us nothing" apart from "LV2 gave us codes the HID
    // table does not know": without it both look like a dead keyboard.
    {
        static int w8s5_kbdiag = 0;
        if(data.nb_keycode > 0 && w8s5_kbdiag < 8)
        {
            int di, dn = (int)data.nb_keycode;
            w8s5_kbdiag++;
            printf("ACPS3-INPUT: kb packet n=%d codes=", dn);
            for(di = 0; di < dn && di < 8; di++)
                printf(" %u(0x%X)", (unsigned)data.keycode[di], (unsigned)data.keycode[di]);
            printf(" mkeys=0x%X\n", (unsigned)data.mkey._KbMkeyU.mkeys);
            fflush(stdout);
        }
    }

    memset(&report, 0, sizeof(report));
    report.raw = 1;
    n = (int)data.nb_keycode;
    if(n <= 0)
    {
        report.count = -1;          // PACKET mode: no change, held keys stay down
    }
    else
    {
        if(n > PS3INPUT_KBCODES_MAX) n = PS3INPUT_KBCODES_MAX;
        report.count = n;
        for(i = 0; i < n; i++) report.code[i] = data.keycode[i];
        report.mkeys = (unsigned int)data.mkey._KbMkeyU.mkeys;
        report.caps = (int)data.led._KbLedU._KbLedS.caps_lock;
        report.num = (int)data.led._KbLedU._KbLedS.num_lock;
    }
    ps3input_core_kb(&s_core, &report, &s_sink);
}

static void ps3_poll_mouse(int probe)
{
    mouseInfo info;
    mouseDataList list;
    ps3input_mousereport report;
    unsigned int i, n;
    int got = 0;

    if(!(s_devices & PS3INPUT_DEV_MOUSE) && !probe) return;
    if(ioMouseGetInfo(&info) != 0) return;
    if(!info.connected)
    {
        if(s_devices & PS3INPUT_DEV_MOUSE)
        {
            memset(&report, 0, sizeof(report));
            ps3input_core_mouse(&s_core, &report, &s_sink);
        }
        s_devices &= ~PS3INPUT_DEV_MOUSE;
        s_mouse_port = -1;
        return;
    }

    if(s_mouse_port < 0)
    {
        ioMouseClearBuf(0);
        s_mouse_port = 0;
    }
    s_devices |= PS3INPUT_DEV_MOUSE;

    if(ioMouseGetDataList((u32)s_mouse_port, &list) != 0) return;
    if(!list.count) return;                 // nothing happened this frame

    // A frame can carry several packets; AC's mousemove() takes the frame total.
    memset(&report, 0, sizeof(report));
    n = list.count < (unsigned int)PS3INPUT_MOUSE_MAX ? list.count : (unsigned int)PS3INPUT_MOUSE_MAX;
    for(i = 0; i < n; i++)
    {
        const mouseData *md = &list.list[i];
        if(!md->update) continue;
        got = 1;
        report.dx += (int)md->x_axis;
        report.dy += (int)md->y_axis;
        if(md->wheel > 0) report.wheel++;
        else if(md->wheel < 0) report.wheel--;
        report.buttons = (int)md->buttons;
    }
    if(!got) return;   // no updated packet: leave the button state alone
    ps3input_core_mouse(&s_core, &report, &s_sink);
}

static void ps3_poll_pad(int probe)
{
    padInfo info;
    ps3input_padreport report;
    int i, port;

    if(!(s_devices & PS3INPUT_DEV_PAD) && !probe) return;
    if(ioPadGetInfo(&info) != 0) return;
    if(!info.connected || !info.max)
    {
        if(s_devices & PS3INPUT_DEV_PAD)
        {
            memset(&report, 0, sizeof(report));
            ps3input_core_pad(&s_core, &report, &s_sink);
        }
        s_devices &= ~PS3INPUT_DEV_PAD;
        s_pad_port = -1;
        return;
    }

    port = s_pad_port;
    if(port < 0 || port >= (int)PS3INPUT_PAD_PORTS || !info.status[port])
    {
        port = -1;
        for(i = 0; i < (int)PS3INPUT_PAD_PORTS; i++)
            if(info.status[i]) { port = i; break; }
        if(port < 0) return;
        s_pad_port = port;
    }
    s_devices |= PS3INPUT_DEV_PAD;

    // ioPadGetData() does not zero its output when there is no new input (real
    // hardware, ioQuake3-PS3): keep the last state in a static and never branch
    // on data.len.
    if(ioPadGetData((u32)s_pad_port, &s_pad_data) != 0) return;

    memset(&report, 0, sizeof(report));
    report.buttons =
        (s_pad_data.BTN_SELECT   ? PS3PAD_SELECT   : 0) |
        (s_pad_data.BTN_L3       ? PS3PAD_L3       : 0) |
        (s_pad_data.BTN_R3       ? PS3PAD_R3       : 0) |
        (s_pad_data.BTN_START    ? PS3PAD_START    : 0) |
        (s_pad_data.BTN_UP       ? PS3PAD_UP       : 0) |
        (s_pad_data.BTN_RIGHT    ? PS3PAD_RIGHT    : 0) |
        (s_pad_data.BTN_DOWN     ? PS3PAD_DOWN     : 0) |
        (s_pad_data.BTN_LEFT     ? PS3PAD_LEFT     : 0) |
        (s_pad_data.BTN_L2       ? PS3PAD_L2       : 0) |
        (s_pad_data.BTN_R2       ? PS3PAD_R2       : 0) |
        (s_pad_data.BTN_L1       ? PS3PAD_L1       : 0) |
        (s_pad_data.BTN_R1       ? PS3PAD_R1       : 0) |
        (s_pad_data.BTN_TRIANGLE ? PS3PAD_TRIANGLE : 0) |
        (s_pad_data.BTN_CIRCLE   ? PS3PAD_CIRCLE   : 0) |
        (s_pad_data.BTN_CROSS    ? PS3PAD_CROSS    : 0) |
        (s_pad_data.BTN_SQUARE   ? PS3PAD_SQUARE   : 0);

    // Raw axes are 0..255 with ~128 at centre; the core wants -128..127.
    report.lx = (int)s_pad_data.ANA_L_H - 128;
    report.ly = (int)s_pad_data.ANA_L_V - 128;
    report.rx = (int)s_pad_data.ANA_R_H - 128;
    report.ry = (int)s_pad_data.ANA_R_V - 128;

    ps3input_core_pad(&s_core, &report, &s_sink);
}
#endif // PS3

int ps3input_init(const ps3input_config *cfg)
{
    ps3input_core_init(&s_core, cfg);
    ps3input_flush();
    s_devices = 0;
    s_dropped = 0;
    s_inited = 1;

#ifdef PS3
    s_kb_port = s_mouse_port = s_pad_port = -1;
    memset(&s_pad_data, 0, sizeof(s_pad_data));
    // The OSK container is allocated on first use (ps3input_osk_init(), called
    // by the first text-input request), not here: a keyboard player never pays
    // for its 4 MB.
    s_osk_state = PS3OSK_IDLE;
    s_osk_opened = 0;

    if(s_core.cfg.pad_enabled)
    {
        ioPadInit(MAX_PORT_NUM);
        // PRE_L2/PRE_R2 read 0 unless pressure mode is on (io/pad.h); the button
        // bits used here work without it, but rumble and triggers want it.
        for(int port = 0; port < MAX_PORT_NUM; port++) ioPadSetPressMode(port, PAD_PRESS_MODE_ON);
    }
    if(s_core.cfg.kbm_enabled)
    {
        ioKbInit(1);
        ioMouseInit(2);
    }
    // W8-S5 diagnostic (one line per boot): name the devices LV2's io layer
    // actually reports.  Without it, "the game ignores my keyboard" and "there
    // is no keyboard device" look identical from the log - and under RPCS3 the
    // emulated PS3 keyboard only exists when Input/Output -> Keyboard is a real
    // handler (a Null handler makes every ioKbRead() empty forever, while the
    // pad keeps working).  Printed once, costs one line, and pins the device
    // layer before anything is blamed on the mapping core.
    {
        KbInfo kbinfo;
        mouseInfo mouseinfo;
        padInfo padinfo;
        int kbport = -1, mouseport = -1, padport = -1, i;
        int kbrc = ioKbGetInfo(&kbinfo);
        int mouserc = ioMouseGetInfo(&mouseinfo);
        int padrc = ioPadGetInfo(&padinfo);
        if(kbrc == 0) for(i = 0; i < MAX_PORT_NUM; i++) if(kbinfo.status[i]) { kbport = i; break; }
        if(mouserc == 0) for(i = 0; i < MAX_PORT_NUM; i++) if(mouseinfo.status[i]) { mouseport = i; break; }
        if(padrc == 0) for(i = 0; i < MAX_PORT_NUM; i++) if(padinfo.status[i]) { padport = i; break; }
        printf("ACPS3-INPUT: io devices kb rc=%d connected=%d max=%d port=%d | "
               "mouse rc=%d connected=%d port=%d | pad rc=%d connected=%d max=%d port=%d\n",
               kbrc, kbrc == 0 ? (int)kbinfo.connected : -1, kbrc == 0 ? (int)kbinfo.max : -1, kbport,
               mouserc, mouserc == 0 ? (int)mouseinfo.connected : -1, mouseport,
               padrc, padrc == 0 ? (int)padinfo.connected : -1, padrc == 0 ? (int)padinfo.max : -1, padport);
        fflush(stdout);
    }
#endif
    return 0;
}

void ps3input_shutdown(void)
{
#ifdef PS3
    ps3input_osk_shutdown();        // abort a panel still up, free the container
    ioPadEnd();
    ioKbEnd();
    ioMouseEnd();
    s_kb_port = s_mouse_port = s_pad_port = -1;
#endif
    ps3input_flush();
    s_devices = 0;
    s_inited = 0;
}

int ps3input_poll(int now)
{
#ifdef PS3
    /* W8-R44: with `inlog=1` every stage of the poll is timed and reported on one
       ACPS3-IN line per frame (capped), so the ACPS3-PASS "inp" bucket can be
   split into kb / mouse / pad / osk+repeat instead of one number. */
    const int dbg = acps3_dbg_inlog;
    unsigned long long u[6] = { 0, 0, 0, 0, 0, 0 };
    unsigned ev0 = 0, mot0 = 0;
    int dx0 = 0, dy0 = 0;
    static unsigned poll_n = 0;
    if(dbg)
    {
        u[0] = acps3_microseconds();
        ev0 = s_ev_total; mot0 = s_ev_motion; dx0 = s_mot_dx; dy0 = s_mot_dy;
    }
#endif
    if(!s_inited) return -1;
    s_core.now = now;
    /* W8-R28: how long this frame is in wall-clock terms, for the look scaling
       (see stick_look()).  Clamped at both ends: 0 would be a frame that covers
       no time, and a stall (map load, screenshot, the file browser) must not
       whip the view round by 300 ms worth of stick. */
    if(s_core.dtlast)
    {
        int dt = now - s_core.dtlast;
        if(dt < 1) dt = 1;
        if(dt > 100) dt = 100;
        s_core.dt = dt;
    }
    s_core.dtlast = now;
#ifdef PS3
    if(dbg) u[1] = acps3_microseconds();
    /* W8-R29: `probe` is due every 30th iteration, so an absent device costs
       no syscall at all on the other 29. */
    {
        static int tick = 0;
        int probe = (++tick % 30) == 0;
        if(s_core.cfg.kbm_enabled)
        {
            ps3_poll_keyboard(probe);
            if(dbg) u[2] = acps3_microseconds();
            ps3_poll_mouse(probe);
            if(dbg) u[3] = acps3_microseconds();
        }
        if(s_core.cfg.pad_enabled) ps3_poll_pad(probe);
        if(dbg) u[4] = acps3_microseconds();
    }
    // The OSK owns the sysutil callback queue while its panel is up (wave 3).
    if(s_osk_state != PS3OSK_IDLE) ps3_osk_pump(now);
    if(dbg) u[5] = acps3_microseconds();
#endif
    // Held keys repeat SDL-style; AC forwards the repeats only where it wants
    // them (keyrepeatmask: console + menus), see ps3input_core_repeat().
    if(s_core.cfg.key_repeat_delay > 0) ps3input_core_repeat(&s_core, &s_sink);
#ifdef PS3
    if(dbg)
    {
        unsigned long long u6 = acps3_microseconds();
        if(poll_n < 6000)
            acps3_bootlogf("ACPS3-IN p=%u kb=%u mouse=%u pad=%u osk=%u rep=%u tot=%u ev=%u+%u key=%u mot=%u+%u dx=%d dy=%d dt=%d\n",
                           poll_n,
                           (unsigned)(u[2]-u[1]), (unsigned)(u[3]-u[2]),
                           (unsigned)(u[4]-u[3]), (unsigned)(u[5]-u[4]),
                           (unsigned)(u6-u[5]), (unsigned)(u6-u[0]),
                           s_ev_total, s_ev_total-ev0, s_ev_key,
                           s_ev_motion, s_ev_motion-mot0,
                           s_mot_dx-dx0, s_mot_dy-dy0, s_core.dt);
        poll_n++;
    }
#endif
    (void)now;
    return 0;
}

int ps3input_rumble(int small, int large)
{
#ifdef PS3
    padActParam act;
    if(s_pad_port < 0) return -1;
    memset(&act, 0, sizeof(act));
    act.small_motor = small ? 1 : 0;      // DS3's small motor is on/off only
    act.large_motor = (u8)(large < 0 ? 0 : (large > 255 ? 255 : large));
    return ioPadSetActDirect((u32)s_pad_port, &act) == 0 ? 0 : -1;
#else
    (void)small;
    (void)large;
    return -1;
#endif
}

// ---------------------------------------------------------------------------
// SDL2 (SDL_PSL1GHT) event path
// ---------------------------------------------------------------------------
int ps3input_sdl_button_code(int button)
{
    // Mirrors src/main.cpp:993 exactly: -(button > 3 ? button + 4 : button).
    if(button <= 0) return 0;
    return -(button > 3 ? button + 4 : button);
}

int ps3input_sdevent_to_events(const ps3input_sdevent *in, ps3input_event *out, int max)
{
    ps3input_event ev;

    if(!in || !out || max <= 0) return 0;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp = in->timestamp;
    ev.x = ev.y = -1;

    switch(in->type)
    {
        case PS3SDL_QUIT:
            ev.type = PS3INPUT_EV_QUIT;
            break;

        case PS3SDL_KEYDOWN:
        case PS3SDL_KEYUP:
        {
            int sym = in->keysym;
            // SDL 2.0.5 dead-key bug workaround, same as src/main.cpp:871.
            if(sym == PS3K_SCANCODE_MASK && in->scancode) sym |= in->scancode;
            if(!sym) return 0;
            ev.type = in->type == PS3SDL_KEYDOWN ? PS3INPUT_EV_KEYDOWN : PS3INPUT_EV_KEYUP;
            ev.key = sym;
            ev.scancode = in->scancode;
            ev.mods = in->keymod;
            ev.repeat = in->repeat;
            ev.down = in->type == PS3SDL_KEYDOWN;
            break;
        }

        case PS3SDL_TEXTINPUT:
            ev.type = PS3INPUT_EV_TEXT;
            copytext(ev.text, in->text);
            if(!ev.text[0]) return 0;
            break;

        case PS3SDL_MOUSEMOTION:
            ev.type = PS3INPUT_EV_MOUSEMOTION;
            ev.dx = in->xrel;
            ev.dy = in->yrel;
            ev.x = in->x;
            ev.y = in->y;
            break;

        case PS3SDL_MOUSEBUTTONDOWN:
        case PS3SDL_MOUSEBUTTONUP:
            ev.type = in->type == PS3SDL_MOUSEBUTTONDOWN ? PS3INPUT_EV_MOUSEBUTTONDOWN : PS3INPUT_EV_MOUSEBUTTONUP;
            ev.key = ps3input_sdl_button_code(in->button);
            ev.down = in->type == PS3SDL_MOUSEBUTTONDOWN;
            if(!ev.key) return 0;
            break;

        case PS3SDL_MOUSEWHEEL:
            if(!in->wheely) return 0;
            ev.type = PS3INPUT_EV_MOUSEWHEEL;
            ev.wheel = in->wheely > 0 ? 1 : -1;
            ev.key = in->wheely > 0 ? PS3INPUT_MOUSE_WHEELUP : PS3INPUT_MOUSE_WHEELDOWN;
            break;

        default:
            return 0;   // SDL_WINDOWEVENT and friends: AC handles them itself
    }

    out[0] = ev;
    return 1;
}

#ifdef PS3INPUT_WITH_SDL
#include <SDL.h>

int ps3input_sdl_mirror(const void *sdl_event, ps3input_sdevent *out)
{
    const SDL_Event *e = (const SDL_Event *)sdl_event;

    if(!e || !out) return 0;
    memset(out, 0, sizeof(*out));
    out->type = e->type;
    out->x = out->y = -1;

    switch(e->type)
    {
        case SDL_QUIT:
            return 1;

        case SDL_KEYDOWN:
        case SDL_KEYUP:
            out->keysym = (int)e->key.keysym.sym;
            out->scancode = (int)e->key.keysym.scancode;
            out->keymod = (int)e->key.keysym.mod;
            out->repeat = (int)e->key.repeat;
            out->keydown = e->key.state == SDL_PRESSED;
            out->timestamp = (int)e->key.timestamp;
            return 1;

        case SDL_TEXTINPUT:
            copytext(out->text, e->text.text);
            out->timestamp = (int)e->text.timestamp;
            return 1;

        case SDL_MOUSEMOTION:
            out->xrel = e->motion.xrel;
            out->yrel = e->motion.yrel;
            out->x = e->motion.x;
            out->y = e->motion.y;
            out->timestamp = (int)e->motion.timestamp;
            return 1;

        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            out->button = e->button.button;
            out->buttondown = e->button.state == SDL_PRESSED;
            out->x = e->button.x;
            out->y = e->button.y;
            out->timestamp = (int)e->button.timestamp;
            return 1;

        case SDL_MOUSEWHEEL:
            out->wheelx = e->wheel.x;
            out->wheely = e->wheel.y;
            out->timestamp = (int)e->wheel.timestamp;
            return 1;

        default:
            return 0;
    }
}

int ps3input_sdl_translate(const void *sdl_event, ps3input_event *out, int max)
{
    ps3input_sdevent mirror;
    if(!ps3input_sdl_mirror(sdl_event, &mirror)) return 0;
    return ps3input_sdevent_to_events(&mirror, out, max);
}

int ps3input_sdl_pump(void)
{
    SDL_Event e;
    int total = 0;
    while(SDL_PollEvent(&e))
    {
        ps3input_event ev[2];
        int n = ps3input_sdl_translate(&e, ev, 2), i;
        for(i = 0; i < n; i++) { queue_emit(NULL, &ev[i]); total++; }
    }
    return total;
}
#endif // PS3INPUT_WITH_SDL
