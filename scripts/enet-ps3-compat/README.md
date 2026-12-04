# scripts/enet-ps3-compat — ENet's host layer on PS3 (PSL1GHT / LV2)

ENet 1.3.6 lives in `vendor/AC/source/enet` and **must not be edited**, so this
directory is a compile-time overlay: headers that fill PSL1GHT's gaps, plus one
C file that provides the eleven calls LV2 does differently, reached through `-D`
redirects on the ENet compile line (`build/Makefile.ps3`):

```
-Dbind=enet_ps3_bind            -Dconnect=enet_ps3_connect
-Daccept=enet_ps3_accept        -Dsendto=enet_ps3_sendto
-Drecvfrom=enet_ps3_recvfrom    -Dsendmsg=enet_ps3_sendmsg
-Drecvmsg=enet_ps3_recvmsg      -Dgetsockname=enet_ps3_getsockname
-Dgetpeername=enet_ps3_getpeername
-Dclose=enet_ps3_socketclose
-DHAS_SOCKLEN_T -DSOMAXCONN=128
```

| file | what it is |
|---|---|
| `enet_ps3_byteorder.h` | what network byte order means on a big-endian PPU (`htons` is the identity), with a host-testable fallback for little-endian |
| `arpa/inet.h` | forwards to the SDK's real `<arpa/inet.h>` (`include_next`), which provides `inet_pton`/`ntop`/`aton`/`ntoa` and the byte-order macros |
| `sys/socket.h` | `<net/socket.h>` + `<net/select.h>`; ENet includes the POSIX name |
| `sys/ioctl.h` | `FIONBIO` over `setsockopt(SO_NBIO)`; the implementation is in `enet_host_backend.c` |
| `enet_host_backend.h` | the wrappers' declarations + the console's own address |
| `enet_host_backend.c` | the LV2 half (`sin_len`, `sendmsg`/`recvmsg`, `close`, `errno`) and the portable half (`AF_INET` text↔binary), which the host test drives |
| `enet_host_backend_test.c`, `run-host-test.sh` | 43 host checks of the portable half (`bash scripts/enet-ps3-compat/run-host-test.sh`) |
| `check-headers.sh` | prints, from the installed SDK, every fact the table below depends on |

Everything below was read out of `/opt/ps3dev` with `check-headers.sh`, not
remembered from another port.

| gap | reality in this SDK | what this overlay does |
|---|---|---|
| `<arpa/inet.h>` | **exists**, declares `inet_pton/ntop/aton/ntoa`, `libnet.a` exports all four | forwards to it (the first version of the shim shadowed it and had no prototypes: `-Wimplicit-function-declaration` in `unix.c`) |
| `htons`/`htonl`/`ntohs`/`ntohl` | **exist** as the identity, which is correct: the PPU is big-endian | keeps them; its own macros have the same semantics (the first version byte-swapped, which would corrupt every port number) |
| `sin_len` | `struct sockaddr_in` is BSD-shaped, `sin_family` at offset 1, `sizeof == 16`; LV2 refuses `sin_len == 0` | every wrapper sets it before the call |
| `sendmsg`/`recvmsg` | declared in `<net/socket.h>`, **implemented in no library** (`libnet.a` has `netSendMsg`/`netRecvMsg`) | wrappers call `netSendMsg`/`netRecvMsg`; the `struct msghdr` ↔ `struct net_msghdr` identity is a compile-time check |
| `close` | not a net symbol; sockets close with `netClose`/`closesocket` | `enet_ps3_socketclose` |
| socket error | per-thread in `net_errno`, **not** in newlib's `errno`; ENet branches on `EWOULDBLOCK`/`EINPROGRESS` | every wrapper maps `net_errno` → `errno` |
| `ioctl(FIONBIO)` | no `<sys/ioctl.h>`, no `ioctl()` | `setsockopt(fd, SOL_SOCKET, SO_NBIO, ...)` |
| `getifaddrs`/`SIOCGIFCONF` | absent (LV2 has no interface enumeration) | `enet_ps3_local_ip()` asks netCtl (`NET_CTL_INFO_IP_ADDRESS`) and falls back to loopback |
| `getaddrinfo` | not needed: ENet 1.3.6 uses `gethostbyname`/`gethostbyaddr` only, both in `libnet.a` | nothing |

The one thing here that is *not* PS3-specific is the portable half of
`enet_host_backend.c`; it is compiled with the host compiler by
`run-host-test.sh` (and `make -f build/Makefile.ps3 hosttest`), which is how the
byte-order and address-parsing logic is tested without a console.
