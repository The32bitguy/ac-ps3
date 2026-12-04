# AC-PS3 — Engine Porting Map (T01)

Scope: AssaultCube **1.3.0.2** engine (`src/`, byte-identical to
`vendor/AC/source/src`, verified below). Every number in this document was
produced by a command listed in `docs/intake-notes.md`; the raw command/output
appendix is there. Nothing here was measured on PS3 hardware — this is a
*static* map of what has to move.

Verification that `src/` is unmodified upstream:

```
$ cd ac-ps3 && diff -rq src vendor/AC/source/src ; echo "diff exit=$?"
diff exit=0        # 0 differing lines -> src/ == upstream 1.3.0.2 source/src
```

---

## 0. Executive summary (what actually has to happen)

| Finding | Consequence |
|---|---|
| **The endian layer already exists and is complete.** `tools.h:812-885` (`endianswap`/`lilswap`/`bigswap`, `putlil`/`getlil`) and **67 call sites** (outside `tools.h`) across `worldio.cpp`, `md2.h`, `md3.h`, `vertmodel.h`, `zip.cpp`, `crypto.cpp`, `protocol.cpp`, `server.cpp`, `serverfiles.h` (upstream supports PPC Macs). | T03 is **not** "add swapping". It is "verify + close the 3 real gaps" (§4.9). Expect a small, surgical task, not a rewrite. |
| **Renderer is 100 % GL 1.x fixed function**: 76 distinct `gl*` entry points, **zero** shaders/VBO/FBO/VAO. But **display lists *are* used** (`vertmodel.h`) and `glCopyTexSubImage2D` (framebuffer→texture copy) is required for water. | A1 (`ps3gl`) is the right call, but ps3gl needs display-list emulation + `CopyTexSubImage2D` + texenv-combine, not just `glVertex*`. |
| **Dedicated server = 8 translation units**, no renderer, no audio, no bot, no SDL. | M1/A6 is cheap: ~9 % of the code. |
| **Single choke point for all platform deps**: `src/platform.h` is the only file that includes `zlib.h`, `enet/enet.h`, `SDL*.h`, `SDL_opengl.h`, `GL/glext.h`, `AL/*.h`, `vorbis/vorbisfile.h`. | A4 becomes: rewrite `platform.h` for `#ifdef PS3` + shim headers. |
| **SDL2_image (`IMG_Load`) is mandatory** for every texture; libpng/libjpeg are *not* used directly. `jpegenc.h` is a bundled JPEG *encoder* (screenshots only). | ps3libraries must supply SDL2_image, or provide an `IMG_Load`/`IMG_Load_RW` shim (~3 call sites). |
| No exceptions (0 `try`/`catch`), no RTTI (0 `dynamic_cast`/`typeid`), no STL containers (only 2 `std::cout` debug macros). | `-fno-exceptions -fno-rtti` are viable; libstdc++ dependency is 2 macro lines. |
| Map cube data in `.cgz` is **byte-oriented**, not raw structs; only the 980-byte header and 16-byte entities are raw. | Cheap to audit/convert; official maps stay usable. |

---

## 1. File inventory (`src/`, 83 top-level entries)

Methodology note: `ls src | wc -l` = **83 entries**, but that is **82 files +
the `bot/` directory**. Code reality:

> Census basis: everything in this document counts the **pristine upstream
> tree** (`diff -rq src vendor/AC/source/src` → identical, 90 `.cpp`/`.h`
> files = 79 top-level + 11 in `bot/` (`vote.h` is an empty file)). While T01 was
> running, other wave-1 agents added `src/ps3gl/`, `src/ps3audio/`,
> `src/ps3platform.cpp/.h` (src now has 87 top-level entries). Those are *new*
> files and are excluded from every count here; re-run the commands in
> `intake-notes.md` to refresh after integration. **Line numbers are also
> pristine-tree line numbers**: T03 had already modified `protocol.*`,
> `server.cpp`, `tools.*`, `world.h`, `worldio.cpp` while this map was
> written, so expect a few lines of drift in exactly those files (the
> findings are unaffected — e.g. the IP truncation of §4.9a was still present
> at `server.cpp:4806` afterwards, and `bot/bot_waypoint.cpp` still had zero
> `lilswap` calls).

| | count | LOC |
|---|---|---|
| top-level `.cpp` | 48 | — |
| top-level `.h` | 31 | — |
| top-level cpp+h (79 files) | 79 | **57 551** |
| `bot/*.cpp` | 7 | — |
| `bot/*.h` | 4 | — |
| `bot/` total | 11 | **8 781** |
| **all cpp+h** | **90** | **66 332** |
| non-code (`Makefile` 437, `ge25519_base.data` 850, `mingw.bat` 1) | 3 | 1 288 |
| **all files, recursive** | **93** | **67 620** |

The "~57.5 k LOC / 83 files" figure in the README/feasibility notes counts
top-level cpp+h only; the bot AI adds another 8.8 k lines. Both numbers are
real, they just measure different things.

### 1.1 Engine core / infrastructure

| File | LOC | Purpose |
|---|---:|---|
| `cube.h` | 88 | Master include: version (`AC_VERSION 1302`, line 71), pulls in `platform.h` → `tools.h` → `protos.h`. |
| `platform.h` | 76 | **Sole** platform/SDK include point (zlib, enet, SDL2, SDL_image, SDL_opengl, GL/glext, OpenAL, vorbisfile). Defines `AC_USE_SDL_THREADS`. |
| `tools.h` | 1 017 | Engine's own containers (`vector`, `hashtable`, `ringbuf`, `packetbuf`, `stream`), strings, endian layer (`lilswap`/`bigswap`), `sl_*` thread/semaphore API. |
| `tools.cpp` | 969 | `tools.h` implementation; file system helpers, `strtok_r` fallback, `isbigendian()`, SDL-vs-pthread semaphore impls (`tools.cpp:713`). |
| `protos.h` | 1 319 | Prototypes for every extern symbol (`putint/getint` decls at 1054-1056), GL extension typedefs (96-101), `demoheader` (1120). |
| `command.cpp` | 1 796 | cfg/console script language (vars, aliases, exec, contexts `IEXC_*`). |
| `command.h` | 111 | `ident`/`command`/`alias` structures and the `IEXC_*` script-context enum. |
| `console.cpp` | 941 | Console buffer + on-screen console + command line editing. |
| `console.h` | 111 | `consolebuffer<LINE>` template — the scrolling console line store. |
| `stream.cpp` | 1 135 | Abstract `stream`/`stream<File>`, zip mounting, gzip files, directory iteration, `RWops` bridge. |
| `zip.cpp` | 813 | ZIP reader/writer (packages are zips) — already `lilswap`-clean. |
| `log.cpp` | 224 | Server logging to file + optional syslog (POSIX). |
| `packetqueue.cpp` | 59 | Ring buffer of ENet packets for logging. |
| `pch.cpp` | 1 | Precompiled-header TU (`#include "cube.h"` only). |
| `vote.h` | 0 | **Empty file** (leftover). |
| `Makefile` | 437 | Upstream build: `CLIENT_OBJS` (46) / `SERVER_OBJS` (8) / `MASTER_OBJS` (3). |

### 1.2 World / map

| File | LOC | Purpose |
|---|---:|---|
| `world.cpp` | 1 075 | Map memory (`sqr *world`), mip levels, block ops, `empty_world`, texture-slot rebuild. |
| `worldio.cpp` | 1 677 | **Load/save `.cgz`**, header extras, entities, editor undo (xmap), demo *file* format, autodownload of missing media. |
| `world.h` | 170 | `header` (line 70), `sqr` (line 100), `MAPVERSION 10`, `MAXENTITIES 65535`, `SMALLEST/LARGEST_FACTOR 6/11`. |
| `worldlight.cpp` | 440 | `calclight()` (179) — bakes per-vertex light into every cube's `r,g,b`; `lightray`, `calclightsource`, dynamic lights (`dlight`). |
| `worldocull.cpp` | 157 | Occlusion map / ray-based occlusion test (uses GCC statement-expressions at 91). |
| `worldrender.cpp` | 339 | Quadtree walk deciding which cubes to emit; calls `rendercubes` helpers. |
| `rendercubes.cpp` | 604 | Fills the client-side vertex/index arrays for wall/floor/ceil strips (`setupstrips`, `finishstrips`). |

### 1.3 Renderer

| File | LOC | Purpose |
|---|---:|---|
| `rendergl.cpp` | 1 168 | **Core GL**: extension probing (52), `gl_init` (128), camera math, `drawreflection` (639, `glCopyTexSubImage2D`), minimap (804), `gl_drawframe` (1019) = the whole frame. |
| `renderhud.cpp` | 1 288 | 2D HUD: crosshair, weapon/hp/ammo, radar, scoreboard glue, `gl_drawhud`, buffer swap on some paths. |
| `rendertext.cpp` | 572 | Font system, `draw_text`, blinking text. |
| `renderparticles.cpp` | 695 | Particles, decals, `particleinit`, render passes in 2 halves (`PT_DECAL_MASK`). |
| `rendermodel.cpp` | 1 111 | Model dispatch: md2/md3 → vertmodel, mapmodel/skin cache, `startmodelbatches`. |
| `vertmodel.h` | 1 331 | Vertex-animated model renderer + **display lists** (`glGenLists/glNewList/glCallList`, 331-552) + `mdldlist` cache. |
| `md2.h` | 335 | MD2 loader (lilswap at 89/106/132) + draw. |
| `md3.h` | 319 | MD3 loader (lilswap at 60-134) + draw. |
| `modelcache.h` | 154 | Templated LRU cache for models/animations with timeouts. |
| `tristrip.h` | 283 | Triangle-strip optimizer used for map geometry. |
| `varray.h` | 238 | Thin wrapper over `gl*Pointer`/`glEnableClientState` client arrays; emits via `glDrawArrays`/`glDrawElements`. |
| `shadow.cpp` | 440 | Stencil-shadow volumes (`glStencilOp/Func`, two-sided stencil, clip matrix). |
| `water.cpp` | 354 | Water surface mesh + refraction/reflection textures on TMU 0/1. |
| `texture.cpp` | 1 323 | Texture cache, SDL↔GL pixel format juggling (`SDL_BYTEORDER` masks at 167), TMU/texenv state machine (`setuptmu`, `parsetmufunc`), texture-slot editor. |
| `scale.h` | 131 | X-macro body included 4× by `texture.cpp` for 1/2/3/4-bpp scalers. |
| `menus.cpp` | 1 578 | Menu system (also scoreboard/serverlist), immediate-mode-ish GL drawing of widgets. |
| `rndmap.cpp` | 69 | Perlin-noise random map stub ("currently not used"). |
| `scoreboard.cpp` | 542 | Scoreboard pseudo-menu. |
| `entities.cpp` | 754 | Map entities: pickup/respawn, editor entity rendering (raw `glBegin` line/box drawing). |
| `editing.cpp` | 1 446 | Editor commands, undo (xmap), **net block paste** (`editing.cpp:460` sends raw `sqr` array). |

### 1.4 Audio

| File | LOC | Purpose |
|---|---:|---|
| `audiomanager.cpp` | 1 123 | Audio front end: device/context setup via ALC, music, `updateaudio()`, volume, sound registration. |
| `openal.cpp` | 409 | Thin wrappers around `alSource*`/`alGenBuffers`; `source` class; WAV (`SDL_LoadWAV_RW`) + OGG decode. |
| `oggstream.cpp` | 296 | libvorbisfile streaming into queued AL buffers. |
| `soundlocation.cpp` | 307 | One live sound instance (position, priority, lifetime). |
| `soundscheduler.cpp` | 163 | Priority/distance-based source allocation. |
| `sound.h` | 470 | Hardcoded sound list (`S_*`) — **part of the game protocol**. |

### 1.5 Network / server

| File | LOC | Purpose |
|---|---:|---|
| `server.cpp` | 5 063 | Whole server (game state, physics tick, demos, bans, masterserver announce) + `main()` for the standalone binary (`#ifdef STANDALONE`, 5007). |
| `server.h` | 662 | `client`, `sflaginfo`, server globals, **`servercommandline scl`** (all `-` args). |
| `serverfiles.h` | 2 148 | X-macro registration of every server parameter; also a *server-side* map header reader (191-270). |
| `serveractions.h` | 351 | Admin/role action implementations. |
| `serverchecks.h` | 86 | Lag/ping/spj heuristics. |
| `servercontroller.h` | 124 | Daemon/service abstraction (Windows service subclass at 13). |
| `serverevents.h` | 194 | Grenade/explosion event processing. |
| `serverms.cpp` | 372 | Masterserver registration + LAN/port ping responses (raw ENet sockets). |
| `serverbrowser.cpp` | 1 446 | Concurrent DNS resolver **thread** + server-browser UI. |
| `client.cpp` | 771 | Client networking: `clienthost`, connect/disconnect, `getclientdata`, demo recording hookup, signed-gun-list adler. |
| `clients2c.cpp` | 1 486 | Client-side handler for every server→client message; **demo recorder** (1437). |
| `clientgame.cpp` | 1 851 | Client game logic: modes, spawns, team state, `updateworld`. |
| `master.cpp` | 741 | Master-server daemon (`ac_master` binary, `MASTER_OBJS`). |
| `protocol.h` | 249 | `PROTOCOL_VERSION 1300` (line 10), `DEMO_VERSION 2`, `EXT_VERSION 104`, all message enums. |
| `protocol.cpp` | 681 | `putint/getint`, `putuint/getuint`, `putfloat/getfloat` (lilswap), `putuintn/getuintn`, `putip4/getip4`, `sendstring/getstring`, crc. |
| `autodownload.cpp` | 541 | Fetch missing map/media packages over HTTP, with **threads** + mutexes. |
| `http.cpp` | 444 | Minimal HTTP GET over a raw ENet TCP socket. |

### 1.6 Game logic

| File | LOC | Purpose |
|---|---:|---|
| `weapon.cpp` | 1 758 | Every weapon's fire/reload/effects; `hudgun.h` (122) is its GL view-model renderer. |
| `physics.cpp` | 965 | `moveplayer`, collision, `raycube`, bounce ents. |
| `entity.h` | 666 | `persistent_entity` (line 30), entity type enums, `entity` with dynamic state. |
| `model.h` | 81 | Animation name/enum table (`ANIM_*`). |
| `geom.h` | 397 | `vec`, matrices, AABB, plane math. |
| `hudgun.h` | 122 | First-person gun sway/render. |
| `weapon.h` | 185 | `struct weapon`, gun table decls. |
| `docs.cpp` | 687 | In-game command reference generator/menu. |
| `wizard.cpp` | 187 | Server setup wizard (console Q&A). |
| `crypto.cpp` | 1 549 | Ed25519 + SHA-512 + Adler32 + base64 (bundled: Bernstein et al.); `lilswap`/`bigswap` used correctly. |
| `crypto_tools.h` | 1 068 | Ed25519 "high-speed high-security signatures" helper code. |
| `ge25519_base.data` | 850 | **Data**, not code: Ed25519 base-point table (`.data`, no extension). |
| `jpegenc.h` | 893 | Bundled JPEG *encoder* (map screenshots / `mapscreenshot`). |
| `winserviceinstaller.h` | 54 | Windows-only service install helper. |
| `main.cpp` | 1 608 | SDL init, GL context, input, screenshots, **main loop** (1520-1600), `main()` (1208). |

### 1.7 Bot AI (`bot/`, 11 files, 8 781 LOC)

| File | LOC | Purpose |
|---|---:|---|
| `ac_bot.cpp` | 2 062 | AssaultCube-specific bot glue (`ACBot`). |
| `ac_bot_ai.cpp` | 1 690 | AC bot navigation/aiming/shooting logic. |
| `ac_bot.h` | 333 | AC bot class decls. |
| `bot.cpp` | 1 407 | Base `bot` class (path following, movement). |
| `bot.h` | 844 | Base bot interface. |
| `bot_ai.cpp` | 398 | Base AI (line of sight, trigger handling). |
| `bot_util.cpp` | 634 | Misc bot helpers. |
| `bot_util.h` | 674 | Bot helper structs (only `static_cast` in the tree, 250/369). |
| `bot_waypoint.cpp` | 1 011 | **Waypoint file I/O + rendering** — raw int/float I/O without endian swap (§4.9b). |
| `bot_waypoint.h` | 353 | Waypoint/queue classes. |
| `botmanager.cpp` | 733 | Spawns/updates/despawns bot clients (runs **client-side**). |

---

## 2. GL census

`grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp *.h bot/*.cpp bot/*.h` over `src/`:

- **1 055 call sites**, **76 distinct** functions.
- `*.cpp` only (as the task suggested): 68 distinct / 1 001 sites; the extra 8
  live in headers (`vertmodel.h`, `varray.h`, `md2.h`, `md3.h`).

### 2.1 Total call counts (all files, descending)

```
85 glEnable            81 glDisable          77 glVertex2f         68 glTexCoord2f
63 glVertex3f          44 glBegin            43 glBlendFunc        39 glEnd
35 glMatrixMode        35 glLoadIdentity     28 glColor3f          25 glDisableClientState
24 glColor4f           24 glBindTexture      21 glRotatef          20 glPushMatrix
20 glPopMatrix         20 glDepthMask        19 glOrtho            16 glTranslatef
16 glEnableClientState 15 glScalef           13 glDepthFunc        13 glCullFace
12 glTexCoord2i        12 glColor3ub         11 glVertex3fv        11 glDeleteTextures
10 glLineWidth          8 glViewport          8 glVertex2d          8 glColorMask
 7 glTexCoordPointer    7 glGenTextures       6 glStencilOp         6 glGetFloatv
 6 glColor4ub           5 glVertexPointer     5 glTexParameteri     5 glTexEnvi
 5 glStencilFunc        5 glReadPixels         5 glGetString         5 glFogi
 5 glClear              4 glPolygonMode       4 glPixelStorei       4 glLoadMatrixf
 4 glDrawElements       4 glClearColor        3 glGetIntegerv       3 glColorPointer
 3 glClearDepth         2 glHint              2 glFogfv             2 glDrawArrays
 2 glDeleteLists        2 glCopyTexSubImage2D 2 glColor4ubv         2 glCallList
 1 glTexImage2D         1 glTexEnvfv          1 glShadeModel        1 glScissor
 1 glPolygonOffset      1 glNormalPointer     1 glNewList           1 glMultMatrixf
 1 glGetTexImage        1 glGenLists          1 glFrustum           1 glFogf
 1 glEndList            1 glColor3d           1 glClearStencil      1 glAlphaFunc
```

### 2.2 Per-file count and subsystem grouping

**R1 — rendergl (core GL, 305 calls):** `glVertex2f 28, glEnable 26, glVertex3f 24, glDisable 23,
glTexCoord2f 22, glMatrixMode 14, glBegin/glEnd 14, glRotatef 11, glLoadIdentity 8, glDepthFunc 7,
glBlendFunc 7, glBindTexture 7, glDeleteTextures 6, glColor3f 6, glViewport 5, glScalef 5,
glGetString 5, glFogi 5, glCullFace 5, glPushMatrix/PopMatrix 4, glDepthMask 4, glColor4f 4,
glTranslatef 3, glOrtho 3, glLoadMatrixf 3, glLineWidth 3, glGetFloatv 3, glGenTextures 3,
glColor3ub 3, glClearDepth 3, glClear 3, glReadPixels 2, glPolygonMode 2, glHint 2, glFogfv 2,
glCopyTexSubImage2D 2, glClearColor 2, glShadeModel 1, glScissor 1, glPolygonOffset 1,
glGetIntegerv 1, glFrustum 1, glFogf 1, glColor4ubv 1, glClearStencil 1`

**R2 — map geometry (rendercubes 21 + varray.h 21):**

- `rendercubes.cpp`: `glEnableClientState 5, glDisableClientState 5, glVertexPointer 2,
  glTexCoordPointer 2, glColorMask 2, glEnable 1, glDrawArrays 1, glDisable 1, glColorPointer 1,
  glBindTexture 1`
- `varray.h`: `glDisableClientState 10, glEnableClientState 5, glTexCoordPointer 2,
  glVertexPointer 1, glNormalPointer 1, glDrawArrays 1, glColorPointer 1`
- (`worldrender.cpp` and `tristrip.h` make **no** GL calls: pure geometry decisions.)

**R3 — renderhud (270):** `glVertex2f 34, glTexCoord2f 22, glEnable 22, glBlendFunc 21,
glDisable 20, glLoadIdentity 17, glOrtho 14, glPushMatrix/PopMatrix 12, glMatrixMode 12,
glTranslatef 11, glBegin/glEnd 11, glColor4f 10, glColor3f 8, glVertex3f 7, glColor3ub 7,
glRotatef 5, glScalef 4, glColor4ub 3, glBindTexture 3, glLineWidth 2, glClearColor 1, glClear 1`

**R4 — rendertext (15):** `glVertex2f 4, glTexCoord2f 4, glColor4ub 3, glBegin/glEnd 1,
glBlendFunc 1, glBindTexture 1`

**R5 — renderparticles (113):** `glVertex3f 22, glTexCoord2i 12, glTexCoord2f 12,
glBlendFunc 8, glBegin 7, glVertex3fv 4, glEnable 4, glDisable 4, glColor4f 4, glColor3f 4,
glScalef 3, glRotatef 3, glEnableClientState 3, glDisableClientState 3, glTexCoordPointer 2,
glEnd 2, glDrawElements 2, glDepthMask 2, glDepthFunc 2, glCullFace 2, glBindTexture 2,
glVertexPointer 1, glTranslatef 1, glPushMatrix 1, glPopMatrix 1, glGenTextures 1,
glDeleteTextures 1`

**R6 — models (rendermodel 24 + vertmodel.h 69 + md2.h 4 + md3.h 4):**

- `rendermodel.cpp`: `glDepthFunc 4, glColorMask 4, glColor4f 4, glGetFloatv 2, glEnable 2,
  glDisable 2, glColor3ub 2, glColor3f 2, glBlendFunc 2`
- `vertmodel.h`: `glDisableClientState 7, glDisable 6, glVertex3f 4, glTexCoord2f 4,
  glEnableClientState 3, glEnable 3, glDepthMask 3, glViewport 2, glMatrixMode 2,
  glLoadIdentity 2, glGenTextures 2, glDrawElements 2, glDeleteTextures 2, glDeleteLists 2,
  glCallList 2, glBindTexture 1, glVertexPointer 1, glTranslatef 1, glTexCoordPointer 1,
  glScalef 1, glReadPixels 1, glPushMatrix 1, glPopMatrix 1, glPixelStorei 1, glOrtho 1,
  glNewList 1, glEndList 1, glGenLists 1, glMultMatrixf 1, glColorPointer 1, glColor3f 1,
  glClearColor 1, glClear 1, glBlendFunc 1, glBegin 1, glAlphaFunc 1`
- `md2.h`: `glCullFace 2, glEnable 1, glDisable 1`; `md3.h`: `glCullFace 2, glEnable 1, glDisable 1`

**R7 — shadow (55):** `glVertex2f 8, glEnable 7, glDisable 7, glStencilOp 6, glStencilFunc 5,
glMatrixMode 4, glLoadIdentity 3, glEnd 2, glDepthMask 2, glCullFace 2, glColorMask 2, glBegin 2,
glPushMatrix 1, glPopMatrix 1, glOrtho 1, glColor3f 1, glBlendFunc 1`

**R8 — water (31):** `glEnable 6, glDepthMask 5, glBindTexture 5, glDisable 4, glMatrixMode 3,
glLoadIdentity 3, glBlendFunc 2, glLoadMatrixf 1, glColor4ubv 1, glColor3f 1`

**R9 — texture/TMU (texture.cpp 32):** `glTexParameteri 5, glTexEnvi 5, glVertex3f 4,
glTexCoord2f 4, glGetIntegerv 2, glDepthMask 2, glDeleteTextures 2, glBindTexture 2,
glTexImage2D 1, glTexEnvfv 1, glPixelStorei 1, glGenTextures 1, glBegin/glEnd 1`

**R10 — menus (16):** `glVertex2f 3, glRotatef 2, glEnable 2, glDisable 2, glScalef 1,
glPushMatrix 1, glPopMatrix 1, glLoadIdentity 1, glEnd 1, glBegin 1, glColor3f 1`

**R11 — editor/entity overlays (editing.cpp 32, entities.cpp 30):**

- `editing.cpp`: `glVertex2d 8, glEnable 6, glDisable 6, glLineWidth 3, glEnd 2, glDepthMask 2,
  glBegin 2, glGetFloatv 1, glColor3f 1, glColor3d 1`
- `entities.cpp`: `glVertex3fv 7, glEnd 4, glBegin 4, glEnable 3, glDisable 3, glColor3f 3,
  glVertex3f 2, glLineWidth 2, glColor4f 2`

**R12 — main.cpp (7):** `glReadPixels 2, glPixelStorei 2, glViewport 1, glGetTexImage 1,
glBindTexture 1` — map screenshots (`mapscreenshot`, main.cpp:348-460).

**R13 — misc:** `weapon.cpp 2` (`glScalef`, `glLoadIdentity`), `bot/bot_waypoint.cpp 4`
(`glPolygonMode 2, glEnable 1, glDisable 1` — waypoint debug lines).

### 2.3 Non-GL1.1 surface (what makes this "not a plain GL1 driver")

**There are no shaders, no VBOs, no FBOs, no VAOs.** Verified — searched for
`GLSL|glCreateShader|glShaderSource|glUseProgram|glUniform|glBindAttribLocation|glGetAttribLocation|glLinkProgram|glCompileShader|GL_ARRAY_BUFFER|GL_ELEMENT_ARRAY_BUFFER|glGenBuffers|glBindBuffer|glBufferData|glGenFramebuffers|glBindFramebuffer|GL_FRAMEBUFFER|glGenVertexArrays|glBindVertexArray|glDrawRangeElements|glVertexAttribPointer|glGenRenderbuffers`:
only 4 hits, all about `glDrawRangeElementsEXT` (`rendergl.cpp:19,84`,
`protos.h:106`, `vertmodel.h:552`).

What *is* beyond plain GL 1.1:

| Feature | Where | Why it matters for ps3gl |
|---|---|---|
| `GL_ARB_multitexture` (+`glActiveTextureARB`, `glClientActiveTextureARB`, `glMultiTexCoord2f/3fARB`) | `rendergl.cpp:66-69`; 12 `glActiveTexture_`, 10 `glClientActiveTexture_`, plus `glMultiTexCoord*` in `water.cpp`, `renderparticles.cpp`, `texture.cpp`, `varray.h` | Exactly **2 TMU** are used (TMU0 = world/detail, TMU1 = decal/reflection). |
| `GL_ARB/EXT_texture_env_combine` | `texture.cpp:719-800` (`parsetmufunc`, `setuptmu`), texenv strings like `"T * P x 2"` | ps3gl must implement texenv **combine programs** (`GL_COMBINE_RGB/ALPHA_ARB`, `GL_SOURCE0_*`, `GL_OPERAND0_*`, `GL_RGB_SCALE_ARB`), not just `GL_MODULATE`. |
| `GL_EXT_multi_draw_arrays`, `GL_EXT_draw_range_elements` | `rendergl.cpp:75-84`; used at `vertmodel.h:552` (`glDrawRangeElements_`) | Batched draws — the fast path for map geometry and models. |
| `GL_EXT_stencil_two_side` / `GL_ATI_separate_stencil` / `GL_EXT_stencil_wrap` | probed at `rendergl.cpp:86-104`; used in `shadow.cpp` | Two-sided stencil shadows: `glActiveStencilFace_` 2 sites, `glStencilOpSeparate_` 2, `glStencilFuncSeparate_` 1. |
| `GL_EXT_texture_filter_anisotropic` | `rendergl.cpp:106-111` | Optional; skipped when absent. |
| `GL_ARB_fragment_program` — **used only as a capability probe!** | `rendergl.cpp:113-118`: if absent → **`waterreflect = waterrefract = 0`** | ps3gl must *advertise* it in `GL_EXTENSIONS`, otherwise water reflection/refraction silently disappears. Cheapest fidelity win in the port. |
| **Display lists** (`glGenLists/glNewList/glEndList/glCallList/glDeleteLists`) | `vertmodel.h:331,368,552` (`mdldlist` model cache) | ps3gl must record/replay display lists, or set `mdldlist=0` (already a supported variable). |
| `glCopyTexSubImage2D` | `rendergl.cpp:765` (water reflection scissor copy), `rendergl.cpp:883` (reflection-cull "depth" texture) | RSX needs render-target→texture copy, or re-render into a texture-backed surface. |
| `glReadPixels` (`GL_DEPTH_COMPONENT`/`GL_FLOAT`) | `rendergl.cpp:1006` (`readdepth` → cursor depth for the editor) | Depth readback — often unimplemented on console backends; editor-only, stubbable. |
| `glGetTexImage` | `main.cpp:384` (map screenshot) | Stubbable (screenshots optional). |
| `glAlphaFunc` | `vertmodel.h` (1 site) | GL1.1, needs alpha test. |
| `glPolygonOffset`, `glPolygonMode(GL_LINE)`, `glLineWidth`, `glScissor`, `glShadeModel`, `glHint`, `glFog*` | editor/wireframe/fog paths | GL1.1 but commonly missing on trimmed console backends. |

Extension pointers are resolved through **one** function,
`rendergl.cpp:28 getprocaddress()` → `SDL_GL_GetProcAddress` (line 30). Nine
pointers are fetched (`glActiveTextureARB`, `glClientActiveTextureARB`,
`glMultiTexCoord2fARB`, `glMultiTexCoord3fARB`, `glMultiDrawArraysEXT`,
`glMultiDrawElementsEXT`, `glDrawRangeElementsEXT`, `glActiveStencilFaceEXT`,
`glStencilOpSeparateATI`, `glStencilFuncSeparateATI`).

### 2.4 The frame, in order (`rendergl.cpp:1019 gl_drawframe`)

```
dodynlights() -> drawminimap -> recomputecamera -> fog setup -> setperspective
-> drawreflection (x2: reflect, refract)        [glCopyTexSubImage2D + glScissor]
-> glClear (color/depth/stencil)
-> resetcubes; render_world (quadtree walk); setupstrips; renderstripssky
-> sky envbox (glDepthFunc GL_GREATER, 4 quads)
-> setuptmu(0,"T * P x 2"); renderstrips        [map geometry: client arrays]
-> models: mapmodels -> stencil shadows -> edit entities -> clients -> entities/bounces
-> drawhudgun -> resettmu
-> render_particles(PT_DECAL_MASK)  (decals, depth-off)
-> renderwater (reflection/refraction textures)
-> render_particles(~PT_DECAL_MASK)
-> editor wireframe overlay (glPolygonMode GL_LINE)
-> gl_drawhud (2D HUD/menus/console)
```

That is 12+ passes over the same framebuffer — ps3gl's batcher must support
cheap per-pass state changes (blend/depthmask/cull/texture binding).

---

## 3. Platform guards (`_WIN32`/`WIN32`/`__APPLE__`/`linux`/etc.)

Total preprocessor conditionals in `src/`: **277**; of these **64 lines in 16
files** are platform-conditional. They are listed below as **54 gate rows**
(some rows merge adjacent lines that belong to the same guard), each with
`file:line`. `PS3` appears **0** times — there is no PS3 code in the tree yet.

| file:line | guard | what it gates |
|---|---|---|
| `client.cpp:498` | `WIN32` | 1 bit of the client "signature" byte in `getclientdata` (client-id tagging) |
| `client.cpp:501` | `__APPLE__` | another bit of the same signature |
| `client.cpp:507` | `__GNUC__` | another bit of the same signature |
| `log.cpp:5` | `!WIN32 && !__APPLE__` | `AC_USE_SYSLOG`: `<syslog.h>`, `<signal.h>`, syslog facilities/levels |
| `main.cpp:18` | `WIN32` | fatal error → `MessageBox()` vs `printf` |
| `main.cpp:112` | `WIN32` | `relativemouse` default forced to relative on Windows |
| `main.cpp:235` | `WIN32 && !_DEBUG` | `SetPriorityClass(...)` |
| `main.cpp:510` | `WIN32 \|\| __APPLE__ \|\| !WIN32` | **always true** — a no-op guard around `setresdata` |
| `main.cpp:977` | `WIN32` | Win10 WIN+D windowed mouse workaround |
| `main.cpp:1150` | `THISISNOTDEFINED //WIN32` | dead code: `parsecommandline` (disabled everywhere) |
| `main.cpp:1212` | `WIN32` (+`_DEBUG`,`__GNUC__` nested) | MSVC SEH `__try`, `_set_printf_count_output(1)` |
| `main.cpp:1373` | `!__APPLE__` | `IMG_Load("packages/misc/icon.png")` + `SDL_SetWindowIcon` |
| `main.cpp:1378` | `__APPLE__` | `SDL_SetHintWithPriority(SDL_HINT_MOUSE_RELATIVE_MODE_WARP,…)` |
| `main.cpp:1602` | `WIN32 && !_DEBUG && !__GNUC__` | `__except(stackdumper(...))` |
| `master.cpp:718` | `!WIN32` | `signal(SIGUSR1, reloadsignal)` |
| `openal.cpp:97` | `__APPLE__` | macOS quirk: skip `alSourcei(AL_BUFFER)` when `buf_id==0` |
| `rendergl.cpp:118` | `WIN32` | S3 UniChrome: force `mdldlist = 0` |
| `rendergl.cpp:440` | `WIN32` | `fixresizedscreen()` — Win32 client-rect hack (`screenproc` macro, `SetWindowPos`) |
| `server.cpp:4974` | `WIN32` | `SetPriorityClass(HIGH_PRIORITY_CLASS)` |
| `server.cpp:4981` | `!WIN32` | `signal(SIGHUP, quitproc)` |
| `server.cpp:5022` | `WIN32` | `_CrtDumpMemoryLeaks`, MSVC SEH `__try` |
| `server.cpp:5025` | `!__GNUC__` | `__try` around `main()` |
| `server.cpp:5048` | `WIN32` | Windows service: `new winservice(...)` |
| `server.cpp:5058` | `WIN32 && !_DEBUG && !__GNUC__` | `__except(stackdumper(...))` |
| `stream.cpp:5` | `!WIN32` | `<unistd.h> <sys/stat.h> <sys/types.h> <dirent.h>` |
| `stream.cpp:114` | `WIN32` vs else | `fileexists`: `GetFileAttributes` vs `access(R_OK/W_OK)` |
| `stream.cpp:132` | `WIN32` vs else | `createdir`: `CreateDirectory` vs `mkdir(path,0777)` |
| `stream.cpp:151` | `WIN32` | `getregszvalue()` (registry) for the "My Documents" default homedir |
| `stream.cpp:181` | `WIN32` | homedir `?MYDOCUMENTS?` substitution |
| `stream.cpp:274` | `!WIN32 && !_DIRENT_HAVE_D_TYPE` | capability message about slow dir listing |
| `stream.cpp:281` | `!WIN32` | `readdir_r_()` wrapper |
| `stream.cpp:297`,`364` | `WIN32` | `FindFirstFile`/`WIN32_FIND_DATA` vs `opendir/readdir` |
| `stream.cpp:555` | `!WIN32` | `<sys/statvfs.h>`, `MINFSSIZE` (50 MB free-space check) |
| `stream.cpp:571` | `!WIN32` | `statvfs()` free-space check before writing |
| `stream.cpp:589` | `WIN32` vs else | `fopen` vs `tmpfile()` for the write-then-rename dance |
| `tools.cpp:354` | `WIN32 && !_DEBUG && !__GNUC__` | `stackdumper()` (needs `Dbghelp`) |
| `tools.cpp:382` | `linux`/`__linux`/`__linux__` | `<execinfo.h>` `backtrace()` stack dumper |
| `wizard.cpp:5` | `WIN32` | `#pragma warning` + `<windows.h>` usage |
| `wizard.cpp:11` | `__GNUC__` | pragma variant |
| `wizard.cpp:93`,`115`,`123` | `WIN32` / `__GNUC__` | service-name prompt, press-any-key, console title |
| `worldocull.cpp:91` | `__GNUC__` | GCC statement-expressions for `ca()`/`ma()` macros |
| `platform.h:1` | `__GNUC__` | `#undef _FORTIFY_SOURCE` |
| `platform.h:17` | `__GNUC__` | `<new> <signal.h>` vs `<new.h>` |
| `platform.h:27` | `WIN32` | `<windows.h>`, `<tlhelp32.h>`, `<Dbghelp.h>`, `ZLIB_DLL`, `NO_POSIX_R` |
| `platform.h:45`,`58` | `__APPLE__` | OpenAL/Vorbis header paths (`OpenAL/al.h` vs `AL/al.h`), `MOD_KEYS_CTRL` (Cmd vs Ctrl) |
| `platform.h:73` | `WIN32 \|\| __APPLE__ \|\| !STANDALONE \|\| AC_FORCE_SDL_THREADS` | **`AC_USE_SDL_THREADS`** — SDL threads/semaphores instead of pthreads (`tools.cpp:713`) |
| `servercontroller.h:13` | `WIN32` | `struct winservice : servercontroller` |
| `tools.h:16` | `__GNUC__` | `ASSERT` → `asm("int $3")` vs `__asm int 3` |
| `tools.h:89` | `WIN32`/`!__GNUC__` | MSVC pragma block |
| `tools.h:108` | `__GNUC__` | `PRINTFARGS` format attribute |
| `tools.h:818` | `__GNUC__ >= 4 && !WIN32 && !__APPLE__` | `__builtin_bswap*` if available |
| `tools.h:977` | `WIN32 && !_DEBUG && !__GNUC__` | `stackdumper` decl |
| `vertmodel.h:183,301,368` | `__GNUC__ && __OPTIMIZE__ && !__clang__ && !__ICL && __GNUC_MINOR__>4` | `#pragma GCC optimize` for hot loops |
| `bot/botmanager.cpp:426` | `WIN32` | bot thread/timing quirk |

Notes for the port:

- **Windows-only** (24 sites): `MessageBox`, `SetPriorityClass`, registry,
  `FindFirstFile`, SEH, services — all compile out on PS3.
  **Apple-only** (5 sites): cosmetic / OpenAL path. **POSIX-only**:
  `log.cpp:5` (syslog), `stream.cpp` (unistd/dirent/statvfs),
  `master.cpp:718` (SIGHUP), `tools.cpp:382` (execinfo).
- PS3 is *neither* Windows nor Apple, so by default it takes the POSIX branch
  of `log.cpp:5`, `stream.cpp:5` and `tools.cpp:382`. `syslog`, `statvfs`,
  `execinfo` and `signal(SIGHUP)` must be neutralised behind `#ifdef PS3`
  (A4/T06).
- `AC_USE_SDL_THREADS` is already on for a non-STANDALONE build; a standalone
  `-dedicated` PS3 build must either define `AC_FORCE_SDL_THREADS` or provide
  pthreads + `sem_timedwait` (`tools.cpp:762-800`).

---

## 4. Endianness / serialization audit

### 4.1 The mechanisms already in the tree

`tools.h:812-885`:

```c
const int islittleendian = 1;                        // 812 (byte-pattern test)
#define endianswap16 SDL_Swap16 / __builtin_bswap16 / manual   // 814/819/823
template<class T> inline T endianswap(T n)           // 828  byte-reverse
template<class T> inline void endianswap(T*, int)    // 834
template<class T> inline T lilswap(T n)              // 846  no-op on LE, swap on BE
template<class T> inline void lilswap(T *buf,int len)// 847
template<class T> inline T bigswap(T n)              // 848
putlil/putbig/getlil/getbig (stream<>)               // 880-885
bool isbigendian()                                   // tools.cpp:461
```

`SDL_BYTEORDER` is used in `tools.h:838-843` and in `texture.cpp:167` (pixel
masks), so the BE path is compile-time selected and upstream-tested (shipped
1.3.0.2 supports PowerPC Macs).

`putint/getint` — the network primitives — are **byte-explicit**, therefore
endian-independent by construction (`protocol.cpp:13-35`):

```c
template<class T> static inline void putint_(T &p, int n)
{
    if(n<128 && n>-127) p.put(n);
    else if(n<0x8000 && n>=-0x8000) { p.put(0x80); p.put(n); p.put(n>>8); }
    else { p.put(0x81); p.put(n); p.put(n>>8); p.put(n>>16); p.put(n>>24); }
}
int getint(ucharbuf &p) { int c = (char)p.get(); if(c==-128) {...} else if(c==-127){...} else return c; }
```

`putuint/getuint` (7-bit varint, `protocol.cpp:63-101`), `putuintn/getuintn`
(bit-packed, 8 bits at a time), `putip4/getip4` (byte-at-a-time) are equally
byte-oriented. Only `putfloat_`/`getfloat` touch memory directly — and they do
`lilswap(&f, 1)` first (`protocol.cpp:106-121`). **The wire protocol needs no
work.**

Users of `putint/getint/putuint/getuint/putuintn/getuintn/putaint/getaint`:
**609 call sites** —

```
224 server.cpp        196 clients2c.cpp     35 client.cpp       25 protocol.cpp
 22 serverms.cpp       18 serverbrowser.cpp  18 editing.cpp      16 protos.h
 15 clientgame.cpp      7 worldio.cpp         2 serverfiles.h     1 crypto.cpp
```

### 4.2 `.cgz` map header (raw struct, 980 bytes)

Writer `worldio.cpp:786-791`:

```c
header tmp = hdr;
...
lilswap(&tmp.version, 4);      // version, headersize, sfactor, numents
lilswap(&tmp.waterlevel, 1);
lilswap(&tmp.maprevision, 4);  // maprevision, ambient, flags, timestamp
f->write(&tmp, sizeof(header));
```

Reader `worldio.cpp:930-990`:

```c
const int sizeof_header = sizeof(header), sizeof_baseheader = sizeof_header - sizeof(int) * 16;
f->read(&tmp, sizeof_baseheader) ...            // 955
f->read(&tmp.waterlevel, restofhead) ...        // 962
lilswap(&tmp.version, 4); lilswap(&hdr.waterlevel, 1); lilswap(&hdr.maprevision, 4);  // 957/987/989
```

Verified layout (host-compiler probe, §A.6 of intake-notes):

```
sizeof(header)=980  offsetof(version)=4  offsetof(waterlevel)=916  offsetof(maprevision)=924
sizeof(sqr)=16      sizeof(persistent_entity)=16   sizeof(demoheader)=428
```
`980 - 16*sizeof(int) = 980 - 64 = 916` == `offsetof(header,waterlevel)` — the
"base header + rest" split is exactly the struct boundary. **Fragile but
correct**: writer and reader must agree on padding, and `lilswap(&tmp.version,4)`
swaps 4 *consecutive* ints, relying on `version, headersize, sfactor, numents`
being adjacent with no padding (true: 4 consecutive `int`).

The `.cgz` writer/reader also refuse each other on the xmap path with an
explicit endian marker (`worldio.cpp:1385,1560`: `isbigendian() ? 1 : 0`).

### 4.3 Cube array (`sqr`) inside `.cgz` — **not** a raw struct dump

`rlencodecubes` (`worldio.cpp:118-165`) emits individual bytes only:

```
255 + count           = repeat previous cube
253                   = SOLID carrying all textures (editor/undo format)
SOLID                 = type + wtex + vdelta
default (type,floor,ceil,wtex,ftex,ctex,vdelta,utex,tag)  - one byte each
```
`rldecodecubes` (`worldio.cpp:169-230`) reads them back one byte at a time; the
only `memcpy(..., sizeof(sqr))` (lines 192/199) is the *in-memory* RLE repeat,
never file I/O. **`.cgz` cube data is fully endian-independent.** (The
feasibility note's claim that `rlencodecubes` memcpys raw `sqr` structs is
inaccurate — verified by reading the function.)

### 4.4 Entities (`worldio.cpp:793-801`, `1007-1020`; `serverfiles.h:191-270`)

```c
persistent_entity &tmp = sortedents[i].e;
lilswap((short *)&tmp, 4);   // x, y, z, attr1
lilswap(&tmp.attr5, 1);
f->write(&tmp, sizeof(persistent_entity));
```
Layout: `short x,y,z,attr1` @0..7, `uchar type,attr2,attr3,attr4` @8..11,
`short attr5` @12, `char attr6` @14, `uchar attr7` @15 → **16 bytes, no
padding**; the swap bases match the field offsets (probe: `offsetof(attr1)=6`,
`offsetof(attr5)=12`). Reader swaps identically (`worldio.cpp:1013`). ✔
Old formats (`oldentityformat`, 12 bytes) are handled and swapped too.

### 4.5 Demo files (`.dmo`)

`demoheader` (`protos.h:1120`): `char magic[16]; int version, protocol;
char desc[80]; char plist[322];` → **428 bytes** (426 rounded up; probe-verified).

- Write: `server.cpp:1056-1057` `lilswap(&hdr.version,1); lilswap(&hdr.protocol,1);`
- Read: `worldio.cpp:1202-1205`, `server.cpp:1226-1231` — read raw, then swap.
- Body (`server.cpp:1240-1295`): `[nextplayback int][chan int][len int][raw packet bytes]…`,
  every int `lilswap`ed on both sides (1253, 1268-1269, 1284).
- The payload is the raw ENet packet = wire format = already endian-safe.

⚠ `sizeof(demoheader)` is *not* a multiple of 4 and is written raw, i.e. **2
bytes of compiler padding land on disk**. Safe across compilers only because
all members are ≤4 bytes; keep the PS3 build's default alignment.

### 4.6 Models: `md2.h`, `md3.h`, `vertmodel.h`

Already endian-correct:

- `md2.h:89` `lilswap((int*)&header, sizeof(md2_header)/sizeof(int))`
- `md2.h:106` `lilswap(glcommands, numglcommands)`; `md2.h:132` `lilswap((float*)&frame, 6)`
- `md3.h:60-134` header.version/flags, tags, `tri` (3 ints), `tcverts` (2·n floats), `vertex` (4 shorts)
- `vertmodel.h:1107-1112` shadow-cache header (`size/frames/height/rad`)

These swap *by count*, assuming no padding inside those on-disk structs — true
for md2/md3 (all-`int`/all-`float`/all-`short` groups), and upstream-tested on
PPC.

### 4.7 Textures

`texture.cpp:167-172` is the only endian-sensitive spot, and it is already
conditional:

```c
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
#define RGBAMASKS 0xff000000, 0x00ff0000, 0x0000ff00, 0x000000ff
#define RGBMASKS  0xff0000, 0x00ff00, 0x0000ff, 0
#else
#define RGBAMASKS 0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000
#define RGBMASKS  0x0000ff, 0x00ff00, 0xff0000, 0
#endif
```

Decoding is delegated to **SDL2_image** (`IMG_Load_RW` for zip members,
`IMG_Load` for plain files, `texture.cpp:344-357`); the result is normalised by
`fixsurfaceformat()` (257) into a known byte order and uploaded with
`GL_UNSIGNED_BYTE` (`uploadtexture`, 123). Uploads therefore carry *byte*
order — ps3gl's `glTexImage2D` must accept `GL_RGBA`/`GL_UNSIGNED_BYTE` in
memory order and must not assume a 32-bit word layout. Nothing else in the
texture path touches endianness. `main.cpp:255 save_png` / `jpegenc.h` build
screenshots byte-wise. ✔

### 4.8 Everything else already swapped (grep-verified)

`lilswap`/`bigswap`/`endianswap` call sites: `crypto.cpp` (SHA-512/Ed25519,
45-46, 165-167, 245, 280-282), `zip.cpp` (all ZIP headers, 80-188),
`protocol.cpp:109,120` (float), `server.cpp` (demos: 898/960/1056/1230-1284),
`worldio.cpp` (map header, entities, xmap), `serverfiles.h` (server-side map
header reader, 191-270), `md2.h`/`md3.h`/`vertmodel.h`, `main.cpp:271` (PNG
IHDR, big-endian by spec), `oggstream.cpp:161` + `openal.cpp:291`
(`ov_read(..., isbigendian(), 2, 1, ...)` — correct 16-bit PCM word swap).
`stream<>::putlil/putbig/getlil/getbig` (`tools.h:880-885`) are used e.g. by
`main.cpp:1541` (`f->getlil<int>()`).

### 4.9 The **real** gaps (what T03 should actually do)

**(a) `server.cpp:4808` — IP truncated with a raw pointer (BE-visible bug).**

```c
uint ip = clients[i]->peer->address.host; // only 3 byte of the ip address
p.put((uchar*)&ip,3);                     // takes the LOW 3 bytes on LE,
                                          // the HIGH 3 bytes on BE
```
On PS3 the 3 "privacy masked" bytes are the wrong bytes, so the masking intent
(drop the last octet) silently breaks. Affects extended server info
(`EXT_PLAYERSTATS`). Fix: `p.put(ip); p.put(ip>>8); p.put(ip>>16);`.

**(b) Bot waypoint files — zero endian handling (the only unswapped file I/O
in the tree).** `bot/bot_waypoint.cpp` reads/writes raw `int`/`float`:

```
105/127/145/158/183-186/204-222   bfp->read(&x, sizeof(x))    // no lilswap
316/326-329/349-355               bfp->write(&x, sizeof(x))   // no lilswap
```
This covers `v_origin` (`vec` = 3 floats), `iFlags`, `sTriggerNr`, `sYaw`,
counts and path indices. Waypoint files shipped inside map packages are LE →
**broken on PS3**, and `savewaypoints` on PS3 produces BE files. T03 does not
own `bot/` → **OPEN ITEM**.

**(c) Editor undo (xmap) format is explicitly non-portable by design.**

```c
worldio.cpp:1385  f->printf("restorexmap version %d %d %d\n",
                    XMAPVERSION, isbigendian() ? 1 : 0, int(sizeof(world)));
worldio.cpp:1560  if(ATOI(args[2]) != (isbigendian() ? 1 : 0) || ...) reject
```
plus `hexbinwrite(f, &hdr, sizeof(header))` (1388) and a gzip'ed raw `sqr`
array (1390: `worldsize = cubicsize * sizeof(sqr)`). It *refuses* mismatched
files instead of corrupting them — acceptable, but PS3-created undos are not
portable and PC-created `xmapbackup` files are silently rejected on PS3. Only
matters if cross-platform co-op editing is a goal (Wave 4).

**(d) Robustness observations**

- `worldio.cpp:930-962` depends on `sizeof(header)` (980) and on padding; a
  compiler that pads differently breaks every `.cgz`. Add static asserts:
  `sizeof(header)==980`, `sizeof(sqr)==16`, `sizeof(persistent_entity)==16`,
  `sizeof(demoheader)==428`.
- `editing.cpp:460` sends `tmp.put((uchar*)((&b)+1), b.xs*b.ys*sizeof(sqr))` —
  a raw `sqr` array over the network inside `SV_EDITBLOCK` (gz-compressed).
  All fields are 1 byte so it is endian-safe, but it hard-codes "`struct block
  b` is immediately followed by the cube array" (an overwrite trick shared
  with `worldio.cpp`). Do not "clean up" that allocation.
- `serverfiles.h:191-270` is a *second* implementation of the map header reader
  (for standalone-server map scanning) and must be patched together with
  `worldio.cpp`.

---

## 5. ENet surface

Bundled at `vendor/AC/source/enet`; the upstream `Makefile` even builds it
(`libenet` target). Only `enet/enet.h` is included, from `platform.h:26` (plus
`enet/time.h` in `master.cpp`).

**35 distinct `enet_*` symbols** (207 occurrences) and 8 `ENet*` types
(`ENetAddress 40, ENetPacket 24, ENetSocket 23, ENetBuffer 15,
ENetSocketSet 3, ENetPeer 3, ENetHost 2, ENetEvent 2`).

Per-file: `server.cpp 38, master.cpp 34, serverms.cpp 26, serverbrowser.cpp 25,
client.cpp 14, tools.h 11, http.cpp 11, tools.cpp 9, serverfiles.h 6,
protocol.cpp 6, main.cpp 6, server.h 5, protos.h 4, log.cpp 3, clients2c.cpp 3,
packetqueue.cpp 2, world.cpp 1, entity.h 1, cube.h 1, clientgame.cpp 1`.

Host/peer creation:

| Site | What |
|---|---|
| `main.cpp:1355` | `enet_initialize()` (game binary) |
| `client.cpp:90` | `clienthost = enet_host_create(NULL, 2, 3, 0, 0)` — 2 peers, 3 channels |
| `client.cpp:94` | `enet_host_connect(clienthost, &address, 3, 0)` |
| `client.cpp:308` | `enet_host_destroy(clienthost)` |
| `server.cpp:4932` | `serverhost = enet_host_create(&address, scl.maxclients+1, 3, 0, scl.uprate)` |
| `server.cpp:4702` | `enet_host_destroy(serverhost)` |
| `server.cpp:4987` | `atexit(enet_deinitialize)` (dedicated) |
| `server.cpp:5054` | `enet_initialize()` (standalone binary) |
| `master.cpp:703-704` | `enet_initialize()` / `atexit(enet_deinitialize)` (master daemon) |

Raw sockets (bypassing the host layer):

| Site | Socket |
|---|---|
| `serverms.cpp:56-57` | TCP socket for master registration (+ `enet_socket_bind`) |
| `serverms.cpp:345-356` | UDP `pongsock` (server-info pings) + UDP `lansock` (LAN announce, `SO_REUSEADDR`) |
| `serverbrowser.cpp:346` | UDP `pingsock` (browser pings) |
| `master.cpp:226,243-246` | UDP `pingsocket`, TCP `serversocket` (+ bind) |
| `http.cpp:94` | TCP socket for HTTP GET |
| `log.cpp:56` | UDP socket to `localhost` (remote logging) |

Event handling (the "callbacks"):

- Client: `client.cpp:536-590`, `ENetEvent event` in `getclientdata()`, switch
  on `CONNECT` (553) / `RECEIVE` (564) / `DISCONNECT` (576).
- Server: `server.cpp:4641-4700` in `serverslice()`, same three cases.
  `serverslice(5)` is the dedicated main loop (`server.cpp:~5004`);
  `serverslice(0)` is called from the client main loop (`main.cpp:1561`).

Port notes: ENet is endian-safe on its own (`ENET_HOST_TO_NET_*` within enet)
and needs only BSD sockets — `lv2` provides them. Keep `enet_time_set(0)`
(`server.cpp:4989`). Non-blocking `enet_socket_wait` / `enet_socketset_select`
(`tools.cpp`, `serverbrowser.cpp`) work with real BSD sockets.

---

## 6. OpenAL surface

**32 distinct `al*`/`alc*` symbols**, 60 call sites, confined to **3 files**
(`openal.cpp 32, audiomanager.cpp 20, oggstream.cpp 8`);
`soundlocation.cpp`/`soundscheduler.cpp` only use the C++ wrappers
(`source`/`location`), never AL directly. Headers: `AL/al.h`, `AL/alc.h`
(`platform.h:60-63`) plus **libvorbisfile** (`vorbis/vorbisfile.h`).

Call sites:

```
openal.cpp:      alIsSource, alIsBuffer, alGetError, alGetString, alGenSources, alDeleteSources,
                 alSourcei (AL_BUFFER / AL_LOOPING / AL_SOURCE_RELATIVE),
                 alSourcef (AL_REFERENCE_DISTANCE / AL_ROLLOFF_FACTOR / AL_GAIN / AL_PITCH / AL_SEC_OFFSET),
                 alSource3f (AL_POSITION / AL_VELOCITY),
                 alGetSourcei (AL_BUFFERS_QUEUED / AL_SOURCE_STATE / AL_SOURCE_TYPE),
                 alGetSourcef, alGetSourcefv, alSourceQueueBuffers, alSourceUnqueueBuffers,
                 alSourcePlay / Stop / Rewind, alGenBuffers, alDeleteBuffers, alBufferData
audiomanager.cpp: alcIsExtensionPresent(ALC_ENUMERATION_EXT), alcGetString(ALC_DEVICE_SPECIFIER),
                 alcOpenDevice, alcCreateContext, alcMakeContextCurrent, alcDestroyContext,
                 alcCloseDevice, alcSuspendContext, alcProcessContext,
                 alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED), alListenerf(AL_GAIN),
                 alListenerfv(AL_ORIENTATION), alListenerfv(AL_POSITION),
                 alGetString(AL_RENDERER / AL_VENDOR / AL_VERSION)
oggstream.cpp:   alGenBuffers, alIsBuffer, alDeleteBuffers, alBufferData,
                 alGetSourcei(AL_BUFFERS_PROCESSED), alSourceUnqueueBuffers, alSourceQueueBuffers
```

37 distinct `AL_/ALC_` constants, all OpenAL 1.1 core (`ALC_ENUMERATION_EXT`
is the only extension). Formats: `AL_FORMAT_MONO8/16`, `AL_FORMAT_STEREO8/16`.
Error strings are enumerated (`AL_INVALID_NAME/ENUM/…`).

Three details for A3/T05:

1. `audiomanager.cpp:585,687` — `alcSuspendContext`/`alcProcessContext` must be
   accepted (as no-ops if needed); they are not "stop the mixer".
2. WAV loading uses **SDL**, not AL: `SDL_LoadWAV_RW`/`SDL_FreeWAV`/
   `SDL_AudioSpec` in `openal.cpp`. The PS3 build needs SDL's file parsers (no
   device required) or a replacement.
3. Streaming (`oggstream.cpp`) relies on `alSourceQueueBuffers` +
   `AL_BUFFERS_PROCESSED` polling — queueing must be real.

`isbigendian()` is passed to `ov_read()` in both OGG paths, so 16-bit PCM is
byte-swapped correctly on PPU. ✔

---

## 7. SDL surface

**177 distinct `SDL_*` symbols**, 454 occurrences over 20 files:
`main.cpp 201, serverbrowser.cpp 69, texture.cpp 49, tools.cpp 25,
console.cpp 21, autodownload.cpp 19, menus.cpp 12, tools.h 11, protos.h 10,
stream.cpp 7, cube.h 7, vertmodel.h 5, openal.cpp 5, platform.h 4,
renderhud.cpp 2, jpegenc.h 2, bot/bot_waypoint.cpp 2, rendergl.cpp 1,
console.h 1, client.cpp 1`.

Grouped by function:

| Group | Symbols | Where |
|---|---|---|
| **Video / window** | `SDL_Init`, `SDL_InitSubSystem(SDL_INIT_VIDEO)`, `SDL_CreateWindow`, `SDL_DestroyWindow`, `SDL_SetWindowFullscreen`, `SDL_SetWindowSize/Position`, `SDL_SetWindowIcon`, `SDL_ShowWindow/HideWindow`, `SDL_GetWindowSize/Flags`, `SDL_GetDisplayMode/NumDisplayModes/GetDisplayBounds`, `SDL_SetWindowBrightness`, `SDL_GetWindowWMInfo`, `SDL_SYSWM_X11`, `SDL_VIDEO_DRIVER_WINDOWS`, `SDL_WINDOW_*` | `main.cpp:558-660` (`setupscreen`), `main.cpp:180-200` |
| **GL context** | `SDL_GL_SetAttribute` (DEPTH/STENCIL/DOUBLEBUFFER/MULTISAMPLEBUFFERS/MULTISAMPLESAMPLES), `SDL_GL_CreateContext`, `SDL_GL_DeleteContext`, `SDL_GL_SetSwapInterval`, `SDL_GL_SwapWindow`, `SDL_GL_GetProcAddress` | `main.cpp:603-660`, `rendergl.cpp:28-30` (the *only* proc-address source), `renderhud.cpp:1211,1287`, `main.cpp:1573` |
| **Input / events** | `SDL_PollEvent`, `SDL_KEYDOWN/KEYUP`, `SDL_MOUSEBUTTONDOWN/UP`, `SDL_MOUSEMOTION`, `SDL_MOUSEWHEEL`, `SDL_TEXTINPUT`, `SDL_WINDOWEVENT*` (12 variants), `SDL_GetKeyboardState`, `SDL_GetModState`, `SDL_GetScancodeFromName/Name`, `SDL_Scancode`, `SDL_SetRelativeMouseMode`, `SDL_WarpMouse(InWindow)`, `SDL_ShowCursor`, `SDL_StartTextInput/StopTextInput`, `SDL_SetClipboardText/GetClipboardText`, `SDL_AC_BUTTON_*` (AC's own) | `main.cpp:783-1030` (`checkinput`) |
| **Threads / sync** | `SDL_CreateThread`, `SDL_WaitThread`, `SDL_DetachThread`, `SDL_GetThreadID`, `SDL_CreateMutex/LockMutex/UnlockMutex/DestroyMutex`, `SDL_CreateCond/CondWait/CondWaitTimeout/CondSignal`, `SDL_CreateSemaphore/SemWait/SemTryWait/SemWaitTimeout/SemValue/SemPost/DestroySemaphore` | `serverbrowser.cpp:34-130` (resolver thread), `autodownload.cpp:141-198`, `tools.cpp:713-760` (`sl_*` over SDL) |
| **Timing** | `SDL_GetTicks`, `SDL_Delay` | `main.cpp:727,1031,1526` (**the game clock**), `limitfps` |
| **Files (RWops)** | `SDL_RWops`, `SDL_AllocRW`, `SDL_FreeRW`, `stream::rwops()` | `texture.cpp:346-352` (zip member → `IMG_Load_RW`), `stream.cpp` |
| **Surfaces / blit** | `SDL_Surface`, `SDL_CreateRGBSurface(From)`, `SDL_FreeSurface`, `SDL_BlitSurface`, `SDL_GetColorKey`, `SDL_SetSurfaceAlphaMod`, `SDL_ALPHA_OPAQUE`, `SDL_SaveBMP(_RW)`, `SDL_LoadWAV_RW`, `SDL_FreeWAV`, `SDL_Color`, `SDL_Rect`, `SDL_SWSURFACE`, `SDL_GetError`, `SDL_ClearError`, `SDL_SetGamma` | `texture.cpp`, `main.cpp:348-470` (screenshots), `openal.cpp` (WAV) |
| **Version / init macros** | `SDL_MAJOR/MINOR/PATCHLEVEL`, `SDL_COMPILEDVERSION`, `SDL_VERSIONNUM`, `SDL_version`, `SDL_GetVersion`, `SDL_INIT_TIMER`, `SDL_INIT_NOPARACHUTE`, `SDL_main`, `SDL_SetModuleHandle` | `main.cpp:1344-1356` |
| **Endian macros** | `SDL_Swap16/32/64`, `SDL_BYTEORDER`, `SDL_BIG_ENDIAN`, `SDL_LIL_ENDIAN` | `tools.h:814-842`, `texture.cpp:167` |
| **SDL_image** | `IMG_Load`, `IMG_Load_RW`, `SDL_image.h` | `texture.cpp:351,357`, `main.cpp:1374` |

### 7.1 The two SDL facts that change the plan

1. **There is no SDL GL context on PSL1GHT**, and AC needs exactly one
   handshake: `SDL_GL_SetAttribute` → `SDL_CreateWindow(...SDL_WINDOW_OPENGL)`
   → `SDL_GL_CreateContext` → `SDL_GL_SwapWindow`, all inside
   `main.cpp:558-660` (`setupscreen` / `resetgl`), plus
   `SDL_GL_GetProcAddress` at `rendergl.cpp:28`. **Two functions to rewrite**
   for PS3 (create the ps3gl/RSX context ourselves; swap = ps3gl flip).
2. **`SDL_GetTicks()` is the game clock** (`main.cpp:1526`) and `SDL_Delay` is
   the frame limiter (`limitfps`, 711-735). PSL1GHT SDL must provide these
   monotonically or the whole simulation speed is wrong. (`SDL_SetGamma` is
   already replaced by AC's own `setgamma`, `main.cpp:520`.)

---

## 8. Structure: startup, main loop, map load, lightmaps, versions

### 8.1 `main()` — `main.cpp:1208` (game binary)

```
1208  int main(argc, argv)
1215  (WIN32) MSVC SEH prologue, _set_printf_count_output
1228  setlocale(LC_ALL,"POSIX"); bootclientlog
1233  initmap = rndmapname(); crosshair/gun name tables
1241  pushscontext(IEXC_CFG); persistidents=false
1247  parse argv (-d/--dedicated via scl.checkarg, --home, --mod, --init, --version,
      --protocol, --loadmap=, --loaddemo=, ...; all in servercommandline)
1329  sethomedir(DEFAULTPROFILEPATH); entropy_init(...); initclientlog()
1336  createconfigtemplates("config/configtemplates.zip")
1344  SDL_Init(SDL_INIT_TIMER|SDL_INIT_VIDEO)
1352  SDL_GetVersion (mismatch warning)
1355  enet_initialize()
1357  initclient()                        // client.cpp
1359  initserver(dedicated)               // "never returns if dedicated"
1361  empty_world(7, true)                // 128^2 default world
1364  SDL_InitSubSystem(SDL_INIT_VIDEO)
1367  setupscreen(useddepthbits, usedfsaa)// SDL GL attrs + CreateWindow + GL_CreateContext
1373  IMG_Load(icon.png) + SDL_SetWindowIcon        (!__APPLE__)
1379  SDL_ShowCursor(0)
1380  gl_checkextensions(); gl_init(screenw, screenh, depthbits, fsaa)
1383  notexture = noworldtexture = textureload("packages/misc/notexture.jpg")
1387  updateigraphs(); autostartscripts("_veryfirst_")
1389  execfile("config/font.cfg"); setfont("mono"); setfont("default")
1393  loadingscreen(); particleinit()
1395  audiomgr.initsound()
1398  addmenu(...) x11 (score/server/search/serverinfo/kick/ban/forceteam/
      giveadmin/reference/apply/downloaddemo)
1411  exec config/{scontext,keymap,menus,scripts,prefabs,sounds,securemaps,admin}.cfg
      + execfile mapmodelattributes/servers/pcksources/authkeys/authprivate
1419  loadcertdir(); loadhistory(); setupautodownload(); loadallxmaps()
1427  (raw byte array = "packages/textures/kurt/klite2.jpg") -> setresdata via getlil()
1439  autostartscripts("_beforesaved_"); execfile("config/saved.cfg") (or defaults.cfg)
1448  exechook(afterinit); autostartscripts(""); execfile(autoexec.cfg)
1456  preload_playermodels(); preload_hudguns(); preload_entmodels()
1461  execfile("config/docs.cfg")
1465  copystring(clientmap, initmap|initdemo)   // default map from rndmapname()
1474  localconnect()                             // boots a local server
1476  execute(initscript); inputgrab(true); inmainloop=true
1520  for(;;) { ... main loop ... }
```

### 8.2 The main loop — `main.cpp:1520-1600`

```
millis   = SDL_GetTicks() - clockrealbase;  clockfix scaling; clockvirtbase
limitfps(millis, totalmillis)                  // frame limiter
elapsed  = millis - totalmillis
curtime  = multiplayer() ? (ispaused?0:elapsed) : gamespeed-scaled elapsed (+demo skip)
lastmillis += curtime; totalmillis = millis
checkinput()                                   // SDL events + mouse/keyboard
if(lastmillis) updateworld(curtime, lastmillis)// clientgame.cpp: prediction/physics
serverslice(0)                                 // server.cpp: network + game tick
audiomgr.updateaudio()
computeraytable(camera1->o.x, camera1->o.y, dynfov())
if(frames>3 && !minimized) { gl_drawframe(...); if(frames>4) SDL_GL_SwapWindow(screen); }
pollautodownloadresponse(); afterauth() once
```

Single-threaded. Extra threads exist only for DNS resolution
(`serverbrowser.cpp`), autodownload pings (`autodownload.cpp`), HTTP, logging,
and the dedicated server's map/config/demo workers (`server.cpp:4994-5001`).

### 8.3 Where maps load

`int load_world(char *mname)` — **`worldio.cpp:927`**. Call sites:
`clients2c.cpp:44,48` (map change while connected), `worldio.cpp:1188` (the
`map` command), and `clientgame.cpp` on map start.
Key steps: `setnames()` → `opengzfile(cgzname,"rb")` → read base header + rest
→ `lilswap` → entity array → `rldecodecubes` → texture-use bitmap →
`calclight()` (1091) → map config exec → `updatemapmodeldependencies()`.

`empty_world(factor, force)` (`world.cpp`) allocates `sqr *world`:
`ssize = 1<<sfactor`, `cubicsize = ssize*ssize`; `sfactor` ∈ [6, 11]
(`SMALLEST_FACTOR`/`LARGEST_FACTOR`, `world.h:131-133`).

### 8.4 Where "lightmaps" are built

There is **no lightmap texture**. AC 1.3.0.2 bakes light into the *per-vertex*
`sqr.r,g,b` bytes:

- `calclight()` — **`worldlight.cpp:179`**: fills every cube with `hdr.ambient`
  (overbright-aware: with multi-TMU the ambient stays per channel, otherwise it
  is flattened to grey = the "old lighting model"), then loops entities calling
  `calclightsource()` (`worldlight.cpp:118`) → `lightray()`
  (`worldlight.cpp:7`, DDA ray marcher) which writes `sqr.r/g/b`; finally
  `postlightarea(bb)` and `setvar("fullbright",0)`.
- Called from `worldio.cpp:1091` (after map load), `world.cpp:234,310,422,426,
  462,483,541,620,762,1026`, `editing.cpp:1199,1276`, `clients2c.cpp:922`
  (light entity edit) and the `recalc` command (`world.cpp:817`).
- Consumers: `rendercubes.cpp` compares neighbouring `r,g,b` against
  `lighterror` (175/218-221/376-378) to decide whether to emit a vertex;
  `varray.h` uploads them via `glColorPointer`. Overbright = TMU0 texenv
  `"T * P x 2"` (`rendergl.cpp:1112`).
- Dynamic lights (`dlight`, `worldlight.cpp:236-290`) paint into the same
  vertex colours via `dodynlights()`/`undodynlights()`
  (`rendergl.cpp:1025,1166`).

Port consequence: lighting is **CPU work + vertex colours**, not textures — a
client-array-capable shim needs no special lightmap path. Good news for A1.

### 8.5 Protocol / format versions

| Constant | Value | Where |
|---|---|---|
| `PROTOCOL_VERSION` | **1300** | `protocol.h:10` |
| `CUR_PROTOCOL_VERSION` | `modprotocol ? -1300 : 1300` | `protocol.h:24` |
| `DEMO_VERSION` | 2 | `protocol.h:11` |
| `DEMO_MAGIC` | `"ASSAULTCUBE_DEMO"` (16 B) | `protocol.h:12` |
| `EXT_VERSION` (server-info extension) | 104 | `protocol.h:93` |
| `MAPVERSION` (`.cgz`) | 10 | `world.h:66` |
| `XMAPVERSION` (editor undo) | 1001001 | `worldio.cpp:1291` |
| `AC_VERSION` | 1302 (`1.3.0.2`) | `cube.h:71` |
| `ENET_VERSION_*` | from bundled enet | `main.cpp:1354` |

### 8.6 Dedicated-server entry

Three entries — all cheap:

1. **`-d` / `--dedicated` in the game binary** → `scl` sets `isdedicated` →
   `initserver(true)` sets up the host and then **never returns**:
   `for(;;) serverslice(5);` (`server.cpp:~5004`), after starting 3 worker
   threads (`readmapsthread`, `readserverconfigsthread`, `demoworkerthread`),
   installing `SIGINT`/`SIGTERM` (+`SIGHUP` on POSIX) handlers,
   `atexit(enet_deinitialize)` and `enet_time_set(0)` (`server.cpp:4968-5004`).
2. **Standalone binary** `assaultcube_server` = `SERVER_OBJS` (8 TUs:
   `crypto, log, protocol, serverms, server, stream, tools, wizard`, all with
   `-DSTANDALONE`) → `main()` at **`server.cpp:5007`** → `wizardmain` if
   `--wizard`, else `enet_initialize()` + `initserver(true)`.
3. **`ac_master`** = `MASTER_OBJS` (3 TUs) → `master.cpp`.

`STANDALONE` appears **78 times in 16 files**; it gates out all SDL/GL/OpenAL/
vorbis includes (`platform.h:35`), all renderer/audio/HUD code, the bot glue
(`server.cpp:1650,2384,3770,3810,4846`), client-only crypto
(`crypto.cpp:287,412,462,646,715,1318,1493`), most UI-facing `stream.cpp`
helpers and `tools.cpp`'s GL/mouse code. **This is why A6 (dedicated server
first) is the right call** — it is a genuinely separate, much smaller
configuration that already builds upstream.

---

## 9. Per-subsystem classification

Difficulty: **T**rivial (compiles as-is or 1-2 shims) / **M**edium (real but
bounded) / **H**ard (new subsystem or new backend).

| Subsystem | Files (LOC) | Diff. | Wave | Decisions touched |
|---|---|---:|---|---|
| Script/console/cfg engine | `command.cpp`, `console.cpp`, `docs.cpp` (3 423) | **T** | 1 | A4 (stdin/stdout, home dir) |
| Tools / containers / endian / strings | `tools.h/.cpp`, `protos.h`, `cube.h` (3 405) | **T** | 1 | A2, A4 (`sl_*`) |
| Virtual FS, zip, gzip | `stream.cpp`, `zip.cpp` (1 948) | **M** | 1 | A4 (no POSIX dirs on PSL1GHT; `statvfs`, `readdir_r_`, `tmpfile`) |
| World / map / light | `world.cpp`, `worldio.cpp`, `worldlight.cpp`, `worldocull.cpp` (3 349) | **M** | 1 | A2 (already swapped), memory budget |
| Map geometry (client arrays) | `worldrender.cpp`, `rendercubes.cpp`, `tristrip.h`, `varray.h` (1 464) | **M** | 2 | **A1** — client-array emulation |
| Core GL / frame / textures | `rendergl.cpp`, `texture.cpp`, `scale.h` (2 622) | **H** | 2 | **A1** — matrix stacks, texenv combine, TMU state machine, reflection |
| HUD / text / menus | `renderhud.cpp`, `rendertext.cpp`, `menus.cpp`, `scoreboard.cpp` (3 402) | **M** | 2-3 | A1 (2D ortho, blend, font textures) |
| Particles | `renderparticles.cpp` (695) | **M** | 3 | A1 (blend modes, `glTexCoord2i`, decals) |
| Models | `rendermodel.cpp`, `vertmodel.h`, `md2.h`, `md3.h`, `modelcache.h` (3 004) | **H** | 3 | A1 (display lists, `glDrawRangeElements`, vertex colours, alpha test), A2 (loaders already swapped) |
| Stencil shadows | `shadow.cpp` (440) | **H** | 3 | A1 (`GL_EXT_stencil_two_side`/`ATI_separate_stencil`, else single-sided fallback) |
| Water | `water.cpp` (354) | **M** | 3 | A1 (`glCopyTexSubImage2D`, 2 TMU) |
| Audio | `audiomanager.cpp`, `openal.cpp`, `oggstream.cpp`, `soundlocation.cpp`, `soundscheduler.cpp`, `sound.h` (2 718) | **M** | 1/3 | **A3** (AL shim over cellAudio; `ov_read`; WAV via SDL) |
| Net/ENet core + protocol | `protocol.*`, `client.cpp`, `clients2c.cpp`, `server.cpp`, `server.h`, `packetqueue.cpp` (9 921) | **M** | 1 | A4 (lv2 BSD sockets), A6, A2 (already safe) |
| Masterserver / browser / LAN | `serverms.cpp`, `serverbrowser.cpp`, `master.cpp` (2 559) | **M** | 3 | A4 (raw sockets + resolver threads) |
| HTTP / autodownload | `http.cpp`, `autodownload.cpp` (985) | **T** | 3 | A4 (sockets, threads) |
| Crypto (Ed25519/SHA-512) | `crypto.cpp`, `crypto_tools.h`, `ge25519_base.data` (3 467) | **T** | 2 | A2 (already swapped), needs 64-bit ints (fine on PPU) |
| Logging | `log.cpp` (224) | **T** | 1 | A4 (disable syslog) |
| Game logic | `physics.cpp`, `weapon.cpp`, `clientgame.cpp`, `entities.cpp`, `geom.h`, `entity.h`, `weapon.h`, `model.h` (5 921); `hudgun.h` (122, GL) | **T** | 4 | — (pure math/ints); `hudgun.h` → A1 |
| Editor | `editing.cpp` + `worldio.cpp` xmap paths (3 123) | **M** | 4 | A2 (xmap non-portable), A1 (wireframe overlays) |
| Bot AI | `bot/` (8 781) | **M** | 4 | A4 (threads), A2 (**waypoint files unswapped**) |
| Platform / main / window | `main.cpp`, `platform.h` (1 684) | **M** | 1 | **A4** (GL context + clock), A5 |
| Standalone dedicated server | `SERVER_OBJS` (8 TUs) | **T-M** | 1 | **A6**, A4 |

Every "hard" row touches **A1**; every "medium" row touches **A4**; the endian
work (A2) is far smaller than planned (§4.9).

---

## 10. Surprising-claim verification

Claims under test: "essentially no STL, almost no exceptions, ~13 platform
guards, zero shaders/VBOs/display lists".

| Claim | Reality | Evidence |
|---|---|---|
| No STL containers | **True.** 0 `#include <vector/string/map/…>`; the engine ships its own `vector`, `hashtable`, `ringbuf` (`tools.h:319,545,674`) plus `packetbuf`/`stream`. Only `#include <iostream>` (`tools.h:22`) and 2 `std::cout` lines in the `DEBUG`/`DEBUGVAR` macros (`tools.h:23-24`). | A.7 |
| Exceptions | **Zero.** `try` as a keyword: 0 real hits (39 matches were the English word in comments/strings, e.g. "try again later"); `catch`: 0; `throw`: 6, all English text. Only MSVC SEH `__try`/`__except` under `WIN32` (`main.cpp:1216,1603`, `server.cpp:5026,5059`). | A.7 |
| RTTI | **Zero.** `dynamic_cast`: 0, `typeid`: 0. Two `static_cast` (`bot/bot_util.h:250,369`). One `virtual` hierarchy: `servercontroller` (`servercontroller.h:6`). | A.7 |
| Templates | **54 template declarations**, essentially all in headers (`tools.h` 14+, `protocol.cpp` 7, `modelcache.h` 4, `console.h` 1, `geom.h` 1, `server.h` 1, plus endian/stream helpers). All simple and C++03-compatible; no metaprogramming. | A.7 |
| C++03 | **True in practice**: no `auto`, range-for, lambdas or `nullptr` in engine code. Needs GNU extensions: statement expressions (`worldocull.cpp:91`), `#pragma GCC optimize` (`vertmodel.h:183,301,368`), `asm("int $3")` (`tools.h:16`) → build as `-std=gnu++03`. | A.7 |
| "~13 platform guards" | **64** platform-conditional lines in **16** files (54 gate rows; 277 conditionals total, 78 `STANDALONE` markers) — the note underestimates by ~5×, but they remain few and mostly cosmetic. | A.7, §3 |
| "Zero display lists" | **False.** `vertmodel.h` uses 5 display-list functions (`glCallList` ×2, `glNewList`, `glEndList`, `glGenLists`, `glDeleteLists`) behind the `mdldlist` cache, with an opt-out variable. | §2.2, §2.3 |
| "Zero shaders/VBOs" | **True** — nothing beyond GL1.1 + the 8 listed extensions. | §2.3 |
| "43 glBegin / 38 glEnd" | **44 / 39** in all files (43 / 38 in `*.cpp` only) — matches the note's `*.cpp`-only counting. Likewise "59 glVertex3f / 77 glVertex2f" → 63 / 77 all-files, 59 / 77 `*.cpp`-only. | §2.1 |
| "Big-endian assets need swapping in the loader" | **Already implemented in-tree**; only 3 gaps remain (§4.9). | §4 |
| "`rlencodecubes` memcpys raw `sqr` structs" | **Inaccurate** — it emits bytes; the `memcpy(..., sizeof(sqr))` is the in-memory RLE repeat during *decode*. | §4.3 |

Build-flag consequences (input for `build/Makefile.ps3`, T02/T06):
`-fno-exceptions -fno-rtti` are safe; libstdc++ is needed only for the two
`std::cout` macros (can be `#if 0`'d for PS3); GNU extensions must stay
enabled → `-std=gnu++03`.

---

## 11. Memory / budget notes (input for T04/T06 sizing)

| Item | Size | Source |
|---|---|---|
| `world` level 0, sfactor 9 (typical) | 512² × 16 B = 4 MiB | `world.h:100`, `world.cpp:658` |
| `world` worst case sfactor 11 | 2048² × 16 B = 64 MiB (+ ~33 % mips) | `LARGEST_FACTOR 11` |
| entities | 65 535 × 16 B = 1 MiB max | `MAXENTITIES` |
| `.cgz` header | 980 B (+ ≤1 MiB header extras) | probe; `MAXHEADEREXTRA (1<<20)` |
| textures | max 4096², `uniformtexres` downscale | `texture.cpp:375`, `createtexture` |
| GL vertex arrays | `vector<vertex> verts`, grows with visible geometry | `rendercubes.cpp:2` |
| sound | fixed source pool + streamed OGG | `soundscheduler.cpp` |

PS3: 256 MiB XDR + 256 MiB RSX local. Level 0 + mips + textures + audio + net
buffers must fit in XDR, so a 2048² map is not realistic; sfactor ≤ 9 is.
Capping `LARGEST_FACTOR` at 9 for the PS3 build is a **decision, not a
finding** → OPEN ITEM.

---

## 12. Port checklist derived from this map

1. **T02 toolchain** — PSL1GHT + SDL2 (SDL_PSL1GHT), **SDL2_image**, zlib,
   libvorbis/libogg. No OpenAL (A3); libpng/libjpeg are **not** used directly.
2. **T03 endian** — only the 3 real gaps (§4.9): `server.cpp:4808` IP bytes,
   `bot/bot_waypoint.cpp` raw I/O, xmap portability; plus static asserts for
   `sizeof(header/sqr/persistent_entity/demoheader)`.
3. **T04 ps3gl** — matrix stacks; `glBegin/glEnd` batching; client arrays
   (`VertexPointer/TexCoord/Color/Normal`); **display lists**; **texenv combine
   for 2 TMUs**; `glCopyTexSubImage2D`; stencil (two-sided if possible); alpha
   test; polygon offset/line; linear fog; and advertise `GL_ARB_fragment_program`
   in `GL_EXTENSIONS` so water stays enabled.
4. **T05 audio** — AL shim: 32 entry points, 4 buffer formats, buffer queues,
   suspend/process as no-ops; `ov_read(isbigendian(),2,1,…)` and SDL's WAV
   loader must survive.
5. **T06 platform** — rewrite `platform.h` for PS3 (single choke point);
   `setupscreen`/`resetgl` (2 functions) for the GL context; `SDL_GetTicks`
   clock; `AC_FORCE_SDL_THREADS` or pthread + `sem_timedwait`; neutralise
   syslog / `statvfs` / `execinfo` / `tmpfile`.
6. Wave-1 order this map supports: dedicated server (S6) → endian verify
   (S3) → ps3gl (S4) → audio shim (S5). Nothing here contradicts A1-A6.
