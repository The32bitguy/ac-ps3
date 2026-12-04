/*
sys/shm.h - PS3 build compatibility stub (build/shim-ps3/)

src/tools.cpp takes the pthread branch of platform.h's thread selection on PS3
(STANDALONE, not WIN32, not __APPLE__) and that branch has

    #include <sys/shm.h>

for the shared-memory transport that only the Linux build ever used.  Nothing in
the branch calls a shm* function (checked: no shmget/shmat/shmdt/shmctl anywhere
in src/), so an empty header is enough to compile; PSL1GHT has no SysV shm.

Put this directory on the include path with -idirafter so that a real header,
if PSL1GHT ever ships one, always wins.
*/

#ifndef ACPS3_SHIM_SYS_SHM_H
#define ACPS3_SHIM_SYS_SHM_H

/* deliberately empty: no SysV shared memory on the console */

#endif /* ACPS3_SHIM_SYS_SHM_H */
