/* acps3_release.h: forced into every source file of a release build
 * (make -f build/Makefile.ps3client RELEASE=1, see build/config-client.mk).
 *
 * The diagnostic log calls become nothing, so their format strings and
 * argument work are not compiled in.  The functions themselves still exist
 * (ps3platform.cpp, ps3gl_main.c) and return at once. */
#ifndef ACPS3_RELEASE_H
#define ACPS3_RELEASE_H
#ifdef ACPS3_RELEASE
#define acps3_bootlog(...)  ((void)0)
#define acps3_bootlogf(...) ((void)0)
#define ps3gl_log(...)      ((void)0)
#endif
#endif
