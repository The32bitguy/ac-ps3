template<class T> struct modelcacheentry
{
    typedef modelcacheentry<T> entry;

    T *prev, *next, *nextalloc;
    size_t size;
    bool locked;

    modelcacheentry(T *prev = NULL, T *next = NULL) : prev(prev), next(next), nextalloc(NULL), size(0), locked(false) {}

    bool empty() const
    {
        return prev==next;
    }

    void linkbefore(T *pos)
    {
        next = pos;
        prev = pos->entry::prev;
        prev->entry::next = (T *)this;
        next->entry::prev = (T *)this;
    }

    void linkafter(T *pos)
    {
        next = pos->entry::next;
        prev = pos;
        prev->entry::next = (T *)this;
        next->entry::prev = (T *)this;
    }

    void unlink()
    {
        prev->modelcacheentry<T>::next = next;
        next->modelcacheentry<T>::prev = prev;
        prev = next = (T *)this;
    }

    void *getdata()
    {
        return (T *)this + 1;
    }
};

template<class T> struct modelcachelist : modelcacheentry<T>
{
    typedef modelcacheentry<T> entry;

    modelcachelist() : entry((T *)this, (T *)this) {}

    T *start() { return entry::next; }
    T *end() { return (T *)this; }

    void addfirst(entry *e)
    {
        e->linkafter((T *)this);
    }

    void addlast(entry *e)
    {
        e->linkbefore((T *)this);
    }

    void removefirst()
    {
        if(!entry::empty()) entry::next->unlink();
    }

    void removelast()
    {
        if(!entry::empty()) entry::prev->unlink();
    }
};

struct modelcache
{
    struct entry : modelcacheentry<entry> {};

    uchar *buf;
    size_t size;
    entry *curalloc;

    modelcache(size_t size = 0) : buf(size ? new uchar[size] : NULL), size(size), curalloc(NULL) {}
    ~modelcache() { DELETEA(buf); }

    void resize(size_t nsize)
    {
        if(curalloc)
        {
            for(curalloc = (entry *)buf; curalloc; curalloc = curalloc->nextalloc) curalloc->unlink();
        }
        DELETEA(buf);
        buf = nsize ? new uchar[nsize] : 0;
        size = nsize;
    }

    template<class T>
    T *allocate(size_t reqsize)
    {
        reqsize += sizeof(T);
        if(reqsize > size) return NULL;

        if(!curalloc)
        {
            curalloc = (entry *)buf;
            curalloc->size = reqsize;
            curalloc->locked = false;
            curalloc->nextalloc = NULL;
            return (T *)curalloc;
        }

        if(curalloc) for(bool failed = false;;)
        {
            uchar *nextfree = curalloc ? (uchar *)curalloc + curalloc->size : (uchar *)buf;
            entry *nextused = curalloc ? curalloc->nextalloc : (entry *)buf;
            for(;;)
            {
                /* W8-R20i: the two tests below used to be `size_t(nextused -
                 * nextfree) >= reqsize`.  A pointer difference is signed; when
                 * `nextused` sits *before* `nextfree` (the normal case once the
                 * cache has wrapped and an older block is still in use) the
                 * difference is negative and the cast to size_t turns it into a
                 * huge number, so the test "succeeds" and allocate() hands back
                 * a region that overlaps the live block.  On hardware that
                 * produced shadow-volume pointers like 0x5021e162 (not even
                 * entry-aligned) and the overlapping writes corrupted the cache
                 * chain -- the freeze measured in W8-R20 (last trace:
                 * `sve alloc=0x5021e162` then silence inside genshadowvolume).
                 * Compare addresses first, and never treat a region past the
                 * end of the buffer as space. */
                if(!nextused)
                {
                    if(nextfree <= &buf[size] && size_t(&buf[size] - nextfree) >= reqsize) goto success;
                    break;
                }
                else if((uchar *)nextused >= nextfree && size_t((uchar *)nextused - nextfree) >= reqsize) goto success;
                else if(nextused->locked) break;
                nextused->unlink();
                nextused = nextused->nextalloc;
            }
            if(curalloc) curalloc->nextalloc = nextused;
            else if(failed) { curalloc = nextused; break; }
            else failed = true;
            curalloc = nextused;
            continue;

        success:
#ifdef PS3
            /* W8-R20k: the allocator's own state can be corrupt (an earlier
             * out-of-bounds write is enough), and then `nextfree` comes out
             * misaligned or outside the buffer -- hardware showed
             * alloc=0x5001db06 (2-aligned) and the shadow-volume writes after
             * it wedged the frame.  Report the state once, force entry
             * alignment, and refuse anything outside the buffer instead of
             * handing it to the caller. */
            {
#ifndef ACPS3_RELEASE
                extern void acps3_bootlogf(const char *, ...);
#endif
                static int logged = 0;
                int cur_ok = curalloc && (uchar *)curalloc >= buf && (uchar *)curalloc < &buf[size];
                if(!logged && (((size_t)nextfree & 3) || nextfree < buf || nextfree + reqsize > &buf[size]))
                {
                    logged = 1;
                    acps3_bootlogf("ACPS3-TR mc BAD alloc buf=%p size=%u nextfree=%p req=%u cur=%p cursize=%u\n",
                                   (void *)buf, (unsigned)size, (void *)nextfree,
                                   (unsigned)reqsize, (void *)curalloc,
                                   (unsigned)(cur_ok ? curalloc->size : 0u));
                }
                if((size_t)nextfree & 3)
                    nextfree = (uchar *)(((size_t)nextfree + 3) & ~(size_t)3);
                if(nextfree < buf || nextfree + reqsize > &buf[size])
                    return NULL;
            }
#endif
            entry *result = (entry *)nextfree;
            result->size = reqsize;
            result->locked = false;
            result->nextalloc = nextused;
            if(curalloc) curalloc->nextalloc = result;
            curalloc = result;
            return (T *)curalloc;
        }

        curalloc = (entry *)buf;
        return NULL;
    }

    template<class T>
    void release(modelcacheentry<T> *e)
    {
        e->unlink();
    }
};

