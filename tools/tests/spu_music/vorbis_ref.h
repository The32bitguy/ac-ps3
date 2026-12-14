/* vorbis_ref.h -- libvorbisfile reference decode for the SPE music harness.
 * See vorbis_ref.c: deliberately kept out of the harness translation unit so
 * the vendored libogg headers cannot shadow the system ones.
 */
#ifndef ACPS3_VORBIS_REF_H
#define ACPS3_VORBIS_REF_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decode the whole file to interleaved big-endian s16 in a malloc'd buffer.
 * Returns 0 on success (caller frees *out), -1 on error. */
int vorbis_ref_decode(const char *path, unsigned char **out, size_t *out_len,
                      int *channels, long *rate);

#ifdef __cplusplus
}
#endif

#endif /* ACPS3_VORBIS_REF_H */
