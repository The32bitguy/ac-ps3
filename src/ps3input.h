// ps3input.h - PS3 input layer for AssaultCube 1.3.0.2 (wave-2 module W2-E).
//
// AC consumes input through one place: checkinput() in src/main.cpp, which
// drains SDL_PollEvent() and calls
//     keypress(keycode, scancode, isdown, mod)   // src/console.cpp:596
//     mousemove(dx, dy)                          // src/physics.cpp:913
//     processtextinput(text)                     // src/console.cpp:583
//     quit()                                     // SDL_QUIT
// plus the SDL_TEXTINPUT mute rule (textinputmask / textinputtime,
// src/main.cpp:876-882) and the click-to-grab gate around mouse buttons.
//
// On PS3 there is no SDL event source for raw HID: the USB keyboard, the USB
// mouse and the DS3/Sixaxis pad arrive through PSL1GHT's io/kb.h, io/mouse.h and
// io/pad.h (see vendor/samples/xash3d-platform-ps3/in_ps3.c).  This module
// turns those three sources - and optionally SDL2's own events (SDL_PSL1GHT) -
// into the same four calls above, with no edit to any existing src file.
//
// Structure (everything device-independent is PURE and host-tested in
// tools/tests/input_test.cpp):
//
//   raw report structs        ps3input_kbreport / _mousereport / _padreport
//        |                    (filled by the device layer, or by the test)
//        v
//   mapping core              ps3input_core_*()  keymap tables, deadzone and
//        |                    edge detection, stick -> keys/mouse-delta
//        v
//   sink                      ps3input_sink -> the module's own event ring
//        |                    (ps3input_queue_sink())
//        v
//   AC event queue            ps3input_next()  -> wave 3 injects into keypress()
//
// The PSL1GHT readers live behind #ifdef PS3 (ps3input_poll()); on any other
// platform the same API exists and simply produces no events, so wave 3 can
// wire it in unconditionally and still build the host client.
//
// Build switches
//   PS3                 raw PSL1GHT device readers (io/kb.h, io/mouse.h, io/pad.h)
//   PS3INPUT_WITH_SDL   SDL2 (SDL_PSL1GHT) event translator; the SDL_Event is
//                       passed as const void* so this header never includes SDL
//                       (src/platform.h stays the single SDL include point)
//
// See docs/input.md for the API walk-through, the full DS3 layout and the
// exact wave-3 call sites.

#ifndef PS3INPUT_H
#define PS3INPUT_H

#define PS3INPUT_HID_MAX        256     // one slot per USB HID usage id
#define PS3INPUT_QUEUE_MAX      64      // queued AC events (2-3 frames' worth)
#define PS3INPUT_TEXT_MAX       32      // same size as SDL_TEXTINPUTEVENT_TEXT_SIZE
#define PS3INPUT_KBCODES_MAX    16      // held usages in one report (kb.h allows 62)
#define PS3INPUT_MOUSE_MAX      8       // mouseDataList holds MOUSE_MAX_DATA_LIST
#define PS3INPUT_PADKEYS        16      // distinct AC keys the pad map can hold
#define PS3INPUT_OSK_TEXT       256     // OSK result buffer, UCS-2, incl. terminator

// ---------------------------------------------------------------------------
// AC keycode space
//
// AC keycodes ARE SDL2 SDLK_* values (src/console.cpp writekeymap(), and
// config/keymap.cfg is written with them).  The subset below is duplicated here
// so the mapping core compiles without SDL.  Every value was dumped from the
// SDL2 headers this port builds against
// (/opt/ps3dev/portlibs/ppu/include/SDL2/SDL_keycode.h, via scripts/wsl.sh) and
// is asserted one by one in tools/tests/input_test.cpp, so a typo here cannot
// go unnoticed.  AC also treats negative codes as mouse buttons, see
// SDL_AC_BUTTON_* in src/cube.h - those are duplicated below as PS3INPUT_MOUSE_*.
// ---------------------------------------------------------------------------
enum
{
    PS3K_UNKNOWN        = 0,

    PS3K_BACKSPACE      = 8,
    PS3K_TAB            = 9,
    PS3K_RETURN         = 13,
    PS3K_ESCAPE         = 27,
    PS3K_SPACE          = 32,
    PS3K_QUOTE          = 39,
    PS3K_COMMA          = 44,
    PS3K_MINUS          = 45,
    PS3K_PERIOD         = 46,
    PS3K_SLASH          = 47,
    PS3K_0              = 48,
    PS3K_1              = 49,
    PS3K_2              = 50,
    PS3K_3              = 51,
    PS3K_4              = 52,
    PS3K_5              = 53,
    PS3K_6              = 54,
    PS3K_7              = 55,
    PS3K_8              = 56,
    PS3K_9              = 57,
    PS3K_SEMICOLON      = 59,
    PS3K_EQUALS         = 61,
    PS3K_LEFTBRACKET    = 91,
    PS3K_BACKSLASH      = 92,
    PS3K_RIGHTBRACKET   = 93,
    PS3K_BACKQUOTE      = 96,

    PS3K_a              = 97,
    PS3K_b              = 98,
    PS3K_c              = 99,
    PS3K_d              = 100,
    PS3K_e              = 101,
    PS3K_f              = 102,
    PS3K_g              = 103,
    PS3K_h              = 104,
    PS3K_i              = 105,
    PS3K_j              = 106,
    PS3K_k              = 107,
    PS3K_l              = 108,
    PS3K_m              = 109,
    PS3K_n              = 110,
    PS3K_o              = 111,
    PS3K_p              = 112,
    PS3K_q              = 113,
    PS3K_r              = 114,
    PS3K_s              = 115,
    PS3K_t              = 116,
    PS3K_u              = 117,
    PS3K_v              = 118,
    PS3K_w              = 119,
    PS3K_x              = 120,
    PS3K_y              = 121,
    PS3K_z              = 122,

    PS3K_DELETE         = 127,

    PS3K_CAPSLOCK       = 1073741881,
    PS3K_F1             = 1073741882,
    PS3K_F2             = 1073741883,
    PS3K_F3             = 1073741884,
    PS3K_F4             = 1073741885,
    PS3K_F5             = 1073741886,
    PS3K_F6             = 1073741887,
    PS3K_F7             = 1073741888,
    PS3K_F8             = 1073741889,
    PS3K_F9             = 1073741890,
    PS3K_F10            = 1073741891,
    PS3K_F11            = 1073741892,
    PS3K_F12            = 1073741893,
    PS3K_PRINTSCREEN    = 1073741894,
    PS3K_SCROLLLOCK     = 1073741895,
    PS3K_PAUSE          = 1073741896,
    PS3K_INSERT         = 1073741897,
    PS3K_HOME           = 1073741898,
    PS3K_PAGEUP         = 1073741899,
    PS3K_END            = 1073741901,
    PS3K_PAGEDOWN       = 1073741902,
    PS3K_RIGHT          = 1073741903,
    PS3K_LEFT           = 1073741904,
    PS3K_DOWN           = 1073741905,
    PS3K_UP             = 1073741906,
    PS3K_NUMLOCKCLEAR   = 1073741907,
    PS3K_KP_DIVIDE      = 1073741908,
    PS3K_KP_MULTIPLY    = 1073741909,
    PS3K_KP_MINUS       = 1073741910,
    PS3K_KP_PLUS        = 1073741911,
    PS3K_KP_ENTER       = 1073741912,
    PS3K_KP_1           = 1073741913,
    PS3K_KP_2           = 1073741914,
    PS3K_KP_3           = 1073741915,
    PS3K_KP_4           = 1073741916,
    PS3K_KP_5           = 1073741917,
    PS3K_KP_6           = 1073741918,
    PS3K_KP_7           = 1073741919,
    PS3K_KP_8           = 1073741920,
    PS3K_KP_9           = 1073741921,
    PS3K_KP_0           = 1073741922,
    PS3K_KP_PERIOD      = 1073741923,

    PS3K_LCTRL          = 1073742048,
    PS3K_LSHIFT         = 1073742049,
    PS3K_LALT           = 1073742050,
    PS3K_LGUI           = 1073742051,
    PS3K_RCTRL          = 1073742052,
    PS3K_RSHIFT         = 1073742053,
    PS3K_RALT           = 1073742054,
    PS3K_RGUI           = 1073742055
};

// SDL2 keymod bits (SDL_Keymod, same header), carried in ps3input_event.mods.
enum
{
    PS3K_MOD_NONE   = 0x0000,
    PS3K_MOD_LSHIFT = 0x0001,
    PS3K_MOD_RSHIFT = 0x0002,
    PS3K_MOD_LCTRL  = 0x0040,
    PS3K_MOD_RCTRL  = 0x0080,
    PS3K_MOD_LALT   = 0x0100,
    PS3K_MOD_RALT   = 0x0200,
    PS3K_MOD_LGUI   = 0x0400,
    PS3K_MOD_RGUI   = 0x0800,
    PS3K_MOD_NUM    = 0x1000,
    PS3K_MOD_CAPS   = 0x2000
};

#define PS3K_MOD_SHIFT  (PS3K_MOD_LSHIFT | PS3K_MOD_RSHIFT)
#define PS3K_MOD_CTRL   (PS3K_MOD_LCTRL | PS3K_MOD_RCTRL)
#define PS3K_MOD_ALT    (PS3K_MOD_LALT | PS3K_MOD_RALT)
#define PS3K_SCANCODE_MASK (1 << 30)

// AC mouse button codes, i.e. src/cube.h's SDL_AC_BUTTON_*.  AC's keypress()
// takes these as a NEGATIVE keycode (src/main.cpp:993 does the -1/-2/-3/-8...
// conversion for SDL mouse buttons itself; this module hands out the finished
// AC code instead so wave 3 has no arithmetic to get wrong).
enum
{
    PS3INPUT_MOUSE_LEFT      = -1,
    PS3INPUT_MOUSE_MIDDLE    = -2,
    PS3INPUT_MOUSE_RIGHT     = -3,
    PS3INPUT_MOUSE_WHEELUP   = -4,
    PS3INPUT_MOUSE_WHEELDOWN = -5,
    PS3INPUT_MOUSE_WHEELRIGHT = -6,
    PS3INPUT_MOUSE_WHEELLEFT = -7
};

// ---------------------------------------------------------------------------
// Events, the queue's currency
// ---------------------------------------------------------------------------
enum ps3input_eventtype
{
    PS3INPUT_EV_NONE = 0,
    PS3INPUT_EV_KEYDOWN,        // .key = AC keycode (SDLK_*), .scancode, .mods
    PS3INPUT_EV_KEYUP,          // .key = AC keycode (SDLK_*), .scancode, .mods
    PS3INPUT_EV_TEXT,           // .text = UTF-8, -> processtextinput()
    PS3INPUT_EV_MOUSEMOTION,    // .dx/.dy relative deltas, -> mousemove()
    PS3INPUT_EV_MOUSEBUTTONDOWN,// .key = PS3INPUT_MOUSE_* (negative), -> keypress()
    PS3INPUT_EV_MOUSEBUTTONUP,  // .key = PS3INPUT_MOUSE_*
    PS3INPUT_EV_MOUSEWHEEL,     // .wheel = +1 up / -1 down
    PS3INPUT_EV_QUIT            // -> quit()
};

struct ps3input_event
{
    int type;                   // PS3INPUT_EV_*
    int key;                    // AC keycode, or PS3INPUT_MOUSE_* for buttons
    int scancode;               // SDL scancode (HID usage) when known, else 0
    int mods;                   // PS3K_MOD_* bits at the time of the event
    int down;                   // 1 pressed / 0 released
    int dx, dy;                 // MOUSEMOTION relative delta
    int x, y;                   // MOUSEMOTION absolute position (-1 = unknown)
    int wheel;                  // MOUSEWHEEL +1/-1
    int repeat;                 // SDL semantics: 1 = auto-repeat (AC filters it)
    char text[PS3INPUT_TEXT_MAX]; // TEXT payload, NUL-terminated
    int timestamp;              // ms, same clock the main loop passes in
};

// Event sink: the mapping core never touches the queue directly, so the test can
// capture events in an array while production code uses ps3input_queue_sink().
struct ps3input_sink
{
    void *user;
    void (*emit)(void *user, const ps3input_event *ev);
};

// ---------------------------------------------------------------------------
// Raw reports - what a device driver layer produces.  The three structs are
// deliberately plain: the host test fills them by hand, the PS3 readers fill
// them from ioKbRead()/ioMouseGetDataList()/ioPadGetData().
// ---------------------------------------------------------------------------

// USB keyboard.  PSL1GHT reports RAW codes that are USB HID usage ids (see
// io/kb.h's KB_RAWKEY_* macros), and in KB_RMODE_PACKET a read with
// nb_keycode == 0 means "no change" - not "all keys released".  count < 0 models
// exactly that "no packet" read: the core then leaves its held-key set alone.
struct ps3input_kbreport
{
    unsigned short code[PS3INPUT_KBCODES_MAX]; // HID usages (raw) or ASCII chars
    int count;                  // entries in code[], or -1 for "no packet"
    int raw;                    // 1 = code[] holds HID usages, 0 = ASCII chars
    unsigned int mkeys;         // io/kb.h KbMkey bits, see PS3KB_MKEY_*
    int caps, num;              // from io/kb.h KbLed bits
};

// io/kb.h KbMkey modifier bits (KbMkey union layout).
enum
{
    PS3KB_MKEY_LCTRL  = 1 << 0,
    PS3KB_MKEY_LSHIFT = 1 << 1,
    PS3KB_MKEY_LALT   = 1 << 2,
    PS3KB_MKEY_LWIN   = 1 << 3,
    PS3KB_MKEY_RCTRL  = 1 << 4,
    PS3KB_MKEY_RSHIFT = 1 << 5,
    PS3KB_MKEY_RALT   = 1 << 6,
    PS3KB_MKEY_RWIN   = 1 << 7
};

// io/mouse.h mouseData.  buttons bit0 = left, bit1 = right, bit2 = middle
// (the order in_ps3.c's Mouse_Frame() relies on); wheel +1/-1 per notch.
// A frame may contain several mouseData packets - the device layer sums the
// axes into one report, which is exactly AC's mousemove(dx, dy) accumulation.
struct ps3input_mousereport
{
    int dx, dy, wheel;
    int buttons;
    int absolute;               // 1 = x/y valid (SDL path), 0 = relative only
    int x, y;
};

// io/pad.h padData, decoded.  Buttons use PS3PAD_* below; axes are -128..127
// with 0 = centre (the reader subtracts 128 from the raw 0..255 ANA_* values),
// lx/ly = left stick (ly < 0 = stick up = forward), rx/ry = right stick
// (rx > 0 = right = look right, ry < 0 = up = look up).
struct ps3input_padreport
{
    unsigned int buttons;
    int lx, ly, rx, ry;
};

// Pad button bits.  Bit order matches PS3's digital1/digital2 bytes, so the PS3
// reader is a straight copy of PAD_CTRL_*/BTN_* and the doc table lines up with
// io/pad.h.
enum
{
    PS3PAD_SELECT   = 1 << 0,   // digital1 bit0  PAD_CTRL_SELECT
    PS3PAD_L3       = 1 << 1,   // digital1 bit1  PAD_CTRL_L3
    PS3PAD_R3       = 1 << 2,   // digital1 bit2  PAD_CTRL_R3
    PS3PAD_START    = 1 << 3,   // digital1 bit3  PAD_CTRL_START
    PS3PAD_UP       = 1 << 4,   // digital1 bit4  PAD_CTRL_UP
    PS3PAD_RIGHT    = 1 << 5,   // digital1 bit5  PAD_CTRL_RIGHT
    PS3PAD_DOWN     = 1 << 6,   // digital1 bit6  PAD_CTRL_DOWN
    PS3PAD_LEFT     = 1 << 7,   // digital1 bit7  PAD_CTRL_LEFT
    PS3PAD_L2       = 1 << 8,   // digital2 bit0  PAD_CTRL_L2
    PS3PAD_R2       = 1 << 9,   // digital2 bit1  PAD_CTRL_R2
    PS3PAD_L1       = 1 << 10,  // digital2 bit2  PAD_CTRL_L1
    PS3PAD_R1       = 1 << 11,  // digital2 bit3  PAD_CTRL_R1
    PS3PAD_TRIANGLE = 1 << 12,  // digital2 bit4  PAD_CTRL_TRIANGLE
    PS3PAD_CIRCLE   = 1 << 13,  // digital2 bit5  PAD_CTRL_CIRCLE
    PS3PAD_CROSS    = 1 << 14,  // digital2 bit6  PAD_CTRL_CROSS
    PS3PAD_SQUARE   = 1 << 15   // digital2 bit7  PAD_CTRL_SQUARE
};

// Left-stick digital movement bits produced by the core.
enum
{
    PS3MOVE_FORWARD = 1 << 0,
    PS3MOVE_BACK    = 1 << 1,
    PS3MOVE_LEFT    = 1 << 2,
    PS3MOVE_RIGHT   = 1 << 3
};

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------
struct ps3input_config
{
    // Left stick -> W/A/S/D.  Press at move_threshold, release at move_release
    // (hysteresis, so a stick resting near the edge does not chatter).
    int move_threshold;         // default 56 of 128
    int move_release;           // default 40

    // Right stick -> mouse delta.  look_deadzone is the radial dead zone,
    // look_release its hysteresis; look_speed is the AC mouse delta produced per
    // poll at full deflection (AC's mousemove() multiplies by sensitivity/33).
    int look_deadzone;          // default 20
    int look_release;           // default 8
    int look_speed;             // default 24

    int invert_look_y;          // default 0; 1 flips the right stick's Y
    int pad_enabled;            // default 1
    int mouse_scale;            // default 1; multiplies USB mouse deltas
    int text_mode;              // default 1; emit PS3INPUT_EV_TEXT for printables
    int kbm_enabled;            // default 1; USB keyboard + mouse readers

    // Key auto-repeat (wave 3).  The module synthesises SDL-style repeats for
    // keys that stay held, marked repeat = 1; AC's own filter
    // ("if(!repeat || keyrepeatmask) keypress()", src/main.cpp:926) decides
    // whether they reach the game, so the console and the menus get held-arrow
    // scrolling while the game keeps seeing one press per physical press.
    // delay 0 disables the whole thing (SDL's defaults are 500 / 32).
    int key_repeat_delay;       // default 400 ms before the first repeat
    int key_repeat_interval;    // default 50 ms between repeats

    // System on-screen keyboard (wave 3, PS3 only - see ps3input_osk_*()).
    // 0 = never, 1 = only when no USB keyboard is present (default), 2 = always.
    int osk;
};

void ps3input_config_defaults(ps3input_config *cfg);

// ---------------------------------------------------------------------------
// Mapping tables (pure data + pure lookups)
// ---------------------------------------------------------------------------

// USB HID usage (io/kb.h KB_RAWKEY_*) -> AC keycode, 0 when unmapped.
int ps3input_hid_to_key(unsigned int hid);

// SDL scancode for a HID usage.  SDL2 uses the same USB usage ids for the
// standard key set, so this is the identity for 0x04..0x63 (verified in the
// test); it exists so callers do not have to assume it.
int ps3input_hid_to_scancode(unsigned int hid);

// Printable character for a HID usage under the US-101 layout, 0 if the usage
// is not printable.  shift/caps come from the modifier state.
int ps3input_hid_to_char(unsigned int hid, int shift, int caps);

// PS3KB_MKEY_* bit -> PS3K_MOD_* bit, or 0.
int ps3input_mkey_to_mod(int mkey);

// Printable ASCII (as delivered when io/kb.h is in ASCII code type) -> HID usage,
// so the ASCII and RAW keyboard paths converge on one table.  0 if unknown.
int ps3input_char_to_hid(int c);

// One row of the DS3 layout.  The table itself is the single source of truth for
// docs/input.md's mapping table and for the core's button dispatch.
struct ps3input_padmap
{
    int bit;                    // PS3PAD_*
    int key;                    // AC keycode injected, negative = mouse button
    const char *button;         // DS3 button name
    const char *action;         // AC default binding that results
};

extern const struct ps3input_padmap ps3input_padmap[];
extern const int ps3input_padmap_count;

// ---------------------------------------------------------------------------
// Mapping core - pure, no devices, no globals
// ---------------------------------------------------------------------------
struct ps3input_core
{
    ps3input_config cfg;

    // keyboard
    unsigned char kbheld[PS3INPUT_HID_MAX];     // usages currently held
    int shift, ctrl, alt, caps, num;            // modifier state

    // mouse
    int mousebtn;                               // bit0 left, bit1 right, bit2 middle

    // pad
    int movedir;                                // PS3MOVE_* currently pressed
    int lookaccx, lookaccy;                     // sub-unit delta remainders
    int lookactivex, lookactivey;                // per-axis look dead zone hysteresis
    unsigned char padkeyheld[PS3INPUT_PADKEYS]; // press count per pad-mapped AC key

    // auto-repeat bookkeeping (see ps3input_core_repeat())
    int kbnextrepeat[PS3INPUT_HID_MAX];         // absolute ms the next repeat is due, 0 = none
    int padnextrepeat[PS3INPUT_PADKEYS];        // same, for pad-mapped AC keys

    int now;                                    // timestamp handed to events

    // W8-R28: milliseconds since the previous ps3input_poll(), i.e. how much
    // wall-clock time this frame is meant to cover.  The right stick's look is
    // scaled by it (see stick_look()), so aiming speed is per second instead of
    // per frame: with vsync off the loop's frame time varies, and an unscaled
    // stick would make aim speed follow it.  0 (host tests, direct core calls)
    // means "one 60 Hz frame", which is the pre-R28 behaviour.
    int dt;                                     // ms, 0 = unscaled
    int dtlast;                                 // ms of the previous poll, 0 = none yet
};

void ps3input_core_init(ps3input_core *core, const ps3input_config *cfg);
// Release everything the core believes is held (focus loss, device disconnect):
// emits the matching KEYUP/MOUSEBUTTONUP events through sink.
void ps3input_core_reset(ps3input_core *core, ps3input_sink *sink);

void ps3input_core_kb(ps3input_core *core, const ps3input_kbreport *report, ps3input_sink *sink);
void ps3input_core_mouse(ps3input_core *core, const ps3input_mousereport *report, ps3input_sink *sink);
void ps3input_core_pad(ps3input_core *core, const ps3input_padreport *report, ps3input_sink *sink);
void ps3input_core_quit(ps3input_core *core, ps3input_sink *sink);

// Synthesise key auto-repeat for everything still held (wave 3).  Call once per
// frame after the device readers, i.e. from ps3input_poll(): a key held for
// cfg.key_repeat_delay ms then re-emits KEYDOWN with repeat = 1 every
// cfg.key_repeat_interval ms until it is released.  Pure - the host test drives
// it by setting core->now.
void ps3input_core_repeat(ps3input_core *core, ps3input_sink *sink);

// ---------------------------------------------------------------------------
// System on-screen keyboard (PS3 only)
//
// AC asks for text through textinput(on, mask) (src/main.cpp:806), used by the
// console/chat (TI_CONSOLE) and the menu text fields (TI_MENU).  A DS3-only
// player has no keyboard, so wave 3 mirrors the xash3d PS3 sample
// (vendor/samples/xash3d-platform-ps3/ps3_osk.c): when AC turns text input on
// the firmware OSK panel is opened, and whatever it returns is queued as
// PS3INPUT_EV_TEXT - the exact same path a USB keyboard's text takes, so AC's
// 5 ms mute rule and processtextinput() need no special case.
//
// Everything is a no-op off PS3 (ps3input_osk_open() returns -1), so the client
// calls the hook unconditionally.
// ---------------------------------------------------------------------------
int  ps3input_osk_init(void);           // allocate the OSK memory container; 0 = usable
void ps3input_osk_shutdown(void);       // abort a panel still up, free the container
int  ps3input_osk_open(const char *prompt, const char *starttext);  // 0 = panel opened
void ps3input_osk_close(void);          // cancel a panel still up
int  ps3input_osk_edit(const char *prompt, const char *starttext);  // r110: open for a menu field; 0 = opening
const char *ps3input_osk_take_edit(void);  // r110: the confirmed text of an edit panel, once; NULL = none (yet)
int  ps3input_osk_idle_ms(void);        // r110: ms since the last panel closed (0 while one is up)
int  ps3input_osk_active(void);         // 1 while the panel is open (input must not double up)
// AC's text-input state changed (textinputmask went 0 -> non-zero or back).
// Opens/closes the panel according to cfg.osk and the attached devices.
void ps3input_osk_textinput(int on, const char *prompt);
// Forward one sysutil status/param pair from the platform layer's sysutil
// callback (SYSUTIL_OSK_LOADED / _DONE / _UNLOADED / ...); any other status is
// ignored, so the caller can forward everything.
void ps3input_osk_sysutil(unsigned long long status, unsigned long long param);

// ---------------------------------------------------------------------------
// SDL2 (SDL_PSL1GHT) event path
//
// Two layers: ps3input_sdevent is a POD mirror of the SDL_Event fields the AC
// event loop reads, and ps3input_sdevent_to_events() is the pure translator the
// host test drives.  Under PS3INPUT_WITH_SDL, ps3input_sdl_translate() fills the
// mirror from a real SDL_Event (passed as void* to keep SDL out of this header)
// and ps3input_sdl_pump() drains SDL's queue into this module's queue.
// ---------------------------------------------------------------------------
enum
{
    PS3SDL_QUIT          = 0x100,
    PS3SDL_WINDOWEVENT   = 0x200,
    PS3SDL_KEYDOWN       = 0x300,
    PS3SDL_KEYUP         = 0x301,
    PS3SDL_TEXTINPUT     = 0x303,
    PS3SDL_MOUSEMOTION   = 0x400,
    PS3SDL_MOUSEBUTTONDOWN = 0x401,
    PS3SDL_MOUSEBUTTONUP   = 0x402,
    PS3SDL_MOUSEWHEEL    = 0x403
};

struct ps3input_sdevent
{
    unsigned int type;          // PS3SDL_*
    int keysym, scancode;       // event.key.keysym.sym / .scancode
    int keymod, repeat;         // event.key.keysym.mod / event.key.repeat
    int keydown;                // event.key.state == SDL_PRESSED
    int xrel, yrel, x, y;       // event.motion.*
    int button, buttondown;     // event.button.button (1-based) / .state
    int wheelx, wheely;         // event.wheel.x / .y
    int timestamp;              // event.*.timestamp
    char text[PS3INPUT_TEXT_MAX]; // event.text.text
};

// Pure: translate one mirrored SDL event into 0..max AC events.  Returns the
// number written.
int ps3input_sdevent_to_events(const ps3input_sdevent *in, ps3input_event *out, int max);

// SDL mouse button number (1..16) -> AC mouse button code (PS3INPUT_MOUSE_*),
// reproducing src/main.cpp:993's -(button > 3 ? button + 4 : button).
int ps3input_sdl_button_code(int button);

#ifdef PS3INPUT_WITH_SDL
// Fill the mirror from a real SDL_Event; 0 when the event is not one AC consumes.
int ps3input_sdl_mirror(const void *sdl_event, ps3input_sdevent *out);
// Translate one SDL_Event into 0..max AC events.
int ps3input_sdl_translate(const void *sdl_event, ps3input_event *out, int max);
// SDL_PollEvent() everything pending into this module's queue.
int ps3input_sdl_pump(void);
#endif

// ---------------------------------------------------------------------------
// Device layer + AC event queue
// ---------------------------------------------------------------------------

// Device presence bits returned by ps3input_devices().
enum
{
    PS3INPUT_DEV_KEYBOARD = 1 << 0,
    PS3INPUT_DEV_MOUSE    = 1 << 1,
    PS3INPUT_DEV_PAD      = 1 << 2
};

// Sink that appends to the module's queue; returns the sink to pass to the core.
ps3input_sink *ps3input_queue_sink(void);

// Open the devices (PS3) / do nothing (host).  Returns 0 on success, -1 when the
// platform layer is not available - callers may ignore both: poll() then simply
// yields no events.
int ps3input_init(const ps3input_config *cfg);
void ps3input_shutdown(void);

// Read every device once and queue the resulting AC events.  now is the main
// loop's millisecond clock (SDL_GetTicks-like) and is copied into each event's
// timestamp, which AC's SDL_TEXTINPUT mute rule needs.  Returns 0, or -1 if the
// module was never initialised.
int ps3input_poll(int now);

int ps3input_pending(void);                 // events waiting
int ps3input_next(ps3input_event *ev);      // 1 = popped, 0 = queue empty
void ps3input_flush(void);                  // drop everything queued
int ps3input_devices(void);                 // PS3INPUT_DEV_* bits
unsigned int ps3input_dropped(void);        // events dropped on queue overflow
const ps3input_core *ps3input_state(void);  // read-only, for HUD prompts/debug

// DS3 rumble (small = on/off, large = 0..255).  No-op off PS3.
int ps3input_rumble(int small, int large);

#endif // PS3INPUT_H
