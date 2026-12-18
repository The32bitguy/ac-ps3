/* ps3ray.h -- R86: SPU occlusion ray table, PPU control (src/ps3ray.c). */
#ifndef PS3RAY_H
#define PS3RAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int  ps3ray_start(void);                 /* 1 = SPU up and self test passed */
void ps3ray_stop(void);
int  ps3ray_up(void);
void ps3ray_fail(const char *why);
uint8_t *ps3ray_bitmap(void);            /* solid map, bit (y << sfactor | x) */
int  ps3ray_post(int sfactor, uint32_t vxbits, uint32_t vybits, const uint8_t *trace);
int  ps3ray_collect(unsigned us, uint32_t *rdist, unsigned *waited_us);
void ps3ray_stats(unsigned *jobs, unsigned *ticks_last, unsigned *ticks_max, unsigned *ticks_sum);

/* r95: the world walk on the SPU (src/walk_kernel.h) */
typedef struct { int32_t lod[4]; uint32_t odistbits; } ps3ray_walkreq;
int  ps3ray_walk_up(void);                       /* walk self test passed and not latched off */
void ps3ray_walk_fail(const char *why);          /* latch the walk off (the ray table stays) */
uint8_t *ps3ray_defer(void);                     /* defer bitmaps, ps3ray_defer_off() layout */
void ps3ray_set_walk(const ps3ray_walkreq *req); /* for the next ps3ray_post(); NULL = no walk */
/* the posted job's stream: valid bytes so far, 1 if final; 0 if not this job's */
int  ps3ray_walk_poll(uint32_t *bytes, int *done, int *over);
const uint8_t *ps3ray_walk_stream(void);
void ps3ray_walk_stats(unsigned *jobs, unsigned *ticks_sum, unsigned *over, unsigned *st_off);

#ifdef __cplusplus
}
#endif

#endif
