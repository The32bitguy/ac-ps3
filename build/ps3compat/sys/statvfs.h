/*
 * build/ps3compat/sys/statvfs.h -- <sys/statvfs.h> for the PS3 client build.
 *
 * src/stream.cpp refuses to open a file for writing when the volume has less
 * than 50 MB free (MINFSSIZE), and asks via fstatvfs().  PSL1GHT's newlib has
 * no statvfs: the storage on a console is a mounted usb/hdd partition whose
 * free space the game cannot query portably, and AC only uses the answer to
 * decide whether writing a demo/screenshot is safe.
 *
 * So the answer is synthesised: report a large volume.  Writes that really do
 * fail still fail at the fwrite()/fclose() level, which is where AC's error
 * handling actually looks.
 */

#ifndef ACPS3_COMPAT_SYS_STATVFS_H
#define ACPS3_COMPAT_SYS_STATVFS_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct statvfs_t {
    unsigned long f_bsize;    /* file system block size */
    unsigned long f_frsize;   /* fragment size */
    unsigned long f_blocks;   /* size of fs in f_frsize units */
    unsigned long f_bfree;    /* free blocks */
    unsigned long f_bavail;   /* free blocks for unprivileged users */
    unsigned long f_files;    /* inodes */
    unsigned long f_ffree;    /* free inodes */
    unsigned long f_favail;   /* free inodes for unprivileged users */
    unsigned long f_fsid;     /* file system id */
    unsigned long f_flag;     /* mount flags */
    unsigned long f_namemax;  /* maximum filename length */
} statvfs_t;

/* PSL1GHT/newlib compatibility: AC spells it `struct statvfs`. */
#define statvfs statvfs_t

/* ~32 GiB free, 4 KiB fragments: constant, so AC's MINFSSIZE check passes. */
static inline int fstatvfs(int fd, struct statvfs *buf)
{
    (void)fd;
    if (!buf)
        return -1;
    buf->f_bsize = 4096;
    buf->f_frsize = 4096;
    buf->f_blocks = 8388608UL;
    buf->f_bfree = 8388608UL;
    buf->f_bavail = 8388608UL;
    buf->f_files = 65536UL;
    buf->f_ffree = 65536UL;
    buf->f_favail = 65536UL;
    buf->f_fsid = 0;
    buf->f_flag = 0;
    buf->f_namemax = 255;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* ACPS3_COMPAT_SYS_STATVFS_H */
