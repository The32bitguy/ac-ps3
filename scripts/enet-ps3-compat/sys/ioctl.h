/* scripts/enet-ps3-compat/sys/ioctl.h -- ENet-on-PSL1GHT compatibility overlay.
 *
 * PSL1GHT has no <sys/ioctl.h> and no ioctl().  ENet (vendor/AC/source/enet/
 * unix.c, enet_socket_set_option) calls ioctl() for exactly one thing --
 * FIONBIO, to switch a socket non-blocking -- which LV2 spells
 * setsockopt(fd, SOL_SOCKET, SO_NBIO, ...) (see <net/socket.h>:
 * "#define SO_NBIO 0x1100").  The pattern is the one in
 * vendor/samples/xash3d-platform-ps3/net_ps3.h.
 *
 * The implementation lives in enet_host_backend.c, not here: a static inline
 * in a header would be compiled into every translation unit that includes it
 * (unused-function warnings with -Wall) and cannot set errno from one place.
 *
 * Not provided on purpose: SIOCGIFCONF/SIOCGIFADDR.  LV2 has no interface
 * enumeration; the local address comes from netCtl instead (enet_ps3_local_ip()
 * in enet_host_backend.h).  ENet 1.3.6 does not ask for it.
 */
#ifndef ENET_COMPAT_SYS_IOCTL_H
#define ENET_COMPAT_SYS_IOCTL_H

#include <net/socket.h>

/* value is irrelevant (only the comparison in ioctl() matters); it is the
 * Linux value so that code written for both platforms reads the same. */
#ifndef FIONBIO
    #define FIONBIO 0x8004667eUL
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* returns 0 on success, -1 on an unsupported request (ENet only checks -1) */
int ioctl(int fd, unsigned long request, void *arg);

#ifdef __cplusplus
}
#endif

#endif /* ENET_COMPAT_SYS_IOCTL_H */
