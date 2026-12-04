/* build/ps3stub/unistd.h - FAKE header for the syntax check: mingw-w64 has no
   unistd.h, PSL1GHT's newlib does.  Only what the platform layer uses. */
#ifndef ACPS3_STUB_UNISTD_H
#define ACPS3_STUB_UNISTD_H
typedef unsigned int useconds_t;
int usleep(useconds_t usec);
int access(const char *path, int mode);
int unlink(const char *path);
#endif
