/* config_types.h -- hand-written replacement for the file libogg's build system
   generates from config_types.h.in (we do not run autotools/cmake on the
   vendored copy).  Values are the ones cmake/configure detect on any modern
   GCC target: int16/int32/int64 are exactly short/int/long long. */
#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__

#include <stdint.h>

typedef int16_t  ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t  ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t  ogg_int64_t;
typedef uint64_t ogg_uint64_t;

#endif /* __CONFIG_TYPES_H__ */
