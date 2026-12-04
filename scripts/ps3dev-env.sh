#!/usr/bin/env bash
# scripts/ps3dev-env.sh -- source this to get a working PSL1GHT/PS3SDK environment.
#
#   . scripts/ps3dev-env.sh            # autodetect an existing prefix
#   PS3DEV=/c/ps3dev . scripts/ps3dev-env.sh
#
# Exports the variables every ps3dev tool expects:
#   PS3DEV       root of the SDK install (contains bin/, ppu/, spu/)
#   PSL1GHT      PSL1GHT install prefix (== PS3DEV on modern ps3dev meta installs)
#   PS3SDK       legacy alias used by some sample Makefiles
#   PS3LIBRARIES portlibs prefix (ps3libraries / SDL2 / zlib / png ...)
#   PATH         PS3DEV/bin (fself, make_self, pkg, sfo...) + ppu/spu binutils
#
# Works in WSL2 Linux, MSYS2 and CI. Nothing is written.

# Locate this script even when sourced.
_ps3dev_env_dir=$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)

if [ -z "${PS3DEV:-}" ]; then
  for cand in /usr/local/ps3dev /opt/ps3dev "$HOME/ps3dev" /c/ps3dev /mnt/c/ps3dev; do
    if [ -x "$cand/ppu/bin/ppu-gcc" ] || [ -x "$cand/bin/ppu-gcc" ] || [ -x "$cand/ppu/bin/powerpc64-ps3-elf-gcc" ]; then
      PS3DEV=$cand
      break
    fi
  done
fi
: "${PS3DEV:?ps3dev-env: no PS3DEV found - set PS3DEV=/path/to/ps3dev or run scripts/01-install-ps3dev.sh}"
export PS3DEV

# PSL1GHT: the meta installer puts headers/rules directly in $PS3DEV
# (base_rules, ppu_rules, include -> ppu/include). Older layouts use $PS3DEV/psl1ght.
if [ -z "${PSL1GHT:-}" ]; then
  if [ -f "$PS3DEV/base_rules" ] || [ -d "$PS3DEV/ppu/include/sysutil" ]; then
    PSL1GHT=$PS3DEV
  elif [ -d "$PS3DEV/psl1ght" ]; then
    PSL1GHT=$PS3DEV/psl1ght
  else
    PSL1GHT=$PS3DEV
  fi
fi
export PSL1GHT
export PS3SDK="${PS3SDK:-$PS3DEV}"
export PS3LIBRARIES="${PS3LIBRARIES:-$PS3DEV/portlibs/ppu}"

# PATH: SDK tools + cross binutils (idempotent).
case ":$PATH:" in
  *":$PS3DEV/bin:"*) ;;
  *) PATH="$PS3DEV/bin:$PATH" ;;
esac
case ":$PATH:" in
  *":$PS3DEV/ppu/bin:"*) ;;
  *) PATH="$PS3DEV/ppu/bin:$PATH" ;;
esac
case ":$PATH:" in
  *":$PS3DEV/spu/bin:"*) ;;
  *) PATH="$PS3DEV/spu/bin:$PATH" ;;
esac
export PATH

# Toolchain spec expected by psl1ght rules / ps3libraries configure scripts.
export CC="${CC_PS3:-ppu-gcc}"
export CXX="${CXX_PS3:-ppu-g++}"
export AR="${AR_PS3:-ppu-ar}"
export RANLIB="${RANLIB_PS3:-ppu-ranlib}"
export OBJDUMP="${OBJDUMP_PS3:-ppu-lv2-objdump}"
unset CC_PS3 CXX_PS3 AR_PS3 RANLIB_PS3 OBJDUMP_PS3

export PS3DEV_ENV_SOURCED=1
