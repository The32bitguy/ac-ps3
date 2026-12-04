# ps3gl shaders

Shader inventory for the AC PS3 renderer. Everything here is Cg compiled offline
to RSX microcode; nothing is compiled at run time on the console.

## What is in this directory

| File | Slot | State |
|---|---|---|
| `q3_vp.vcg` / `.vpo` | shared vertex program | **shipped** (copied from the xash3d ps3gl variant) |
| `q3_fp_coloronly.fcg` / `.fpo` | `coloronly` (no texture) | shipped |
| `q3_fp_modulate.fcg` / `.fpo` | `modulate`, `overbright2x` (x2 folded on CPU) | shipped |
| `q3_fp_replace.fcg` / `.fpo` | `replace` | shipped |
| `q3_fp_decal.fcg` / `.fpo` | `decal` | shipped |
| `q3_fp_add.fcg` / `.fpo` | `add` | shipped |
| `q3_fp_blend.fcg` / `.fpo` | `blend` | shipped |
| `q3_fp_modulate2.fcg` / `.fpo` | `dual_modulate` (tex0 * tex1) | shipped |
| — (missing) | `interp_const` (water) | **to author** |
| — (missing) | `mod_alpha` (explosion) | **to author** |

The compiled blobs are embedded as C arrays in `../ps3gl_shader_data.h`, which
`ps3gl_shaders.c` includes. That header is generated and checked in, so a normal
PS3 build never needs the Cg toolchain (see `docs/renderer-architecture.md`,
"must we precompile: yes").

## Rebuilding after adding or editing a shader

```
# needs: PSL1GHT cgcomp + NVIDIA Cg Toolkit 3.1 (cgc.exe, 32-bit)
cd src/ps3gl/shaders && ./compile_shaders.sh
```

The script compiles `q3_vp.vcg` (profile vp40) and the `q3_fp_*.fcg` list
(profile fp40), then rewrites `../ps3gl_shader_data.h` with the byte arrays. To
add a program, add its source here and add the name to the `for fp in ...` list
and the `files` table near the end of `compile_shaders.sh`.

## The two missing fragment programs

Both are needed for visuals only: `ps3gl_shaders.c` falls back to
`q3_fp_modulate` and counts the fallback (`ps3gl.stats.texenv_unknown`), so the
game runs and the HUD/water/explosion geometry are all drawn — just with the
wrong colour math.

### `ac_fp_interp_const.fcg` — water refract/reflect

AC sets, per TMU (water.cpp:147,157,167):

```
TMU0 refract:  rgb = INTERPOLATE(CONSTANT, TEXTURE, CONSTANT.a)
               alpha = MODULATE(TEXTURE.a, PREVIOUS.a)
TMU1 refract:  rgb = INTERPOLATE(PREVIOUS, TEXTURE, PRIMARY.a)
               alpha = MODULATE(TEXTURE.a, PREVIOUS.a)
TMU0 reflect:  rgb = INTERPOLATE(TEXTURE, CONSTANT, PRIMARY.a)
               alpha = MODULATE(CONSTANT.a, 1-PREVIOUS.a)
```

Inputs: `float4 color : COLOR0`, `float2 tc0 : TEXCOORD0`, `float2 tc1 : TEXCOORD1`,
`uniform sampler2D tex0, tex1`, `uniform float4 env0, env1` (the
`GL_TEXTURE_ENV_COLOR` of each TMU — ps3gl tracks it in
`ps3gl.tmu[i].env.color`, and **still needs to upload it** with
`rsxSetFragmentProgramParameter`; that upload is the other half of this task).

Output: `out float4 oColor : COLOR`.

Note the blend factor AC uses with this pass (`glBlendFunc(GL_ONE,
GL_SRC_ALPHA)`), so `oColor.a` matters: keep it as the alpha expression above.

### `ac_fp_mod_alpha4.fcg` — explosion

```
TMU0: rgb = PRIMARY * TEXTURE,            alpha = REPLACE(PRIMARY.a)
TMU1: rgb = PREVIOUS * TEXTURE.a * 4,     alpha = PREVIOUS.a * TEXTURE.a * 4
```

`GL_RGB_SCALE 4` / `GL_ALPHA_SCALE 4` on TMU1 are part of the program (no extra
uniform). Note the x4 result is meant to saturate into the additive blend AC sets
for this pass (`glBlendFunc(GL_ONE, GL_ONE)` style glow), so do not clamp early.

## Uniform plumbing ps3gl still needs

`ps3gl_shaders.c` currently patches only the shared `mvp` constant (and only when
the matrix generation changes). For the two programs above it will also need:

- `rsxProgramConst` lookups for `env0`/`env1` at load time (`rsxFragmentProgramGetConst`),
- a dirty flag on `ps3gl.tmu[i].env.color` (already a plain member; a `dirty`
  bit next to `env` is the cheap way),
- the upload itself in `ps3gl_apply_shader()`.
