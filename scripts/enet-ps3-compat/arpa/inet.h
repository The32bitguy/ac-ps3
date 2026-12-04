/* scripts/enet-ps3-compat/arpa/inet.h -- ENet-on-PSL1GHT compatibility overlay.
 *
 * VERIFIED against the installed SDK (/opt/ps3dev, ppu-gcc 13.2.0): PSL1GHT
 * *does* ship <arpa/inet.h>.  It declares inet_addr/inet_aton/inet_ntoa/
 * inet_ntop/inet_pton and defines htons/htonl/ntohs/ntohl as the identity,
 * which is correct because the PPU is big-endian (see enet_ps3_byteorder.h).
 * libnet.a provides all five functions as LV2 import stubs.
 *
 * So this header has exactly one job: give ENet the real SDK header, and only
 * fill in the four byte-order macros if an SDK ever stops providing them.  It
 * used to shadow the SDK header with a version that had no prototypes at all
 * (implicit-declaration warnings in unix.c) and byte-*swapped* byte order
 * macros (wrong on a big-endian host).
 *
 * The rest of the overlay -- sin_len, sendmsg/recvmsg, close(), FIONBIO -- is
 * in enet_host_backend.h / enet_host_backend.c, because those cannot be done
 * with a header alone.
 */
#ifndef ENET_COMPAT_ARPA_INET_H
#define ENET_COMPAT_ARPA_INET_H

#include "enet_ps3_byteorder.h"

#if defined(__lv2ppu__)
/* the real PSL1GHT header.  include_next (not #include) because this file is
 * the one it would otherwise find again.  Only for the PS3 target: the host
 * builds that use this directory (the backend unit test) have their own libc
 * headers, and mingw's has no <arpa/inet.h> at all. */
#include_next <arpa/inet.h>
#endif

/* only if the SDK header did not define them */
#ifndef htons
    #define htons(v) ENET_PS3_HTONS(v)
#endif
#ifndef ntohs
    #define ntohs(v) ENET_PS3_NTOHS(v)
#endif
#ifndef htonl
    #define htonl(v) ENET_PS3_HTONL(v)
#endif
#ifndef ntohl
    #define ntohl(v) ENET_PS3_NTOHL(v)
#endif

#endif /* ENET_COMPAT_ARPA_INET_H */
