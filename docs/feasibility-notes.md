# Feasibility notes (from prior analysis session)

Verdict: **viable, and well-suited — but it is a real renderer port, not a
recompile.** Multi-month single-developer effort for a playable build; a
dedicated-server-only build is a weekend-to-weeks job.

## In our favour

- License: Cube engine is zlib-style (clause 4: no relicensing). Media is not
  covered → ship engine-only binary, read data from the user's own package
  (same approach as the AC3DS port).
- Precedent: AC3DS (rzkowskii/AC3DS) is a full AC 1.3.0.2 port to New 3DS:
  all 44 maps, bots, stencil shadows, water refraction, demo playback,
  cross-play on stock protocol 1300 with PC servers. Proves game logic,
  netcode and asset pipeline port to constrained non-x86 homebrew.
- Codebase shape: ~57.5k LOC C++ in `source/src`, essentially no STL, almost
  no exceptions, only ~13 `_WIN32/__APPLE__/__linux` guards. PPU (3.2 GHz
  in-order, Cell BE) is far above a 2004-era game's needs.
- Networking: ENet (bundled in `source/enet`), endian-safe
  (`ENET_HOST_TO_NET_*`), over lv2 BSD sockets which PSL1GHT provides.
- Libraries: ps3libraries ships SDL2 (shagkur's SDL_PSL1GHT), zlib, libpng,
  libjpeg, libvorbis/libogg, tiny3d, ps3soundlib, mbedtls, pthread-emb-ps3.
- GL backend: RSXGL (gzorin/RSXGL) implements OpenGL 3.1 core on the RSX for
  PSL1GHT, embeds Mesa's GLSL compiler, actively maintained (RetroArch).
- Input: PSL1GHT has `io/kb.h` and `io/mouse.h` → USB keyboard + mouse
  available. Big advantage over 3DS port.
- Testing: RPCS3 emulator is available on the dev machine
  (`%USERPROFILE%\Downloads\rspc3\rpcs3.exe`) — can run unsigned ELF/SELF in
  RPCS3 without a real console for most rendering/logic testing.

## Main costs

1. **Renderer — ~80% of the work.** AC is pure fixed-function immediate mode:
   43 glBegin / 38 glEnd / 59 glVertex3f / 77 glVertex2f, matrix stacks,
   `GL_ARB_texture_env_combine` for lightmaps, zero shaders/VBOs/display
   lists. The RSX has no fixed function; RSXGL is core-profile 3.1 (no
   immediate mode; client-side vertex arrays not implemented per its STATUS).
   → Need a GL1-emulation shim emitting batched buffers + generated GLSL
   (what AC3DS wrote as an OpenGL 1.x layer over Citro3D), or a direct
   RSX/tiny3d rewrite of rendergl/renderhud/renderparticles/rendertext/shadow.
2. **No GL context from SDL.** PSL1GHT SDL2 video backend has no
   SDL_PSL1GHTopengl; wire the RSXGL context ourselves around AC's
   `SDL_GL_SetAttribute`/context code in `main.cpp`.
3. **Big-endian PPU vs little-endian asset format.** `.cgz` maps dump raw host
   structs (`f->write(&tmp, sizeof(header))`, `memcpy(..., sizeof(sqr))` in
   `rlencodecubes`); `world.h` notes >8bit quantities are little-endian.
   Official maps are LE → loader needs byte-swapping (header, `sqr`s,
   entities, demos) or a one-time conversion pass. Network protocol is fine
   (`putint/getint` are byte-order-defined).
4. **Audio.** AC uses OpenAL (`openal.cpp`, `oggstream.cpp`); no OpenAL in
   ps3libraries. Port OpenAL Soft onto cellAudio, or write a thin positional
   source shim over ps3soundlib/cellAudio with libvorbis decoding.
5. **No GL debugger on console.** Keep a desktop GL build of the same tree to
   bisect rendering bugs off-console; use debugnet/printf logging on-console.

## Order of work (reflected in PLAN.md)

- Phase 0 — prove the stack: PSL1GHT + ps3libraries toolchain, SDL2 window,
  RSXGL sample, packaging to .self.
- Phase 1 — dedicated server first (`-dedicated`): no renderer; exercises
  big-endian correctness, ENet, sockets, file IO.
- Phase 2 — GL1 shim over RSXGL + desktop passthrough; first rendered frame.
- Phase 3 — full client: input, HUD/text, audio, shadow/water passes.
- Phase 4 — gameplay verification (RPCS3 + real CFW), packaging, release.
