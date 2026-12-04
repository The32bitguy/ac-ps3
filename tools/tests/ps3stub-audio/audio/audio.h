/* tools/tests/ps3stub-audio/audio/audio.h - FAKE PSL1GHT header, syntax-check only.

   Minimal subset of <audio/audio.h> (lv2 cellAudio) so that
   src/ps3audio/ps3audio_device.c can be compiled on the host with
   -fsyntax-only to catch typos in its PS3-only branch. NOT a substitute for the
   real SDK header: it proves the local code shape, not the ABI.

   Field and macro names are the ones the two working PS3 audio references in
   vendor/samples use (halo-ps3-port/src/ps3_audio.c,
   xash3d-platform-ps3/s_ps3.c), which is also what ps3audio_device.c was
   written against. */

#ifndef ACPS3_STUB_AUDIO_AUDIO_H
#define ACPS3_STUB_AUDIO_AUDIO_H

#include <ppu-types.h>

/* channel layouts */
#define AUDIO_PORT_TYPE_AUDIO      0x00000000
#define AUDIO_PORT_TYPE_VIDEO      0x00000001
#define AUDIO_PORT_2CH             2
#define AUDIO_PORT_6CH             6
#define AUDIO_PORT_8CH             8

/* block granularity handed to audioPortOpen() */
#define AUDIO_BLOCK_2              2
#define AUDIO_BLOCK_8              8
#define AUDIO_BLOCK_16             16
#define AUDIO_BLOCK_32             32

/* port attributes; AUDIO_PORT_INITLEVEL means "level is meaningful" */
#define AUDIO_PORT_ATTRIB_NONE     0x00
#define AUDIO_PORT_INITLEVEL       0x40
#define AUDIO_PORT_ATTRIB_INITLEVEL AUDIO_PORT_INITLEVEL

typedef struct
{
    u32 portType;
    u32 numChannels;
    u32 numBlocks;
    u32 attrib;
    f32 level;
} audioPortParam;

typedef struct
{
    u32 readIndex;
    u32 status;
    u64 audioDataStart;
    u64 audioDataSize;
    u32 numBlocks;
    u32 numChannels;
    u32 portNumber;
} audioPortConfig;

s32 audioInit(void);
s32 audioQuit(void);
s32 audioPortOpen(const audioPortParam *param, u32 *portNum);
s32 audioPortClose(u32 portNum);
s32 audioPortStart(u32 portNum);
s32 audioPortStop(u32 portNum);
s32 audioGetPortConfig(u32 portNum, audioPortConfig *config);
s32 audioCreateNotifyEventQueue(u64 *queue, u64 *key);
s32 audioSetNotifyEventQueue(u64 key);
s32 audioRemoveNotifyEventQueue(u64 key);

#endif /* ACPS3_STUB_AUDIO_AUDIO_H */
