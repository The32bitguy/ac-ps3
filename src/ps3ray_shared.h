/* ps3ray_shared.h -- R86: records shared by the PPU (src/ps3ray.c) and the SPU
 * occlusion ray-table job (src/spu/spu_raytable.c).  Same rules as the R78 SPU
 * mixer (src/ps3audio/spumix_shared.h): fixed-size records, 128-byte aligned, no
 * heap on the SPU, every PPU wait bounded, any failure -> the PPU float path for
 * the rest of the session.
 *
 *   PPU: write job, lwsync, bell.head = n          (once per frame)
 *   SPU: wakes on the bell line (getllar), DMAs the job and the solid bitmap,
 *        runs rtk_table() (src/raytable_kernel.h), puts rdist[] and then,
 *        fenced behind it, the echo with tail = n
 *   PPU: before the first occlusion test of the frame, waits (bounded) for tail == n
 */
#ifndef PS3RAY_SHARED_H
#define PS3RAY_SHARED_H

#include <stdint.h>
#include "raytable_kernel.h"
#include "walk_kernel.h"

#define PS3RAY_RUNNING 0x52554e31u   /* "RUN1" */
#define PS3RAY_EXITED  0x45584954u   /* "EXIT" */
#define PS3RAY_DECREMENTER 80000u    /* idle poll, ~1 ms of the 79.8 MHz timebase */

typedef struct
{
    volatile uint32_t head;          /* last job posted */
    volatile uint32_t quit;
    uint32_t pad[30];
} __attribute__((aligned(128))) ps3ray_bell;

typedef struct
{
    volatile uint32_t state;         /* PS3RAY_RUNNING / PS3RAY_EXITED */
    volatile uint32_t tail;          /* last job finished */
    volatile uint32_t jobs;
    volatile uint32_t bad;           /* rejected job records */
    volatile uint32_t last_bad;
    volatile uint32_t ticks;         /* last job, decrementer ticks (79.8 MHz) */
    volatile uint32_t ticks_max;
    volatile uint32_t ticks_sum_lo;  /* running sum, for the mean */
    volatile uint32_t ls_top;
    volatile uint32_t walk_jobs;     /* r95: walks run */
    volatile uint32_t walk_ticks;    /* last walk, decrementer ticks */
    volatile uint32_t walk_ticks_sum;
    volatile uint32_t walk_over;     /* walks that filled the stream buffer */
    volatile uint32_t walk_st_off;   /* walks without the range-max table (odd ray table) */
    uint32_t pad[18];
} __attribute__((aligned(128))) ps3ray_echo;

/* r95: progress of the frame's walk stream (src/walk_kernel.h records), put by the SPU
 * after every record, fenced behind the record's own put. */
typedef struct
{
    volatile uint32_t seq;           /* job index the stream belongs to */
    volatile uint32_t bytes;         /* valid stream bytes */
    volatile uint32_t done;          /* 1 = walk finished (bytes final) */
    volatile uint32_t over;          /* 1 = stream buffer full, the rest is missing */
    uint32_t pad[28];
} __attribute__((aligned(128))) ps3ray_walkprog;

#define PS3RAY_WALK_CAP      8192u   /* stream bytes per frame (typ. ~1.5 KB) */

/* defer / occlusion bitmaps per mip: (1 << (sf - mip))^2 bits, each level padded to 16 bytes */
static inline uint32_t ps3ray_mip_bytes(int sf, int mip)
{
    uint32_t c = 1u << (sf - mip), b = (c * c + 7u) / 8u;
    return (b + 15u) & ~15u;
}
static inline uint32_t ps3ray_defer_off(int sf, int mip)   /* mips 1..5 packed in order */
{
    uint32_t o = 0; int m;
    for (m = 1; m < mip; m++) o += ps3ray_mip_bytes(sf, m);
    return o;
}
#define PS3RAY_DEFER_BYTES   (ps3ray_defer_off(RTK_MAXSFACTOR, WK_MAX_MIP + 1))
#define PS3RAY_DEFER_MAX     11008u   /* >= PS3RAY_DEFER_BYTES for sfactor 9 (10912) */

typedef struct
{
    uint64_t bitmap_ea;              /* RTK_BITMAP_BYTES max, 128-aligned */
    uint64_t out_ea;                 /* RTK_NUMRAYS floats, 128-aligned */
    uint32_t seq;
    uint32_t sfactor;                /* 1..RTK_MAXSFACTOR */
    uint32_t vxbits, vybits;         /* camera x, y as float bits, 1 <= v < 2^sfactor */
    uint32_t walk;                   /* r95: 1 = run the world walk after the table */
    int32_t  lod[4];                 /* lodleft, lodright, lodtop, lodbot */
    uint32_t odistbits;
    uint64_t defer_ea;               /* PS3RAY_DEFER_MAX, 128-aligned */
    uint64_t wout_ea;                /* PS3RAY_WALK_CAP, 128-aligned */
    uint64_t prog_ea;                /* ps3ray_walkprog */
    uint32_t pad[14];
    uint8_t  trace[RTK_NUMRAYS4 / 8];/* bit i = trace ray i */
} __attribute__((aligned(128))) ps3ray_job;

/* SPU-side check of a job record: 0 = fine, else a code for the echo */
static inline uint32_t ps3ray_job_check(const ps3ray_job *j)
{
    uint32_t ex, ey;
    if (j->sfactor < 1 || j->sfactor > RTK_MAXSFACTOR) return 1;
    if ((j->bitmap_ea & 127u) || (j->out_ea & 127u) || !j->bitmap_ea || !j->out_ea) return 2;
    ex = (j->vxbits >> 23) & 0xffu; ey = (j->vybits >> 23) & 0xffu;
    /* 1 <= v < 2^sfactor: exponent 127 .. 127 + sfactor - 1, sign clear */
    if ((j->vxbits >> 31) || (j->vybits >> 31)) return 3;
    if (ex < 127 || ex > 126 + j->sfactor || ey < 127 || ey > 126 + j->sfactor) return 3;
    return 0;
}

#endif
