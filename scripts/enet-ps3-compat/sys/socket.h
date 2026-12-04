/* scripts/enet-ps3-compat/sys/socket.h -- ENet-on-PSL1GHT compatibility overlay.
 *
 * PSL1GHT splits what POSIX puts in <sys/socket.h> across <net/socket.h>
 * (the BSD calls, sockaddr/socklen_t, SOL_SOCKET and the SO_ constants, AF_INET) and
 * <net/select.h> (fd_set/FD_*).  ENet includes <sys/socket.h> and expects both.
 *
 * The SDK's own <sys/socket.h> exists too, but it is the LV2 *syscall* header
 * (sysNetBind & co. behind lv2syscall macros) and pulling it in from a socket
 * header drags <ppu-lv2.h> into every translation unit; this overlay is the
 * smaller dependency and is what ENet was compiled against.
 */
#ifndef ENET_COMPAT_SYS_SOCKET_H
#define ENET_COMPAT_SYS_SOCKET_H

#include <net/socket.h>
#include <net/select.h>

#endif /* ENET_COMPAT_SYS_SOCKET_H */
