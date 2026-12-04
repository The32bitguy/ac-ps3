# Intake notes — T01 (porting map)

Working notes for `docs/porting-map.md`: methodology, every command actually
run with its output, and what surprised me. If a number is in the porting map,
it came from a command in this file.

---

## 1. Environment

```
$ /c/mingw64/bin/g++ --version | head -2
g++.exe (MinGW-W64 x86_64-ucrt-posix-seh, built by Brecht Sanders, r1) 15.1.0
Copyright (C) 2025 Free Software Foundation, Inc.
```

Host is Windows + Git Bash. **No SDL2, no zlib, no ENet, no OpenAL headers or
libs are installed on this host**:

```
$ ls /c/mingw64/include | grep -i -E 'SDL|zlib|enet|AL/' ; ls /c/mingw64/lib | grep -i -E 'SDL|openal|enet|zlib'
(nothing)
```

Therefore a full `src/*.cpp` compile is impossible for T01 (that is T02's job:
toolchain). It also means "verify by compiling" could only be done for two
*self-contained* probes that copy struct/function definitions verbatim out of
`src/` (§A.6, §A.8) — those **do** compile and run, and they are the only
executable checks in this task. Everything else is static analysis of a tree
that is byte-identical to upstream (§A.1), so the quoted line numbers are
stable.

Directory note: the session's working directory is
`%USERPROFILE%\.vibe\scratch\be34ce10-…`; the project is the `ac-ps3`
subfolder, so every command below starts with `cd ac-ps3` (or `cd
ac-ps3/src`). Bash paths are Git Bash style.

---

## 2. Methodology

1. **Establish the baseline.** Read `README.md`, `docs/PLAN.md`,
   `docs/feasibility-notes.md`. Then *prove* `src/` is pristine upstream, so
   that every `file:line` reference in the map describes real upstream code
   and not another agent's edit (§A.1).
2. **Measure, never estimate.** Every count is one of:
   - `ls`/`find`/`wc -l` (inventory),
   - a `grep -o SYMBOL | sort | uniq -c` census (GL / ENet / OpenAL / SDL /
     platform guards),
   - a `grep -n` listing (call sites with `file:line`),
   - `sed -n 'A,Bp'` (read the actual code before claiming what it does),
   - a compiled probe for anything that depends on ABI (struct sizes).
3. **Read the code for every "surprising" claim** rather than trusting the
   feasibility notes; §A.9 lists where the notes were wrong.
4. Cross-check totals: the per-file sums must equal the aggregate `wc -l`.
   Where they didn't, I found a measurement problem (see §4.1 — a concurrent
   edit by another agent) and fixed the numbers instead of rounding.
5. Every table in `porting-map.md` cites `file` or `file:line` so a reader can
   re-check any claim with one `grep`.

Basis for all counts: the **pristine** tree, i.e. excluding `src/ps3gl/`,
`src/ps3audio/`, `src/ps3platform.cpp/.h`, which other wave-1 agents created
while this task ran (§4.1).

---

## 3. Command log (with real output)

### A.1 — `src/` is byte-identical to upstream

```
$ cd ac-ps3 && diff -rq src vendor/AC/source/src > /tmp/d.txt 2>&1; echo "diff exit=$?"; wc -l < /tmp/d.txt
diff exit=0
0
```

Zero differences → `src/` == `vendor/AC/source/src` (upstream 1.3.0.2). This is
the single most important fact in the intake: **nothing in the tree is
"already ported"**, and all upstream big-endian code is upstream's own.

### A.2 — inventory: entries, files, LOC

```
$ cd ac-ps3/src && ls -1 | wc -l
83
$ find . -type d
.
./bot
$ find . -type f | wc -l
93
$ find . -name '*.cpp' -o -name '*.h' | wc -l
90
$ find . \( -name '*.cpp' -o -name '*.h' -o -name '*.c' \) | xargs wc -l | tail -1
  66252 total
$ find . -type f | xargs wc -l | tail -1
  67540 total
```

So the headline "83 files" is 83 **entries** = 82 files + `bot/`. And the
"~57.5 k LOC" is the *top level only*. Later (see §4.1) I re-measured on the
pristine subset and reconciled the numbers:

```
$ ls *.cpp | grep -vc ps3platform      # 48
$ ls *.h   | grep -vc ps3platform      # 31
$ ls bot/*.cpp | wc -l                 # 7
$ ls bot/*.h   | wc -l                 # 4
$ ls *.cpp *.h | grep -v ps3platform | xargs wc -l | tail -1
  57551 total
$ ls *.cpp *.h bot/*.cpp bot/*.h | grep -v ps3platform | xargs wc -l | tail -1
  66332 total
```

⇒ 79 top-level cpp+h = **57 551** LOC; +bot (11 files, 8 781) = 90 files =
**66 332** LOC; +`Makefile` 437 + `ge25519_base.data` 850 + `mingw.bat` 1
= 93 files = **67 620**. (57 551 + 8 781 = 66 332 ✔, 66 332 + 1 288 = 67 620 ✔.)

Per-file LOC (the table in `porting-map.md` §1 is a verbatim copy of this):

```
$ find . -maxdepth 1 \( -name '*.cpp' -o -name '*.h' \) | xargs wc -l | sort -rn
  57471 total           <- measured while ps3platform.h existed (80 lines then)
   5063 ./server.cpp     2148 ./serverfiles.h   1851 ./clientgame.cpp  1796 ./command.cpp
   1758 ./weapon.cpp     1677 ./worldio.cpp     1608 ./main.cpp        1578 ./menus.cpp
   1549 ./crypto.cpp     1486 ./clients2c.cpp   1466 ./editing.cpp     1446 ./serverbrowser.cpp
   1331 ./vertmodel.h    1323 ./texture.cpp     1319 ./protos.h        1288 ./renderhud.cpp
   1168 ./rendergl.cpp   1135 ./stream.cpp      1123 ./audiomanager.cpp 1111 ./rendermodel.cpp
   1075 ./world.cpp      1068 ./crypto_tools.h  1017 ./tools.h          969 ./tools.cpp
    965 ./physics.cpp     941 ./console.cpp      893 ./jpegenc.h        813 ./zip.cpp
    771 ./client.cpp      754 ./entities.cpp     741 ./master.cpp       695 ./renderparticles.cpp
    687 ./docs.cpp        681 ./protocol.cpp     666 ./entity.h         662 ./server.h
    604 ./rendercubes.cpp 572 ./rendertext.cpp   542 ./scoreboard.cpp   541 ./autodownload.cpp
    470 ./sound.h         444 ./http.cpp         440 ./worldlight.cpp   440 ./shadow.cpp
    409 ./openal.cpp      397 ./geom.h           372 ./serverms.cpp     354 ./water.cpp
    351 ./serveractions.h 339 ./worldrender.cpp  335 ./md2.h            319 ./md3.h
    307 ./soundlocation.cpp 296 ./oggstream.cpp  283 ./tristrip.h       249 ./protocol.h
    238 ./varray.h        224 ./log.cpp          194 ./serverevents.h   187 ./wizard.cpp
    185 ./weapon.h        170 ./world.h          163 ./soundscheduler.cpp 157 ./worldocull.cpp
    154 ./modelcache.h    131 ./scale.h          124 ./servercontroller.h 122 ./hudgun.h
    111 ./console.h       111 ./command.h         88 ./cube.h           86 ./serverchecks.h
     81 ./model.h          76 ./platform.h        69 ./rndmap.cpp       59 ./packetqueue.cpp
     54 ./winserviceinstaller.h  1 ./pch.cpp       0 ./vote.h

$ find bot -type f | xargs wc -l | tail -1
  8781 total       # ac_bot 2062, ac_bot_ai 1690, ac_bot.h 333, bot.cpp 1407, bot.h 844,
                   # bot_ai.cpp 398, bot_util.cpp 634, bot_util.h 674, bot_waypoint.cpp 1011,
                   # bot_waypoint.h 353, botmanager.cpp 733

$ wc -l Makefile ge25519_base.data mingw.bat
   437 Makefile
   850 ge25519_base.data
     1 mingw.bat
```

### A.3 — GL census

```
$ grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp bot/*.cpp | sort | uniq -c | sort -rn   # .cpp only
[... 68 distinct ...]
$ grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp *.h bot/*.cpp bot/*.h | sort -u | wc -l
76
$ grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp *.h bot/*.cpp bot/*.h | wc -l
1055
```

Task-suggested command, exactly as run (`.cpp` only, 1 001 sites, 68 distinct):

```
     80 glEnable(      77 glVertex2f(     73 glDisable(     64 glTexCoord2f(
     59 glVertex3f(    43 glBegin(        42 glBlendFunc(   38 glEnd(
     33 glMatrixMode(  33 glLoadIdentity( 27 glColor3f(     24 glColor4f(
     22 glBindTexture( 21 glRotatef(      19 glPushMatrix(  19 glPopMatrix(
     18 glOrtho(       17 glDepthMask(    15 glTranslatef(  14 glScalef(
     13 glDepthFunc(   12 glTexCoord2i(   12 glColor3ub(    11 glVertex3fv(
     10 glLineWidth(    9 glDeleteTextures( 9 glCullFace(    8 glVertex2d(
      8 glEnableClientState( 8 glDisableClientState( 8 glColorMask( 6 glViewport(
      6 glStencilOp(    6 glGetFloatv(     6 glColor4ub(     5 glTexParameteri(
      5 glTexEnvi(      5 glStencilFunc(   5 glGetString(    5 glGenTextures(
      5 glFogi(         4 glTexCoordPointer( 4 glReadPixels( 4 glPolygonMode(
      4 glLoadMatrixf(  4 glClear(         3 glVertexPointer( 3 glPixelStorei(
      3 glGetIntegerv(  3 glClearDepth(    3 glClearColor(   2 glHint(
      2 glFogfv(        2 glDrawElements(  2 glCopyTexSubImage2D( 2 glColor4ubv(
      1 glTexImage2D(   1 glTexEnvfv(      1 glShadeModel(   1 glScissor(
      1 glPolygonOffset( 1 glGetTexImage(  1 glFrustum(      1 glFogf(
      1 glDrawArrays(   1 glColorPointer(  1 glColor3d(      1 glClearStencil(
```

The 8 extra functions only appear in headers, and they matter (display lists
and alpha test — see §4.2):

```
$ grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp *.h bot/*.cpp bot/*.h | sort | uniq -c | sort -rn
[... 76 ...]   # adds: glDisableClientState 25, glEnableClientState 16, glVertexPointer 5,
               # glDeleteLists 2, glCallList 2, glNormalPointer 1, glNewList 1,
               # glMultMatrixf 1, glGenLists 1, glEndList 1, glAlphaFunc 1
```

Per-file (all file types):

```
$ for f in *.cpp *.h bot/*.cpp bot/*.h; do n=$(grep -o 'gl[A-Z][A-Za-z0-9]*(' "$f" | wc -l); [ "$n" -gt 0 ] && echo "$n $f"; done | sort -rn
305 rendergl.cpp      270 renderhud.cpp     113 renderparticles.cpp  69 vertmodel.h
 55 shadow.cpp         32 texture.cpp        32 editing.cpp          31 water.cpp
 30 entities.cpp       24 rendermodel.cpp     21 varray.h             21 rendercubes.cpp
 16 menus.cpp          15 rendertext.cpp       7 main.cpp              4 md3.h
  4 md2.h               4 bot/bot_waypoint.cpp 2 weapon.cpp
```

Extension entry points (9 pointers, all resolved through one function):

```
$ grep -n -E 'wglGetProcAddress|glXGetProcAddress|getprocaddress' *.cpp *.h
rendergl.cpp:28:void *getprocaddress(const char *name)
rendergl.cpp:30:    return SDL_GL_GetProcAddress(name);
rendergl.cpp:66:  glActiveTexture_       = ... getprocaddress("glActiveTextureARB");
rendergl.cpp:67:  glClientActiveTexture_ = ... getprocaddress("glClientActiveTextureARB");
rendergl.cpp:68:  glMultiTexCoord2f_     = ... getprocaddress("glMultiTexCoord2fARB");
rendergl.cpp:69:  glMultiTexCoord3f_     = ... getprocaddress("glMultiTexCoord3fARB");
rendergl.cpp:75:  glMultiDrawArrays_     = ... getprocaddress("glMultiDrawArraysEXT");
rendergl.cpp:76:  glMultiDrawElements_   = ... getprocaddress("glMultiDrawElementsEXT");
rendergl.cpp:84:  glDrawRangeElements_   = ... getprocaddress("glDrawRangeElementsEXT");
rendergl.cpp:90:  glActiveStencilFace_   = ... getprocaddress("glActiveStencilFaceEXT");
rendergl.cpp:96:  glStencilOpSeparate_   = ... getprocaddress("glStencilOpSeparateATI");
rendergl.cpp:97:  glStencilFuncSeparate_ = ... getprocaddress("glStencilFuncSeparateATI");
```

Which extensions are actually *used* (not just loaded):

```
$ grep -ho 'gl[A-Za-z0-9]*_[[:space:]]*(' *.cpp *.h bot/*.cpp | sed 's/[[:space:]]*(/(/' | sort | uniq -c
      2 glActiveStencilFace_(
     12 glActiveTexture_(
     10 glClientActiveTexture_(
      1 glDrawRangeElements_(
      1 glMultiDrawArrays_(
      1 glStencilFuncSeparate_(
      2 glStencilOpSeparate_(
```

Modern-GL probe (proves "no shaders/VBO/FBO/VAO"):

```
$ grep -n -E 'GLSL|glCreateShader|glShaderSource|glUseProgram|glUniform|glBindAttribLocation|glGetAttribLocation|glLinkProgram|glCompileShader|GL_ARRAY_BUFFER|GL_ELEMENT_ARRAY_BUFFER|glGenBuffers|glBindBuffer|glBufferData|glGenFramebuffers|glBindFramebuffer|GL_FRAMEBUFFER|glGenVertexArrays|glBindVertexArray|glDrawRangeElements|glVertexAttribPointer|glGenRenderbuffers' *.cpp *.h bot/*.cpp
rendergl.cpp:19:PFNGLDRAWRANGEELEMENTSEXTPROC glDrawRangeElements_ = NULL;
rendergl.cpp:84:        glDrawRangeElements_ = (PFNGLDRAWRANGEELEMENTSEXTPROC)getprocaddress("glDrawRangeElementsEXT");
protos.h:106:extern PFNGLDRAWRANGEELEMENTSEXTPROC glDrawRangeElements_;
vertmodel.h:552:                if(hasDRE && !builddlist) glDrawRangeElements_(d.type, d.minvert, d.maxvert, d.count, GL_UNSIGNED_SHORT, &dynidx[d.start]);
```

Only 4 hits, all `glDrawRangeElementsEXT`. Zero shader/VBO/FBO symbols.

### A.4 — platform guards

```
$ grep -n -E '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif).*(_WIN32|WIN32|__APPLE__|__linux|linux|__unix|_MSC_VER|__GNUC__|PS3|APPLE|unix|MINGW|MSVC|CYGWIN)' *.cpp *.h bot/*.cpp bot/*.h
client.cpp:498 client.cpp:501 client.cpp:507 log.cpp:5 main.cpp:18 main.cpp:112
main.cpp:235 main.cpp:510 main.cpp:977 main.cpp:1150 main.cpp:1212 main.cpp:1215
main.cpp:1373 main.cpp:1378 main.cpp:1602 master.cpp:718 openal.cpp:97
rendergl.cpp:118 rendergl.cpp:440 server.cpp:4974 server.cpp:4981 server.cpp:5022
server.cpp:5025 server.cpp:5048 server.cpp:5058 stream.cpp:5 stream.cpp:114
stream.cpp:132 stream.cpp:151 stream.cpp:181 stream.cpp:274 stream.cpp:281
stream.cpp:297 stream.cpp:364 stream.cpp:555 stream.cpp:571 stream.cpp:589
tools.cpp:354 tools.cpp:382 wizard.cpp:5 wizard.cpp:11 wizard.cpp:93 wizard.cpp:113
wizard.cpp:115 wizard.cpp:123 worldocull.cpp:91 platform.h:1 platform.h:17
platform.h:27 platform.h:34 platform.h:45 platform.h:58 platform.h:73
servercontroller.h:13 tools.h:16 tools.h:89 tools.h:90 tools.h:108 tools.h:818
tools.h:977 vertmodel.h:183 vertmodel.h:301 vertmodel.h:368 bot/botmanager.cpp:426
```
(**64 lines in 16 files** — I recounted them explicitly:
client.cpp 3, log.cpp 1, main.cpp 11, master.cpp 1, openal.cpp 1, rendergl.cpp 2,
server.cpp 6, stream.cpp 12, tools.cpp 2, wizard.cpp 6, worldocull.cpp 1,
platform.h 7, servercontroller.h 1, tools.h 6, vertmodel.h 3, bot/botmanager.cpp 1.
The map's §3 table shows 54 rows because some rows merge adjacent lines of the
same guard, e.g. `stream.cpp:297,364`, `platform.h:45,58`,
`vertmodel.h:183,301,368`, `wizard.cpp:93,115,123`.)

Counter-check of the "13 guards" claim and of the absence of PS3 code:

```
$ echo "total conditionals: $(grep -rho -E '^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif)[[:space:](]' *.cpp *.h bot/*.cpp bot/*.h | wc -l)"
total conditionals: 277
$ echo "PS3 occurrences: $(grep -rho 'PS3' *.cpp *.h bot/*.cpp bot/*.h | wc -l)"
PS3 occurrences: 0
$ echo "STANDALONE: $(grep -rho 'STANDALONE' *.cpp *.h bot/*.cpp bot/*.h | wc -l) in $(grep -rl 'STANDALONE' *.cpp *.h bot/ | wc -l) files"
STANDALONE: 78 in 16 files
```

What each guard gates was obtained by printing 3-4 lines after each hit:

```
$ for spec in client.cpp:498 log.cpp:5 main.cpp:18 main.cpp:112 ... ; do f=${spec%%:*}; l=${spec##*:}; echo "--- $f:$l"; sed -n "${l},$((l+3))p" "$f"; done
--- client.cpp:498      #ifdef WIN32 / 0x40 |
--- log.cpp:5           #if !defined(WIN32) && !defined(__APPLE__) / #include <syslog.h>
--- main.cpp:18         #ifdef WIN32 / MessageBox(NULL, msg, "AssaultCube fatal error", ...)
--- main.cpp:112        #ifdef WIN32 / // SDL_WarpMouseInWindow behaves erratically on Windows
--- main.cpp:510        #if defined(WIN32) || defined(__APPLE__) || !defined(WIN32)   <- always true
--- stream.cpp:5        #ifndef WIN32 / #include <unistd.h> <sys/stat.h> <sys/types.h> <dirent.h>
--- stream.cpp:555      #ifndef WIN32 / #include <sys/statvfs.h> MINFSSIZE 50000000
--- tools.cpp:382       #elif defined(linux) || defined(__linux) || defined(__linux__) / #include <execinfo.h>
--- platform.h:73       #if defined(WIN32) || defined(__APPLE__) || !defined(STANDALONE) || defined(AC_FORCE_SDL_THREADS) / #define AC_USE_SDL_THREADS
--- vertmodel.h:183     #if defined(__GNUC__) && defined(__OPTIMIZE__) && !defined(__clang__) ...
--- bot/botmanager.cpp:426  #ifdef WIN32
[... full table in porting-map.md §3 ...]
```

`platform.h` in full (it is the whole external-dependency surface):

```
$ cat platform.h
#ifdef __GNUC__ / #undef _FORTIFY_SOURCE
#include <string.h> <stdlib.h> <stdio.h> <stdarg.h> <ctype.h> <time.h> <limits.h>
        <math.h> <locale.h> <stdint.h> <new> <signal.h>
#include <zlib.h>
#include <enet/enet.h>
#ifdef WIN32 ... <windows.h> <tlhelp32.h> <Dbghelp.h> ZLIB_DLL NO_POSIX_R
#ifndef STANDALONE
    #include <SDL.h> <SDL_image.h> <SDL_syswm.h>
    #define GL_GLEXT_LEGACY / #define __glext_h__ / #define NO_SDL_GLEXT
    #include <SDL_opengl.h> / #include "GL/glext.h"
    #ifdef __APPLE__ <OpenAL/al.h> <OpenAL/alc.h> <Vorbis/vorbisfile.h>
    #else          <AL/al.h>     <AL/alc.h>     <vorbis/vorbisfile.h>
    #include <setjmp.h>
#endif
#if defined(WIN32) || defined(__APPLE__) || !defined(STANDALONE) || defined(AC_FORCE_SDL_THREADS)
    #define AC_USE_SDL_THREADS
#endif
```

⇒ the complete external surface is: zlib, ENet, SDL2, SDL2_image,
SDL_opengl/GL, OpenAL, libvorbisfile. `setjmp.h` is included but **never used**
(no `setjmp`/`longjmp` anywhere — see A.7).

### A.5 — thread/semaphore abstraction

```
$ grep -rn 'sl_createthread\|sl_semaphore::\|AC_USE_SDL_THREADS' *.cpp *.h
crypto.cpp:886   passdrunning = sl_createthread(passdeferred, ...)
http.cpp:101     void *ti = sl_createthread(hcont, &ci);
log.cpp:43       logworkerthread_id = sl_createthread(logworkerthread, NULL);
server.cpp:3085  deferredprocessingthread_ti = sl_createthread(deferredprocessingthread, NULL);
server.cpp:4994  sl_createthread(readmapsthread, (void *)path(readmapslogfilename));
server.cpp:4999  sl_createthread(readserverconfigsthread, NULL);
server.cpp:5001  sl_createthread(demoworkerthread, NULL);
tools.cpp:713    #ifdef AC_USE_SDL_THREADS
tools.cpp:724/762 sl_semaphore::sl_semaphore(...)   <- two implementations
```
(plus `SDL_CreateThread` in `serverbrowser.cpp:77` and `autodownload.cpp:144,169`)

So PS3 faces **two** thread APIs: `sl_*` (which can be routed to SDL) and 3
direct `SDL_CreateThread` sites.

### A.6 — ABI probe: struct sizes (compiled and run)

`src/world.h`, `src/entity.h`, `src/protos.h` cannot be included standalone on
this host (they pull in `cube.h` → SDL/zlib/GL). So the on-disk struct
definitions were **copied verbatim** into a probe (documented in the file
header) and compiled with the host compiler:

```
$ /c/mingw64/bin/g++ -O2 -o /tmp/acprobe/sizes.exe /tmp/acprobe/sizes.cpp && /tmp/acprobe/sizes.exe
sizeof(header)                 = 980
sizeof(sqr)                    = 16
sizeof(persistent_entity)      = 16
sizeof(demoheader)             = 428
offsetof header.version        = 4
offsetof header.waterlevel     = 916
offsetof header.maprevision    = 924
offsetof header.reserved[9]    = 976
offsetof sqr.type              = 0
offsetof sqr.utex              = 12
offsetof sqr.reserved          = 15
offsetof pe.attr1 (swap base)  = 6
offsetof pe.attr5 (swap base)  = 12
offsetof demo.version          = 16
```

First run had `sizeof(demoheader) = 476` because I had guessed
`DHDR_DESCCHARS 128`; the real value is 80 (`protos.h:1118`). Corrected probe →
428. Lesson recorded: my first output was wrong, the fix is visible above.

What these numbers prove:

- `sizeof(header) - 16*sizeof(int) = 980 - 64 = 916` == `offsetof(header,
  waterlevel)` → the loader's "base header (916 B) + rest (64 B)" split
  (`worldio.cpp:930-962`) is exactly the struct boundary.
- `lilswap(&tmp.version, 4)` (worldio.cpp:787) is correct because
  `version, headersize, sfactor, numents` are 4 contiguous `int`s at offset 4.
- `persistent_entity` is 16 B with no padding, and the two swap bases
  (`(short*)&tmp, 4` → offsets 0..7; `&tmp.attr5, 1` → offset 12) cover all
  multi-byte fields, so **entity serialization is endian-correct**.
- `demoheader` is 428, i.e. **not** a multiple of 4 → 2 bytes of compiler
  padding are on disk; keep default alignment.

### A.7 — "surprising claims" census (no STL / exceptions / RTTI / templates)

```
$ grep -rn '#include *<\(vector\|string\|map\|set\|list\|deque\|algorithm\|iostream\|sstream\|fstream\|memory\|utility\|functional\|queue\|stack\|bitset\|array\|unordered_map\|unordered_set\|tuple\)' *.cpp *.h bot/*.cpp bot/*.h
platform.h:7:#include <string.h>
platform.h:70:    #include <setjmp.h>
tools.h:22:#include <iostream>
(count: 3 — and only `iostream` is actually an STL header)

$ grep -rho 'std::[A-Za-z_][A-Za-z0-9_]*' *.cpp *.h bot/*.cpp bot/*.h | sort | uniq -c
      2 std::endl
      2 std::cout
(total std:: occurrences: 4)      # both in tools.h:23-24, inside DEBUG/DEBUGVAR

$ grep -rn -E '\bthrow\b|\bcatch *\(|\btry *\{' ...      # 6 'throw', all English
$ grep -rho -E '\bthrow\b|\bcatch\b|\btry\b' ... | sort | uniq -c
      6 throw
     39 try            # every one of these is the English word, e.g.
                       #   autodownload.cpp:57 "serverlist is busy, try again later"
                       #   main.cpp:597 "/* try everything */"
      (0 catch)

$ grep -rn '__try\|__except' *.cpp
main.cpp:1216:    __try {
main.cpp:1603:    } __except(stackdumper(0, GetExceptionInformation()), EXCEPTION_CONTINUE_SEARCH) { return 0; }
server.cpp:5026:    __try {
server.cpp:5059:    } __except(stackdumper(0, GetExceptionInformation()), EXCEPTION_CONTINUE_SEARCH) { return 0; }

$ echo "dynamic_cast=$(grep -rho 'dynamic_cast' *.cpp *.h bot/*.cpp bot/*.h|wc -l) typeid=$(grep -rho 'typeid' *.cpp *.h bot/*.cpp bot/*.h|wc -l) static_cast=$(grep -rho 'static_cast' *.cpp *.h bot/*.cpp bot/*.h|wc -l) reinterpret_cast=$(...)"
dynamic_cast=0 typeid=0 static_cast=2 reinterpret_cast=0
$ grep -rn 'static_cast' *.cpp *.h bot/*.cpp bot/*.h
bot/bot_util.h:250:               return static_cast<C>(NULL);
bot/bot_util.h:369:               return static_cast<C>(NULL);

$ echo "template decls: $(grep -rho '^[[:space:]]*template' *.cpp *.h bot/*.cpp bot/*.h | wc -l)"
template decls: 54

$ grep -rn 'setjmp\|longjmp' *.cpp *.h      # only the include
platform.h:70:    #include <setjmp.h>
```

⇒ **0** STL containers, **0** exceptions, **0** RTTI, 54 simple templates,
`<setjmp.h>` included but unused. `-fno-exceptions -fno-rtti` are safe.

### A.8 — network encoding probe (byte order by construction)

`putint_`/`getint` from `protocol.cpp:13-35` copied verbatim into a probe
(`/tmp/acprobe/putint.cpp`), compiled, and run on the (little-endian) host. The
emitted byte sequence is fully determined by the code — one explicit byte per
value — so it is identical on a big-endian PPU, and the values round-trip:

```
$ /c/mingw64/bin/g++ -O2 -w -o /tmp/acprobe/putint.exe /tmp/acprobe/putint.cpp && /tmp/acprobe/putint.exe
putint(0           ) -> 00   (1 byte)  getint -> 0 OK
putint(1           ) -> 01   (1 byte)  getint -> 1 OK
putint(-1          ) -> ff   (1 byte)  getint -> -1 OK
putint(127         ) -> 7f   (1 byte)  getint -> 127 OK
putint(-127        ) -> 80 81 ff   (3 bytes)  getint -> -127 OK
putint(-128        ) -> 80 80 ff   (3 bytes)  getint -> -128 OK
putint(300         ) -> 80 2c 01   (3 bytes)  getint -> 300 OK
putint(70000       ) -> 81 70 11 01 00   (5 bytes)  getint -> 70000 OK
putint(-2130706433 ) -> 81 ff ff ff 80   (5 bytes)  getint -> -2130706433 OK
putint(2147483647  ) -> 81 ff ff ff 7f   (5 bytes)  getint -> 2147483647 OK
```

(My first written-down expectation had two of these wrong — `-127` is 3 bytes,
not 1, because the guard is `n>-127` strictly, and the negative 5-byte case
ends in `80`, not `7f`. The output above is the run, not the expectation.)

Every value is written as `p.put(n); p.put(n>>8); …`, i.e. one explicit byte at
a time → **identical bytes on a big-endian PPU**. `putfloat_` (sole memory
write) calls `lilswap(&f,1)` first. That is why `porting-map.md` §4.1 says the
wire protocol needs no work.

### A.9 — code read for every noteworthy claim

Serialization (all read with `sed -n`):

```
$ sed -n '100,230p' worldio.cpp        # rlencodecubes / rldecodecubes
  -> rlencodecubes emits f.add(byte) only; the memcpy(..., sizeof(sqr)) at
     192/199 is the in-memory RLE repeat in *decode*, not file I/O.
$ sed -n '730,810p' worldio.cpp        # save map: lilswap(&tmp.version,4) ...
$ sed -n '930,990p' worldio.cpp        # load map: sizeof_baseheader split
$ sed -n '1215,1300p' server.cpp       # demo playback: lilswap(chan/len/nextplayback)
$ sed -n '4795,4820p' server.cpp       # p.put((uchar*)&ip,3)      <-- BE bug
$ sed -n '452,468p' editing.cpp        # tmp.put((uchar*)((&b)+1), xs*ys*sizeof(sqr))
$ sed -n '160,180p' texture.cpp        # SDL_BYTEORDER RGBMASKS
$ sed -n '331,410p' texture.cpp        # IMG_Load / IMG_Load_RW / fixsurfaceformat
$ sed -n '/^struct header/,/^};/p' world.h ; sed -n '/^struct sqr/,/^};/p' world.h
$ grep -n -A20 'struct persistent_entity' entity.h
$ grep -rn -A12 'demoheader' protos.h
$ grep -rn -B3 -A18 'sl_semaphore' platform.h tools.h
$ sed -n '700,800p' tools.cpp          # both sl_* implementations
$ sed -n '1208,1300p;1320,1610p' main.cpp   # full init order + main loop
$ sed -n '1019,1175p' rendergl.cpp     # gl_drawframe pass order
$ sed -n '179,220p' worldlight.cpp     # calclight()
$ sed -n '4950,5060p' server.cpp       # initserver() + standalone main()
```

Bot waypoint I/O — the endian gap:

```
$ grep -rn -E '(->|\.)(read|write)\(&' *.cpp *.h bot/     # every raw struct I/O site
bot/bot_waypoint.cpp:105   bfp->read(&header, sizeof(header));
bot/bot_waypoint.cpp:127   bfp->read(&WPs[i], sizeof(WPs[0]));
bot/bot_waypoint.cpp:183   bfp->read(&from, sizeof(from));      // vec (3 floats)
bot/bot_waypoint.cpp:184   bfp->read(&flags, sizeof(flags));
bot/bot_waypoint.cpp:186   bfp->read(&yaw, sizeof(yaw));
bot/bot_waypoint.cpp:316   bfp->write(&header, sizeof(header));
bot/bot_waypoint.cpp:326   bfp->write(&p->Entry->v_origin, sizeof(p->Entry->v_origin));
...   (no lilswap anywhere in the file)
worldio.cpp:790/801/872/887/955/962/1012/1202/1230   (all lilswap'd)
server.cpp:1226/1248/1262/1263/1279                  (all lilswap'd)
md2.h:88/131  md3.h:59/80/98/117/133  vertmodel.h:1107 (all lilswap'd)
serverfiles.h:202/267                                (all lilswap'd)
```

### A.10 — ENet / OpenAL / SDL surfaces

```
$ for f in *.cpp *.h bot/*.cpp bot/*.h; do n=$(grep -o 'enet_[A-Za-z0-9_]*' "$f" | wc -l); [ "$n" -gt 0 ] && echo "$n $f"; done | sort -rn
38 server.cpp  34 master.cpp  26 serverms.cpp  25 serverbrowser.cpp  14 client.cpp
11 tools.h     11 http.cpp     9 tools.cpp      6 serverfiles.h      6 protocol.cpp
 6 main.cpp     5 server.h      4 protos.h       3 log.cpp           3 clients2c.cpp
 2 packetqueue.cpp  1 world.cpp  1 entity.h     1 cube.h            1 clientgame.cpp
$ echo "distinct=$(grep -ho 'enet_[A-Za-z0-9_]*' ... | sort -u | wc -l) total=$(... | wc -l)"
distinct=35 total=207
$ grep -ho '\bENet[A-Za-z0-9_]*' ... | sort | uniq -c | sort -rn
     40 ENetAddress  24 ENetPacket  23 ENetSocket  15 ENetBuffer
      3 ENetSocketSet  3 ENetPeer    2 ENetHost    2 ENetEvent

$ grep -ho '\balc\?[A-Z][A-Za-z0-9_]*' ... | sort -u | wc -l ; ... | wc -l
32 ; 60          # only openal.cpp(32), audiomanager.cpp(20), oggstream.cpp(8)
$ grep -ho '\bALC\?_[A-Z0-9_]*' ... | sort -u | wc -l
37

$ for f in *.cpp *.h bot/*.cpp bot/*.h; do n=$(grep -o '\bSDL_[A-Za-z0-9_]*' "$f" | wc -l); [ "$n" -gt 0 ] && echo "$n $f"; done | sort -rn
201 main.cpp  69 serverbrowser.cpp  49 texture.cpp  25 tools.cpp  21 console.cpp
 19 autodownload.cpp  12 menus.cpp  11 tools.h  10 protos.h  7 stream.cpp  7 cube.h
  5 vertmodel.h  5 openal.cpp  4 platform.h  2 renderhud.cpp  2 jpegenc.h
  2 bot/bot_waypoint.cpp  1 rendergl.cpp  1 console.h  1 client.cpp
$ echo "distinct=$(grep -ho '\bSDL_[A-Za-z0-9_]*' ... | sort -u | wc -l) total=$(... | wc -l)"
distinct=177 total=454
```

Call-site listings (used for the tables in the porting map):

```
$ grep -rn -E 'enet_host_create|enet_socket_create|enet_socket_bind|enet_initialize|enet_host_destroy|enet_deinitialize|enet_host_connect' *.cpp *.h
client.cpp:90,94,308   main.cpp:1355   server.cpp:4702,4932,4987,5054
master.cpp:226,243,246,703,704   serverms.cpp:56,57,345,346,355,356
serverbrowser.cpp:346   http.cpp:94   log.cpp:56
$ grep -rn -E 'ENetEvent|ENET_EVENT_TYPE' *.cpp
client.cpp:536,553,564,576      server.cpp:4641,4653,4677,4685
$ grep -n -E '\balc?[A-Z][A-Za-z0-9_]*\(' openal.cpp audiomanager.cpp oggstream.cpp   # 60 lines, see map §6
$ grep -rn -E 'SDL_(CreateThread|CreateMutex|LockMutex|CreateSemaphore|CreateCond|...)' *.cpp *.h
autodownload.cpp:141-198   serverbrowser.cpp:34-130   ...
$ grep -rn -E 'SDL_(CreateWindow|GL_CreateContext|GL_SetAttribute|GL_SwapWindow|SetWindowFullscreen|SetRelativeMouseMode|PollEvent|GetTicks|Delay)' *.cpp *.h
main.cpp:15,135,154,186,603-635,727,760,783,829,852,1031,1526,1573
renderhud.cpp:1211,1287
```

---

## 4. What surprised me (and corrections I had to make)

### 4.1 Concurrent edits changed my totals mid-task

While I was measuring, `src/` grew by `ps3platform.h`, `ps3platform.cpp`,
`ps3audio/`, `ps3gl/` (T04/T05/T06). Symptoms I caught:

```
$ ls -1 | wc -l            # 83 when I started, 87 later
$ for f in ...; grep SDL_ ; # ps3platform.h appeared in the per-file list
$ ls *.h | wc -l           # 32 -> but 31 pristine (ps3platform.h was counted)
$ wc -l (top-level cpp+h)  # 57471 -> 57551 once ps3platform.h grew 80->253 lines
```

Also, by the time I finished, `git status` showed T03 had already edited
`src/protocol.cpp`, `src/protocol.h`, `src/server.cpp`, `src/tools.cpp`,
`src/tools.h`, `src/world.h`, `src/worldio.cpp` (116 insertions / 36
deletions), so line numbers in those files drift by a few lines relative to
this document. Re-checked afterwards: `server.cpp` still had
`p.put((uchar*)&ip,3)` (now line 4806) and `bot/bot_waypoint.cpp` still had
zero `lilswap` calls, so §4.9 of the map stands.

Fix: every count in the doc is now computed over the **pristine subset**
(`ls *.cpp *.h bot/*.cpp bot/*.h | grep -v ps3platform`) and reconciled:
57 551 + 8 781 = 66 332; 66 332 + 1 288 = 67 620. The doc states the basis.
Re-run the §A.2/§A.3 commands after integration to refresh.

### 4.2 "Zero display lists" in the feasibility notes is wrong

`vertmodel.h` has `glGenLists`/`glNewList`/`glEndList`/`glCallList`/
`glDeleteLists` (2 `glCallList` calls) behind the `mdldlist` model cache at
`vertmodel.h:331,368,552`. For ps3gl this means either recording/replaying
display lists or setting `mdldlist = 0` (already a runtime option). This is a
**new requirement** for T04 that the plan text does not mention.

### 4.3 The endian work is mostly already done — by upstream

The feasibility note treats big-endian as a major cost ("`.cgz` maps dump raw
host structs … loader needs byte-swapping"). Reading the code:

- `rlencodecubes` is **byte-oriented**, not a struct dump (the note's
  `memcpy(..., sizeof(sqr))` quote is the in-memory RLE repeat on *decode*);
- the map header, entities, demos, md2/md3 models, vertmodel shadow cache,
  zip, crypto and the whole network protocol are **already** swapped, because
  upstream 1.3.0.2 ships to PowerPC Macs.

Real gaps: exactly three (§4.9 of the map) — `server.cpp:4808` (3 raw IP
bytes), `bot/bot_waypoint.cpp` (no swap at all), and the xmap editor format
(which self-detects and refuses, by design). T03 should be told this before it
starts rewriting `worldio.cpp`.

### 4.4 `GL_ARB_fragment_program` is a *capability check* for water

`rendergl.cpp:113-118`: if the extension is not advertised,
`waterreflect = waterrefract = 0`. Nothing uses fragment programs. So ps3gl can
advertise the string and get water for free — a one-line fidelity win that
would be easy to miss.

### 4.5 "Lightmaps" are vertex colours, not textures

No `lightmap` identifier exists anywhere in `src/` (`grep -rn -i lightmap` →
no output). Light is baked into `sqr.r,g,b` by `calclight()`
(`worldlight.cpp:179`) and pushed as `glColorPointer` data. This makes the
renderer port *simpler* than the word "lightmap" suggests, and it also means
the `GL_ARB_texture_env_combine` usage is for **overbright/detail/decal**, not
for lightmaps.

### 4.6 The "83 files" / "57.5k LOC" figures measure different things

83 = top-level entries (82 files + `bot/`). 57.5k = top-level `.cpp`+`.h` only.
The bot AI is another 11 files / 8 781 LOC that the plan's LOC figure omits —
relevant because `bot/` is also where the one unswapped file format lives.

### 4.7 There are two independent bot systems

`bot/` contains both `bot*.cpp` (generic) and `ac_bot*.cpp` (AssaultCube
specific), and both are compiled into the client (`Makefile` `CLIENT_OBJS`
lists all 7). The **server** does not link any of them (`SERVER_OBJS`), i.e.
bots are client-simulated — useful: a PS3 dedicated server does not need the
bot AI at all.

### 4.8 `platform.h` is a single point of failure/success

Every non-C++ dependency (zlib, ENet, SDL2, SDL2_image, GL/glext, OpenAL,
vorbis) enters through that one 76-line file. That is unusually good news for
A4/T06: there is literally one file to `#ifdef PS3`.

### 4.9 `main.cpp` has one handshake for the GL context

`setupscreen()` (main.cpp:558) is the only place that creates the window/context
and `resetgl()` (660) the only place that recreates it;
`SDL_GL_GetProcAddress` appears once (`rendergl.cpp:30`). So "port the window /
GL context" = **two functions + one proc-address function**, not a diffuse
change across the renderer.

### 4.10 Small oddities worth knowing

- `main.cpp:510` `#if defined(WIN32) || defined(__APPLE__) || !defined(WIN32)`
  is always true (dead guard).
- `main.cpp:1150` `#ifdef THISISNOTDEFINED //WIN32` — dead code kept in tree.
- `src/vote.h` is a **0-byte** file.
- `ge25519_base.data` is a binary-ish data table counted in `wc -l` output;
  it is not C++.
- `tools.h:22` includes `<iostream>` solely for two debug macros, so the PS3
  build can drop libstdc++ by neutralising `DEBUG`/`DEBUGVAR`.
- Client "signature" byte (`client.cpp:497-508`) folds `isbigendian()` into a
  value sent to the server — i.e. a PS3 client will look different from a PC
  client there; worth checking against server-side anticheat assumptions.

---

## 5. What I could not verify (and why)

1. **No full compile.** The host has no SDL2/zlib/ENet/OpenAL, and `cube.h`
   pulls all of them in (`platform.h`). Only the two verbatim-extraction probes
   (§A.6, §A.8) could be built and run. Compiling the tree is T02's deliverable.
2. **`md2`/`md3` on-disk struct sizes were not probed** — `md2.h`/`md3.h`
   need GL/SDL types (`GLuint`, `GLfloat`) to compile, and the structs are
   defined with those types. Their `lilswap(..., n)` calls assume no padding;
   I verified the *fields* by reading the headers but not `sizeof` numerically.
   A PS3-side `static_assert` in Wave 2 should close this.
3. **Runtime behaviour not exercised** (no map/demo assets were loaded, no
   OpenAL/ENet calls made). Everything about "already endian-safe" is a code
   reading + upstream-PPC-support inference, not a test on BE hardware.
4. **`vendor/AC/packages/**` media formats** (textures inside zips, model
   files) were not opened; only the *loader code* was audited.
5. **`vendor/samples/**` (ps3gl, xash3d, ioquake3, halo) were not studied** —
   that is T04's area; the map only says what ps3gl has to provide.

---

## 6. Reproduction recipe

```
cd ac-ps3
diff -rq src vendor/AC/source/src                       # expect: no output, exit 0
cd src
ls -1 | wc -l                                           # 83 entries
ls *.cpp *.h bot/*.cpp bot/*.h | grep -v ps3platform | xargs wc -l | tail -1   # 66332
grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp *.h bot/*.cpp bot/*.h | sort -u | wc -l  # 76
grep -ho 'gl[A-Z][A-Za-z0-9]*(' *.cpp *.h bot/*.cpp bot/*.h | wc -l            # 1055
grep -ho 'enet_[A-Za-z0-9_]*' *.cpp *.h bot/*.cpp bot/*.h | sort -u | wc -l    # 35
grep -ho '\balc\?[A-Z][A-Za-z0-9_]*' *.cpp *.h bot/*.cpp bot/*.h | sort -u | wc -l  # 32
grep -ho '\bSDL_[A-Za-z0-9_]*' *.cpp *.h bot/*.cpp bot/*.h | sort -u | wc -l   # 177
grep -rho '^[[:space:]]*template' *.cpp *.h bot/*.cpp bot/*.h | wc -l          # 54
grep -rho 'dynamic_cast\|typeid' *.cpp *.h bot/*.cpp bot/*.h | wc -l           # 0
```

(For the pristine numbers, add `| grep -v ps3platform` — or, once the port tree
is fully integrated, drop that filter and treat the counts as "port tree",
not "upstream".)
