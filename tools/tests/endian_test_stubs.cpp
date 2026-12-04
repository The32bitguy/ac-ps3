// Minimal stand-ins for the engine/platform symbols that src/protocol.cpp references but that the
// endian test never calls. ENet get a functional (malloc based) implementation because the test does
// use packetbuf, i.e. the real network packet path.
//
// Part of tools/tests/run_endian_test.sh - host-only, never linked into the game.

#include "cube.h"

////////////////////////////////////////////////  ENet packets (functional)  ////////////////////////////////////////////////

ENetPacket *enet_packet_create(const void *data, size_t dataLength, enet_uint32 flags)
{
    ENetPacket *packet = (ENetPacket *)malloc(sizeof(ENetPacket));
    if(!packet) return NULL;
    packet->referenceCount = 0;
    packet->flags = flags;
    packet->dataLength = dataLength;
    packet->data = (enet_uint8 *)malloc(dataLength ? dataLength : 1);
    if(!packet->data) { free(packet); return NULL; }
    if(data) memcpy(packet->data, data, dataLength);
    else memset(packet->data, 0, dataLength);
    packet->freeCallback = NULL;
    return packet;
}

int enet_packet_resize(ENetPacket *packet, size_t dataLength)
{
    if(!packet) return -1;
    enet_uint8 *data = (enet_uint8 *)realloc(packet->data, dataLength ? dataLength : 1);
    if(!data) return -1;
    if(dataLength > packet->dataLength) memset(data + packet->dataLength, 0, dataLength - packet->dataLength);
    packet->data = data;
    packet->dataLength = dataLength;
    return 0;
}

void enet_packet_destroy(ENetPacket *packet)
{
    if(!packet) return;
    free(packet->data);
    free(packet);
}

////////////////////////////////////////////////  engine symbols (never called)  ////////////////////////////////////////////////

// zlib: only used by putgzbuf()/getgzbuf(), which this test does not exercise
int compress2(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen, int level)
{
    (void)dest; (void)destLen; (void)source; (void)sourceLen; (void)level;
    return Z_STREAM_ERROR;
}

int uncompress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen)
{
    (void)dest; (void)destLen; (void)source; (void)sourceLen;
    return Z_STREAM_ERROR;
}

char *concatformatstring(char *d, const char *s, ...)
{
    (void)s;
    return d;
}

int stringsortignorecase(const char **a, const char **b)
{
    (void)a; (void)b;
    return 0;
}

bool isdedicated = false;
