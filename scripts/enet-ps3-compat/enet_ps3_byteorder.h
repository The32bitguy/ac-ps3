/* scripts/enet-ps3-compat/enet_ps3_byteorder.h -- network byte order on the PS3.
 *
 * Network byte order IS big-endian, and the PS3's PPU is big-endian, so on this
 * target htons()/htonl()/ntohs()/ntohl() are the identity.  That is what
 * PSL1GHT's own <arpa/inet.h> defines:
 *
 *     #define htonl(hostlong)  (hostlong)
 *     #define htons(hostshort) (hostshort)
 *
 * The first version of this overlay got that backwards and mapped the four
 * macros to bswap16()/bswap32() from <ppu-asm.h>, which a byte *swap* on a
 * big-endian host -- i.e. it turned every port number and every address into
 * its byte-reversed value.  That would have silently broken ENet (which uses
 * ENET_HOST_TO_NET_16 for sin_port) instead of fixing anything.  The macros
 * below keep the semantics right on any host, so they can also be exercised by
 * the host unit test (scripts/enet-ps3-compat/enet_host_backend_test.c) on a
 * little-endian machine.
 *
 * What the port actually needs swapping for is the other direction: values in
 * AC's little-endian *file* formats (src/tools.h's lilswap layer).  Those are
 * unrelated to line byte order and must not share these macros.
 */
#ifndef ENET_PS3_BYTEORDER_H
#define ENET_PS3_BYTEORDER_H

/* value whose in-memory bytes are the network (big-endian) representation of v */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    #define ENET_PS3_HTONS(v) ((unsigned short)(v))
    #define ENET_PS3_HTONL(v) ((unsigned int)(v))
#else
    #define ENET_PS3_HTONS(v) ((unsigned short)((((unsigned short)(v) & 0x00ffu) << 8) | \
                                               (((unsigned short)(v) & 0xff00u) >> 8)))
    #define ENET_PS3_HTONL(v) ((unsigned int)((((unsigned int)(v) & 0x000000ffu) << 24) | \
                                             (((unsigned int)(v) & 0x0000ff00u) <<  8) | \
                                             (((unsigned int)(v) & 0x00ff0000u) >>  8) | \
                                             (((unsigned int)(v) & 0xff000000u) >> 24)))
#endif

/* htons and ntohs are the same operation, and so are htonl and ntohl */
#define ENET_PS3_NTOHS(v) ENET_PS3_HTONS(v)
#define ENET_PS3_NTOHL(v) ENET_PS3_HTONL(v)

/* 1 when the host is big-endian, so the network representation is the host one */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    #define ENET_PS3_HOST_IS_BIG_ENDIAN 1
#else
    #define ENET_PS3_HOST_IS_BIG_ENDIAN 0
#endif

#endif /* ENET_PS3_BYTEORDER_H */
