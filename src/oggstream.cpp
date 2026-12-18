// audio streaming

#include "cube.h"

#include <pthread.h>

#ifdef PS3
/* R79: music events in the boot log (main thread only).  r78 crashed ~28 s after the
   last-minute music started and the log had nothing about music at all. */
#ifndef ACPS3_RELEASE
extern "C" void acps3_bootlogf(const char *fmt, ...);
#endif
#define MUSICLOG(...) acps3_bootlogf(__VA_ARGS__)
#else
#define MUSICLOG(...) ((void)0)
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

// Music decode thread (W9-R50). ov_read() is the expensive part of a refill:
// up to 512 KB of PCM per call, measured at ~90 ms of frame hitch on the frame
// thread while a track streams. The worker keeps two decoded blocks ready; the
// main thread only hands a ready block to alBufferData(). Every ov_* call is
// made under d->mtx, so the worker and seek() never touch the Vorbis state at
// the same time. Blocks are taken in the order they were decoded. seek() bumps
// d->gen, and a block decoded under an older generation is dropped.
struct oggdecoder
{
    oggstream *owner;
    pthread_t tid;
    pthread_mutex_t mtx;
    pthread_cond_t cv;
    char *buf[2];
    long size[2];
    int state[2];   // OGG_EMPTY: the worker may fill it; OGG_READY: the caller may take it
    int fill, take; // slot the worker fills next / slot the caller takes next
    unsigned gen;   // bumped by seek()
    bool looping;
    bool eos;       // the worker hit the end and queued its last (empty) block
    bool quit;
};

enum { OGG_EMPTY = 0, OGG_READY = 1 };

static void *oggdecodeproc(void *arg)
{
    oggdecoder *d = (oggdecoder *)arg;
    oggstream *os = d->owner;

    for(;;)
    {
        pthread_mutex_lock(&d->mtx);
        while(!d->quit && (d->eos || d->state[d->fill] != OGG_EMPTY))
            pthread_cond_wait(&d->cv, &d->mtx);
        if(d->quit) { pthread_mutex_unlock(&d->mtx); break; }
        const int slot = d->fill;
        const unsigned mygen = d->gen;
        pthread_mutex_unlock(&d->mtx);

        char *pcm = d->buf[slot];
        long total = 0;
        bool aborted = false, failed = false;
        int attempts = 0;
        for(;;)
        {
            while(total < oggstream::BUFSIZE)
            {
                int bitstream;
                pthread_mutex_lock(&d->mtx);
                if(d->quit || d->gen != mygen) { pthread_mutex_unlock(&d->mtx); aborted = true; break; }
                long bytes = ov_read(&os->oggfile, pcm + total, oggstream::BUFSIZE - total, isbigendian(), 2, 1, &bitstream);
                pthread_mutex_unlock(&d->mtx);
                if(bytes > 0) total += bytes;
                else { if(bytes < 0) failed = true; break; } // end of stream or error
            }
            if(aborted || failed || total > 0) break;

            // nothing left at end of stream: replay from the start when looping, as stream() always did
            pthread_mutex_lock(&d->mtx);
            const bool looping = d->looping;
            pthread_mutex_unlock(&d->mtx);
            if(!looping || ++attempts > 1) break;
            pthread_mutex_lock(&d->mtx);
            const int ok = !ov_pcm_seek(&os->oggfile, 0);
            pthread_mutex_unlock(&d->mtx);
            if(!ok) break;
        }

        pthread_mutex_lock(&d->mtx);
        if(!d->quit && d->gen == mygen && !aborted)
        {
            d->size[slot] = failed ? 0 : total;
            d->state[slot] = OGG_READY;
            d->fill ^= 1;
            if(d->size[slot] == 0) d->eos = true;
        }
        pthread_cond_broadcast(&d->cv);
        pthread_mutex_unlock(&d->mtx);
    }
    return NULL;
}

static oggdecoder *oggdecode_start(oggstream *os, bool looping)
{
    oggdecoder *d = new oggdecoder;
    d->owner = os;
    d->buf[0] = d->buf[1] = NULL;
    d->size[0] = d->size[1] = 0;
    d->state[0] = d->state[1] = OGG_EMPTY;
    d->fill = d->take = 0;
    d->gen = 0;
    d->looping = looping;
    d->eos = false;
    d->quit = false;

    d->buf[0] = (char *)malloc(oggstream::BUFSIZE);
    d->buf[1] = (char *)malloc(oggstream::BUFSIZE);
    if(!d->buf[0] || !d->buf[1])
    {
        free(d->buf[0]);
        free(d->buf[1]);
        delete d;
        return NULL;
    }
    pthread_mutex_init(&d->mtx, NULL);
    pthread_cond_init(&d->cv, NULL);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    const int rc = pthread_create(&d->tid, &attr, oggdecodeproc, d);
    pthread_attr_destroy(&attr);
    if(rc)
    {
        pthread_cond_destroy(&d->cv);
        pthread_mutex_destroy(&d->mtx);
        free(d->buf[0]);
        free(d->buf[1]);
        delete d;
        return NULL;
    }
    return d;
}

static void oggdecode_stop(oggdecoder *d)
{
    pthread_mutex_lock(&d->mtx);
    d->quit = true;
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mtx);
    pthread_join(d->tid, NULL);
    pthread_cond_destroy(&d->cv);
    pthread_mutex_destroy(&d->mtx);
    free(d->buf[0]);
    free(d->buf[1]);
    delete d;
}

oggstream::oggstream() : valid(false), isopen(false), chunk(NULL), src(NULL)
{
    dec = NULL;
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
    if(isopen) MUSICLOG("ACPS3-MUSIC reset name=%s\n", name);
    name[0] = '\0';

    // stop the decode thread before the Vorbis state it reads is cleared
    if(dec)
    {
        oggdecode_stop(dec);
        dec = NULL;
    }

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
        MUSICLOG("ACPS3-MUSIC open name=%s ch=%d rate=%ld total=%.1fs\n", name, info->channels, info->rate, totalseconds);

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

    // decode thread: take the next block it has ready (it decodes ahead, so this
    // only waits when the thread is behind, which the frame never is in practice)
    if(dec)
    {
        oggdecoder *d = dec;
        pthread_mutex_lock(&d->mtx);
        while(d->state[d->take] != OGG_READY)
        {
            // the end block was already taken: update() may still ask for its
            // second processed buffer, and the old path answered false there too
            if(d->eos) { pthread_mutex_unlock(&d->mtx); return false; }
            pthread_cond_wait(&d->cv, &d->mtx);
        }
        const int slot = d->take;
        const long size = d->size[slot];
        pthread_mutex_unlock(&d->mtx);

        bool ok = size > 0;
        if(ok)
        {
            alclearerr();
            alBufferData(bufid, format, d->buf[slot], (ALsizei)size, info->rate);
            ok = !ALERR;
        }
        if(!ok || size < BUFSIZE) MUSICLOG("ACPS3-MUSIC block name=%s buf=%u size=%ld ok=%d\n", name, bufid, size, int(ok));

        pthread_mutex_lock(&d->mtx);
        d->state[slot] = OGG_EMPTY;
        d->take ^= 1;
        pthread_cond_broadcast(&d->cv);
        pthread_mutex_unlock(&d->mtx);
        return ok;
    }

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
    if(!dec) dec = oggdecode_start(this, looping);
    else
    {
        pthread_mutex_lock(&dec->mtx);
        dec->looping = looping;
        pthread_cond_broadcast(&dec->cv);
        pthread_mutex_unlock(&dec->mtx);
    }
    MUSICLOG("ACPS3-MUSIC playback name=%s looping=%d decoder=%d\n", name, int(looping), dec ? 1 : 0);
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
    MUSICLOG("ACPS3-MUSIC seek name=%s to=%.1fs of %.1fs\n", name, (double)fmod(totalseconds-5.0f, totalseconds), totalseconds);
    if(dec) pthread_mutex_lock(&dec->mtx);
    ov_time_seek_page(&oggfile, fmod(totalseconds-5.0f, totalseconds));
    if(dec)
    {
        // blocks decoded before the seek are stale: drop them and resume from here
        dec->gen++;
        dec->state[0] = dec->state[1] = OGG_EMPTY;
        dec->take = dec->fill;
        dec->eos = false;
        pthread_cond_broadcast(&dec->cv);
        pthread_mutex_unlock(&dec->mtx);
    }
}

