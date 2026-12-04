/*
sys/ioctl.h - PS3 build compatibility stub (build/shim-ps3/)

ENet 1.3.6 (vendor/AC/source/enet/unix.c) sets non-blocking mode with

    #include <sys/ioctl.h>
    ...
    value = 1; ioctl (socket, FIONBIO, &value);

PSL1GHT has no ioctl(2) over its BSD sockets; the equivalent is
setsockopt(fd, SOL_SOCKET, SO_NBIO, &value, sizeof(value)).  The xash3d PS3 port
hit exactly this and solved it the same way
(vendor/samples/xash3d-platform-ps3/net_ps3.h: "PSL1GHT has no ioctl();
net_ws.c only uses ioctlsocket() for FIONBIO, which PSL1GHT exposes as
setsockopt(SO_NBIO) instead").

This header is on the include path with -idirafter, so a real sys/ioctl.h from
PSL1GHT would take precedence.  Verify against the installed SDK before relying
on it -- see the open items in docs/server-port.md.
*/

#ifndef ACPS3_SHIM_SYS_IOCTL_H
#define ACPS3_SHIM_SYS_IOCTL_H

#include <sys/types.h>
#include <sys/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FIONBIO
#define FIONBIO SO_NBIO
#endif

/*
ioctl() as ENet uses it: request FIONBIO, argument is a pointer to an int.
Anything else is refused rather than silently ignored.
*/
static inline int ioctl(int fd, unsigned long request, void *arg)
{
    int value;

    if(request != (unsigned long)FIONBIO) return -1;
    if(!arg) return -1;

    value = *(int *)arg;
    return setsockopt(fd, SOL_SOCKET, SO_NBIO, &value, sizeof(value));
}

#ifdef __cplusplus
}
#endif

#endif /* ACPS3_SHIM_SYS_IOCTL_H */
