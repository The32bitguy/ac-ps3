/* scripts/enet-ps3-compat/sys/ioctl.h -- ENet-on-PSL1GHT compatibility shim.
 *
 * PSL1GHT/PSL1GHT-newlib has no <sys/ioctl.h> and no ioctl(): LV2 sockets are
 * configured through socket options instead. ENet (vendor/AC/source/enet/
 * unix.c) calls ioctl() for exactly one thing -- FIONBIO, to switch a socket to
 * non-blocking -- which LV2 spells SO_NBIO (see <net/socket.h>).
 *
 * The enumeration helpers ENet also uses on desktop Linux (SIOCGIFCONF,
 * getifaddrs) do not exist on LV2 at all; enet_address_get_hostname() /
 * _get_host_ip() therefore need a real port, which is platform-layer work
 * (docs/server-port.md), not a toolchain matter.
 */
#ifndef ENET_COMPAT_SYS_IOCTL_H
#define ENET_COMPAT_SYS_IOCTL_H

#include <net/socket.h>

#ifndef FIONBIO
#define FIONBIO 0x8004667eUL
#endif

static inline int ioctl(int fd, unsigned long request, void *arg)
{
    if (request == FIONBIO) {
        int on = arg ? *(int *)arg : 1;
        return setsockopt(fd, SOL_SOCKET, SO_NBIO, &on, sizeof(on));
    }
    return -1;
}

#endif /* ENET_COMPAT_SYS_IOCTL_H */
