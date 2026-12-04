/* build/ps3stub/sys/socket.h - FAKE POSIX header, syntax-check only.
   mingw-w64 has no <sys/socket.h> (Winsock only), PSL1GHT's newlib does. */
#ifndef ACPS3_STUB_SYS_SOCKET_H
#define ACPS3_STUB_SYS_SOCKET_H
#include <stddef.h>
#define AF_INET 2
#define SOCK_DGRAM 2
typedef unsigned int socklen_t;
struct sockaddr { unsigned short sa_family; char sa_data[14]; };
int socket(int domain, int type, int protocol);
int sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *addr, socklen_t addrlen);
int setsockopt(int fd, int level, int name, const void *value, socklen_t len);
int close(int fd);
#endif
