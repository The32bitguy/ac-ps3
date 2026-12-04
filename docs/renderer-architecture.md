# Renderer architecture: AC's GL 1.x on ps3gl/RSX

Status: **Wave 1 (T04) complete.** `src/ps3gl/` is a self-contained C library that
implements the OpenGL 1.1 subset AssaultCube 1.3.0.2 actually uses, on top of
RSX/GCM, plus a host "null" build in which every RSX call is neutralised while
the whole GL front end keeps running. `tools/tests/glshim_test.c` replays a
synthetic AC frame through that build and asserts 68 properties (passing, output
in [Verification](#10-verification)). This document is the mapping, the gap list,
the design rationale and the Wave-2 integration plan.

No file under `src/` outside `src/ps3gl/` was modified: integration into
`render*.cpp`, `main.cpp` and the build files is Wave 2.

---

## 1. Why ps3gl and not RSXGL

AC's renderer is fixed-function GL 1.x, immediate mode: 44 `glBegin` sites, matrix
stacks, `GL_ARB_texture_env_combine` for its lighting, client-side vertex arrays,
no VBOs, no shaders, and display lists only in `vertmodel.h`. The RSX has no
fixed-function pipeline at all. ps3gl (from the xash3d PS3 port,
`vendor/samples/ps3gl-xash`) is a complete GL 1.1 implementation on GCM with two
shipped games behind it, so the port is "adapt it and fill the gaps", not "write a
GL1 layer from scratch" (what AC3DS had to do over Citro3D).

`docs/PLAN.md` decision A1 stands: **ps3gl is the backend**, RSXGL is only a
fallback.

---

## 2. Census: what AC actually calls

Counts of `gl*` identifiers in `src/*.cpp` + `src/*.h` (the whole tree, all
files). This is the contract the shim has to satisfy.

### 2.1 Totals per call

| Call | n | Call | n | Call | n |
|---|---|---|---|---|---|
| `glEnable` | 84 | `glLoadIdentity` | 35 | `glColor4ubv` | 2 |
| `glDisable` | 80 | `glColor3f` | 28 | `glCopyTexSubImage2D` | 2 |
| `glVertex2f` | 77 | `glDisableClientState` | 25 | `glDrawArrays` | 2 |
| `glTexCoord2f` | 68 | `glColor4f` | 24 | `glHint` | 2 |
| `glVertex3f` | 63 | `glBindTexture` | 24 | `glPolygonMode` | 2 |
| `glBegin` | 44 | `glRotatef` | 21 | `glDeleteLists` | 2 |
| `glBlendFunc` | 43 | `glPushMatrix` / `glPopMatrix` | 20 / 20 | `glFogfv` | 2 |
| `glEnd` | 39 | `glDepthMask` | 20 | `glTexImage2D` | 1 |
| `glMatrixMode` | 35 | `glOrtho` | 19 | `glTexEnvfv` | 1 |
| `glEnableClientState` | 16 | `glTranslatef` | 16 | `glShadeModel` | 1 |
| `glScalef` | 15 | `glActiveTexture` / `glClientActiveTexture` | 15 / 13 | `glPolygonOffset` | 1 |
| `glDepthFunc` | 13 | `glCullFace` | 13 | `glScissor` | 1 |
| `glColorMask` | 8 | `glViewport` | 8 | `glAlphaFunc` | 1 |
| `glVertex2d` | 8 | `glColor3ub` | 12 | `glNormalPointer` | 1 |
| `glTexCoord2i` | 12 | `glVertex3fv` | 11 | `glFrustum` | 1 |
| `glDeleteTextures` | 11 | `glLineWidth` | 10 | `glMultMatrixf` | 1 |
| `glTexCoordPointer` | 7 | `glGenTextures` | 7 | `glGetTexImage` | 1 |
| `glVertexPointer` | 5 | `glColorPointer` | 3 | `glNewList`/`glEndList`/`glCallList`/`glGenLists` | 1/1/2/1 |
| `glStencilOp` | 6 | `glGetFloatv` | 6 | `glMultiTexCoord3f` | 3 |
| `glMultiTexCoord2f` | 3 | `glColor4ub` | 6 | `glStencilOpSeparate`/`glStencilFuncSeparate` | 5 / 4 |
| `glTexParameteri` | 5 | `glTexEnvi` | 5 | `glStencilFunc` | 5 |
| `glReadPixels` | 5 | `glGetString` | 5 | `glFogi` | 5 |
| `glDrawElements` | 5 | `glClear` | 5 | `glActiveStencilFace` | 5 |
| `glPixelStorei` | 4 | `glMultiDrawArrays` | 4 | `glLoadMatrixf` | 4 |
| `glDrawRangeElements` | 4 | `glClearColor` | 4 | `glMultiDrawElements` | 3 |
| `glGetIntegerv` | 3 | `glClearDepth` | 3 | `glFogf` | 1 |
| `glColor3d` | 1 | `glClearStencil` | 1 | `glVertex2i` | 1 |

`glActiveTexture*`/`glClientActiveTexture*`/`glMultiTexCoord*`/`glMultiDraw*`/
`glDrawRangeElements`/`glActiveStencilFace*`/`glStencil*Separate*` all go through
**function pointers** loaded by `rendergl.cpp:gl_checkextensions()` via
`SDL_GL_GetProcAddress`. Core GL calls are linked, extension calls are looked up —
both must resolve on PS3 (§8.2).

### 2.2 Capabilities enabled

| Cap | enable/disable | Notes |
|---|---|---|
| `GL_BLEND` | 31 / 29 | HUD, particles, water, weather |
| `GL_TEXTURE_2D` | 26 / 25 | per-TMU |
| `GL_FOG` | 7 / 6 | linear fog, needs a fragment program (§6.4) |
| `GL_DEPTH_TEST` | 6 / 5 | |
| `GL_CULL_FACE` | 4 / 3 | |
| `GL_STENCIL_TEST` | 1 / 1 | `shadow.cpp` |
| `GL_STENCIL_TEST_TWO_SIDE_EXT` | 1 / 1 | only if advertised — we do not (§5, row 9) |
| `GL_SCISSOR_TEST` | 1 / 1 | `rendergl.cpp:676` screenshot crop, shadow tiles |
| `GL_LINE_SMOOTH` | 1 / 0 | no RSX equivalent |

`GL_ALPHA_TEST` is toggled only by `vertmodel.h` (4 sites, per-material cutout);
there is no `GL_LIGHTING`, no `GL_TEXTURE_GEN_*`, no `GL_CLIP_PLANE*` and no
`glPushAttrib`/`glPopAttrib` anywhere in the tree (verified by grep), which is
why ps3gl does not implement them.

### 2.3 Primitives

| `glBegin` mode | n | | Indexed | n |
|---|---|---|---|---|
| `GL_TRIANGLE_STRIP` | 19 | | `glDrawElements(GL_TRIANGLES, …, GL_UNSIGNED_SHORT)` | 2 sites, 5 call forms |
| `GL_QUADS` | 10 | | `glMultiDrawArrays` (strips/quads/tris) | `rendercubes.cpp` |
| `GL_LINES` | 5 | | `glMultiDrawElements` | `renderparticles.cpp` |
| `GL_TRIANGLE_FAN` | 3 | | `glDrawRangeElements` | `vertmodel.h` |
| `GL_TRIANGLES` | 3 | | | |
| `GL_LINE_LOOP` | 2 | | | |

### 2.4 Per-file weight (renderer only)

`rendergl.cpp` 336 · `renderhud.cpp` 270 · `renderparticles.cpp` 123 ·
`shadow.cpp` 60 · `water.cpp` 35 · `texture.cpp` 34 · `varray.h` 27 ·
`rendermodel.cpp` 24 · `rendercubes.cpp` 22 · `rendertext.cpp` 15.

### 2.5 TexEnv — the real requirement

`texture.cpp` implements a `tmu` abstraction over `GL_ARB_texture_env_combine`
(`committmu()` → `glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB,
GL_SOURCE0_RGB_ARB, GL_OPERAND0_RGB_ARB, GL_RGB_SCALE_ARB, …)` and
`glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, …)`), driven by strings:

| Site | `setuptmu` | Meaning |
|---|---|---|
| `rendergl.cpp:722,855,1101` | `setuptmu(0,"T * P x 2")` | **overbright world lighting**: rgb `MODULATE(TEXTURE, PREVIOUS)` ×2 |
| `renderparticles.cpp:115` | `setuptmu(0,"C * T","= Ca")` | rgb `MODULATE(PRIMARY, TEXTURE)`, alpha `REPLACE(PRIMARY.a)` |
| `renderparticles.cpp:121` | `setuptmu(1,"P * Ta x 4","Pa * Ta x 4")` | explosion glow, ×4 |
| `water.cpp:147` | `setuptmu(0,"K , T @ Ka")` | refraction: `INTERPOLATE(CONSTANT, TEXTURE, CONSTANT.a)` |
| `water.cpp:157` | `setuptmu(1,"P , T @ C~a")` | reflection blend |
| `water.cpp:167` | `setuptmu(0,"T , K @ Ca","Ka * P~a")` | reflect variant |

**Important correction to the Wave-1 brief:** AC 1.3.0.2 does *not* use lightmap
textures. World lighting is **per-vertex** (`rendercubes.cpp` fills a `vertex[]`
with `r,g,b` bytes and multiplies by 2 through the texenv scale). Dual-TMU
texturing exists only for water and explosion effects. The overbright pass is
therefore a single-TMU `MODULATE ×2`, and "MODULATE2" (tex0×tex1) is needed for
the *generic* dual-TMU case (implemented and tested) but is not what draws the
world. This matters for shader authoring effort: the world needs no new program.

---

## 3. ps3gl layout

```
src/ps3gl/
  include/GL/gl.h            drop-in GL 1.1 + ARB/EXT constants AND prototypes
  include/GL/glext.h         PFN typedefs AC's pointers need
  include/SDL/SDL_opengl.h   shadow for AC's #include <SDL_opengl.h>
  ps3gl.h                    state struct, limits, vertex format, texenv types
  ps3gl_shader_data.h        generated: embedded .vpo/.fpo blobs
  ps3gl_main.c               init/teardown, frame bracketing, logging, proc-address
  ps3gl_matrices.c           MV / PROJ / per-TMU TEXTURE stacks, MVP for the VP
  ps3gl_states.c             blend/alpha/depth/cull/scissor/stencil/polyoffset/clear,
                             glGet*/glGetString (extension list), fog tracking
  ps3gl_vertices.c           vertex ring + immediate mode accumulator, texmat apply
  ps3gl_draw.c               client arrays, indexed expansion, texenv->color scale, submit
  ps3gl_textures.c           texture objects, per-level upload, ARGB8 conversion,
                             copy-from-framebuffer, glGetTexImage
  ps3gl_shaders.c            texenv combine state machine, signature registry,
                             fragment program selection, MVP upload
  ps3gl_glapi.c              glReadPixels + colour-buffer accessor
  ps3gl_list.c               display lists (record client-array draws, replay)
  host/ppu-types.h           host mirror of PSL1GHT types
  host/rsx/rsx.h             host mirror of the RSX command API (neutralised)
  host/rsx/gcm_sys.h         host mirror of GCM types/constants/labels
  shaders/                   .vcg/.fcg sources, .vpo/.fpo blobs, compile_shaders.sh
tools/tests/glshim_test.c    host replay test (68 checks)
tools/tests/glshim_test.sh   build + run + static symbol check
```

~4.8k lines of C plus the ~520-line test. C style, prefixed `ps3gl_`, same shape
as the xash variant so diffs against upstream samples stay readable.

### 3.1 Two build modes, one code path

| | PS3 (default) | Host (`-DPS3GL_HOST_NULL`) |
|---|---|---|
| RSX/GCM headers | PSL1GHT `<rsx/rsx.h>` | `src/ps3gl/host/rsx/*` — every setter aliased to one variadic no-op that **still evaluates its arguments** and counts them (`ps3gl_host_rsx_calls`) |
| Allocation | `rsxMemalign`/`rsxFree` in XDR | `malloc`-backed equivalents, so the ring, textures and display lists really allocate |
| Labels/fences | real GCM labels | static array, no polling (`ps3gl_wait_idle` skips the spin) |
| Everything else | identical: matrix math, texenv, batching, expansion, state, program selection | identical, and inspectable |

There is deliberately **no `if (!ctx) return;`** in the emission path
(`ps3gl_apply_states/…_textures/…_shader/…_submit`): the null build runs the same
code as the console, which is what makes the host test meaningful. Only
`glClear` short-circuits without a surface, which is correct — there is nothing
to clear. The library has exactly three `#ifdef PS3GL_HOST_NULL` blocks: the
fence poll (`ps3gl_vertices.c`), the RSX-call counter definition
(`ps3gl_main.c`) and the colour-buffer fallback (`ps3gl_glapi.c`).

---

## 4. Mapping table — AC GL call → ps3gl → RSX

State names refer to `ps3gl_state_t` members.

| AC GL call | ps3gl function (file) | Stored / effect on RSX |
|---|---|---|
| `glEnable/glDisable(GL_BLEND)` | `ps3gl_states.c` | `rs.blend_enable` → `rsxSetBlendEnable` (dirty: `PS3GL_DIRTY_BLEND`) |
| `glBlendFunc` | `ps3gl_states.c` | `rs.blend_src/dst` (already GCM enums) → `rsxSetBlendFunc`, `rsxSetBlendEquation(ADD)` |
| `glAlphaFunc` | `ps3gl_states.c` | `rs.alpha_func/alpha_ref` (ref ×255) → `rsxSetAlphaFunc`; enable via `GL_ALPHA_TEST` |
| `glDepthFunc/Mask/glEnable(GL_DEPTH_TEST)` | `ps3gl_states.c` | `rs.depth_*` → `rsxSetDepthFunc`, `rsxSetDepthTestEnable`, `rsxSetDepthWriteEnable` |
| `glCullFace/glFrontFace/glEnable(GL_CULL_FACE)` | `ps3gl_states.c` | `rs.cull_*` → `rsxSetCullFace`, `rsxSetFrontFace`, `rsxSetCullFaceEnable` |
| `glScissor` + `GL_SCISSOR_TEST` | `ps3gl_states.c` | `rs.scissor_*`, **Y flipped** to GCM's top-left origin → `rsxSetScissor` |
| `glViewport` | `ps3gl_states.c` | `rs.vp_*` → `rsxSetViewport` + `rsxSetViewportClip` |
| `glColorMask` | `ps3gl_states.c` | `rs.color_mask_*` → `rsxSetColorMask` (used by `shadow.cpp`) |
| `glShadeModel` | `ps3gl_states.c` | `rs.shade_model` → `rsxSetShadeModel` |
| `glPolygonOffset` + `GL_POLYGON_OFFSET_FILL` | `ps3gl_states.c` | `rs.polyoffset_*` → `rsxSetPolygonOffset(FillEnable)` |
| `glStencilFunc/Mask/Op` | `ps3gl_states.c` | `rs.stencil[0]`, single-face → `rsxSetStencil*` |
| `glStencilOpSeparate*`/`glStencilFuncSeparate*`/`glActiveStencilFaceEXT` | `ps3gl_states.c` | tracked per face in `rs.stencil[2]`; **not advertised**, so `shadow.cpp` uses its plain two-pass path |
| `glClear/glClearColor/glClearDepth/glClearStencil` | `ps3gl_states.c` | flushes the immediate batch, `rsxSetClearColor`, `rsxSetClearDepthStencil`, `rsxClearSurface` |
| `glMatrixMode/LoadIdentity/LoadMatrixf/MultMatrixf/Push/Pop` | `ps3gl_matrices.c` | `mv`, `proj`, `tex[2]` stacks (32 deep, column-major), `identity` cached for the texmat fast path |
| `glOrtho/glFrustum/Translatef/Scalef/Rotatef` | `ps3gl_matrices.c` | post-multiply into the current stack |
| `GL_TEXTURE` matrix + `glLoadMatrixf` (water) | `ps3gl_matrices.c` + `ps3gl_vertices.c:apply_texmat` | CPU projective transform of emitted texcoords (see risk R2) |
| `glGetFloatv(GL_*_MATRIX, GL_LINE_WIDTH, GL_FOG_*)` | `ps3gl_matrices.c` | reads back the live stacks/state (`editing.cpp`, `rendergl.cpp:867`) |
| `glBegin/glEnd/glVertex{2f,2d,2i,3f,3fv,4f}/glTexCoord{2f,2i,2fv,3f}/glMultiTexCoord{2f,3f}[ARB]/glColor{3f,3d,3fv,4f,4fv,4ub,4ubv,3ubv}` | `ps3gl_vertices.c` | accumulate `imm.buf[]` → `ps3gl_flush_imm()` |
| `glDrawElements/glDrawArrays/glDrawRangeElements/glMultiDraw*EXT` | `ps3gl_draw.c` | expand client arrays → one interleaved vertex array in the ring → `rsxDrawVertexArray` |
| `glVertexPointer/glColorPointer/glTexCoordPointer/glEnable(Disable)ClientState/glClientActiveTexture` | `ps3gl_draw.c` | `va_vertex`, `va_color`, `va_texcoord[2]`, `client_state` bitmask |
| `glActiveTexture[ARB]` | `ps3gl_draw.c` | `active_tmu` (selects `tmu[]` for bind/texenv) |
| `glGenTextures/glBindTexture/glDeleteTextures/glIsTexture` | `ps3gl_textures.c` | `textures[2048]` |
| `glTexImage2D` (once per mip level) | `ps3gl_textures.c` | convert to A8R8G8B8 into RSX memory at the level's offset, `gcmTexture` rebuilt at level 0 |
| `glTexSubImage2D` | `ps3gl_textures.c` | row-wise convert into the existing block, `content_dirty` |
| `glTexParameteri/f/v` (wrap, min/mag, aniso) | `ps3gl_textures.c` | GCM enums; aniso ignored (RSX fixed at 1×) |
| `glCopyTexSubImage2D` | `ps3gl_textures.c` | framebuffer → texture row copy with Y flip |
| `glGetTexImage` | `ps3gl_textures.c` | from the ARGB8 block (map-shot preview) |
| `glTexEnvi/glTexEnvf/glTexEnvfv` (all combine pnames + env colour) | `ps3gl_shaders.c` | full `ps3gl_texenv_t` per TMU |
| `glGetString/glGetIntegerv/glGetBooleanv/glGetError` | `ps3gl_states.c`, `ps3gl_textures.c` | fixed extension string (§5 row 16), `GL_MAX_TEXTURE_UNITS_ARB=2`, `GL_MAX_TEXTURE_SIZE=4096` |
| `glGenLists/glNewList/glEndList/glCallList/glDeleteLists` | `ps3gl_list.c` | record the client-array draws (+ index copy), replay re-expands |
| `glReadPixels` | `ps3gl_glapi.c` | `PS3_RSX_GetColorBuffer()` → RGB, Y flipped |
| `glFogf/Fogi/Fogfv`, `glEnable(GL_FOG)` | `ps3gl_states.c` | tracked in `fog.*`, **not applied** (§6.4) |
| `glLineWidth`, `glPointSize`, `glHint`, `glPixelStorei`, `glDepthRange`, `glClipPlane`, `glNormal3fv/glNormalPointer`, `glPolygonMode`, `glTexGeni` | `ps3gl_states.c`, `ps3gl_vertices.c` | stored/no-op; `glPixelStorei` matters (pack/unpack alignment), the rest have no RSX equivalent |

Per batch, `ps3gl_submit()` runs: `ps3gl_apply_states()` (only dirty groups) →
`ps3gl_apply_matrices()` (MVP only when a stack changed) →
`ps3gl_apply_textures()` (only dirty TMUs) → `ps3gl_apply_shader()` (only on
program change, MVP patched on generation change) → four
`rsxBindVertexArrayAttrib` → one `rsxDrawVertexArray`.

---

## 5. Gap list and resolution

Against `vendor/samples/ps3gl-xash` (the full-`gl.h` variant; the ioquake3
variant has a smaller surface). "Impact" = what AC would do without it.

| # | AC needs | xash ps3gl | Impact if missing | Resolution in `src/ps3gl` |
|---|---|---|---|---|
| 1 | `GL_COMBINE_*`/`GL_SOURCE*`/`GL_OPERAND*`/`GL_*_SCALE` texenv (5 `glTexEnvi` + 1 `glTexEnvfv` sites, all inside `committmu`) | stored only `GL_TEXTURE_ENV_MODE`, folded combine into MODULATE | wrong lighting on world/particles/water | **Implemented**: full per-TMU combine state + 34-bit signature + 9-entry registry of AC's exact signatures; unknown ones counted and logged (`ps3gl_shaders.c`) |
| 2 | `glMatrixMode(GL_TEXTURE)` + `glLoadMatrixf` (water projective) | only MODELVIEW/PROJECTION | water reflection/refraction geometry wrong (it is off in Wave 1 anyway) | **Implemented**: per-TMU texture stack, CPU transform in `ps3gl_vertices.c` |
| 3 | `glMultiDrawArraysEXT`, `glMultiDrawElementsEXT` (`rendercubes.cpp`, `renderparticles.cpp`, behind `hasMDA`) | absent (only `glDrawRangeElements`) | AC falls back to per-strip loops (`ati_mda_bug` path) — correct but slower | **Implemented** (loops over the single-draw path) |
| 4 | `glDrawRangeElementsEXT` (`vertmodel.h`) | forwarded | — | kept |
| 5 | display lists (`vertmodel.h`: static mapmodels/playermodels) | absent | `statlist` calls fail to link; static models unrenderable | **Implemented**: recorder + replay (`ps3gl_list.c`) |
| 6 | `glReadPixels(GL_RGB)` (screenshots) | RGBA-only, real readback | screenshots broken | **Implemented**: RGB path + Y flip; null build fills a deterministic buffer |
| 7 | `glGetTexImage` (map preview, `main.cpp:384`) | absent | mapshot preview broken | **Implemented** from the texture's CPU shadow block |
| 8 | `glCopyTexSubImage2D` (water, `rendergl.cpp:765,883`) | no-op | water reflection + mapshot broken | **Implemented** (framebuffer→texture, Y flip) |
| 9 | two-sided stencil / separate stencil (`shadow.cpp`) | single stencil only | shadow volumes wrongly lit | **Not advertised** → AC takes its own two-pass `glCullFace` path (plain `glStencilOp`), which is fully supported. Entry points exist for a later single-pass path |
| 10 | `glVertex2d`, `glTexCoord2i`, `glColor3d`, `glColor4ub`, `glNormalPointer` | absent | link errors | **Implemented** (normal is a no-op: AC never enables `GL_LIGHTING`) |
| 11 | `glFogf/Fogi/Fogfv` applied | tracked, never applied | no aerial perspective (AC enables fog 7×) | **Tracked, not applied** — needs a fog-uniform fragment program (§6.4). Visual gap, not a correctness gap |
| 12 | `glPolygonMode(GL_LINE)` (map editor wireframe) | tracked | editor shows filled | tracked; RSX has no polygon mode (Wave 4) |
| 13 | `glLineWidth` | no-op | lines 1 px | no-op (RSX lines are 1 px); AC uses 1–3 px |
| 14 | `glBitmap`/`glDrawPixels`/`glRasterPos` | absent | would break text | **Not needed**: `rendertext.cpp` draws textured quads (verified: zero raster calls in `src/`) |
| 15 | `glPushAttrib/glPopAttrib`, VBOs, `glLockArraysEXT`, `glClipPlane`, `glTexGen*` | partial | — | **Not needed**: AC never calls them (census §2.2) |
| 16 | extension string AC greps (`gl_checkextensions`) | minimal | AC disables multitexture/overbright/stencil-wrap | **Implemented**: advertises `ARB_multitexture`, `ARB_texture_env_combine`, `EXT_texture_env_combine`, `EXT_multi_draw_arrays`, `EXT_draw_range_elements`, `EXT_stencil_wrap`. Deliberately **not**: `EXT_stencil_two_side`, `ATI_separate_stencil` (row 9), `ARB_fragment_program` (gates water reflection, which needs row 2 + a new program) |
| 17 | `glGetIntegerv(GL_MAX_TEXTURE_UNITS_ARB)` / `GL_MAX_TEXTURE_SIZE` | partial | `maxtmus` wrong | **Implemented** (2 / 4096) |
| 18 | 4 TMUs (`MAXTMUS 4` in `texture.cpp`) | 2 | `maxtmus` capped | **2 is enough**: AC uses TMU0+TMU1 only (`inittmus()` clamps to `min(MAXTMUS, units)`); 4 would need 4 texcoord sets in the vertex format |

Result: **no link-time gaps** for AC's renderer (enforced mechanically: the test
script checks that all 113 `gl*` prototypes have definitions), and the only
behavioural gaps left are cosmetic (`fog`, `polygonmode`, `linewidth`) or
feature-gated (water reflection, two-sided stencil).

---

## 6. Design details

### 6.1 Vertex format and batching

Kept byte-identical to the xash variant so the shipped VP/FP binaries work:

```
offset 0  float x,y,z,w      (POSITION,  ATTR0)
offset 16 float u0,v0        (TEXCOORD0, ATTR8)
offset 24 float u1,v1        (TEXCOORD1, ATTR9)
offset 32 uint32 A8R8G8B8    (COLOR0,    ATTR3)
= 36 bytes
```

Immediate mode accumulates into `imm.buf[16384]` (576 KB) and flushes on
`glEnd`, on overflow, on `glClear`, at frame end and before any readback.
Quads, strips, fans and line loops are handed to the RSX **as-is**
(`GCM_TYPE_QUADS`, …) — the RSX understands them, so there are no CPU
triangulation passes.

Client arrays are expanded on the PPE into the same 36-byte format:

- `GL_UNSIGNED_BYTE` colours (`rendercubes.cpp`'s `vertex`) and `GL_FLOAT`
  colours both supported; missing arrays fall back to the current colour / zero
  texcoords.
- Indexed draws (`glDrawElements`, `glMultiDrawElements`, `glDrawRangeElements`)
  are expanded to un-indexed vertices. AC's indexed geometry is model triangles
  (a few thousand vertices per batch), so the extra vertex bandwidth is cheaper
  than staging index buffers and the second allocation pattern that comes with
  them. Revisit in Wave 4 if `vertmodel` shows up in a profile.
- Indexed expansion is what makes display lists replayable: the list stores the
  client-array pointers + a private copy of the indices, and replay re-expands.

### 6.2 Vertex ring (perf notes for RSX)

- 32 MB `rsxMemalign(128)` allocation, split into **2 segments of 16 MB**; a
  segment holds one whole frame (~466k vertices at 36 B). Segments alternate per
  frame, and each is fenced with a GCM backend label written at `end_frame`, so a
  frame never writes over data the GPU is still fetching.
- Never wraps mid-frame: an exhausted segment **drops** the draw and counts it
  (`vring.drops`). Silent corruption is worse than a dropped model.
- Every allocation is rounded up to 128 B (RSX vertex-fetch alignment), so batch
  starts are 128-byte aligned — this is why the test takes `ps3gl.vring.head`
  before drawing instead of assuming `n*36`.
- Sizing arithmetic: AC at 1080p is roughly 100k–200k verts/frame → 3.6–7.2 MB,
  i.e. under half of one segment. The xash port reported 1 MB overflowing on
  hardware and 16 MB holding ~466k verts; 16 MB/segment is the proven figure.
- One `rsxDrawVertexArray` per batch, with 4 attribute binds. Batch count, not
  vertex count, is the FIFO cost driver, so the HUD's per-quad state changes are
  what to watch: `ps3gl.stats.flushes` counts them per frame.
- Vertex data is **referenced by RSX offset, never copied into the command
  FIFO** — that is the point of the ring. A batch costs a handful of FIFO words
  (4 `rsxBindVertexArrayAttrib` + 1 draw) plus the state groups that changed. The
  GCM command buffer is sized by the video layer (`rsxInit(dma, 0x40000,
  0x40000)` = 256 KB per direction in the samples); if state churn overflows it,
  raise that before touching the ring.
- Texture uploads are PPE work, not RSX work: each `glTexImage2D` converts one
  mip level (64×64 RGBA → 16 KB of A8R8G8B8) and writes the block into RSX memory
  once. AC uploads level-by-level, so a mipmapped 256×256 texture is 9 calls and
  ~350 KB of conversion — a map-load cost, not a per-frame one.
- Frame pacing: `ps3gl_begin_frame()` waits on the ring fence of the segment it is
  about to reuse, so CPU/GPU overlap is one frame deep. The video layer's flip
  should also wait for a free buffer (the samples' `PS3_RSX_WaitForFreeBuffer`);
  the xash port feeds that wait time into `ps3gl_report_flip_wait()`, and AC's
  port will want the same line in its per-frame HUD.

### 6.3 TexEnv strategy (the port's main behavioural work)

State per TMU (`ps3gl_texenv_t`): `mode`, `rgb{combine, src[3], op[3], scale}`,
`alpha{…}`, `color[4]`.

1. A legacy `mode` (`GL_MODULATE`, `GL_REPLACE`, `GL_DECAL`, `GL_ADD`, `GL_BLEND`)
   is expanded into the equivalent combine, so the signature never depends on the
   `mode` field itself.
2. `ps3gl_texenv_signature()` packs each channel into 17 bits
   (`combine:3 | src0..2:2 each | op0..2:2 each | scale:2`) → 34 bits per TMU.
   Unknown enums produce 0 = "not expressible".
3. `ps3gl_shader_key()` looks the pair `(sig0, sig1)` up in a 9-row registry whose
   rows are transcriptions of AC's `setuptmu` strings (each row prints the AC call
   site it comes from).
4. Consequences: `ac.overbright2x` (world), `ac.particle_pair` (explosion),
   `ac.water_*` (water) are recognised exactly; anything new is counted in
   `stats.texenv_unknown`, logged with both signatures, and drawn with the
   modulate program so the frame still renders.

`GL_RGB_SCALE` handling: no shipped fragment program can scale, so the overbright
×2 is **folded into the emitted vertex colour** (`ps3gl_scale_color`, RGB only —
`GL_RGB_SCALE` never touches alpha). Trade-off: values above 1.0 saturate at the
fold instead of staying HDR until the blend, so a blown-out wall clips slightly
earlier than on desktop GL. The fix is one extra `ac_fp_overbright2.fcg` with a
`scale` uniform; until then this is a deliberate, documented approximation.

### 6.4 Fog (tracked, not applied)

`glFogf/Fogi/Fogfv` and `GL_FOG` are stored faithfully (AC reads nothing back,
but the null build and the HUD can inspect them). Applying them needs either:

- a `fog_color`/`fog_params` uniform patched into every fragment program (the VP
  can compute the fog factor and pass it as a varying), or
- a second VP/FP permutation selected by a `fog_enabled` bit in the shader key.

Wave-2 recommendation: add the uniform to the two programs that matter (world
`modulate`/`overbright2x` and the water pair) and gate it on `ps3gl.fog.enabled`.
Fog in AC is linear (`GL_LINEAR`, start/end from the map's `fog` setting), so the
math is one `mix()` in the FP.

---

## 7. Shader inventory

### 7.1 What exists

| Slot | Source | State |
|---|---|---|
| shared VP | `q3_vp.vcg` | binary shipped; transforms by `mvp`, passes colour + `tc0`/`tc1` |
| `coloronly` | `q3_fp_coloronly.fcg` | shipped |
| `modulate` | `q3_fp_modulate.fcg` | shipped |
| `overbright2x` | reuses `modulate` | shipped (×2 folded on CPU, §6.3) |
| `replace`, `decal`, `add`, `blend` | `q3_fp_*.fcg` | shipped |
| `dual_modulate` | `q3_fp_modulate2.fcg` | shipped (tex0×tex1, the lightmap-style pass) |
| `interp_const` (water) | — | **to author** (spec in `src/ps3gl/shaders/README.md`) |
| `mod_alpha` (explosion) | — | **to author** (same) |

Missing programs do not break anything: `ps3gl_apply_shader()` binds `modulate`
and increments `stats.texenv_unknown`.

### 7.2 How `compile_shaders.sh` works

`src/ps3gl/shaders/compile_shaders.sh` (copied from the xash variant):

1. find `cgcomp` (PSL1GHT) and `cgc.exe` (NVIDIA Cg Toolkit 3.1, 32-bit) — the
   two-step split exists because modern 64-bit `cgcomp` needs a 64-bit `cg.dll`
   that NVIDIA no longer ships;
2. `cgc -profile vp40 q3_vp.vcg → .asm` then `cgcomp -a -v .asm → .vpo`;
3. same for each `q3_fp_*.fcg` with `-profile fp40` / `cgcomp -a -f` → `.fpo`;
4. a `python3` block rewrites `../ps3gl_shader_data.h` with one
   `static const unsigned char shader_*_data[] __attribute__((aligned(16)))`
   plus `_size` per binary;
5. if `cgcomp`/`cgc` are missing it writes a stub header with
   `PS3GL_SHADERS_AVAILABLE 0` and exits 0 — the library then compiles but every
   draw is invisible, which is the loud "shaders not built" signal the samples use.

### 7.3 Must we precompile into C arrays? **Yes.**

- The console build must not depend on `cgc.exe`/Python at build time, and Cg
  Toolkit 3.1 is a 32-bit Windows install that is not part of the toolchain T02
  proves.
- Deterministic binaries: the blobs are the ones validated on hardware by two
  shipped ports; regenerating them on a developer machine can silently change
  register allocation.
- No runtime file I/O for shaders (matters for a `.self` with a user-supplied
  data dir).
- Cost is trivial: the whole set is ~1.2 KB of arrays.

So `ps3gl_shader_data.h` stays checked in, regenerated only when a `.fcg` changes,
exactly like the xash port.

---

## 8. Wave-2 integration plan

### 8.1 The include-path trick (how `src/*.cpp` reaches ps3gl)

AC's `src/platform.h:44-56` does, for every non-standalone build:

```c
#define GL_GLEXT_LEGACY
#define __glext_h__
#include <SDL_opengl.h>
#undef __glext_h__
#include "GL/glext.h"
```

On PS3 there is no system GL and `SDL_PSL1GHT` ships no `SDL_opengl.h`. Put
`src/ps3gl/include` **ahead of** SDL's include dir in the PS3 build:

```make
# build/Makefile.ps3 (T06 owns the file; this is the required fragment)
CFLAGS += -I$(ROOT)/src/ps3gl/include -I$(ROOT)/src/ps3gl
```

`src/ps3gl/include/SDL/SDL_opengl.h` then satisfies `#include <SDL_opengl.h>`,
`src/ps3gl/include/GL/gl.h` supplies every type/constant/prototype, and
`src/ps3gl/include/GL/glext.h` the PFN typedefs. No AC source line changes. The
same include dir must **not** be on the host build's path (the host build keeps
using the real GL).

Two details that will bite if missed:

- `gl.h` wraps its prototypes in `extern "C"`; ps3gl is C and AC is C++, so
  without that the console link fails on every `gl*` symbol (caught here by
  compiling the test as C++).
- `src/ps3gl/host/` must never be on the PS3 include path (it would shadow
  PSL1GHT's `rsx/rsx.h`).

The test proves this path works: it includes `<SDL/SDL_opengl.h>` + `GL/glext.h`
exactly the way `platform.h` does.

### 8.2 What `main.cpp` must call instead of `SDL_GL_CreateContext`

Drawn from `vendor/samples/qgl_ps3.c` + `xash3d-platform-ps3/` (the sequence the
two shipped ports use):

```c
/* 1. RSX bring-up (replaces SDL_GL_CreateContext + SDL_GL_SetAttribute) */
videoState *vs = (videoState *)videoInit();   /* rsxInit(dma, 0x40000, 0x40000, &ctx) */
/*    ps3gl never owns the context: it takes the gcmContextData from here.    */

/* 2. ps3gl with the real surface size */
ps3gl_init(ctx, screenw, screenh);

/* 3. per frame, instead of SDL_GL_SwapBuffers() */
for (;;) {
    ps3gl_begin_frame();      /* fence wait, deferred frees, ring segment flip */
    ...AC's existing draw code, unchanged...
    ps3gl_end_frame();        /* flush batch, write the ring fence label */
    videoFlip();              /* rsxSetFlip / vsync, then present */
}

/* 4. teardown */
ps3gl_shutdown();
videoExit();
```

`SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER/…)` calls in `main.cpp` become no-ops
(keep them; they are harmless), and `SDL_GL_GetProcAddress` becomes:

```c
void *getprocaddress(const char *name)          /* rendergl.cpp:28 */
{
#ifdef PS3
    void *p = ps3gl_GetProcAddress(name);
    if (p) return p;
#endif
    return SDL_GL_GetProcAddress(name);
}
```

`ps3gl_GetProcAddress` answers all ten entry points `gl_checkextensions()`
probes (`glActiveTextureARB`, `glClientActiveTextureARB`,
`glMultiTexCoord2fARB`, `glMultiTexCoord3fARB`, `glMultiDrawArraysEXT`,
`glMultiDrawElementsEXT`, `glDrawRangeElementsEXT`, `glActiveStencilFaceEXT`,
`glStencilOpSeparateATI`, `glStencilFuncSeparateATI`), so every `hasMT/hasMDA/
hasDRE/hasST2/hasSTS` flag is decided by the extension string instead of by a
NULL pointer.

Also required: the video layer must provide
`void *PS3_RSX_GetColorBuffer(uint32_t *pitch, uint32_t *w, uint32_t *h)`
(screenshots and `glCopyTexSubImage2D`) — the same handshake the xash port uses
for `VID_ScreenShot`.

### 8.3 Per-file integration order

Each step ends with something observable, so a failure is localised.

| Order | Files | What to change | Gate |
|---|---|---|---|
| 1 | `build/Makefile.ps3`, `build/config.mk` | add `src/ps3gl/*.c` to the object list + the include dir from §8.1 | `ppu-g++` links cleanly |
| 2 | `main.cpp` | RSX init/`ps3gl_init`/`begin_frame`/`end_frame`/flip (§8.2), `getprocaddress` shim | client starts, black screen, no crash; `ps3gl` init log on debugnet |
| 3 | `rendergl.cpp` | nothing but the proc-address shim; verify `gl_checkextensions()` reports the ps3gl strings | console log shows `Renderer: ps3gl (RSX/GCM)` and `GL_MAX_TEXTURE_UNITS_ARB=2` |
| 4 | `texture.cpp` | nothing (it only uses core calls) — but check mip/filters | textures load; untextured world means a bad `gcmTexture` |
| 5 | `rendercubes.cpp` | nothing: client arrays + `glMultiDrawArraysEXT` | first map frame with vertex colours |
| 6 | `rendergl.cpp` (world passes) | nothing; check `setuptmu(0,"T * P x 2")` selects `overbright2x` | world lighting matches desktop GL |
| 7 | `renderhud.cpp`, `rendertext.cpp` | nothing (immediate mode + ortho) | HUD, crosshair, console text |
| 8 | `renderparticles.cpp` | nothing; check the `mod_alpha` fallback count on the HUD | particles draw (colour math approximate until §7.1's FP exists) |
| 9 | `rendermodel.cpp` + `vertmodel.h` | nothing; verify display lists (`statlist`) record once and replay | mapmodels + player models |
| 10 | `shadow.cpp` | nothing: single-face stencil path | shadow volumes appear; if they leak, check `GL_STENCIL_TEST` ordering |
| 11 | `water.cpp` | **feature-gated**: needs the `GL_TEXTURE` matrix (done) + `ac_fp_interp_const` + `ARB_fragment_program` in the extension string | add the two things together, or not at all |

Rule for the whole wave: change **no** renderer file unless a step says so. Every
one of AC's calls is already answered; the work is wiring, not porting.

### 8.4 Verification per step

- Host: `sh tools/tests/glshim_test.sh` must stay green (it is the regression net
  for the shim itself).
- Console: the `ps3gl` log lines at init (`vertex ring`, `shaders: N programs`)
  plus a per-frame HUD line from `ps3gl_stats()` (batches, verts, ring bytes,
  texenv fallbacks) — cheap and enough to localise "nothing on screen" to
  "no draws", "no shaders" or "no texture".
- RPCS3 screenshot (`glReadPixels` path) as the first end-to-end image.

---

## 9. Risks and mitigations

| # | Risk | Impact | Mitigation |
|---|---|---|---|
| R1 | **Overbright is approximated** by folding ×2 into the vertex colour; values >1 clip early | highlights slightly duller than desktop GL | one `ac_fp_overbright2.fcg` + `scale` uniform (spec'd in `shaders/README.md`); the fold is already isolated in `ps3gl_rs_scale_rgb()` |
| R2 | **Texture matrix on the CPU** divides per vertex, so a projective water matrix is not perspective-correct across a triangle | water reflection warps on large polys | AC subdivides water (`watersubdiv`), and water is feature-gated in Wave 2; the proper fix is a `q` attribute + a new VP when `cgcomp` runs |
| R3 | **Fog not applied** | no aerial perspective in big maps | §6.4 uniform plan; purely visual |
| R4 | **Missing water/explosion FPs** | colour math wrong for those two effects | fallback is visible and counted (`texenv_unknown`), programs specified |
| R5 | **Two-sided stencil not advertised** → AC uses the two-pass path | more geometry in the shadow pass | single-face path is correct; enabling two-side later needs a per-face stencil flip, not new API |
| R6 | **Ring exhaustion drops draws** | missing geometry in one frame | 16 MB/segment (~466k verts) vs AC's ~100–200k; drops are counted and logged, and the HUD exposes `vring.drops` |
| R7 | **Indexed draws expanded on the PPE** | extra vertex bandwidth for models | AC's model batches are small; Wave-4 optimisation is an index-buffer path via `rsxDrawIndexArray` (already mirrored in the host headers) |
| R8 | **PS3 build untested until T02 lands the toolchain** | the console path (real `rsx*` prototypes, `gcmTexture` field names) is compile-unverified | the sample's calls are the source of the mirror headers; only field **names** are relied on (assigned by name), and §8.3 step 1 compiles it first |
| R9 | **`glGetTexImage`/`glReadPixels` rely on `PS3_RSX_GetColorBuffer`** | screenshots/mapshot need the video hook | contract documented in §8.2; null build degrades to a fill instead of crashing |
| R10 | **Vertex colours are 8-bit** | the overbright fold loses precision in dark areas | AC stores light as bytes too; once R1's FP exists the ×2 moves into the shader and this is identical to a shader multiplying the same byte |

---

## 10. Verification

Host toolchain: MinGW-w64 gcc/g++ 15.1.0 at `/c/mingw64/bin`. The library is
compiled as **C** (it is C), the test as **C++** on purpose (AC is C++ and
includes these headers), then linked with g++.

```
$ sh tools/tests/glshim_test.sh
== compiling ps3gl (C, null build)
   ps3gl_draw.c             ok
   ps3gl_glapi.c            ok
   ps3gl_list.c             ok
   ps3gl_main.c             ok
   ps3gl_matrices.c         ok
   ps3gl_shaders.c          ok
   ps3gl_states.c           ok
   ps3gl_textures.c         ok
   ps3gl_vertices.c         ok
== compiling the test (C++)
   glshim_test.c          ok
== header/definition completeness
   113 declared GL entry points, all defined
== linking
   .../tools/tests/bin/glshim_test
== running

[ps3gl] vertex ring: 33554432 bytes (2 x 16777216)
[ps3gl] shaders: 10 program slots, 9 texenv combos registered
[ps3gl] init 1280x720 (no GCM context: null mode)
[ps3gl] NOTE: glReadPixels has no colour buffer (host null build or pre-first-frame); filled 0x20
ps3gl host-null test (PS3GL_HOST_NULL)
-------------------------------------
  ok    all 10 extension entry points resolve through ps3gl_GetProcAddress
  ok    extension string present
  ok    advertises ARB_texture_env_combine (AC's overbright gate)
  ok    advertises ARB_multitexture (AC's water/particle gate)
  ok    does not advertise ARB_fragment_program (water stays gated)
  ok    modelview stack starts at depth 0
  ok    projection stack starts at depth 0
  ok    ortho[0] = 2/(r-l) (got 0.001563 want 0.001563)
  ok    ortho[5] = 2/(t-b) (got -0.002778 want -0.002778)
  ok    ortho[10] = -2/(f-n) (got -1.000000 want -1.000000)
  ok    ortho[12] = -(r+l)/(r-l) (got -1.000000 want -1.000000)
  ok    ortho[13] = -(t+b)/(t-b) (got 1.000000 want 1.000000)
  ok    clip.w (ortho, w=1) (got 1.000000 want 1.000000)
  ok    clip.x/ndc through MVP (got -0.828125 want -0.828125)
  ok    clip.y/ndc through MVP (got 0.805556 want 0.805556)
  ok    frustum[0] (got 0.100000 want 0.100000)
  ok    frustum[11] (got -1.000000 want -1.000000)
  ok    frustum[10] (got -1.002002 want -1.002002)
  ok    frustum[14] (got -0.200200 want -0.200200)
  ok    perspective clip.w = -z (got 10.000000 want 10.000000)
  ok    perspective z_ndc (got 0.981982 want 0.981982)
  ok    push advances depth to 1
  ok    translate after push (got 5.000000 want 5.000000)
  ok    translate after push (z kept) (got -10.000000 want -10.000000)
  ok    pop restores depth 0
  ok    pop restores translation (got 0.000000 want 0.000000)
  ..    diffuse: texture 1 (4x4)
  ok    quad produced exactly 1 batch
  ok    quad produced exactly 4 verts
  ok    quad selected the modulate program
  ok    modulate key counted once
  ok    first emitted vertex x (got 0.000000 want 0.000000)
  ok    first emitted vertex u0 (got 0.000000 want 0.000000)
  ok    vertex color packs to A8R8G8B8 0xFFFFFFFF
  ..    lightmap: texture 2 (4x4)
  ok    dual-TMU lightmap pass selected dual_modulate (tex0*tex1)
  ok    dual_modulate key counted once
  ok    strip added 3 verts
  ok    two batches so far
  ok    AC setuptmu(0,"T * P x 2") resolved to overbright2x
  ok    rgb scale 2 is live (got 2.000000 want 2.000000)
  ok    AC explosion texenv pair resolved to mod_alpha
  ok    scissor enabled
  ok    scissor origin stored
  ok    scissor size stored
  ok    blend enabled
  ok    glBlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA) mapped to GCM factors
  ok    texture matrix scaled u0 by 0.5 (got 1.000000 want 1.000000)
  ok    texture matrix scaled v0 by 0.25 (got 1.000000 want 1.000000)
  ok    texture matrix stack depth 0
  ok    overbright folded into vertex color (0x808080ff, want 0x808080ff)
  ok    no texenv fallbacks in this frame
  ok    glGenLists returns a name
  ok    display list recorded 1 command
  ok    compilation did not draw
  ok    glCallList replayed the command
  ok    replay went through the array path (1 batch)
  ok    direct indexed draw counted
  ok    glReadPixels filled the caller's buffer (null build)
  ok    state block still coherent after fog
  ok    fog enabled, linear
  ok    fog start stored (got 64.000000 want 64.000000)
  ok    fog end stored (got 256.000000 want 256.000000)
  ok    fog colour round-trips (got 0.700000 want 0.700000)
  ok    glIsEnabled(GL_FOG)
  ok    frame reported vertices
  ok    peak batch size recorded
  ok    ring bytes consumed
  ok    ring peak watermark recorded
  ok    RSX commands were emitted (and neutralized)

counters
--------
  batches (immediate)  : 2
  array draws          : 2
  list draws           : 1
  vertices             : 20
  peak batch verts     : 6
  ring bytes this frame: 720 of 16777216 per segment
  texenv fallbacks     : 0
  program counts       : modulate=3 overbright2x=1

68 checks, 0 failure(s)
```

What this proves beyond "it runs":

- ortho/frustum are **numerically** right, and a known point transformed through
  `proj × modelview` (read back through the transposed MVP the VP consumes)
  matches an analytic result — so the stack, the multiply order and the
  transpose are all correct;
- push/pop depth and restore;
- the AC texenv strings resolve to the intended programs (`overbright2x`,
  `particle_pair`, `dual_modulate`) — the registry is exercised with the real
  `glTexEnvi` pname sequences, not with hand-built state;
- overbright folding is RGB-only and lands exactly on `0x808080ff`;
- the texture matrix really transforms emitted texcoords;
- display-list compile/replay and the indexed path each produce one batch;
- RSX emission was reached (`ps3gl_host_rsx_calls > 0`);
- the **drop-in headers** work from AC's side: the test includes
  `<SDL/SDL_opengl.h>` + `GL/glext.h` exactly the way `src/platform.h` does (so
  the include-path shadow is exercised, not described), declares all ten
  extension pointers with AC's own typedefs, and resolves them through
  `ps3gl_GetProcAddress` — 10/10 hit;
- the extension string gates AC's features the way §5 row 16 intends
  (`ARB_texture_env_combine` + `ARB_multitexture` present,
  `ARB_fragment_program` absent);
- fog entry points exist and round-trip (`glFogi`/`glFogfv`/`glGetFloatv`);
- **symbol completeness**: the script statically checks that every one of the
  113 `gl*` prototypes in the drop-in header has a definition, so the "no
  link-time gaps" claim in §5 is enforced by the build rather than assumed.

Reproduce: `sh tools/tests/glshim_test.sh` (exit code 0 on success; the build
output goes to the git-ignored `tools/tests/bin/`).

---

## 11. Open items for Wave 2+

1. `ac_fp_interp_const.fcg` + `ac_fp_mod_alpha4.fcg` (specs in
   `src/ps3gl/shaders/README.md`) and the `env0/env1` uniform upload
   (`rsxFragmentProgramGetConst` + a dirty flag in `ps3gl_tmu_t`).
2. Fog: uniform or VP permutation (§6.4).
3. `ac_fp_overbright2.fcg` to replace the CPU fold (R1).
4. `PS3_RSX_GetColorBuffer` in the video layer (§8.2).
5. Compile the library with `ppu-gcc`/`ppu-g++` once T02 lands the toolchain
   (R8) — the expected breakages are `gcmTexture` field names and `rsx*`
   prototype arity, both mechanical.
6. `watersubdiv` tuning if R2 is visible before the `q`-attribute VP exists.
7. Optional: index-buffer path for `vertmodel` (R7); `glPolygonMode(GL_LINE)`
   for the editor.

---

## 12. Security fixes (wave 4)

Source: the Sunfire review of waves 1+2
(`.sunfire/runs/20261204-183634-106a89/report.md`, findings 1, 2 and 5). All three
were in this subsystem's own code, all three turn data the game downloads from a
server (map geometry, `.md2`/`.md3` models, package images) into out-of-bounds
memory access on the PPU, and all three are fixed here with a regression test each.

The threat model is worth stating, because it is what makes these worse than the
same bugs would be in a desktop GL driver: this shim implements GL **on the CPU**.
A driver hands an index buffer to the GPU, which discards out-of-range vertices;
`ps3gl_expand_client_arrays()` dereferences them itself. Likewise a driver's
texture upload writes into a GPU-side allocation the CPU never addresses again,
while `convert_level()` writes RSX memory the PPU addresses directly.

### 12.1 HIGH — mip-chain under-allocation in `glTexImage2D` (`ps3gl_textures.c`)

- **Bug:** the block for a whole mip chain was sized with `total_size()`, which
  summed `level_size(w >> i, h >> i)` with **unclamped** shifts, while the
  per-level write offset used dimensions **clamped to 1** (`if (lw < 1) lw = 1`)
  and `texture.cpp:139-140` uploads the clamped sizes. For any non-square
  mipmapped image the two disagree: the raw shift reaches 0 first on the short
  side, so those levels contribute 0 bytes to the allocation while the offset
  loop still reserves 1-pixel rows for them. The last levels then sit at or past
  the end of the block and `convert_level()` writes image texels there.
  Example, 100x37: allocation 19,552 bytes, last level's offset also 19,552 —
  the write starts one past the block. 128x64 overflows by 4 bytes, 4096x2 by
  4,096, and the content written is attacker-chosen pixels.
- **Fix:**
  - one clamped rule, used by everything: `level_dim(d, i) = max(1, d >> i)`
    (`ps3gl_textures.c:29`), `level_bytes()` in 64-bit (`:37`), and
    `ps3gl_texture_chain_bytes()` (`:54`) as the single sizing authority;
  - `glTexImage2D` level 0 validates the request before allocating: side
    <= `PS3GL_MAX_TEXTURE_DIM` (4096, the largest the RSX can sample) and chain
    <= `PS3GL_MAX_TEXTURE_BYTES` (32 MB, a quarter of the ring, with room for the
    surfaces and dozens of other textures) — `:352`/`:359`;
  - level > 0 is validated against the block that actually exists: the level
    must be inside the chain, its slot `[off, off + level_bytes(level dims))`
    must be inside the chain, and the uploaded dimensions must fit the slot
    (`:405-425`). Anything else is refused with a warning, never clamped;
  - the old block is only freed **after** the new size passes those checks (the
    previous code freed it first and left `t->data` dangling if the allocation
    then failed).
- **Also fixed in the same file:** `glTexSubImage2D` and `glCopyTexSubImage2D`
  wrote into level 0 with no bound on `xoff/yoff/w/h`; both now require
  `xoff+w <= width`, `yoff+h <= height` (finding 1's LOW companion).

### 12.2 HIGH — 32-bit wrap in `ps3gl_vring_alloc` (`ps3gl_vertices.c`)

- **Bug:** `uint32_t bytes = (uint32_t)count * PS3GL_VERTEX_SIZE;` wraps for
  `count >= 119,304,649`. The segment check then validated the *wrapped* value
  and returned a pointer into the 16 MB segment, while the callers wrote the
  unwrapped size: `ps3gl_draw_vertices()` memcpy'd `count * 36` bytes and
  `ps3gl_expand_client_arrays()` wrote `count` vertices. At
  `count = 119,304,648` the product is exactly 32 — a 32-byte reservation, then
  a 4 GB write. Counts come from `md3.h` headers and map geometry, i.e. from
  files a server can hand the client.
- **Fix** (`ps3gl_vertices.c:89`):
  - the product is computed in `uint64_t` and compared against the segment
    before the cast (`:103-110`);
  - the count is rejected above `PS3GL_MAX_BATCH_VERTS` (one ring segment,
    466,033 vertices) and for `count <= 0` (`:100`);
  - `ps3gl_vring_alloc_raw()` checks `head > capacity || bytes > capacity - head`
    so the bump itself cannot wrap (`:68`);
  - the same ceiling is applied at the API boundary, in
    `draw_client_geometry()` (`ps3gl_draw.c:335`) — before the display-list
    recorder copies the index data — so no caller can reach the ring with a
    count that could never be emitted.

### 12.3 MEDIUM — unchecked index buffer in `ps3gl_expand_client_arrays` (`ps3gl_draw.c`)

- **Bug:** `idx` (from `glDrawElements`' index buffer) and `first + i` (from
  `glDrawArrays`) were used to form `vptr + idx * vstride` and dereferenced, with
  nothing to bound them: `ps3gl_array_ptr_t` stored only
  ptr/size/type/stride. `vertmodel.h:553` feeds that index buffer straight out of
  a downloaded `.md3`/`.md2`, and map auto-download is on by default, so a
  malicious server could make the client read at an attacker-chosen offset — up
  to 2 MB past the array with a 16-bit index, gigabytes with a 32-bit one, since
  the value was also cast to `int` (0x80000000 became a huge offset).
- **Fix** (`ps3gl_draw.c:230-275`):
  - `ps3gl_array_ptr_t` gained `count`, the element count of the bound array
    (`ps3gl.h`), so a declaration travels with the array pointer and is
    snapshotted by display lists;
  - `ps3gl_set_vertex_count()` declares it; `glVertexPointer()` clears it,
    because a declaration belongs to one array;
  - indexed path: every index is checked against the declared count, or against
    `PS3GL_MAX_ARRAY_VERTS` (65,536 — no AC client array is larger, and every
    index AC passes is 16-bit) when none was declared; a 32-bit index that does
    not fit an `int` is refused; a rejected draw submits nothing and is logged
    once, with the count and the limit;
  - non-indexed path: `first >= 0` and `first + count <= PS3GL_MAX_BATCH_VERTS`
    in 64-bit arithmetic, so a corrupt `strips.first[i]` (`rendercubes.cpp:42`)
    cannot walk off the array either.

### 12.4 Test evidence

`tools/tests/glshim_test.c` section 13c adds 38 checks (68 -> 106) with the
malicious inputs from the report. They do not depend on a sanitizer, because the
host `rsxMemalign()` mirror over-allocates by the alignment, which hides small
overruns from ASan; they verify the arithmetic and the contents instead:

| Check | Old code | Fixed code |
|---|---|---|
| `100x37` mip chain: size == last slot's end | FAIL (19,552 vs 19,556) | ok |
| each level's first texel at its slot offset, inside the block | FAIL (levels 6 writes past) | ok |
| level past the end of the chain refused | FAIL (accepted) | ok |
| level larger than its slot refused, slot unchanged | FAIL (converted over the next slot) | ok |
| `36 * 119304648 == 32`, that count refused | FAIL (32-byte reservation accepted) | ok |
| 119,304,648-vertex `glDrawElements` drops, reads no index | FAIL (wild read) | ok |
| index 9999 into a 4-vertex array | FAIL (dereferenced) | ok |
| `0x80000000` 32-bit index | FAIL (dereferenced as huge offset) | ok |
| `glDrawArrays(first = 0x40000000)` | FAIL (dereferenced) | ok |
| display list replays the declared count | n/a (no count existed) | ok |

Reproduce:

```text
sh tools/tests/glshim_test.sh
  ... 106 checks, 0 failure(s)        (68 before this wave)
```

The "old code" column is measured, not assumed: the same test source was built
against the pre-fix `ps3gl_{textures,vertices,draw}.c` from git (plus stubs for
the two new symbols) and printed those failures; the fixed build prints 106/0.
Under `-fsanitize=address` the pre-fix build stops even earlier, inside the
host allocator mirror (see the note below), which is why the checks above are
arithmetic and content based rather than redzone based.

```text
# -fsanitize=address works for the audio shim but not yet for ps3gl: the host
# RSX mirror writes its allocation bookkeeping 8 bytes before the aligned
# pointer (src/ps3gl/host/rsx/rsx.h:196), so ASan stops inside the mirror during
# ps3gl_init() before any shim code runs. One-line fix, tracked in 12.6.
# (if a Windows checkout restored CRLF endings, `dos2unix tools/tests/glshim_test.sh`
#  first: WSL's sh rejects a CRLF script)
scripts/wsl.sh -c 'ASAN=1 CC=gcc CXX=g++ sh tools/tests/glshim_test.sh'
```

`glTexSubImage2D`/`glCopyTexSubImage2D` bounds are covered by the same section
(patch past the level width, past the level height, and one in range that still
applies).

### 12.5 Renderer-integration consequence

`ps3gl_set_vertex_count()` is the tightening knob and **the port does not call it
yet** (that wiring lives in `varray.h`/`vertmodel.h`, outside this wave's files).
Until it does, indexed draws are validated against the 65,536 default, which is
exact for everything AC draws today (every index AC passes is 16-bit) and bounds
the read to 2 MB instead of gigabytes. Declaring the real model vertex count makes
the check exact; that is the first open item below.

### 12.6 Open items from this wave

1. **`src/ps3gl/host/rsx/rsx.h:196` allocator bookkeeping** - `rsxMemalign()`
   writes `*(void **)(aligned - sizeof(void *))` into a block allocated as
   `malloc(size + align)`, which is out of bounds whenever the malloc lands
   within 8 bytes of the alignment; ASan reports it on every run, before any shim
   code executes. Allocate `size + align + sizeof(void *)`. (That file is not in
   this wave's scope.)
2. **Declare the client-array vertex count** in `varray.h`/`vertmodel.h`:
   `ps3gl_set_vertex_count()` right after `glVertexPointer()`, in `varray::end()`
   (`numvertexes`) and in `vertmodel.h`'s model draw. With that, an index outside
   the real array is refused exactly rather than at the 65,536 ceiling.
3. Keep the 32-bit index refusal in mind if a future model loader uses
   `GL_UNSIGNED_INT` indices: `PS3GL_MAX_ARRAY_VERTS` would then need to be
   raised deliberately, not silently.
