// audio streaming

#include "cube.h"

#ifdef PS3
// W9: the SPE music decoder.  oggstream's own decode (ov_read below) is what
// costs 86-92 ms on the frame thread once or twice a minute (ACPS3-HITW
// audio=~90ms); with the SPE the frame thread only copies PCM out of a ring the
// SPE fills.  Everything about the SPE -- protocol, LS budget, the fallback to
// this file's own libvorbis path -- is in src/ps3audio/ps3music_spu.c and
// build-ps3-logs/w8p/r44/agent-spu-music.md.
#include "ps3audio/ps3music_spu.h"

// The demuxer reads through AC's own stream class (zip-aware, path-wrapped),
// which is what ov_open_callbacks gets as well.  Both are absolutely
// positioned, so the two readers never fight over the file position: the SPE
// path only starts after this stream has been rewound to 0, and once it is
// running libvorbis is not used at all for this file.
static int oggspu_read(void *ctx, unsigned char *dst, int n)
{
    stream *s = (stream *)ctx;
    return s ? s->read(dst, n) : -1;
}

static int oggspu_seek(void *ctx, long pos)
{
    stream *s = (stream *)ctx;
    return s && s->seek(pos, SEEK_SET) ? 0 : -1;
}
#endif

#define DEBUGCOND (audiodebug==1)

// ogg compat

static size_t oggcallbackread(void *ptr, size_t size, size_t nmemb, void *datasource)
{
    stream *s = (stream *)datasource;
    return s ? s->read(ptr, int(size*nmemb))/size : 0;
}

static int oggcallbackseek(void *datasource, ogg_int64_t offset, int whence)
{
    stream *s = (stream *)datasource;
    return s && s->seek(long(offset), whence) ? 0 : -1;
}

static int oggcallbackclose(void *datasource)
{
    stream *s = (stream *)datasource;
    if(!s) return -1;
    delete s;
    return 0;
}

static long oggcallbacktell(void *datasource)
{
    stream *s = (stream *)datasource;
    return s ? s->tell() : -1;
}

ov_callbacks oggcallbacks = { oggcallbackread, oggcallbackseek, oggcallbackclose, oggcallbacktell };

// PCM byte order. ov_read() is asked for *native* order (`isbigendian()`), because
// the mixer behind AL/al.h reads 16-bit samples as `short` - the type
// alBufferData() is handed - so the decoder's output order and the platform's
// order have to agree. Everything therefore rests on isbigendian() telling the
// truth; if it ever did not (a newlib __BYTE_ORDER macro gone wrong, say), the
// failure mode would be music that plays as noise rather than a clean error. So
// it is checked once, against the actual memory layout of a 16-bit value, and a
// lie is a refused file instead. See docs/audio-port.md §4.2.
static bool oggnativeorder()
{
    const ushort probe = 0x0100;
    const bool hostbig = *(const uchar *)&probe == uchar(1);
    return isbigendian() ? hostbig : !hostbig;
}

// ogg audio streaming

oggstream::oggstream() : valid(false), isopen(false), chunk(NULL), spumusic(NULL), src(NULL)
{
    reset();

    // grab a source and keep it during the whole lifetime
    src = sourcescheduler::instance().newsource(SP_HIGHEST, camera1->o);
    if(src)
    {
        if(src->valid)
        {
            src->init(this);
            src->sourcerelative(true);
        }
        else
        {
            sourcescheduler::instance().releasesource(src);
            src = NULL;
        }
    }

    if(!src) return;

    alclearerr();
    alGenBuffers(2, bufferids);
    valid = !ALERR;
}

oggstream::~oggstream()
{
    reset();

    if(src) sourcescheduler::instance().releasesource(src);

    if(alIsBuffer(bufferids[0]) || alIsBuffer(bufferids[1]))
    {
        alclearerr();
        alDeleteBuffers(2, bufferids);
        ALERR;
    }

    // the decode chunk is heap memory (see stream()): drop it with the stream
    if(chunk)
    {
        free(chunk);
        chunk = NULL;
    }
}

void oggstream::reset()
{
    name[0] = '\0';

#ifdef PS3
    // the SPE stream owns its own demuxer position; drop it before the file
    // handle below is closed by ov_clear()
    if(spumusic)
    {
        ps3music_close(spumusic);
        spumusic = NULL;
    }
#endif

    // stop playing
    if(src)
    {
        src->stop();
        src->unqueueallbuffers();
        src->buffer(0);
    }
    format = AL_NONE;

    // reset file handler
    if(isopen)
    {
        isopen = !ov_clear(&oggfile);
    }
    info = NULL;
    totalseconds = 0.0f;

    // default settings
    startmillis = endmillis = startfademillis = endfademillis = 0;
    gain = 1.0f; // reset gain but not volume setting
    looping = false;
}

bool oggstream::open(const char *f)
{
    ASSERT(valid);
    if(!f) return false;
    if(!oggnativeorder())
    {
        conoutf("\f3oggstream: isbigendian()=%d disagrees with this host's byte order, refusing to decode %s", isbigendian(), f);
        return false;
    }
    if(playing() || isopen) reset();

    const char *exts[] = { "", ".wav", ".ogg" };
    string filepath;

    loopi(sizeof(exts)/sizeof(exts[0]))
    {
        formatstring(filepath)("packages/audio/soundtracks/%s%s", f, exts[i]);
        ::stream *file = openfile(path(filepath), "rb");
        if(!file) continue;

        isopen = !ov_open_callbacks(file, &oggfile, NULL, 0, oggcallbacks);
        if(!isopen)
        {
            delete file;
            continue;
        }

        info = ov_info(&oggfile, -1);
        format = info->channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
        totalseconds = ov_time_total(&oggfile, -1);
        copystring(name, f);

#ifdef PS3
        // Hand the stream to the SPE.  ov_open_callbacks() left the file
        // position at the end of the headers, so rewind before the SPE path's
        // demuxer takes over; from here on libvorbis is not used for this file
        // unless the SPE is latched off (ps3music_read() falls back itself and
        // says so in the log).
        if(file->seek(0, SEEK_SET))
        {
            ps3music_io spuio;
            spuio.read = oggspu_read;
            spuio.seek = oggspu_seek;
            spumusic = ps3music_open(spuio, file);
            if(!spumusic)
            {
                // The SPE path declined this stream (spu=0, SPE latched off after
                // a failure, out of memory, unsupported block size, ...).  The
                // rewind above left libvorbis's state pointing at the old
                // position, and decoding from a rewound file yields nothing but
                // errors ("could not play music"), so hand the file back to
                // libvorbis by reopening it from the start.  ov_clear() closes
                // and deletes `file` through oggcallbacks.close.
                ov_clear(&oggfile);
                file = openfile(path(filepath), "rb");
                if(!file || ov_open_callbacks(file, &oggfile, NULL, 0, oggcallbacks))
                {
                    if(file) delete file;
                    isopen = false;
                    return false;
                }
                info = ov_info(&oggfile, -1);
                format = info->channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16;
                totalseconds = ov_time_total(&oggfile, -1);
            }
        }
#endif

        return true;
    }
    return false;
}

void oggstream::onsourcereassign(source *s)
{
    // should NEVER happen because streams do have the highest priority, see constructor
    ASSERT(0);
    if(src && src==s)
    {
        reset();
        src = NULL;
    }
}

bool oggstream::stream(ALuint bufid)
{
    ASSERT(valid);

    // BUFSIZE is 512 KB, which does not fit a PPU thread stack (the default is a
    // few hundred KB, and this call runs inside updateaudio() on the main
    // thread), so the chunk lives on the heap. Allocated once per stream and
    // reused for every refill - no malloc per frame, no stack frame to blow.
    // See docs/audio-port.md §4.3.
    if(!chunk)
    {
        chunk = (char *)malloc(BUFSIZE);
        if(!chunk) return false;
    }

#ifdef PS3
    // SPE path: the PCM comes out of the SPE-fed ring, so this call is a
    // memcpy() -- not a decode -- and the frame thread never pays the 86-92 ms
    // ov_read() bite.  A short read at the start of a track is normal (the ring
    // is still filling); alBufferData() takes whatever length it is given.
    if(spumusic)
    {
        long rate = ps3music_rate(spumusic);
        int size = ps3music_read(spumusic, (unsigned char *)chunk, BUFSIZE);

        if(size == 0 && looping)
        {
            ps3music_rewind(spumusic);
            size = ps3music_read(spumusic, (unsigned char *)chunk, BUFSIZE);
        }
        if(size < 0)
        {
            // Hard error: keep playing through libvorbis rather than going
            // silent, and say so once (the SPE path is latched off by then).
            conoutf("\f3oggstream: SPE decode failed for %s, falling back", name);
            ps3music_close(spumusic);
            spumusic = NULL;
            return false;
        }
        if(size == 0) return false;   // end of stream, not looping

        alclearerr();
        alBufferData(bufid, ps3music_channels(spumusic) == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16,
                     chunk, (ALsizei)size, rate > 0 ? (ALsizei)rate : (ALsizei)info->rate);
        return !ALERR;
    }
#endif

    loopi(2)
    {
        char *pcm = chunk;
        ALsizei size = 0;
        int bitstream;
        while(size < BUFSIZE)
        {
            long bytes = ov_read(&oggfile, pcm + size, BUFSIZE - size, isbigendian(), 2, 1, &bitstream);
            if(bytes > 0) size += bytes;
            else if (bytes < 0) return false;
            else break; // done
        }

        if(size==0)
        {
            if(looping && !ov_pcm_seek(&oggfile, 0)) continue; // try again to replay
            else return false;
        }

        alclearerr();
        alBufferData(bufid, format, pcm, size, info->rate);
        return !ALERR;
    }

    return false;
}

bool oggstream::update()
{
    ASSERT(valid);
    if(!isopen || !playing()) return false;

#ifdef PS3
    // Keep the SPE-fed PCM ring topped up.  This never blocks: it posts at
    // most two jobs and returns, so the decode runs beside the frame instead
    // of inside it.  See src/ps3audio/ps3music_spu.c.
    if(spumusic) ps3music_service(spumusic);
#endif

    // update buffer queue
    ALint processed;
    bool active = true;
    alGetSourcei(src->id, AL_BUFFERS_PROCESSED, &processed);
    loopi(processed)
    {
        ALuint buffer;
        alSourceUnqueueBuffers(src->id, 1, &buffer);
        active = stream(buffer);
        if(active) alSourceQueueBuffers(src->id, 1, &buffer);
    }

    if(active)
    {
        // fade in
        if(startmillis > 0)
        {
            const float start = (lastmillis-startmillis)/(float)startfademillis;
            if(start>=0.00f && start<=1.00001f)
            {
                setgain(start);
                return true;
            }
        }

        // fade out
        if(endmillis > 0)
        {
            if(lastmillis<=endmillis) // set gain
            {
                const float end = (endmillis-lastmillis)/(float)endfademillis;
                if(end>=-0.00001f && end<=1.00f)
                {
                    setgain(end);
                    return true;
                }
            }
            else  // stop
            {
                active = false;
            }
        }
    }

    if(!active) reset(); // reset stream if the end is reached
    return active;
}

bool oggstream::playing()
{
    ASSERT(valid);
    return src->playing();
}

void oggstream::updategain()
{
    ASSERT(valid);
    src->gain(gain*volume);
}

void oggstream::setgain(float g)
{
    ASSERT(valid);
    gain = g;
    updategain();
}

void oggstream::setvolume(float v)
{
    ASSERT(valid);
    volume = v;
    updategain();
}

void oggstream::fadein(int startmillis, int fademillis)
{
    ASSERT(valid);
    setgain(0.01f);
    this->startmillis = startmillis;
    this->startfademillis = fademillis;
}

void oggstream::fadeout(int endmillis, int fademillis)
{
    ASSERT(valid);
    this->endmillis = (endmillis || totalseconds > 0.0f) ? endmillis : lastmillis+(int)totalseconds;
    this->endfademillis = fademillis;
}

bool oggstream::playback(bool looping)
{
    ASSERT(valid);
    if(playing()) return true;
    this->looping = looping;
    if(!stream(bufferids[0]) || !stream(bufferids[1])) return false;
    if(!startmillis && !endmillis && !startfademillis && !endfademillis) setgain(1.0f);

    updategain();
    src->queuebuffers(2, bufferids);
    src->play();

    return true;
}

void oggstream::seek(double offset)
{
    ASSERT(valid);
    if(!totalseconds) return;
#ifdef PS3
    // A seek on an SPE stream restarts the stream from the beginning instead of
    // handing the file back to libvorbis.  Why: audiomanager::musicsuggest()
    // -- the in-game music, "1 minute left" / flag grab -- opens, *seeks* and
    // then plays, so closing the SPE stream here would put exactly that music
    // back on the frame thread at 86-92 ms a bite.  musicsuggest() only uses
    // the offset to start the fade-in at a random point of the track, so
    // starting at the top is the same cue; a menu seek restarts the track
    // (documented in build-ps3-logs/w8p/r44/agent-spu-music.md).  The SPE path
    // cannot resume mid-file: Tremor needs the three header packets and the
    // job protocol only carries them at the start of a stream.
    if(spumusic)
    {
        ps3music_rewind(spumusic);
        return;
    }
#endif
    ov_time_seek_page(&oggfile, fmod(totalseconds-5.0f, totalseconds));
}

