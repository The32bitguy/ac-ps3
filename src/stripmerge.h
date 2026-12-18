// stripmerge.h -- R85: join a model mesh's triangle strips (and its loose
// triangles) into ONE triangle strip with degenerate bridges, so the mesh is one
// draw instead of tens or hundreds.
//
// Why: the PS3 GL shim pays a fixed cost per draw (FIFO budget check, state,
// matrix, texture and shader applies, four attribute binds, the draw method),
// and AC's tristrip output for map models averages about 6-7 vertices per draw:
// 1789 model draws a frame on ac_toxic in r81.  Vertex expansion grows only by
// the bridge indices (2-3 per joined strip).
//
// Winding: in a strip the triangle starting at position k is (k, k+1, k+2) when
// k is even and (k+1, k, k+2) when k is odd.  Each appended strip must therefore
// start at an even position, so one extra copy of its first index is inserted
// when it would not.  Every triangle across a bridge repeats an index, so the
// RSX discards it as zero-area; the real triangles come out identical, in the
// same order and winding (tools/tests/stripmerge_test.cpp checks this against
// the original draw list on every md2/md3 model in packages/).
#ifndef STRIPMERGE_H
#define STRIPMERGE_H

// Appends strip s[0..n) to out[0..len) and returns the new length.  out must
// have room for len + n + 3 entries.  n < 3 appends nothing.
static inline int stripmerge_append(unsigned short *out, int len, const unsigned short *s, int n)
{
    if(n < 3) return len;
    if(len > 0)
    {
        out[len] = out[len-1]; len++;      // close the previous strip
        out[len++] = s[0];                 // open this one
        if(len & 1) out[len++] = s[0];     // the strip proper must start at an even position
    }
    for(int i = 0; i < n; i++) out[len++] = s[i];
    return len;
}

// Worst-case output size for strips totalling `indices` indices in `pieces` strips.
static inline int stripmerge_bound(int indices, int pieces) { return indices + 3*pieces; }

#endif
