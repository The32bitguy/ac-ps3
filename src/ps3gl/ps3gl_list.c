/* ps3gl_list.c -- display lists.
 *
 * AC compiles a static map model / player model draw once and replays it every
 * frame (vertmodel.h:548 `glNewList(statlist = glGenLists(1), GL_COMPILE)`, then
 * glCallList at :473/:558). The RSX has no display lists, but the compiled body
 * here is only client-array draws over geometry that lives in BSS for the model's
 * lifetime, so what is recorded is the *command* plus a private copy of the index
 * data -- the vertex data is re-expanded on each replay, which is what the
 * non-listed path does anyway.
 *
 * ps3gl.list.compiling suppresses execution inside glNewList/glEndList;
 * ps3gl_record_draw() (called from ps3gl_draw.c) appends the command.
 */

#include "ps3gl.h"

#include <stdlib.h>

void ps3gl_lists_init(void)
{
    int i;
    if (!ps3gl_ptr) return;
    for (i = 0; i < PS3GL_MAX_LISTS; i++) {
        if (ps3gl.lists[i].cmds) {
            free(ps3gl.lists[i].cmds);
            ps3gl.lists[i].cmds = NULL;
        }
        ps3gl.lists[i].used = 0;
        ps3gl.lists[i].valid = 0;
        ps3gl.lists[i].ncmds = 0;
    }
    ps3gl.list.compiling = 0;
    ps3gl.list.executing = 0;
    ps3gl.list.cur_list = -1;
    ps3gl.list.overflowed = 0;
}

void ps3gl_lists_shutdown(void)
{
    int i;
    if (!ps3gl_ptr) return;
    for (i = 0; i < PS3GL_MAX_LISTS; i++) {
        if (ps3gl.lists[i].cmds) {
            int k;
            for (k = 0; k < ps3gl.lists[i].ncmds; k++)
                free(ps3gl.lists[i].cmds[k].indices);
            free(ps3gl.lists[i].cmds);
            ps3gl.lists[i].cmds = NULL;
        }
        ps3gl.lists[i].used = 0;
    }
}

static ps3gl_list_t *list_from_name(GLuint name)
{
    int idx;
    if (!ps3gl_ptr || name == 0) return NULL;
    /* Names are 1-based indices, like GL's. */
    idx = (int)(name - 1) % PS3GL_MAX_LISTS;
    return &ps3gl.lists[idx];
}

GLuint glGenLists(GLsizei range)
{
    int i;
    if (!ps3gl_ptr || range <= 0) return 0;
    for (i = 0; i < PS3GL_MAX_LISTS; i++) {
        if (!ps3gl.lists[i].used) {
            ps3gl.lists[i].used = 1;
            ps3gl.lists[i].valid = 0;
            ps3gl.lists[i].ncmds = 0;
            return (GLuint)(i + 1);
        }
    }
    ps3gl_log("[ps3gl] WARNING: display-list table full (%d)\n", PS3GL_MAX_LISTS);
    return 0;
}

void glDeleteLists(GLuint list, GLsizei range)
{
    GLsizei i;
    if (!ps3gl_ptr) return;
    for (i = 0; i < range; i++) {
        ps3gl_list_t *l = list_from_name(list + (GLuint)i);
        int k;
        if (!l) continue;
        for (k = 0; k < l->ncmds; k++)
            free(l->cmds[k].indices);
        free(l->cmds);
        l->cmds = NULL;
        l->ncmds = 0;
        l->used = 0;
        l->valid = 0;
    }
}

void glNewList(GLuint list, GLenum mode)
{
    ps3gl_list_t *l;

    if (!ps3gl_ptr) return;
    if (ps3gl.list.compiling) {
        ps3gl_log("[ps3gl] WARNING: nested glNewList ignored\n");
        return;
    }

    l = list_from_name(list);
    if (!l) return;

    {
        int k;
        for (k = 0; k < l->ncmds; k++)
            free(l->cmds[k].indices);
    }
    free(l->cmds);
    l->cmds = NULL;
    l->ncmds = 0;
    l->valid = 1;

    ps3gl.list.compiling = 1;
    ps3gl.list.cur_list = (int)(list - 1);
    ps3gl.list.overflowed = 0;
    (void)mode;   /* GL_COMPILE_AND_EXECUTE is not used by AC */
}

void glEndList(void)
{
    if (!ps3gl_ptr) return;
    ps3gl.list.compiling = 0;
    ps3gl.list.cur_list = -1;
    if (ps3gl.list.overflowed) {
        ps3gl_list_t *l = list_from_name((GLuint)(ps3gl.list.cur_list + 1));
        (void)l;
        ps3gl_log("[ps3gl] WARNING: display list truncated at %d commands\n",
                  PS3GL_MAX_LIST_CMDS);
    }
}

void glCallList(GLuint list)
{
    ps3gl_list_t *l = list_from_name(list);
    int i;

    if (!ps3gl_ptr || !l || !l->valid)
        return;

    ps3gl.list.executing = 1;

    for (i = 0; i < l->ncmds; i++) {
        const ps3gl_list_cmd_t *c = &l->cmds[i];

        /* Replay against the recorded client-array snapshot, not whatever the
         * caller happens to have bound now. */
        ps3gl.va_vertex = c->va_vertex;
        ps3gl.va_color = c->va_color;
        ps3gl.va_texcoord[0] = c->va_texcoord[0];
        ps3gl.va_texcoord[1] = c->va_texcoord[1];
        ps3gl.client_state = c->tmu_enable_bits;

        ps3gl.list.compiling = 0;
        ps3gl.stats.list_draws++;
        glDrawElements(c->mode, c->count, c->type, c->indices);
    }

    ps3gl.list.executing = 0;
}

/* Called from ps3gl_draw.c inside glNewList/glEndList. */
void ps3gl_record_draw(GLenum mode, GLsizei count, GLenum type,
                       const void *indices, GLint first)
{
    ps3gl_list_t *l;
    ps3gl_list_cmd_t *c;
    int idx_bytes;
    int i;

    if (!ps3gl_ptr || !ps3gl.list.compiling) return;
    if (ps3gl.list.cur_list < 0) return;
    if (count <= 0 || count > (GLsizei)PS3GL_MAX_BATCH_VERTS) return;

    l = &ps3gl.lists[ps3gl.list.cur_list % PS3GL_MAX_LISTS];
    if (!l->valid) return;
    if (l->ncmds >= PS3GL_MAX_LIST_CMDS) {
        ps3gl.list.overflowed = 1;
        return;
    }

    /* Grow in 16-command chunks: the allocation pattern stays flat for AC's
     * handful of static models. */
    if ((l->ncmds & 15) == 0) {
        ps3gl_list_cmd_t *grown = (ps3gl_list_cmd_t *)realloc(
            l->cmds, sizeof(ps3gl_list_cmd_t) * (size_t)(l->ncmds + 16));
        if (!grown) {
            ps3gl.list.overflowed = 1;
            return;
        }
        l->cmds = grown;
    }

    c = &l->cmds[l->ncmds];
    memset(c, 0, sizeof(*c));
    c->mode = mode;
    c->count = count;
    c->type = type;
    c->first = first;
    c->va_vertex = ps3gl.va_vertex;
    c->va_color = ps3gl.va_color;
    for (i = 0; i < PS3GL_MAX_TMUS; i++)
        c->va_texcoord[i] = ps3gl.va_texcoord[i];
    c->tmu_enable_bits = ps3gl.client_state;

    if (indices) {
        /* Copy exactly as many bytes per index as the caller's buffer holds: the
         * old 2-or-4 choice over-read a GL_UNSIGNED_BYTE buffer by one byte per
         * index, and `count` is already bounded by the draw path. */
        idx_bytes = (type == GL_UNSIGNED_INT) ? 4
                  : (type == GL_UNSIGNED_SHORT) ? 2 : 1;
        c->indices = (uint16_t *)malloc((size_t)count * (size_t)idx_bytes);
        if (!c->indices) {
            ps3gl.list.overflowed = 1;
            return;
        }
        memcpy(c->indices, indices, (size_t)count * (size_t)idx_bytes);
    }

    l->ncmds++;
}
