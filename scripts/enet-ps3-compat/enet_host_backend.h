/* scripts/enet-ps3-compat/enet_host_backend.h -- ENet's host layer on LV2.
 *
 * ENet 1.3.6 keeps its BSD-socket port in one translation unit
 * (vendor/AC/source/enet/unix.c).  vendor/ may not be edited, so this port
 * redirects the handful of calls that LV2 does *differently* to the wrappers
 * below, with -D on the ENet compile line (see build/Makefile.ps3):
 *
 *     -Dbind=enet_ps3_bind             -Dconnect=enet_ps3_connect
 *     -Daccept=enet_ps3_accept         -Dsendto=enet_ps3_sendto
 *     -Drecvfrom=enet_ps3_recvfrom     -Dsendmsg=enet_ps3_sendmsg
 *     -Drecvmsg=enet_ps3_recvmsg       -Dgetsockname=enet_ps3_getsockname
 *     -Dgetpeername=enet_ps3_getpeername
 *     -Dclose=enet_ps3_socketclose
 *
 * Why each one is needed (all verified against /opt/ps3dev headers, not
 * guessed):
 *
 *  * sin_len.  PSL1GHT's struct sockaddr_in is BSD-shaped:
 *    (u8 sin_len, sa_family_t sin_family, in_port_t sin_port, ...).  LV2
 *    refuses an address whose sin_len is 0 -- "ENOENT on sendto" on hardware,
 *    per vendor/samples/halo-ps3-port/src/ps3_net.c and
 *    vendor/samples/xash3d-platform-ps3/net_ps3.h.  ENet memsets its sockaddr
 *    and sets only sin_family/sin_port/sin_addr, so every bind/connect/send
 *    would fail on a console with a correct sin_len.  The wrappers set it.
 *
 *  * sendmsg/recvmsg.  <net/socket.h> declares them but libnet.a exports no
 *    sendmsg/recvmsg symbol (only the netSendMsg/netRecvMsg LV2 imports).
 *    ENet delivers and receives through sendmsg/recvmsg only, so without these
 *    two wrappers the link fails.  struct net_msghdr is the LV2 spelling of
 *    struct msghdr; both are 48 bytes with the same field offsets on the 64-bit
 *    PPU, which the compile-time checks in enet_host_backend.c enforce.
 *
 *  * close().  A socket is closed with netClose() (closesocket) on LV2, not
 *    newlib's close(); ENet's enet_socket_destroy would leak the descriptor.
 *
 *  * errno.  LV2's socket error is per-thread in net_errno, not in newlib's
 *    errno, and ENet branches on "errno == EWOULDBLOCK" / "== EINPROGRESS".
 *    The wrappers translate net_errno into errno, so those branches work.
 *
 * Address resolution needs nothing extra: inet_pton/inet_ntop/inet_aton/
 * inet_ntoa and gethostbyname/gethostbyaddr are all in libnet.a.  The
 * portability fallbacks in enet_ps3_inet_pton()/enet_ps3_inet_ntop() exist for
 * a SDK without them and are unit-tested on the host.
 */
#ifndef ENET_PS3_HOST_BACKEND_H
#define ENET_PS3_HOST_BACKEND_H

/* ------------------------------------------------------------------------- */
/* portable part: no PSL1GHT needed, so the host unit test can drive it       */
/* ------------------------------------------------------------------------- */

/* Minimal, strictly IPv4 replacement for inet_pton(AF_INET, ...): writes the
 * 4 address bytes in network order and returns 1, or 0 for a malformed string.
 * Every octet must be decimal 0..255 with 1-3 digits -- no hex, no shorthand. */
int enet_ps3_inet_pton(int af, const char *src, void *dst);

/* Replacement for inet_ntop(AF_INET, ...): "a.b.c.d" into dst, which must hold
 * at least 16 bytes ("255.255.255.255" + NUL).  Returns dst, or NULL if the
 * buffer is too small. */
const char *enet_ps3_inet_ntop(int af, const void *src, char *dst, unsigned int size);

/* The console's own IPv4 address, in network byte order.
 * Returns 0 and fills *net_order_ip on success, -1 if it is unknown (no network
 * configured, or netCtl not available) -- in which case the caller should fall
 * back to 127.0.0.1 for a LAN-announcement address.  Requires SYSMODULE_NETCTL
 * to be loaded first on a real console (see docs/server-port.md). */
int enet_ps3_local_ip(unsigned int *net_order_ip);

#if defined(__lv2ppu__)

#include <net/socket.h>     /* socklen_t, struct sockaddr, struct msghdr */
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* PSL1GHT's sin_len sits right before sin_family; on a POSIX-shaped SDK it is
 * absent and the patch compiles to nothing (see the check in the .c). */
int  enet_ps3_bind(int fd, const struct sockaddr *addr, socklen_t addrlen);
int  enet_ps3_connect(int fd, const struct sockaddr *addr, socklen_t addrlen);
int  enet_ps3_accept(int fd, struct sockaddr *addr, socklen_t *addrlen);
int  enet_ps3_getsockname(int fd, struct sockaddr *addr, socklen_t *addrlen);
int  enet_ps3_getpeername(int fd, struct sockaddr *addr, socklen_t *addrlen);

ssize_t enet_ps3_sendto(int fd, const void *buf, size_t len, int flags,
                        const struct sockaddr *addr, socklen_t addrlen);
ssize_t enet_ps3_recvfrom(int fd, void *buf, size_t len, int flags,
                          struct sockaddr *addr, socklen_t *addrlen);
ssize_t enet_ps3_sendmsg(int fd, const struct msghdr *msg, int flags);
ssize_t enet_ps3_recvmsg(int fd, struct msghdr *msg, int flags);

int  enet_ps3_socketclose(int fd);

#ifdef __cplusplus
}
#endif

#endif /* __lv2ppu__ */

#endif /* ENET_PS3_HOST_BACKEND_H */
