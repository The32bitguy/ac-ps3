/* build/ps3stub/netinet/in.h - FAKE POSIX header, syntax-check only. */
#ifndef ACPS3_STUB_NETINET_IN_H
#define ACPS3_STUB_NETINET_IN_H
#include <sys/socket.h>
#include <stdint.h>
typedef uint16_t in_port_t;
struct in_addr { uint32_t s_addr; };
struct sockaddr_in {
    unsigned char sin_len;
    unsigned char sin_family;
    in_port_t     sin_port;
    struct in_addr sin_addr;
    char          sin_zero[8];
};
uint16_t htons(uint16_t v);
#endif
