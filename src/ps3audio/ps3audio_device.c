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

/* Every Nth cellAudio block the feeder prints one counter line (512 blocks =
   2.73 s of playback at 5.33 ms per block): the TTY.log proof that the port is
   really being clocked and that the mixer keeps it fed.  The feeder is the only
   thread that can see both sides (blocks consumed, ring ahead), so the counter
   lives here; the mixer side prints its own line from ps3audio.c. */
#define FEEDER_LOG_BLOCKS 512

/* one writer (ps3audio_render on the main thread) and one reader (the feeder,
   or the host test): free-running frame counters, wrap-safe by unsigned
   arithmetic. Halo's ps3_audio.c does the same. */
static short ring[RING_FRAMES * CHANNELS];
static volatile unsigned ringWrite;
static volatile unsigned ringRead;

static int ringInitialised;

static volatile unsigned silentBlocks;
static volatile unsigned partialBlocks;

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

static void feederMain(void *arg)
{
    /* audioDataStart is not always 16-byte aligned, and a misaligned float
       store faults on this ABI: fill an aligned block, then copy it whole. */
    static float staging[PS3AUDIO_BLOCK_FRAMES * CHANNELS] __attribute__((aligned(16)));
    static short pcm[PS3AUDIO_BLOCK_FRAMES * CHANNELS] __attribute__((aligned(16)));
    volatile u64 *readIndex = (volatile u64 *)(uintptr_t)portConfig.readIndex;
    float *portData = (float *)(uintptr_t)portConfig.audioDataStart;
    u64 blockCount = portConfig.numBlocks;
    sys_event_t event;
    int frame, ch;

    (void)arg;

    if(!readIndex || !portData || !blockCount)
    {
        printf("audio: feeder: unusable port config (readIndex=%p dataStart=%p blocks=%u)\n",
               (void *)readIndex, (void *)portData, (unsigned int)blockCount);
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
        frames = ps3audio_dev_ring_read(pcm, PS3AUDIO_BLOCK_FRAMES);

        if(frames < PS3AUDIO_BLOCK_FRAMES)
        {
            /* Starvation: emit silence, never stale ring content. The mixer
               parks nothing, so the next block resumes exactly where the
               rendered audio ended. */
            memset(pcm + frames * CHANNELS, 0,
                   (size_t)(PS3AUDIO_BLOCK_FRAMES - frames) * CHANNELS * sizeof(short));
            if(frames) partialBlocks++;
            else silentBlocks++;
        }

        for(frame = 0; frame < PS3AUDIO_BLOCK_FRAMES; frame++)
        {
            for(ch = 0; ch < CHANNELS; ch++)
                staging[frame * CHANNELS + ch] = pcm[frame * CHANNELS + ch] * (1.0f / 32768.0f);
        }

        memcpy(portData + block * PS3AUDIO_BLOCK_FRAMES * CHANNELS, staging, sizeof(staging));

        /* Proof the port is being clocked: the first block and then one line
           every FEEDER_LOG_BLOCKS (2.73 s) with both starvation counters and how
           far ahead of the feeder the mixer is running. */
        feederBlocks++;
        if(feederBlocks == 1)
            printf("audio: feeder: first block written (block %u of %u, %d/%d frames from ring)\n",
                   (unsigned int)block, (unsigned int)blockCount, frames, PS3AUDIO_BLOCK_FRAMES);
        else if((feederBlocks % FEEDER_LOG_BLOCKS) == 0)
        {
            /* A ring that is always empty while every block is silent means the
               mixer is not being pumped - the engine calls alcProcessContext()
               once per frame, so this is the signature of a client that has not
               reached its frame loop yet (or of a dead main thread).  Say it
               once instead of leaving it to be inferred from the counters. */
            static int idleWarned;

            printf("audio: feeder: %u blocks consumed (%.1f s of audio), ring %d frames ahead, silent %u, short %u\n",
                   (unsigned int)feederBlocks, feederBlocks * 0.005333f,
                   ps3audio_dev_ring_available(), (unsigned int)silentBlocks, (unsigned int)partialBlocks);

            if(!idleWarned && ps3audio_dev_ring_available() == 0 && silentBlocks == feederBlocks)
            {
                idleWarned = 1;
                printf("audio: feeder: mixer idle - the ring has been empty for every block; the engine is not calling alcProcessContext() yet\n");
            }
        }
    }

    printf("audio: feeder: stopped after %u blocks, silent %u, short %u\n",
           (unsigned int)feederBlocks, (unsigned int)silentBlocks, (unsigned int)partialBlocks);
    sysThreadExit(0);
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
