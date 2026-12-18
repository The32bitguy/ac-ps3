/*
 * ps3gl.h -- OpenGL 1.1 (+ selected ARB/EXT) fixed-function subset implemented
 * directly on RSX/GCM, adapted for AssaultCube from the xash3d PS3 port's ps3gl.
 *
 * Design in one paragraph: the RSX has no fixed-function pipeline, so ps3gl
 * keeps the entire GL 1.x state machine on the PPE (matrix stacks, texenv
 * combine, enables, client arrays), expands immediate-mode and client-array
 * draws into one interleaved 36-byte vertex, writes those into a ring buffer in
 * RSX memory, and issues one rsxDrawVertexArray per batch with the states
 * applied and a fragment program selected by the texenv state. The vertex
 * program is shared; only the fragment program changes.
 *
 * Build modes:
 *   -DPS3GL_HOST_NULL   desktop build: rsx/gcm entry points are neutralized
 *                       (src/ps3gl/host/), everything else -- state, matrices,
 *                       batching, texenv selection, display lists -- runs and is
 *                       asserted by tools/tests/glshim_test.c.
 *   (default)           PS3: PSL1GHT <ppu-types.h>, <rsx/rsx.h>, real GCM.
 */

#ifndef PS3GL_H
#define PS3GL_H

#include <stdint.h>
#include <string.h>

#ifdef PS3GL_HOST_NULL
#include <rsx/rsx.h>
#else
/* PSL1GHT's rsx headers declare foo() instead of foo(void); same vendor-header
 * wrap as the samples (io/pad.h, net/net.h, sys/thread.h). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstrict-prototypes"
#pragma GCC diagnostic ignored "-Wold-style-definition"
#include <ppu-types.h>
#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>
#pragma GCC diagnostic pop
#endif

#include <GL/gl.h>

/* ---------------------------------------------------------------- */
/* Limits                                                           */
/* ---------------------------------------------------------------- */
#define PS3GL_MAX_TMUS          2       /* AC uses at most TMU0+TMU1 */
#define PS3GL_MAX_MATRIX_STACK  32
#define PS3GL_MAX_TEXTURES      2048
#define PS3GL_MAX_VERTS         16384   /* immediate-mode batch size */

/* Texture limits. Dimensions, mip counts and texel content come from package
 * files (texture.cpp:351 IMG_Load_RW), so both the requested size and the size
 * the shim allocates for it are validated: RSX local memory is 256 MB shared
 * with the vertex ring, the colour/depth surfaces and every other texture, and
 * one block is capped well below that. 4096 is the largest side the RSX can
 * sample with A8R8G8B8, 16 levels covers 4096x4096 (13), and 32 MB holds a
 * 2048x2048 block plus its whole chain with room for dozens of others. */
#define PS3GL_MAX_TEXTURE_DIM   4096
#define PS3GL_MAX_MIP_LEVELS    16
#define PS3GL_MAX_TEXTURE_BYTES (32u * 1024u * 1024u)

/* A whole frame's client-array geometry must fit in one ring segment (the ring
 * is never wrapped mid-frame), so that -- not PS3GL_MAX_VERTS, which only bounds
 * the immediate-mode accumulator -- is the ceiling on a single draw. Draw counts
 * arrive from parsed model/map files, so they are clamped to it at the API
 * boundary (ps3gl_draw.c) and rejected again in ps3gl_vring_alloc(). */
#define PS3GL_MAX_BATCH_VERTS   (PS3GL_VRING_SIZE / PS3GL_VRING_SEGMENTS / PS3GL_VERTEX_SIZE)

/* Ceiling on the element count of a bound client vertex array when the caller
 * has not declared one (see ps3gl_set_vertex_count). AC's client arrays are
 * model/particle buffers indexed with GL_UNSIGNED_SHORT, so 65536 covers every
 * real array, and an index past it is never legitimate. */
#define PS3GL_MAX_ARRAY_VERTS   65536
/* Two segments, never wrapped mid-frame: one segment must hold a whole frame's
 * vertices (36 B each). Sized from the xash port's measurement that 1 MB
 * overflowed at 1080p and 16 MB holds ~466k verts -- AC's worst case (a big map
 * with models and shadows) stays well under 200k. */
#define PS3GL_VRING_SIZE        (32 * 1024 * 1024)
#define PS3GL_VRING_SEGMENTS    2
#define PS3GL_MAX_PROGRAMS      16      /* texenv -> fragment program slots */
#define PS3GL_PROGRAM_COUNT     16      /* semantic keys: see ps3gl_shaders.c */
#define PS3GL_MAX_LISTS         512
#define PS3GL_MAX_LIST_CMDS     8192

/* Hardware fence label indices (16 are reserved by the system). */
#define PS3GL_LABEL_VRING_SEG0  64
/* Front-end label: bumped once per emitted batch, so a frozen FIFO names the
 * last batch the RSX reached (the equivalent of the halo port's checkpoint
 * label, docs/renderer-integration.md §11.5). */
#define PS3GL_LABEL_CMD_SERIAL  65
#define PS3GL_LABEL_VRING_SEG1  66
#define PS3GL_LABEL_WAIT_IDLE   67

/* ---------------------------------------------------------------- */
/* Command-stream diagnostics (R12)                                 */
/* ---------------------------------------------------------------- */
/* PS3GL_FIFO_DUMP=1 turns on command buffer instrumentation: every emitted
 * group is walked back as RSX method commands, put/get/ref are compared against
 * the buffer bounds, and the first inconsistent group is reported together with
 * the emitter that produced it.  It is compile-time optional --
 * -DPS3GL_FIFO_DUMP=0 compiles the walk out and leaves the budget check.
 *
 * The budget check itself is unconditional: it keeps ps3gl's own emission away
 * from the buffer end (and away from librsx's wrap callback), because a command
 * stream that runs off the end of the command buffer is exactly the R12 fatal
 * (`Verification failed (object: 0x0)`, `call 0x0`). */
#ifndef PS3GL_FIFO_DUMP
#define PS3GL_FIFO_DUMP 1
#endif

/* Words that must stay free beyond the group about to be emitted: one batch
 * costs state + matrix + two textures + program + draw, measured at run time
 * (ps3gl.fifo.est_batch) and clamped into this window. */
#define PS3GL_FIFO_RESERVE_WORDS 1024u
/* Ceiling on batches per emitted group, so a bad estimate can never let one
 * group grow without bound -- the hard guarantee is this times the largest
 * single batch, not the estimate. */
#define PS3GL_FIFO_MAX_GROUP     64u

/* Dirty state groups, applied once per batch by ps3gl_apply_states(). */
#define PS3GL_DIRTY_BLEND       0x0001u
#define PS3GL_DIRTY_ALPHA       0x0002u
#define PS3GL_DIRTY_DEPTH       0x0004u
#define PS3GL_DIRTY_STENCIL     0x0008u
#define PS3GL_DIRTY_VIEWPORT    0x0010u
#define PS3GL_DIRTY_CULL        0x0020u
#define PS3GL_DIRTY_SCISSOR     0x0040u
#define PS3GL_DIRTY_COLORMASK   0x0080u
#define PS3GL_DIRTY_POLYOFFSET  0x0100u
#define PS3GL_DIRTY_SHADE       0x0200u
#define PS3GL_DIRTY_ALL         0xFFFFu

/* ARGB remap: identity. PSL1GHT spells this GCM_TEXTURE_REMAP_REMAP << 14 etc;
 * keep the local constant so the host mirror and the console agree. */
#define PS3GL_TEX_REMAP_IDENTITY 0x00AAE4u

/* ---------------------------------------------------------------- */
/* Vertex format                                                    */
/* ---------------------------------------------------------------- */
/* 36-byte interleaved vertex: pos(16) + tc0(8) + tc1(8) + color(4).
 * The q3 VP/FP pair shipped in shaders/ consumes exactly these attributes
 * (ATTR0 pos, ATTR3 color, ATTR8 tc0, ATTR9 tc1), which is why the format is
 * kept byte-identical to the xash variant. */
#pragma pack(push, 1)
typedef struct {
    float    x, y, z, w;
    float    u0, v0;
    float    u1, v1;
    uint32_t color;        /* A8R8G8B8, big-endian byte order */
} ps3gl_vertex_t;
#pragma pack(pop)

#define PS3GL_VERTEX_SIZE       36
#define PS3GL_VATTR_POS_OFF     0
#define PS3GL_VATTR_TC0_OFF     16
#define PS3GL_VATTR_TC1_OFF     24
#define PS3GL_VATTR_COLOR_OFF   32

/* ---------------------------------------------------------------- */
/* Texenv combine state                                             */
/* ---------------------------------------------------------------- */
/* Normalized codes, used both by the shader-key lookup and by the null build's
 * assertions. Anything else maps to PS3GL_TEX_UNKNOWN and the draw falls back
 * to the plain modulate program. */
#define PS3GL_TEX_UNKNOWN       0xFF

#define PS3GL_TEXSRC_TEXTURE    0
#define PS3GL_TEXSRC_PREVIOUS   1
#define PS3GL_TEXSRC_CONSTANT   2
#define PS3GL_TEXSRC_PRIMARY    3

#define PS3GL_TEXOP_SRC_COLOR           0
#define PS3GL_TEXOP_ONE_MINUS_SRC_COLOR 1
#define PS3GL_TEXOP_SRC_ALPHA           2
#define PS3GL_TEXOP_ONE_MINUS_SRC_ALPHA 3

#define PS3GL_COMBINE_REPLACE     0
#define PS3GL_COMBINE_MODULATE    1
#define PS3GL_COMBINE_ADD         2
#define PS3GL_COMBINE_INTERPOLATE 3
#define PS3GL_COMBINE_SUBTRACT    4
#define PS3GL_COMBINE_DOT3        5

typedef struct {
    GLenum combine;
    GLenum src[3];
    GLenum op[3];
    GLint  scale;
} ps3gl_texfunc_t;

typedef struct {
    GLenum          mode;       /* GL_MODULATE / GL_REPLACE / ... / GL_COMBINE_ARB */
    ps3gl_texfunc_t rgb;
    ps3gl_texfunc_t alpha;
    float           color[4];   /* GL_TEXTURE_ENV_COLOR */
} ps3gl_texenv_t;

/* ---------------------------------------------------------------- */
/* Objects and stacks                                               */
/* ---------------------------------------------------------------- */
typedef struct {
    int      glname;        /* -1 = free */
    uint8_t *data;          /* CPU shadow, ARGB8, level 0 only (see KEEP_TEXEL_SHADOW) */
    uint32_t offset;        /* RSX memory offset of the texel block */
    uint16_t width, height;
    uint8_t  bpp;           /* bytes per texel in `data` (4) */
    uint8_t  num_levels;    /* levels uploaded so far */
    uint8_t  has_alpha;
    uint8_t  aniso;         /* r103: GL_TEXTURE_MAX_ANISOTROPY_EXT (0/1 = off, up to 16) */
    uint8_t  wrap_s, wrap_t, min_filter, mag_filter;
    int      dirty;
    int      content_dirty;
    gcmTexture gcm_tex;
} ps3gl_texture_t;

typedef struct {
    ps3gl_texture_t *bound;
    int              enabled;
    int              dirty;
    ps3gl_texenv_t   env;
} ps3gl_tmu_t;

typedef struct {
    float stack[PS3GL_MAX_MATRIX_STACK][16];
    int   depth;
    int   dirty;
    int   identity;   /* top of stack == identity; the texture matrix checks this
                       * per vertex, so it must not be a memcmp in the hot loop */
} ps3gl_matstack_t;

/* Client array pointer (GL's glVertexPointer & co).
 *
 * `count` is the number of vertices the bound array is known to cover, or 0 when
 * nobody declared it. GL itself cannot express the extent of a client array (an
 * index buffer may name any element), but the shim dereferences the array on the
 * PPE, so it validates every index before using it: against `count` when the
 * caller declared one (ps3gl_set_vertex_count), otherwise against
 * PS3GL_MAX_ARRAY_VERTS. glVertexPointer() resets it to 0, because a declaration
 * belongs to one array. It lives in this struct so a display list snapshots it
 * together with the pointer, like the rest of the array state. */
typedef struct {
    const void *ptr;
    GLint       size;
    GLenum      type;
    GLsizei     stride;
    int         count;
} ps3gl_array_ptr_t;

/* Display-list command: a recorded draw with its client-array snapshot. AC's
 * vertmodel.h compiles static mapmodel/playermodel draws once and replays them
 * per frame; the client arrays stay valid for the life of the model. */
typedef struct {
    GLenum  mode;
    GLsizei count;
    GLenum  type;
    uint16_t *indices;      /* private copy of the index data, NULL for DrawArrays */
    GLint   first;
    ps3gl_array_ptr_t va_vertex, va_color, va_texcoord[PS3GL_MAX_TMUS];
    int     tmu_enable_bits;
} ps3gl_list_cmd_t;

typedef struct {
    int                used;
    int                valid;
    int                ncmds;
    ps3gl_list_cmd_t  *cmds;
} ps3gl_list_t;

/* Replay/compile bookkeeping */
typedef struct {
    int  compiling;         /* inside glNewList */
    int  executing;         /* inside glCallList (recording suppressed) */
    int  cur_list;          /* index into lists[] */
    int  overflowed;
} ps3gl_list_state_t;

/* Per-frame and cumulative counters. Always maintained, in both build modes:
 * this is what the host test asserts and what the on-console HUD prints. */
typedef struct {
    uint32_t frame;
    uint32_t flushes;          /* immediate-mode -> RSX batches */
    uint32_t array_draws;      /* glDrawElements/glDrawArrays -> batches */
    uint32_t list_draws;
    uint32_t clear_calls;
    uint32_t verts;            /* vertices handed to RSX this frame */
    uint32_t max_batch_verts;  /* high-water mark of one batch */
    uint32_t vring_bytes;      /* ring bytes consumed this frame */
    uint32_t texenv_unknown;   /* draws whose texenv had no program */
    uint32_t array_rejects;    /* client-array draws refused (no batch emitted) */
    uint32_t texenv_keys[PS3GL_MAX_PROGRAMS];
} ps3gl_stats_t;

/* ---------------------------------------------------------------- */
/* Global state                                                     */
/* ---------------------------------------------------------------- */
typedef struct {
    gcmContextData *ctx;
    uint32_t        screen_w, screen_h;

    uint32_t        dirty;

    struct {
        int      blend_enable;
        uint16_t blend_src, blend_dst;
        int      alpha_test_enable;
        uint32_t alpha_func, alpha_ref;
        int      depth_test_enable;
        int      depth_mask;
        uint32_t depth_func;
        int      cull_enable;
        uint32_t cull_face, front_face;
        int      scissor_enable;
        int16_t  scissor_x, scissor_y;
        uint16_t scissor_w, scissor_h;
        int16_t  vp_x, vp_y;
        uint16_t vp_w, vp_h;
        int      color_mask_r, color_mask_g, color_mask_b, color_mask_a;
        int      polyoffset_fill;
        float    polyoffset_factor, polyoffset_units;
        uint32_t shade_model;
        float    line_width;
        int      polygon_mode;          /* GL_FILL / GL_LINE */
        int      stencil_enable;
        int      stencil_twoside;
        uint32_t stencil_write_mask;
        struct {
            uint32_t func, ref, mask;
            uint32_t sfail, zfail, zpass;
        } stencil[2];                   /* [0]=front [1]=back (separate/two-side) */
        uint32_t clear_color;           /* packed ARGB */
        float    clear_color_f[4];
        float    clear_depth;
        uint32_t clear_stencil;
    } rs;

    struct {
        int    enabled;
        GLenum mode;
        float  density;
        float  start, end;
        float  color[4];
        /* Fog-factor readout (`ps3glfogprobe 2`): uploaded as row0.w of the
         * vertex program's `fog` matrix and used by the fragment programs to
         * draw the fog factor itself instead of the shaded fragment.  0 in
         * every normal frame. */
        int    probe;
    } fog;
    int fog_uploads;               /* diagnostic: distinct fog uploads logged */
    float fog_last[16];            /* last logged fog constant block */

    int              active_tmu;
    int              client_active_tmu;
    ps3gl_tmu_t      tmu[PS3GL_MAX_TMUS];

    GLenum           matrix_mode;
    ps3gl_matstack_t mv;
    ps3gl_matstack_t proj;
    ps3gl_matstack_t tex[PS3GL_MAX_TMUS];

    struct {
        ps3gl_vertex_t buf[PS3GL_MAX_VERTS];
        int            count;
        GLenum         prim;
        float          u0, v0;
        float          u1, v1;
        uint32_t       color;
    } imm;

    ps3gl_array_ptr_t va_vertex;
    ps3gl_array_ptr_t va_color;
    ps3gl_array_ptr_t va_texcoord[PS3GL_MAX_TMUS];
    /* glEnableClientState bits */
    int               client_state;

#define PS3GL_CS_VERTEX   0x01
#define PS3GL_CS_COLOR    0x02
#define PS3GL_CS_TEX0     0x04
#define PS3GL_CS_TEX1     0x08

    /* Vertex ring in RSX memory (see ps3gl_vertices.c) */
    struct {
        uint8_t *base;
        uint32_t base_off;
        uint32_t seg_capacity;
        uint32_t head;
        int      cur_seg;
        uint32_t peak_head;        /* per frame: high-water of `head` (W8-L) */
        uint32_t *fence_label[PS3GL_VRING_SEGMENTS];
        uint32_t  fence_val[PS3GL_VRING_SEGMENTS];
        uint32_t  drops;           /* carves refused (count or size) */
        uint32_t  overflow;        /* carves refused because the segment is full */
        uint32_t  carves;          /* successful carves, cumulative */
        uint32_t  misaligned;      /* carves whose RSX offset was not 128-aligned */
    } vring;

    ps3gl_texture_t textures[PS3GL_MAX_TEXTURES];
    GLuint          tex_next_name;

    struct {
        int           loaded;
        int           key;
        const char   *name;
        rsxVertexProgram   *vp;
        void               *vp_ucode;
        uint32_t            vp_ucode_size;
        rsxProgramConst    *mvp_const;
        /* Model-view (W8-S3): the fog coordinate is -z_eye, which only the
         * model-view matrix carries -- see q3_vp.vcg and ps3gl_matrices.c. */
        rsxProgramConst    *mv_const;
        rsxFragmentProgram *fp;
        void               *fp_ucode;
        uint32_t            fp_ucode_size;
        uint32_t            fp_offset;
        /* Fragment-program constants, looked up by name at load time
         * (rsxFragmentProgramGetConst).  NULL means the program does not
         * declare that uniform, which is how ps3gl knows what to upload. */
        rsxProgramConst    *env0_const;
        rsxProgramConst    *env1_const;
        rsxProgramConst    *scale_const;
        /* Fog is a *vertex*-program uniform, not a fragment one: see q3_vp.vcg.
         * Vertex constants are loaded by a FIFO command and are patchable at
         * run time; a fragment constant is part of the microcode image, which is
         * also what identifies the program, so a patched value never reaches the
         * RSX.  The value is forwarded to the fragment program as the
         * TEXCOORD2/TEXCOORD3 varyings.
         *
         * W8-S3: ONE PARAM_FLOAT4x4 constant ("fog", four registers) instead of
         * two PARAM_FLOAT4 ones (W8-S1).  A single-register upload never lands
         * on this stack while the four-register block upload that `mvp` uses
         * does -- build-ps3-logs/w8s3/REPORT.md §3.  Layout:
         *   row0 = (start, end, enabled, probe)   row1 = (fog r, g, b, 1) */
        rsxProgramConst    *vp_fog_const;
    } programs[PS3GL_MAX_PROGRAMS];
    int  active_program;
    int  shader_key;
    const char *shader_name;
    uint32_t mvp_uploaded_gen;   /* last generation patched into the VP constants */

    /* Fragment-program uniform plumbing (uploaded by ps3gl_apply_shader).  One
     * dirty bit per group, so a program switch does not re-send constants for
     * every batch. */
    uint32_t tmu_env_dirty;        /* bit i: ps3gl.tmu[i].env.color changed */
    int      scale_dirty;          /* GL_RGB_SCALE_ARB changed */
    uint32_t fog_dirty;            /* fog colour / params changed */
    int      overbright_in_shader; /* ac_fp_overbright loaded => no CPU fold */

    ps3gl_list_t       lists[PS3GL_MAX_LISTS];
    ps3gl_list_state_t list;

    ps3gl_stats_t stats;

    /* Per-frame draw trace (W8-L).  `trace_frame` is 1 for a frame the
     * ps3gl_fifo_report() schedule will print, so the vertex scan in
     * ps3gl_submit() only runs on frames whose numbers are actually logged: it
     * is what tells a world pass that stopped being *submitted* (draw count and
     * bbox fall away) from one that is submitted and does not land (bbox still
     * spans the map). */
    int trace_frame;
    struct {
        float    min[3], max[3];   /* bbox of the vertices submitted this frame */
        float    wmin[3], wmax[3]; /* ... and of the big (world) batches only */
        uint32_t wverts;           /* vertices in those batches */
        /* The transform the world pass itself was drawn with, taken at its
         * first batch: the perspective MVP, not whatever 2D pass happened to
         * come first in the frame. */
        float    wmvp[4];          /* mvp [0],[5],[10],[15] at that batch */
        float    pj[6];            /* proj[0],[5],[10],[11],[14],[15] then */
        uint32_t wmvp_gen;         /* mvp generation at that batch */
        int      have_w;           /* the fields above are valid */
        uint32_t verts;            /* vertices scanned */
        uint32_t nonfinite;        /* x/y/z that were NaN or Inf */
        int      mvdepth;          /* model-view stack depth at the first batch */
        float    mv_t[3];          /* ... and its translation (the camera) */
        float    eye[3];           /* eye position that matrix draws from */
        float    pitch, yaw, fovy; /* camera orientation + vertical fov (deg) */
        float    mvp[4];           /* mvp uniforms [0],[5],[10],[15] as uploaded */
        uint32_t mvp_gen;          /* mvp generation vs the uploaded one */
        uint32_t batches3d;        /* batches emitted with a perspective proj */
        uint32_t batches_tex;      /* ... of those, ones drawn with TMU0 textured */
        int      active_tmu;       /* ps3gl.active_tmu at the last batch */
        int      have;             /* the 3D state snapshot below is valid */
        /* Raster state as the first batch of the frame saw it, and the frame's
         * pixels as the shim left them: a frame that submits the world and comes
         * out the clear colour is a state problem, and this says which state. */
        int      tmu0_enabled, tmu0_tex, prog, depth_test, depth_mask, blend, cull;
        uint32_t depth_func, clear_color;
        float    proj_zz;          /* proj[10]: 0 for an ortho pass */
        uint32_t px_end[3];        /* RGB at centre / near-top / near-bottom */
        int      px_ok;
    } trace;

    /* Command buffer accounting and diagnostics (ps3gl_main.c). See the
     * PS3GL_FIFO_DUMP block above and docs/renderer-integration.md §11.5. */
    struct {
        uint32_t capacity;        /* words between begin and end */
        uint32_t used;            /* words written since the buffer began */
        uint32_t last_used;       /* `used` at the previous flush */
        uint32_t group_batches;   /* batches emitted since the previous flush */
        uint32_t est_batch;       /* measured words per batch (self-tuning) */
        uint32_t peak_used;       /* frame high-water mark of `used` */
        uint32_t flushes;         /* flushes this frame */
        uint32_t drains;          /* times the guard had to wait for the RSX */
        uint32_t wraps;           /* times the buffer went back to the start */
        uint32_t bad;             /* validator rejections (R12 forensics) */
        uint32_t serial;          /* front-end command label value */
        uint32_t batches;         /* ps3gl_submit() calls this frame (W8-L) */
        uint32_t wrap_fail;       /* wraps that could not complete this frame */
        uint32_t validated;       /* words already walked by the validator */
        const char *emitter;      /* tag of the group being emitted */
        char        history[4][16]; /* last four emitter tags, freeze lineage */
        int         hist;         /* next `history` slot */
        int         say;          /* per-frame output budget */
    } fifo;

    /* glPixelStorei: only the alignment matters for AC (texture.cpp sets
     * UNPACK_ALIGNMENT=1, main.cpp sets PACK_ALIGNMENT=1 for screenshots). */
    GLint pixel_pack, pixel_unpack;
} ps3gl_state_t;

extern ps3gl_state_t *ps3gl_ptr;
#define ps3gl (*ps3gl_ptr)

/* AC is C++ and links against ps3gl built as C. */
#ifdef __cplusplus
extern "C" {
#endif

extern int ps3gl_prog_override;
extern int ps3gl_prog_force;   /* r104: >= 0 runs this slot for every draw (the FXAA pass) */
int ps3gl_fxaa_grab(GLuint tex);  /* r104: GPU copy of the current colour buffer into tex */   /* r101 diagnostic, ps3gl_shaders.c */

/* ---------------------------------------------------------------- */
/* Module init / frame                                              */
/* ---------------------------------------------------------------- */
gcmContextData *ps3gl_get_ctx(void);
#ifndef ACPS3_RELEASE
void ps3gl_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#endif

int  ps3gl_init(gcmContextData *ctx, uint32_t w, uint32_t h);
void ps3gl_shutdown(void);
void ps3gl_begin_frame(void);
void ps3gl_end_frame(void);

void ps3gl_states_init(void);
void ps3gl_matrices_init(void);
void ps3gl_textures_init(void);
void ps3gl_vring_init(void);
void ps3gl_shaders_init(void);
void ps3gl_lists_init(void);

void ps3gl_states_shutdown(void);
void ps3gl_textures_shutdown(void);
void ps3gl_texture_mapchange_log(const char *map);   /* W10-TEX */
void ps3gl_texture_footprint_tick(void);   /* R62: once per frame; logs the settled texture footprint of a map */
void ps3gl_vring_shutdown(void);
void ps3gl_shaders_shutdown(void);
void ps3gl_lists_shutdown(void);

/* State application, called once before each batch. */
void ps3gl_apply_states(void);
void ps3gl_apply_matrices(void);
void ps3gl_apply_textures(void);
void ps3gl_apply_shader(void);
/* Fog-factor readout switch -- see ps3gl.fog.probe and q3_vp.vcg. */
void ps3gl_fog_probe(int mode);

/* Vertex ring. Returns NULL when the current segment is full. */
ps3gl_vertex_t *ps3gl_vring_alloc(int count, uint32_t *out_offset);
void           *ps3gl_vring_alloc_raw(uint32_t bytes, uint32_t *out_offset);
void            ps3gl_wait_idle(gcmContextData *ctx);
uint32_t        ps3gl_frame_index(void);
uint32_t        ps3gl_gl_to_gcm_prim(GLenum mode);

/* Command-buffer budget and stream validation (R12).
 *
 * ps3gl_fifo_guard() is called before every group of commands (a batch, a
 * clear, a texture update).  When the group would not fit in what is left of
 * the command buffer it wraps the buffer itself (ps3gl_fifo_wrap): publish,
 * wait for the RSX to drain, write one JUMP back to the ring base, publish the
 * wrap, wait for the RSX to take it, and continue at `begin`.  That keeps the
 * emitted stream and the hardware's position in step and means librsx's own
 * wrap callback -- the path behind the R12 freeze -- never fires.
 *
 * ps3gl_fifo_flush()  -- rsxFlushBuffer + accounting + validation
 * ps3gl_fifo_drain()  -- wait for the RSX to execute everything published (1/0)
 * ps3gl_fifo_wrap()   -- give the buffer back to the RSX and restart at begin
 * ps3gl_fifo_report() -- one line per frame (capacity, peak, drains, labels)
 * ps3gl_fifo_trace()  -- record an emitter tag for the freeze lineage
 */
uint32_t ps3gl_fifo_capacity(void);
/* W9-R50: 1 when `trace=1` (forensic per-batch work is on), 0 by default. */
int      ps3gl_trace_on(void);
uint32_t ps3gl_fifo_used(void);
/* W8-R22 hitch accounting: microseconds the frame spent waiting on the GPU,
 * split by cause (segment fence / JUMP wrap / full drain).  Read + reset once
 * per frame by ps3video.c, which logs a line when the frame overruns. */
void     ps3gl_wait_stats(uint32_t *fence_us, uint32_t *wrap_us, uint32_t *drain_us);
void     ps3gl_note_idle_us(uint32_t us);
uint32_t ps3gl_idle_us(void);
void     ps3gl_wait_stats_reset(void);
void     ps3gl_fifo_guard(const char *emitter);
void     ps3gl_fifo_flush(const char *emitter);
int      ps3gl_fifo_drain(void);
void     ps3gl_fifo_wrap(void);
void     ps3gl_fifo_report(void);
void     ps3gl_fifo_trace(const char *emitter);

#ifdef PS3
/* W8-R19 hardware watchdog: one boot-log line (file + UDP) every
 * PS3GL_HWDEBUG_FRAMES frames, carrying the state the last line before a hard
 * fault has to explain -- frame index, fps, vertex-ring head/peak/drops, FIFO
 * used/capacity/wraps, the RSX's put/get, the flip counters and the emitter tag
 * of the pass that was running.  src/rendergl.cpp:gl_drawframe() calls it; see
 * the comment on ps3gl_hwdebug_watchdog() in ps3gl_main.c for the field map. */
#define PS3GL_HWDEBUG_FRAMES 60  /* W8-R21: one watchdog line a second in the shipped build */
void ps3gl_hwdebug_watchdog(void);
#endif

/* Draw paths */
void ps3gl_draw_vertices(const ps3gl_vertex_t *verts, int count, GLenum prim);
void ps3gl_flush_imm(void);
/* r96: immediate-mode GL_QUADS merge (ps3gl_draw.c) */
extern int ps3gl_imm_merge;
extern uint32_t ps3gl_merge_appends, ps3gl_merge_batches, ps3gl_merge_quads;
void ps3gl_imm_defer(void);
int  ps3gl_imm_can_append(void);
int  ps3gl_imm_pending(void);
void ps3gl_imm_pending_flush(void);
int  ps3gl_expand_client_arrays(GLenum mode, GLsizei count, GLenum type,
                                const void *indices, GLint first,
                                ps3gl_vertex_t *out, int max_out);
void ps3gl_submit(const ps3gl_vertex_t *verts, uint32_t offset, int count, GLenum prim);
/* R69: vertex-expansion timing line (ACPS3-VTX). */
int  ps3gl_vtx_report(char *buf, size_t bufsize, unsigned frames);
/* R70: indexed world draws from one converted vertex set (config `widx`, `wcheck`; see ps3gl_draw.c). */
void ps3gl_submit_indexed(uint32_t voffset, uint32_t ioffset, int count, GLenum prim);
int  ps3gl_idxset_begin(int nverts);
void ps3gl_idxset_end(void);
void ps3gl_idxset_stats(unsigned *draws, unsigned *chk, unsigned *bad, unsigned *fallbacks);
extern int ps3gl_widx, ps3gl_wcheck;
void ps3gl_record_draw(GLenum mode, GLsizei count, GLenum type,
                       const void *indices, GLint first);

/* Declare how many vertices the currently bound client vertex array covers.
 * Call it right after glVertexPointer() (which clears the declaration): with a
 * count, an index >= count is rejected before it is dereferenced, so a corrupt
 * index buffer from a downloaded model cannot read outside the array. Without
 * one, indices are only checked against PS3GL_MAX_ARRAY_VERTS. */
void ps3gl_set_vertex_count(int count);

/* Texture helpers */
ps3gl_texture_t *ps3gl_texture_find(GLuint name);
ps3gl_texture_t *ps3gl_texture_alloc(GLuint name);
void             ps3gl_defer_texture_free(void *data);

/* Bytes one level-0 image needs for its whole A8R8G8B8 mip chain: every level's
 * block with its dimensions clamped to at least 1, which is the rule the game's
 * per-level uploads, the per-level offsets and the allocation all share. 0 for
 * an invalid size. Exported for the host test and the console HUD. */
uint64_t ps3gl_texture_chain_bytes(int width, int height);

/* Colour-buffer accessor implemented in ps3gl_glapi.c: RSX A8R8G8B8 surface,
 * row 0 at the top, or NULL when there is no surface (host null build). */
const void *ps3gl_get_color_buffer(uint32_t *pitch, uint32_t *width, uint32_t *height);

/* One rectangle of the same surface (x, y = lower left, clamped by the video
 * layer), rows top-down, or NULL when only the whole frame is available. */
const void *ps3gl_get_color_region(int x, int y, int w, int h, uint32_t *pitch,
                                   int *out_w, int *out_h);
void             ps3gl_flush_deferred_texture_frees(void);

/* RGB scale from the live TMU0 texenv (AC's overbright "x 2").  Returns what the
 * *CPU* has to fold into the vertex colour: 1.0 when ac_fp_overbright.fcg is
 * loaded (the program multiplies by its `scale` uniform instead), otherwise the
 * GL_RGB_SCALE value. */
float ps3gl_rs_scale_rgb(void);

/* Texenv / program selection */
int         ps3gl_shader_key(void);
const char *ps3gl_shader_key_name(int key);
void        ps3gl_shader_select(int key);
uint64_t    ps3gl_texenv_signature(const ps3gl_texenv_t *env);

/* Inspection hooks (host test + console HUD) */
const ps3gl_stats_t *ps3gl_stats(void);
void  ps3gl_stats_reset_frame(void);
int   ps3gl_matrix_depth(GLenum mode);
const float *ps3gl_matrix_current(GLenum mode);
const float *ps3gl_get_mvp(void);
/* Transposed model-view matrix -- the fog coordinate source (W8-S3). */
const float *ps3gl_get_mv(void);
uint32_t ps3gl_get_mvp_generation(void);
int   ps3gl_shader_key_current(void);
const char *ps3gl_shader_name_current(void);
void *ps3gl_GetProcAddress(const char *name);

#ifdef __cplusplus
}
#endif

/* ---------------------------------------------------------------- */
/* Inline helpers                                                   */
/* ---------------------------------------------------------------- */
#ifdef __cplusplus
extern "C" {
#endif

static inline uint32_t ps3gl_pack_color(float r, float g, float b, float a)
{
    uint32_t ri = (uint32_t)(r * 255.0f + 0.5f);
    uint32_t gi = (uint32_t)(g * 255.0f + 0.5f);
    uint32_t bi = (uint32_t)(b * 255.0f + 0.5f);
    uint32_t ai = (uint32_t)(a * 255.0f + 0.5f);
    if (ri > 255) ri = 255;
    if (gi > 255) gi = 255;
    if (bi > 255) bi = 255;
    if (ai > 255) ai = 255;
    return (ri << 24) | (gi << 16) | (bi << 8) | ai;
}

static inline uint32_t ps3gl_pack_color_ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | a;
}

/* Multiply the RGB channels of a packed A8R8G8B8 color by `scale`, clamped.
 * Alpha is deliberately untouched: GL_RGB_SCALE_ARB affects RGB only (AC's
 * overbright pass relies on that). */
static inline uint32_t ps3gl_scale_color(uint32_t c, float scale)
{
    uint32_t r, g, b, a;
    if (scale > 0.999f && scale < 1.001f)
        return c;
    r = (uint32_t)(((c >> 24) & 0xFF) * scale);
    g = (uint32_t)(((c >> 16) & 0xFF) * scale);
    b = (uint32_t)(((c >>  8) & 0xFF) * scale);
    a = c & 0xFF;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (r << 24) | (g << 16) | (b << 8) | a;
}

/* Texel byte order: the upload path keeps the *vertex attribute* order above.
 *
 * W7-A briefly added a "texel order" packer here (0xAARRGGBB, i.e. bytes
 * A,R,G,B, which is what an RSX A8R8G8B8 *word* looks like in big-endian
 * memory) and used it in convert_level().  It is a plausible reading of the
 * format and it is wrong in practice: with it the console presents black frames
 * (ps3shot 2.8-17 KB at 1280x720, 98.8-99.3 % pure black, mean luminance
 * 1.2/255) and with this order the same build draws ac_desert (1.31 MB, 505
 * distinct colours, mean luminance 71, 60 fps).  Do not reintroduce it without a
 * present-frame check -- the glshim test pins the working order on purpose.
 * See docs/renderer-integration.md §13.2. */

static inline int ps3gl_texsrc_code(GLenum src)
{
    switch (src) {
    case GL_TEXTURE:         return PS3GL_TEXSRC_TEXTURE;
    case GL_PREVIOUS_ARB:    return PS3GL_TEXSRC_PREVIOUS;
    case GL_CONSTANT_ARB:    return PS3GL_TEXSRC_CONSTANT;
    case GL_PRIMARY_COLOR_ARB: return PS3GL_TEXSRC_PRIMARY;
    default:                 return PS3GL_TEX_UNKNOWN;
    }
}

static inline int ps3gl_texop_code(GLenum op)
{
    switch (op) {
    case GL_SRC_COLOR:              return PS3GL_TEXOP_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR:    return PS3GL_TEXOP_ONE_MINUS_SRC_COLOR;
    case GL_SRC_ALPHA:              return PS3GL_TEXOP_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA:    return PS3GL_TEXOP_ONE_MINUS_SRC_ALPHA;
    default:                        return PS3GL_TEX_UNKNOWN;
    }
}

static inline int ps3gl_texcombine_code(GLenum c)
{
    switch (c) {
    case GL_REPLACE:        return PS3GL_COMBINE_REPLACE;
    case GL_MODULATE:       return PS3GL_COMBINE_MODULATE;
    case GL_ADD:            return PS3GL_COMBINE_ADD;
    case GL_INTERPOLATE_ARB: return PS3GL_COMBINE_INTERPOLATE;
    case GL_SUBTRACT_ARB:    return PS3GL_COMBINE_SUBTRACT;
    case GL_DOT3_RGB_ARB:    return PS3GL_COMBINE_DOT3;
    default:                return PS3GL_TEX_UNKNOWN;
    }
}

#ifdef __cplusplus
}
#endif

static const float ps3gl_identity[16] = {
    1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    0, 0, 0, 1
};

#endif /* PS3GL_H */
