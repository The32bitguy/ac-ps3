/* al.h - OpenAL 1.1 subset used by AssaultCube, for PS3 (PSL1GHT + cellAudio).

   AC includes "AL/al.h" + "AL/alc.h" from src/platform.h; there is no OpenAL in
   ps3libraries, so this header + src/ps3audio/ps3audio.c implement exactly the
   subset AC calls, over cellAudio with a PPU software mixer.

   Design notes and the full API mapping table: docs/audio-port.md.
   Enum values are the official OpenAL 1.1 ones, so this stays a drop-in.

   Nothing here is implemented beyond the audited subset: no capture, no EFX,
   no extension entry points, no buffer/source property array variants that AC
   does not call.
*/
#ifndef PS3AUDIO_AL_H
#define PS3AUDIO_AL_H

#if defined(__cplusplus)
extern "C" {
#endif

/* types (OpenAL 1.1) */

typedef char ALboolean;
typedef char ALchar;
typedef signed char ALbyte;
typedef unsigned char ALubyte;
typedef short ALshort;
typedef unsigned short ALushort;
typedef int ALint;
typedef unsigned int ALuint;
typedef int ALsizei;
typedef int ALenum;
typedef float ALfloat;
typedef double ALdouble;
typedef void ALvoid;

#define AL_API
#define AL_APIENTRY
#define AL_API_NOEXCEPT
#define AL_APIENTRY_NOEXCEPT

/* errors */

#define AL_NO_ERROR                              0
#define AL_INVALID_NAME                          0xA001
#define AL_INVALID_ENUM                          0xA002
#define AL_INVALID_VALUE                         0xA003
#define AL_INVALID_OPERATION                     0xA004
#define AL_OUT_OF_MEMORY                         0xA005

/* booleans / general */

#define AL_FALSE                                 0
#define AL_TRUE                                  1
#define AL_NONE                                  0

/* strings */

#define AL_VENDOR                                0xB001
#define AL_VERSION                               0xB002
#define AL_RENDERER                              0xB003
#define AL_EXTENSIONS                            0xB004

/* listener / source properties AC sets */

#define AL_DOPPLER_FACTOR                        0xC000
#define AL_DOPPLER_VELOCITY                      0xC001
#define AL_SPEED_OF_SOUND                        0xC003
#define AL_DISTANCE_MODEL                        0xD000

#define AL_PITCH                                 0x1003
#define AL_POSITION                              0x1004
#define AL_DIRECTION                             0x1005
#define AL_VELOCITY                              0x1006
#define AL_LOOPING                               0x1007
#define AL_BUFFER                                0x1009
#define AL_GAIN                                  0x100A
#define AL_ORIENTATION                           0x100F
#define AL_REFERENCE_DISTANCE                    0x1020
#define AL_ROLLOFF_FACTOR                        0x1021
#define AL_MAX_DISTANCE                          0x1023
#define AL_SEC_OFFSET                            0x1024
#define AL_SAMPLE_OFFSET                         0x1025
#define AL_BYTE_OFFSET                           0x1026
#define AL_SOURCE_RELATIVE                       0x202

/* source states */

#define AL_INITIAL                               0x1011
#define AL_PLAYING                               0x1012
#define AL_PAUSED                                0x1013
#define AL_STOPPED                               0x1014

/* source/buffer queries AC reads */

#define AL_SOURCE_STATE                          0x1010
#define AL_SOURCE_TYPE                           0x1027
#define AL_BUFFERS_QUEUED                        0x1015
#define AL_BUFFERS_PROCESSED                     0x1016
#define AL_STATIC                                0x1028
#define AL_STREAMING                             0x1029
#define AL_UNDETERMINED                          0x1030

/* buffer formats AC feeds (openal.cpp: ogg + SDL_LoadWAV paths) */

#define AL_FORMAT_MONO8                          0x1100
#define AL_FORMAT_MONO16                         0x1101
#define AL_FORMAT_STEREO8                        0x1102
#define AL_FORMAT_STEREO16                       0x1103

/* distance models (audiomanager.cpp: AL_INVERSE_DISTANCE_CLAMPED) */

#define AL_INVERSE_DISTANCE                      0xD001
#define AL_INVERSE_DISTANCE_CLAMPED              0xD002
#define AL_LINEAR_DISTANCE                       0xD003
#define AL_LINEAR_DISTANCE_CLAMPED               0xD004
#define AL_EXPONENT_DISTANCE                     0xD005
#define AL_EXPONENT_DISTANCE_CLAMPED             0xD006

/* the audited function subset: every al symbol src uses */

AL_API ALenum AL_APIENTRY alGetError(void);
AL_API const ALchar * AL_APIENTRY alGetString(ALenum param);
AL_API void AL_APIENTRY alDistanceModel(ALenum value);

AL_API void AL_APIENTRY alGenBuffers(ALsizei n, ALuint *buffers);
AL_API void AL_APIENTRY alDeleteBuffers(ALsizei n, const ALuint *buffers);
AL_API ALboolean AL_APIENTRY alIsBuffer(ALuint buffer);
AL_API void AL_APIENTRY alBufferData(ALuint buffer, ALenum format, const ALvoid *data, ALsizei size, ALsizei freq);

AL_API void AL_APIENTRY alGenSources(ALsizei n, ALuint *sources);
AL_API void AL_APIENTRY alDeleteSources(ALsizei n, const ALuint *sources);
AL_API ALboolean AL_APIENTRY alIsSource(ALuint source);

AL_API void AL_APIENTRY alSourcei(ALuint source, ALenum param, ALint value);
AL_API void AL_APIENTRY alSourcef(ALuint source, ALenum param, ALfloat value);
AL_API void AL_APIENTRY alSource3f(ALuint source, ALenum param, ALfloat v1, ALfloat v2, ALfloat v3);
AL_API void AL_APIENTRY alGetSourcei(ALuint source, ALenum param, ALint *value);
AL_API void AL_APIENTRY alGetSourcef(ALuint source, ALenum param, ALfloat *value);
AL_API void AL_APIENTRY alGetSourcefv(ALuint source, ALenum param, ALfloat *values);

AL_API void AL_APIENTRY alSourcePlay(ALuint source);
AL_API void AL_APIENTRY alSourceStop(ALuint source);
AL_API void AL_APIENTRY alSourceRewind(ALuint source);

AL_API void AL_APIENTRY alSourceQueueBuffers(ALuint source, ALsizei n, const ALuint *buffers);
AL_API void AL_APIENTRY alSourceUnqueueBuffers(ALuint source, ALsizei n, ALuint *buffers);

AL_API void AL_APIENTRY alListenerf(ALenum param, ALfloat value);
AL_API void AL_APIENTRY alListenerfv(ALenum param, const ALfloat *values);

#if defined(__cplusplus)
}
#endif

#endif /* PS3AUDIO_AL_H */
