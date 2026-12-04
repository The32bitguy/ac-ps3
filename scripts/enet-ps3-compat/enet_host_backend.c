/* scripts/enet-ps3-compat/enet_host_backend.c -- ENet's LV2 socket host layer.
 *
 * See enet_host_backend.h for why each wrapper exists.  This file has two
 * halves:
 *
 *   1. the portable part (AF_INET text<->binary, the console's own address),
 *      which is compiled on the host too and driven by
 *      enet_host_backend_test.c;
 *   2. the LV2 part (compiled only when the PPU compiler is in use), which is
 *      the sink for ENet's -D redirects of bind/connect/sendmsg/...
 *
 * Build (cross): see build/Makefile.ps3 -> $(OUT_DIR)/ps3/lib/libenet.a.
 * Build (host test): scripts/enet-ps3-compat/enet_host_backend_test.sh
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "enet_host_backend.h"

/* AF_INET is 2 both in LV2's <net/socket.h> and in POSIX; the portable part of
 * this file must not include either header, so name it once here. */
#define ENET_PS3_AF_INET 2

/* ------------------------------------------------------------------------- */
/* portable: AF_INET text <-> binary                                         */
/* ------------------------------------------------------------------------- */

/* "<d>.<d>.<d>.<d>", each 1-3 decimal digits, nothing else.  Deliberately
 * stricter than inet_aton (no "0x", no "1.2.3", no trailing garbage) so that a
 * bad -i server address is rejected instead of being interpreted as something
 * else; that is what ENet expects from inet_pton. */
int enet_ps3_inet_pton(int af, const char *src, void *dst)
{
    unsigned char *out = (unsigned char *)dst;
    int i;

    if(af != ENET_PS3_AF_INET || !src || !dst) return 0;

    for(i = 0; i < 4; i++)
    {
        int value = 0, digits = 0;

        while(*src >= '0' && *src <= '9')
        {
            value = value * 10 + (*src - '0');
            if(++digits > 3 || value > 255) return 0;
            src++;
        }
        if(!digits) return 0;

        if(i < 3)
        {
            if(*src != '.') return 0;
            src++;
        }
        else if(*src != '\0') return 0;   /* no trailing dot, no junk */

        out[i] = (unsigned char)value;    /* network order = big-endian = byte i */
    }
    return 1;
}

const char *enet_ps3_inet_ntop(int af, const void *src, char *dst, unsigned int size)
{
    const unsigned char *in = (const unsigned char *)src;
    char tmp[16];
    int len;

    if(af != ENET_PS3_AF_INET || !src || !dst) return NULL;

    /* one snprintf-free format: the console has no printf float/locale needs
     * here and this keeps the function usable before the platform layer is up */
    len = sprintf(tmp, "%u.%u.%u.%u", (unsigned)in[0], (unsigned)in[1],
                                     (unsigned)in[2], (unsigned)in[3]);
    if(len <= 0 || (unsigned)len >= size || (unsigned)len >= sizeof(tmp)) return NULL;

    memcpy(dst, tmp, (unsigned)len + 1);
    return dst;
}

#if defined(__lv2ppu__)

/* ------------------------------------------------------------------------- */
/* LV2: the socket calls ENet has to go through                              */
/* ------------------------------------------------------------------------- */

#include <errno.h>
#include <net/net.h>            /* netSendMsg/netRecvMsg/netClose, net_errno */
#include <sys/ioctl.h>          /* our overlay: FIONBIO */

/* PSL1GHT's struct sockaddr_in is BSD-shaped: a u8 sin_len first, so sin_family
 * sits at offset 1 (scripts/enet-ps3-compat/check-headers.sh prints this for the
 * installed SDK: sizeof == 16, sin_family at offset 1).  A POSIX-shaped SDK has
 * no sin_len and needs no patch, which -DENET_PS3_POSIX_SOCKADDR selects.  The
 * preprocessor cannot test offsetof(), so the assertions below turn a silent
 * layout change into a build error instead of a write into sin_family. */
#if defined(__lv2ppu__) && !defined(ENET_PS3_POSIX_SOCKADDR)
    #define ENET_PS3_SOCKADDR_HAS_SIN_LEN 1
#else
    #define ENET_PS3_SOCKADDR_HAS_SIN_LEN 0
#endif

#if ENET_PS3_SOCKADDR_HAS_SIN_LEN
    typedef char enet_ps3_sockaddr_len_check[offsetof(struct sockaddr_in, sin_family) == 1 ? 1 : -1];
    typedef char enet_ps3_sockaddr_size_check[sizeof(struct sockaddr_in) == 16 ? 1 : -1];
    #define ENET_PS3_FIX_SINLEN(sa, len) \
        do { if((sa) != NULL && (len) >= (socklen_t)sizeof(struct sockaddr_in)) \
                 ((struct sockaddr_in *)(sa))->sin_len = (u8)sizeof(struct sockaddr_in); } while(0)
#else
    #define ENET_PS3_FIX_SINLEN(sa, len) ((void)0)
#endif

/* The LV2 spelling of struct msghdr has to be layout-identical to it, or the
 * sendmsg/recvmsg wrappers below would corrupt the packet. */
typedef char enet_ps3_msghdr_size_check[sizeof(struct net_msghdr) == sizeof(struct msghdr) ? 1 : -1];
typedef char enet_ps3_msghdr_name_check[offsetof(struct net_msghdr, msg_namlen) == offsetof(struct msghdr, msg_namelen) ? 1 : -1];
typedef char enet_ps3_msghdr_iov_check[offsetof(struct net_msghdr, msg_iovlen) == offsetof(struct msghdr, msg_iovlen) ? 1 : -1];
typedef char enet_ps3_msghdr_flags_check[offsetof(struct net_msghdr, msg_flags) == offsetof(struct msghdr, msg_flags) ? 1 : -1];

/* ENet branches on errno after a failed call (EWOULDBLOCK on a non-blocking
 * send, EINPROGRESS on a connect).  LV2 keeps its own per-thread net_errno, so
 * copy it across; without this a would-block send looks like a hard error. */
static void enet_ps3_errno_from_net(void)
{
    switch(net_errno)
    {
        case NET_EAGAIN:       errno = EWOULDBLOCK; break;   /* == EAGAIN */
        case NET_EINPROGRESS:  errno = EINPROGRESS; break;
        case NET_EINTR:        errno = EINTR; break;
        case NET_EBADF:        errno = EBADF; break;
        case NET_EACCES:       errno = EACCES; break;
        case NET_EINVAL:       errno = EINVAL; break;
        case NET_ENOMEM:       errno = ENOMEM; break;
        case NET_EMFILE:       errno = EMFILE; break;
        case NET_ENFILE:       errno = ENFILE; break;
        case NET_ECONNRESET:   errno = ECONNRESET; break;
        case NET_ENOTCONN:     errno = ENOTCONN; break;
        case NET_ECONNREFUSED: errno = ECONNREFUSED; break;
        case NET_ENETUNREACH:  errno = ENETUNREACH; break;
        case NET_EHOSTUNREACH: errno = EHOSTUNREACH; break;
        case NET_EMSGSIZE:     errno = EMSGSIZE; break;
        case NET_EPIPE:        errno = EPIPE; break;
        case NET_EADDRINUSE:   errno = EADDRINUSE; break;
        default:               errno = EIO; break;
    }
}

/* net_names: LV2 reports an "address with sin_len 0" as ENOENT, which is why
 * this has to happen on *every* call that carries a sockaddr. */

int enet_ps3_bind(int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    int result;

    ENET_PS3_FIX_SINLEN(addr, addrlen);
    result = bind(fd, addr, addrlen);
    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

int enet_ps3_connect(int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    int result;

    ENET_PS3_FIX_SINLEN(addr, addrlen);
    result = connect(fd, addr, addrlen);
    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

int enet_ps3_accept(int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    int result = accept(fd, addr, addrlen);

    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

int enet_ps3_getsockname(int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    int result = getsockname(fd, addr, addrlen);

    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

int enet_ps3_getpeername(int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    int result = getpeername(fd, addr, addrlen);

    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

ssize_t enet_ps3_sendto(int fd, const void *buf, size_t len, int flags,
                        const struct sockaddr *addr, socklen_t addrlen)
{
    ssize_t result;

    ENET_PS3_FIX_SINLEN(addr, addrlen);
    result = sendto(fd, buf, len, flags, addr, addrlen);
    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

ssize_t enet_ps3_recvfrom(int fd, void *buf, size_t len, int flags,
                          struct sockaddr *addr, socklen_t *addrlen)
{
    ssize_t result = recvfrom(fd, buf, len, flags, addr, addrlen);

    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

/* ENet sends with one sendmsg per packet (an iovec array of ENetBuffer); LV2
 * spells that netSendMsg() over struct net_msghdr, which has the layout checks
 * above.  msg_name is a sockaddr_in that needs sin_len like any other. */
ssize_t enet_ps3_sendmsg(int fd, const struct msghdr *msg, int flags)
{
    ssize_t result;

    if(msg != NULL && msg->msg_name != NULL)
    {
        ENET_PS3_FIX_SINLEN((const struct sockaddr *)msg->msg_name, (socklen_t)msg->msg_namelen);
    }
    result = netSendMsg(fd, (const struct net_msghdr *)msg, flags);
    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

ssize_t enet_ps3_recvmsg(int fd, struct msghdr *msg, int flags)
{
    ssize_t result = netRecvMsg(fd, (struct net_msghdr *)msg, flags);

    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

int enet_ps3_socketclose(int fd)
{
    int result;

    if(fd < 0) return 0;
    result = (int)netClose(fd);
    if(result < 0) enet_ps3_errno_from_net();
    return result;
}

/* the <sys/ioctl.h> overlay: ENet only ever asks for FIONBIO */
int ioctl(int fd, unsigned long request, void *arg)
{
    if(request == FIONBIO)
    {
        int on = (arg != NULL && *(int *)arg) ? 1 : 0;
        int result = setsockopt(fd, SOL_SOCKET, SO_NBIO, &on, (socklen_t)sizeof(on));
        if(result < 0) enet_ps3_errno_from_net();
        return result < 0 ? -1 : 0;
    }
    errno = EINVAL;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* the console's own address                                                 */
/* ------------------------------------------------------------------------- */
/*
 * LV2 has no getifaddrs() and no SIOCGIFCONF: the network configuration is
 * queried through netCtl, which returns the address as a *string* in
 * union net_ctl_info.ip_address.  That needs SYSMODULE_NETCTL loaded (and
 * netCtlInit() called once); src/ps3platform.cpp loads only SYSMODULE_NET
 * today, so on a console without netctl this returns -1 and the caller falls
 * back to loopback.  NET_CTL_INFO_IP_ADDRESS just reads the current setting --
 * it does not bring the interface up, so it is safe before ENet starts.
 *
 * Build with -DENET_PS3_NO_NETCTL to drop the dependency on libnetctl entirely
 * (the loopback stub is then always used).
 */
#ifndef ENET_PS3_NO_NETCTL
    #include <net/netctl.h>
#endif

int enet_ps3_local_ip(unsigned int *net_order_ip)
{
    static const unsigned char loopback[4] = { 127, 0, 0, 1 };
    unsigned char addr[4];

    if(net_order_ip == NULL) return -1;

#ifndef ENET_PS3_NO_NETCTL
    {
        union net_ctl_info info;
        memset(&info, 0, sizeof(info));
        if(netCtlGetInfo(NET_CTL_INFO_IP_ADDRESS, &info) == 0 && info.ip_address[0])
        {
            if(enet_ps3_inet_pton(ENET_PS3_AF_INET, info.ip_address, addr))
            {
                *net_order_ip = ((unsigned int)addr[0] << 24) | ((unsigned int)addr[1] << 16) |
                                ((unsigned int)addr[2] << 8)  |  (unsigned int)addr[3];
                return 0;
            }
        }
    }
#endif

    /* no netctl / no configured interface: loopback is the only address this
     * process can be told about without inventing one */
    memcpy(addr, loopback, sizeof(addr));
    *net_order_ip = 0x7f000001u;   /* the network-order bits of 127.0.0.1 */
    return -1;
}

#endif /* __lv2ppu__ */
