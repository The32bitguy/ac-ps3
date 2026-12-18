# Input: PSL1GHT pad/keyboard/mouse (and SDL2) -> AssaultCube

Wave-2 module **W2-E**, integrated by **W3-B**.  Status: **module complete and
verified off-console** (host unit tests 251 checks / 0 failures, plus a `ppu-g++`
cross-compile of both the raw-PSL1GHT and the SDL2 build of the module) and
**wired into the client** - section 6 lists the call sites as planned, section 10
records what actually landed in the tree (policies, deviations, verification).

| File | What it is |
|------|------------|
| `src/ps3input.h` | public API: AC keycode subset, event struct, raw report structs, mapping tables, queue + device layer, OSK API |
| `src/ps3input.cpp` | mapping core (pure), key auto-repeat, PSL1GHT readers (`#ifdef PS3`), on-screen keyboard (`#ifdef PS3`), SDL2 event translator (`PS3INPUT_WITH_SDL`) |
| `src/main.cpp` | the four wave-3 call sites: `ps3input_init()`, `ps3input_poll()`, `checkps3input()`, `ps3input_shutdown()`, plus the `textinput()` OSK hook |
| `tools/tests/input_test.cpp`, `tools/tests/input_test.sh` | host unit tests, no devices, deterministic |
| `docs/input.md` | this document |

Design rule followed throughout: **the mapping core is pure** (tables + edge
detection + dead zones), and only the "read io/kb.h, io/mouse.h, io/pad.h"
code sits behind `#ifdef PS3`.  That is what makes a console-only concern
testable on the host, and it is why the host client can link the module
unconditionally: with no `PS3` defined every device reader compiles out and
`ps3input_poll()` simply queues nothing.

---

## 1. What AC 1.3.0.2 actually consumes

Measured from the tree (line numbers are this repo's `src/`):

| AC entry point | Where | What it needs |
|---|---|---|
| `checkinput()` | `src/main.cpp:899`, called once per frame at `src/main.cpp:1615` | drains `SDL_PollEvent()`; the **single** input consumer |
| `keypress(int keycode, int scancode, bool isdown, SDL_Keymod mod)` | `src/console.cpp:596`, declared `src/protos.h:128` | AC keycode = **SDL2 `SDLK_*` value**; negative = mouse button; `scancode` is only a binding fallback (`console.cpp:599`) |
| `SDL_KEYDOWN` / `SDL_KEYUP` handling | `src/main.cpp:919-926` | `if(!event.key.repeat \|\| keyrepeatmask) keypress(...)`; dead-key workaround at `:924` (`sym == SDLK_SCANCODE_MASK` -> `sym \|= scancode`) |
| `SDL_TEXTINPUT` handling | `src/main.cpp:929-933` | `processtextinput(text)` only when `textinputmask` **and** `event.text.timestamp - textinputtime >= 5` ms (mute rule that keeps the `t`/`y` that opened the console out of the buffer) |
| `textinput(bool on, int mask)` / `keyrepeat(bool, int)` | `src/main.cpp:806` / `:800`; used by `saycommand()` `src/console.cpp:325-333` | console/chat turns text input on; `textinputtime = SDL_GetTicks()` at `:813` |
| `processtextinput(const char *)` | `src/console.cpp:584` | UTF-8 text -> `cmdline.say()` or `menusay()` |
| `mousemove(int dx, int dy)` | `src/physics.cpp:913` | relative deltas, summed per frame by `tdx/tdy` (`src/main.cpp:1072-1075`) |
| `SDL_MOUSEMOTION` | `src/main.cpp:1011-1023` | only while `grabinput`; `checkmousemotion()` (`:867`) folds queued motion into the same `dx/dy` |
| `SDL_MOUSEBUTTONUP/DOWN` | `src/main.cpp:1025-1051` | `keypress(-(button > 3 ? button + 4 : button), 0, down)` (`:1048`); the DOWN case is a click-to-grab gate |
| `SDL_MOUSEWHEEL` | `src/main.cpp:1053-1067` | `keypress(WHEELUP/SDL_AC_BUTTON_WHEELLEFT..., true)` then immediately `false` |
| `SDL_QUIT` | `src/main.cpp:915-916` | `quit()` |
| mouse button codes | `src/cube.h:21-27` | `LEFT=-1, MIDDLE=-2, RIGHT=-3, WHEELUP=-4, WHEELDOWN=-5, WHEELRIGHT=-6, WHEELLEFT=-7` (`SDL_AC_BUTTON_*`) |
| `iskeypressed(int)` (modifier queries) | `src/menus.cpp:1109` | `SDL_GetKeyboardState()` - see open items |
| `interceptkey(int)` | `src/main.cpp:831` | ESC interception for `serverbrowser.cpp`/`autodownload.cpp`; drains SDL itself, unaffected by this module |

Consequences that shaped the API:

1. **No new key space.**  Everything the module emits is an SDL2 `SDLK_*`
   value, so `config/keymap.cfg` and every user `bind` keep working byte for
   byte.  The duplicated enum in `ps3input.h` is pinned to the values dumped
   from `/opt/ps3dev/portlibs/ppu/include/SDL2/SDL_keycode.h` by the test
   (`test_keycodes()`), so a drift cannot go unnoticed.
2. **Mouse buttons travel as negative keycodes.**  The module hands out the
   finished `SDL_AC_BUTTON_*` value instead of repeating `main.cpp:1048`'s
   `-(button > 3 ? button + 4 : button)` arithmetic at the call site.  Note
   SDL2's numbering: `SDL_BUTTON_LEFT=1 -> -1`, `SDL_BUTTON_MIDDLE=2 -> -2`,
   `SDL_BUTTON_RIGHT=3 -> -3`, `4 -> -8`, `5 -> -9`.
3. **Text is separate from keys.**  A key event never inserts text; only
   `PS3INPUT_EV_TEXT` does, so AC's 5 ms mute rule and its
   `SDL_StartTextInput/StopTextInput` bookkeeping stay meaningful.

---

## 2. API

```c
#include "ps3input.h"            // after src/platform.h (SDL include point stays there)

ps3input_config cfg;             // NULL => defaults
ps3input_config_defaults(&cfg);
ps3input_init(&cfg);             // opens io/pad.h + io/kb.h + io/mouse.h on PS3

// once per frame, right before checkinput():
ps3input_poll(totalmillis);      // reads the devices, queues AC events

ps3input_event ev;
while(ps3input_next(&ev)) switch(ev.type) { ... }   // inject (see section 6)

ps3input_shutdown();             // in cleanup(), before SDL_Quit()
```

| Function | Purpose |
|---|---|
| `void ps3input_config_defaults(ps3input_config *)` | documented defaults (section 4.5) |
| `int ps3input_init(const ps3input_config *)` | `0` always; device-less builds/hosts just produce no events |
| `int ps3input_poll(int now)` | read every device once; `now` is copied into every event's `timestamp`; returns `-1` if never initialised |
| `int ps3input_next(ps3input_event *)` / `int ps3input_pending(void)` / `void ps3input_flush(void)` | drain the ring (64 events, overflow drops newest, `ps3input_dropped()`) |
| `int ps3input_devices(void)` | `PS3INPUT_DEV_KEYBOARD\|MOUSE\|PAD` bits, refreshed by `poll` (HUD prompts) |
| `const ps3input_core *ps3input_state(void)` | read-only modifier/move state |
| `int ps3input_rumble(int small, int large)` | `ioPadSetActDirect()`; `-1` off PS3 |
| `int ps3input_hid_to_key(unsigned hid)` / `_to_scancode` / `_to_char(hid, shift, caps)` | the keyboard tables |
| `int ps3input_mkey_to_mod(int mkey)`, `int ps3input_char_to_hid(int)` | io/kb.h modifier bits, ASCII fallback |
| `extern const struct ps3input_padmap ps3input_padmap[]` / `ps3input_padmap_count` | the DS3 layout as data (section 4.4 is generated from it) |
| `ps3input_core_*()` | the pure core the tests drive: `_init`, `_reset`, `_kb`, `_mouse`, `_pad`, `_quit` |
| `ps3input_sdevent_to_events()`, `ps3input_sdl_button_code()`, and under `PS3INPUT_WITH_SDL`: `ps3input_sdl_mirror/translate/pump` | SDL2 path (section 5) |

Event struct (all fields always zeroed except the ones the type uses):

| field | meaning |
|---|---|
| `type` | `PS3INPUT_EV_KEYDOWN/KEYUP/TEXT/MOUSEMOTION/MOUSEBUTTONDOWN/MOUSEBUTTONUP/MOUSEWHEEL/QUIT` |
| `key` | AC keycode (`SDLK_*`), or `PS3INPUT_MOUSE_*` for button and wheel events |
| `scancode` | SDL scancode (= HID usage for the standard set), `0` when unknown |
| `mods` | `PS3K_MOD_*` (`KMOD_*` values) at the time of the event |
| `down` | 1 pressed / 0 released |
| `dx, dy`, `x, y` | relative delta and absolute position (`-1` = unknown, PS3 has no cursor) |
| `wheel` | `+1` up / `-1` down |
| `repeat` | SDL repeat flag, so the injector can copy `main.cpp:926` verbatim |
| `text[]` | UTF-8, NUL-terminated; only for `TEXT` |
| `timestamp` | the `now` passed to `ps3input_poll()` (what the text mute rule compares) |

Raw inputs the core understands (this is the "device contract", also what the
test fills):

```c
struct ps3input_kbreport  { unsigned short code[16]; int count; int raw; unsigned mkeys; int caps, num; };
//   count == -1 models io/kb.h KB_RMODE_PACKET's "nb_keycode == 0" = no change
struct ps3input_mousereport { int dx, dy, wheel, buttons; int absolute; int x, y; };
//   buttons bit0 left, bit1 right, bit2 middle (io/mouse.h mouseData order)
struct ps3input_padreport { unsigned buttons; int lx, ly, rx, ry; };
//   axes -128..127, 0 = centre; ly < 0 = stick up = forward; ry < 0 = stick up = look up
```

---

## 3. Keyboard

### 3.1 Where the codes come from

PSL1GHT's `io/kb.h` in `KB_RMODE_PACKET` + `KB_CODETYPE_RAW` reports **USB HID
usage ids** (`KB_RAWKEY_A == 0x04`, ... `KB_RAWKEY_ENTER == 0x28`,
`KB_RAWKEY_ESCAPE == 0x29`, arrows `0x4F..0x52`).  Those are the same numbers
SDL2 calls scancodes, which is why `ps3input_hid_to_scancode()` is the identity
for the standard set - verified in the test (`A -> 4`, `Escape -> 41`,
`Right -> 79`, `LShift -> 225`).

`src/ps3input.cpp` holds one table, `s_keyrows[]`, with
`{ HID usage, AC keycode, char, shifted char }` for all 108 mapped usages (USB HID usage ids)
(letters, digits, punctuation, editing keys, F1-F12, keypad, modifiers).  It is
the only place a mapping is written; `ps3input_hid_to_key`,
`ps3input_hid_to_scancode`, `ps3input_hid_to_char` and the reverse
`ps3input_char_to_hid` (used by the ASCII code-type fallback) all read it.

Representative rows (the full table is in the source):

| HID | Key on a US-101 | AC keycode | AC default bind |
|---|---|---|---|
| `0x04` | A | `SDLK_a` 97 | `left` |
| `0x1A` | W | `SDLK_w` 119 | `forward` |
| `0x1B`..`0x1D` | X Y Z | 120 121 122 | `[]`, `key_teamchat`, `[]` |
| `0x29` | Escape | `SDLK_ESCAPE` 27 | `key_escape` |
| `0x28` | Enter | `SDLK_RETURN` 13 | `[]` (console executes) |
| `0x2B` | Tab | `SDLK_TAB` 9 | `key_showscores` |
| `0x2C` | Space | `SDLK_SPACE` 32 | `jump` |
| `0x35` | backtick / tilde | `SDLK_BACKQUOTE` 96 | `key_commandline` |
| `0x3A..0x45` | F1..F12 | 1073741882..1073741893 | `key_pause`, console docs, ... |
| `0x4F..0x52` | Right/Left/Down/Up | 1073741903..1073741906 | `right`/`left`/`backward`/`forward` |
| `0xE1` / `0xE5` | LShift / RShift | 1073742049 / 1073742053 | `crouch` (LShift) |

### 3.2 Modifiers and text

`io/kb.h` reports Shift/Ctrl/Alt **only** in the `mkey` word and only inside a
packet (an empty read returns zeros), exactly as
`vendor/samples/xash3d-platform-ps3/in_ps3.c:658` documents.  So the core
updates `shift/ctrl/alt/caps/num` from `mkey`/`led` on every packet and then:

- attaches `PS3K_MOD_*` bits to every key event (AC's `keypress` takes them,
  `consolekey()`'s `mod & KMOD_LSHIFT` completion-reset already relies on it),
- emits `TEXT` for printable usages with the US-101 shift/caps form
  (`ps3input_hid_to_char`, table above): `a`/`A`, `1`/`!`, `;`/`:`, and Caps
  Lock swaps the letter pair (then Shift swaps it back).

### 3.3 The PACKET-mode quirk the core models

`in_ps3.c:645` notes that `nb_keycode == 0` means "no change", not "all keys
released" - a release arrives as a packet with fewer codes.  The core takes
`count < 0` for that read and does nothing at all (held keys stay held), while
`count == 0` is a real "nothing is down" packet and releases everything.  The
test drives both cases (`test_keyboard()`), and the PS3 reader maps
`nb_keycode == 0` to `-1`.

---

## 4. DS3 / Sixaxis pad

### 4.1 Two sticks

| Stick | Produces | Parameters (`ps3input_config`) |
|---|---|---|
| Left (`ANA_L_H/V`) | digital `W`/`S`/`A`/`D` key events (so AC's own binds and every menu keep working) | `move_threshold = 56`, `move_release = 40` (per-axis hysteresis of 16/128) |
| Right (`ANA_R_H/V`) | mouse delta -> `mousemove(dx, dy)` | `look_deadzone = 20`, `look_release = 8`, `look_speed = 24` |

Look scaling, per axis:

```
dead = active ? max(0, look_deadzone - look_release) : look_deadzone
mag  = clamp((|v| - dead) * 127 / (127 - dead), 0, 127)          // v outside dead
acc += sign(v) * mag * look_speed ;  dx = acc / 128 ;  acc -= dx * 128
```

The remainder (`acc`) is what keeps a gently deflected stick from rounding to
zero: the test's six polls at `rx = 21` accumulate 8 units of view motion
instead of 0.  `look_speed` is "AC mouse units at full deflection per poll" -
AC's `mousemove()` then applies `sensitivity/33`, so the pad and the mouse end
up on the same scale and share `sensitivity`/`invmouse`.

### 4.2 Buttons -> AC keycodes

The table below is `ps3input_padmap[]` itself (the doc cannot drift from the
code; `test_padmap()` asserts 16 rows, distinct bits, non-zero keys, full
`0xFFFF` coverage).  Bind column = AC's stock default from
`config/resetbinds.cfg`, i.e. **no `config.cfg` edit is needed to play with a
pad**.

| DS3 | `PS3PAD_*` bit | AC keycode sent | Stock bind -> action |
|---|---|---|---|
| CROSS | `1<<14` | `SDLK_SPACE` 32 | `jump` |
| CIRCLE | `1<<13` | `MOUSE3` `-2` | `key_knifeattack` |
| SQUARE | `1<<15` | `SDLK_r` 114 | `reload` |
| TRIANGLE | `1<<12` | `SDLK_1` 49 | `primary` (rifle) — R56, was `secondary` (pistol, key 2) |
| L1 | `1<<10` | `SDLK_LSHIFT` 1073742049 | `crouch` |
| R1 | `1<<11` | `MOUSE1` `-1` | `attack` |
| L2 | `1<<8` | `MOUSE2` `-3` | `altaction` |
| R2 | `1<<9` | `MOUSE1` `-1` + `SDLK_2` 50 | `attack` (second trigger for comfort) and `secondary` (pistol) — R56: selects the pistol and fires when it is already out |
| L3 | `1<<1` | `SDLK_b` 98 | `key_showmenuweapons` |
| R3 | `1<<2` | `SDLK_LALT` 1073742050 | `key_showmap` (full minimap) — R56, was `quicknadethrow` (`g`) |
| START | `1<<3` | `SDLK_ESCAPE` 27 | `key_escape` |
| SELECT | `1<<0` | `SDLK_TAB` 9 | `key_showscores` |
| D-pad up | `1<<4` | `SDLK_UP` 1073741906 | `forward` — R56, was `key_showmap` (LALT) |
| D-pad down | `1<<6` | `SDLK_DOWN` 1073741905 | `backward` |
| D-pad left | `1<<7` | `SDLK_LEFT` 1073741904 | `left` |
| D-pad right | `1<<5` | `SDLK_RIGHT` 1073741903 | `right` |

The bit values equal `io/pad.h`'s `PAD_CTRL_*` layout (digital1 byte = bits
0-7, digital2 byte = bits 8-15), so the PS3 reader is a straight copy of the
`BTN_*` fields and the table reads like the PSL1GHT header.

Two design points worth keeping in mind when the layout is tuned:

- **A pad button mapped to a mouse action is delivered as a `KEY` event whose
  key is the negative AC button code.**  `keypress()` accepts exactly that, and
  it means a pad press does not depend on `main.cpp:1025-1043`'s click-to-grab
  gate (which can only ever open once on a console).
- **Buttons that share a key are aggregated.**  R1 and R2 both press `MOUSE1`;
  the core keeps a per-key press count, so releasing R1 while R2 is still held
  emits *no* release.  `test_padbuttons()` walks that exact sequence.

### 4.3 What the PS3 reader does per frame

`ps3_poll_keyboard()` / `ps3_poll_mouse()` / `ps3_poll_pad()` mirror the proven
shapes in `vendor/samples/xash3d-platform-ps3/in_ps3.c`:

- re-select the active port every frame (`status[i]` walk, sticky when still
  connected) because USB replug / BT wake re-enumerates ports (`in_ps3.c:293`);
- keyboard: `ioKbSetReadMode(port, KB_RMODE_PACKET)` + `ioKbSetCodeType(port,
  KB_CODETYPE_RAW)` + `ioKbClearBuf()` on (re)attach, then `ioKbRead()`;
- mouse: `ioMouseGetDataList(0, &list)` and **sum** the frame's packets into one
  report, which is exactly AC's per-frame `mousemove(dx, dy)` accumulation;
  `wheel` is counted with sign; a frame with no updated packet is ignored so
  button state cannot flicker (`in_ps3.c:715` filters `md->update` the same way);
- pad: `ioPadGetData()` into a **static** `padData` and never branch on
  `data.len` (real hardware does not zero it - `in_ps3.c:687`, `:821`);
  axes become `raw - 128`;
- device removal feeds zeroed reports, so held keys/buttons release instead of
  sticking.

### 4.4 Digital1/digital2 sanity

`io/pad.h` packs `PAD_CTRL_*` into two bytes; the reader copies the named
`BTN_*` bitfields instead of shifting raw words, because the union layout
(`u16 button[]` overlapping the bitfields) is not worth re-deriving.  If a
future change ever moves to the raw word form, the mapping is
`buttons = digital1 | (digital2 << 8)` with exactly the bit order of the table
above.

### 4.5 Defaults

| Field | Default | Meaning |
|---|---|---|
| `move_threshold` | 56 | left stick press point (44 % of full deflection) |
| `move_release` | 40 | release point (hysteresis band 16) |
| `look_deadzone` | 20 | right stick dead zone |
| `look_release` | 8 | hysteresis below the dead zone while already turning |
| `look_speed` | 24 | AC mouse units per poll at full deflection |
| `invert_look_y` | 0 | flips the right stick's Y |
| `pad_enabled` | 1 | pad source on/off (disabling releases held pad keys) |
| `mouse_scale` | 1 | multiplier on USB mouse deltas |
| `text_mode` | 1 | emit `TEXT` for printable keys |
| `kbm_enabled` | 1 | USB keyboard + mouse source on/off |

These are reasoning-derived starting points; nobody has felt them on a DS3 yet
(see open items).

---

## 5. The SDL2 (SDL_PSL1GHT) path

The module can also consume SDL2's own event stream, which is the fallback if
`SDL_PSL1GHT`'s input driver turns out to be better than raw `io/*`:

- `ps3input_sdevent` is a **POD mirror** of the `SDL_Event` fields AC reads
  (`keysym`, `scancode`, `mod`, `repeat`, `state`, `motion.xrel/yrel/x/y`,
  `button`, `wheel`, `timestamp`, `text`).
- `ps3input_sdevent_to_events()` is the **pure** translator and is what the host
  test drives, so the SDL path is unit-tested without SDL.
- With `-DPS3INPUT_WITH_SDL`, `ps3input_sdl_mirror()` fills the mirror from a
  real `SDL_Event` (taken as `const void *` so `ps3input.h` never includes SDL -
  `src/platform.h` stays the single SDL include point), `ps3input_sdl_translate()`
  converts one event, and `ps3input_sdl_pump()` drains SDL's queue into this
  module's queue.

It reproduces the AC-specific details on purpose: the `SDL 2.0.5` dead-key
workaround (`sym == SDLK_SCANCODE_MASK` -> `sym |= scancode`, `main.cpp:924`),
`SDL_AC_BUTTON_*` numbering, wheel sign, and the event timestamp AC's text mute
rule compares.  `SDL_WINDOWEVENT` and friends are deliberately *not* translated:
AC handles those itself.

Two caveats.  The pure translator does not feed the mapping core (it has no
edges to compute) - it produces AC events directly, because SDL already did the
edge detection.  And do not run both sources at once: with
`-DPS3INPUT_WITH_SDL` wave 3 calls `ps3input_sdl_pump()` *instead of*
`ps3input_poll()`, one or the other, never both.

---

## 6. Wave-3 integration: exact call sites

Four insertions in `src/main.cpp`, one optional flag, one build line.  Nothing
else needs to change, and nothing here touches wave-2's other modules.

**6.1 Include** (next to the platform includes at the top of `src/main.cpp`,
i.e. after `platform.h`/`ps3gl` block around line 15-17, inside the client
`#ifndef STANDALONE` region):

```c
#include "ps3input.h"
```

**6.2 Init** - right after the SDL bring-up at `src/main.cpp:1403`:

```c
if(SDL_Init(SDL_INIT_TIMER|SDL_INIT_VIDEO|par)<0) fatal("Unable to initialize SDL");
ps3input_init(NULL);                 // NEW: ioPadInit/ioKbInit/ioMouseInit on PS3
```

**6.3 Poll** - the frame clock is already computed at `src/main.cpp:1613`
(`totalmillis = millis;`); add one line immediately before the existing
`checkinput();` (`src/main.cpp:1615`):

```c
totalmillis = millis;

ps3input_poll(totalmillis);          // NEW: read pad/kb/mouse, queue AC events

checkinput();
```

`totalmillis` is the frame timestamp AC uses everywhere, so `TEXT` events carry
the same clock as `textinputtime` (`main.cpp:813`, `SDL_GetTicks()`-based) and
the 5 ms mute rule behaves exactly as with SDL.

**6.4 Inject** - `checkinput()`'s own loop is `while(events.length() ||
SDL_PollEvent(&event))` (`src/main.cpp:901`), and its accumulated mouse delta is
applied at `src/main.cpp:1072-1075`.  Put the injection just **before** that
tail so our deltas and AC's queued SDL deltas go through `mousemove()` in the
same order AC is used to:

```c
        EVENTDEBUG(if(debugevents >= thres) conoutf("%s", eb));
    }

    checkps3input();                     // NEW - see the helper below

    if(tdx || tdy)
    {
        entropy_add_byte(tdy + 5 * tdx);
        mousemove(tdx, tdy);
    }
```

and the helper itself, next to `checkinput()` (a verbatim mirror of the SDL
cases above it, so reviewers can diff the two):

```c
static void checkps3input()              // PS3 pad / USB kb+mouse -> AC
{
    ps3input_event e;
    while(ps3input_next(&e)) switch(e.type)
    {
        case PS3INPUT_EV_QUIT:
            quit();
            break;

        case PS3INPUT_EV_KEYDOWN:
        case PS3INPUT_EV_KEYUP:
            if(!e.repeat || keyrepeatmask)
                keypress(e.key, e.scancode, e.down != 0, (SDL_Keymod)e.mods);
            break;

        case PS3INPUT_EV_TEXT:
            if(textinputmask && int(e.timestamp - textinputtime) >= 5)
                processtextinput(e.text);
            break;

        case PS3INPUT_EV_MOUSEMOTION:
            if(e.dx || e.dy) mousemove(e.dx, e.dy);
            break;

        case PS3INPUT_EV_MOUSEBUTTONDOWN:
        case PS3INPUT_EV_MOUSEBUTTONUP:
            keypress(e.key, 0, e.down != 0);
            break;

        case PS3INPUT_EV_MOUSEWHEEL:
        {
            int key = e.wheel > 0 ? SDL_AC_BUTTON_WHEELUP : SDL_AC_BUTTON_WHEELDOWN;
            keypress(key, 0, true);      // AC emulates the SDL1 release itself
            keypress(key, 0, false);
            break;
        }
    }
}
```

Notes for the reviewer of that patch:

- `keypress()`'s default `mod = KMOD_NONE` argument exists, so the mouse-button
  case is a two-argument call, same as `main.cpp:1048`.
- Mouse motion is *not* gated on `grabinput`: on a console there is no window
  manager to lose the pointer to, and `resetmousemotion()`/`skipmousemotion()`
  (`main.cpp:804-816`) only exist to fight `SDL_WarpMouse`.  If wave 3 keeps
  both input sources, gate it on `saycommandon`/menu state instead.
- `PS3INPUT_EV_TEXT` intentionally reuses AC's own `textinputmask`/
  `textinputtime` gate instead of inventing a second one.

**6.5 Shutdown** - `cleanup()` is the single exit point (`src/main.cpp:18`) and
calls `SDL_Quit()` at `:42`.  Add one line before it:

```c
    ps3input_shutdown();                 // NEW: ioPadEnd/ioKbEnd/ioMouseEnd
    SDL_Quit();
```

**6.6 Console text input needs no extra work** - `saycommand()`
(`src/console.cpp:325-333`) already calls `textinput(saycommandon, TI_CONSOLE)`,
which sets `textinputmask` and `textinputtime`; our `TEXT` events then satisfy
the same `>= 5 ms` rule at `main.cpp:931`.  Chat (`key_teamchat` -> `saycommand`)
and the menu text fields (`menusay()`) are on the same path.

**6.7 Build**

- `build/Makefile.ps3client` (wave-3 owner): add `src/ps3input.cpp` to the
  client objects.  `PS3` is already defined by that build, which enables the
  `io/kb.h`/`io/mouse.h`/`io/pad.h` readers; no extra link library (pad, kb and
  mouse are in PSL1GHT's base libs) - but `ps3input_rumble()` needs the same
  `ioPadSetActDirect` symbol the sample uses, which is already linked for
  `ioPadGetData`.
- Optional: `-DPS3INPUT_WITH_SDL` to also compile `ps3input_sdl_pump()`, then
  call it instead of `ps3input_poll()` (never both).  It needs `SDL2` include
  path, nothing else.
- `build/Makefile.host`: add `src/ps3input.cpp` to the client link; on the host
  the module compiles to "no devices", so the desktop client keeps using SDL.

**6.8 On-console checklist**

1. `ps3input_devices()` in the debug HUD: `KEYBOARD|MOUSE|PAD` as the hardware
   is plugged in.
2. Pad only, no `config.cfg` edit: CROSS jumps, R1 fires, right stick looks,
   left stick moves, START opens the menu, SELECT shows scores.
3. USB keyboard: `t` opens chat and the letters appear once (no leading `t`);
   `TAB` completes; `LShift+Esc` resets the buffer.
4. Unplug the USB keyboard mid-game: no stuck movement keys (device removal
   feeds an empty report).
5. Rumble call (`ps3input_rumble(1, 200)`) as a smoke test of the pad port.

---

## 7. Host test evidence

`tools/tests/input_test.sh` (host `g++` 15.1.0, `-std=c++03 -Wall -Wextra -O2`,
no warnings):

```
+ /c/mingw64/bin/g++ -std=c++03 -Wall -Wextra -O2 -I<repo>/src -c <repo>/src/ps3input.cpp -o <repo>/build/out/input-test/obj/ps3input.o
+ /c/mingw64/bin/g++ -std=c++03 -Wall -Wextra -O2 -I<repo>/src -c <repo>/tools/tests/input_test.cpp -o <repo>/build/out/input-test/obj/input_test.o
+ /c/mingw64/bin/g++ -o <repo>/build/out/input-test/input_test <repo>/build/out/input-test/obj/input_test.o <repo>/build/out/input-test/obj/ps3input.o
+ set +x
PS3 input layer host tests (src/ps3input.cpp)

== AC keycode constants (SDL2 values) ==
  [PASS] SDLK_UNKNOWN (got 0, want 0)
  [PASS] SDLK_BACKSPACE (got 8, want 8)
  [PASS] SDLK_TAB (got 9, want 9)
  [PASS] SDLK_RETURN (got 13, want 13)
  [PASS] SDLK_ESCAPE (got 27, want 27)
  [PASS] SDLK_SPACE (got 32, want 32)
  [PASS] SDLK_QUOTE (got 39, want 39)
  [PASS] SDLK_COMMA (got 44, want 44)
  [PASS] SDLK_MINUS (got 45, want 45)
  [PASS] SDLK_PERIOD (got 46, want 46)
  [PASS] SDLK_SLASH (got 47, want 47)
  [PASS] SDLK_0 (got 48, want 48)
  [PASS] SDLK_9 (got 57, want 57)
  [PASS] SDLK_SEMICOLON (got 59, want 59)
  [PASS] SDLK_EQUALS (got 61, want 61)
  [PASS] SDLK_LEFTBRACKET (got 91, want 91)
  [PASS] SDLK_BACKSLASH (got 92, want 92)
  [PASS] SDLK_RIGHTBRACKET (got 93, want 93)
  [PASS] SDLK_BACKQUOTE (got 96, want 96)
  [PASS] SDLK_a (got 97, want 97)
  [PASS] SDLK_z (got 122, want 122)
  [PASS] SDLK_DELETE (got 127, want 127)
  [PASS] SDLK_CAPSLOCK (got 1073741881, want 1073741881)
  [PASS] SDLK_F1 (got 1073741882, want 1073741882)
  [PASS] SDLK_F12 (got 1073741893, want 1073741893)
  [PASS] SDLK_PRINTSCREEN (got 1073741894, want 1073741894)
  [PASS] SDLK_SCROLLLOCK (got 1073741895, want 1073741895)
  [PASS] SDLK_PAUSE (got 1073741896, want 1073741896)
  [PASS] SDLK_INSERT (got 1073741897, want 1073741897)
  [PASS] SDLK_HOME (got 1073741898, want 1073741898)
  [PASS] SDLK_PAGEUP (got 1073741899, want 1073741899)
  [PASS] SDLK_END (got 1073741901, want 1073741901)
  [PASS] SDLK_PAGEDOWN (got 1073741902, want 1073741902)
  [PASS] SDLK_RIGHT (got 1073741903, want 1073741903)
  [PASS] SDLK_LEFT (got 1073741904, want 1073741904)
  [PASS] SDLK_DOWN (got 1073741905, want 1073741905)
  [PASS] SDLK_UP (got 1073741906, want 1073741906)
  [PASS] SDLK_NUMLOCKCLEAR (got 1073741907, want 1073741907)
  [PASS] SDLK_KP_DIVIDE (got 1073741908, want 1073741908)
  [PASS] SDLK_KP_MULTIPLY (got 1073741909, want 1073741909)
  [PASS] SDLK_KP_MINUS (got 1073741910, want 1073741910)
  [PASS] SDLK_KP_PLUS (got 1073741911, want 1073741911)
  [PASS] SDLK_KP_ENTER (got 1073741912, want 1073741912)
  [PASS] SDLK_KP_1 (got 1073741913, want 1073741913)
  [PASS] SDLK_KP_0 (got 1073741922, want 1073741922)
  [PASS] SDLK_KP_PERIOD (got 1073741923, want 1073741923)
  [PASS] SDLK_LCTRL (got 1073742048, want 1073742048)
  [PASS] SDLK_LSHIFT (got 1073742049, want 1073742049)
  [PASS] SDLK_LALT (got 1073742050, want 1073742050)
  [PASS] SDLK_RCTRL (got 1073742052, want 1073742052)
  [PASS] SDLK_RSHIFT (got 1073742053, want 1073742053)
  [PASS] SDLK_RALT (got 1073742054, want 1073742054)
  [PASS] SDLK_SCANCODE_MASK (got 1073741824, want 1073741824)
  [PASS] KMOD_LSHIFT (got 1, want 1)
  [PASS] KMOD_LCTRL (got 64, want 64)
  [PASS] KMOD_LALT (got 256, want 256)
  [PASS] KMOD_CAPS (got 8192, want 8192)
  [PASS] SDL_AC_BUTTON_LEFT (got -1, want -1)
  [PASS] SDL_AC_BUTTON_MIDDLE (got -2, want -2)
  [PASS] SDL_AC_BUTTON_RIGHT (got -3, want -3)
  [PASS] SDL_AC_BUTTON_WHEELUP (got -4, want -4)
  [PASS] SDL_AC_BUTTON_WHEELDOWN (got -5, want -5)
  [PASS] SDL_AC_BUTTON_WHEELRIGHT (got -6, want -6)
  [PASS] SDL_AC_BUTTON_WHEELLEFT (got -7, want -7)

== USB HID usage -> AC keycode ==
  [PASS] 0x04 (A) (got 97, want 97)
  [PASS] 0x1A (W) (got 119, want 119)
  [PASS] 0x1E (1) (got 49, want 49)
  [PASS] 0x27 (0) (got 48, want 48)
  [PASS] 0x28 (Enter) (got 13, want 13)
  [PASS] 0x29 (Escape) (got 27, want 27)
  [PASS] 0x2A (Backspace) (got 8, want 8)
  [PASS] 0x2B (Tab) (got 9, want 9)
  [PASS] 0x2C (Space) (got 32, want 32)
  [PASS] 0x35 (` / ~)  [AC: key_commandline] (got 96, want 96)
  [PASS] 0x3A (F1) (got 1073741882, want 1073741882)
  [PASS] 0x45 (F12) (got 1073741893, want 1073741893)
  [PASS] 0x4C (Delete) (got 127, want 127)
  [PASS] 0x4F (Right arrow) (got 1073741903, want 1073741903)
  [PASS] 0x50 (Left arrow) (got 1073741904, want 1073741904)
  [PASS] 0x51 (Down arrow) (got 1073741905, want 1073741905)
  [PASS] 0x52 (Up arrow) (got 1073741906, want 1073741906)
  [PASS] 0x58 (KP Enter) (got 1073741912, want 1073741912)
  [PASS] 0xE1 (Left Shift) (got 1073742049, want 1073742049)
  [PASS] 0xE5 (Right Shift) (got 1073742053, want 1073742053)
  [PASS] 0x00 (no event) unmapped (got 0, want 0)
  [PASS] 0x99 unmapped (got 0, want 0)
  [PASS] scancode of A == 4 (got 4, want 4)
  [PASS] scancode of Escape == 41 (got 41, want 41)
  [PASS] scancode of Right == 79 (got 79, want 79)
  [PASS] scancode of LShift == 225 (got 225, want 225)
  [PASS] no scancode for 0x00 (got 0, want 0)

== USB HID usage -> printable char (US-101) ==
  [PASS] a (got 97, want 97)
  [PASS] shift+a (got 65, want 65)
  [PASS] caps+a (got 65, want 65)
  [PASS] shift+caps+a (got 97, want 97)
  [PASS] 1 (got 49, want 49)
  [PASS] shift+1 (got 33, want 33)
  [PASS] caps does not shift digits (got 49, want 49)
  [PASS] shift+; (got 58, want 58)
  [PASS] space (got 32, want 32)
  [PASS] Escape is not printable (got 0, want 0)
  [PASS] ASCII 'q' -> 0x14 (got 20, want 20)
  [PASS] ASCII 'Q' -> 0x14 (got 20, want 20)
  [PASS] ASCII '?' -> 0x38 (got 56, want 56)
  [PASS] mkey RShift -> KMOD_RSHIFT (got 2, want 2)
  [PASS] mkey LCtrl -> KMOD_LCTRL (got 64, want 64)

== keyboard: press/release edges and text ==
  [PASS] W press -> KEYDOWN + TEXT (got 2, want 2)
  [PASS] KEYDOWN w (event 0: KEYDOWN key 119, want KEYDOWN key 119)
  [PASS] TEXT (event 1: TEXT key 0, want TEXT key 0)
  [PASS] text payload is "w"
  [PASS] scancode carried on the key event (got 26, want 26)
  [PASS] holding W repeats nothing (no auto-repeat at this layer) (got 0, want 0)
  [PASS] adding A emits only A (got 2, want 2)
  [PASS] KEYDOWN a (event 0: KEYDOWN key 97, want KEYDOWN key 97)
  [PASS] empty packet releases both held keys (got 2, want 2)
  [PASS] KEYUP a (event 0: KEYUP key 97, want KEYUP key 97)
  [PASS] KEYUP w (event 1: KEYUP key 119, want KEYUP key 119)

== keyboard: io/kb.h PACKET-mode "no change" read ==
  [PASS] count == -1 emits nothing (got 0, want 0)
  [PASS] held key stays held across a no-change read (got 1, want 1)
  [PASS] the later empty packet still releases it (event 0: KEYUP key 119, want KEYUP key 119)

== keyboard: modifiers drive the text payload ==
  [PASS] shift+A -> KEYDOWN + TEXT (got 2, want 2)
  [PASS] shifted text is "A"
  [PASS] event carries KMOD_SHIFT
  [PASS] caps lock gives "A"
  [PASS] event carries KMOD_CTRL

== keyboard: ASCII code type folds onto the same table ==
  [PASS] ASCII 'e' -> KEYDOWN + TEXT (got 2, want 2)
  [PASS] ASCII 'e' maps to SDLK_e (event 0: KEYDOWN key 101, want KEYDOWN key 101)
  [PASS] text payload "e"

== keyboard: text_mode off suppresses TEXT ==
  [PASS] only the KEYDOWN is emitted (got 1, want 1)
  [PASS] KEYDOWN a without TEXT (event 0: KEYDOWN key 97, want KEYDOWN key 97)

== mouse: relative deltas accumulate the way mousemove() sums them ==
  [PASS] one motion event (got 1, want 1)
  [PASS] MOUSEMOTION (event 0: MOTION key 0, want MOTION key 0)
  [PASS] dx 3 (got 3, want 3)
  [PASS] dy -2 (got -2, want -2)
  [PASS] absolute x unknown on PS3 (-1) (got -1, want -1)
  [PASS] total dx over two packets is 7 (got 7, want 7)
  [PASS] no deltas, no motion event (got 0, want 0)

== mouse: button edge detection ==
  [PASS] left press (got 1, want 1)
  [PASS] MOUSEBUTTONDOWN -1 (event 0: BTNDOWN key -1, want BTNDOWN key -1)
  [PASS] holding the button emits nothing (got 0, want 0)
  [PASS] release (got 1, want 1)
  [PASS] MOUSEBUTTONUP -1 (event 0: BTNUP key -1, want BTNUP key -1)
  [PASS] right button -> AC MOUSE2 (-3) (event 0: BTNDOWN key -3, want BTNDOWN key -3)
  [PASS] right up + middle down (got 2, want 2)
  [PASS] middle button -> AC MOUSE3 (-2) (event 1: BTNDOWN key -2, want BTNDOWN key -2)

== mouse: wheel + sensitivity scaling ==
  [PASS] wheel up (got 1, want 1)
  [PASS] wheel +1 carries WHEELUP (event 0: WHEEL key -4, want WHEEL key -4)
  [PASS] wheel value +1 (got 1, want 1)
  [PASS] wheel value -1 (got -1, want -1)
  [PASS] mouse_scale 2 doubles dx (got 6, want 6)
  [PASS] mouse_scale 2 doubles dy (got -4, want -4)

== DS3 mapping table integrity ==
  [PASS] 16 mapped pad buttons (got 16, want 16)
  [PASS] every table row has a distinct PS3PAD_* bit (got 0, want 0)
  [PASS] every table row has a non-zero AC keycode (got 0, want 0)
  [PASS] every table row is named and documented (got 0, want 0)
  [PASS] table covers all 16 PS3PAD_* bits (got 65535, want 65535)

== DS3 default bindings resolve to real AC actions ==
  [PASS] sanity: unknown usage is 0 (got 0, want 0)
  [PASS] CROSS = jump
  [PASS] R1 = attack
  [PASS] START = escape
  [PASS] L1 = crouch

== DS3 buttons -> AC key events (edge detection) ==
  [PASS] CROSS press -> one event (got 1, want 1)
  [PASS] CROSS = SPACE (jump) (event 0: KEYDOWN key 32, want KEYDOWN key 32)
  [PASS] holding CROSS repeats nothing (got 0, want 0)
  [PASS] CROSS release -> one event (got 1, want 1)
  [PASS] KEYUP SPACE (event 0: KEYUP key 32, want KEYUP key 32)
  [PASS] SQUARE = R (reload) (event 0: KEYDOWN key 114, want KEYDOWN key 114)
  [PASS] SQUARE up + SELECT down (got 2, want 2)
  [PASS] SELECT = TAB (scores) (event 1: KEYDOWN key 9, want KEYDOWN key 9)
  [PASS] SELECT up + D-pad up down (got 2, want 2)
  [PASS] D-pad up = UP arrow (forward) (event 1: KEYDOWN key 1073741906, want KEYDOWN key 1073741906)

== DS3 buttons sharing one AC key (R1 and R2 both attack) ==
  [PASS] R1 alone presses MOUSE1 (got 1, want 1)
  [PASS] R1 -> MOUSE1 codepoint, key down (event 0: KEYDOWN key -1, want KEYDOWN key -1)
  [PASS] adding R2 does not re-press MOUSE1 (got 0, want 0)
  [PASS] releasing R1 while R2 still holds leaves MOUSE1 down (got 0, want 0)
  [PASS] the last holder releasing emits the single KEYUP (got 1, want 1)
  [PASS] MOUSE1 key up (event 0: KEYUP key -1, want KEYUP key -1)

== pad button mapped to a mouse action: CIRCLE = knife (MOUSE3) ==
  [PASS] CIRCLE presses one button (got 1, want 1)
  [PASS] CIRCLE -> MOUSE3 (-2) key_knifeattack (event 0: KEYDOWN key -2, want KEYDOWN key -2)

== pad disabled releases held pad keys ==
  [PASS] pad_enabled = 0 emits the release (got 1, want 1)
  [PASS] KEYUP SPACE (event 0: KEYUP key 32, want KEYUP key 32)

== left stick -> W/A/S/D with dead zone hysteresis ==
  [PASS] centred stick emits nothing (got 0, want 0)
  [PASS] stick up presses forward (got 1, want 1)
  [PASS] forward = W (event 0: KEYDOWN key 119, want KEYDOWN key 119)
  [PASS] inside the hysteresis band the key stays down (got 0, want 0)
  [PASS] dropping below move_release releases (got 1, want 1)
  [PASS] KEYUP W (event 0: KEYUP key 119, want KEYUP key 119)
  [PASS] small deflection does nothing (got 0, want 0)
  [PASS] diagonal presses two keys (got 2, want 2)
  [PASS] diagonal: W (event 0: KEYDOWN key 119, want KEYDOWN key 119)
  [PASS] diagonal: A (event 1: KEYDOWN key 97, want KEYDOWN key 97)
  [PASS] W up, A up, D down (got 3, want 3)
  [PASS] right = D (event 2: KEYDOWN key 100, want KEYDOWN key 100)
  [PASS] centring releases D (got 1, want 1)
  [PASS] KEYUP D (event 0: KEYUP key 100, want KEYUP key 100)

== right stick -> mouse delta, dead zone, hysteresis, accumulation ==
  [PASS] inside the dead zone: no motion (got 0, want 0)
  [PASS] full right deflection: one motion event (got 1, want 1)
  [PASS] MOUSEMOTION (event 0: MOTION key 0, want MOTION key 0)
  [PASS] dx at full deflection = look_speed (24) - rounding (got 23, want 23)
  [PASS] dy 0 (got 0, want 0)
  [PASS] hysteresis keeps a slow stick moving (got 1, want 1)
  [PASS] small delta, not zero (got 1, want 1)
  [PASS] axis still flagged active (got 1, want 1)
  [PASS] below deadzone-release: motion stops (got 0, want 0)
  [PASS] axis no longer active (got 0, want 0)

== right stick: sub-unit remainders are not lost ==
  [PASS] 6 tiny polls accumulate 8 units of motion, not 0 (got 8, want 8)

== right stick: vertical look and inversion ==
  [PASS] stick up gives negative dy (pitch up) (got -23, want -23)
  [PASS] invert_look_y flips dy (got 23, want 23)

== SDL2 event translator ==
  [PASS] KEYDOWN translates to one event (got 1, want 1)
  [PASS] type KEYDOWN (got 1, want 1)
  [PASS] key SDLK_a (got 97, want 97)
  [PASS] scancode 4 (got 4, want 4)
  [PASS] down flag set (got 1, want 1)
  [PASS] mods carried (got 1, want 1)
  [PASS] KEYUP translates to KEYUP (got 2, want 2)
  [PASS] down flag clear (got 0, want 0)
  [PASS] sym == SCANCODE_MASK is repaired from scancode (got 1073741828, want 1073741828)
  [PASS] TEXTINPUT translates (got 1, want 1)
  [PASS] type TEXT (got 3, want 3)
  [PASS] text payload "hi"
  [PASS] timestamp carried for AC's textinput mute rule (got 900, want 900)
  [PASS] MOUSEMOTION translates (got 4, want 4)
  [PASS] dx 5 (got 5, want 5)
  [PASS] dy -3 (got -3, want -3)
  [PASS] absolute x kept (needed by AC's WarpMouse filter) (got 10, want 10)
  [PASS] MOUSEBUTTONDOWN translates (got 5, want 5)
  [PASS] SDL button 1 -> AC MOUSE1 (got -1, want -1)
  [PASS] SDL button 2 = SDL_BUTTON_MIDDLE -> -2 (got -2, want -2)
  [PASS] SDL button 3 = SDL_BUTTON_RIGHT -> -3 (got -3, want -3)
  [PASS] SDL button 4 -> AC -(4+4) (main.cpp:993) (got -8, want -8)
  [PASS] SDL button 5 -> AC -(5+4) (got -9, want -9)
  [PASS] button 0 -> 0 (got 0, want 0)
  [PASS] wheel up -> +1 (got 1, want 1)
  [PASS] wheel up carries MOUSE4 code (got -4, want -4)
  [PASS] zero wheel produces nothing (got 0, want 0)
  [PASS] QUIT translates (got 8, want 8)
  [PASS] WINDOWEVENT is left to AC (got 0, want 0)
  [PASS] keycode 0 produces nothing (got 0, want 0)

== module API without devices ==
  [PASS] ps3input_init returns 0 on the host (got 0, want 0)
  [PASS] queue starts empty (got 0, want 0)
  [PASS] ps3input_poll succeeds with no devices (got 0, want 0)
  [PASS] poll queues nothing without devices (got 0, want 0)
  [PASS] next() reports an empty queue (got 0, want 0)
  [PASS] no devices on the host (got 0, want 0)
  [PASS] rumble is a no-op off PS3 (got -1, want -1)
  [PASS] state() is always readable

== queue overflow drops the newest event, keeps order ==
  [PASS] queue holds PS3INPUT_QUEUE_MAX events (got 64, want 64)
  [PASS] 10 events dropped (got 10, want 10)
  [PASS] oldest event is first (order kept) (got 1, want 1)
  [PASS] poll after shutdown reports not-initialised (got -1, want -1)
  [PASS] shutdown empties the queue (got 0, want 0)

251 checks, 0 failures
RESULT: PASS
```

---

## 8. PS3 cross-build evidence

Both module configurations were compiled with the real PSL1GHT toolchain
(`ppu-g++ 13.2.0`, headers from `/opt/ps3dev`), warning-free:

```
$ scripts/wsl.sh /mnt/c/.../ps3input_crossbuild.sh
ppu-g++ (GCC) 13.2.0
--- PS3 raw-io build (io/kb.h, io/mouse.h, io/pad.h) ---
$ ppu-g++ -std=c++03 -Wall -Wextra -O2 -DPS3 -I src -I /opt/ps3dev/ppu/include \
      -c src/ps3input.cpp -o /tmp/ps3input_ps3.o
PS3_ONLY_BUILD_OK
--- PS3 + SDL_PSL1GHT adapter build ---
$ ppu-g++ -std=c++03 -Wall -Wextra -O2 -DPS3 -DPS3INPUT_WITH_SDL -I src \
      -I /opt/ps3dev/ppu/include -I /opt/ps3dev/portlibs/ppu/include/SDL2 \
      -c src/ps3input.cpp -o /tmp/ps3input_ps3sdl.o
PS3_SDL_BUILD_OK
-rw-r--r-- 1 root root 36016 Dec  4 17:21 /tmp/ps3input_ps3.o
-rw-r--r-- 1 root root 38600 Dec  4 17:22 /tmp/ps3input_ps3sdl.o
```

Additionally the module links with nothing but its own object file and the C
runtime - a header-alone TU (`#include "ps3input.h"` + `ps3input_init()`)
compiles and links clean under `-std=c++03 -Wall -Wextra -pedantic`, which is
the "drop-in, no engine dependency" property wave 3 relies on:

```
$ g++ -std=c++03 -Wall -Wextra -pedantic -Isrc hdr_only.cpp src/ps3input.cpp -o hdr_only && ./hdr_only
header-standalone exit=0
```

That is a compile/link-surface proof only: no PS3 or RPCS3 run of the readers
exists yet (wave 3), so the port/status-walk logic is unproven on hardware.

---

## 9. Open items

1. **Raw `io/*` vs SDL2 - recommended: raw `io/*`.**  `in_ps3.c` ships the raw
   path on real hardware (keyboard, mouse and pad, with the port re-enumeration
   and packet quirks this module copies), while `SDL_PSL1GHT`'s gamepad/keyboard
   path is unproven in this SDK.  The SDL2 path is implemented and compiles so
   wave 3 can flip (`-DPS3INPUT_WITH_SDL` + `ps3input_sdl_pump()`) in one line
   if raw input misbehaves on RPCS3/console.  Do not enable both at once.
2. **Text entry without a keyboard.**  A DS3-only console player cannot type
   chat/console input: there is no `cellOskDialog` (on-screen keyboard) call
   here.  `vendor/samples/xash3d-platform-ps3/ps3_osk.h` has the recipe (open
   OSK when `textinput(true, ...)`, feed the result as `TEXT`, suppress other
   input while it is up).  Wave 3/4; AC's `textinput()`/`processtextinput()`
   hook points are unchanged by this module.  **→ done in wave 3, see §10.2.**
3. **Key auto-repeat.**  The module does not synthesise repeats; AC's
   `keyrepeatmask` (`main.cpp:800`) only matters for held console/menu keys, so
   up/down in the console and menus currently need discrete presses.  A small
   per-key timer in the core would fix it (checked by the same host test).
   **→ done in wave 3, see §10.2.**
4. **`SDL_GetKeyboardState()` modifiers.**  `menus.cpp:1109 iskeypressed()`
   reads SDL's keyboard state array, which the raw path never fills; the
   Ctrl/Alt page-jump shortcuts at `menus.cpp:1177/1178/1184/1185` therefore do
   not fire from a USB keyboard on the raw path.  Options: route them through
   `event.mods` (needs a `menus.cpp` edit, wave 3), or run the SDL2 path.
   **→ still open in wave 3 (documented, not routed - menus.cpp is outside
   wave 3's file set), see §10.2.**
5. **Mouse grab / cursor policy.**  AC's `inputgrab()`, `resetmousemotion()`,
   `skipmousemotion()` and the click-to-grab gate (`main.cpp:804-816`,
   `1025-1043`) assume a window manager.  On PS3 they are inert (no warp, no
   window), which is why injection bypasses `grabinput`; the open question is
   purely *when* pad look should be suppressed (console open, menus, intermission)
   - `ps3input_state()` exposes `movedir`, but the policy belongs to wave 3.
   **→ policy defined in wave 3: `ps3looksuppressed()`, see §10.2.**
6. **Analog triggers.**  L2/R2 are used as digital bits.  Pressure-sensitive
   fire (`PRE_L2`/`PRE_R2`, `ioPadSetPressMode` is already called in init) is a
   natural follow-up: threshold in the core, accessibility win.
7. **In-game rebinding.**  The DS3 layout is compiled in.  A `ps3bind`-style
   command that seeds `keyms` (the way `PS3_DefaultBind()` in `in_ps3.c:80`
   seeds Quake's binds) would let players remap, and would let the layout evolve
   without breaking `config.cfg`.
8. **Rumble feedback.**  `ps3input_rumble()` exists but nothing calls it; AC has
   no rumble hook (damage/hit feedback would need a `weapon.cpp`/`clientgame.cpp`
   call site, wave 4).
9. **XMB "quit application"** (`SYSUTIL_EXIT_GAME`) is not handled here - it
   belongs to the platform layer (`src/ps3platform.*`), and would arrive as a
   `QUIT` if wired there.
10. **Keyboard locale.**  Only the US-101 layout is mapped
    (`ps3input_hid_to_char`).  `io/kb.h` has `KB_MAPPING_*` for 20 layouts plus
    `ioKbCnvRawCode()`; a console port can stay US-101 and revisit if needed.
11. **Feel of the defaults.**  `move_threshold 56 / look_deadzone 20 /
    look_speed 24` were derived, not tuned on hardware; expect one round of
    tweaking on a real DS3 (all four knobs are in `ps3input_config`, no code
    change needed).

---

## 10. Wave-3 record: what is in the tree (W3-B)

Status: **integrated**.  The `ps3input` calls all sit inside `#ifdef PS3`, so the
host (dedicated-server) build compiles exactly the code it compiled before.

### 10.1 Call sites as landed (`src/main.cpp`)

| Where | Code |
|---|---|
| top, inside the existing `#ifdef PS3` include block | `#include "ps3input.h"`, plus `extern bool saycommandon; extern gmenu *curmenu;` (both globals exist in `console.cpp`/`menus.cpp` but have no `protos.h` declaration) |
| `cleanup()`, immediately before `SDL_Quit()` | `ps3input_shutdown();` |
| `textinput()` | `ps3input_osk_textinput(1, "Enter text")` when the first mask goes on with `TI_CONSOLE`; `ps3input_osk_textinput(0, NULL)` when the last mask clears |
| `checkinput()` tail, just before the `if(tdx \|\| tdy)` flush | `checkps3input();` |
| new static function after `checkinput()` | `checkps3input()` - the event injector, a line-for-line mirror of the SDL cases above it |
| `main()`, right after `SDL_Init(...)` | `ps3input_init(NULL);` + `initlog("input (ps3 pad/kb/mouse ...)")` |
| main loop, right after `totalmillis = millis;` | `ps3input_poll(totalmillis);` (compiled out under `PS3INPUT_WITH_SDL`, see 10.4) |

One edit outside `src/main.cpp`, `src/ps3input.*` and this document:
`build/config-client.mk` gained `ps3input` in `CLIENT_SRCS` (§6.7's build line,
which that file and not `Makefile.ps3client` owns).  Without it the client links
with `undefined reference to ps3input_init(...)` etc.

### 10.2 Policies for the sharp edges in section 9

**Auto-repeat (§9.3) - implemented in the core.**  `ps3input_config` grew
`key_repeat_delay` (400 ms) and `key_repeat_interval` (50 ms);
`ps3input_core_kb()`/`_pad()` arm a per-key due time on every press, and
`ps3input_core_repeat()` (called once per frame from `ps3input_poll()`) re-emits
`PS3INPUT_EV_KEYDOWN` with `repeat = 1` when it comes due.  AC's own filter
(`main.cpp:926`) is what decides who sees a repeat, so:

- game: `keyrepeatmask` is 0, repeats are dropped - one press per physical press;
- console (`console.cpp:331`, `keyrepeat(..., KR_CONSOLE)`) and menus
  (`menus.cpp:17`, `keyrepeat(..., KR_MENU)`): repeats arrive, so holding an
  arrow or the D-pad scrolls the console and walks menu lists.

No key is repeated twice per frame: if a frame was longer than one interval the
next repeat is scheduled from `now`, not burst-fired.

**Look suppression (§9.5) - policy defined.**  `ps3looksuppressed()` returns true
when `curmenu != NULL`, `saycommandon`, or the OSK panel is up; in that state
`PS3INPUT_EV_MOUSEMOTION` is dropped (the right stick and the USB mouse cannot
turn the camera behind a menu or under the console).  Keys, buttons and the wheel
are never suppressed - menus and the console need them.  In the game itself look
is ungated on `grabinput`, which is correct on a console: there is no window
manager to lose the pointer to and `resetmousemotion()`/`skipmousemotion()` only
exist to fight `SDL_WarpMouse`.

**`SDL_GetKeyboardState()` (§9.4) - documented, not routed.**  `menus.cpp:1109`
`iskeypressed()` reads SDL's keyboard-state array, which the raw `io/*` path
never fills, so `Ctrl`/`Alt`+`PgUp`/`PgDn` page jumps (`menus.cpp:1177-1185`) do
not fire from the raw path.  Routing them through `event.mods` needs a
`menus.cpp` edit that wave 3 does not own (W3-B's file set), so it stays open -
either the two-line `menus.cpp` change, or the SDL2 source (§5), which fills that
array for free.

**OSK (§9.2) - implemented.**  `ps3input_osk_*()` in `src/ps3input.cpp` is the
xash3d `ps3_osk.c` state machine (4 MB `sysMemContainerCreate`, `oskLoadAsync`
with the full-key panel, `oskUnloadAsync` to collect the text), driven from AC's
own `textinput()`:

- `ps3input_config.osk` selects `0` = never, `1` = only when no USB keyboard is
  attached (default), `2` = always;
- only `TI_CONSOLE` opens it - console and chat, i.e. `saycommand()`.  `TI_MENU`
  is deliberately excluded: `menus.cpp:444` calls `textinput(on, TI_MENU)` from
  `mitemtextinput::focus()`, so a panel would pop up on every menu cursor move
  over a text field (see the deviations below);
- the result is queued as ordinary `PS3INPUT_EV_TEXT` events (US-ASCII, chunked
  to `PS3INPUT_TEXT_MAX`) and so passes through AC's own `textinputmask` /
  `textinputtime` gate and `processtextinput()` - no console.cpp change;
- a RETURN press/release is queued after the text, because the compiled-in pad
  map has no RETURN: without it a DS3-only player could type but never execute
  the command line or confirm a field;
- while the panel is up the injector drops key events (the panel drives the same
  pad) and `ps3input_poll()` pumps `sysUtilCheckCallback()`; a panel that has
  seen nothing for `PS3INPUT_OSK_TIMEOUT` (120 s) is `oskAbort()`ed so it can
  never wedge the game.

How a DS3-only player reaches the console at all: the pad emits ordinary AC
keycodes, so the existing bind machinery applies - e.g. `bind b key_commandline`
(L3) or `bind q key_commandline` (TRIANGLE).  With no keyboard attached, opening
the console then raises the panel.

### 10.3 Deviations from section 6

1. **The text mute rule runs on `SDL_GetTicks()`, not on the event timestamp.**
   §6.4 compared `e.timestamp` with `textinputtime`; but `ps3input_poll()` is fed
   `totalmillis`, which is `SDL_GetTicks() - clockrealbase + clockvirtbase`
   (`main.cpp:1126`) while `textinputtime` (`main.cpp:813`) is raw
   `SDL_GetTicks()`.  The difference is permanently negative, i.e. every TEXT
   event would have been muted forever.  `checkps3input()` therefore reproduces
   AC's rule as `textinputmask && int(SDL_GetTicks() - textinputtime) >= 5`,
   which is the same 5 ms mute measured on one clock.  The module keeps stamping
   events with `totalmillis` (nothing else reads the timestamp).
2. **OSK is not wired to `TI_MENU`** (reason in 10.2).  Menu text fields still
   need a per-item call site at their edit action - wave 4, `menus.cpp`.
3. **OSK commits with RETURN** (reason in 10.2).
4. **Auto-repeat is a separate entry point** (`ps3input_core_repeat()`) instead
   of being folded into `_kb()`/`_pad()`, so the 251 host checks that pin the
   core's event counts stay exactly as they were.
5. **`ps3input_poll()` also calls `ps3input_core_repeat()`**, so the module's
   frame step is "read devices, then repeat" - §6.3 only mentioned the read.
6. **The OSK owns a sysutil slot of its own** (`SYSUTIL_EVENT_SLOT1`) and also
   accepts forwarding through `ps3input_osk_sysutil()`.  The xash3d port shares
   slot 0 with the XMB exit handler (`sys_ps3.c:244`); on this tree slot 0
   belongs to `src/ps3platform.cpp`, which wave 3 must not edit.  See the open
   item below - if the firmware only delivers OSK statuses to slot 0, the
   platform needs to forward them.

### 10.4 The SDL2 fallback: compiled, and mutually exclusive by construction

`ps3input.cpp` still compiles the `PS3INPUT_WITH_SDL` adapter
(`ps3input_sdl_mirror/translate/pump`) and `tools/tests/input_test.cpp` still
drives its pure translator.  In `main.cpp` the main loop reads:

```c
#ifdef PS3
#ifndef PS3INPUT_WITH_SDL
        ps3input_poll(totalmillis);
#else
        /* SDL_PSL1GHT's own stream is the source: checkinput()'s SDL cases do
           the work, the raw readers stay idle.  Never both. */
#endif
#endif
```

so the two sources cannot run together, and a `-DPS3INPUT_WITH_SDL` build
silently switches the module's readers off instead of double-delivering.  (AC
drains SDL itself, so calling `ps3input_sdl_pump()` here would deliver every key
and motion twice - that is why the fallback is "don't poll", not "pump too".)

### 10.5 Verification in this tree

Host (MinGW g++ 15.1.0).  `main.cpp` is not part of the dedicated-server object
list, so the host build is untouched by construction - and it still builds and
runs:

```
$ make -f build/Makefile.host all
make: Nothing to be done for `all'.          (already-current objects)
$ make -f build/Makefile.host check | tail -2
  PASS  second shutdown is harmless
30 checks, 0 failures
$ cd build/out/run && ../ac_server.exe        (10 s, then killed)
logging local AssaultCube server (version -1302, protocol 1300/104) now..
anticheat: disabled
dedicated server started, waiting for clients...
```

`main.cpp` itself, on the host client's flags (the PS3 code compiles out):

```
$ g++ -fsyntax-only -O1 -fsigned-char -fno-strict-aliasing -Wall \
      -Wno-unused-variable -Wno-unused-but-set-variable -Wno-format-zero-length \
      -Wno-stringop-truncation -I src -I src/bot \
      -I vendor/AC/source/enet/include $(sdl2-config --cflags) src/main.cpp
HOST_SYNTAX_OK
```

Module tests - still exactly the 251 checks, 0 failures, with the repeat and OSK
code in the same translation unit:

```
$ sh tools/tests/input_test.sh | tail -3
251 checks, 0 failures
RESULT: PASS
```

PS3 client (ppu-g++ 13.2.0): full build, link and signing, now including
`client_ps3input.o`:

```
$ make -f build/Makefile.ps3client all
... -c -o build/out/ps3client/obj/client_ps3input.o build/../src/ps3input.cpp
... ppu-g++ ... -o build/out/ps3client/ac_client.elf <objects incl. client_ps3input.o> ...
built build/out/ps3client/ac_client.elf
-rwxr-xr-x ac_client.elf   ac_client.self   ac_client.fake.self
$ make -f build/Makefile.ps3client check
  8 .rodata.sceFNID ... 10 .lib.stub ... 11 .sys_proc_param ... 17 .opd
== nm -u (must be empty)
no undefined symbols
```

`main.cpp` compiles warning-free with `ppu-g++` in that build (the only output is
`ps3gl.h`'s pre-existing `-Wpragmas` noise), and the module cross-compiles
standalone in both configurations:

```
$ ppu-g++ -std=c++03 -Wall -Wextra -O2 -DPS3 -I src -I /opt/ps3dev/ppu/include \
      -c src/ps3input.cpp                       -> PPU_OK
$ ... -DPS3 -DPS3INPUT_WITH_SDL -I .../SDL2 ...  -> PPU_SDL_OK
```

Reminder: all of that is compile/link evidence.  No pad, keyboard, mouse or OSK
has been exercised on RPCS3 or a console by this wave (§10.6 item 4).

### 10.6 Open items after wave 3

1. **OSK sysutil delivery on hardware.**  If OSK statuses only ever reach
   `SYSUTIL_EVENT_SLOT0` (the platform's XMB handler), `src/ps3platform.cpp`
   needs two lines in `acps3_sysutil_callback()` - forward everything that is
   not `SYSUTIL_EXIT_GAME` to `ps3input_osk_sysutil(status, param)` - or the
   panel will appear but never close (and then only via the 120 s abort).  The
   module side is ready for either wiring.
2. **Menu key state (`menus.cpp iskeypressed()`)** - see 10.2; needs the SDL2
   source, or a `menus.cpp` edit to consult the event mods instead.
3. **OSK for menu text fields** - needs a call site at the item's edit action
   (`mitemtextinput`), i.e. a `menus.cpp` change.
4. **Nothing here has run on hardware or RPCS3.**  Everything above is compile-
   and link-verified only: no pad, keyboard, mouse or OSK has been read on a
   real console.  The on-console checklist in section 6.8 is still the thing to
   run.
5. The section 9 items 6-11 (analog triggers, in-game rebinding, rumble, XMB
   quit, keyboard locale, feel of the defaults) are untouched by wave 3.
