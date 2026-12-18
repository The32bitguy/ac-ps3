/* ps3audio_spu.h - PPU side of the SPU sound-effect mixer (console build only).
   ps3audio.c builds the jobs; this file runs the SPU thread.  spumix_shared.h
   holds the job layout, the kernel and the design rules. */
#ifndef PS3AUDIO_SPU_H
#define PS3AUDIO_SPU_H

#include "spumix_shared.h"

#if defined(__cplusplus)
extern "C" {
#endif

int  spumix_start(void);              /* start + self test; 1 = SPU mixing is on       */
int  spumix_up(void);                 /* 1 while the SPU is trusted                    */
void spumix_stop(void);               /* quit (bounded), terminate, close the image    */
void spumix_fail(const char *why);    /* log, terminate, latch off for the session     */
spumix_seg *spumix_segbuf(void);      /* SPUMIX_MAX_SEGS records, 128-aligned          */
void spumix_post(const spumix_job *j);/* copy the job, lwsync, ring the bell           */
int  spumix_done(void);               /* the posted job is finished (no wait)          */
int  spumix_wait(unsigned us);        /* bounded wait for it; 1 = finished             */
unsigned spumix_bad(void);            /* invalid records the SPU skipped (total)       */
void spumix_counters(unsigned *jobs, unsigned *chunks, unsigned *segs, unsigned *badrec);

#if defined(__cplusplus)
}
#endif

#endif /* PS3AUDIO_SPU_H */
