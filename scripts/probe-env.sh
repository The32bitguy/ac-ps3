#!/usr/bin/env bash
# scripts/probe-env.sh -- T02 step 1: environment probe for the PS3 toolchain.
#
# Runs INSIDE a Linux environment (WSL2 distro, MSYS2 bash, or CI runner) and
# prints everything docs/build-ps3.md needs to know about the machine.
# Usage:  bash scripts/probe-env.sh            (writes to stdout)
#         bash scripts/probe-env.sh > build-ps3-logs/00-probe.txt
set -u

hr() { printf '\n--- %s ---\n' "$1"; }

hr "date (UTC)"
date -u

hr "uname"
uname -a

hr "os-release"
cat /etc/os-release 2>/dev/null || echo "(no /etc/os-release)"

hr "kernel / host"
[ -r /proc/version ] && cat /proc/version

hr "cpu / ram"
nproc 2>/dev/null || echo "(no nproc)"
[ -r /proc/meminfo ] && head -3 /proc/meminfo

hr "free disk"
df -h / /tmp /usr/local 2>/dev/null | sort -u

hr "ps3 environment variables"
env | grep -iE '^(PS3DEV|PSL1GHT|PS3SDK|PS3LIBRARIES|CELL_)|^(PATH=)' | sed 's/^/  /' || true
echo "  PS3DEV=${PS3DEV:-<unset>}"
echo "  PSL1GHT=${PSL1GHT:-<unset>}"
echo "  PS3SDK=${PS3SDK:-<unset>}"
echo "  PS3LIBRARIES=${PS3LIBRARIES:-<unset>}"

hr "existing ps3dev install"
for d in /usr/local/ps3dev /opt/ps3dev /c/ps3dev /mnt/c/ps3dev "$HOME/ps3dev"; do
  if [ -d "$d" ]; then
    echo "  present: $d"
    ls "$d" 2>/dev/null | head -10 | sed 's/^/    /'
  else
    echo "  absent : $d"
  fi
done

hr "cross tools already on PATH"
for t in ppu-gcc ppu-g++ ppu-ld ppu-objdump ppu-lv2-objdump spu-gcc make_fself make_self \
         fself self2elf lv2-elf2self pkg-config cmake; do
  p=$(command -v "$t" 2>/dev/null) && echo "  $t -> $p" || echo "  $t -> (missing)"
done

hr "host build tools"
for t in gcc g++ make git curl wget python3 python bison flex patch autoconf automake \
         libtool texinfo makeinfo svn patch tar bzip2 xz unzip ninja pkg-config clang \
         cmake sha256sum ccache docker; do
  if command -v "$t" >/dev/null 2>&1; then
    printf '  %-12s %s\n' "$t" "$(command -v "$t")"
  else
    printf '  %-12s (missing)\n' "$t"
  fi
done

hr "host compiler version"
( gcc --version 2>/dev/null | head -1 ) || true
( g++ --version 2>/dev/null | head -1 ) || true
( clang --version 2>/dev/null | head -1 ) || true

hr "dev libraries (headers) needed by ps3toolchain"
for h in /usr/include/elf.h /usr/include/gmp.h /usr/include/ncurses.h /usr/include/zlib.h \
         /usr/include/x86_64-linux-gnu/gmp.h /usr/include/openssl/ssl.h; do
  [ -e "$h" ] && echo "  ok      $h" || echo "  missing $h"
done

hr "network reachability"
for u in https://github.com/ https://sourceware.org/pub/binutils/releases/ \
         https://ftp.gnu.org/gnu/gcc/ https://git.savannah.gnu.org/ ; do
  code=$(curl -sS -o /dev/null -m 25 -w '%{http_code}' "$u" 2>/dev/null || echo "ERR")
  echo "  $code  $u"
done

hr "wsl specifics"
if [ -n "${WSL_DISTRO_NAME:-}" ]; then
  echo "  WSL_DISTRO_NAME=$WSL_DISTRO_NAME"
  echo "  WSL_INTEROP=${WSL_INTEROP:-<unset>}"
  echo "  /mnt/c mounted: $( [ -d /mnt/c ] && echo yes || echo no )"
else
  echo "  (not running under WSL)"
fi

hr "end of probe"
