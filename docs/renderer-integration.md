# Renderer integration: ps3gl as AC's GL backend on the PS3 client

Status (**M2 client-first-frame build half complete**): the AssaultCube 1.3.0.2
**client cross-builds and links** for the PS3 with `ppu-g++` 13.2.0, signs to a
SELF, and every renderer translation unit compiles **unmodified** except for
three `#ifdef PS3` blocks in `src/main.cpp` and one proc-address shim in
`src/rendergl.cpp`. The Wave-1 shader gaps (2 missing fragment programs, the
`env0`/`env1` upload, the overbright CPU fold) are closed with **real,
toolchain-compiled RSX microcode**, verified byte-identical against the shipped
blobs for the seven programs that already existed.

What is *not* done: the binary has never run. RPCS3 on this machine is blocked
by an unrelated `vcruntime140.dll` modal (`docs/build-ps3.md` §7.1) and no
hardware is available, so everything below is *build-time and inspection*
evidence; §8 is the checklist for the first boot.

* Owner: W2-A (wave 2). Files owned and changed: `src/main.cpp`,
  `src/rendergl.cpp`, `src/ps3gl/**`, `src/ps3video.h/.c` (new),
  `build/Makefile.ps3client` + `build/config-client.mk` (new), this document.
  Build scaffolding added under `build/ps3compat/` (four small headers/scripts,
  §5.2). No other renderer file needed a change (§4).
* Related: `docs/renderer-architecture.md` (Wave-1 design + gap list),
  `docs/build-ps3.md` (SDK, signing, ELF validation), `docs/server-port.md`
  (platform layer, and W2-B's server build).

---

## 1. What was wired where

`f = file:line` in the current tree.

| # | What | Where |
|---|---|---|
| 1 | ps3gl/ps3video headers pulled into the client | `src/main.cpp:5-16` (`#ifdef PS3`) |
| 2 | RSX bring-up replaces `SDL_GL_SetAttribute`/`SDL_CreateWindow`/`SDL_GL_CreateContext` | `src/main.cpp:580-608` (`setupscreen`, `#ifdef PS3` … `#else` … `#endif` at `:705`) |
| 3 | Surface size comes from the video layer, not a window | `src/main.cpp:504-510` (`updatescreensize`) |
| 4 | Per-frame bracket: begin → draw → present | `src/main.cpp:1631-1642` (main loop) and `:1652-1661` (autoscreenshot redraw) |
| 5 | Teardown order ps3gl → ps3video → platform | `src/main.cpp:1677-1683` |
| 6 | `getprocaddress()` answers from ps3gl, no SDL GL loader | `src/rendergl.cpp:37-45` |
| 7 | RSX/GCM context, mode selection, display+depth buffers, flip | `src/ps3video.c:226` (`ps3video_init`), `:189` (`choose_mode`), `:395` (`frame_begin`), `:411` (`present`) |
| 8 | `PS3_RSX_GetColorBuffer()` for `glReadPixels`/`glCopyTexSubImage2D` | `src/ps3video.c:462` (PS3) / `:497` (host) |
| 9 | `glColor3ub` (AC uses it 12×, `renderhud.cpp`/`rendertext.cpp`) | `src/ps3gl/ps3gl_vertices.c` + `include/GL/gl.h` |
| 10 | PSL1GHT's real GCM constant names (the Wave-1 host mirror had invented `GCM_BLEND_*`/`GCM_FUNC_*`/`GCM_VERTEX_TYPE_*` spellings) | `src/ps3gl/ps3gl_states.c`, `..._textures.c`, `..._draw.c` + `host/rsx/*` |
| 11 | Correct `rsxSetViewport`/`SetViewportClip`/`SetColorMask`/`SetClearDepthStencil` arities | `src/ps3gl/ps3gl_states.c:~120-175`, `:~455` |
| 12 | Six new fragment programs + uniform upload | `src/ps3gl/shaders/ac_fp_*.fcg`, `src/ps3gl/ps3gl_shaders.c:266` (init), `:425` (apply) |
| 13 | `ARB_fragment_program` advertised only when the water programs loaded | `src/ps3gl/ps3gl_states.c:90` (string), `:98` (`ps3gl_states_init`), `src/ps3gl/ps3gl_shaders.c:523` (`ps3gl_shaders_water_ready`) |
| 14 | Full client build | `build/Makefile.ps3client`, `build/config-client.mk` |

**No renderer file other than `main.cpp` and `rendergl.cpp` was touched.** That is
the Wave-1 thesis holding up: `rendercubes.cpp`, `renderhud.cpp`,
`rendertext.cpp`, `renderparticles.cpp`, `rendermodel.cpp`, `shadow.cpp`,
`menus.cpp`, `console.cpp`, `scoreboard.cpp` compile against ps3gl as-is,
because the shim already answers all 113 GL entry points they call. The only
change those files needed was in *ps3gl* (`glColor3ub`, §2 of the gap list in
`docs/renderer-architecture.md`).

### 1.1 The three `#ifdef PS3` blocks in `main.cpp`

```c
/* setupscreen(), src/main.cpp:580 */
#ifdef PS3
    if(!ps3video_init(scr_w > 0 ? (uint32_t)scr_w : 1280u,
                      scr_h > 0 ? (uint32_t)scr_h : 720u))
        fatal("Unable to bring up the RSX (ps3video_init failed)");
    if(!ps3gl_init((gcmContextData *)ps3video_context(),
                   ps3video_width(), ps3video_height()))
        fatal("ps3gl_init failed");
    screenw = (int)ps3video_width();  screenh = (int)ps3video_height();
    scr_w = screenw; scr_h = screenh; desktopw = screenw; desktoph = screenh;
    hasstencil = true; useddepthbits = 24; usedfsaa = 0;
    conoutf("PS3 video: %s %dx%d (ps3gl on RSX/GCM)", ps3video_mode_name(), screenw, screenh);
    inputgrab(grabinput = true);
    return;
#else
    ... the untouched SDL_GL_SetAttribute/…/SDL_GL_CreateContext loop ...
#endif
```

and in the main loop:

```c
/* src/main.cpp:1631 */
        if(frames>3 && !minimized)
        {
#ifdef PS3
            ps3video_frame_begin();
            gl_drawframe(screenw, screenh, ..., fps, elapsed);
            ps3video_present();
#else
            gl_drawframe(screenw, screenh, ..., fps, elapsed);
            if(frames>4) SDL_GL_SwapWindow(screen);
#endif
        }
```

The host branch is the original text, line for line — `git diff src/main.cpp`
shows only additions plus the two `#else` copies of the original statements.

`SDL_GL_SetAttribute`/`SDL_GL_SetSwapInterval` are **not** called on PS3 (there
is no GL driver to configure); `screen` stays `NULL`, which SDL2 tolerates for
`SDL_GetWindowFlags`/`SDL_WarpMouseInWindow`/`SDL_SetWindowGrab` — the input
paths that still call them in wave 3 will be replaced wholesale by W2-E's input
module.

### 1.2 `rendergl.cpp`: nine lines

```c
void *getprocaddress(const char *name)
{
#ifdef PS3
    return ps3gl_GetProcAddress(name);   /* static symbols, no loader */
#else
    return SDL_GL_GetProcAddress(name);
#endif
}
```

`ps3gl_GetProcAddress` answers exactly the ten entry points
`gl_checkextensions()` probes, so `hasMT`/`hasMDA`/`hasDRE`/`hasST2`/`hasSTS`
are decided by ps3gl's extension string, never by a NULL pointer.

---

## 2. The include-shadow mechanism (why no `#include` line changed)

`src/platform.h:44-56` does, for every non-standalone build:

```c
#define GL_GLEXT_LEGACY
#define __glext_h__
#include <SDL_opengl.h>
#undef __glext_h__
#include "GL/glext.h"
```

SDL_PSL1GHT ships **no** `SDL_opengl.h` and the SDK has no desktop GL, so
`build/config-client.mk` puts ps3gl's drop-in headers **first**:

```make
INCLUDES := -I$(SRC_DIR)/ps3gl/include -I$(SRC_DIR)/ps3gl -I$(SRC_DIR) ...
```

which resolves

| `#include` in engine code | file that answers it |
|---|---|
| `<SDL_opengl.h>` | `src/ps3gl/include/SDL/SDL_opengl.h` (includes `GL/gl.h` + `GL/glext.h`) |
| `GL/glext.h` | `src/ps3gl/include/GL/glext.h` (the `PFNGL*PROC` typedefs AC's pointers need) |
| `<GL/gl.h>` | `src/ps3gl/include/GL/gl.h` (types, constants, 113 prototypes in `extern "C"`) |
| `<AL/al.h>`, `<AL/alc.h>` | `src/ps3audio/include/AL/*` (W2-D's shim) |

Three rules keep this honest:

1. `src/ps3gl/include/GL/gl.h` wraps every prototype in `extern "C"` — ps3gl is
   C, AC is C++, and without it the console link fails on every `gl*` symbol.
2. `src/ps3gl/host/` must **never** be on the PS3 include path: it mirrors
   `<rsx/rsx.h>` for the desktop null build and would shadow PSL1GHT's real
   headers. `config-client.mk` lists includes explicitly, so it cannot leak in.
3. The same include dir is **not** on the host build's path
   (`build/Makefile.host` keeps using the real GL), which is what keeps the host
   null build a meaningful test of ps3gl only.

---

## 3. Init and frame sequence

```
main()                                        (src/main.cpp)
 │
 ├─ acps3_platform_init()                      src/ps3platform.cpp  (W2-B)
 │     filesystem root, timebase, NET module, stdout
 │
 ├─ …config/init.cfg…
 │
 ├─ resetgl()  ──> setupscreen()               src/main.cpp:580
 │     │
 │     ├─ ps3video_init(scr_w, scr_h)          src/ps3video.c:226
 │     │     rsxInit(&ctx, 1 MiB cb, 8 MiB io, memalign host buf)
 │     │     ps3video_choose_mode()  720p -> 1080 -> 480 -> "the TV's mode"
 │     │         videoGetResolutionAvailability(VIDEO_PRIMARY, id, 16:9|AUTO|4:3, 0)
 │     │         videoGetResolution(id, &res)
 │     │     videoConfigure(VIDEO_PRIMARY, {res, XRGB, 16:9, pitch}, NULL, 0)
 │     │     per display buffer: rsxMemalign(64, pitch*h) + rsxAddressToOffset
 │     │                         + gcmSetDisplayBuffer(i, off, pitch, w, h)
 │     │     depth: rsxMemalign(64, w*h*4)  (Z24S8)
 │     │     gcmSetFlipMode(GCM_FLIP_VSYNC); gcmSetFlipHandler(flip_handler)
 │     │     sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, cb, NULL)
 │     │
 │     ├─ ps3gl_init(ctx, w, h)                src/ps3gl/ps3gl_main.c:106
 │     │     state, matrices, textures, 32 MiB vertex ring,
 │     │     programs (13 slots, 13 blobs from ps3gl_shader_data.h),
 │     │     GL_ARB_fragment_program gating
 │     │
 │     └─ gl_init(w, h, 24, 0)                 src/rendergl.cpp:134
 │           glViewport/DepthFunc/ShadeModel, GL_FOG, tmus,
 │           gl_checkextensions() -> ps3gl strings + 10 proc addresses
 │
 ├─ loop:
 │     ps3video_frame_begin()                  src/ps3video.c:395
 │         sysUtilCheckCallback()
 │         (no CPU flip wait: free-run, drop the frame if no buffer is free)
 │         ps3video_set_render_target(cur)     rsxSetSurface(A8R8G8B8 + Z24S8)
 │         ps3gl_begin_frame()                 ring segment flip + fence wait
 │         │
 │         ├─ gl_drawframe()  ── AC's renderer, unchanged ──┐
 │         │     rendercubes  client arrays, glMultiDrawArraysEXT
 │         │     rendermodel  display lists (record once, replay)
 │         │     renderhud/text/particles  immediate mode + ortho
 │         │     shadow.cpp   single-face stencil path
 │         │     water.cpp    TMU0+TMU1 with GL_TEXTURE matrix (gated, §6)
 │         │     └─ each batch: ps3gl_apply_states -> _matrices -> _textures
 │         │                    -> _shader (program + uniforms) -> rsxDrawVertexArray
 │         │
 │         └──────────────────────────────────────────────────┘
 │         ps3video_present()                 src/ps3video.c:411
 │             ps3gl_end_frame()              flush batch, write ring fence label
 │             gcmSetFlip(cur); rsxFlushBuffer    (never gcmSetWaitFlip)
 │             cur = (cur + 1) % PS3VIDEO_FB_COUNT (3)
 │
 └─ quit() -> ps3gl_shutdown(); ps3video_shutdown(); acps3_platform_shutdown()
```

`ps3video_present()` is the `SDL_GL_SwapWindow` replacement, and
`ps3video_frame_begin()` is where `SDL_GL_MakeCurrent` used to be.

**Flip model (W9-R49).** There is one model, free-run with drop. The loop
never waits on the display: `ps3video_frame_begin()` returns 0 and the frame
is skipped when more than `PS3VIDEO_FB_COUNT - 2` flips are still queued, so
with three buffers the CPU runs at most one flip ahead. `ps3video_present()`
never calls `gcmSetWaitFlip`; `gcmSetFlipMode(GCM_FLIP_VSYNC)` still lands each
flip on vblank without tearing. The `vsync` and `blockflip` cfg switches were
removed in r49; an old `vsync=` line in acps3-dbg.cfg is ignored. The 60-to-30
snap came from a `gcmSetWaitFlip` on every frame, which a frame over 16.7 ms
turned into a lost vblank. Splitting the
`ps3gl_begin_frame`/`end_frame` pair into the video layer (instead of calling
them from AC's draw code) is deliberate: the ring fence and the flip fence must
be taken in the same order every frame, and that ordering belongs to the layer
that owns the surface.

**Mode selection**, in order (first that `videoGetResolutionAvailability` accepts
for 16:9, then AUTO, then 4:3): `VIDEO_RESOLUTION_720` → `_1080` (the TV's EDID
decides interlace vs progressive, i.e. 1080i lands here) → `_480` → the mode the
TV is already in. AC's own `scr_w`/`scr_h` are only a hint; the console's output
mode wins and `screenw`/`screenh` are copied back from the video layer
(`src/main.cpp:504`), which is what the HUD, the scope overlay and
`screenshotpreview` all scale from.

---

## 4. What did *not* need changing (and why)

`docs/renderer-architecture.md` §8.3 predicted "change no renderer file". The
build confirms it for all of them:

| File | GL calls | Status |
|---|---|---|
| `rendercubes.cpp` | client arrays + `glMultiDrawArraysEXT` | compiles, no change |
| `renderhud.cpp` / `rendertext.cpp` / `console.cpp` / `menus.cpp` / `scoreboard.cpp` | immediate mode, ortho, `glColor3ub` | compiles, no change (the one gap, `glColor3ub`, was added to ps3gl) |
| `renderparticles.cpp` | `glMultiDrawElements`, 2-TMU explosion texenv | compiles, no change; colour math now from `ac_fp_mod_alpha4` (§6) |
| `rendermodel.cpp` + `vertmodel.h` | `glDrawRangeElements`, display lists | compiles, no change |
| `shadow.cpp` | stencil, `glColorMask`, two-pass | compiles, no change (ps3gl does not advertise two-sided stencil) |
| `water.cpp` | `GL_TEXTURE` matrix, 2 TMUs, `INTERPOLATE` | compiles, no change; enabled by the new FPs (§6) |
| `texture.cpp` | `glTexImage2D` per level, combine texenv | compiles, no change |

---

## 5. Build

### 5.1 Commands

```bash
# from Git Bash on this machine; everything below runs inside the ps3dev distro
scripts/wsl.sh -c 'cd /mnt/c/.../ac-ps3 && \
  export PATH=/opt/ps3dev/bin:/opt/ps3dev/ppu/bin:/usr/local/bin:/usr/bin:/bin && \
  make -f build/Makefile.ps3client -j8 all'
```

Targets:

| target | result |
|---|---|
| `elf` | `build/out/ps3client/ac_client.elf` |
| `self` (== `all`) | `ac_client.self` (`make_self`, CEX-signed) + `ac_client.fake.self` (`fself`, keyless) |
| `check` | `ppu-objdump -f/-p/-h`, `ppu-nm -u`, `sha256sum` (§7) |
| `clean` | removes `build/out/ps3client` only |

Output lives in **`build/out/ps3client/`**, deliberately not the
`build/out/ps3/` that `build/Makefile.ps3` (W2-B's server build) owns: its
`clean` target empties that directory, and during this wave it did delete a
finished client ELF once.

### 5.2 What the build contains

* **Sources**: upstream's `CLIENT_OBJS` list (`vendor/AC/source/src/Makefile`) —
  50 engine TUs + 7 `bot/*.cpp` — plus `src/ps3gl/*.c` (9), `src/ps3video.c`,
  `src/ps3audio/*.c` (2), `src/ps3platform.cpp`, bundled ENet (8 TUs) and
  `scripts/enet-ps3-compat/enet_host_backend.c` (W2-B's LV2 UDP layer).
* **Defines**: `-DPS3 -DACPS3_PATH_WRAP -DHAS_SOCKLEN_T -DSOMAXCONN=128`.
* **Flags**: `-O2 -mcpu=cell -mhard-float -fsigned-char -fno-strict-aliasing`
  (the last two are AC's own requirements: `char` arithmetic and free aliasing).
* **Libs**: `-lrsx -lgcm_sys -lsysutil -lio -lnet -laudio -lsysmodule -lsysfs
  -lrt -llv2 -lpthread -lm` + portlibs `-lSDL2_image -lSDL2 -lpng -ljpeg
  -lvorbisfile -lvorbis -logg -lz -lmbedtls -lmbedx509 -lmbedcrypto`.
* **ENet is compiled with `$(ENET_REDIRECTS)`** — the ten `-Dbind=…`-style
  redirections `scripts/enet-ps3-compat/enet_host_backend.h` documents; without
  them `unix.c` references the LV2-less `sendmsg`/`recvmsg` (§7.1 defect 2).
* `PSL1GHT`/`PS3DEV` are **exported by the makefile** — `ppu-gcc`'s spec file
  reads `$PSL1GHT` at link time and fails with *"environment variable 'PSL1GHT'
  not defined"* otherwise.
* Every object depends on the two makefiles, so a flag change really rebuilds
  (see §7.1).

### 5.3 `build/ps3compat/` — four gap-fillers, all documented in-file

| File | Why |
|---|---|
| `syslog.h` | `src/log.cpp` includes `<syslog.h>` on every non-Windows platform; newlib has none. Provides the priorities/facilities AC uses and routes `syslog()` to `stderr` (= TTY/debugnet). |
| `sys/statvfs.h` | `src/stream.cpp` refuses writes when the volume has < 50 MB free (`fstatvfs`). Provides the struct + a synthesised "32 GiB free" answer (`struct statvfs` spelled both ways). |
| `acps3_platform_force.h` | `-include`d **only** into `ps3platform.cpp`: supplies `<lv2/sysfs.h>`'s `sysFsGetFreeSize()` prototype **and** includes `<pthread.h>` inside `extern "C"` (PSL1GHT declares the mutex calls without C linkage, so a C++ TU emits mangled references `libpthread.a` does not export — §7.1). |
| `shaders-build-check.sh` | recompiles every `.fcg` and diffs against the checked-in `.fpo`; the evidence for §6.1/§7.3. Run with `scripts/wsl.sh build/ps3compat/shaders-build-check.sh`. |

Two symbols are shimmed at the `-D` level rather than by editing another wave's
file: `-Dsys_process_exit=sysProcessExit` (PSL1GHT spells it `sysProcessExit`).
Both are listed as open items (§9).

---

## 6. Shader gap resolution

### 6.1 The toolchain question, settled

`docs/renderer-architecture.md` §7.3 said the RSX shader binaries must be
precompiled because NVIDIA's Cg Toolkit is a 32-bit Windows install. That turned
out to be fixable **on this machine**, so the gaps were closed with real
microcode instead of stubs:

* `cgcomp` (PSL1GHT, `/opt/ps3dev/bin/cgcomp`) needs `libCg` at run time and
  prints *"Unable to load Cg, aborting"* without it. It silently emits an
  **empty** program (48-byte header, 0 instructions) when that happens, exit
  code 0 — worth knowing, because an "it compiled" with a 48-byte `.fpo` is a
  no-op shader.
* Ubuntu 24.04 still ships the toolkit: `apt-get install nvidia-cg-toolkit`
  gives `/usr/bin/cgc` 3.1.0013 and `/usr/lib/x86_64-linux-gnu/libCg.so`. With
  `LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu`, `cgcomp -a` assembles normally.

**Proof the pipeline produces the shipped bytes** — `scripts/wsl.sh
build/ps3compat/shaders-build-check.sh` recompiles every checked-in program and
diffs it against the blob in the tree:

```
== fragment programs (must be byte-identical)
   identical   q3_fp_coloronly.fpo      identical   ac_fp_overbright.fpo
   identical   q3_fp_modulate.fpo       identical   ac_fp_mod_alpha4.fpo
   identical   q3_fp_replace.fpo        identical   ac_fp_interp_const.fpo
   identical   q3_fp_decal.fpo          identical   ac_fp_interp_refl.fpo
   identical   q3_fp_add.fpo            identical   ac_fp_interp_const_t0.fpo
   identical   q3_fp_blend.fpo          identical   ac_fp_interp_refl_t0.fpo
   identical   q3_fp_modulate2.fpo
== vertex program (informational: the shipped .vpo is NOT rebuilt)
   differs     q3_vp.vpo (expected with Cg 3.1.0013 on Linux; blob kept)
OK: all fragment programs reproduce byte-identically
```

That is the strongest statement this environment can make about the six new
programs: they are produced by the *same* assembler and the *same* code path that
reproduces the seven blobs the two upstream ports shipped, byte for byte.

`q3_vp.vpo` is deliberately **not** rebuilt: it is the blob the xash3d/ioquake3
ports validated on hardware, and Cg 3.1.0013 on Linux allocates registers
differently. `compile_shaders.sh` therefore keeps the checked-in `.vpo` and only
rebuilds fragment programs, so `ps3gl_shader_data.h` regenerates
**additively** — the eight existing arrays are byte-identical, four new arrays
appear.

### 6.2 The six new fragment programs

All in `src/ps3gl/shaders/`, sources + `.fpo` blobs checked in, embedded through
`ps3gl_shader_data.h`. Each file's header comment states the AC `setuptmu()`
string it transcribes.

| Program | Slot (`ps3gl_shaders.c`) | Registry row(s) | Math |
|---|---|---|---|
| `ac_fp_overbright.fcg` | `PS3GL_PROG_MODULATE2X` = 2 | GL default modulate + `x2` | `rgb = c.rgb * t.rgb * scale`, `a = c.a * t.a`, `scale` uniform |
| `ac_fp_mod_alpha4.fcg` | `MOD_ALPHA` = 9 | `ac.particle_pair` (`renderparticles.cpp:115,121`) | `rgb = c.rgb*t0.rgb*(t1.a*4)`, `a = c.a*(t1.a*4)` |
| `ac_fp_interp_const.fcg` | `INTERP_CONST` = 8 | `ac.water_refract_pair` (`water.cpp:147,157`) | stage0 `lerp(env0,t0,env0.a)`, stage1 `lerp(prev,t1,1-env1.a)` |
| `ac_fp_interp_const_t0.fcg` | `INTERP_CONST_T0` = 10 | `ac.water_refract_tmu0` | single-TMU form of the above |
| `ac_fp_interp_refl.fcg` | `INTERP_REFL` = 11 | `ac.water_reflect_pair` (`water.cpp:167`) | stage0 `lerp(t0,env0,c.a)` with `a0 = env0.a*(1-c.a)`, stage1 as above |
| `ac_fp_interp_refl_t0.fcg` | `INTERP_REFL_T0` = 12 | `ac.water_reflect_tmu0` | single-TMU form |

`PS3GL_PROGRAM_COUNT` went 10 → 13 and `PS3GL_MAX_PROGRAMS` 12 → 16
(`src/ps3gl/ps3gl.h:57`); the stats array sizes follow it, so the host test's
"program counts" line still prints every key.

### 6.3 Uniform upload (`env0`, `env1`, `scale`, `fog_*`)

At program load (`ps3gl_shaders_init`, `src/ps3gl/ps3gl_shaders.c:266`) ps3gl
looks each uniform up **by name** with `rsxFragmentProgramGetConst()`; a program
that does not declare it keeps `NULL`, and `ps3gl_apply_shader()` (`:425`) then
skips it. Uploaded with `rsxSetFragmentProgramParameter(ctx, fp, const, value,
fp_offset, GCM_LOCATION_CELL)`:

| Uniform | Value | Dirty trigger |
|---|---|---|
| `env0`, `env1` (`float4`) | `ps3gl.tmu[i].env.color` — i.e. `GL_TEXTURE_ENV_COLOR` | `glTexEnvfv(GL_TEXTURE_ENV_COLOR)` sets `tmu_env_dirty |= 1<<tmu` |
| `scale` (`float`) | `ps3gl.tmu[0].env.rgb.scale` in all three lanes | `glTexEnvi(GL_RGB_SCALE_ARB)` sets `scale_dirty` |
| `fog_color` (`float4`) | `ps3gl.fog.color` | `glFogfv`/`glFogi` set `fog_dirty` |
| `fog_params` (`float4`) | `{start, end, enabled, 0}` | same |

Every program has its **own** constant bank, so `ps3gl_apply_shader()` re-marks
all four groups dirty on a program switch. The constant was confirmed present
in the compiled blobs:

```
# ac_fp_interp_const:  PARAM c[2] = { program.local[0..1] };
#var float4 env0 :  : c[0] : 5 : 1
#var float4 env1 :  : c[1] : 6 : 1
# ac_fp_overbright:    PARAM c[1] = { program.local[0] };
#var float scale :  : c[0] : 3 : 1
```

### 6.4 Overbright: the CPU fold is gone (R1 closed)

With `ac_fp_overbright.fcg` loaded, `ps3gl_shaders_init()` sets
`ps3gl.overbright_in_shader`, and `ps3gl_rs_scale_rgb()` returns **1.0** so
`ps3gl_vertices.c`/`ps3gl_draw.c` stop folding ×2 into the vertex colour. The
multiply happens in the fragment program, in HDR, exactly like desktop GL.
The old fold is still the fallback when the blob is missing, and the init log
says which path is live:

```
[ps3gl] overbright: scale uniform in ac_fp_overbright; water programs: loaded
```

`glGetFloatv(GL_RGB_SCALE_ARB)`-visible state and the host test's
"overbright folded into vertex color (0x808080ff)" check are unaffected: on the
host null build there is no program data, so the fold path is exercised there.

### 6.5 Fog: implemented, and *measured in the frame* (W8-S1; fixed in W8-S3)

`glFogf/glFogi/glFogfv` are stored **and applied**. Linear fog needs a
per-fragment distance, and the shared vertex program did not produce one, so the
ramp is built in the vertex program and forwarded to every fragment program that
draws world geometry.

W8-S1 wrote that ramp, but the frame showed no fog at all: `ps3glfogprobe 1`,
which forces `fogdist 64` and `fogcolour 0x00FF00`, painted **0.00 %** green
pixels. W8-S3 traced it to two separate defects. Both are written down here
because neither is visible unless something is measured *in the frame*:

| # | defect | how it was found | fix |
|---|---|---|---|
| F1 | The fog coordinate was `oPosition.w`. That is `-z_eye` only for a standard GL perspective matrix; this shim hands the vertex program one **combined** MVP whose last row is `(0, 0, 0, 1)` (logged as `[ps3gl] frame N: world mvp ... 1.00000`, i.e. `m[15] == 1`), so `w` was 1 at every vertex and the factor was `saturate((1 - 136) / span)`, exactly 0, on every surface. | the readout probes (`ps3glfogprobe 2/3`) returned `enabled` = 1 and a distance of ~1, which ruled out the upload path (the log already showed the right numbers, `[ps3gl] fog upload #N: ... enabled 1`) and left the coordinate. | the fog coordinate is now `-dot(mv[2], position)` -- **row 2 of the modelview is `z_eye`**, exact, no extra matrix and no extra constant. `mv` is a uniform (`c[4..7]`) uploaded with the same generation counter as the MVP, so it costs four registers only when the camera or an object transform actually changed. |
| F2 | The fog data travelled on `TEXCOORD2`/`TEXCOORD3`, and those varyings arrive as **0** in the fragment programs on this stack. With F1 fixed the frame was *still* 0.00 % green, and the readout-switch lerp (gated on `TEXCOORD3.x`) never painted either: both symptoms of one cause. | the same probe frames -- a switch that reads 0 cannot paint, so "the switch is broken" and "the fog is broken" were one measurement, not two. | the fog factor and colour ride the **spare components of `TEXCOORD0`/`TEXCOORD1`**, which demonstrably work: `oTc0 = (tc0.x, tc0.y, ff, fog.r)`, `oTc1 = (tc1.x, tc1.y, fog.g, fog.b)`. Every fogged FP reads `f = tc0.z` and `fogc = (tc0.w, tc1.z, tc1.w, 1)`. |

One more thing had to change shape, and it is a property of the stack rather than
of fog: the fog state is **one `PARAM_FLOAT4x4` constant**, not two
`PARAM_FLOAT4`s. `rsxSetVertexProgramParameter()` dispatches `PARAM_FLOAT4` to a
one-register block upload and `PARAM_FLOAT4x4` to a count-from-the-table upload,
and only the latter is the path `mvp` has always used.

Final layout (`shaders/q3_vp.vcg`; upload in
`ps3gl_shaders.c:ps3gl_apply_shader`):

| constant | registers | contents |
|---|---|---|
| `mvp` | `c[0..3]` | combined model-view-projection (`proj * mv`), transposed |
| `mv` | `c[4..7]` | model-view, transposed -- row 2 is `z_eye` |
| `fog` | `c[8..11]` | row0 `(start, end, enabled, probe)`, row1 `(r, g, b, 1)`, rows 2-3 reserved |

`start`/`end` come from `GL_FOG_START`/`GL_FOG_END` (AC: `(fog+64)/8` ... `fog`,
i.e. 136 ... 1024 on `ac_desert`), the colour from `GL_FOG_COLOR`, `enabled` from
`glEnable`/`glDisable(GL_FOG)`, and `probe` is the readout switch of
`ps3glfogprobe 2/3` -- 0 in every normal frame, which makes the readout lerps in
the fragment programs no-ops.

Properties worth keeping when this code is touched:

* **`enabled` is a shader input, not a program choice.** The programs multiply
  the whole fog term by `fog[0].z`, so `glDisable(GL_FOG)` -- which
  `gl_drawframe()` does around `draw_envbox()` every frame, and `drawminimap()`
  does around the top-down radar pass -- needs no second program and no
  recompile. Every program has its own constant bank, so a program switch
  re-raises the fog dirty bits.
* **The values are perspective-correct, not per-vertex.** `z_eye` is a linear
  function of the position over a planar triangle and the RSX interpolates with
  the perspective divide, so the ramp is the one desktop GL computes per
  fragment. A triangle crossing the eye plane is the only case that differs, and
  it is clipped.
* **Under `glOrtho`** (HUD, menus, the whole 2D pass) `mv` is the ortho
  model-view, so `z_eye` is a small constant and `f` stays 0 on every AC map
  (`fog` is 64...1024 and the start is `(fog+64)/8` >= 16): the HUD is unfogged
  with `GL_FOG` left enabled, exactly as on the control.
* **Two houses are still not fogged**, tracked in §9 (O3): the two-TMU
  `q3_fp_modulate2` (lightmap-style dual texture) and the four water programs
  `ac_fp_interp_*`. Both are additive/blended special passes whose fog needs its
  own lerp placement; the world, entities, particles, decals and both overbright
  programs are fogged.

`GL_FOG_MODE` is tracked for `glGetFloatv` but only `GL_LINEAR` is implemented.
That is not a limitation for AC: `gl_init()` is the only place that sets the
mode and it sets `GL_LINEAR`.

Measured after the fix (`build-ps3-logs/w8s3/REPORT.md` §2): the forced-green
probe paints **5.57 %** of the `ac_desert` frame (0.00 % before), with the near
crates untouched and the whole beyond-the-doorway view at the fog colour, and an
outdoor capture shows the map's own fog (136...1024, `#9f8255`) hazing the
distant village.


### 6.6 Water gating

`glGetString(GL_EXTENSIONS)` now appends `GL_ARB_fragment_program` **iff** the
four water programs loaded (`ps3gl_shaders_water_ready()`). AC's
`rendergl.cpp:127` turns `waterreflect`/`waterrefract` off when that extension is
missing, so:

* shaders present (normal PS3 build) → water on, using `ac_fp_interp_*`;
* shaders absent (stub `ps3gl_shader_data.h`) → water off, and the log says
  `no ARB_fragment_program (water stays off)`.

`GL_EXT_stencil_two_side`/`GL_ATI_separate_stencil` stay **unadvertised**: the
RSX has one stencil unit, so `shadow.cpp` keeps its two-pass `glCullFace` path.

---

## 7. Verification

### 7.1 PS3 cross-build (green)

```
$ make -f build/Makefile.ps3client -j8 all
...
/opt/ps3dev/ppu/bin/ppu-g++ -mcpu=cell -mhard-float -Wl,-Map,build/out/ps3client/ac_client.elf.map     -Wl,--gc-sections -o build/out/ps3client/ac_client.elf <78 objects> \
    -L/opt/ps3dev/portlibs/ppu/lib -lSDL2_image -lSDL2 -lpng -ljpeg -lvorbisfile \
    -lvorbis -logg -lz -lm -lmbedtls -lmbedx509 -lmbedcrypto \
    -L/opt/ps3dev/ppu/lib -lrsx -lgcm_sys -lsysutil -lio -lnet -laudio -lsysmodule \
    -lsysfs -lrt -llv2 -lpthread -lm
built build/out/ps3client/ac_client.elf
built crypt data
file built
self written in memory

-rw-r--r--  6,334,296  build/out/ps3client/ac_client.elf
-rw-r--r--  1,679,600  build/out/ps3client/ac_client.self
-rw-r--r--  6,336,728  build/out/ps3client/ac_client.fake.self
```

`make -f build/Makefile.ps3client check`:

```
== objdump -f
build/out/ps3client/ac_client.elf:     file format elf64-powerpc
architecture: powerpc:common64, flags 0x00000112:
EXEC_P, HAS_SYMS, D_PAGED
start address 0x0000000010000000

== objdump -p (PT_LOAD / TLS / LV2 params)
    LOAD off 0x0000000000000000 vaddr 0x0000000000010000 ... flags r-x
    LOAD off 0x0000000000300000 vaddr 0x0000000000310000 ... flags rw-
    LOAD off 0x0000000000340000 vaddr 0x0000000010000000 ... flags r--
    LOAD off 0x00000000003b0000 vaddr 0x0000000010070000 ... flags rw-
     TLS off 0x0000000000334f90 vaddr 0x0000000000344f90 ... memsz 0x780
0x60000001 off 0x00000000002f7090 ... (LV2 process param)
0x60000002 off 0x00000000002f70b0 ... (LV2 PRX param)
private flags = 0x1: [abiv1]

== objdump -h (required LV2 sections)
  1 .text             00298a68
  3 .sceStub.text     00006800
  8 .rodata.sceFNID    00000678
 10 .lib.stub          00000134
 11 .sys_proc_param    00000020
 12 .sys_proc_prx_param 00000028
 17 .opd               0001f140

== nm -u (must be empty)
no undefined symbols

== sha256
5fa6b394ba6880c4d831408b30e0acadbafb373f342a1b81092f40ebbbf76f5d  build/out/ps3client/ac_client.elf
f9cbb3513f3b61ba4b4794f0a7f2c67841aaa1f8ee8facdc487de6d926c499e9  build/out/ps3client/ac_client.self
```

The **`.elf` hash is stable**: touching `src/ps3gl/ps3gl_main.c` and relinking
reproduced `5fa6b394…` byte for byte. The `.self` hash changes on every run —
`make_self` injects fresh random padding/keys (same finding as
`docs/build-ps3.md` §10), so CI must compare ELF hashes only.

That is the `docs/build-ps3.md` §7.2 validity set: ELF64 PowerPC big-endian
`EXEC`, entry `0x1000000`, `PT_TLS`, both LV2 program headers, `.sceStub.text` +
`.lib.stub` + `.rodata.sceFNID` + `.sys_proc_param` + `.opd`, and **zero
undefined symbols** — i.e. every `gl*`, `al*`, `enet_*`, `pthread_*` and newlib
symbol resolved, including ps3gl's 114 GL entry points, which is the link-time
proof that no renderer call is unanswerable.

Two defects the link exposed, both in the *build* layer rather than the renderer
(each is a one-line cause recorded here because they will bite the next wave):

1. `ps3platform.cpp` compiled as C++ emitted
   `_Z18pthread_mutex_lockPP16pthread_mutex_t_` — PSL1GHT's `<pthread.h>`
   declares the mutex calls **outside** any `extern "C"` block, so C++ mangles
   them while `libpthread.a` exports the C names. Fixed by including
   `<pthread.h>` inside an `extern "C" { }` block *first* in
   `build/ps3compat/acps3_platform_force.h` (the header guard then stops the
   unwrapped inclusion).
2. `enet/unix.c` referenced the raw `sendmsg`/`recvmsg`, which LV2 does not
   export — `scripts/enet-ps3-compat/enet_host_backend.h` documents the ten
   `-D` redirections ENet must be compiled with, and `ENET_REDIRECTS` in
   `build/Makefile.ps3client` now carries exactly that list.

Both were invisible until the object files were rebuilt: make only tracks
prerequisites, not compiler flags, so the makefile now makes every object depend
on itself (`$(ALL_OBJS): $(MAKEFILE_LIST) $(BUILD_DIR)/config-client.mk`).

### 7.2 Host regression (green)

```
$ sh tools/tests/glshim_test.sh
== compiling ps3gl (C, null build)
   ps3gl_draw.c  ok   ps3gl_glapi.c  ok   ps3gl_list.c  ok   ps3gl_main.c  ok
   ps3gl_matrices.c ok  ps3gl_shaders.c ok  ps3gl_states.c ok
   ps3gl_textures.c ok  ps3gl_vertices.c ok
== compiling the test (C++)
== header/definition completeness
   114 declared GL entry points, all defined      <- was 113; +glColor3ub
== linking
== running
[ps3gl] vertex ring: 33554432 bytes (2 x 16777216)
[ps3gl] shaders: 13 program slots, 9 texenv combos registered
[ps3gl] init 1280x720 (no GCM context: null mode)
[ps3gl] overbright: CPU fold (program missing); water programs: loaded
[ps3gl] extensions: no ARB_fragment_program (water stays off)   <- null build
...
  ok    AC setuptmu(0,"T * P x 2") resolved to overbright2x
  ok    overbright folded into vertex color (0x808080ff, want 0x808080ff)
  ok    no texenv fallbacks in this frame
  ...
  program counts       : modulate=3 overbright2x=1

68 checks, 0 failure(s)
```

Green before and after every ps3gl change in this wave; the null build keeps
exercising the CPU-fold path, the console build the shader path.

### 7.3 Shader blobs

```
$ scripts/wsl.sh build/ps3compat/shaders-build-check.sh
OK: all fragment programs reproduce byte-identically      # see 6.1

$ src/ps3gl/shaders/compile_shaders.sh                    # needs cgcomp + cgc + libCg
...
13 fragment programs compiled, 0 errors
Done. 322 lines written to ../ps3gl_shader_data.h
-rw-r--r--  224  ac_fp_overbright.fpo
-rw-r--r--  240  ac_fp_mod_alpha4.fpo
-rw-r--r--  416  ac_fp_interp_const.fpo
-rw-r--r--  240  ac_fp_interp_const_t0.fpo
-rw-r--r--  416  ac_fp_interp_refl.fpo
-rw-r--r--  240  ac_fp_interp_refl_t0.fpo
```

`git diff --stat src/ps3gl/ps3gl_shader_data.h` → `+129 −2`: the two removed
lines are the file's header comment, every pre-existing byte array is unchanged.

### 7.4 What these checks do *not* prove

Nothing above ran on a GPU. Specifically unverified:

* that `rsxSetViewport`'s `scale`/`offset` arrays and the `rsxSetViewportClip`
  `sel` argument are what the RSX wants (they are transcribed from
  `halo-ps3-port/src/ps3_gpu.c:682` and `ps3gl-xash/ps3gl_states.c:498`);
* that the six new fragment programs produce the intended colours (their
  **encoding** is verified — same assembler, same path as the shipped blobs —
  but the arithmetic is a derived transcription of AC's `setuptmu` strings);
* anything about frame pacing, ring exhaustion or the flip fence in practice.

---

## 8. First-boot checklist (RPCS3 or hardware)

RPCS3: copy `ac_client.self` somewhere, `rpcs3.exe --no-gui <path>`, then read
`log/TTY.log` next to the emulator (`docs/build-ps3.md` §7.1). The client needs
AC 1.3.0.2 data under the root from `src/ps3platform.h`
(`/dev_hdd0/game/ACPS300001/USRDIR`, `/app_home` fallback): `config/`,
`packages/`.

Expect, in this order:

| # | TTY line | Meaning / what to do if missing |
|---|---|---|
| 1 | `ACPS3: …` platform lines | platform layer came up (W2-B). No lines at all → the `.self` did not boot; check the ELF (§7.1), not the renderer. |
| 2 | `[ps3video] rsxInit ret=0 ctx=0x… (cb 1024 KiB, io 8 MiB)` | `rsxInit` failed → `ret != 0`, nothing else will work. |
| 3 | `[ps3video] display 1280x720 (720p)` | mode selection worked. If it says `480` on a 720p-capable TV, the availability probe is wrong. |
| 4 | `[ps3video] videoConfigure(720p) ret=0 pitch=5120` | `ret != 0` → the mode was not accepted; the log continues with our own pitch, expect a garbled/black image. |
| 5 | `[ps3video] RSX ready: 1280x720 pitch 5120, 2 display buffers, Z24S8` | buffers allocated (2 × 3.5 MB + 3.5 MB depth). A `FATAL` here is out of RSX memory. |
| 6 | `[ps3gl] vertex ring: 33554432 bytes (2 x 16777216)` | 32 MB ring allocated. |
| 7 | `[ps3gl] shaders: 13 program slots, 9 texenv combos registered` | the shader table is embedded (if this says the stub header, `PS3GL_SHADERS_AVAILABLE` is 0 and **nothing will draw**). |
| 8 | `[ps3gl] overbright: scale uniform in ac_fp_overbright; water programs: loaded` | the two Wave-1 gaps are closed at run time. `CPU fold (program missing)` → blobs did not load. |
| 9 | `[ps3gl] extensions: ARB_fragment_program advertised (water on)` | AC will now leave `waterreflect`/`waterrefract` at their config values. |
| 10 | `[ps3gl] init 1280x720` | ps3gl state ready. |
| 11 | `Renderer: ps3gl (RSX/GCM) (AC-PS3)` + `Driver: 1.5 ps3gl` | these come from `rendergl.cpp:gl_checkextensions()` — proof the proc-address shim and the extension string reached AC. |
| 12 | `PS3 video: 720p 1280x720 (ps3gl on RSX/GCM)` | `setupscreen()`'s own line. |
| 13 | first flip: no message, but the screen should show the AC loading screen | nothing on screen → §8.1. |
| 14 | `[ps3gl] NOTE: unregistered texenv sig0=… sig1=…` (at most once) | a texenv combination ps3gl does not know: the log prints both signatures and the TMU enable bits. That line is the bug report. |
| 15 | `[ps3gl] WARNING: vertex ring full, dropped N verts` | ring exhaustion (16 MB/segment); raise `PS3GL_VRING_SIZE` before anything else. |
| 16 | `[ps3video] flip fence timed out, force-syncing` | the flip callback never fired: VSYNC/display problem, expect stutter. |
| 17 | `[ps3gl] WARNING: wait-idle fence timed out` | the RSX stopped consuming the FIFO — first suspect an invalid draw/state. |

### 8.1 "Black screen but the log is complete"

In order of likelihood, from the checks this port can make without a GPU:

1. **No shaders**: line 7 says the *stub* header loaded → every draw is
   invisible by design. Fix: rebuild `ps3gl_shader_data.h` (§6.1).
2. **No draws**: an AC HUD counter (`maxfps`, or the console's `showstats`)
   that shows 0 batches. Add a temporary `ps3gl_stats()` print to
   `gl_drawframe` if needed — `batches`, `verts`, `vring_bytes` localise it to
   "no geometry produced" vs "geometry produced, nothing visible".
3. **Wrong surface**: line 4 said `videoConfigure… ret!=0`. The scanout then
   reads a pitch we invented.
4. **Depth test inverted / Z24S8 layout**: everything culled. Try
   `glDisable(GL_DEPTH_TEST)` in `gl_init` as a probe.
5. **Vertex attribute order**: the four `rsxBindVertexArrayAttrib` calls
   (`ps3gl_draw.c:38-52`) — a wrong `elems`/`dtype` pair shows as a sheared or
   zero-area mesh, which is distinguishable from a black screen.

---

## 9. Risks and remaining work

| # | Risk | Impact | Mitigation / next step |
|---|---|---|---|
| R1 | **Nothing has run.** All PS3-side code is compile- and inspection-verified only | first boot may fail anywhere in the chain | §8 checklist; the log lines were placed to bracket every stage |
| R2 | **`ps3video` mode/`videoConfigure` assumptions** (720p first, `vconfig.pitch` accepted) | black screen on some TVs | log lines 3-5; `ps3video_mode_name()` shows what was picked; forcing `VIDEO_RESOLUTION_480` is a one-line change |
| R3 | **Six new FPs are unvalidated on hardware** (encoding verified, arithmetic derived) | wrong water/explosion colours | all six are per-slot replaceable; setting `waterreflect 0`/`waterrefract 0` removes the water pair from the frame entirely |
| R4 | ~~**Fog not applied**~~ **closed in W8-S3**: fog blends to GL_FOG_COLOR in the frame (forced-green probe 0.00 % -> 5.57 %) | -- | section 6.5; the two program families still unfogged are item O3 |
| R5 | **Water texture matrix is CPU-side** (`ps3gl_vertices.c:apply_texmat`) | warping on large water polys | `watersubdiv` already subdivides; proper fix is a `q` attribute + new VP |
| R6 | **Indexed draws expanded on the PPE** (`ps3gl_draw.c`) | model bandwidth | Wave 4: `rsxDrawIndexArray` path |
| R7 | **Deep stencil/shadow paths unexercised** | shadow volumes may leak | single-face path only; two-sided extension intentionally unadvertised |
| R8 | **`build/out` is shared with W2-B's server build** | a `make clean` there deleted a finished client ELF once | client now writes `build/out/ps3client/`; §5.1 |
| R9 | Two platform-layer symbols are shimmed by `-D` rather than fixed in `src/ps3platform.cpp` (§5.3) | fragile if that file changes | delete the `-D` once `ps3platform.cpp` includes `<lv2/sysfs.h>`/uses `sysProcessExit` |
| R10 | `PS3GL_MAX_PROGRAMS` 16 slots × 5 const pointers | state size ~2 KB, irrelevant | — |
| R14 | ~~**A linear (GCM_TEXTURE_FORMAT_LIN) mip chain is addressed by the RSX as base + pitch * (h0 + h1 + ...), while ps3gl_textures.c packs the levels tightly**~~ **closed in W8-S4**: the chain is now built at the base pitch (level N at `pitch * (h0+…+h(N-1))`), every level is addressable, and the W8-S3 two-level cap is gone (`maxlod = (num_levels-1) << 8`) | the tight layout only agreed with the hardware rule at level 1: levels >= 2 were read from past the block, which was the W8-S2 menu panel (flat luma ~105) and the W8-S4 pale-blue bands on minified world surfaces (flat-blue share 3.28 % capped / 6.09 % pre-cap -> 0.00 %; host 0.00 %) | section 16 has the addressing math, the before/after table and the tint probe; the only size class the 32 MB budget no longer covers is 2048^2 (33.5 MB padded) |

### Open items handed back

| # | Item | Owner |
|---|---|---|
| O1 | `src/ps3platform.cpp` calls `sys_process_exit()` (not a PSL1GHT symbol) and `sysFsGetFreeSize()` without `<lv2/sysfs.h>` — currently bridged by `-D`/`-include` in `build/config-client.mk` | W2-B |
| O2 | `ps3platform.h`'s `#define lstat(p,s) acps3_lstat(p,s)` makes `acps3_lstat`'s own `lstat()` call (its `#else` branch) recurse into itself — a stack overflow if anything calls it on PS3 | W2-B |
| O3 | Fog: the world is done (W8-S3, section 6.5). Still unfogged: `q3_fp_modulate2` (two-TMU dual texture) and the four `ac_fp_interp_*` water programs | ps3gl |
| O4 | First frame on RPCS3/hardware (§8) | wave 3 (W2-C harness or a human) |
| O5 | Input: `main.cpp` still drives SDL2 events/keyboard for the host; the PS3 pad/kb path is W2-E's module, to be wired in wave 3 | W2-E |
| O6 | `ACWP`/`glGenerateMipmap`-style shortcuts: AC never calls them, but `texture.cpp`'s `GL_TEXTURE_MAX_ANISOTROPY_EXT` probe relies on ps3gl *not* advertising the extension — keep it that way until the RSX filter path is revisited | future |

---

## 10. Frame dump / screenshots (wave 4)

Owner: W4-D (wave 4). Files added: `src/ps3shot.h`, `src/ps3shot.c`,
`tools/tests/shot_test.c`, `tools/tests/shot_test.sh`, `scripts/rpcs3-shot.sh`,
and this section. **Nothing existing was edited** -- the call sites are wave 5's
(`src/main.cpp` frame loop, `src/console.cpp` command table,
`build/config-client.mk` sources list).

### 10.1 Why the client has to dump the frame itself

`RPCS3 --no-gui` (the launch the harness uses headless, `docs/rpcs3-testing.md`
§1) has no window, so there is no emulator screenshot to take and no key to
press. A run can prove a client *booted* but not that it *rendered*.
`glReadPixels()` cannot answer that either -- it is part of the pipeline under
test. So the client reads the same colour buffer `glReadPixels()` reads and
writes a PNG of it from inside the guest. The first question the first boot
asks -- "black screen, or a frame?" -- then has a file for an answer instead of
a TTY guess.

### 10.2 API (`src/ps3shot.h`)

| Function | What it does |
|---|---|
| `ps3shot_capture(const char *path)` | whole pipeline: source -> RGB24 -> PNG -> file. `path` is an *engine* path, resolved with `acps3_resolve_path()` on the console |
| `ps3shot_capture_numbered(dir, index)` | `"<dir>/ps3shot_<index>.png"`; `dir` NULL/`""` means `PS3SHOT_DEFAULT_DIR` (`"screenshots"`). The entry point wave 5 calls N times |
| `ps3shot_png_bound(w, h)` | worst-case PNG size, 0 for an invalid geometry; `capture()` allocates against it |
| `ps3shot_argb_to_rgb(rgb, argb, pitch, w, h)` | A8R8G8B8 -> RGB24, row 0 at the top, alpha dropped |
| `ps3shot_rgb_to_png(dst, dstcap, rgb, w, h)` | the encoder; returns bytes written or a negative code |
| `ps3shot_set_source(argb, pitch, w, h)`, `ps3shot_clear_source()`, `ps3shot_has_source()` | inject a caller-supplied A8R8G8B8 surface instead of the live RSX buffer -- how the host test drives the pipeline, and how a caller can dump a frame it has already read back |
| `ps3shot_strerror(err)` | one-line reason for the log |

Result codes are all negative and distinct: `PS3SHOT_EARG` (bad argument),
`PS3SHOT_ENOSRC` (no colour buffer: video layer down, before the first present,
or a host-null build with no injected source), `PS3SHOT_ECOMP` (zlib),
`PS3SHOT_ENOMEM`, `PS3SHOT_ENOSPC` (caller buffer too small), `PS3SHOT_EIO`
(open/write/close), `PS3SHOT_EBADSRC` (pitch < width*4).

### 10.3 The pipeline, stage by stage (`src/ps3shot.c`)

| Stage | Where | Notes |
|---|---|---|
| readback | `ps3shot_resolve_source()` `:302` | `PS3_RSX_GetColorBuffer(&pitch,&w,&h)`, the *same* accessor `ps3gl_glapi.c:glReadPixels()` and `glCopyTexSubImage2D()` use (§1 row 8). NULL, pitch 0 or a 0 dimension is `PS3SHOT_ENOSRC`, so "called before the first present" is a clean error, not a crash |
| conversion | `ps3shot_argb_to_rgb()` `:232` | `R = px>>16`, `G = px>>8`, `B = px`, exactly the shifts at `src/ps3gl/ps3gl_glapi.c:93-95`. One deliberate difference: **no Y flip** -- the RSX buffer already has row 0 at the top and so does a PNG, while `glReadPixels()` flips because GL wants row 0 at the bottom |
| encode | `ps3shot_rgb_to_png()` `:157` | §10.4 |
| write | `ps3shot_write_file()` `:360` (console) / `:399` (host-null) | console: `acps3_resolve_path()` then `sysFsOpen(SYS_O_WRONLY\|SYS_O_CREAT\|SYS_O_TRUNC)`, a `sysFsWrite` loop, `sysFsClose`; the parent directory is created with `sysFsMkdir` (`ps3shot_mkdir_parent()` `:345`). Host build: plain `fopen("wb")` to the path as given |

Details that cost someone an afternoon if lost:

* PSL1GHT declares the file syscalls in **`<lv2/sysfs.h>`** (there is no
  `<sys/fs.h>` in `/opt/ps3dev/ppu/include/sys/`), the flags are `SYS_O_*` (not
  newlib's `O_*`), and `sysFsOpen()` takes **five** arguments:
  `sysFsOpen(path, oflags, &fd, NULL, 0)`. Checked against the SDK header in the
  ps3dev distro -- the same header `src/ps3platform.cpp` still needs (§9 O1).
* `src/ps3platform.h` is a C++ header (it uses `bool` without `<stdbool.h>`) and
  `ACPS3_PATH_WRAP` would rewrite `fopen()` inside our file, so `ps3shot.c`
  declares the one function it needs (`acps3_resolve_path`) with the header's
  exact prototype instead of including it.
* Memory: a 720p dump needs 2.8 MB (RGB) + 2.8 MB (PNG bound); 1080p needs
  6.2 MB + 6.2 MB. Both are `malloc`ed per capture and freed before returning,
  and the encoder compresses straight into the output buffer, so there is no
  third copy.
* Cost: the dump runs on the trigger frame only, not per frame; zlib level 6.

### 10.4 The PNG encoder

An 8-bit truecolour PNG is four chunks around one zlib stream, so this is about
sixty lines instead of a libpng dependency (`-lpng` is in `PORTLIBS_ORDER`, but a
library we cannot run on a PS3 here is exactly what we could not verify):

| Chunk | Content |
|---|---|
| signature | `89 50 4E 47 0D 0A 1A 0A` |
| `IHDR` | width, height (big-endian), bit depth 8, colour type 2 (RGB), compression 0, filter method 0, interlace 0 |
| `IDAT` | one zlib stream (`compress2()`, level `PS3SHOT_ZLEVEL` = 6) over the raw image: **every scanline prefixed with filter byte 0 ("None")**, then `width*3` verbatim bytes |
| `IEND` | empty |

Every chunk CRC is `crc32()` over *type + data* (not the length), written
big-endian; `ps3shot_put_be32()` `:101` writes those fields byte by byte, so the
little-endian host build emits the same bytes the big-endian PPU does. zlib comes
from portlibs (`-lz`, `build/config-client.mk:164`) and `crc32()`/`compress2()`
are the only two entry points used.

Filter 0 on every row is deliberate: a per-row filter heuristic would shrink a
real frame by perhaps 10-20%, and the dump is a debug artefact. The test asserts
the filter bytes *are* 0, so a future encoder change becomes a test change rather
than a silent format drift.

### 10.5 Where the files land: the RPCS3 HDD mapping

RPCS3 maps the guest's `/dev_hdd0` tree onto a **plain host directory**,
`<RPCS3 install>/dev_hdd0` (default install `%USERPROFILE%\Downloads\rspc3`) --
there is no image file to mount. `ps3shot` writes with guest paths, so:

| guest (what the client passes / sees) | host (where the PNG really is) |
|---|---|
| `screenshots/ps3shot_1.png` (engine-relative) | resolved first, see below |
| `<AC root>/screenshots/ps3shot_1.png` after `acps3_resolve_path()` | resolved first, see below |
| `/dev_hdd0/game/ACPS30001/USRDIR/screenshots/ps3shot_1.png` | `%USERPROFILE%\Downloads\rspc3\dev_hdd0\game\ACPS30001\USRDIR\screenshots\ps3shot_1.png` |

`<AC root>` is whatever `acps3_root()` picked at boot: `ACPS3_DEFAULT_ROOT` =
`/dev_hdd0/game/ACPS300001/USRDIR` first, then `/app_home` (the running app's own
USRDIR). That is why `scripts/rpcs3-shot.sh` searches *every*
`<RPCS3>/dev_hdd0/game/*/USRDIR/screenshots` and `<RPCS3>/dev_hdd0/screenshots`
instead of guessing one title id, and prints what it searched when it finds
nothing.

### 10.6 Trigger contract (wave 5) and `scripts/rpcs3-shot.sh`

```text
scripts/rpcs3-shot.sh [target] [frames] [timeout_sec] [outdir]
scripts/rpcs3-shot.sh --mapping | --dry-run [...] | --collect-only [...]
```

The script boots the target through `scripts/rpcs3-run.sh` (the one launch path
that works, `docs/rpcs3-testing.md` §1), sets the trigger, then copies the PNGs
out of the emulated HDD into `build-ps3-logs/rpcs3-runs/w4d-shots/`, checking
each file's PNG signature and skipping files older than the run. `--collect-only`
re-collects without launching; `--dry-run` prints the resolved target, cfg file
and search roots; `--mapping` prints the §10.5 table.

Three triggers, all ending in `ps3shot_capture_numbered()`:

1. **`ps3shot.cfg` in the AC root, read once at boot** -- what the script writes,
   and the reliable one. An environment variable set in this shell does *not*
   reach the guest: the harness starts `rpcs3.exe` through a `.lnk` opened by
   `explorer.exe` (the only launch that gets past the `vcruntime140.dll` modal,
   `docs/rpcs3-testing.md` §2), so the emulator inherits *explorer's*
   environment. Format (blank lines and `#` comments ignored, every key
   optional):

   ```text
   frames 3          # capture N frames after the first map has loaded (0 = off)
   every  1          # ...one in every N rendered frames
   dir    screenshots
   ```

2. **`ACPS3_SHOT_FRAMES=N` / `ACPS3_SHOT_DIR`** in the environment -- for
   launches that really inherit it (hardware, or `RPCS3_DIRECT=1`). Overrides
   `frames`.

3. **`/ps3shot` cubescript command** for interactive use: `/ps3shot` dumps the
   current frame, `/ps3shot 5` the next five.

**Wave-5 status: the cfg reading, the frame-count state machine and the frame-loop
hook are implemented in `src/ps3shot.c`/`src/main.cpp` -- see section 11.2; only
the `/ps3shot` command is still open.**

Wave-5 wiring, three edits and no new logic: add `ps3shot` to `PS3VIDEO_SRCS` in
`build/config-client.mk`; read `ps3shot.cfg` once after the platform init in
`src/main.cpp` and, after the first `ps3video_present()` that follows a map load,
call `ps3shot_capture_numbered(dir, n)` from the main loop for the configured
count (and again whenever the `/ps3shot` command raises a request); register
`/ps3shot` beside the other client commands in `src/console.cpp`. Calling it
there means the RSX buffer it reads is the frame just presented, not a
half-drawn one (§10.8 S3).

### 10.7 Verification (host, no PS3 needed)

`sh tools/tests/shot_test.sh` compiles `src/ps3shot.c` with
`-DPS3SHOT_HOST_NULL`, links `tools/tests/shot_test.c` against zlib, runs it, then
re-decodes the produced files with two decoders nobody here wrote (python3
`zlib`, then ffmpeg). `shot_test.c` carries its **own** PNG decoder (chunk walk,
CRC per chunk, `uncompress()`, filter reconstruction 0-4), so the round trip is
encode -> independent decode -> pixel compare, never encode -> ourselves:

```text
1. ps3shot_png_bound()
  [PASS] bound >= encoded size, and >= the raw scanline length, for every size
          1x1    bound      74 bytes (raw       4)
          3x2    bound      90 bytes (raw      20)
         64x48   bound    9336 bytes (raw    9264)
        641x479  bound  921946 bytes (raw  921596)
       1280x720  bound 2766433 bytes (raw 2765520)
       1920x1080 bound 6223848 bytes (raw 6221880)
2. full pipeline: A8R8G8B8 frame -> ps3shot_capture() -> PNG file
  [PASS] ps3shot_capture() returns PS3SHOT_OK
  [PASS] exactly one IDAT
  [PASS] every scanline uses filter type 0
  [PASS] PNG signature (first 8 bytes)
  [PASS] IEND is the last chunk, with the standard CRC
  [PASS] decoded pixels are identical to the expected RGB
       pipe_64x48.png: 64x48, 6801 bytes, 3 chunk(s)
3. odd geometries through ps3shot_rgb_to_png()
       1x1 -> 69 bytes          [PASS] pixels survive the round trip byte for byte
       3x2 -> 85 bytes          [PASS] ...
       641x479 -> 921944 bytes  [PASS] ...
4. ps3shot_capture_numbered() -- the entry point wave 5 calls
  [PASS] ps3shot_capture_numbered(dir, 7) returns PS3SHOT_OK
       numbered/ps3shot_7.png: 32x16, 862 bytes
5. failure paths
  [PASS] capture(NULL) -> EARG; capture_numbered() with no source -> ENOSRC
  [PASS] rgb_to_png() with a too small buffer -> ENOSPC
  [PASS] argb_to_rgb() with pitch < width*4 -> EBADSRC
  [PASS] capture() into a missing directory -> EIO (host build)

47 checks, 0 failures
ALL TESTS PASSED

== python3 cross-check of the produced PNGs (independent decoder)
   [PASS] pipe_64x48.png 64x48 3 chunk(s) crc a7e98bac
   [PASS] ps3shot_7.png 32x16 3 chunk(s) crc 23c60e60
   2 file(s) re-decoded with python3 zlib, 0 mismatch(es)

== ffprobe cross-check (third-party decoder)
codec_name=png / width=64 / height=48 / pix_fmt=rgb24
   ffmpeg decoded 9216 bytes of rgb24 (want 9216 = 64*48*3)

== PS3 branch syntax check (stub PSL1GHT headers)
   src/ps3shot.c          ok (-DPS3, cellFs + PS3_RSX_GetColorBuffer path)
```

The PS3 branch is `-fsyntax-only`-checked with `-DPS3` against a stub
`ppu-types.h` plus `lv2/sysfs.h` carrying the SDK's real signatures (the
`tools/tests/ps3stub-audio` pattern, §5.2). Those stubs are generated by
`shot_test.sh` into `build/out/shot-test/ps3stub/`, so no stub directory had to
be added to the tree.

The script's own paths were exercised without an emulator:
`scripts/rpcs3-shot.sh --mapping`, `--dry-run` (resolved target, cfg file and
search roots, nothing launched) and `--collect-only` against a fake
`dev_hdd0/game/ACPS30001/USRDIR/screenshots`, which collected the valid PNG and
rejected a text file renamed to `.png` (`NOT A PNG (signature 6e6f74206120706e)`).
No frame has been dumped from a running client yet: that needs a client that
renders a frame (§8) plus the wave-5 call site.

### 10.8 Open items

| # | Item | Owner |
|---|---|---|
| S1 | `ps3shot.cfg` reading, the frame-count state machine and the `/ps3shot` command are **not implemented** -- `ps3shot_capture()` has no caller in the client yet | wave 5 |
| S2 | `PS3_RSX_GetColorBuffer()` semantics on hardware are unverified (§9 R1/R2): if it returns a display buffer rather than the one being drawn, a dump can be a frame late or show the previous flip. Cheap check once frames appear: dump two consecutive frames of a moving view and diff them | wave 5 / first boot |
| S3 | `ps3shot` does not synchronise the RSX itself -- `glReadPixels()` calls `ps3gl_flush_imm()` + `ps3gl_wait_idle()` first. A dump taken mid-frame could tear, so call it right after `ps3video_present()`; if wave 5 needs it elsewhere, do the same wait there | wave 5 |
| S4 | Nothing throttles a large `frames N` on a full HDD: a 1080p PNG is 1-3 MB, so 60 frames is ~100 MB. `sysFsWrite` short writes are handled, the budget is not | future |
| S5 | No downscaling or JPEG: `jpegenc.h` exists for AC's own screenshots, but PNG is lossless and exact pixels are the point of a frame dump | future |

---

## 11. Data paths, the frame-dump call site, and M2 (wave 5)

Owner: W5-B (wave 5). Files: `src/texture.cpp`, `src/ps3shot.c/.h`,
`src/main.cpp` (the ps3shot hook only), `build/config-client.mk`, this section,
`scripts/rpcs3-shot.sh`, `scripts/rpcs3-stage-data.sh`, `build-ps3-logs/w5b/**`.

Milestone M2 ("client first frame") is **not closed**. What does work now: the
client boots on RPCS3, finds its install root, loads the user's own textures,
models, sounds and a whole official map, and reaches its main loop. What does
not: the first *presented* frame -- RPCS3's RSX thread aborts on the client's
first GCM command stream and freezes the emulation (11.5), so no colour buffer is
ever presented and `ps3shot` has nothing to dump. 11.1-11.4 are the work that got
the client to that point; 11.5 is the defect and what it needs.

### 11.1 The relative-open bug, fixed at the one call site that mattered

Wave 4 stopped at (`docs/rpcs3-testing.md`, 3.8.2):

```text
couldn't load texture packages/misc/notexture.jpg
could not find core textures (hint: run AssaultCube from the parent of the bin directory)
```

with `sys_fs_open(path="packages/misc/notexture.jpg")` -- a *relative* open, from
inside prebuilt `libSDL2_image`. `ACPS3_PATH_WRAP` (`src/ps3platform.h`) rewrites
`fopen`/`stat`/`opendir` in this project's translation units only, and PSL1GHT has
no `chdir()`, so that path could never resolve.

The engine's file search was already correct: `findfile()` (`src/stream.cpp:249`)
tests each candidate with `fileexists()` -> `stat` -> **wrapped** -> the file *is*
found, and what it hands to `IMG_Load()` is an engine path
(`packages/misc/notexture.jpg`, `profile/...`, `packages/maps/...`). So the fix is
one translation at the boundary -- a wrapper next to the call site:

```c
/* src/texture.cpp, #ifdef PS3 only */
static SDL_RWops *ps3_rwfromfile(const char *path, const char *mode = "rb")
{
    char resolved[ACPS3_MAXPATH];
    return SDL_RWFromFile(acps3_resolve_path(path, resolved, (int)sizeof(resolved)), mode);
}
```

and in `loadsurface()` the `IMG_Load(ffile)` fallback became

```c
#ifdef PS3
    SDL_RWops *rw = ps3_rwfromfile(ffile);
    if(rw) s = IMG_Load_RW(rw, 1);      // 1 = SDL closes the RWops
#else
    s = IMG_Load(ffile);
#endif
```

`IMG_Load(path)` *is* `IMG_Load_RW(SDL_RWFromFile(path, "rb"), 1)`, so the decode
path is identical; only the path is absolute now. The `zip://` branch above it is
untouched (it goes through AC's own stream, which is wrapped). The host build
keeps `IMG_Load` verbatim -- the `#else` arm is the old line, character for
character.

This was the only relative-open call site inside a prebuilt library: sound and
music opens go through `openfile()`/`oggstream::open()` -> `stream` -> wrapped
`fopen`, and map/demo/cfg opens go through `findfile()`/`openfile()` the same
way. (`src/main.cpp:1558` still calls `IMG_Load("packages/misc/icon.png")` for
the *window icon*; that one fails harmlessly -- `SDL_SetWindowIcon()` returns
immediately on a NULL surface -- and is outside this wave's files: open item O7.)

### 11.2 The call site: `ps3shot_tick()`

`src/ps3shot.c` gained one function and `src/main.cpp` one line, right after the
present (inside the existing `#ifdef PS3` bracket of the frame loop):

```c
            ps3video_frame_begin();
            gl_drawframe(...);
            ps3video_present();
            ps3shot_tick(getclientmap()[0] != 0);   // <- wave 5
```

`ps3shot_tick(mapready)` (`src/ps3shot.c`) owns everything else, so the engine
file stays clean:

| part | what it does |
|---|---|
| first call | reads `<AC root>/ps3shot.cfg` (`frames N`, `every N`, `dir D`, plus the diagnostic `warm N`), then `ACPS3_SHOT_FRAMES` / `ACPS3_SHOT_DIR` from the environment, which win. Once, with a log line: `[ps3shot] read /dev_hdd0/.../ps3shot.cfg: frames 3, every 1, warm 0, dir screenshots` |
| every frame | one increment and a modulo, plus a heartbeat every 120 frames (`[ps3shot] 120 frame(s) presented, map loaded`) so a log says how far a run got |
| after a map | `ps3shot_capture_numbered(dir, ++index)` for the configured count, one dump per `every` presented frames, then it stops. `frames 0` (no cfg) means off |
| `warm N` | dumps the first N frames *before* a map is up -- the diagnostic for exactly the case in 11.5, off by default |

The interactive `/ps3shot` command is still not registered: it lives in
`src/console.cpp`, which this wave does not own (S1 stays open for the command
only).

`build/config-client.mk` now builds the file: `PS3VIDEO_SRCS := ps3video
ps3shot` (both are plain C at `src/*.c` and share the `ps3video_%.o` rule), so
`build/out/ps3client/obj/ps3video_ps3shot.o` is in the link line.

### 11.3 `scripts/rpcs3-stage-data.sh`

Stages the user's own data next to the client inside the emulated HDD -- the step
the wave-4 recipe did by hand, now one command:

```bash
scripts/rpcs3-stage-data.sh                    # config/ + packages/ + EBOOT.BIN
scripts/rpcs3-stage-data.sh --map ac_desert    # ...and boot into one known map
scripts/rpcs3-stage-data.sh --restore-maps     # undo the map pruning + startup cfg
```

Destination is `<RPCS3>/dev_hdd0/game/ACPS30001/USRDIR` (never inside the repo --
the script refuses that case), source defaults to this checkout's `vendor/AC`
(override with `--src <AC 1.3.0.2 dir>`), and `EBOOT.BIN` comes from
`build/out/ps3client/ac_client.self`.

Two things it learned the hard way:

* **There is no `map` cubescript command in AC 1.3.0.2** (upstream registers
  none), and `--loadmap=<map>` is an argv switch the `.lnk` launcher cannot pass
  to an installed game. The client always loads one official map at startup
  (`rndmapname()`, `src/main.cpp:1206`), so `--map` makes a run reproducible by
  *parking the other 43* `packages/maps/official/*.cgz` in `official.off/` until
  one candidate is left.
* **`dynshadow 0` in `config/autoexec.cfg` is load-bearing** (11.4). The script
  keeps that block up to date (marker comment; `--no-cfg` to skip).

### 11.4 `dynshadow 0`: the preload stall

With the data paths fixed, the first run froze during `init: models` -- the guest
stopped issuing *any* syscall for nine minutes while the audio feeder thread kept
ticking, and the last thing it printed was four

```text
[ps3gl] WARNING: glReadPixels(0x1903,0x1401) unsupported; AC only asks for GL_RGB/GL_UNSIGNED_BYTE
```

`0x1903` is `GL_RED`: that is `vertmodel.h:1024`, i.e. `genshadow()` -- AC
generates dynamic model-shadow textures at preload time
(`preload_playermodels()` -> `genshadows()` -> one model render plus a
`glReadPixels(GL_RED)` per animation frame per model). Turning AC's own
`dynshadow` off (0; default is 40) skips that whole path, and the client then
boots straight through `init: models` -> `init: docs` -> `init: localconnect` ->
`init: mainloop` and loads a map. R11 hands the `GL_RED` readback path itself to
the renderer owner.

### 11.5 The M2 blocker: the first frame desynchronises the RSX FIFO

With 11.1 + 11.4 in place, two runs with the user's data staged went all the way
through the map load. This is the whole client log up to the stop
(`build-ps3-logs/w5b/tty-m2-textures-map-loaded.log`):

```text
init: cfg
init: models
init: docs
init: localconnect
init: mainloop
could not read "private/authprivate.cfg"
resolving hostname packages.cubers.net failed (0.0.0.0)
successfully pinged 0 media servers, 1 failure, 0 disabled
read map packages/maps/official/ac_desert.cgz rev 19 (8 milliseconds)
Desert Village by Arghvark & makkE
loaded textures (262 milliseconds)
loaded mapmodels (297 milliseconds)
loaded mapsounds (650 milliseconds)
game mode is "TDM"
time remaining: 15 minutes
```

20 ms later RPCS3 kills the RSX thread and freezes the emulation
(`build-ps3-logs/w5b/freeze-evidence.txt`):

```text
F 0:01:00.550450 {RSX [0x000101c]} SIG: Thread terminated due to fatal error: Verification failed (object: 0x0)
(in file ...\Emu\RSX\RSXFIFO.cpp:183[:5], in function 'rsx::FIFO::FIFO_control::fetch_u32(uint)')
W 0:01:00.550930 {RSX [0x000101c]} SYS: Emulation has been frozen! ...

Call stack:
0x0000101c (0x0) called
[0000101c] (x)    ?? ?? (0x66616661)      <- "fafa": payload read as a command
[00001020] (x)    call 0x0000000
[00001030] ( )    NV4097_SET_ZCULL_CONTROL0
[00001044] (2)    Texture 0: Offset: 0x0, W: 8, H: 8, Pitch: 8, Depth: 1
...
```

What the evidence says:

* The main thread is **not hung in a library call**: it stops issuing syscalls
  because `cellGcmSet*` writes straight into RSX memory, and it is busy drawing
  (the audio feeder keeps running throughout).
* The RSX parser hits a word it cannot decode (`(x) ?? ??`) *inside* what should
  be a payload, then a `call 0` into uninitialised RSX memory. That is a
  **desynchronised FIFO**, not one bad command: whoever builds the command stream
  advanced the put pointer by an amount the emitted commands do not account for.
* It is not the map: `ac_douze` (5.7 KB) freezes identically
  (`build-ps3-logs/w5b/tty-run5-final.log`).
* It is not the texture data: `loaded textures (262 ms)` covers 100+ uploads
  before the first draw, and the same upload path works in the wave-1 triangle
  sample.
* **No present ever completes**, so `ps3shot_tick()` is never reached (not one
  `[ps3shot]` line, not even the 120-frame heartbeat) and no PNG can be written.
  That is why 11.6 has no picture.

**Resolved in wave 6 (W6-A2):** the desync was the command buffer's own wrap,
and the frames behind it were black for two further reasons. Section 11.9 has
the root causes, the fixes, the PNG evidence and the frame times. The
instrumentation wave 5 asked for (`rsxSetWriteCommandLabel` per batch,
`gcmGetControlRegister()` put/get/ref, segment sizes, an emitter lineage and a
structural validator over the emitted stream) is now in
`src/ps3gl/ps3gl_main.c` (`PS3GL_FIFO_DUMP`, on by default) and is what made
the diagnosis possible: the FIFO report line proves the stream stayed in step
for 10 000 frames.

### 11.6 Evidence inventory (W5-B)

| path | what it shows |
|---|---|
| `build-ps3-logs/w5b/stage-data.txt` | `scripts/rpcs3-stage-data.sh --map ac_desert`: 51 MB staged, 43 maps parked, startup cfg written |
| `build-ps3-logs/w5b/ps3client-build.txt` | `make -f build/Makefile.ps3client all`: ELF + CEX `.self` + fake-signed `.self`, `ps3video_ps3shot.o` in the link |
| `build-ps3-logs/w5b/host-client-build.txt`, `host-smoke.txt` | host client builds; `tools/tests/render_smoke.sh` **RESULT: PASS**, 40 853 distinct colours (the `#ifdef PS3` edit leaves the host path untouched) |
| `build-ps3-logs/w5b/shot-test.txt` | `tools/tests/shot_test.sh`: 47 checks, 0 failures, plus the `-DPS3` syntax check of the new `ps3shot_tick()` |
| `build-ps3-logs/w5b/tty-m2-textures-map-loaded.log` | **the M2 progress:** textures, models, sounds and `ac_desert.cgz` load; main loop reached |
| `build-ps3-logs/w5b/tty-run5-final.log` | the same with `ac_douze` -- the freeze is not map-specific |
| `build-ps3-logs/w5b/rpcs3-frozen-run4.log`, `freeze-evidence.txt` | RPCS3's RSX FIFO dump at the first in-world frame |
| `build-ps3-logs/w5b/shot-run-*.txt` | the six `scripts/rpcs3-shot.sh` attempts, including the `MSYS_NO_PATHCONV` and log-contention failures (11.7) |
| `build-ps3-logs/rpcs3-runs/w5b-shots/` | the collection directory: **empty of PNGs**, because no frame was ever presented |

Two harness fixes came out of those attempts and are in `scripts/rpcs3-shot.sh`:
`MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'` around the launcher call (Git Bash
rewrote `/dev_hdd0/game/ACPS30001` into `C:/Program Files/Git/dev_hdd0/...` and
`rpcs3-run.ps1` refused the target), and `ACPS3_SHOT_EXTRA` to append diagnostic
cfg lines such as `warm 2` without editing the script.

### 11.7 What M2 still needs

**Closed in wave 6 -- see 11.9 for the causes, the fixes and the PNG evidence.**
The list below is kept as the wave-5 statement of the problem.

1. The FIFO desync in 11.5 fixed (or worked around): nothing can be dumped before
   a frame is presented.
2. Then `scripts/rpcs3-stage-data.sh --map ac_desert` and
   `scripts/rpcs3-shot.sh /dev_hdd0/game/ACPS30001 3 900 build-ps3-logs/rpcs3-runs/w5b-shots`;
   the frame lands at `.../USRDIR/screenshots/ps3shot_1.png` and the run collects
   it into the outdir.
3. A quieter emulator: the install is shared with other waves, and three of the
   six attempts were lost to another instance truncating `log/RPCS3.log` /
   `log/TTY.log` or closing our window. A re-run costs ~3 minutes to a map.
4. `warm N` in `ps3shot.cfg` is the diagnostic to use if the frame after a fix is
   still black: it separates "present happened, buffer empty" from "no present".

### 11.8 Open items (W5-B)

| # | Item | Owner |
|---|---|---|
| R11 | **Done (wave 6):** `glReadPixels` waits for the RSX and converts GL_RED/GL_RGB/GL_RGBA/GL_LUMINANCE from one readback path (11.9, defect 3); `dynshadow 0` stays the PS3 default for cost, not for correctness | renderer |
| R12 | **Done (wave 6):** the desync was the 28 KiB command buffer's own wrap; ps3gl now wraps it itself with a measured jump target (11.9.1) | ps3gl / ps3video |
| S1 | `/ps3shot` cubescript command still not registered (`src/console.cpp` is outside this wave's files); `ps3shot.cfg`, the frame-count state machine and the frame-loop hook **are** done (11.2) | console owner |
| S2/S3 | unchanged: `PS3_RSX_GetColorBuffer()` semantics on hardware, and no RSX sync inside `ps3shot` -- both checkable only once a frame is presented | first boot |
| O7 | `src/main.cpp` `IMG_Load("packages/misc/icon.png")` is still a relative open inside SDL2_image (harmless: `SDL_SetWindowIcon(NULL)` returns; the icon is desktop-only) -- same `ps3_rwfromfile()` one-liner if anyone wants the line clean | main.cpp owner |
| O8 | `scripts/rpcs3-stage-data.sh --map` renames maps inside the *emulator's* copy of the user's data (reversible, `--restore-maps`); a launcher that can pass `--loadmap=<map>` would make it unnecessary on hardware | packaging |

### 11.9 M2 closed: what was actually wrong (wave 6, W6-A2)

Owner: W6-A2. Files changed: `src/ps3gl/**`, `src/ps3video.c`, this section.
Everything below was measured on the user's RPCS3 (`--no-gui`, Vulkan, LLVM JIT)
with `scripts/rpcs3-stage-data.sh --map ac_desert` and
`scripts/rpcs3-shot.sh /dev_hdd0/game/ACPS30001 5 380 ...`, i.e. the same
harness as wave 5. Four independent defects sat between the client and a
picture; each one hid the next, which is why one fix "did nothing".

**1. R12: the command buffer wrapped under the renderer's feet.** The context
ps3gl runs on is SDL_PSL1GHT's (a second `rsxInit()` is `CELL_ENOMEM`), and its
command buffer is **7168 words / 28 KiB** -- not the 1 MiB both reference ports
allocate. AC's first in-world frame emits ~300 000 words of commands, so the
writer reached `end` dozens of times per frame and librsx reacted by calling
libgcm's wrap callback, which advances the FIFO behind ps3gl's back: the RSX
then parses words the renderer never meant as commands, which is exactly the
`?? ?? (0x66616661)` + `call 0x0` + `Verification failed (object: 0x0)` of
11.5. The fix is `ps3gl_fifo_wrap()` (`src/ps3gl/ps3gl_main.c`), the same
sequence librsx's `rsxResetCommandBuffer` performs, with the target measured
instead of hard-coded:

```text
publish (rsxFlushBuffer) -> wait get == put        (RSX idle, nothing in flight)
rsxSetJumpCommand(ctx, base)                       (one word: 0x20000000|base)
ctrl->put = base                                   (the wrap signal)
wait get == base                                   (RSX is at the start again)
ctx->current = ctx->begin                          (writer follows it)
```

`ps3gl_fifo_guard()` runs it before any group that would not fit, so
`current` never reaches `end` and that callback can no longer fire. The target
is `base`, **byte 4096**, measured at init with `rsxAddressToOffset(ctx->begin)`:
`put`/`get`/`ref` are byte offsets in the FIFO while `begin`/`current`/`end` are
word pointers, and an earlier attempt here mixed the two (it computed 4792
"words" for a buffer that starts at 4096 *bytes*) and jumped into the middle of
the stream. The init line now prints the units explicitly:
`command buffer: 7167 words (27 KiB) at FIFO byte 4096, 232 words used at init`.

**2. The viewport scale/offset were the identity**, so a 1280x720 frame mapped
into the two pixels around the origin. `rsxSetViewport()`'s `scale`/`offset`
arrays are the clip-space-to-window-space matrix, not decoration; both
references pass real values (`ps3gl-xash/ps3gl_states.c:480-500`,
`halo-ps3-port/src/ps3_gpu.c:674-682`). `ps3gl_states.c` now computes
`scale = {w/2, -h/2, 0.5, 0}`, `offset = {x+w/2, y+h/2, 0.5, 0}` and clamps the
hardware rect. With R12 fixed but this in place every batch executed and every
triangle landed off-surface: a black screen with a perfectly healthy FIFO.

**3. `PS3_RSX_GetColorBuffer()` handed out RSX-local memory.** The colour
buffers live in GDDR3, and nothing pulls the rendered pixels back where the PPU
can read them: on hardware that is a coherence hazard, and on RPCS3 the surface
lives in the host GPU until a transfer or flip asks for it. So
`glReadPixels()` -- and therefore `ps3shot` -- read a buffer the RSX had never
written, which is why the first PNGs were uniformly black even after the
renderer started working. `src/ps3video.c` now keeps a staging buffer in main
memory that is mapped into RSX I/O space with `gcmMapMainMemory()` (plain
`memalign` memory is not RSX-addressable: `gcmAddressToOffset()` fails on it,
which is what the first attempt at this fix tripped over) and copies the
presented frame into it once per frame with
`rsxSetTransferImage(GCM_TRANSFER_LOCAL_TO_MAIN, ...)`, fenced by a
`ps3gl_wait_idle()` label. `glReadPixels` then reads ordinary main memory, so
GL_RED/GL_RGB/GL_RGBA all share one correct path (R11's readback is the same
call).

Two smaller things surfaced while closing this and are fixed in the same files:
the "unregistered texenv" NOTE was gated on a *per-frame* counter, so it printed
one line per batch -- 788 MB of `TTY.log` in ten minutes, which starved the
emulator and cost ~48 ms per frame; it is now a sticky counter capped at eight
lines. And `src/ps3gl/host/rsx/rsx.h`'s `rsxMemalign()` wrote its bookkeeping
word one word before the block, which ASan reports as a heap-buffer-overflow and
which made the host test exit through a corrupted stdout buffer (rc 127, no
summary line) even when all 106 checks passed.

**Evidence** (all under `build-ps3-logs/w6a2/`):

| file | what it shows |
|---|---|
| `glshim_test.txt` | `sh tools/tests/glshim_test.sh`: **106 checks, 0 failure(s)**, exit 0 |
| `asan-wsl.txt` | the same test under `ASAN=1 CC=gcc CXX=g++` in WSL: **106 checks, 0 failure(s)**, no ASan report |
| `ps3client-build-final.txt` | `make -f build/Makefile.ps3client all`: ELF + CEX `.self` + fake-signed `.self` |
| `stage-data.txt` | `scripts/rpcs3-stage-data.sh --map ac_desert`, 51 MB staged, new `EBOOT.BIN` (md5 compared) |
| `shot-run-final.txt` | `scripts/rpcs3-shot.sh ... 5 380 ...`: `[ps3shot] wrote ... ps3shot_1..5.png`, no RSX thread death, no `Verification failed` |
| `tty-excerpt.txt` | the whole run's landmarks: programs (`mvp=yes`), `extensions: ARB_fragment_program advertised (water on)`, frame-1 raster state, per-frame FIFO report (`0 bad`, `put == get`), wraps, `[ps3perf]` |
| `png-verify.txt` | `verify_png.py` on three of the frames: **1280x720, 373 distinct colours, mean luminance 64/255, 0.5-0.7 % black -- PASS (rendered scene)** |
| `rpcs3-runs/w6a2-shots/ps3shot_1..5.png` | the frames themselves (ac_desert, 1280x720, 1.2-1.4 MB each) |
| `ps3perf.txt` | `[ps3perf] 120 frames: frame avg 16.67 ms (60.0 fps), draw avg 2.0-2.1 ms` |
| `shot-run-1.txt` .. `shot-run-5.txt` | the five debugging runs, in order, including the 788 MB log runaway and the two readback attempts |

**Frame accounting** on the final run (from `tty-excerpt.txt`): 1 400-1 800
batches per in-world frame, `est 31-43 words/batch`, 7-11 flushes and 2-4 wraps
per frame, peak 2.2-3.9 k of 7167 words, `0 bad`, and `put == get` at every
frame boundary (the RSX finished everything). 60 fps under RPCS3 is
vsync-capped, so the interesting number is `draw avg 2.0-2.1 ms` of the
16.7 ms budget; before the texenv NOTE fix the same frame cost 50-54 ms.

**What is still open** (not blocking M2):

* Water reflections are now enabled (`[ps3] water gate: reflect 1 refract 0
  (GL_ARB_fragment_program: yes)`) and have not been looked at yet: the
  reflection pass costs a `glCopyTexSubImage2D` per frame, which is now a
  local-to-main transfer of the whole colour buffer. `reflectsize 6`,
  `waterrefract 0` and `MHF_DISABLEWATERREFLECT` are the knobs if it is too
  expensive on hardware.
* 373 distinct colours is a scene, but it is AC drawn with the `modulate`
  fallback for every batch: AC's world pass uses a texenv combination the
  registry does not cover (`sig0=00000000aa42c1a1`, printed once per run now), so
  TMU1 (the lightmap) is dropped and the overbright pass is not the registered
  one. That is a *visual* gap (flat lighting), not a pipeline failure, and it is
  the next shader job -- the signature is in the log to author it from.
* The command buffer is still SDL's 28 KiB, so a 60 fps frame wraps it 2-4
  times; each wrap is two full RSX idle waits. A 1 MiB buffer
  (`gcmSetDefaultCommandBufferAndSegmentWordSize()` before `SDL_Init`, or
  `rsxSetupContextData()` on a mapped buffer) would remove them, but the buffer
  is created before `ps3video_init()` runs, so that change belongs to whoever
  owns the `SDL_Init(SDL_INIT_VIDEO)` call in `src/main.cpp`.

## 12. Render polish, memory cap and frame budget (wave 6)

Owner: W6-C. Files changed: `src/rendergl.cpp`, `src/rendermodel.cpp`, plus the
`LARGEST_FACTOR` cap in `src/world.h` and the log line in `src/world.cpp` (the
memory decision of 12.5 lives there and nowhere else -- no other wave owns those
two files), and this section. The rest of the renderer (`rendercubes.cpp`,
`renderhud.cpp`, `rendertext.cpp`, `renderparticles.cpp`, `shadow.cpp`,
`menus.cpp`, `scoreboard.cpp`) was audited against ps3gl's implemented entry
points and needed no change (12.6). `src/ps3gl/**`, `src/ps3video.*`,
`src/main.cpp`, `build/**` and the other docs belong to other waves and were only
read.

Wave-6 caveat, stated once and assumed below: R12 (the first-frame RSX FIFO
desync, 11.5) was still open while this was written, so **no number in this
section comes from a presented PS3 frame**. Everything is either a static
consequence of a ps3gl implementation detail (with the file and line that shows
it), a host measurement, or the ps3gl host-null build. Where a console number is
missing it says so and says how to take it.

### 12.1 `dynshadow` now defaults to 0 on PS3 (R11 made safe)

`genshadow()` (`vertmodel.h`) builds each model's shadow blob by rendering the
model and reading the result back with `glReadPixels(GL_RED)`. ps3gl implements
`glReadPixels` for exactly one format pair and it is not that one
(`ps3gl_glapi.c`, the `format != GL_RGB || type != GL_UNSIGNED_BYTE` early
return): the only readback source is `PS3_RSX_GetColorBuffer()`, which is
A8R8G8B8. So the call logs a warning, returns without writing, and AC keeps an
uninitialised shadow texture -- which is what stalled `init: models` in wave 5
(11.4).

Rather than leave that to a hand-written `dynshadow 0` in a staged
`autoexec.cfg`, the default moved into the source:

```c
/* src/rendermodel.cpp, VARP(dynshadow) */
#ifdef PS3
VARP(dynshadow, 0, 0, 100);
#else
VARP(dynshadow, 0, 40, 100);
#endif
```

The variable itself is unchanged (still persistent, still 0..100), so
`dynshadow 40` in a config file re-enables the old behaviour the day ps3gl grows a
`GL_RED` (or any single-channel) readback, and the host build keeps the upstream
default of 40 exactly.

### 12.2 No per-frame depth readback on PS3 (`readdepth`)

`gl_drawframe()` calls `readdepth(w, h, worldpos)` every frame to find the
crosshair's 3D target: `glReadPixels(w/2, h/2, 1, 1, GL_DEPTH_COMPONENT,
GL_FLOAT, ...)`, then unprojects that depth through the inverse MVP. ps3gl answers
`GL_DEPTH_COMPONENT` with the same unsupported-format warning as 12.1 -- but this
call is in the *frame loop*, so the cost was one TTY write per frame plus
`cursordepth` frozen at its initial `0.9`. Everything built on `worldpos`
(`weapon.cpp:377`, `weapon.cpp:1048`, `world.cpp:185`, `clientgame.cpp:685`)
would therefore have aimed 0.9 world units in front of the camera, on the PPU, in
the middle of the frame budget.

The PS3 path now derives the target from the view ray:

```c
/* src/rendergl.cpp, readdepth() */
#ifdef PS3
    (void)w; (void)h;
    pos = vec(camdir).mul(float(farplane)).add(camera1->o);
    intersectgeometry(camera1->o, pos);
#else
    glReadPixels(...);                     /* unchanged */
#endif
```

`camdir` is the unit view direction that `readmatrices()` already reads back from
the modelview matrix, and `intersectgeometry()` (`weapon.cpp:435`) shortens the
segment to the first map surface -- the same point the depth readback produced,
and exactly the replacement the comment above `readdepth()` in upstream AC
recommends for drivers that break `glReadPixels()`. The host path is the original
line, character for character, so `render_smoke.sh` keeps exercising it.

### 12.3 Water reflection: the engine gate is right, ps3gl starves it

AC's rule (`rendergl.cpp`, `gl_checkextensions()`) is "no
`GL_ARB_fragment_program` -> `waterreflect = waterrefract = 0`". ps3gl's rule
(`ps3gl_states_init()`) is "advertise it only when all four water fragment
programs loaded", which is the right conservatism now that
`ac_fp_interp_const*` / `ac_fp_interp_refl*` are real blobs and not stubs.

**The two rules never meet**, because of init order in `ps3gl_main.c`:
`ps3gl_states_init()` -- which builds the extension string once, with `strncat` --
is called at line 126, `ps3gl_shaders_init()` at line 130. When the string is
built the program slots are all NULL, so `ps3gl_shaders_water_ready()` is false
and `GL_ARB_fragment_program` is never in `GL_EXTENSIONS`, on hardware as much as
in the host-null build. Evidence, from `tools/tests/bin/glshim_test.exe` (ps3gl
host-null, same init sequence):

```text
[ps3gl] extensions: no ARB_fragment_program (water stays off)
...
[ps3gl] shaders: 13 program slots, 9 texenv combos registered
[ps3gl] overbright: CPU fold (program missing); water programs: loaded
```

The order is the whole finding: the string is decided first, the programs load
afterwards, and the report line then confirms the water programs *are* loaded.
Effect today: water stays off on PS3 even in maps that have it -- a visual gap but
a safe one (no wrong-program fallback). The fix is one line in `ps3gl_main.c`
(call `ps3gl_states_init()` after `ps3gl_shaders_init()`, or refresh the string at
the end of `ps3gl_shaders_init()`); it belongs to the ps3gl owner and is R13
below.

Engine side, so that a console log can tell the two cases apart without `/glext`,
the decision is now printed once at startup (PS3 only, `acps3_log()` -> PPU TTY,
no stdio):

```text
[ps3] water gate: reflect 0 refract 0 (GL_ARB_fragment_program: no)
```

With R13 fixed the same line should read `reflect 1 refract 0 ...: yes`, and the
reflection appears only if the draw path below also works.

**Fixed in wave 6 (W6-A2):** `ps3gl_shaders_init()` now runs before
`ps3gl_states_init()` in `ps3gl_init()` (R13), and
`ps3gl_shaders_water_ready()` requires more than a loaded blob: each water
program must also have its microcode resident and its `env0` (and, for the two
two-TMU variants, `env1`) uniform resolved, because those are the constants
AC's interpolants run on -- a build without Cg reflection (the host mirror
answers NULL for every constant name) would otherwise claim water support and
render a black mirror. On RPCS3 the console now reports

```text
[ps3gl] extensions: ARB_fragment_program advertised (water on)
[ps3] water gate: reflect 1 refract 0 (GL_ARB_fragment_program: yes)
```

and in the host-null test the string still omits it, which is why
`glshim_test.c`'s "does not advertise ARB_fragment_program" check keeps
passing. The reflection pass itself has not been evaluated yet -- see 11.9's
open items.

When it *is* enabled, the per-frame cost is not the fragment program, it is
`drawreflection()`: a second full `render_world()` pass at `reflectsize`
(8 -> 256x256) plus `glCopyTexSubImage2D()`, which in ps3gl is
`ps3gl_flush_imm()` + `ps3gl_wait_idle()` + a 256 KB copy out of the colour buffer
+ `content_dirty = 1`, i.e. an RSX round trip and a texture re-upload every frame
(`ps3gl_textures.c:529`). The knobs are AC variables, no code needed:
`reflectsize` (6 or 7 quarters/halves the copy), `waterrefract 0` (the default),
`watersubdiv` (`water.cpp`), and the map flag `MHF_DISABLEWATERREFLECT`. Take the
12.4 budget before and after.

**Fog** (W8-S1 — resolved; the paragraph this replaces said "applied none of
it"): AC sets `GL_FOG` mode/density once (`gl_init()`) and start/end/colour every
frame in `gl_drawframe()` from the map's `fog`/`fogcolour`, plus the underwater
variant. That is now a real RSX path: `q3_vp.vcg` writes the eye distance (the
clip-space `w`, which *is* `-z_eye`) plus the fog colour and parameters into
`TEXCOORD2`/`TEXCOORD3`, and every world/entity fragment program lerps to the fog
colour by the `GL_LINEAR` factor. Mechanism, the constant-upload trap that the
first attempt fell into, and the two passes still unfogged are in §6.5.

Two practical notes for anyone measuring it:

* the official maps pin `fog 1024` from their **embedded** map config
  (`MHF_AUTOMAPCONFIG`), applied at map load, so `autoexec.cfg` cannot override
  it — use the `ps3glfogprobe 1` diagnostic in `src/rendergl.cpp`, which forces
  `fog 64` and a green fog colour from inside the frame;
* at `fog 1024` the ramp starts at 136 world units, so an indoor view has a fog
  factor of exactly 0 and looks identical with and without the fog path. Judge it
  on an outdoor view with a long sightline, not on a corridor.

### 12.4 Frame-time budget (PS3 only)

The instrumentation is in `rendergl.cpp`, at the end of `gl_drawframe()` (with its
matching `acps3_microseconds()` at the top), so it covers the whole draw call
including the HUD pass:

```text
[ps3perf] 120 frames: frame avg 33.45 ms (29.9 fps, min 28 max 61), draw avg 9.87 ms (max 14.20)
```

* `frame` -- wall time between two `gl_drawframe()` calls, i.e. main.cpp's
  `elapsed` (network, sound, physics and the loop's own pacing included).
* `draw` -- PPU time inside `gl_drawframe()`, from `acps3_microseconds()` (PPU
  timebase, one `mftb`, no syscall). An RSX queues its draws, so this is command
  building; `frame - draw` is vsync and RSX drain.
* One line per `PS3PERF_FRAMES` (120) frames, i.e. about every 2 s at 60 fps,
  through `acps3_log()` -> LV2 TTY and the log file. One `write()`, no stdio lock.
* Off switch: `-DPS3_FRAMESTATS=0` in `build/config-client.mk` (W6-B's file), or
  the `#ifndef PS3_FRAMESTATS` default in the source. Compiled out entirely
  otherwise; the host build never sees the block (`#ifdef PS3` comes first).

**Measurement status: not taken.** A number needs a presented frame, and R12
(11.5) was still open while this was written, so `ps3shot` and this line have
nothing to run on yet. (The client does build and link with it -- see 12.8. Two
earlier attempts during the wave failed in other waves' in-flight files, which is
why the log line was never reached on the console.) Procedure once the client
renders:

```text
scripts/rpcs3-stage-data.sh --map ac_desert
scripts/rpcs3-shot.sh /dev_hdd0/game/ACPS30001 3 900 build-ps3-logs/rpcs3-runs/w6c-shots
grep ps3perf log/TTY.log            # inside the RPCS3 install
```

For a reflection on/off comparison add `waterreflect 0` / `reflectsize 6` through
`ACPS3_SHOT_EXTRA` (S1: the `/ps3shot` command itself is still unregistered).

What *was* measured, on the host, is that the renderer still produces a full frame
with both changes in place -- a correctness number, not a perf one:
`tools/tests/render_smoke.sh` -> `RESULT: PASS`, 1024x768, 1 181 028 bytes,
**52 319 distinct colours** (map `ac_desert`; a second run of the same assertions
gave 22 630, the shot is taken at the first presented frame and the spawn view
differs); the same script with `-m ac_aqueous` (a water map) -> PASS, 840 252
bytes, 19 384 colours, so the water path draws on a reference GL. Neither says
anything about RSX speed.

### 12.5 `LARGEST_FACTOR`: cap at 9 for the PS3 build

porting-map.md 11 left this as an open decision ("sfactor <= 9 is realistic;
capping is a decision, not a finding"). Decision: **`LARGEST_FACTOR` is 9 in the
PS3 build, 11 everywhere else.**

The arithmetic, straight from `setupworld()` (`world.cpp:659`): `mipsize =
cubicsize*134/100` cubes of `sizeof(sqr) == 16`, and `cubicsize = (1<<factor)^2`:

| factor | cubes | `sqr` array | note |
|---|---|---|---|
| 7 | 128² | 343 KiB | 5 official maps |
| 8 | 256² | 1.34 MiB | 36 official maps |
| 9 | 512² | 5.36 MiB | 3 official maps |
| 10 | 1024² | 21.4 MiB | no official map |
| 11 | 2048² | **85.8 MiB** | no official map; matches T01's ">= 85 MiB" |

Census of the shipped maps (headers read out of
`vendor/AC/packages/maps/official/*.cgz`): **44 maps, max `sfactor` = 9** --
`ac_depot`, `ac_industrial`, `ac_venison` at 9, 36 at 8, 5 at 7. A cap of 9
therefore changes nothing for any official map. 10 (21.4 MiB) would still be
affordable, but 11 is a single 85.8 MiB allocation next to the 32 MiB vertex ring,
the reflect/minimap textures, the texture cache and the RSX host buffer inside a
256 MiB XDR budget -- and with `-fno-exceptions` in the build a failed `new` is an
abort, not a slow path. 9 is the conservative line T01 asked for and it keeps AC's
own "don't enlarge over 10 in MP" behaviour (`clients2c.cpp:882`).

Mechanically the cap is all existing code: `worldio.cpp:985` rejects a file with
`sfactor > LARGEST_FACTOR` ("illegal map size"), and `empty_world()`
(`world.cpp:706`) clamps `newmap`/`mapenlarge`/`mapshrink` to it. A hand-edited or
custom 1024²/2048² map becomes a clean load error instead of an 85 MiB allocation.

**Implemented** in two files outside this wave's renderer list -- `src/world.h` and
`src/world.cpp`, which no other wave touches and which are where the define and
the allocation actually live:

```c
/* src/world.h */
#ifdef PS3
#define LARGEST_FACTOR 9                // 10 is already insane; see 12.5
#else
#define LARGEST_FACTOR 11               // 10 is already insane
#endif

/* src/world.cpp, setupworld(), after the allocation and the wmip fill */
#ifdef PS3
    acps3_log("[ps3] world: sfactor %d, %d cubes + mips, %.2f MiB sqr array (cap %d)\n",
        sfactor, mipsize, mipsize * sizeof(sqr) / (1024.0 * 1024.0), LARGEST_FACTOR);
#endif
```

Evidence that both builds compile the branch they should (preprocessed
`src/world.cpp`, so this is the value the compiler saw, not the source):

```text
g++ (host):       if(factor>11) factor = 11;
ppu-g++ -DPS3:    if(factor>9)  factor =  9;      sqr *wmip[9*2];
```

and the startup line it produces on the console is one per map load, e.g. for an
8-factor map `[ps3] world: sfactor 8, 87818 cubes + mips, 1.34 MiB sqr array (cap 9)`.

Two side effects, both harmless: `entitystats_s.pickupdistance[LARGEST_FACTOR+1]`
(a single global struct) and `wmip[LARGEST_FACTOR*2]` shrink by bytes, and the
`loopi(LARGEST_FACTOR+1)` format-string loops in `tools.cpp`/`entities.cpp` get
shorter. **It is not a protocol constant**: `entitystats` is the only
`LARGEST_FACTOR`-sized structure that is filled from a map, and it never crosses
the wire -- `rateentitystats()` is `#if 0` in `tools.cpp:335`, and the reader in
`calcentitystats()` clamps (`if(r > LARGEST_FACTOR) r = LARGEST_FACTOR`), so a
desktop server and a PS3 client stay compatible.

**Host side**: the `#else` keeps 11, so nothing a desktop user can load changed --
`render_smoke.sh` (which loads an official map out of `vendor/AC/packages`) still
passes, and a factor-10/11 file is still accepted there by construction. What was
*not* exercised is an actual 1024²/2048² map load: no package ships one and
building one needs the editor, so the console-side rejection
(`worldio.cpp:985` -> "illegal map size") is a code read, not a run. If someone
does craft one, `[ps3] world:` in the TTY says whether `setupworld()` ever ran.

### 12.6 HUD, text, particles and the rest: audited, nothing to fix

The 114 GL entry points ps3gl defines cover every call these nine files make.
Cross-check (`gl*` symbols used in `rendergl`, `rendercubes`, `renderhud`,
`rendertext`, `renderparticles`, `rendermodel`, `shadow`, `menus`, `scoreboard`
minus the definitions in `src/ps3gl/*.c`) leaves only the ARB/EXT aliases AC
resolves through `getprocaddress()` -> `ps3gl_GetProcAddress()`:
`glActiveTextureARB`, `glClientActiveTextureARB`, `glMultiTexCoord2fARB`,
`glMultiTexCoord3fARB`, `glMultiDrawArraysEXT`, `glMultiDrawElementsEXT`,
`glDrawRangeElementsEXT`, `glActiveStencilFaceEXT`, `glStencilOpSeparateATI`,
`glStencilFuncSeparateATI`. The ps3gl host-null test checks that all ten probes
resolve ("all 10 extension entry points resolve through ps3gl_GetProcAddress"), so
no `hasMT`/`hasMDA` fallback and no NULL call site. Per group:

| group | what it uses | ps3gl side | engine change |
|---|---|---|---|
| HUD (`renderhud.cpp`) | `glOrtho` + matrix stack, `glBegin(GL_QUADS/TRIANGLE_STRIP)`, `glBlendFunc`, `glLineWidth`, `glColor4[ub/f]` | all implemented; `glLineWidth` is tracked (RSX line width is 1) | none |
| text (`rendertext.cpp`) | `glBindTexture` + quads from the font atlas (an ordinary RGBA `Texture`) | implemented | none |
| particles (`renderparticles.cpp`) | client arrays + `glDrawElements`, 2 TMUs (`glActiveTexture_`/`glClientActiveTexture_`), one `GL_ALPHA` texture (`createexpmodtex()`) | `GL_ALPHA` is accepted by the texture converter (`ps3gl_textures.c:339`), and the `ac.particle_pair` texenv signature is registered and tested | none |
| cubes (`rendercubes.cpp`) | client arrays + `glMultiDrawArrays_`, `glColorMask` | implemented (`hasMDA` set) | none |
| models (`rendermodel.cpp`) | display lists (`mdldlist`), batches, `glDepthFunc`/`glColorMask` | implemented (list replay tested) | 12.1 only |
| shadow volumes (`shadow.cpp`) | two-pass `glCullFace` + `glStencilOp`/`glStencilFunc` + `GL_EXT_stencil_wrap`; `hasST2`/`hasSTS` deliberately unadvertised | implemented and routed to RSX | none -- but the path never runs on PS3, see V4 |
| menus / scoreboard | `rendertext` + a few quads | inherited | none |

`GL_ALPHA` deserves one caveat: the RSX texture converter has no alpha-only
format, so `createexpmodtex()`'s blob becomes (v,v,v,v) where desktop GL gives
(0,0,0,v). AC only consumes its *alpha* (`setuptmu(1,"P * Ta x 4")`), so the
explosion modulation is unaffected; an effect that read its RGB would not be.

### 12.7 Remaining visual differences vs desktop GL

| # | difference | cause | engine-side? |
|---|---|---|---|
| V1 | no water reflection/refraction | `GL_ARB_fragment_program` never advertised (12.3, R13) | no -- ps3gl init order |
| V2 | no aerial perspective (fog fade) | ps3gl tracks `GL_FOG` and applies nothing (12.3) | no -- needs a fog uniform in the FPs |
| V3 | no dynamic model shadows | `dynshadow` 0 on PS3 (12.1, R11) | yes, done; reversible with `dynshadow 40` once a `GL_RED` readback exists |
| V4 | no stencil shadows | `stencilbits` stays 0 on PS3, so `gl_drawframe()`'s `stencilbits >= 8` never passes, although the GCM surface is `ZETA_Z24S8` (`ps3video.c:155`) and ps3gl routes the stencil state; AC would take its two-pass cull-face path | one line in `src/main.cpp` (`#ifdef PS3`: `stencilbits = 8; hasstencil = true;` after window creation) -- main.cpp owner |
| V5 | overbright highlights clip earlier | CPU fold while `ac_fp_overbright`'s `scale` constant is unresolved (R1); the host-null build still reports the fold | ps3gl |
| V6 | fog colour as the horizon, far-plane pop | same as V2 | no |

### 12.8 Verification (what was run)

```text
scripts/host-client-build.sh --no-deps
    g++ 13.3.0, build/out/hostclient/ac_client; no warnings from the changed files

tools/tests/render_smoke.sh                        (ac_desert)
    RESULT: PASS   1024x768, 1 181 028 B, 52 319 distinct colours, llvmpipe
    (the colour count varies run to run -- 52 319 / 22 630 / 16 777 over three
    runs -- because the shot is the first presented frame and the spawn view
    differs; the assertions are on "is it a real map frame", not on the count)
tools/tests/render_smoke.sh --no-build -m ac_aqueous
    RESULT: PASS   1024x768,   840 252 B, 19 384 distinct colours

make -f build/Makefile.ps3client  build/out/ps3client/obj/client_{rendergl,
    rendermodel,rendercubes,renderhud,rendertext,renderparticles,shadow,menus,
    scoreboard}.o
    all nine compile clean under -DPS3 (ppu-g++ 13.2); no warnings from them

make -f build/Makefile.ps3client            (full, default flags)
    links and signs (with the 12.5 cap): ac_client.elf 6 409 944 B,
    ac_client.sprx.elf, ac_client.self 1 716 336 B,
    ac_client.fake.self 6 412 376 B

preprocessed src/world.cpp, both toolchains
    host:      if(factor>11) factor = 11;
    -DPS3:     if(factor>9)  factor =  9;    sqr *wmip[9*2];
    (the cap is in the binary, not just in the source -- 12.5)

CC=gcc CXX=g++ sh tools/tests/glshim_test.sh       (ps3gl host-null)
    compiles; the extension-string and water-program report lines are quoted in
    12.3. NOTE: the script's own "header/definition completeness" python step
    dies with UnicodeDecodeError on this checkout (it decodes src/ps3gl/*.h as
    UTF-8 and hits a 0xa7 byte); the compiled test binary runs clean. Test owner.
```

Not run, and why: an RPCS3 `ps3shot` PNG comparison (nothing to compare: R12
means no presented frame) and the `ps3perf` line (needs that same frame). Both are
one command away once M2 closes; the scripts are named in 12.4.

### 12.9 Open items handed back (wave 6)

| # | Item | Owner |
|---|---|---|
| R13 | `ps3gl_states_init()` builds `GL_EXTENSIONS` before `ps3gl_shaders_init()` loads the water programs (`ps3gl_main.c:126` vs `:130`), so `GL_ARB_fragment_program` is never advertised and AC keeps water off (12.3) | ps3gl (W6-A) |
| R11 | still open: a `GL_RED`/single-channel readback for `genshadow()`, after which `dynshadow` can default back to 40 (12.1) | ps3gl (W6-A) |
| V4 | `stencilbits`/`hasstencil` on PS3: the surface has Z24S8, the engine never enables it, so `stencilshadow` is dead code on the console (12.7) | main.cpp owner |
| X1 | the *quiet* client build cannot compile: `src/server.cpp` calls `acps3_debugputval()` under plain `#ifdef PS3` while `src/tools.h:1093` declares it only under `ACPS3_THREAD_DEBUG`, which `config-client.mk` adds only while `PS3_CLIENT_BRINGUP_DEBUG=1` (its own comment says so). The default build links; a release build with the diagnostics off (or a link against the quiet objects) fails on `server.cpp`. Fix: guard the four call sites or move the two declarations out of the `#ifdef` | build / server owner |
| X2 | `tools/tests/glshim_test.sh`'s python completeness step is not charset-safe (12.8) | test owner |


## 13. Lighting, water and the command FIFO (wave 7, W7-A/W7-A2)

Owner: W7-A2 (finishing W7-A, whose session died before the decisive RPCS3
test).  Files touched: `src/ps3gl/ps3gl_shaders.c` (registry + signature),
`src/ps3gl/ps3gl_textures.c` (`glCopyTexSubImage2D`), `src/ps3gl/ps3gl.h`,
`src/ps3gl/ps3gl_glapi.c` (`ps3gl_get_color_region`), `src/ps3video.c/.h`
(guarded FIFO request, region readback), `src/main.cpp` (one call site),
`tools/tests/glshim_test.*`, and this section.  Everything below is measured on
this machine's RPCS3 0.0.43 (`--no-gui`, Vulkan) with
`scripts/rpcs3-stage-data.sh --map ac_desert` +
`scripts/rpcs3-shot.sh /dev_hdd0/game/ACPS30001 5 380 ...`; every claim that is
not a console measurement says so.

### 13.1 Root cause: the texenv signature had a history

The world pass was drawn with `modulate` instead of AC's overbright program, so
the map had no per-vertex lighting contribution and no `x 2` -- the "flat,
unlit-looking" picture of 11.9.  The signature printed once per run was
`sig0=00000000aa42c1a1`, which is

```text
TMU0 rgb   MODULATE arg0 TEXTURE  arg1 PREVIOUS  arg2 PRIMARY   RGB_SCALE 2
TMU0 alpha MODULATE(TEX, PREV, CONST) SRC_ALPHA x1        (the INITTMU default)
```

against the registry row for `rendergl.cpp:754 setuptmu(0,"T * P x 2")`, which is
the same picture with `arg2 = CONSTANT/SRC_COLOR` (`0xaa428121`).  The only
difference is **an argument MODULATE never reads**, and it was not AC's fault
that it differed: `texture.cpp:parsetmufunc()` writes only the sources and
operands its `setuptmu()` string names, so `Arg2` keeps whatever the previous
call left there.  `water.cpp:167` (`"T , K @ Ca"`) leaves `PRIMARY/SRC_ALPHA` in
it, and the world pass that follows inherits it.  The signature was therefore a
function of *which pass ran before it* -- the registry could never match
reliably, and one water frame was enough to poison every later world batch.

**Fix** (`ps3gl_shaders.c`): the signature is now canonical.
`canonicalise_func()` walks the combine's real arity -- `REPLACE` reads `Arg0`,
`MODULATE/ADD/SUBTRACT/DOT3` read `Arg0..Arg1`, `INTERPOLATE` reads all three --
and pads every argument beyond it with the neutral
`(CONSTANT, SRC_COLOR)` / `(CONSTANT, SRC_ALPHA)` pair the registry rows use.
Same GL program picture, history-independent signature.  The two particle rows
that had encoded the *old* (history-dependent) spelling are re-signed to match,
and `ps3gl_shader_key()` now reports **every distinct signature pair once** with
the program it resolved to, so a fallback can never be silent again (the old
NOTE also only fired on `texenv_unknown == 0`, a counter `ps3gl_apply_shader()`
only bumped when the *selected* program had no blob -- i.e. never for a
fallback).  `ps3gl.stats.texenv_unknown` is now incremented where the fallback is
decided, so "no fallbacks" is measurable instead of assumed.

What the console prints now, from the run in 13.5:

```text
[ps3gl] texenv sig0=00000000aa420121 sig1=0000000000000000 -> modulate
[ps3gl] texenv sig0=00000000aa428121 sig1=0000000000000000 -> overbright2x
[ps3gl] texenv sig0=00000000ba6241c3 sig1=0000000000000000 -> interp_refl_t0
```

Three distinct signatures in the whole run, all three *registered*, zero
`UNREGISTERED` lines in 8.5 MB of TTY (the tree before the fix printed
`aa42c1a1 ... (UNREGISTERED: drawing with modulate)`).  `aa420121` is the plain
`T * P` pass (models/HUD), `aa428121` is the world's `T * P x 2`, `ba6241c3` is
water's `"T , K @ Ca"`.

### 13.2 The texel-order "fix" was a regression: measured, reverted

W7-A also added `ps3gl_pack_texel()` (`0xAARRGGBB`, bytes A,R,G,B) and used it in
`convert_level()`, on the theory that an RSX A8R8G8B8 *surface* wants that byte
order while the vertex path's `ps3gl_pack_color_ub()` (bytes R,G,B,A) does not.
The reasoning is plausible and the measurement says it is wrong.  Same tree,
same staging, one line apart, `every 1`, 5 frames:

| upload order | ps3shot_1 | colours | mean luminance | pure black |
|---|---|---|---|---|
| `ps3gl_pack_texel` (A,R,G,B) | 17 010 B | 1 | 1.21/255 | 98.82 % |
| `ps3gl_pack_color_ub` (R,G,B,A) | 1 312 508 B | 505 | 71.49/255 | 2.57 % |

So the "texel order" build presents a black world (`verify_png.py`: FAIL, "no
scene"), and the shipping order renders `ac_desert` at 60 fps.  The helper is
gone, `glshim_test.c` now pins the order that renders (and says why), and the
`convert_level()` call site carries a comment so it is not "improved" again
without a present-frame check.  Whatever the format/remap combination really is
on hardware, it is not a byte permutation to be guessed: the console answers the
question loudly.

### 13.3 The FIFO request is guarded, because RPCS3 faults inside it

`gcmInitBody()` ignores the command-buffer size its caller passes and allocates
gcm's *default*: the renderer prints `command buffer: 7167 words (27 KiB)`
although SDL passes 0x10000 bytes to `rsxInit()`.  The only lever over that
default is `gcmSetDefaultCommandBufferAndSegmentWordSize()`, called before the
context is created -- and that import is what killed W7-B's relinked client with
`Access violation reading location 0x4`.

Two standalone probes (`build-ps3-logs/w7a2/probe`, `.../probe2`, built by their
own `build.sh`, booted with `scripts/rpcs3-run.sh`, ~30 s each) settled what the
guard can key on:

```text
[probe] gcmSetDefaultCommandBufferAndSegmentWordSize   stub=100d04e4 entry=100c36d0 toc=100d88d0
[probe] gcmSetDisplayBuffer (known working)            stub=100d0374 entry=100c1dbc toc=100d88d0
[probe] gcmSetFlipMode (known working)                 stub=100d036c entry=100c1db0 toc=100d88d0
[probe] calling gcmSetDefaultCommandBufferAndSegmentWordSize(262144, 32768) pre-init
   <process dies: no further line>
```

```text
[probe2] calling gcmGetDefaultCommandWordSize()   -> 0
[probe2] calling gcmGetDefaultSegmentWordSize()   -> 0
[probe2] rsxInit ret=0 ctx=0x100d0ccc
[probe2] ring before setter: begin=0x40101000 end=0x40107ffc -> 7167 words (27 KiB)
[probe2] calling setter POST-init (262144, 32768) -> rc=-2145320705 (0x802100ff)
[probe2] ring after setter:  7167 words (27 KiB)
```

Read together:

1. the loader **does** bind the import -- its stub word holds an ordinary
   function descriptor, the same shape as two gcm imports that work -- so "check
   whether the pointer is set" cannot discriminate and a call cannot be made safe
   by inspecting the address;
2. a pre-init call dies inside RPCS3's handler (W7-B's crash, reproduced);
3. a post-init call returns `0x802100ff` and leaves the ring alone, so it cannot
   retro-fit a bigger FIFO either;
4. the getter pair of the same gcm state is harmless there and reports **0**,
   while hardware's reports gcm's real default (the 7168 words above).

So the getter is the canary.  `ps3video_config_default_fifo()` asks
`gcmGetDefaultCommandWordSize()` first and only calls the setter when the loader
admits to having a default FIFO; otherwise it prints one line and leaves the
7168-word ring and its (correct, W6-A2) wrap path alone:

```text
[ps3video] gcm default FIFO: 0 words in 0-word segments
[ps3video] command FIFO request SKIPPED: this cellGcmSys has no settable default
           FIFO ... on RPCS3 the setter faults inside the emulator (Access
           violation at 0x4, build-ps3-logs/w7a2/probe), on hardware this is the
           supported path.  docs/renderer-integration.md 13.3
```

`ACPS3_FIFO_WORDS=<words>` overrides the size *and* forces the call, for a real
console (and only there).  The call site is `src/main.cpp`'s
`SDL_Init(SDL_INIT_TIMER|SDL_INIT_VIDEO)` -- the one place that runs before
SDL_PSL1GHT creates the context -- plus `ps3video_init()`'s own `rsxInit()`
fallback; both are idempotent.

**Measured cost of *not* having it** (world frames, `ac_desert`, 60 fps): with
the water mirror in front of the camera the 7168-word ring wraps **14-15 times
per frame** (12 830 frames at 14, 7 690 at 15, one 80-wrap first world frame)
with 44 flushes per frame; a run whose view does not draw the mirror reports
**3 wraps/frame** (22 235 frames), which is the same ring with a fifth of the
commands.  Both: `0 bad`, `put == get` at every frame boundary.

```text
[ps3gl] FIFO frame 20522: used 2213/7167 words peak, est 29/batch, 44 flushes,
        14 drains, 15 wraps, 0 bad, label 57368845; put=13224 get=13224 ref=0xffffffff
```

Each wrap is two full RSX idle waits, so on hardware the 1 MiB request is worth
having; on RPCS3 it is not available at any call site that works, and that is
what the guard documents instead of crashing.

### 13.4 Water: the reflection pass costs ~8 ms/frame, and the region transfer is not safe yet

`drawreflection()` runs a second world pass into a corner viewport and copies the
result out with `glCopyTexSubImage2D()`.  With the default (`waterreflect 1`),
measured over the steady state of two otherwise identical runs:

| `waterreflect` | view | `[ps3perf]` frame avg | `[ps3perf]` draw avg | wraps |
|---|---|---|---|---|
| 1 (default) | mirror drawn | 16.67 ms (60.0 fps) | **11.3-11.8 ms** | 14-15 |
| 0 | same map, mirror off | 16.67 ms (60.0 fps) | **3.5 ms** | 3-4 |
| 1 | mirror not in view | 16.67 ms (60.0 fps) | **2.4-2.5 ms** | 3 |

so when the mirror is drawn it costs **~7.9 ms of a 16.7 ms frame** -- 47 % of
the budget, and the single largest renderer cost on this port (the AC spawn view
differs run to run, so the third row is the same code without the pass; all
three rows are the same build).  The frame rate is unchanged (vsync), which is
exactly why the draw average is the number to watch: the headroom is gone.

The transfer is the part that can be fixed, and W7-A implemented it:
`PS3_RSX_GetColorRegion()` pulls back just the mirrored rectangle (1 048 576 B
for AC's 512x512 mirror instead of 3 686 400 B for the frame -- 28.4 %), and the
console logs it.  It is **off by default** (`PS3GL_COPY_REGION`, 0 in
`ps3gl_textures.c`) because with it every presented frame is black -- 17 010 B at
1280x720, 98.8 % pure black, on a build that renders normally with the
full-frame path (13.2's second row).  The mirror texture is not the only thing a
sub-rectangle transfer touches, and an experiment that has to be understood
before it is trusted does not belong on the default path.  The capability and the
video-layer function stay (they are the right shape, and hardware may behave),
the call site is one `#if`.

Practical recommendation on hardware until then: `waterreflect 0` in
`config/autoexec.cfg` (or per map, `mapoverride_nowaterreflect`), given the
7.9 ms; `reflectsize` only shrinks the *reflection render*, not the transfer, so
it is not the knob to reach for.

### 13.5 Verification (W7-A2, this tree)

```text
sh tools/tests/glshim_test.sh                      -> 113 checks, 0 failure(s), rc 0
scripts/wsl.sh -c 'ASAN=1 CC=gcc CXX=g++ sh tools/tests/glshim_test.sh'
                                                   -> 113 checks, 0 failure(s), no ASan report
scripts/wsl.sh -c 'make -f build/Makefile.ps3client all'
                                                   -> ELF + CEX/sprx .self + fake .self
scripts/host-client-build.sh --no-deps             -> host client builds and links
tools/tests/render_smoke.sh --no-build             -> RESULT: PASS (ac_desert)
scripts/rpcs3-stage-data.sh --map ac_desert        -> EBOOT.BIN restaged
scripts/rpcs3-shot.sh /dev_hdd0/game/ACPS30001 5 380 <outdir>
                                                   -> 5 frames, boots, 60 fps, 0 UNREGISTERED
```

The frames of the run that carries the lighting fix
(`build-ps3-logs/rpcs3-runs/w7a2-vertexorder/`, compared with W7-A's pre-fix
baseline `.../w7a-before/` by `build-ps3-logs/w7a/compare_png.py --pair`):

```text
w7a-before (modulate fallback)     283 distinct colours, mean luminance 69.57,
                                   bands 104-129: 0.25 %, 130-155: 0.00 %
w7a2-vertexorder (overbright2x)    505 distinct colours, mean luminance 71.49,
                                   bands 104-129: 15.07 %, 130-155: 3.74 %
delta                              +222 colours, +14.8 pp in 104-129, +3.7 pp
                                   in 130-155, mean +1.92/255
```

That is what "the lighting fix is visible" means numerically: the pre-fix frame
had almost nothing above luminance 103 (the CPU-folded, unlit picture), the new
one has 19 % of its pixels there, which is the per-vertex light and the `x 2`
overbright contribution arriving in the fragment program.  `verify_png.py`:
**PASS (rendered scene)**, 0.1 % pure black, 1280x720.

The final tree -- after the texel order was reverted and the dead helper removed
-- was booted once more from a fresh stage
(`build-ps3-logs/rpcs3-runs/w7a2-final/`): boots, renders, 5 frames,
`PASS (rendered scene)`, 1 266 071 B, 330 distinct colours, mean luminance
72.61/255, 0.13 % pure black, 0 `UNREGISTERED`, same three registered signatures,
`draw avg 2.4-2.5 ms` in a view without the mirror.

Two things to know when reading those numbers:

* dump *parity* matters.  `ps3shot` reads the buffer that was just flipped, and
  on RPCS3 only one of the two display buffers ever receives a present, so
  `every 1` alternates content/blank while an even `every` (240, 60) lands on the
  blank one every time and looks like a black-world regression.  All the frames
  quoted here are `every 1`, index 1.  This is a capture-harness property, not a
  renderer one -- `docs/gameplay.md` 4.4 saw the same effect.
* the earlier W7-A "final" run in `build-ps3-logs/w7a/` (07:14) was *not* a
  renderer regression: its five frames are the loading screen with the map
  preview, because the run armed the dump during the load (81 % black,
  397 colours).  13.2's black frames are different: they are uniform
  (2.7-17 KB) and they follow the texel-order change.

### 13.6 What is left

| # | item | owner |
|---|---|---|
| 13-A | a 1 MiB FIFO on hardware: needs a console run with `ACPS3_FIFO_WORDS=262144` (env of a real build), and the wrap count from `[ps3gl] FIFO frame` should go 14-15 -> 0-1 | hardware owner |
| 13-B | the sub-rectangle readback (`PS3GL_COPY_REGION 1`): black frames on RPCS3, unexplained; fixing it pays back 2.6 MB/frame of transfer | ps3gl |
| 13-C | water reflection at 7.9 ms/frame: default it off on PS3 until 13-B, or move the mirror to a real render target | ps3gl / renderer |
| 13-D | `every`-parity in `ps3shot` (13.5): make the dump read the presented buffer deterministically instead of documenting the workaround | ps3shot owner |
| 13-E | RPCS3 does not implement `cellGcmSetDefaultCommandBufferAndSegmentWordSize` at all (probe evidence above); a guard is the only portable answer while that is true | RPCS3 upstream |

---

## 14. The 2D layer: HUD, text and the colour paths (wave 8, W8-G2)

Owner: W8-G2.  Files: `src/rendergl.cpp` (the only source file changed),
`build-ps3-logs/w8g/**` (report + frame readers).  `src/ps3gl/ps3gl_shaders.c`
was audited and left alone; `src/ps3shot.c` was audited and left alone.
Everything is measured with a known-colour probe that lives in
`rendergl.cpp` behind `ps3glprobe` (0 = off).  Full numbers, tables and raw log
excerpts: **`build-ps3-logs/w8g/REPORT.md`**.

### 14.1 The HUD was invisible because `VIRTW` is 0 on PS3

`ps3glprobe 8` (a bracketed readback around `gl_drawhud()`) shows the HUD
submitting **457 vertices and 0 batches**, and `ps3glprobe 2` (overlay) shows the
shim's immediate path, blending, culling and `draw_text()` all painting
correctly in the same frame -- so the loss was in the HUD's own projection.
The periodic probe line names it:

```text
[ps3glprobe] frame 240: ... virt 0x1800 screen 1280x720 keys: coloronly=18 modulate=59 overbright2x=405
```

`VIRTW = 0` (`VIRTH` is the `1800` of `protos.h`).  `VIRTW` is only ever set by
`updatescreensize()` (`main.cpp:551`), and the `#ifdef PS3` arm of
`setupscreen()` returns before it runs (§1.1), so `int VIRTW;`
(`rendertext.cpp:5`) stays zero and every `glOrtho(0, VIRTW, VIRTH, 0, -1, 1)`
is a zero-width projection.  The console, the menus and the scoreboard are
affected the same way.

`gl_drawframe()` now recomputes it (`if(VIRTW <= 0) VIRTW = w * VIRTH / h;`), so
the 2D layer draws; the real fix belongs in `main.cpp`'s setup path.

Measured after that change, `ac_desert`, 1280x720 (`build-ps3-logs/rpcs3-runs/w8g-after/`):

| | before | after |
|---|---|---|
| distinct colours / mean luminance | 505 / 71.13 | **1654 / 87.42** |
| channel means R/G/B | 74.7 / 54.9 / **153.3** | **96.4 / 83.6 / 87.8** |
| crosshair region (>200) | 0 px | **383 px** |
| HUD corners / chat line (>200) | 0 / 0 px | **5279 / 865 px** |

### 14.2 The "purple tint" was the clear colour, not the dump

Bars drawn with `glColor3ub(255,0,0)` / `(0,255,0)` / `(0,0,255)` and text drawn
with AC's own `draw_text()` come back from `ps3shot` **byte-exact**, so
`ps3shot.c`'s `A8R8G8B8 -> RGB24` (`R = w>>16`, `G = w>>8`, `B = w`) and
`glReadPixels()`'s shifts are consistent with what the RSX scans out.

What is swapped is `ps3gl_states.c:glClearColor()`: it packs `0xRRGGBBAA` and
hands that to `rsxSetClearColor()`, whose register is `0xAARRGGBB`, so the RSX
paints `(G,B,A)`.  A raw `ps3glprobe 1` (clear to `1,0,0`) dumps as `(0,0,255)`.
AC clears with the map's fog colour (`DEFAULT_FOGCOLOUR 0x8099B3`), so the whole
background/sky came out `(153,179,255)`: the blue-violet cast of every dump so
far.  `rendergl.cpp` now rotates its arguments at the one fog-clear call site
(`glClearColor(1.0f, fogc[0], fogc[1], fogc[2])`, PS3 only); the one-line root
fix is 14-A below.

### 14.3 Lighting: no fallback, measured

`ps3glprobe` logs the shim's per-program selection counts every 240 frames:

```text
keys: coloronly=18 modulate=59 overbright2x=405   (fallbacks 0)
```

The world batches are drawn with **`overbright2x`** (the W7-A2 canonical
signature), the water programs load, and no texenv signature fell back to
`modulate` in any run of this wave.  The "flat lighting" of 11.9 does not
reproduce on this tree.

### 14.4 Fog: not cheap, deliberately not done

`q3_vp.vcg` writes no `FOG` output, `rsxSetFogMode/Params` exist but there is no
fog *colour* API (`rsxSetFragmentProgramControl()`'s fog parameters are
reserved), and recompiling the programs needs `cgc.exe` from Cg Toolkit 3.1,
which this machine does not have.  Cheapest real path: regenerate the vertex
program with an `oFog` output and add a `fog` interpolant + `fog_color` /
`fog_params` uniforms to the fragment programs --
`ps3gl_shaders.c` already uploads those two constants to any program that
declares them.

### 14.5 What is left

| # | item | owner |
|---|---|---|
| 14-A | `ps3gl_states.c:glClearColor()` must pack `0xAARRGGBB`; then drop the rotation in `rendergl.cpp` | ps3gl |
| 14-B | `main.cpp:setupscreen()` must run `updatescreensize()` (or set `VIRTW`) before returning; then drop the per-frame recompute | main.cpp owner |
| 14-C | per-element HUD verification (radar, team icons, scoreboard, console) with `VIRTW` fixed | HUD owner |
| 14-D | `ps3shot` cannot tell a loading-screen frame from a world frame; an odd `every` is needed to see the world (13-D) | ps3shot owner |
| 14-E | a texture uploaded *inside* a frame renders black through the probe's texture leg while load-time textures (font atlas, world) sample fine -- an upload fence question, not chased | ps3gl |

## 15. Visual parity against the host control (wave 8, W8-J)

Owner: W8-J. Files written: `src/texture.cpp` (one diagnostic line),
`build-ps3-logs/w8j/**` (`compare.py`, `tables/`, `REPORT.md`), this section.
Everything else in the render path was **read only** — the clear call site,
`src/ps3gl/*.c`, `src/main.cpp`, `src/ps3video.c` and `src/ps3shot.c` belong to
W8-I / the ps3gl and ps3shot owners. Full tables, the per-item analysis and the
ranked diff list: **`build-ps3-logs/w8j/REPORT.md`**.

### 15.1 The harness

`build-ps3-logs/w8j/compare.py` (stdlib only, no PIL) decodes two PNGs and
prints, per image: resolution, distinct colours, mean luminance, per-channel
means, pure-black share; and, against a control, a **16x9 block
mean-luminance grid diff** (mean/max, 0..255), the **grid correlation**, and a
**24-bin hue-histogram TV distance**. `--hud` adds AC's HUD regions
(bottom-left/centre/right, centre crosshair, top-left console, top-right
radar/compass, centre menu panel) as bright-pixel censuses — the same regions
`w8g/hudscan.py` used.

### 15.2 The noise floor is part of the measurement

`ac_desert` spawns the player from the server's `rand()` and nothing in AC
1.3.0.2 scripts a camera (`gotoposition` needs edit mode; `editing` is a
read-only VAR), so two runs of the same build do **not** show the same view.
Measured, host vs host, same map, 1280x720: mean luminance 32.70 vs 53.38
(1.63x), distinct colours 13854 vs 47953, **16x9 grid diff 21.8 mean / 91.1 max,
correlation 0.382**, **hue TV distance 0.023**, grey share 26.7 % vs 21.8 %.
So a grid diff below ~22 and a correlation near 0.38 mean nothing, absolute
luminance means are not comparable across runs, and **the hue TV distance is the
only metric stable enough to accuse the renderer**. Every number in
`w8j/REPORT.md` is quoted against that floor.

### 15.3 What it measured (commit `d272cc3`, 3 maps x 8 dumps)

| | host control | PS3 | floor |
|---|---|---|---|
| resolution | 1280x720 | 1280x720 | — |
| black share | 5.2 – 6.7 % | **54 – 85 %** | 2.2x |
| hue TV distance | — | **0.671 / 0.890 / 0.956** (`ac_desert` / `ac_aqueous` / `ac_urban`) | 0.023 |
| 16x9 grid diff | — | 30.8 / 44.7 / 32.4 | 21.8 |

`VIRTW` is correct on this tree (`virt 3200x1800 screen 1280x720`, `fallbacks 0`,
`overbright2x=549/549`), so W8-G2's 2D-projection fix holds. The blocking
difference is **the frame itself**: every dump is 78 – 94 % pure black with the
world confined to a ~256x256 patch in the bottom-left corner (`ac_desert`,
`ac_urban`), or a stable mosaic of tiled strips (`ac_aqueous`), while the HUD
menu layer is drawn at ≈4x and is byte-identical on different maps. The 02:37
build produced complete frames (1.95 % black, `hue TV 0.458`, `grid 46.6`), so
the change is inside the 02:55-03:36 window (`ps3gl_states.c`, `rendergl.cpp`,
`ps3video.c`, `main.cpp`, `ps3gl_textures.c`) and it is what commit `d272cc3`
shipped.

Two suspicions worth checking first, both in ps3gl/`rendergl.cpp` and neither
provable from outside: `drawreflection()`'s `glViewport(0, 0, size, size)`
(`rendergl.cpp:712`) plus the fact that `wx1 >= 0` (`:1447`) is true on maps with
no water, so the reflection pass runs on `ac_desert` too (`texenv ... ->
interp_refl_t0` appears in its log); and that pass's
`glClear(GL_COLOR_BUFFER_BIT)` (W8-H §2, `ps3gl_states.c:558` ignores scissor)
wiping the whole colour buffer mid-frame.

### 15.4 Fog: still a Cg problem, re-verified

`[ps3gl] program 'overbright2x': ... fog=no` in every run: no shipped fragment
program declares `fog_color`/`fog_params`, and `q3_vp.vcg` writes no `FOG`
output, so there is no per-vertex factor to interpolate. `ps3gl_shaders.c` is
already wired for both uniforms (`ps3gl.fog_dirty`), so the remaining work is
regenerating the blobs with `cgc.exe` + `cgcomp` — a toolchain, not code (§14.4).
The "clear colour + distance fade" shortcut does not exist: a fade needs a
per-vertex factor, which would have to be CPU-side in `ps3gl_vertices.c`.

### 15.5 Open items handed back (wave 8, W8-J)

| # | item | owner |
|---|---|---|
| 15-A | frames 78 – 94 % black, world in a 256 px corner, 2D layer at 4x on the same frame (`ac_aqueous`: stable tiled mosaic) — appears between the 02:37 and 03:42 builds; blocks all parity measurement | W8-I (`ps3gl_*`, `ps3video.c`, `main.cpp`) |
| 15-B | the reflection pass runs on maps with no water (`wx1 >= 0` at `rendergl.cpp:1447`) and its `glClear` ignores the scissor (`ps3gl_states.c:558`) | ps3gl / W8-I (or the `rendergl.cpp` owner, if the gate should be `waterlevel`-based) |
| 15-C | 2D-layer colour: radar/compass renders as a solid yellow square (1405–1520 bright px vs the control's 314–435), menu panel saturated blue where the control is a dark panel | ps3gl texture format/levels (`ps3gl_textures.c`) |
| 15-D | `dynshadow` stays 0 on PS3: `genshadow()` is `src/vertmodel.h` and needs a `GL_RED` readback (`ps3gl_glapi.c`); the `readdepth()` half was done in §12.2 | ps3gl |
| 15-E | `ps3shot` gives no way to skip the loading frames after `mapready` (`warm` only helps *before* the map), and dumps after a rebuild silently use the previous `EBOOT.BIN` unless `rpcs3-stage-data.sh` is re-run | ps3shot owner / harness |
| 15-F | a camera that scripts can pin (a `gotoposition` that works outside edit mode, or `editing` becoming writable) would collapse the 21.8/0.023 noise floor to ~0 and make pixel parity a gate instead of a survey | engine / testing |

---

## 16. Texture mip chains: the base-pitch layout (wave 8, W8-S4)

### 16.1 The rule

A `GCM_TEXTURE_FORMAT_LIN` mip pyramid is described to the RSX by **one**
width/height/pitch/offset (`gcmTexture`; PSL1GHT `gcm_sys.h`, "Size of a texture
line in bytes"). The hardware therefore has to derive every level from that one
pitch, and it does it by walking *rows*:

```
addr(level N) = offset + pitch * (h0 + h1 + ... + h(N-1))
```

so every level is read at the **base pitch** with only its row count shrinking,
level N's slot is `pitch * h_N` bytes, and the whole chain is
`pitch * (h0 + h1 + ... + h_{L-1})`. Two references in this tree state the same
rule and are worth reading before touching the layout again:

* `vendor/samples/ps3gl/ps3gl_textures.c` — `mip_level_offset(pitch, h0, level)`
  sums `pitch * mip_level_dim(h0, i)`, `mip_total_size()` sums that over the
  levels, and `convert_pixels()` takes a `dst_stride` that is that pitch;
* `vendor/samples/ps3gl-xash/ps3gl_textures.c` — `tex_level_bytes()` is
  `(w0 * 4) * mip_level_dim(h0, level)` with the comment *"LINEAR: RSX describes
  the chain from ONE width/height/pitch/offset, every level uses the BASE pitch
  and only rows shrink -- NOT tightly packed, don't 'fix' it"*.

### 16.2 What the shim did instead, and why it only half-worked

Until W8-S4 `ps3gl_textures.c` packed the levels tightly (level N at
`base + w0*h0*4 + w1*h1*4 + ...`). For a square chain that coincides with the
hardware rule at level 1 and diverges above it:

| chain, 256×256 A8R8G8B8 | tight (pre-W8-S4) | RSX (base pitch) |
|---|---|---|
| level 0 | 0 | 0 |
| level 1 | 262 144 | 262 144 |
| level 2 | 327 680 | **393 216** |
| level 3 | 360 448 | 458 752 |
| total | 349 504 B | **523 264 B** |

Levels ≥ 2 were therefore read from *past* the block — from whatever RSX memory
followed it. Two measured consequences, in the same family:

* W8-S2/W8-S3: the menu panel (a 256×256 `menu.jpg` minified ~2.5×, so LOD ~1.3
  → it fetches levels 1 **and 2**) came out a flat luma ~105 uncorrelated with
  the asset. W8-S3 hid that by capping `maxlod` at the two levels the tight
  layout described (`ps3gl_samplable_levels()`), which pinned LOD to 1.0 — the
  panel then sampled level 1 exactly and looked right. The cap could not make
  level 2 legal, it could only stop asking for it.
* W8-S4: on the minified parts of *world* surfaces (grazing angles, distance,
  i.e. LOD 2…8) the same out-of-block read shows up as flat pale-blue bands on
  stone walls — the flat blue of AC's sand skybox (`skymaps/makke/sand_up.jpg`,
  top rows 58/78/121) read under interior lighting, i.e. **the cap halved the
  artefact but could not remove it** (flat-blue share of the frame's lower two
  thirds: 6.09 % pre-cap → 3.28 % capped → 0.00 % fixed; host control 0.00 %).

### 16.3 The fix

`ps3gl_textures.c` now builds the chain the RSX addresses:

| helper | before | after |
|---|---|---|
| `chain_pitch(width)` | — | `width * 4`, the one pitch of the whole pyramid, and `gcmTexture.pitch` |
| `level_slot_bytes(w, h, L)` | `w_L * h_L * 4` | `chain_pitch(w) * h_L` |
| `level_offset(t, L)` | sum of tight slots above L | sum of `chain_pitch * h_i` above L (the hardware formula, written once) |
| `ps3gl_texture_chain_bytes()` | sum of tight slots | sum of padded slots |
| `convert_level()` | row stride `w*4` | row stride `= dst_pitch`, i.e. the base pitch for levels ≥ 1 (level 0 and every sub-image/copy path pass `w*4` and stay byte-identical) |
| `maxlod` in `ps3gl_apply_textures()` | `(min(2, levels) - 1) << 8` | `(num_levels - 1) << 8` — the whole chain |
| `gcmTexture.mipmap` | levels *allocated* | levels *uploaded* (`num_levels`), kept in sync as they land |

`ps3gl_samplable_levels()` is gone. What remains is `ps3gl_min_filter()`, which
collapses a mip min filter to its base filter only when the texture has a single
uploaded level (a mipless HUD atlas) — a statement about uploaded data, not
about where the hardware looks.

Cost: a padded chain is **1.5×** the tight one for a square image (2·h0 rows at
the base pitch instead of 4/3·h0) and 2× for a 1×N strip. AC's largest texture is
1024×1024 (6 skybox faces): 8.4 MB padded against 5.6 MB tight, well inside
`PS3GL_MAX_TEXTURE_BYTES` (32 MB); a 2048² chain would be 33.5 MB and is refused,
which is the one size class the budget no longer covers. Live RSX texture memory
is logged every 64 chains (`[ps3gl] texture chains: N reserved, X MiB RSX
(base-pitch layout, ...)`): 61.5 MiB after 64 chains on `ac_desert`, no
allocation failures in any capture.

### 16.4 Measured

Evidence, all on RPCS3 at 1280×720, comparator `build-ps3-logs/w8j/compare.py`
(same reader as every wave-8 number) plus `build-ps3-logs/w8s4/mipstats.py`
(flat-blue share) and `build-ps3-logs/w8s4/tintstats.py` (per-level tint probe):

| what | before | after | host |
|---|---|---|---|
| flat-blue share, `ac_desert`, lower 2/3 | 3.28 % (cap) / 6.09 % (no cap) | **0.00 %** | 0.00 % |
| panel interior luma, median | 28.0 | 27.1 | 27.4 |
| panel interior luma, mean | 53.9 | **29.3** | 29.1 |
| hue TV, `ac_desert` vs control | 0.125 | **0.036** | floor 0.023 |
| `glshim_test.sh` | 116/0 | 120/0 | — |

The panel is the view-independent one: a fixed on-screen rectangle (645,300 …
706,425) showing one texture at a fixed minification in every frame, so those
numbers are directly comparable. Its **mean** is what the cap got wrong (53.9
against the host's 29.1: LOD pinned at 1.0 keeps the glyph edges un-averaged);
with the full chain it matches the host to 0.2 luma.

World-level parity against the host control stays a lottery for the reason 15-F
already records: the spawn is random per boot, so `ac_desert`/`ac_urban` frames
are different views of the map. `build-ps3-logs/w8s4/REPORT.md` §5 tabulates
every capture with its grid correlation so the reader can see which pairs are
comparable at all.

### 16.5 Verification

| gate | result |
|---|---|
| `sh tools/tests/glshim_test.sh` | **120 checks, 0 failures** (was 116/0; the three tight-layout pins are restated against the base-pitch model, plus one check each for the descriptor's level count, the 64×64 padded size, the base-pitch row stride and the untouched row padding) |
| `shot_test.sh` | 47 checks, 0 failures |
| `render_smoke.sh` | PASS |
| PS3 cross-build | `BUILD_EXIT=0`, `TOC: .got 19568 bytes, r2off 0` |
| RPCS3 captures | `w8s4-desert`, `w8s4-urban`, `w8s4-aqueous`, 6 frames each, 0 shim warnings, 0 allocation failures, 61-63 fps |
| per-level tint probe | with the base pitch the frame shows an ordered red→green→blue→yellow LOD ramp and 53.5 % of its pixels carry a level's colour; on the old tight layout the ramp breaks at LOD >= 2 and only 25.6 % do (`build-ps3-logs/w8s4/REPORT.md` §3) |
