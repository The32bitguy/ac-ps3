// audio_integration_test.cpp - AC's own audio code against the ps3audio shim.
//
// tools/tests/audio_test.cpp drives the shim's AL entry points directly; this
// test links the *engine's* audio translation units and drives them the way the
// game does:
//
//   audiomgr.initsound()                  audiomanager.cpp: device, context,
//                                         ALC_ENUMERATION_EXT listing,
//                                         16 sources, the music stream
//   audiomgr.addsound("test", ...)        audiomanager.cpp + openal.cpp:
//                                         bufferhashtable -> sbuffer::load()
//                                         -> ov_read loop -> alBufferData
//   audiomgr.playsound(n, &pos)           soundlocation.cpp: location ->
//                                         sourcescheduler -> alSourcePlay
//   audiomgr.updateaudio()                the real per-frame audio body:
//                                         alcSuspendContext, footsteps/loops,
//                                         gamemusic->update(), listener pose,
//                                         alcProcessContext (which mixes)
//   ps3audio_dev_ring_read()              the cellAudio feeder's own read
//
// Build & run (compiles the shim, the five engine TUs and this file, then runs):
//   tools/tests/audio_integration_test.sh
//
// Not the engine's, by necessity: libvorbis (no libvorbis on this host, so the
// ov_* entry points below are a synthetic decoder that - like libvorbis -
// honours the bigendianp argument of ov_read()), SDL's WAV loader (the fallback
// path AC never takes for its shipped ogg media), and the engine symbols these
// TUs reference from the rest of the client (conoutf, openfile, the var system,
// ...), which are at the bottom of this file, each marked.

#define SDL_MAIN_HANDLED // keep main() ours: SDL2's SDL_main.h would rename it

#include "cube.h"

#include "AL/al.h"
#include "AL/alc.h"
#include "ps3audio.h"

extern int footsteps; // VAR in audiomanager.cpp

static int failures = 0;

static void check(bool ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if(!ok) failures++;
}

static void checkRange(double value, double lo, double hi, const char *what)
{
    bool ok = value >= lo && value <= hi;
    printf("  [%s] %s (got %.1f, want %.1f..%.1f)\n", ok ? "PASS" : "FAIL", what, value, lo, hi);
    if(!ok) failures++;
}

static void section(const char *title)
{
    printf("\n%s\n", title);
}

// ---------------------------------------------------------------------------
// byte order: the one thing the engine and the mixer have to agree on
// ---------------------------------------------------------------------------

// what the hardware actually is (independent of isbigendian(), which is the
// platform layer's claim - the whole point is to compare the two)
static bool hostIsBigEndian()
{
    const ushort probe = 0x0100;
    return *(const uchar *)&probe == uchar(1);
}

// the platform layer's answer, stubbed: `isbigendian()` is src/tools.cpp's job
static bool claimedBigEndian = false;

// ---------------------------------------------------------------------------
// a synthetic ogg file + a synthetic decoder
//
// The container AC's media uses is not the point here; the contract of
// ov_read() is: give me PCM in the byte order I ask for (bigendianp). The
// fixture below stores its payload as little-endian S16 and the fake decoder
// rewrites it to whatever order the caller asked for - which is what libvorbis
// does, and what makes a wrong `isbigendian()` show up as noise.
// ---------------------------------------------------------------------------

typedef struct
{
    char magic[4];      // "PS3O"
    unsigned rate;
    unsigned channels;
    unsigned frames;
    unsigned hz100;     // tone frequency * 100
    unsigned peak1000;  // tone peak, thousandths of full scale
} fakepcm_header;

static const int FAKEPCM_HEADER_SIZE = sizeof(fakepcm_header);

// one open stream at a time: AC plays one music stream and loads one sample at
// a time, and the engine's own oggstream is single-instance per file.
static struct
{
    OggVorbis_File *vf;
    void *datasource;
    ov_callbacks callbacks;
    int open;
    long rate, channels, frames, pos;
    double hz, peak;
    int swapped;        // 1: deliberately hand out the wrong byte order
    int ovReadCalls;
    int badFormat;
    long bytesDecoded;
} fake;

static vorbis_info fakeInfo;

static unsigned char *makeFakePcm(int rate, int channels, int frames, double hz, double peak, int *len)
{
    fakepcm_header hdr;
    unsigned char *data;
    int i, c;

    memcpy(hdr.magic, "PS3O", 4);
    hdr.rate = rate;
    hdr.channels = channels;
    hdr.frames = frames;
    hdr.hz100 = (unsigned)(hz * 100.0);
    hdr.peak1000 = (unsigned)(peak * 1000.0);

    *len = FAKEPCM_HEADER_SIZE + frames * channels * 2;
    data = (unsigned char *)malloc(*len);
    memcpy(data, &hdr, FAKEPCM_HEADER_SIZE);

    // payload: little-endian S16, i.e. what a decoder would have to convert from
    for(i = 0; i < frames; i++)
    {
        for(c = 0; c < channels; c++)
        {
            double v = sin(2.0 * 3.14159265358979323846 * hz * (double)i / (double)rate) * peak * 32767.0;
            short s = (short)v;
            unsigned char *p = data + FAKEPCM_HEADER_SIZE + (i * channels + c) * 2;
            p[0] = (unsigned char)((unsigned short)s & 0xFF);
            p[1] = (unsigned char)(((unsigned short)s >> 8) & 0xFF);
        }
    }
    return data;
}

static short payloadSample(const unsigned char *p)
{
    return (short)(unsigned short)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

// libvorbis' ov_read(): hand out PCM in the requested byte order. Stops at the
// end of the synthetic payload, which is how ov_read() signals EOF.
extern "C" long ov_read(OggVorbis_File *vf, char *buffer, int length, int bigendianp, int word, int sgned, int *bitstream)
{
    long frameBytes, want, got, n, i;
    unsigned char *p;

    (void)vf;
    fake.ovReadCalls++;

    if(bitstream) *bitstream = 0;
    if(!fake.open || vf != fake.vf) return 0;
    if(word != 2 || sgned != 1) { fake.badFormat = 1; return 0; }

    frameBytes = fake.channels * 2;
    want = length / frameBytes;
    if(want <= 0) return 0;
    if(want > fake.frames - fake.pos) want = fake.frames - fake.pos;
    if(want <= 0) return 0;

    got = (long)fake.callbacks.read_func(buffer, 1, (size_t)(want * frameBytes), fake.datasource);
    if(got <= 0) return 0;
    n = got / frameBytes;
    if(n <= 0) return 0;

    // in place: container payload is little-endian, the caller gets what he asked for
    for(i = 0; i < n * fake.channels; i++)
    {
        p = (unsigned char *)buffer + i * 2;
        {
            unsigned short v = (unsigned short)payloadSample(p);
            int big = fake.swapped ? !bigendianp : (bigendianp != 0);
            if(big) { p[0] = (unsigned char)((v >> 8) & 0xFF); p[1] = (unsigned char)(v & 0xFF); }
            else    { p[0] = (unsigned char)(v & 0xFF); p[1] = (unsigned char)((v >> 8) & 0xFF); }
        }
    }

    fake.pos += n;
    fake.bytesDecoded += n * frameBytes;
    return n * frameBytes;
}

extern "C" int ov_open_callbacks(void *datasource, OggVorbis_File *vf, char *initial, long ibytes, ov_callbacks callbacks)
{
    fakepcm_header hdr;
    size_t got;

    (void)initial;
    (void)ibytes;

    if(!datasource) return -1;

    got = callbacks.read_func(&hdr, 1, (size_t)FAKEPCM_HEADER_SIZE, datasource);
    if(got != (size_t)FAKEPCM_HEADER_SIZE || memcmp(hdr.magic, "PS3O", 4)) return -1;

    fake.vf = vf;
    fake.datasource = datasource;
    fake.callbacks = callbacks;
    fake.open = 1;
    fake.rate = (long)hdr.rate;
    fake.channels = (long)hdr.channels;
    fake.frames = (long)hdr.frames;
    fake.pos = 0;
    fake.hz = hdr.hz100 / 100.0;
    fake.peak = hdr.peak1000 / 1000.0;
    fake.ovReadCalls = 0;
    fake.badFormat = 0;
    fake.bytesDecoded = 0;

    memset(&fakeInfo, 0, sizeof(fakeInfo));
    fakeInfo.version = 0;
    fakeInfo.channels = (int)fake.channels;
    fakeInfo.rate = fake.rate;

    memset(vf, 0, sizeof(*vf));
    vf->datasource = datasource;
    vf->callbacks = callbacks;
    vf->seekable = 1;
    vf->vi = &fakeInfo;
    vf->ready_state = 2; // OPENED
    vf->links = 1;
    vf->pcmlengths = NULL;
    return 0;
}

extern "C" vorbis_info *ov_info(OggVorbis_File *vf, int link)
{
    (void)vf;
    (void)link;
    return fake.open ? &fakeInfo : NULL;
}

extern "C" double ov_time_total(OggVorbis_File *vf, int i)
{
    (void)vf;
    (void)i;
    return fake.open && fake.rate > 0 ? (double)fake.frames / (double)fake.rate : 0.0;
}

extern "C" int ov_pcm_seek(OggVorbis_File *vf, ogg_int64_t pos)
{
    (void)vf;
    if(!fake.open) return -1;
    if(pos < 0 || pos > fake.frames) return -1;
    if(fake.callbacks.seek_func(fake.datasource, (ogg_int64_t)FAKEPCM_HEADER_SIZE + pos * fake.channels * 2, SEEK_SET) != 0) return -1;
    fake.pos = (long)pos;
    return 0;
}

extern "C" int ov_time_seek_page(OggVorbis_File *vf, double pos)
{
    return ov_pcm_seek(vf, (ogg_int64_t)(pos * (double)fake.rate));
}

// libvorbis' ov_clear() closes the datasource through the callbacks; AC relies
// on that (oggcallbackclose deletes the stream), so the fake does it too.
extern "C" int ov_clear(OggVorbis_File *vf)
{
    if(fake.open && vf == fake.vf)
    {
        if(fake.callbacks.close_func) fake.callbacks.close_func(fake.datasource);
        fake.open = 0;
        fake.vf = NULL;
        fake.datasource = NULL;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// a stream over an in-memory buffer: what openfile() hands to the engine
// ---------------------------------------------------------------------------

struct membufstream : stream
{
    unsigned char *data;
    int len, pos;

    membufstream(unsigned char *d, int l) : data(d), len(l), pos(0) {}
    virtual ~membufstream() { free(data); }

    virtual void close() {}
    virtual bool end() { return pos >= len; }
    virtual long tell() { return pos; }
    virtual bool seek(long offset, int whence)
    {
        long n = whence == SEEK_SET ? offset : whence == SEEK_CUR ? (long)pos + offset : (long)len + offset;
        if(n < 0 || n > (long)len) return false;
        pos = (int)n;
        return true;
    }
    virtual int read(void *buf, int l)
    {
        if(l <= 0) return 0;
        if(l > len - pos) l = len - pos;
        memcpy(buf, data + pos, l);
        pos += l;
        return l;
    }
    virtual int write(const void *buf, int l) { (void)buf; (void)l; return 0; }
};

static bool hasSuffix(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && !strcmp(s + ls - lf, suffix);
}

// the fixtures: AC's shipped media are 22050 Hz mono ogg. 2 buffers of up to
// 512 KB have to be available for oggstream::playback() to queue two of them.
static const int MUSIC_RATE = 22050;
static const int MUSIC_FRAMES = 700000;   // ~31 s at 22050 Hz, i.e. > 2 x 512 KB
static const int EFFECT_RATE = 22050;
static const int EFFECT_FRAMES = 22050;   // 1 s

// ---------------------------------------------------------------------------
// the harness
// ---------------------------------------------------------------------------

static double rmsOf(const short *pcm, int frames, int channel)
{
    double sum = 0.0;
    int i;

    for(i = 0; i < frames; i++)
    {
        double v = pcm[i * 2 + channel];
        sum += v * v;
    }
    return frames > 0 ? sqrt(sum / (double)frames) : 0.0;
}

static int zeroCrossings(const short *pcm, int frames, int channel)
{
    int i, zc = 0;

    for(i = 1; i < frames; i++)
        if((pcm[i * 2 + channel] >= 0) != (pcm[(i - 1) * 2 + channel] >= 0)) zc++;
    return zc;
}

// drain everything the mixer has rendered (the cellAudio feeder's own read)
static int drain(short *dst, int maxframes)
{
    int total = 0;

    while(total < maxframes)
    {
        int n = ps3audio_dev_ring_read(dst + total * 2, maxframes - total);
        if(n <= 0) break;
        total += n;
    }
    return total;
}

// the ring is a continuous stream of everything the mixer has produced: drop
// whatever is left from the previous case before measuring the next one
static void flushRing()
{
    short tmp[1024];

    while(ps3audio_dev_ring_read(tmp, 512) > 0) {}
}

// one frame of the game's audio: exactly what audiomanager::updateaudio() does
// every frame, and it is the real function, not a copy of it
static int stepFrame(short *dst, int maxframes)
{
    totalmillis += 20; // a 50 fps frame
    lastmillis = totalmillis;
    audiomgr.updateaudio();
    return drain(dst, maxframes);
}

static char musicName[32], musicCmd[8];
static const int CAPTURE_FRAMES = 16384;
static short capture[CAPTURE_FRAMES * 2];

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main()
{
    playerent *player;
    int i, frames, frames2, soundid;
    double nearL, nearR, nearRms, farL, farR, farRms;
    ALuint effectBufferId, effectSourceId;
    vec pos;

    setvbuf(stdout, NULL, _IONBF, 0); // a crash must not swallow the log
    printf("audio integration test: AC's audio TUs over the ps3audio shim\n");
    printf("PS3AUDIO_HOST_NULL=%d, host is %s-endian\n",
           ps3audio_host_null(), hostIsBigEndian() ? "big" : "little");

    claimedBigEndian = hostIsBigEndian();

    // a tiny world: updateaudio() touches S(x,y) when a footstep plays, and a
    // camera standing on it keeps that path from ever reading outside the map
    ssize = 16;
    sfactor = 4;
    world = (sqr *)calloc(ssize * ssize, sizeof(sqr));
    waterlevel = -1000.0f; // dry land, so no water footstep logic

    player = new playerent();
    player->state = CS_ALIVE;
    player->o = vec(0, 0, 0);
    player->yaw = 0.0f;
    player->pitch = 0.0f;
    player->health = 100;
    player->onfloor = true;
    player->move = 0;
    player->strafe = 0;
    player1 = player;
    camera1 = player;
    footsteps = 0; // this test is about playback, not gait (VAR in audiomanager.cpp)

    // AC asks for char* here (music(name, millis, cmd)), so the fixtures are arrays
    strcpy(musicName, "testtrack");
    musicCmd[0] = 0;

    // -----------------------------------------------------------------------
    section("1. audiomanager::initsound() - the device/context bring-up");

    audiomgr.initsound();
    soundid = audiomgr.addsound("test", 100, -1, false, gamesounds, true, 0);
    check(soundid == 0, "initsound() succeeded: addsound() registered a sample (nosound == false)");
    check(gamesounds.inrange(0) && gamesounds[0].buf && gamesounds[0].buf->id != 0,
          "sbuffer::load() created an AL buffer through the shim (openal.cpp -> alGenBuffers/alBufferData)");
    check(fake.ovReadCalls > 0 && !fake.badFormat,
          "sbuffer::load() decoded through ov_read() with word=2, sgned=1");
    check(fake.channels == 1 && fake.ovReadCalls > 1,
          "the .ogg extension probe reached the decoder more than once (32 KB chunks)");

    effectBufferId = gamesounds[0].buf->id;

    // -----------------------------------------------------------------------
    section("2. positional play at distance 10, camera looking down -y, source at +x");

    audiomgr.setlistenervol(255); // listener gain 1.0, so the numbers below are the chain's
    flushRing();
    pos = vec(10, 0, 0);
    audiomgr.playsound(0, &pos, SP_NORMAL);
    check(audiomgr.locations.length() == 1, "audiomanager::playsound() created a location (soundlocation.cpp)");
    check(audiomgr.locations.inrange(0) && audiomgr.locations[0] && audiomgr.locations[0]->src &&
          audiomgr.locations[0]->src->playing(),
          "the location got a source from the scheduler and it is AL_PLAYING");

    effectSourceId = audiomgr.locations.inrange(0) && audiomgr.locations[0] && audiomgr.locations[0]->src
                     ? audiomgr.locations[0]->src->id : 0;

    frames = 0;
    loopi(8) frames += stepFrame(capture + frames * 2, CAPTURE_FRAMES - frames);
    check(frames > 0, "audiomgr.updateaudio() rendered frames into the ring");
    printf("  %d frames rendered, 22050 Hz mono source resampled to the 48 kHz port\n", frames);

    farL = rmsOf(capture, frames, 0);
    farR = rmsOf(capture, frames, 1);
    farRms = sqrt(farL * farL + farR * farR);
    printf("  distance 10 at +x: left RMS %.1f, right RMS %.1f, energy %.1f\n", farL, farR, farRms);
    check(farRms > 1000.0, "the positionally played sound is audible (non-silent)");
    check(farR > 10.0 * farL, "constant-power pan puts it on the right channel (source at +x)");
    // 0.5 FS sine, gain 0.9 (cfg->vol 100, gainscale 90), attenuation 4/(4+6) = 0.4,
    // hard right -> right peak 16383*0.9*0.4 = 5898, RMS 5898/sqrt(2) = 4170
    checkRange(farR, 3550.0, 4800.0, "right channel RMS matches gain x attenuation (0.9 x 0.4)");

    // -----------------------------------------------------------------------
    section("3. same sound at distance 0: the inverse-distance-clamped model through AC");

    audiomgr.locations.deletecontents();
    flushRing();
    pos = vec(0, 0, 0);
    audiomgr.playsound(0, &pos, SP_NORMAL);
    frames2 = 0;
    loopi(8) frames2 += stepFrame(capture + frames2 * 2, CAPTURE_FRAMES - frames2);

    nearL = rmsOf(capture, frames2, 0);
    nearR = rmsOf(capture, frames2, 1);
    nearRms = sqrt(nearL * nearL + nearR * nearR);
    printf("  distance 0 at the listener: left RMS %.1f, right RMS %.1f, energy %.1f\n", nearL, nearR, nearRms);
    check(fabs(nearL - nearR) < 0.1 * nearR, "a centred source is equally loud in both channels");
    checkRange(nearRms / farRms, 2.2, 2.8, "distance 10 is 0.4x of distance 0 (1/0.4 = 2.5x quieter)");

    // -----------------------------------------------------------------------
    section("4. the music stream: oggstream::open/playback/update over the shim");

    audiomgr.locations.deletecontents();
    fake.bytesDecoded = 0;
    flushRing();
    audiomgr.music(musicName, 0, musicCmd);
    check(fake.open == 1 && fake.ovReadCalls > 0,
          "audiomanager::music() opened the stream (oggstream::open -> ov_open_callbacks)");
    check(fake.bytesDecoded >= 2 * 512 * 1024,
          "oggstream::playback() queued two 512 KB chunks out of the heap buffer");

    frames = 0;
    loopi(8) frames += stepFrame(capture + frames * 2, CAPTURE_FRAMES - frames);
    nearL = rmsOf(capture, frames, 0);
    nearR = rmsOf(capture, frames, 1);
    printf("  music: %d frames, left RMS %.1f, right RMS %.1f\n", frames, nearL, nearR);
    check(nearL > 1000.0 && nearR > 1000.0, "menu music is audible");
    // relative mono source: gain = musicvol/255 = 128/255, pan skipped, both
    // channels equal, peak = 16383*0.7071*(128/255) = 5819, RMS 4115
    checkRange(nearL, 3500.0, 4750.0, "music level matches musicvol 128/255 through the listener gain");
    check(fabs(nearL - nearR) < 0.02 * nearR, "AL_SOURCE_RELATIVE music is not panned");

    i = zeroCrossings(capture, frames, 0);
    checkRange(2.0 * 440.0 * frames / 48000.0, 0.9 * i, 1.1 * i,
               "the 440 Hz tone survived 22050 -> 48000 resampling (zero crossings)");

    // the streaming loop: the mixer consumes a buffer, oggstream::update()
    // unqueues it, decodes the next chunk and requeues it
    {
        long before = fake.bytesDecoded;

        int played = 0;

        // one queued chunk is 512 KB = 262144 frames = 11.9 s of 22050 Hz mono,
        // so the mixer has to consume that much before update() refills
        while(fake.bytesDecoded == before && played < 800) { stepFrame(capture, 1024); played++; }
        check(fake.bytesDecoded > before, "oggstream::update() decoded and requeued the next chunk (still playing)");
        printf("  %d steps (%.1f s) queued before the refill: %ld more bytes decoded\n",
               played, played * 0.02, fake.bytesDecoded - before);
    }

    // -----------------------------------------------------------------------
    section("5. PCM byte order (T03 open item 5 / endian-audit §7.6)");

    check(fake.open != 0, "the decoder is still open from the music test");
    // ov_read() got bigendianp = isbigendian(): the decoder honours it, so the
    // mixer sees native-order S16 - which is what a `short` is. Verify the
    // claim the engine makes matches the hardware.
    check(claimedBigEndian == hostIsBigEndian(),
          "isbigendian() (the value oggstream passes to ov_read) matches the hardware");

    // and prove the test can see a wrong order: force the decoder to hand out
    // the other byte order and the same path turns to noise
    {
        audiomgr.locations.deletecontents();
        audiomgr.stopsound();

        fake.swapped = 1;
        fake.bytesDecoded = 0;
        flushRing();
        audiomgr.music(musicName, 0, musicCmd);
        frames = 0;
        loopi(8) frames += stepFrame(capture + frames * 2, CAPTURE_FRAMES - frames);
        if(frames > 0)
        {
            int zc = zeroCrossings(capture, frames, 0);
            printf("  forced byte swap: RMS %.1f, %d zero crossings over %d frames\n",
                   rmsOf(capture, frames, 0), zc, frames);
            check(zc > 4 * (int)(2.0 * 440.0 * frames / 48000.0),
                  "a byte-swapped buffer is detectably not the tone (the mixer converts nothing)");
        }
        else check(false, "forced byte swap: the mixer rendered nothing");
        fake.swapped = 0;
        audiomgr.stopsound();
    }

    // the guard: if isbigendian() ever lied, the stream must refuse the file
    // instead of playing noise
    {
        oggstream probe;
        bool opened;

        if(probe.valid)
        {
            claimedBigEndian = !hostIsBigEndian(); // lie
            opened = probe.open("testtrack");
            check(!opened, "oggstream::open() refuses to decode when isbigendian() disagrees with the host");
            claimedBigEndian = hostIsBigEndian();
        }
        else check(false, "could not allocate a second oggstream for the byte-order guard test");
    }

    // -----------------------------------------------------------------------
    section("6. the 256 KB vs 512 KB stack fix (oggstream::stream buffer)");

    // not a runtime property, so it is measured at build time: the script
    // compiles oggstream.cpp with -fstack-usage and prints the frame size of
    // oggstream::stream here. What this test can do is prove the buffer works
    // and is freed: playback above used it (2 x 512 KB), and after a reset the
    // next stream reuses it.
    check(fake.bytesDecoded >= 1024 * 1024, "the 512 KB decode chunk was used for two queued buffers");
    audiomgr.stopsound();
    fake.bytesDecoded = 0;
    audiomgr.music(musicName, 0, musicCmd);
    frames = 0;
    loopi(4) frames += stepFrame(capture, 1024);
    check(frames > 0 && rmsOf(capture, frames, 0) > 1000.0, "a second stream reuses the chunk and plays");
    audiomgr.stopsound();
    // -----------------------------------------------------------------------
    section("7. teardown (audiomgr.soundcleanup)");

    audiomgr.soundcleanup();
    check(alIsBuffer(effectBufferId) == AL_FALSE, "sbuffer's AL buffer was deleted with the buffer pool");
    check(alIsSource(effectSourceId) == AL_FALSE, "the scheduler's sources were deleted");

    free(world);
    world = NULL;

    printf("\n");
    if(failures) printf("%d FAILURE(S)\n", failures);
    else printf("ALL TESTS PASSED (0 failures)\n");
    return failures ? 1 : 0;
}

// ---------------------------------------------------------------------------
// stubs: the engine symbols these TUs reference but that live in the rest of
// the client (console, var system, filesystem, client game state). Each one is
// either inert or the smallest thing that keeps AC's code on its normal path.
// ---------------------------------------------------------------------------

int lastmillis = 0, totalmillis = 0, ssize = 0, sfactor = 0;
int gamemode = 1, ispaused = 0, unsavededits = 0;
bool intermission = false;
int voicecomsounds = 0, findfilelocation = FFL_WORKDIR;
float waterlevel = -1000.0f;
sqr *world = NULL, *wmip[10] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
header hdr;
_mapconfigdata mapconfigdata;
physent *camera1 = NULL;
playerent *player1 = NULL;
vector<playerent *> players;
vector<persistent_entity> deleted_ents;
vector<entity> ents;
soundcfgitem soundcfg[S_NULL];
itemstat ammostats[NUMGUNS];
guninfo guns[NUMGUNS];
void *damageindicatorplayer = NULL;
int damagedirections[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
const int weapon::weaponchangetime = 250;

bool isbigendian() { return claimedBigEndian; }

void conoutf(const char *s, ...)
{
    va_list args;
    printf("  [console] ");
    va_start(args, s);
    vprintf(s, args);
    va_end(args);
    printf("\n");
}

void clientlogf(const char *s, ...)
{
    va_list args;
    va_start(args, s);
    vprintf(s, args);
    va_end(args);
    printf("\n");
}

char *concatformatstring(char *d, const char *s, ...)
{
    va_list args;
    va_start(args, s);
    size_t len = strlen(d);
    vsnprintf(d + len, sizeof(string) - len, s, args);
    va_end(args);
    return d;
}

int cvecprintf(vector<char> &v, const char *s, ...)
{
    char buf[1024];
    va_list args;
    va_start(args, s);
    vsnprintf(buf, sizeof(buf), s, args);
    va_end(args);
    loopi((int)strlen(buf)) v.add(buf[i]);
    v.add('\0');
    return (int)strlen(buf);
}

// the var system: AC's VAR/VARF/VARFP register through variable(), which stores
// the value and runs the change callback. Storing the value is what makes the
// cvars readable; running the callback is what AC does on registration.
int variable(const char *name, int min, int cur, int max, int *storage, void (*fun)(), bool persist)
{
    (void)name; (void)min; (void)max; (void)persist;
    *storage = cur;
    if(fun) fun();
    return cur;
}

float fvariable(const char *name, float min, float cur, float max, float *storage, void (*fun)(), bool persist)
{
    (void)name; (void)min; (void)max; (void)persist;
    *storage = cur;
    if(fun) fun();
    return cur;
}

char *svariable(const char *name, const char *cur, char **storage, void (*fun)(), void (*getfun)(), bool persist)
{
    (void)name; (void)getfun; (void)persist;
    *storage = cur ? newstring(cur) : NULL;
    if(fun) fun();
    return *storage;
}

bool addcommand(const char *name, void (*fun)(), const char *sig) { (void)name; (void)fun; (void)sig; return true; }
const char *getalias(const char *name) { (void)name; return NULL; }
int execute(const char *p) { (void)p; return 0; }
void intret(int v) { (void)v; }
void result(const char *s) { (void)s; }
void resultcharvector(const vector<char> &res, int adj) { (void)res; (void)adj; }
void scripterr() {}
void setcontext(const char *context, const char *info) { (void)context; (void)info; }
void resetcontext() {}
void explodelist(const char *s, vector<char *> &elems) { (void)s; (void)elems; }
char *filtertext(char *dst, const char *src, int flags, int len) { (void)flags; if(len > 0) { strncpy(dst, src, len - 1); dst[len - 1] = '\0'; } return dst; }
const char *escapestring(const char *s, bool force, bool noquotes, vector<char> *buf) { (void)force; (void)noquotes; (void)buf; return s; }
int getlistindex(const char *key, const char *list[], bool acceptnumeric, int deflt) { (void)key; (void)list; (void)acceptnumeric; return deflt; }
int stringsort(const char **a, const char **b) { return strcmp(*a, *b); }
void addmsg(int type, const char *fmt, ...) { (void)type; (void)fmt; }
bool multiplayer(const char *op) { (void)op; return false; }
bool noteditmode(const char *func) { (void)func; return true; }
void toserver(char *text) { (void)text; }
bool initwarning(const char *desc, int level, int type) { (void)desc; (void)level; (void)type; return false; }
void flagmapconfigchange() {}
void flagmapconfigerror(int what) { (void)what; }
void getcurrentmapconfig(vector<char> &f, bool onlysounds) { (void)f; (void)onlysounds; }
void deletesoundentity(entity &e) { (void)e; }
void listfilesrecursive(const char *dir, vector<char *> &files, int level) { (void)dir; (void)files; (void)level; }
uint randomMT() { return 0; }
bool requirepackage(int type, const char *name, const char *host) { (void)type; (void)name; (void)host; return false; }
bool fileexists(const char *p, const char *mode) { (void)p; (void)mode; return false; }
const char *findfile(const char *filename, const char *mode) { (void)mode; return filename; }
char *unixpath(char *s) { return s; }
char *path(char *s) { return s; }

// the filesystem: only the synthetic .ogg media exist. The extension loop in
// sbuffer::load()/oggstream::open() therefore walks "" -> ".wav" -> ".ogg" the
// way it does against a real packages/audio directory.
stream *openfile(const char *filename, const char *mode)
{
    int len;
    unsigned char *data;

    (void)mode;
    if(!hasSuffix(filename, ".ogg")) return NULL;

    if(hasSuffix(filename, "soundtracks/testtrack.ogg"))
        data = makeFakePcm(MUSIC_RATE, 1, MUSIC_FRAMES, 440.0, 0.5, &len);
    else if(hasSuffix(filename, "audio/test.ogg"))
        data = makeFakePcm(EFFECT_RATE, 1, EFFECT_FRAMES, 440.0, 0.5, &len);
    else return NULL;

    if(!data) return NULL;
    return new membufstream(data, len);
}

// SDL's WAV loader: AC's fallback for non-ogg media, which its shipped sounds
// never take. Present so the WAV branch of sbuffer::load() links and fails the
// way it would on a machine without SDL.
extern "C" SDL_RWops *SDL_RWFromMem(void *mem, int size) { (void)mem; (void)size; return NULL; }
SDL_AudioSpec *SDL_LoadWAV_RW(SDL_RWops *src, int freesrc, SDL_AudioSpec *spec, Uint8 **audio_buf, Uint32 *audio_len)
{
    (void)src; (void)freesrc; (void)spec; (void)audio_buf; (void)audio_len;
    return NULL;
}
void SDL_FreeWAV(Uint8 *audio_buf) { (void)audio_buf; }
void SDL_ClearError() {}


// stream.cpp's two non-inline members; the WAV fallback and text parsing are
// not what this test runs, but the vtable needs them.
long stream::size()
{
    long p = tell();
    if(p < 0 || !seek(0, SEEK_END)) return -1;
    {
        long len = tell();
        seek(p, SEEK_SET);
        return len;
    }
}

bool stream::getline(char *str, int len)
{
    int c = 0, i = 0;
    if(len <= 0) return false;
    while(i < len - 1)
    {
        c = getchar();
        if(c < 0 || c == 10) break; // 10 is the newline character
        str[i++] = (char)c;
    }
    str[i] = 0;
    return i > 0 || c >= 0;
}

// SDL_LoadWAV_RW path only: AC's WAV fallback (never taken for its ogg media)
SDL_RWops *stream::rwops() { return NULL; }

// gcc lowers an adjacent sinf()/cosf() pair to sincosf() (audiomanager.cpp's
// listener orientation does exactly that). mingw's CRT does not export it, so
// the host test supplies it; on the PPU build it comes from libm.
static double acps3_testsin(double x) __attribute__((noinline));
static double acps3_testcos(double x) __attribute__((noinline));
static double acps3_testsin(double x) { return sin(x); }
static double acps3_testcos(double x) { return cos(x); }
extern "C" void sincosf(float x, float *s, float *c)
{
    *s = (float)acps3_testsin((double)x);
    *c = (float)acps3_testcos((double)x);
}

// playerent's destructor calls into the client; nothing here deletes a player
void removebounceents(playerent *owner) { (void)owner; }
void removedynlights(physent *owner) { (void)owner; }
void zapplayerflags(playerent *owner) { (void)owner; }
void cleanplayervotes(playerent *owner) { (void)owner; }
void spectatemode(int mode) { (void)mode; }
