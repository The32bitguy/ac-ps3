/* tools/tests/ps3stub-audio/sys/event_queue.h - FAKE PSL1GHT header, syntax-check only.

   Minimal subset of <sys/event_queue.h> for the host syntax check of
   src/ps3audio/ps3audio_device.c (the cellAudio notify queue the feeder waits
   on). See tools/tests/ps3stub-audio/audio/audio.h for the ground rules. */

#ifndef ACPS3_STUB_SYS_EVENT_QUEUE_H
#define ACPS3_STUB_SYS_EVENT_QUEUE_H

#include <ppu-types.h>

typedef u64 sys_event_queue_t;
typedef u64 sys_ipc_key_t;
typedef u64 sys_event_port_t;

typedef struct
{
    sys_event_queue_t source;
    u64 data1;
    u64 data2;
    u64 data3;
} sys_event_t;

s32 sysEventQueueCreate(sys_event_queue_t *queueId, sys_ipc_key_t *key,
                        int protocol, u64 size, u64 flags, const char *name);
s32 sysEventQueueDestroy(sys_event_queue_t queueId, u64 flags);
s32 sysEventQueueReceive(sys_event_queue_t queueId, sys_event_t *event, u64 timeout);
s32 sysEventQueueSend(sys_event_queue_t queueId, sys_event_t event, u64 timeout);
s32 sysEventQueueDrain(sys_event_queue_t queueId);

#endif /* ACPS3_STUB_SYS_EVENT_QUEUE_H */
