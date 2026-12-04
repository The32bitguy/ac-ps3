// input_test.cpp - host unit tests for the PS3 input layer (src/ps3input.cpp).
//
// No devices, no SDL, no PS3: the suite feeds hand-built raw reports (HID
// usages, mouse packets, pad state) through the pure mapping core and asserts
// the AC events that come out - keycodes, accumulated mouse deltas, stick dead
// zones, and button edge detection.  It also pins the SDLK_*/SDL_* constants
// this module duplicates against the values dumped from the SDL2 headers the
// PS3 build uses (/opt/ps3dev/portlibs/ppu/include/SDL2/), and drives the SDL2
// event translator through its POD mirror, so a wrong constant or a mapping
// regression fails here instead of on the console.
//
// Build & run, from the repo root:
//   tools/tests/input_test.sh
// which compiles src/ps3input.cpp and this file with
//   g++ -std=c++03 -Wall -Wextra -O2 -Isrc
// and runs the binary.  Build log and run output are pasted into docs/input.md.

#include <stdio.h>
#include <string.h>

#include "ps3input.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if(!ok) failures++;
}

static void checkEq(int got, int want, const char *what)
{
    bool ok = got == want;
    printf("  [%s] %s (got %d, want %d)\n", ok ? "PASS" : "FAIL", what, got, want);
    checks++;
    if(!ok) failures++;
}

static void section(const char *name)
{
    printf("\n== %s ==\n", name);
}

// ---------------------------------------------------------------------------
// Event capture sink: the core is pure, so the test owns the event list.
// ---------------------------------------------------------------------------
#define MAXCAP 256
static ps3input_event cap[MAXCAP];
static int capn = 0;

static void capsink(void *user, const ps3input_event *ev)
{
    (void)user;
    if(capn < MAXCAP) cap[capn] = *ev;
    capn++;
}

static ps3input_sink CAP = { NULL, capsink };

static void capreset(void)
{
    memset(cap, 0, sizeof(cap));
    capn = 0;
}

static int capcount(void)
{
    return capn;
}

static const ps3input_event *capAt(int i)
{
    return (i >= 0 && i < capn && i < MAXCAP) ? &cap[i] : NULL;
}

// short description of an event, for failure messages
static const char *evname(const ps3input_event *ev)
{
    static char buf[64];
    if(!ev)
    {
        strcpy(buf, "<none>");
        return buf;
    }
    switch(ev->type)
    {
        case PS3INPUT_EV_KEYDOWN:       strcpy(buf, "KEYDOWN"); break;
        case PS3INPUT_EV_KEYUP:         strcpy(buf, "KEYUP"); break;
        case PS3INPUT_EV_TEXT:          strcpy(buf, "TEXT"); break;
        case PS3INPUT_EV_MOUSEMOTION:   strcpy(buf, "MOTION"); break;
        case PS3INPUT_EV_MOUSEBUTTONDOWN: strcpy(buf, "BTNDOWN"); break;
        case PS3INPUT_EV_MOUSEBUTTONUP: strcpy(buf, "BTNUP"); break;
        case PS3INPUT_EV_MOUSEWHEEL:    strcpy(buf, "WHEEL"); break;
        case PS3INPUT_EV_QUIT:          strcpy(buf, "QUIT"); break;
        default:                        strcpy(buf, "?"); break;
    }
    return buf;
}

static const char *typenameOf(int type)
{
    ps3input_event probe;
    memset(&probe, 0, sizeof(probe));
    probe.type = type;
    return evname(&probe);
}

static void checkEvent(int i, int type, int key, const char *what)
{
    const ps3input_event *ev = capAt(i);
    bool ok = ev && ev->type == type && (key == 0 || ev->key == key);
    printf("  [%s] %s (event %d: %s key %d, want %s key %d)\n",
           ok ? "PASS" : "FAIL", what, i, evname(ev), ev ? ev->key : 0,
           typenameOf(type), key);
    checks++;
    if(!ok) failures++;
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------
static ps3input_core core;
static ps3input_config cfg;

static void setup(void)
{
    capreset();
    ps3input_config_defaults(&cfg);
    ps3input_core_init(&core, &cfg);
    core.now = 1000;
}

static void setupWith(const ps3input_config *c)
{
    capreset();
    ps3input_core_init(&core, c);
    core.now = 1000;
}

static void feedkb(const unsigned short *codes, int n, unsigned int mkeys, int caps)
{
    ps3input_kbreport r;
    int i;
    memset(&r, 0, sizeof(r));
    r.raw = 1;
    r.count = n < 0 ? -1 : (n > PS3INPUT_KBCODES_MAX ? PS3INPUT_KBCODES_MAX : n);
    for(i = 0; i < r.count; i++) r.code[i] = codes[i];
    r.mkeys = mkeys;
    r.caps = caps;
    ps3input_core_kb(&core, &r, &CAP);
}

static void feedkey(unsigned short hid)
{
    feedkb(&hid, 1, 0, 0);
}

static void feednone(void)
{
    ps3input_kbreport r;
    memset(&r, 0, sizeof(r));
    r.raw = 1;
    r.count = 0;
    ps3input_core_kb(&core, &r, &CAP);
}

static void feednominal(void)   // "no packet" (io/kb.h PACKET mode, nb_keycode == 0)
{
    ps3input_kbreport r;
    memset(&r, 0, sizeof(r));
    r.raw = 1;
    r.count = -1;
    ps3input_core_kb(&core, &r, &CAP);
}

static void feedmouse(int dx, int dy, int buttons, int wheel)
{
    ps3input_mousereport r;
    memset(&r, 0, sizeof(r));
    r.dx = dx;
    r.dy = dy;
    r.buttons = buttons;
    r.wheel = wheel;
    ps3input_core_mouse(&core, &r, &CAP);
}

static void feedpad(unsigned int buttons, int lx, int ly, int rx, int ry)
{
    ps3input_padreport r;
    memset(&r, 0, sizeof(r));
    r.buttons = buttons;
    r.lx = lx;
    r.ly = ly;
    r.rx = rx;
    r.ry = ry;
    ps3input_core_pad(&core, &r, &CAP);
}

// left stick only
static void feedstick(int lx, int ly)
{
    feedpad(0, lx, ly, 0, 0);
}

// ---------------------------------------------------------------------------
// 1. AC keycode constants
//    Every expected value below was dumped out of the SDL2 headers this port
//    builds against (ps3dev, /opt/ps3dev/portlibs/ppu/include/SDL2/SDL_keycode.h)
//    with a small printf program, so this section is the authority for the
//    duplicated enum in ps3input.h.
// ---------------------------------------------------------------------------
static void test_keycodes(void)
{
    section("AC keycode constants (SDL2 values)");

    checkEq(PS3K_UNKNOWN, 0, "SDLK_UNKNOWN");
    checkEq(PS3K_BACKSPACE, 8, "SDLK_BACKSPACE");
    checkEq(PS3K_TAB, 9, "SDLK_TAB");
    checkEq(PS3K_RETURN, 13, "SDLK_RETURN");
    checkEq(PS3K_ESCAPE, 27, "SDLK_ESCAPE");
    checkEq(PS3K_SPACE, 32, "SDLK_SPACE");
    checkEq(PS3K_QUOTE, 39, "SDLK_QUOTE");
    checkEq(PS3K_COMMA, 44, "SDLK_COMMA");
    checkEq(PS3K_MINUS, 45, "SDLK_MINUS");
    checkEq(PS3K_PERIOD, 46, "SDLK_PERIOD");
    checkEq(PS3K_SLASH, 47, "SDLK_SLASH");
    checkEq(PS3K_0, 48, "SDLK_0");
    checkEq(PS3K_9, 57, "SDLK_9");
    checkEq(PS3K_SEMICOLON, 59, "SDLK_SEMICOLON");
    checkEq(PS3K_EQUALS, 61, "SDLK_EQUALS");
    checkEq(PS3K_LEFTBRACKET, 91, "SDLK_LEFTBRACKET");
    checkEq(PS3K_BACKSLASH, 92, "SDLK_BACKSLASH");
    checkEq(PS3K_RIGHTBRACKET, 93, "SDLK_RIGHTBRACKET");
    checkEq(PS3K_BACKQUOTE, 96, "SDLK_BACKQUOTE");
    checkEq(PS3K_a, 97, "SDLK_a");
    checkEq(PS3K_z, 122, "SDLK_z");
    checkEq(PS3K_DELETE, 127, "SDLK_DELETE");
    checkEq(PS3K_CAPSLOCK, 1073741881, "SDLK_CAPSLOCK");
    checkEq(PS3K_F1, 1073741882, "SDLK_F1");
    checkEq(PS3K_F12, 1073741893, "SDLK_F12");
    checkEq(PS3K_PRINTSCREEN, 1073741894, "SDLK_PRINTSCREEN");
    checkEq(PS3K_SCROLLLOCK, 1073741895, "SDLK_SCROLLLOCK");
    checkEq(PS3K_PAUSE, 1073741896, "SDLK_PAUSE");
    checkEq(PS3K_INSERT, 1073741897, "SDLK_INSERT");
    checkEq(PS3K_HOME, 1073741898, "SDLK_HOME");
    checkEq(PS3K_PAGEUP, 1073741899, "SDLK_PAGEUP");
    checkEq(PS3K_END, 1073741901, "SDLK_END");
    checkEq(PS3K_PAGEDOWN, 1073741902, "SDLK_PAGEDOWN");
    checkEq(PS3K_RIGHT, 1073741903, "SDLK_RIGHT");
    checkEq(PS3K_LEFT, 1073741904, "SDLK_LEFT");
    checkEq(PS3K_DOWN, 1073741905, "SDLK_DOWN");
    checkEq(PS3K_UP, 1073741906, "SDLK_UP");
    checkEq(PS3K_NUMLOCKCLEAR, 1073741907, "SDLK_NUMLOCKCLEAR");
    checkEq(PS3K_KP_DIVIDE, 1073741908, "SDLK_KP_DIVIDE");
    checkEq(PS3K_KP_MULTIPLY, 1073741909, "SDLK_KP_MULTIPLY");
    checkEq(PS3K_KP_MINUS, 1073741910, "SDLK_KP_MINUS");
    checkEq(PS3K_KP_PLUS, 1073741911, "SDLK_KP_PLUS");
    checkEq(PS3K_KP_ENTER, 1073741912, "SDLK_KP_ENTER");
    checkEq(PS3K_KP_1, 1073741913, "SDLK_KP_1");
    checkEq(PS3K_KP_0, 1073741922, "SDLK_KP_0");
    checkEq(PS3K_KP_PERIOD, 1073741923, "SDLK_KP_PERIOD");
    checkEq(PS3K_LCTRL, 1073742048, "SDLK_LCTRL");
    checkEq(PS3K_LSHIFT, 1073742049, "SDLK_LSHIFT");
    checkEq(PS3K_LALT, 1073742050, "SDLK_LALT");
    checkEq(PS3K_RCTRL, 1073742052, "SDLK_RCTRL");
    checkEq(PS3K_RSHIFT, 1073742053, "SDLK_RSHIFT");
    checkEq(PS3K_RALT, 1073742054, "SDLK_RALT");
    checkEq(PS3K_SCANCODE_MASK, 1073741824, "SDLK_SCANCODE_MASK");
    checkEq(PS3K_MOD_LSHIFT, 0x0001, "KMOD_LSHIFT");
    checkEq(PS3K_MOD_LCTRL, 0x0040, "KMOD_LCTRL");
    checkEq(PS3K_MOD_LALT, 0x0100, "KMOD_LALT");
    checkEq(PS3K_MOD_CAPS, 0x2000, "KMOD_CAPS");

    // AC's own mouse button codes (src/cube.h SDL_AC_BUTTON_*)
    checkEq(PS3INPUT_MOUSE_LEFT, -1, "SDL_AC_BUTTON_LEFT");
    checkEq(PS3INPUT_MOUSE_MIDDLE, -2, "SDL_AC_BUTTON_MIDDLE");
    checkEq(PS3INPUT_MOUSE_RIGHT, -3, "SDL_AC_BUTTON_RIGHT");
    checkEq(PS3INPUT_MOUSE_WHEELUP, -4, "SDL_AC_BUTTON_WHEELUP");
    checkEq(PS3INPUT_MOUSE_WHEELDOWN, -5, "SDL_AC_BUTTON_WHEELDOWN");
    checkEq(PS3INPUT_MOUSE_WHEELRIGHT, -6, "SDL_AC_BUTTON_WHEELRIGHT");
    checkEq(PS3INPUT_MOUSE_WHEELLEFT, -7, "SDL_AC_BUTTON_WHEELLEFT");
}

// ---------------------------------------------------------------------------
// 2. HID -> AC key / scancode / char tables
// ---------------------------------------------------------------------------
static void test_hid(void)
{
    section("USB HID usage -> AC keycode");

    checkEq(ps3input_hid_to_key(0x04), PS3K_a, "0x04 (A)");
    checkEq(ps3input_hid_to_key(0x1A), PS3K_w, "0x1A (W)");
    checkEq(ps3input_hid_to_key(0x1E), PS3K_1, "0x1E (1)");
    checkEq(ps3input_hid_to_key(0x27), PS3K_0, "0x27 (0)");
    checkEq(ps3input_hid_to_key(0x28), PS3K_RETURN, "0x28 (Enter)");
    checkEq(ps3input_hid_to_key(0x29), PS3K_ESCAPE, "0x29 (Escape)");
    checkEq(ps3input_hid_to_key(0x2A), PS3K_BACKSPACE, "0x2A (Backspace)");
    checkEq(ps3input_hid_to_key(0x2B), PS3K_TAB, "0x2B (Tab)");
    checkEq(ps3input_hid_to_key(0x2C), PS3K_SPACE, "0x2C (Space)");
    checkEq(ps3input_hid_to_key(0x35), PS3K_BACKQUOTE, "0x35 (` / ~)  [AC: key_commandline]");
    checkEq(ps3input_hid_to_key(0x3A), PS3K_F1, "0x3A (F1)");
    checkEq(ps3input_hid_to_key(0x45), PS3K_F12, "0x45 (F12)");
    checkEq(ps3input_hid_to_key(0x4C), PS3K_DELETE, "0x4C (Delete)");
    checkEq(ps3input_hid_to_key(0x4F), PS3K_RIGHT, "0x4F (Right arrow)");
    checkEq(ps3input_hid_to_key(0x50), PS3K_LEFT, "0x50 (Left arrow)");
    checkEq(ps3input_hid_to_key(0x51), PS3K_DOWN, "0x51 (Down arrow)");
    checkEq(ps3input_hid_to_key(0x52), PS3K_UP, "0x52 (Up arrow)");
    checkEq(ps3input_hid_to_key(0x58), PS3K_KP_ENTER, "0x58 (KP Enter)");
    checkEq(ps3input_hid_to_key(0xE1), PS3K_LSHIFT, "0xE1 (Left Shift)");
    checkEq(ps3input_hid_to_key(0xE5), PS3K_RSHIFT, "0xE5 (Right Shift)");
    checkEq(ps3input_hid_to_key(0x00), PS3K_UNKNOWN, "0x00 (no event) unmapped");
    checkEq(ps3input_hid_to_key(0x99), PS3K_UNKNOWN, "0x99 unmapped");

    checkEq(ps3input_hid_to_scancode(0x04), 4, "scancode of A == 4");
    checkEq(ps3input_hid_to_scancode(0x29), 41, "scancode of Escape == 41");
    checkEq(ps3input_hid_to_scancode(0x4F), 79, "scancode of Right == 79");
    checkEq(ps3input_hid_to_scancode(0xE1), 225, "scancode of LShift == 225");
    checkEq(ps3input_hid_to_scancode(0x00), 0, "no scancode for 0x00");

    section("USB HID usage -> printable char (US-101)");
    checkEq(ps3input_hid_to_char(0x04, 0, 0), 'a', "a");
    checkEq(ps3input_hid_to_char(0x04, 1, 0), 'A', "shift+a");
    checkEq(ps3input_hid_to_char(0x04, 0, 1), 'A', "caps+a");
    checkEq(ps3input_hid_to_char(0x04, 1, 1), 'a', "shift+caps+a");
    checkEq(ps3input_hid_to_char(0x1E, 0, 0), '1', "1");
    checkEq(ps3input_hid_to_char(0x1E, 1, 0), '!', "shift+1");
    checkEq(ps3input_hid_to_char(0x1E, 0, 1), '1', "caps does not shift digits");
    checkEq(ps3input_hid_to_char(0x33, 1, 0), ':', "shift+;");
    checkEq(ps3input_hid_to_char(0x2C, 0, 0), ' ', "space");
    checkEq(ps3input_hid_to_char(0x29, 1, 1), 0, "Escape is not printable");

    checkEq(ps3input_char_to_hid('q'), 0x14, "ASCII 'q' -> 0x14");
    checkEq(ps3input_char_to_hid('Q'), 0x14, "ASCII 'Q' -> 0x14");
    checkEq(ps3input_char_to_hid('?'), 0x38, "ASCII '?' -> 0x38");
    checkEq(ps3input_mkey_to_mod(PS3KB_MKEY_RSHIFT), PS3K_MOD_RSHIFT, "mkey RShift -> KMOD_RSHIFT");
    checkEq(ps3input_mkey_to_mod(PS3KB_MKEY_LCTRL), PS3K_MOD_LCTRL, "mkey LCtrl -> KMOD_LCTRL");
}

// ---------------------------------------------------------------------------
// 3. Keyboard edge detection, modifiers, text
// ---------------------------------------------------------------------------
static void test_keyboard(void)
{
    unsigned short both[2];
    section("keyboard: press/release edges and text");

    setup();
    feedkey(0x1A);                          // W
    checkEq(capcount(), 2, "W press -> KEYDOWN + TEXT");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_w, "KEYDOWN w");
    checkEvent(1, PS3INPUT_EV_TEXT, 0, "TEXT");
    check(capAt(1) && strcmp(capAt(1)->text, "w") == 0, "text payload is \"w\"");
    checkEq(capAt(0) ? capAt(0)->scancode : -1, 0x1A, "scancode carried on the key event");

    capreset();
    feedkey(0x1A);
    checkEq(capcount(), 0, "holding W repeats nothing (no auto-repeat at this layer)");

    both[0] = 0x1A; both[1] = 0x04;
    capreset();
    feedkb(both, 2, 0, 0);
    checkEq(capcount(), 2, "adding A emits only A");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_a, "KEYDOWN a");

    capreset();
    feednone();
    checkEq(capcount(), 2, "empty packet releases both held keys");
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3K_a, "KEYUP a");
    checkEvent(1, PS3INPUT_EV_KEYUP, PS3K_w, "KEYUP w");

    section("keyboard: io/kb.h PACKET-mode \"no change\" read");

    setup();
    feedkey(0x1A);
    capreset();
    feednominal();
    checkEq(capcount(), 0, "count == -1 emits nothing");
    checkEq(core.kbheld[0x1A], 1, "held key stays held across a no-change read");
    capreset();
    feednone();
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3K_w, "the later empty packet still releases it");

    section("keyboard: modifiers drive the text payload");

    setup();
    capreset();
    feedkb(&both[1], 1, PS3KB_MKEY_LSHIFT, 0);   // shift + A
    checkEq(capcount(), 2, "shift+A -> KEYDOWN + TEXT");
    check(capAt(1) && strcmp(capAt(1)->text, "A") == 0, "shifted text is \"A\"");
    check(capAt(0) && (capAt(0)->mods & PS3K_MOD_SHIFT) != 0, "event carries KMOD_SHIFT");

    setup();
    capreset();
    feedkb(&both[1], 1, 0, 1);                   // caps lock + A
    check(capAt(1) && strcmp(capAt(1)->text, "A") == 0, "caps lock gives \"A\"");

    setup();
    capreset();
    feedkb(&both[1], 1, PS3KB_MKEY_LCTRL, 0);
    check(capAt(0) && (capAt(0)->mods & PS3K_MOD_CTRL) != 0, "event carries KMOD_CTRL");

    section("keyboard: ASCII code type folds onto the same table");

    setup();
    {
        ps3input_kbreport r;
        memset(&r, 0, sizeof(r));
        r.raw = 0;
        r.count = 1;
        r.code[0] = 'e';
        ps3input_core_kb(&core, &r, &CAP);
    }
    checkEq(capcount(), 2, "ASCII 'e' -> KEYDOWN + TEXT");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_e, "ASCII 'e' maps to SDLK_e");
    check(capAt(1) && strcmp(capAt(1)->text, "e") == 0, "text payload \"e\"");

    section("keyboard: text_mode off suppresses TEXT");

    ps3input_config_defaults(&cfg);
    cfg.text_mode = 0;
    setupWith(&cfg);
    feedkey(0x04);
    checkEq(capcount(), 1, "only the KEYDOWN is emitted");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_a, "KEYDOWN a without TEXT");
}

// ---------------------------------------------------------------------------
// 4. Mouse: accumulated deltas, buttons, wheel
// ---------------------------------------------------------------------------
static void test_mouse(void)
{
    section("mouse: relative deltas accumulate the way mousemove() sums them");

    setup();
    feedmouse(3, -2, 0, 0);
    checkEq(capcount(), 1, "one motion event");
    checkEvent(0, PS3INPUT_EV_MOUSEMOTION, 0, "MOUSEMOTION");
    checkEq(capAt(0) ? capAt(0)->dx : 0, 3, "dx 3");
    checkEq(capAt(0) ? capAt(0)->dy : 0, -2, "dy -2");
    checkEq(capAt(0) ? capAt(0)->x : 0, -1, "absolute x unknown on PS3 (-1)");

    capreset();
    feedmouse(4, 7, 0, 0);
    checkEq(capAt(0) ? capAt(0)->dx + 3 : 0, 7, "total dx over two packets is 7");

    capreset();
    feedmouse(0, 0, 0, 0);
    checkEq(capcount(), 0, "no deltas, no motion event");

    section("mouse: button edge detection");
    capreset();
    feedmouse(0, 0, 1, 0);                  // left down
    checkEq(capcount(), 1, "left press");
    checkEvent(0, PS3INPUT_EV_MOUSEBUTTONDOWN, PS3INPUT_MOUSE_LEFT, "MOUSEBUTTONDOWN -1");
    capreset();
    feedmouse(0, 0, 1, 0);
    checkEq(capcount(), 0, "holding the button emits nothing");
    capreset();
    feedmouse(0, 0, 0, 0);
    checkEq(capcount(), 1, "release");
    checkEvent(0, PS3INPUT_EV_MOUSEBUTTONUP, PS3INPUT_MOUSE_LEFT, "MOUSEBUTTONUP -1");

    capreset();
    feedmouse(0, 0, 2, 0);                  // right
    checkEvent(0, PS3INPUT_EV_MOUSEBUTTONDOWN, PS3INPUT_MOUSE_RIGHT, "right button -> AC MOUSE2 (-3)");
    capreset();
    feedmouse(0, 0, 4, 0);                  // middle, right released
    checkEq(capcount(), 2, "right up + middle down");
    checkEvent(1, PS3INPUT_EV_MOUSEBUTTONDOWN, PS3INPUT_MOUSE_MIDDLE, "middle button -> AC MOUSE3 (-2)");

    section("mouse: wheel + sensitivity scaling");
    capreset();
    feedmouse(0, 0, 4, 1);
    checkEq(capcount(), 1, "wheel up");
    checkEvent(0, PS3INPUT_EV_MOUSEWHEEL, PS3INPUT_MOUSE_WHEELUP, "wheel +1 carries WHEELUP");
    checkEq(capAt(0) ? capAt(0)->wheel : 0, 1, "wheel value +1");
    capreset();
    feedmouse(0, 0, 4, -1);
    checkEq(capAt(0) ? capAt(0)->wheel : 0, -1, "wheel value -1");

    ps3input_config_defaults(&cfg);
    cfg.mouse_scale = 2;
    setupWith(&cfg);
    feedmouse(3, -2, 0, 0);
    checkEq(capAt(0) ? capAt(0)->dx : 0, 6, "mouse_scale 2 doubles dx");
    checkEq(capAt(0) ? capAt(0)->dy : 0, -4, "mouse_scale 2 doubles dy");
}

// ---------------------------------------------------------------------------
// 5. DS3 pad: mapping table, buttons, sticks
// ---------------------------------------------------------------------------
static unsigned int rowkeymask(void)
{
    unsigned int mask = 0;
    int i;
    for(i = 0; i < ps3input_padmap_count; i++) mask |= (unsigned int)ps3input_padmap[i].bit;
    return mask;
}

static void test_padmap(void)
{
    int i, j, dupes = 0, badkey = 0, badname = 0;
    section("DS3 mapping table integrity");

    checkEq(ps3input_padmap_count, 16, "16 mapped pad buttons");
    for(i = 0; i < ps3input_padmap_count; i++)
    {
        if(!ps3input_padmap[i].bit) dupes++;
        if(!ps3input_padmap[i].key) badkey++;
        if(!ps3input_padmap[i].button || !ps3input_padmap[i].action) badname++;
        for(j = i + 1; j < ps3input_padmap_count; j++)
            if(ps3input_padmap[i].bit == ps3input_padmap[j].bit) dupes++;
    }
    checkEq(dupes, 0, "every table row has a distinct PS3PAD_* bit");
    checkEq(badkey, 0, "every table row has a non-zero AC keycode");
    checkEq(badname, 0, "every table row is named and documented");
    checkEq((int)rowkeymask(), 0xFFFF, "table covers all 16 PS3PAD_* bits");

    section("DS3 default bindings resolve to real AC actions");
    checkEq(ps3input_hid_to_key(0), PS3K_UNKNOWN, "sanity: unknown usage is 0");
    // CROSS -> SPACE (jump), R1 -> MOUSE1 (attack), START -> ESCAPE, L1 -> LSHIFT (crouch)
    check(ps3input_padmap[0].bit == PS3PAD_CROSS && ps3input_padmap[0].key == PS3K_SPACE, "CROSS = jump");
    check(ps3input_padmap[5].bit == PS3PAD_R1 && ps3input_padmap[5].key == PS3INPUT_MOUSE_LEFT, "R1 = attack");
    check(ps3input_padmap[10].bit == PS3PAD_START && ps3input_padmap[10].key == PS3K_ESCAPE, "START = escape");
    check(ps3input_padmap[4].bit == PS3PAD_L1 && ps3input_padmap[4].key == PS3K_LSHIFT, "L1 = crouch");
}

static void test_padbuttons(void)
{
    section("DS3 buttons -> AC key events (edge detection)");

    setup();
    feedpad(PS3PAD_CROSS, 0, 0, 0, 0);
    checkEq(capcount(), 1, "CROSS press -> one event");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_SPACE, "CROSS = SPACE (jump)");

    capreset();
    feedpad(PS3PAD_CROSS, 0, 0, 0, 0);
    checkEq(capcount(), 0, "holding CROSS repeats nothing");

    capreset();
    feedpad(0, 0, 0, 0, 0);
    checkEq(capcount(), 1, "CROSS release -> one event");
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3K_SPACE, "KEYUP SPACE");

    capreset();
    feedpad(PS3PAD_SQUARE, 0, 0, 0, 0);
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_r, "SQUARE = R (reload)");

    capreset();
    feedpad(PS3PAD_SELECT, 0, 0, 0, 0);
    checkEq(capcount(), 2, "SQUARE up + SELECT down");
    checkEvent(1, PS3INPUT_EV_KEYDOWN, PS3K_TAB, "SELECT = TAB (scores)");

    capreset();
    feedpad(PS3PAD_UP, 0, 0, 0, 0);
    checkEq(capcount(), 2, "SELECT up + D-pad up down");
    checkEvent(1, PS3INPUT_EV_KEYDOWN, PS3K_UP, "D-pad up = UP arrow (forward)");

    section("DS3 buttons sharing one AC key (R1 and R2 both attack)");

    // A pad button mapped to a mouse action is delivered as a KEY event whose
    // key is the negative AC button code: AC's keypress() takes exactly that,
    // and a pad press must not depend on main.cpp's mouse click-to-grab gate.
    setup();
    feedpad(PS3PAD_R1, 0, 0, 0, 0);
    checkEq(capcount(), 1, "R1 alone presses MOUSE1");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3INPUT_MOUSE_LEFT, "R1 -> MOUSE1 codepoint, key down");

    capreset();
    feedpad(PS3PAD_R1 | PS3PAD_R2, 0, 0, 0, 0);
    checkEq(capcount(), 0, "adding R2 does not re-press MOUSE1");

    capreset();
    feedpad(PS3PAD_R2, 0, 0, 0, 0);
    checkEq(capcount(), 0, "releasing R1 while R2 still holds leaves MOUSE1 down");

    capreset();
    feedpad(0, 0, 0, 0, 0);
    checkEq(capcount(), 1, "the last holder releasing emits the single KEYUP");
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3INPUT_MOUSE_LEFT, "MOUSE1 key up");

    section("pad button mapped to a mouse action: CIRCLE = knife (MOUSE3)");
    setup();
    feedpad(PS3PAD_CIRCLE, 0, 0, 0, 0);
    checkEq(capcount(), 1, "CIRCLE presses one button");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3INPUT_MOUSE_MIDDLE, "CIRCLE -> MOUSE3 (-2) key_knifeattack");

    section("pad disabled releases held pad keys");

    setup();
    feedpad(PS3PAD_CROSS, 0, 0, 0, 0);
    capreset();
    core.cfg.pad_enabled = 0;
    feedpad(PS3PAD_CROSS, 0, 0, 0, 0);
    checkEq(capcount(), 1, "pad_enabled = 0 emits the release");
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3K_SPACE, "KEYUP SPACE");
}

static void test_leftstick(void)
{
    section("left stick -> W/A/S/D with dead zone hysteresis");

    setup();
    feedstick(0, 0);
    checkEq(capcount(), 0, "centred stick emits nothing");

    capreset();
    feedstick(0, -100);                     // up = forward
    checkEq(capcount(), 1, "stick up presses forward");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_w, "forward = W");

    capreset();
    feedstick(0, -50);                      // still past move_release (40)
    checkEq(capcount(), 0, "inside the hysteresis band the key stays down");

    capreset();
    feedstick(0, -30);                      // inside move_release
    checkEq(capcount(), 1, "dropping below move_release releases");
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3K_w, "KEYUP W");

    capreset();
    feedstick(-20, 0);                      // 20 < move_threshold (56)
    checkEq(capcount(), 0, "small deflection does nothing");

    capreset();
    feedstick(-100, -100);                  // forward + left
    checkEq(capcount(), 2, "diagonal presses two keys");
    checkEvent(0, PS3INPUT_EV_KEYDOWN, PS3K_w, "diagonal: W");
    checkEvent(1, PS3INPUT_EV_KEYDOWN, PS3K_a, "diagonal: A");

    capreset();
    feedstick(100, 0);                      // right only: W and A release, D presses
    checkEq(capcount(), 3, "W up, A up, D down");
    checkEvent(2, PS3INPUT_EV_KEYDOWN, PS3K_d, "right = D");

    capreset();
    feedstick(0, 0);
    checkEq(capcount(), 1, "centring releases D");
    checkEvent(0, PS3INPUT_EV_KEYUP, PS3K_d, "KEYUP D");
}

static void test_rightstick(void)
{
    section("right stick -> mouse delta, dead zone, hysteresis, accumulation");

    setup();
    feedpad(0, 0, 0, 10, 0);                // inside look_deadzone (20)
    checkEq(capcount(), 0, "inside the dead zone: no motion");

    capreset();
    feedpad(0, 0, 0, 127, 0);
    checkEq(capcount(), 1, "full right deflection: one motion event");
    checkEvent(0, PS3INPUT_EV_MOUSEMOTION, 0, "MOUSEMOTION");
    checkEq(capAt(0) ? capAt(0)->dx : 0, 23, "dx at full deflection = look_speed (24) - rounding");
    checkEq(capAt(0) ? capAt(0)->dy : 0, 0, "dy 0");

    capreset();
    feedpad(0, 0, 0, 15, 0);                // inside deadzone, past deadzone-release (12)
    checkEq(capcount(), 1, "hysteresis keeps a slow stick moving");
    checkEq(capAt(0) ? capAt(0)->dx : 0, 1, "small delta, not zero");
    checkEq(core.lookactivex, 1, "axis still flagged active");

    capreset();
    feedpad(0, 0, 0, 10, 0);                // at/below deadzone-release
    checkEq(capcount(), 0, "below deadzone-release: motion stops");
    checkEq(core.lookactivex, 0, "axis no longer active");

    section("right stick: sub-unit remainders are not lost");

    setup();
    {
        int i, total = 0;
        for(i = 0; i < 6; i++)
        {
            capreset();
            feedpad(0, 0, 0, 21, 0);        // just past the dead zone
            total += capAt(0) ? capAt(0)->dx : 0;
        }
        // Poll 1 enters from outside (dead zone 20) and only fills the remainder;
        // once active the release-edge dead zone (12) applies, so the per-poll
        // magnitude is 9/127 and 6 polls add up to 8 units instead of rounding
        // to zero - which is the whole point of the remainder accumulator.
        checkEq(total, 8, "6 tiny polls accumulate 8 units of motion, not 0");
    }

    section("right stick: vertical look and inversion");

    setup();
    feedpad(0, 0, 0, 0, -127);              // stick up = look up
    checkEq(capAt(0) ? capAt(0)->dy : 0, -23, "stick up gives negative dy (pitch up)");

    ps3input_config_defaults(&cfg);
    cfg.invert_look_y = 1;
    setupWith(&cfg);
    feedpad(0, 0, 0, 0, -127);
    checkEq(capAt(0) ? capAt(0)->dy : 0, 23, "invert_look_y flips dy");
}

// ---------------------------------------------------------------------------
// 6. SDL2 (SDL_PSL1GHT) event translator, driven through its POD mirror
// ---------------------------------------------------------------------------
static void sde(ps3input_sdevent *e, unsigned int type)
{
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->x = e->y = -1;
    e->timestamp = 4242;
}

static void test_sdl(void)
{
    ps3input_sdevent e;
    ps3input_event out[2];

    section("SDL2 event translator");

    sde(&e, PS3SDL_KEYDOWN);
    e.keysym = PS3K_a;
    e.scancode = 4;
    e.keymod = PS3K_MOD_LSHIFT;
    checkEq(ps3input_sdevent_to_events(&e, out, 2), 1, "KEYDOWN translates to one event");
    checkEq(out[0].type, PS3INPUT_EV_KEYDOWN, "type KEYDOWN");
    checkEq(out[0].key, PS3K_a, "key SDLK_a");
    checkEq(out[0].scancode, 4, "scancode 4");
    checkEq(out[0].down, 1, "down flag set");
    checkEq(out[0].mods, PS3K_MOD_LSHIFT, "mods carried");

    sde(&e, PS3SDL_KEYUP);
    e.keysym = PS3K_a;
    ps3input_sdevent_to_events(&e, out, 2);
    checkEq(out[0].type, PS3INPUT_EV_KEYUP, "KEYUP translates to KEYUP");
    checkEq(out[0].down, 0, "down flag clear");

    sde(&e, PS3SDL_KEYDOWN);
    e.keysym = PS3K_SCANCODE_MASK;          // SDL 2.0.5 dead-key bug
    e.scancode = 4;
    ps3input_sdevent_to_events(&e, out, 2);
    checkEq(out[0].key, PS3K_SCANCODE_MASK | 4, "sym == SCANCODE_MASK is repaired from scancode");

    sde(&e, PS3SDL_TEXTINPUT);
    strcpy(e.text, "hi");
    e.timestamp = 900;
    checkEq(ps3input_sdevent_to_events(&e, out, 2), 1, "TEXTINPUT translates");
    checkEq(out[0].type, PS3INPUT_EV_TEXT, "type TEXT");
    check(strcmp(out[0].text, "hi") == 0, "text payload \"hi\"");
    checkEq(out[0].timestamp, 900, "timestamp carried for AC's textinput mute rule");

    sde(&e, PS3SDL_MOUSEMOTION);
    e.xrel = 5; e.yrel = -3; e.x = 10; e.y = 20;
    ps3input_sdevent_to_events(&e, out, 2);
    checkEq(out[0].type, PS3INPUT_EV_MOUSEMOTION, "MOUSEMOTION translates");
    checkEq(out[0].dx, 5, "dx 5");
    checkEq(out[0].dy, -3, "dy -3");
    checkEq(out[0].x, 10, "absolute x kept (needed by AC's WarpMouse filter)");

    sde(&e, PS3SDL_MOUSEBUTTONDOWN);
    e.button = 1;
    ps3input_sdevent_to_events(&e, out, 2);
    checkEq(out[0].type, PS3INPUT_EV_MOUSEBUTTONDOWN, "MOUSEBUTTONDOWN translates");
    checkEq(out[0].key, -1, "SDL button 1 -> AC MOUSE1");

    checkEq(ps3input_sdl_button_code(2), -2, "SDL button 2 = SDL_BUTTON_MIDDLE -> -2");
    checkEq(ps3input_sdl_button_code(3), -3, "SDL button 3 = SDL_BUTTON_RIGHT -> -3");
    checkEq(ps3input_sdl_button_code(4), -8, "SDL button 4 -> AC -(4+4) (main.cpp:993)");
    checkEq(ps3input_sdl_button_code(5), -9, "SDL button 5 -> AC -(5+4)");
    checkEq(ps3input_sdl_button_code(0), 0, "button 0 -> 0");

    sde(&e, PS3SDL_MOUSEWHEEL);
    e.wheely = 1;
    ps3input_sdevent_to_events(&e, out, 2);
    checkEq(out[0].wheel, 1, "wheel up -> +1");
    checkEq(out[0].key, PS3INPUT_MOUSE_WHEELUP, "wheel up carries MOUSE4 code");
    sde(&e, PS3SDL_MOUSEWHEEL);
    checkEq(ps3input_sdevent_to_events(&e, out, 2), 0, "zero wheel produces nothing");

    sde(&e, PS3SDL_QUIT);
    ps3input_sdevent_to_events(&e, out, 2);
    checkEq(out[0].type, PS3INPUT_EV_QUIT, "QUIT translates");

    sde(&e, PS3SDL_WINDOWEVENT);
    checkEq(ps3input_sdevent_to_events(&e, out, 2), 0, "WINDOWEVENT is left to AC");

    sde(&e, PS3SDL_KEYDOWN);
    e.keysym = 0;
    checkEq(ps3input_sdevent_to_events(&e, out, 2), 0, "keycode 0 produces nothing");
}

// ---------------------------------------------------------------------------
// 7. Module-level API on a machine with no devices (the host client case)
// ---------------------------------------------------------------------------
static void test_module(void)
{
    ps3input_config c;
    ps3input_event ev;
    ps3input_sink *qs;
    int i;

    section("module API without devices");

    ps3input_config_defaults(&c);
    checkEq(ps3input_init(&c), 0, "ps3input_init returns 0 on the host");
    checkEq(ps3input_pending(), 0, "queue starts empty");
    checkEq(ps3input_poll(1000), 0, "ps3input_poll succeeds with no devices");
    checkEq(ps3input_pending(), 0, "poll queues nothing without devices");
    checkEq(ps3input_next(&ev), 0, "next() reports an empty queue");
    checkEq(ps3input_devices(), 0, "no devices on the host");
    checkEq(ps3input_rumble(1, 200), -1, "rumble is a no-op off PS3");
    check(ps3input_state() != NULL, "state() is always readable");

    section("queue overflow drops the newest event, keeps order");

    ps3input_flush();
    qs = ps3input_queue_sink();
    memset(&ev, 0, sizeof(ev));
    ev.type = PS3INPUT_EV_TEXT;
    for(i = 0; i < PS3INPUT_QUEUE_MAX + 10; i++)
    {
        ev.wheel = i;
        qs->emit(qs->user, &ev);
    }
    checkEq(ps3input_pending(), PS3INPUT_QUEUE_MAX, "queue holds PS3INPUT_QUEUE_MAX events");
    checkEq((int)ps3input_dropped(), 10, "10 events dropped");
    checkEq(ps3input_next(&ev) && ev.wheel == 0 ? 1 : 0, 1, "oldest event is first (order kept)");

    ps3input_shutdown();
    checkEq(ps3input_poll(2000), -1, "poll after shutdown reports not-initialised");
    checkEq(ps3input_pending(), 0, "shutdown empties the queue");
}

int main(void)
{
    printf("PS3 input layer host tests (src/ps3input.cpp)\n");

    test_keycodes();
    test_hid();
    test_keyboard();
    test_mouse();
    test_padmap();
    test_padbuttons();
    test_leftstick();
    test_rightstick();
    test_sdl();
    test_module();

    printf("\n%d checks, %d failures\n", checks, failures);
    if(failures) printf("RESULT: FAIL\n");
    else printf("RESULT: PASS\n");
    return failures ? 1 : 0;
}
