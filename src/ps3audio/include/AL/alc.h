/* alc.h - ALC 1.1 subset used by AssaultCube, for PS3 (PSL1GHT + cellAudio).

   AC (src/audiomanager.cpp) opens one device, creates one context, brackets each
   frame's source updates with alcSuspendContext/alcProcessContext, and logs the
   device/renderer strings. That is the whole ALC surface it uses.

   alcProcessContext() is load-bearing in this port: it is where the PPU mixer
   renders ahead into the cellAudio ring (see docs/audio-port.md).
*/
#ifndef PS3AUDIO_ALC_H
#define PS3AUDIO_ALC_H

#if defined(__cplusplus)
extern "C" {
#endif

/* types (OpenAL 1.1) */

typedef char ALCboolean;
typedef char ALCchar;
typedef signed char ALCbyte;
typedef unsigned char ALCubyte;
typedef int ALCint;
typedef unsigned int ALCuint;
typedef int ALCsizei;
typedef int ALCenum;
typedef float ALCfloat;
typedef void ALCvoid;

typedef struct ALCdevice_struct ALCdevice;
typedef struct ALCcontext_struct ALCcontext;

#define ALC_API
#define ALC_APIENTRY

/* errors / booleans */

#define ALC_NO_ERROR                             0
#define ALC_INVALID_DEVICE                       0xA001
#define ALC_INVALID_CONTEXT                      0xA002
#define ALC_INVALID_ENUM                         0xA003
#define ALC_INVALID_VALUE                        0xA004
#define ALC_OUT_OF_MEMORY                        0xA005

#define ALC_FALSE                                0
#define ALC_TRUE                                 1

/* version / attributes */

#define ALC_MAJOR_VERSION                        0x1000
#define ALC_MINOR_VERSION                        0x1001
#define ALC_ATTRIBUTES_SIZE                      0x1002
#define ALC_ALL_ATTRIBUTES                       0x1003
#define ALC_FREQUENCY                            0x1007
#define ALC_REFRESH                              0x1008
#define ALC_SYNC                                 0x1009
#define ALC_MONO_SOURCES                         0x1010
#define ALC_STEREO_SOURCES                       0x1011

/* strings */

#define ALC_DEFAULT_DEVICE_SPECIFIER             0x1004
#define ALC_DEVICE_SPECIFIER                     0x1005
#define ALC_EXTENSIONS                           0x1006

/* the audited function subset: every alc symbol src uses */

ALC_API ALCdevice * ALC_APIENTRY alcOpenDevice(const ALCchar *devicename);
ALC_API ALCboolean ALC_APIENTRY alcCloseDevice(ALCdevice *device);

ALC_API ALCcontext * ALC_APIENTRY alcCreateContext(ALCdevice *device, const ALCint *attrlist);
ALC_API ALCboolean ALC_APIENTRY alcMakeContextCurrent(ALCcontext *context);
ALC_API void ALC_APIENTRY alcDestroyContext(ALCcontext *context);

ALC_API void ALC_APIENTRY alcSuspendContext(ALCcontext *context);
ALC_API void ALC_APIENTRY alcProcessContext(ALCcontext *context);

ALC_API ALCboolean ALC_APIENTRY alcIsExtensionPresent(ALCdevice *device, const ALCchar *extname);
ALC_API const ALCchar * ALC_APIENTRY alcGetString(ALCdevice *device, ALCenum param);

#if defined(__cplusplus)
}
#endif

#endif /* PS3AUDIO_ALC_H */
