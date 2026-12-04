#!/usr/bin/env bash
# scripts/enet-ps3-compat/check-headers.sh -- what the installed PSL1GHT actually
# provides, and what this overlay therefore has to add.
#
#   bash scripts/enet-ps3-compat/check-headers.sh      (run inside the ps3dev WSL
#                                                      distro, see scripts/wsl.sh)
#
# Every claim in enet_host_backend.h/enet_ps3_byteorder.h comes from here, so it
# can be re-checked by hand after an SDK update. Reads only; never writes to the
# SDK. Prints `ok`/`MISSING` lines (MISSING = this overlay has to supply it).
set -u

: "${PS3DEV:=/opt/ps3dev}"
INC=$PS3DEV/ppu/include
LIB=$PS3DEV/ppu/lib
CC="$PS3DEV/ppu/bin/ppu-gcc -I$INC -I$INC/simdmath"
NM=$PS3DEV/ppu/bin/ppu-nm
# Scratch space: mktemp makes an unpredictable, mode-0700 directory, so no other local user can
# pre-create the probe/object paths as symlinks (the old ${TMPDIR}/...$$.c name was guessable).
PROBEDIR=$(mktemp -d "${TMPDIR:-/tmp}/enet-ps3-compat-check.XXXXXX") || {
    echo "cannot create a scratch directory under ${TMPDIR:-/tmp}" >&2
    exit 1
}
trap 'rm -rf "$PROBEDIR"' EXIT HUP INT TERM
TMP=$PROBEDIR/probe.c
OBJ=$PROBEDIR/probe.o

echo "=== PSL1GHT header layout ($INC) ==="
for h in arpa/inet.h netinet/in.h net/socket.h net/net.h net/netctl.h netdb.h net/select.h sys/socket.h sys/select.h sys/ioctl.h; do
    if [ -f "$INC/$h" ]; then echo "  have    <$h>"; else echo "  MISSING <$h>"; fi
done

echo
echo "=== byte order as the SDK defines it ==="
printf '#include <arpa/inet.h>\n' > "$TMP"
$CC -E -dM "$TMP" 2>/dev/null | grep -E "^#define (htons|htonl|ntohs|ntohl)\(" | sed 's/^/  /' || echo "  (none: the SDK does not define them)"

echo
echo "=== struct sockaddr_in shape (BSD sin_len or POSIX) ==="
# a static assertion instead of a run: PPU code cannot execute here, and the
# offset is a compile-time fact either way
printf '#include <netinet/in.h>\ntypedef char probe[__builtin_offsetof(struct sockaddr_in, sin_family) == 1 ? 1 : -1];\nchar sockaddr_in_size[sizeof(struct sockaddr_in)];\n' > "$TMP"
if $CC -c -o "$OBJ" "$TMP" 2>/dev/null; then
    echo "  BSD shape: sin_len present, sin_family at offset 1 -> the wrappers must set sin_len"
    $NM --defined-only -S "$OBJ" 2>/dev/null | grep -E ' sockaddr_in_size$' | sed 's/^/  /'
else
    echo "  POSIX shape: no sin_len -> the sin_len patch compiles to nothing"
fi

echo
echo "=== errno names the wrappers map to ==="
for name in EWOULDBLOCK EINPROGRESS EINTR EBADF EACCES EINVAL ENOMEM EMFILE ENFILE ECONNRESET ENOTCONN ECONNREFUSED ENETUNREACH EHOSTUNREACH EMSGSIZE EPIPE EADDRINUSE EIO; do
    printf '#include <errno.h>\nint probe = %s;\n' "$name" > "$TMP"
    if $CC -c -o "$OBJ" "$TMP" 2>/dev/null; then echo "  ok      $name"; else echo "  MISSING $name"; fi
done

echo
echo "=== LV2 symbols in $LIB/libnet.a ==="
for sym in socket bind connect accept sendto recvfrom send recv sendmsg recvmsg netSendMsg netRecvMsg close closesocket select setsockopt inet_pton inet_ntop inet_aton inet_ntoa gethostbyname gethostbyaddr poll; do
    if $NM -g --defined-only "$LIB/libnet.a" 2>/dev/null | grep -qE " (D|T) $sym\$"; then
        echo "  have    $sym"
    else
        echo "  MISSING $sym"
    fi
done

echo
echo "=== netCtl (local address) ==="
for sym in netCtlInit netCtlGetInfo netCtlTerm; do
    if $NM -g --defined-only "$LIB/libnetctl.a" 2>/dev/null | grep -qE " (D|T) $sym\$"; then
        echo "  have    $sym (libnetctl.a)"
    else
        echo "  MISSING $sym (libnetctl.a)"
    fi
done

# the scratch directory (probe.c, probe.o) is removed by the EXIT trap above
