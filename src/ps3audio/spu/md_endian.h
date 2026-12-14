/* md_endian.h -- BYTE_ORDER for the vendored Tremor, on every toolchain that
 * compiles it (host gcc/g++ for the reference harness, spu-gcc for the SPE job).
 *
 *   * force-included (-include md_endian.h) before any Tremor source, so that
 *     misc.h's `#if BYTE_ORDER==LITTLE_ENDIAN` / `==BIG_ENDIAN` union trick for
 *     the 64-bit multiply picks the right half of ogg_int64_t;
 *   * derived from GCC's own __BYTE_ORDER__ built-in, which exists on x86
 *     (little) and on the Cell SPU (big) alike -- no per-target #ifdef, so the
 *     *same* source compiles identically on both and the byte-exact host-vs-SPE
 *     comparison in tools/tests/spu_music actually compares the codec, not the
 *     build flags.
 *
 * Part of the AC-PS3 port; not part of Tremor or libogg.
 */
#ifndef ACPS3_MD_ENDIAN_H
#define ACPS3_MD_ENDIAN_H

#ifndef BYTE_ORDER
#  ifndef __BYTE_ORDER__
#    error "md_endian.h needs GCC's __BYTE_ORDER__ builtin"
#  endif
#  define BIG_ENDIAN    4321
#  define LITTLE_ENDIAN 1234
#  define PDP_ENDIAN    3412
#  if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#    define BYTE_ORDER BIG_ENDIAN
#  elif __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#    define BYTE_ORDER LITTLE_ENDIAN
#  else
#    error "unsupported __BYTE_ORDER__"
#  endif
#endif

#endif /* ACPS3_MD_ENDIAN_H */
