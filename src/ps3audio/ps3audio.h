/* ps3audio.h - internal interface of the PS3 audio shim (src/ps3audio).

   Engine code must include only "AL/al.h" + "AL/alc.h"; everything here is
   private to the shim (and to tools/tests/audio_test.cpp, which drives the
   mixer deterministically and taps the rendered PCM).

   Two layers:
     ps3audio_device.c - cellAudio port + feeder thread + int16 ring buffer.
                         Built with PS3AUDIO_HOST_NULL the port and the thread
                         are gone; the ring stays and becomes the capture tap.
     ps3audio.c        - the OpenAL objects and the PPU software mixer, which
                         renders S16 stereo 48 kHz into that ring.

   Latency knobs are macros so a build (or a test) can override them; the
   numbers and their justification are in docs/audio-port.md.
*/
#ifndef PS3AUDIO_H
#define PS3AUDIO_H

#if defined(__cplusplus)
extern "C" {
#endif

/* cellAudio's port contract is fixed by the hardware: 48 kHz, and the lv2
   audio driver hands out 256-frame blocks. AUDIO_BLOCK_8 = 8 blocks queued
   (2048 frames = 42.7 ms of hardware buffer). */
#define PS3AUDIO_RATE            48000
#define PS3AUDIO_BLOCK_FRAMES    256
#define PS3AUDIO_PORT_BLOCKS     8

/* The ring the mixer renders into and the feeder drains. It only has to
   absorb scheduler jitter and a frame that overruns: 16384 frames = 341 ms. */
#define PS3AUDIO_RING_FRAMES     16384

/* How far ps3audio_pump() renders ahead of the feeder. 1536 frames = 32 ms:
   one 60 Hz frame (16.7 ms) plus slack, so a normal frame never underruns.
   Lower it to 768 (16 ms) for tighter gunshot latency once the frame loop is
   stable; raise it if RPCS3 stalls on asset loads. */
#define PS3AUDIO_MIXAHEAD_FRAMES 1536

/* Object tables. AC's soundchannels cvar ranges 4..1024 and initsound() starts
   at 16 (audiomanager.cpp); 128 sources covers the 1024 case only partly, so
   alGenSources() refuses beyond this and the source scheduler degrades to what
   it has - no crash, no silent truncation. */
#define PS3AUDIO_MAX_SOURCES     128
#define PS3AUDIO_MAX_BUFFERS     1024
#define PS3AUDIO_QUEUE_MAX       32

/* Console-build instrumentation: every Nth mixer pump (alcProcessContext, i.e.
   one per rendered frame) ps3audio.c prints how many sources are playing, how
   many frames it mixed and how deep the ring is.  60 frames = ~1 s at 60 fps,
   so TTY.log proves the mixer is alive without burying the boot trace.  The
   host build does not print it at all (no PS3AUDIO_HOST_NULL). */
#define PS3AUDIO_PUMP_LOG_EVERY  60

/* ---- device / ring (ps3audio_device.c) ---- */

int   ps3audio_dev_open(void);    /* cellAudio port + feeder; 1 on success */
void ps3audio_dev_close(void);    /* stop + close the port, join the feeder */
int   ps3audio_host_null(void);   /* 1 when built with PS3AUDIO_HOST_NULL */

int   ps3audio_dev_ring_space(void);                                  /* free frames */
int   ps3audio_dev_ring_begin(short **dst, int maxframes);            /* reserve contiguous frames */
void  ps3audio_dev_ring_end(int frames);                              /* commit */
int   ps3audio_dev_ring_available(void);                              /* frames ready to play */
int   ps3audio_dev_ring_read(short *dst, int frames);                 /* consume (feeder / test tap) */
void  ps3audio_dev_stats(unsigned *silent, unsigned *partial);        /* starvation counters */
void  ps3audio_dev_ring_layout(short **ring16, float **ringf, volatile unsigned **write, int *frames); /* R78: for the SPU mixer */

/* ---- mixer / AL front end (ps3audio.c) ---- */

int   ps3audio_render(int frames);  /* mix frames into the ring; returns frames written */
void  ps3audio_pump(void);          /* render up to PS3AUDIO_MIXAHEAD_FRAMES */
void  ps3audio_shutdown(void);      /* free all AL objects and reset the mixer */

/* R78: how ps3audio_pump() mixes.  0 = the PPU mixer (mixSource, as before R78);
   1 = SPU jobs (console only; falls back to 0 on any failure);
   2 = the same jobs rendered on the PPU by the SPU's kernel (host tests, diagnostics). */
void  ps3audio_set_mixmode(int mode);
int   ps3audio_get_mixmode(void);
void  ps3audio_mixstats(unsigned *jobs, unsigned *segs, unsigned *segovf, unsigned *invalid, unsigned *ppuPumps); /* R78: since start (tests) */

#if defined(__cplusplus)
}
#endif

#endif /* PS3AUDIO_H */
