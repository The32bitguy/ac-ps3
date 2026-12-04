/*
 * SDL/SDL_opengl.h -- include-path shadow for the PS3 build.
 *
 * AC's platform.h does:
 *
 *     #define GL_GLEXT_LEGACY
 *     #define __glext_h__
 *     #include <SDL_opengl.h>
 *     #undef __glext_h__
 *     #include "GL/glext.h"
 *
 * SDL_PSL1GHT ships no SDL_opengl.h at all, and there is no system GL on the
 * console. With -Isrc/ps3gl/include ahead of SDL's include dir, this file is
 * what <SDL_opengl.h> resolves to, so every gl* call in the AC sources is
 * declared by ps3gl and links to ps3gl's implementation.
 *
 * The two guard macros AC sets are honoured by doing nothing here: GL_GLEXT_LEGACY
 * and __glext_h__ are simply left defined; our GL/glext.h is not SDL's.
 */

#ifndef PS3GL_SDL_OPENGL_SHADOW_H
#define PS3GL_SDL_OPENGL_SHADOW_H

#include <GL/gl.h>

#endif /* PS3GL_SDL_OPENGL_SHADOW_H */
