/* ps3audio_device.c - the cellAudio port, its feeder thread, and the int16
   ring between the PPU mixer (ps3audio.c) and that port.

   Taken from both PS3 audio references in vendor/samples:

   - vendor/samples/xash3d-platform-ps3/s_ps3.c: the port bring-up order
     (sysModuleLoad(SYSMODULE_AUDIO) -> audioInit -> audioPortOpen(numChannels
     =AUDIO_PORT_2CH, numBlocks=AUDIO_BLOCK_8, attrib=AUDIO_PORT_INITLEVEL,
     level=1.0f) -> audioGetPortConfig -> audioCreateNotifyEventQueue ->
     audioSetNotifyEventQueue -> sysEventQueueDrain -> audioPortStart), the
     feeder thread at priority 100 / 0x4000 stack, the "staging is 16-byte
     aligned because audioDataStart is not, and a misaligned float store
     faults" rule, and the block index (readIndex + 1) % numBlocks. It also
     settled the split we copy: mix on the main thread, let the feeder ONLY
     copy - a missed ~5.3 ms block deadline is audible.
   - vendor/samples/halo-ps3-port/src/ps3_audio.c: the same bring-up, plus the
     free-running writer/reader counters with an explicit barrier before the
     index becomes visible, and zero-filling a shortfall instead of replaying
     stale ring content.

   Differences from both: our mixer writes S16 (not float) into the ring -
   alBufferData() data is S16 native-endian, so the mixer never converts on the
   input side - and the feeder converts S16 -> f32 (1/32768) on the way into
   the port, exactly as s_ps3.c does for its int16 snd.buffer.

   Built with -DPS3AUDIO_HOST_NULL there is no sysmodule, no lv2 port and no
   thread: the same ring stays, nothing drains it, and ps3audio_dev_ring_read()
   is the capture tap the host test reads. All mixer math and all AL semantics
   are identical in both builds.
*/

#include <stdlib.h>
#include <string.h>

#include "ps3audio.h"

#ifndef PS3AUDIO_HOST_NULL

#include <stdio.h>

#include <sys/types.h>
#include <sys/thread.h>
#include <sys/event_queue.h>
#include <sysmodule/sysmodule.h>
#include <audio/audio.h>

#endif /* PS3AUDIO_HOST_NULL */

#define RING_FRAMES PS3AUDIO_RING_FRAMES
#define RING_MASK   (RING_FRAMES - 1)
#define CHANNELS    2

/* One writer (ps3audio_render on the main thread) and one reader (the feeder,
   or the host test): free-running frame counters, wrap-safe by unsigned
   arithmetic. Halo's ps3_audio.c does the same.
 *
 * `ring` holds the mixer's native S16 (what alBufferData() gives us, and what
 * the host tests tap through ps3audio_dev_ring_read()).  `ringF` is the same
 * audio pre-converted to the float32 the cellAudio port expects: the
 * conversion happens in ps3audio_dev_ring_end(), i.e. on the mixer thread, so
 * the feeder only has to memcpy a finished block. Converting in the feeder was
 * a 512-iteration scalar loop inside the 5.33 ms deadline (W8-H §15c). */
/* R78: 128-byte aligned and the write counter 16-byte aligned, so the SPU mixer
   can DMA chunks into both rings and the counter behind them (spumix_shared.h). */
static short ring[RING_FRAMES * CHANNELS] __attribute__((aligned(128)));
static float ringF[RING_FRAMES * CHANNELS] __attribute__((aligned(128)));
static volatile unsigned ringWrite __attribute__((aligned(16)));
static volatile unsigned ringRead;

static int ringInitialised;

static volatile unsigned silentBlocks;
static volatile unsigned partialBlocks;

/* Feeder-side read of the float mirror; defined with the other ring functions
   at the bottom and used only by feederMain() (so it is cellAudio-only). */
#ifndef PS3AUDIO_HOST_NULL
static int ring_read_float(float *dst, int frames);
#endif

#ifndef PS3AUDIO_HOST_NULL
/* ---- PS3: cellAudio port + feeder thread ---- */

static audioPortConfig  portConfig;
static u32              portNumber;
static sys_event_queue_t eventQueue;
static sys_ipc_key_t    queueKey;
static sys_ppu_thread_t feederThread;
static volatile int     feederQuit;
static int              portRunning;
static volatile unsigned feederBlocks;

/* The cellAudio block-feeder thread.
 *
 * One 256-frame block per notify event, i.e. a 5.33 ms deadline, so this thread
 * does exactly three things per block and nothing else: take the freed block
 * index, memcpy one pre-mixed float block into it, bump a counter.  No mixing,
 * no format conversion, no logging, no locks (ps3 skill §6 "Service the event
 * queue with real-time discipline", §11 #6).  The int16 -> float32 conversion
 * happens in ps3audio_dev_ring_end() on the mixer thread; the counters are
 * printed from ps3audio.c's pump line and ps3audio_dev_close(), both of which
 * run on normal threads.
 *
 * What was here before W8-I: a 512-iteration scalar int16->float loop plus
 * printf() calls (one every 512 blocks, and two more on the first/stop path)
 * inside the deadline.  A TTY write on that thread is a multi-millisecond
 * syscall and is audible (W8-H row 15c, skill §6/§10). */
static void feederMain(void *arg)
{
    /* audioDataStart is not always 16-byte aligned, and a misaligned float
       store faults on this ABI: fill an aligned block, then copy it whole. */
    static float staging[PS3AUDIO_BLOCK_FRAMES * CHANNELS] __attribute__((aligned(16)));
    volatile u64 *readIndex = (volatile u64 *)(uintptr_t)portConfig.readIndex;
    float *portData = (float *)(uintptr_t)portConfig.audioDataStart;
    u64 blockCount = portConfig.numBlocks;
    sys_event_t event;

    (void)arg;

    if(!readIndex || !portData || !blockCount)
    {
        /* Unusable port: nothing this thread can do, and nothing it can log
           either without breaking the "no syscalls here" rule.  The port
           bring-up lines ps3audio_dev_open() printed are the evidence. */
        sysThreadExit(1);
        return;
    }

    while(!feederQuit)
    {
        u64 block;
        int frames;

        if(sysEventQueueReceive(eventQueue, &event, 20 * 1000) != 0) continue; /* timeout, recheck quit */
        if(feederQuit) break;

        block = (*readIndex + 1) % blockCount;
        /* Pre-converted float block from the ring: a memcpy, nothing else. */
        frames = ring_read_float(staging, PS3AUDIO_BLOCK_FRAMES);

        if(frames < PS3AUDIO_BLOCK_FRAMES)
        {
            /* Starvation: emit silence, never stale ring content. The mixer
               parks nothing, so the next block resumes exactly where the
               rendered audio ended. Zeroing an aligned block's tail is a
               store, not a syscall. */
            memset(staging + frames * CHANNELS, 0,
                   (size_t)(PS3AUDIO_BLOCK_FRAMES - frames) * CHANNELS * sizeof(float));
            if(frames) partialBlocks++;
            else silentBlocks++;
        }

        memcpy(portData + block * PS3AUDIO_BLOCK_FRAMES * CHANNELS, staging, sizeof(staging));

        /* The only other work in this loop: a volatile increment.  The proof
           that the port is being clocked is printed by the mixer thread from
           ps3audio_dev_feeder_blocks() (ps3audio.c, pump line). */
        feederBlocks++;
    }

    sysThreadExit(0);
}

/* Blocks the cellAudio driver has asked for so far: the mixer-side log line
 * uses it to prove the port is clocked, without a printf on this thread. */
unsigned ps3audio_dev_feeder_blocks(void)
{
    return feederBlocks;
}

int ps3audio_host_null(void)
{
    return 0;
}

int ps3audio_dev_open(void)
{
    static char feederName[] = "ps3audio_feeder";
    audioPortParam params;
    s32 result;

    if(portRunning) return 1;

    result = sysModuleLoad(SYSMODULE_AUDIO);
    printf("audio: sysModuleLoad(SYSMODULE_AUDIO) = 0x%08x%s\n", (unsigned int)result,
           result == 0 ? "" : (result == (s32)SYSMODULE_ERR_DUPLICATE ? " (already loaded)" : " (FAILED)"));
    if(result != 0 && result != (s32)SYSMODULE_ERR_DUPLICATE) return 0;

    result = audioInit();
    printf("audio: cellAudioInit (audioInit) = 0x%08x\n", (unsigned int)result);
    if(result != 0) return 0;

    memset(&params, 0, sizeof(params));
    params.numChannels = AUDIO_PORT_2CH;
    params.numBlocks   = PS3AUDIO_PORT_BLOCKS;
    params.attrib      = AUDIO_PORT_INITLEVEL;
    params.level       = 1.0f;

    result = audioPortOpen(&params, &portNumber);
    printf("audio: cellAudio port open = 0x%08x (port %u, %d ch, %d blocks, init level %.2f)\n",
           (unsigned int)result, (unsigned int)portNumber, (int)params.numChannels,
           (int)params.numBlocks, params.level);
    if(result != 0)
    {
        audioQuit();
        return 0;
    }

    result = audioGetPortConfig(portNumber, &portConfig);
    if(result != 0)
    {
        audioPortClose(portNumber);
        audioQuit();
        return 0;
    }

    printf("audio: port config: %u blocks, readIndex %u, dataStart 0x%08x\n",
           (unsigned int)portConfig.numBlocks, (unsigned int)portConfig.readIndex,
           (unsigned int)portConfig.audioDataStart);

    result = audioCreateNotifyEventQueue(&eventQueue, &queueKey);
    if(result != 0)
    {
        audioPortClose(portNumber);
        audioQuit();
        return 0;
    }

    result = audioSetNotifyEventQueue(queueKey);
    if(result != 0)
    {
        sysEventQueueDestroy(eventQueue, 0);
        audioPortClose(portNumber);
        audioQuit();
        return 0;
    }

    printf("audio: notify event queue set (key 0x%08x)\n", (unsigned int)queueKey);

    sysEventQueueDrain(eventQueue);

    result = audioPortStart(portNumber);
    printf("audio: cellAudio port start = 0x%08x\n", (unsigned int)result);
    if(result != 0)
    {
        audioRemoveNotifyEventQueue(queueKey);
        sysEventQueueDestroy(eventQueue, 0);
        audioPortClose(portNumber);
        audioQuit();
        return 0;
    }

    ringWrite = ringRead = 0;
    __sync_synchronize();
    silentBlocks = partialBlocks = 0;
    feederQuit = 0;
    feederBlocks = 0;
    portRunning = 1;

    /* Priority 100: above the engine's main thread. A block that misses its
       ~5.3 ms deadline is an audible click, and the feeder only has to copy
       1 KB, so it must preempt. */
    if(sysThreadCreate(&feederThread, feederMain, NULL, 100, 0x4000,
                       THREAD_JOINABLE, feederName) != 0)
    {
        printf("audio: feeder thread create FAILED\n");
        portRunning = 0;
        audioPortStop(portNumber);
        audioRemoveNotifyEventQueue(queueKey);
        sysEventQueueDestroy(eventQueue, 0);
        audioPortClose(portNumber);
        audioQuit();
        return 0;
    }

    printf("audio: feeder thread started (prio 100, stack 0x4000), 2ch 48 kHz, %d x %d-frame blocks\n",
           PS3AUDIO_PORT_BLOCKS, PS3AUDIO_BLOCK_FRAMES);
    return 1;
}

void ps3audio_dev_close(void)
{
    u64 joinResult;

    if(!portRunning) return;

    portRunning = 0;
    feederQuit = 1;
    sysThreadJoin(feederThread, &joinResult);

    /* The feeder's stop line, printed here because the thread that owns this
       line is a normal thread and the feeder's is not. */
    printf("audio: feeder: stopped after %u blocks, silent %u, short %u\n",
           (unsigned int)feederBlocks, (unsigned int)silentBlocks, (unsigned int)partialBlocks);

    audioPortStop(portNumber);
    audioRemoveNotifyEventQueue(queueKey);
    sysEventQueueDestroy(eventQueue, 0);
    audioPortClose(portNumber);
    audioQuit();
}

#else /* PS3AUDIO_HOST_NULL: no port, no thread, the ring is the capture tap */

int ps3audio_host_null(void)
{
    return 1;
}

int ps3audio_dev_open(void)
{
    ringWrite = ringRead = 0;
    __sync_synchronize();
    silentBlocks = partialBlocks = 0;
    return 1;
}

void ps3audio_dev_close(void)
{
    ringWrite = ringRead = 0;
}

#endif /* PS3AUDIO_HOST_NULL */

/* ---- ring buffer, shared by both builds ---- */

/* R78: the ring's memory for the SPU mixer, which writes chunks and then the
   counter itself while a job runs (the PPU does not touch the ring meanwhile). */
void ps3audio_dev_ring_layout(short **ring16, float **ringf, volatile unsigned **write, int *frames)
{
    if(!ringInitialised)
    {
        memset(ring, 0, sizeof(ring));
        ringInitialised = 1;
    }
    *ring16 = ring;
    *ringf = ringF;
    *write = &ringWrite;
    *frames = RING_FRAMES;
}


int ps3audio_dev_ring_space(void)
{
    return RING_FRAMES - (int)(ringWrite - ringRead);
}

int ps3audio_dev_ring_begin(short **dst, int maxframes)
{
    int space, contiguous, frames;
    unsigned slot;

    if(!ringInitialised)
    {
        memset(ring, 0, sizeof(ring));
        ringInitialised = 1;
    }

    if(maxframes <= 0) return 0;

    space = ps3audio_dev_ring_space();
    slot = ringWrite & RING_MASK;
    contiguous = RING_FRAMES - (int)slot;

    frames = maxframes;
    if(frames > space) frames = space;
    if(frames > contiguous) frames = contiguous; /* keep the reservation contiguous */
    if(frames <= 0)
    {
        *dst = NULL;
        return 0;
    }

    *dst = ring + (size_t)slot * CHANNELS;
    return frames;
}

void ps3audio_dev_ring_end(int frames)
{
    int i;

    if(frames <= 0) return;

    /* Pre-convert the block just committed into the float mirror HERE, on the
     * mixer thread: the cellAudio feeder must not do arithmetic, only memcpy
     * (ps3 skill §6: "the audio thread should never mix, decode ..."; the port
     * wants float32 in -1..1, the mixer's native format is S16).  ring_begin()
     * keeps every reservation contiguous, so the frames are a straight run from
     * the current write slot. */
    {
        unsigned slot = ringWrite & RING_MASK;
        const short *src = ring + (size_t)slot * CHANNELS;
        float *dst = ringF + (size_t)slot * CHANNELS;

        for(i = 0; i < frames * CHANNELS; i++)
            dst[i] = src[i] * (1.0f / 32768.0f);
    }

    /* The samples must be visible before the feeder sees the new index. */
    __sync_synchronize();
    ringWrite += (unsigned)frames;
}

int ps3audio_dev_ring_available(void)
{
    return (int)(ringWrite - ringRead);
}

/* Copies up to `frames` frames, crossing the wrap in as many pieces as it
   takes: the cellAudio feeder asks for one 256-frame block at a time and a short
   answer there would be padded with silence - a click every ring lap. The
   writer never overwrites unconsumed frames, so reading without a lock is
   safe. */
int ps3audio_dev_ring_read(short *dst, int frames)
{
    unsigned available, done = 0, i;

    if(frames <= 0) return 0;

    available = ringWrite - ringRead;
    if((unsigned)frames > available) frames = (int)available;
    if(frames <= 0) return 0;

    while(done < (unsigned)frames)
    {
        unsigned slot = (ringRead + done) & RING_MASK;
        unsigned contiguous = RING_FRAMES - slot;
        unsigned n = (unsigned)frames - done;

        if(n > contiguous) n = contiguous;

        for(i = 0; i < n * CHANNELS; i++) dst[done * CHANNELS + i] = ring[slot * CHANNELS + i];
        done += n;
    }

    __sync_synchronize();
    ringRead += done;
    return (int)done;
}

void ps3audio_dev_stats(unsigned *silent, unsigned *partial)
{
    if(silent) *silent = silentBlocks;
    if(partial) *partial = partialBlocks;
}

/* The feeder's read: a pure memcpy out of the float mirror written by
   ps3audio_dev_ring_end().  Same wrap rule as ps3audio_dev_ring_read() (which
   stays S16 because it is the host tests' capture tap), same free-running
   counters, no conversion, no logging -- this is the only code that runs on the
   cellAudio deadline. */
#ifndef PS3AUDIO_HOST_NULL
static int ring_read_float(float *dst, int frames)
{
    unsigned available, done = 0;

    if(frames <= 0) return 0;

    available = ringWrite - ringRead;
    if((unsigned)frames > available) frames = (int)available;
    if(frames <= 0) return 0;

    while(done < (unsigned)frames)
    {
        unsigned slot = (ringRead + done) & RING_MASK;
        unsigned contiguous = RING_FRAMES - slot;
        unsigned n = (unsigned)frames - done;

        if(n > contiguous) n = contiguous;

        memcpy(dst + (size_t)done * CHANNELS, ringF + (size_t)slot * CHANNELS,
               (size_t)n * CHANNELS * sizeof(float));
        done += n;
    }

    __sync_synchronize();
    ringRead += done;
    return (int)done;
}
#endif /* !PS3AUDIO_HOST_NULL: ring_read_float is the feeder's reader */
