/* spu_music_shared.h -- the SPE music job's protocol, compiled by BOTH
 * spu-gcc (the job) and ppu-gcc (ps3music_spu.c), so it uses fixed-width types
 * only and no libc/PSL1GHT headers.  Same rules as halo's spu_vertices.h /
 * spu_mixer.h, which this copies:
 *
 *   * every shared structure is one 128-byte cache line, 128-aligned;
 *   * the SPU polls the *bell* with a reservation (mfc_getllar) on its own
 *     line, so the PPE's plain store of `head` after `lwsync` wakes it;
 *   * the SPU publishes the *echo* with mfc_putf behind the PCM it wrote, so
 *     "echo.tail >= n" means byte n's output is visible in main memory;
 *   * there is no mailbox and no event queue: a job is a whole chunk of music
 *     (thousands of samples), never a per-frame round trip (ps3 skill §1
 *     "job size decides whether SPU offload pays").
 *
 * Part of the AC-PS3 port.
 */
#ifndef ACPS3_SPU_MUSIC_SHARED_H
#define ACPS3_SPU_MUSIC_SHARED_H

#include <stdint.h>

/* Jobs in flight.  4 is not a tuning knob: the PPE only ever has one or two
 * buffers of decode-ahead outstanding, and a smaller ring keeps the LS`-side
 * job array (RING * 128 B, DMA'd) trivial. */
#define SPU_MUSIC_RING 4

/* Compressed input per job: whole Vorbis packets, [be32 len][payload pad4]*.
 * Two 16 KB MFC commands at most -- one MFC command moves at most 16 KB
 * (ps3 skill §5 DMA), which is the bug that silently killed the ioq3 SPU
 * vertex job. */
/* Compressed input per job: whole Vorbis packets, [be32 len][payload pad4]*.
 * One 16 KB MFC command at most -- an MFC command moves at most 16 KB
 * (ps3 skill §5 DMA), which is the bug that silently killed the ioq3 SPU
 * vertex job.  16 KB of compressed music is about a second of a 128 kbps
 * track, so a job carries plenty; what sets this number is the LS budget,
 * not throughput. */
#define SPU_MUSIC_IN_MAX 16384

/* PCM produced per job, bytes: 16 384 B = 8 192 stereo frames = 186 ms of
 * 44.1 kHz stereo music.  One mfc_put. */
#define SPU_MUSIC_OUT_MAX 16384

/* 1 ms of the SPU timebase: a wake if the bell's reservation event is lost
 * (halo's value). */
#define SPU_MUSIC_DECREMENTER 79800

#define SPU_MUSIC_RUNNING 1u
#define SPU_MUSIC_EXITED  2u

/* job.flags */
#define SPU_MUSIC_JOB_FIRST 0x0001u  /* stream start: discard all decoder state    */
#define SPU_MUSIC_JOB_HELLO 0x0002u  /* M1 self-test: transform in->out, no codec  */

/* echo.stage: what the job was doing, so a wedged SPU is attributable */
#define SPU_MUSIC_STAGE_IDLE   0u
#define SPU_MUSIC_STAGE_BELL   1u
#define SPU_MUSIC_STAGE_JOB    2u
#define SPU_MUSIC_STAGE_INPUT  3u
#define SPU_MUSIC_STAGE_DECODE 4u
#define SPU_MUSIC_STAGE_OUTPUT 5u
#define SPU_MUSIC_STAGE_ECHO   6u

/* The M1 hello job's transform: reproduced bit-for-bit by the PPE reference in
 * ps3music_spu.c and by the host harness. */
static inline uint8_t spu_music_hello_byte(uint8_t in, uint32_t i)
{
    return (uint8_t)(((uint32_t)in * 31u + i + 0x5au) & 0xffu);
}

typedef struct __attribute__((aligned(128))) {
    volatile uint32_t head;   /*   0  jobs committed; PPE stores after lwsync */
    volatile uint32_t quit;   /*   4  1 = exit after the current job         */
    uint32_t pad[30];
} spu_music_bell;             /* 128 */

typedef struct __attribute__((aligned(128))) {
    volatile uint32_t state;       /*   0  RUNNING / EXITED                  */
    volatile uint32_t tail;        /*   4  jobs whose output is in main memory */
    volatile uint32_t stage;       /*   8  SPU_MUSIC_STAGE_*                 */
    volatile uint32_t jobs;        /*  12  jobs executed                     */
    volatile uint32_t packets;     /*  16  vorbis packets decoded            */
    volatile uint32_t errors;      /*  20  md_feed/md_drain failures         */
    volatile uint32_t ls_used;     /*  24  LS heap high-water, bytes         */
    volatile uint32_t ls_limit;    /*  28  LS heap bytes available           */
    volatile uint32_t hdr_state;   /*  32  header packets seen (0..3)        */
    volatile uint32_t last_packets;/*  36  packets consumed by the last job  */
    volatile uint32_t last_in;     /*  40  input bytes of the last job       */
    volatile uint32_t last_pcm;    /*  44  PCM bytes of the last job         */
    volatile uint32_t last_err;    /*  48  last MD_ERR_*                     */
    volatile uint32_t in_bytes;    /*  52  compressed bytes consumed (total) */
    volatile uint32_t pcm_bytes;   /*  56  PCM bytes produced (total)        */
    volatile uint32_t mode;        /*  60  last non-zero job.flags           */
    volatile uint32_t ls_address;  /*  64  EA (in LS) of the SPU's own echo  */
    volatile uint32_t hello_bad;   /*  68  hello-job bytes that differ       */
    volatile uint32_t throttle;    /*  72  bell polls that slept             */
    uint32_t pad[13];
} spu_music_echo;                 /* 128 */

typedef struct __attribute__((aligned(128))) {
    /* PPE -> SPE */
    uint64_t in_ea;      /*   0  packet blob: [be32 len][payload pad4]*     */
    uint64_t out_ea;     /*   8  PCM destination (>= 128 B aligned)         */
    uint32_t in_bytes;   /*  16  blob bytes, <= SPU_MUSIC_IN_MAX            */
    uint32_t out_max;    /*  20  PCM bytes the destination can take         */
    uint32_t packets;    /*  24  packets in the blob                        */
    uint32_t flags;      /*  28  SPU_MUSIC_JOB_*                            */
    uint32_t seq;        /*  32  echoed back for sanity                     */

    /* SPE -> PPE: the SPE writes the whole 128-byte record back with a fenced
     * put before it publishes echo.tail, so once tail > n the PPE can read
     * these out of main memory without another synchronisation.  Without them
     * the PPE would have to guess a job's PCM length, and the echo can only
     * carry the *last* job's. */
    uint32_t out_bytes;  /*  36  PCM bytes produced (>= out_max)            */
    uint32_t in_used;    /*  40  blob bytes actually consumed               */
    uint32_t done_packets; /* 44 vorbis packets fed                         */
    uint32_t err;        /*  48  last MD_ERR_* (0 = fine)                   */
    uint32_t pad[19];
} spu_music_job;         /* 128 */

/* the layouts must agree between spu-gcc and ppu-gcc */
typedef char spu_music_layout_bell[sizeof(spu_music_bell) == 128 ? 1 : -1];
typedef char spu_music_layout_echo[sizeof(spu_music_echo) == 128 ? 1 : -1];
typedef char spu_music_layout_job[sizeof(spu_music_job) == 128 ? 1 : -1];

#endif /* ACPS3_SPU_MUSIC_SHARED_H */
