/* scripts/enet-ps3-compat/arpa/inet.h -- ENet-on-PSL1GHT compatibility shim.
 *
 * PSL1GHT has no <arpa/inet.h>; the sockaddr_in / sockaddr_in6 definitions and
 * AF_INET live in <netinet/in.h>. Worse for byte order: PSL1GHT declares no
 * htons/htonl/ntohs/ntohl at all -- the PPU is big-endian and LV2 expects
 * network order in the sockaddr, so define the four macros over PSL1GHT's
 * bswap16/bswap32 (<ppu-asm.h>).
 *
 * inet_pton() is likewise absent from PSL1GHT; unix.c only uses it in
 * enet_address_set_host_ip(), so a port needs its own parser there (platform
 * layer, not toolchain).
 */
#ifndef ENET_COMPAT_ARPA_INET_H
#define ENET_COMPAT_ARPA_INET_H

#include <netinet/in.h>
#include <ppu-asm.h>

#ifndef htons
#define htons(v) bswap16((unsigned short)(v))
#endif
#ifndef ntohs
#define ntohs(v) bswap16((unsigned short)(v))
#endif
#ifndef htonl
#define htonl(v) bswap32((unsigned int)(v))
#endif
#ifndef ntohl
#define ntohl(v) bswap32((unsigned int)(v))
#endif

#endif /* ENET_COMPAT_ARPA_INET_H */
