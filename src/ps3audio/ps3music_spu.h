/* ps3music_spu.h -- the PPE side of the SPE music decoder.
 *
 * oggstream.cpp uses this instead of calling ov_read() on the frame thread:
 * the PCM comes out of a ring that an SPE fills in whole chunks (12 KB of PCM
 * per job), so the decoder cost leaves the frame and the PPE only copies.
 *
 * Everything here is PS3-only (it calls lv2's sysSpu* API); host builds never
 * see this file.
 */
#ifndef ACPS3_PS3MUSIC_SPU_H
#define ACPS3_PS3MUSIC_SPU_H

#ifdef PS3

/* ps3music_spu.c is C; oggstream.cpp (C++) calls into it, so the names must
 * not be mangled. */
#ifdef __cplusplus
extern "C" {
#endif

/* One music stream at a time (that is all the game has). */
typedef struct ps3music ps3music;

/* Set up the SPE once per process (lv2 SPU syscalls, image import, the thread
 * group).  Returns 1 when the SPE is running, 0 when the PPE must decode --
 * which is also what a build with `spu=0` in acps3-dbg.cfg does. */
int  ps3music_init(void);
void ps3music_shutdown(void);
/* 1 when the SPE thread is up and has not been latched off. */
int  ps3music_up(void);

/* Open a stream.  Returns NULL when the SPE path cannot take this file (not
 * Ogg, a block size the SPE build has no window table for, no memory) -- the
 * caller must then keep using libvorbis.  `filepath` is a relative path under
 * the install root, opened through the game's own file layer by the caller and
 * handed over as a read/seek pair (see ops). */
typedef struct {
    /* read: bytes read, 0 = EOF, < 0 = error.  seek: 0 = ok. */
    int (*read)(void *ctx, unsigned char *dst, int n);
    int (*seek)(void *ctx, long pos);
} ps3music_io;

ps3music *ps3music_open(ps3music_io ops, void *ctx);
void      ps3music_close(ps3music *m);

/* Fill `dst` with up to `want` bytes of interleaved big-endian s16 PCM.
 * Returns bytes written (> 0), 0 at end of stream, < 0 on error.
 * Blocks (bounded) only when the ring is empty and the stream is not over --
 * that is the starvation case, and the SPU job's own 100 ms bound applies. */
int  ps3music_read(ps3music *m, unsigned char *dst, int want);

/* Restart the stream from the beginning (the music loop). */
void ps3music_rewind(ps3music *m);

/* Keep the ring topped up.  Call once per frame; never blocks. */
void ps3music_service(ps3music *m);

/* 1 when the SPE is doing this stream's decode (0 = the PPE fallback). */
int  ps3music_using_spe(const ps3music *m);

/* Stream parameters, valid after the first read. */
long ps3music_rate(const ps3music *m);
int  ps3music_channels(const ps3music *m);

/* Statistics line for the diagnostics log (ACPS3-SPU ...), rate-limited by the
 * caller.  Returns the number of SPE jobs run so far. */
unsigned ps3music_jobs(const ps3music *m);

/* Free bytes of the PCM ring / slots ready -- for the per-frame log. */
void ps3music_ring(const ps3music *m, int *ready_slots, int *free_slots);

#ifdef __cplusplus
}
#endif

#endif /* PS3 */

#endif /* ACPS3_PS3MUSIC_SPU_H */
