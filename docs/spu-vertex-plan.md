# SPU vertex-expansion offload — plan (one SPE, `ps3gl_expand_client_arrays()`)

Status: **plan only, nothing implemented.** Read-only analysis of
`src/ps3gl/ps3gl_draw.c`, `src/ps3gl/ps3gl_vertices.c`, `build/*`, and the two
SPU reference ports on disk (`build-ps3-logs/w8p/mayo/src/IoQuake3-PS3/`,
`vendor/samples/halo-ps3-port/`).

---

## 0. The answer first: what this offload can and cannot buy

Measured frame (ACPS3-PASS, 300-frame window): **frame 17.4 ms**, strips 7.3,
models 1.2, world 2.0, engine 1.5, input 2.5; **dc 1268**, **v 7623**, max batch
117.

Those two counters decide everything:

| Quantity | Value | Consequence |
| --- | --- | --- |
| vertices per frame | 7 623 | the whole per-vertex loop is `7623 × 36 B = 274 KB` of output |
| draws per frame | 1 268 | mean **6.0 vertices per draw** |
| per-vertex loop cost (est.) | ~40 cycles @ 3.2 GHz ⇒ **~0.10 ms/frame** | 0.55 % of a 17.4 ms frame |
| PPE copy of the same bytes staging→ring | 274 KB read + 274 KB write-combined to VRAM ⇒ **~0.10–0.13 ms** | the replacement costs what it saves |

So the honest expectation, before any code, is:

> **Saving: +0.00 to +0.10 ms/frame (0–0.6 %), most likely a small loss
> (0 to −0.1 ms) once per-task DMA and PPE staging copies are paid.
> Nothing here turns 17.4 ms into 16 ms.**

The reason is structural, not an implementation detail: **the RSX vertex ring is
`rsxMemalign()` memory (RSX local), an SPU cannot DMA into it** (Mayo verified
this the hard way — `vram` is unreachable from MFC), so an SPE can only move the
*interleave arithmetic* off the PPE and leaves the *byte copy into the ring*
where it was, and then adds a second copy in the other direction. The work being
moved (~0.1 ms) is smaller than the copy that replaces it (~0.1–0.13 ms).

The real cost in `strips` is not vertex math, it is **per-draw** cost:
7.3 ms / ~1268 strips draws ≈ 5.7 µs per draw at ~6 vertices. That is state
application, FIFO emission and `rsxDrawVertexArray`, not the loop.
(`src/ps3gl/ps3gl_main.c:1185` says the same thing in the diagnostics comment:
"dc in the hundreds with v in the thousands is call-bound".)

This document still specifies the full, buildable offload, because (a) it is the
cheapest way to *measure* the assumption, (b) the M1/M2 infrastructure (LV2 SPU
thread, bell/echo protocol, byte-exact harness, build glue) is reusable for the
places where an SPE genuinely pays, and (c) if a future map/profile makes
`v`/frame 100 k instead of 7.6 k the same code becomes a real win with no
redesign. **Gate M0 below decides whether M3 is ever written.**

---

## 1. Reference audit — what is actually on disk

### 1.1 Mayo / ioquake3-PS3 (the cautionary reference)

| File | Lines | What it is |
| --- | --- | --- |
| `code/spu/spu_vtx_shared.h` | 46 | `spu_vtx_job_t`, `__attribute__((aligned(128)))`, 80 bytes used + 48 padding = 128; all EAs `uint64_t`; `pos_ea/pos_stride/pos_size`, `tc0_ea/stride`, `tc1_ea/stride`, `col_ea/stride/imm_color`, `dst_ea`, `num_verts` |
| `code/spu/spu_vtx.c` | 172 | persistent SPU loop: `spu_read_in_mbox()` command, then two mailbox words as hi/lo EA of the job, DMA in descriptor, DMA in each source array, scalar interleave into a **36 096-byte** LS output buffer, one `mfc_put` out, `spu_write_out_mbox(SPU_VTX_DONE)` |
| `code/gl/ps3gl_spu.c` | 195 | `sysSpuInitialize(1,0)` → `sysSpuImageImport` → `sysEventQueueCreate` → `sysSpuThreadGroupCreate(1,100)` → `sysSpuThreadInitialize` → `sysSpuThreadConnectEvent(SPU_THREAD_EVENT_USER, EVT_PORT=1)` → `sysSpuThreadGroupStart`; dispatch = 3 × `sysSpuThreadWriteMb`; wait = `sysEventQueueReceive(500 ms)` |

**It is dead code and the tree says so** (`AGENTS.md:256`, `:683`,
`ps3-port-optimization-plan.md:198`). Three findings from it are load-bearing
for us and are quoted here so nobody re-learns them:

1. *"Per-draw SPU jobs cost more in mailbox round trips than they save; Q3 sends
   hundreds of small draws per frame. Only whole-frame batches can pay off."*
   — AC is the same shape (1268 draws/frame): **the mailbox round trip is
   disqualified as a per-draw mechanism.**
2. *"SPU threads **can** DMA any user main-memory address… They cannot reach RSX
   local memory (VRAM)."*
3. *"The silent SPU fault was `spu_vtx.c` breaking MFC rules: one `mfc_put` of
   up to 36 000 B. **One MFC command moves at most 16 KB**, EA and LS address
   must be 16-byte aligned with equal low 4 bits. Split larger transfers."* —
   this is why §2 caps an output chunk at **448 vertices = 16 128 B**.

Also in that tree's dead-end list: *"splitting the vertex interleave loop
(WC thrash)"* — writing per-attribute streams into ring memory thrashes the
PPE's write-combine buffers. **That kills the "one `memcpy` per attribute stream
into the ring" alternative** for a VRAM ring (it would apply only to an XDR
ring, §8 M4).

The Mayo design's other weakness for us: a **mailbox** command channel and a
**blocking 500 ms** event wait. Both are replaced below by the halo port's
lock-free bell/echo.

### 1.2 halo-ps3-port (the design to copy)

| File | Lines | What it is |
| --- | --- | --- |
| `spu/spu_vertices.h` | 181 | shared task/ring/bell/echo/setup layouts, `typedef char …_check[sizeof(x)==256?1:-1]` static asserts |
| `spu/spu_vertices.c` | 814 | the SPU side: bell polling with `mfc_getllar`, DMA lists of 8 tasks, double-buffered inputs **and** outputs, echo published with `mfc_putf` behind the output |
| `src/ps3_spu.c` | 1043 | the PPE side: start, dispatch, `vertices_wait_until`, `vertices_fail`, statistics |
| `src/ps3_spu.h` | 109 | the PPE-facing API |

Differences from Mayo, all of which we adopt:

* **No mailbox, no event queue on the vertex path.** The bell is a 128-byte
  cache line of ordinary main-memory words (`head`, `quit`); the PPE stores
  `head` after `lwsync` and the SPU wakes because the store *ends the SPU's
  `getllar` reservation* on that line. The event queue is used only by the
  mixer (which is driven by an external deadline), not by the vertex ring.
* **Progress accounting instead of request/response.** `head` (PPE) and `tail`
  (SPU, published *with* the data) are the only synchronisation. `tail >= n`
  means "task n's output is in main memory".
* **Task ring instead of one job slot.** `SPU_VERTICES_RING = 1024` × 256 B.
  Dispatch never blocks unless the ring is full (`head - tail >= RING`).
* **Echo struct in main memory, updated ~per task**, carrying
  `state/tail/busy_ticks/input_wait_ticks/output_wait_ticks/elements/stage/
  ls_address`. `stage` is a number the SPU writes *before* entering each phase
  (0 idle, 1 fetch tasks, `1+kind` in a task, …) — this is what makes a hang
  diagnosable.
* **Bounded wait with a PPE fallback** (`vertices_wait_until`,
  `JOB_TIMEOUT_MICROSECONDS = 100000`): spin `VERTICES_SPINS` iterations of
  `or 31,31,31`, then `sysUsleep(20)`, until 100 ms.
* **Silent death is detected and attributed**: `vertices_fail()` reads the
  SPU's **own** echo out of its Local Store with
  `sysSpuThreadReadLocalStorage(thread, echo.ls_address + i*8, …)` (the
  main-memory copy is stale while the SPU is wedged), logs job number, stage and
  the read result, `sysSpuThreadGroupTerminate` + `Join` + `Destroy` + close,
  then **replays the abandoned tasks through the PPE fallback callback**
  (`for (index = tail; index != head; index++) vertices_fallback(&ring[index & (RING-1)])`)
  and latches `vertices_failed` so the SPU is never used again this run.
* **`init` handshake**: the SPU writes `echo.state = RUNNING` and publishes it
  *before* polling; the PPE waits up to 100 ms for it and gives up cleanly.
* **Shutdown handshake**: `bell.quit = 1` after `lwsync`, SPU sets
  `echo.state = EXITED`, PPE waits ≤100 ms, then terminates the group.

### 1.3 Our side, as it stands

* `ps3gl_vring_init()` — `rsxMemalign(128, 32 MB)` (RSX local), two 16 MB
  segments, one backend label per segment, every carve self-aligned to 128 B.
  **The ring never wraps mid-frame.**
* `ps3gl_vring_alloc(count, &offset)` — bump allocator inside the current
  segment; returns a CPU pointer into VRAM plus the RSX offset used by
  `ps3gl_submit()`.
* `ps3gl_expand_client_arrays()` (`ps3gl_draw.c:409`) — the loop to offload:
  strided gathers (`va_vertex` float3/stride 12…16, `va_texcoord[0/1]` float2
  stride 8, `va_color` ubyte4 stride 4 *or* float4), `w = 1.0f`,
  `z = vcount > 2 ? v[2] : 0.0f`, index validation against `idx_limit`
  (a **security** control: `README`/comment at `ps3gl_draw.c:397` — malicious
  `.md3`/`.cgz` indices), `ps3gl_pack_color*()`, then
  `ps3gl_scale_color(color, ps3gl_rs_scale_rgb())` (AC's overbright pass,
  truncating multiply, alpha untouched).
* `draw_client_geometry()` — clamps `count` to `PS3GL_MAX_BATCH_VERTS`
  (= 16 MB / 36 = 466 033), records display lists, allocates the ring slice,
  expands **straight into the ring**, then `ps3gl_submit()`.
* `ps3gl_submit()` — binds 4 attributes against `GCM_LOCATION_RSX`,
  `rsxDrawVertexArray`, one command label per batch.
* No SPU code exists anywhere in `src/` today (`grep sysSpu` → nothing).
* Build: `build/Makefile.ps3client` deliberately states every flag instead of
  including `ppu_rules`; `build/config-client.mk` holds them. `PS3DEV` default
  `/opt/ps3dev`, `spu-gcc 9.5.0`, `bin2s` in `$(PS3DEV)/bin`.

---

## 2. Protocol

New shared header, **fixed-width types only, no `ps3gl.h`, no PSL1GHT headers**
— it is compiled by both `spu-gcc` and `ppu-gcc` (both big-endian, both IEEE
single, so `float` is safe; halo's `spu_mixer.h` does the same).

```c
/* src/ps3gl/spu/spu_vtx_shared.h */
#include <stdint.h>

#define SPU_VTX_VERTEX_SIZE   36u   /* must equal PS3GL_VERTEX_SIZE */
#define SPU_VTX_RING          32u   /* task-ring slots, power of two   */
#define SPU_VTX_CHUNK_VERTS   448u  /* 448*36 = 16128 B = 126 lines < 16 KB */
#define SPU_VTX_OUT_SLOT      (SPU_VTX_CHUNK_VERTS * SPU_VTX_VERTEX_SIZE)  /* 16128 */
#define SPU_VTX_IN_BYTES      16384u
#define SPU_VTX_IN_SLOP       96u   /* line rounding + up to 31 B of unaligned read */
#define SPU_VTX_DECREMENTER   79800u /* 1 ms at 79.8 MHz, halo's value */

#define SPU_VTX_RUNNING 1u
#define SPU_VTX_EXITED  2u

/* spu_vtx_task.flags */
#define SPU_VTX_VF_POS_Z       0x0001u  /* source position has z            */
#define SPU_VTX_VF_TC0         0x0002u
#define SPU_VTX_VF_TC1         0x0004u
#define SPU_VTX_VF_COL         0x0008u  /* else imm_color                   */
#define SPU_VTX_VF_COL_FLOAT   0x0010u  /* colour array is float4, not u8x4 */
#define SPU_VTX_VF_COL_SCALE   0x0020u  /* apply overbright_bits            */
#define SPU_VTX_VF_INDEXED     0x0040u  /* gather through idx_ea            */

typedef struct __attribute__((aligned(16))) {
    uint64_t pos_ea;        /*   0  source position array (main memory)   */
    uint64_t tc0_ea;        /*   8  0 = absent                            */
    uint64_t tc1_ea;        /*  16  0 = absent                            */
    uint64_t col_ea;        /*  24  0 = use imm_color                     */
    uint64_t out_ea;        /*  32  XDR staging slot, SPU writes here     */
    uint64_t idx_ea;        /*  40  0 unless SPU_VTX_VF_INDEXED           */
    uint32_t verts;         /*  48  vertices to emit, <= SPU_VTX_CHUNK_VERTS */
    uint32_t first;         /*  52  base vertex for a range draw          */
    uint32_t pos_stride;    /*  56  resolved on the PPE                   */
    uint32_t tc0_stride;    /*  60 */
    uint32_t tc1_stride;    /*  64 */
    uint32_t col_stride;    /*  68 */
    uint32_t flags;         /*  72  SPU_VTX_VF_*                          */
    uint32_t imm_color;     /*  76  A8R8G8B8, ready to store              */
    uint32_t idx_type;      /*  80  0 = u8, 1 = u16, 2 = u32              */
    uint32_t idx_limit;     /*  84  the *validated* element bound          */
    uint32_t overbright;    /*  88  float bits, used only with VF_COL_SCALE */
    uint32_t pad[9];        /*  92 → 128                                  */
} spu_vtx_task;             /* sizeof == 128: one cache line per task     */

typedef struct __attribute__((aligned(128))) {
    volatile uint32_t head; /*   0  tasks committed; PPE stores with sync */
    volatile uint32_t quit; /*   4 */
    uint32_t pad[30];
} spu_vtx_bell;             /* 128 */

typedef struct __attribute__((aligned(128))) {
    volatile uint32_t state;          /*   0  RUNNING / EXITED            */
    volatile uint32_t tail;           /*   4  tasks whose output is visible */
    volatile uint32_t busy_ticks;     /*   8 */
    volatile uint32_t tasks;          /*  12 */
    volatile uint32_t verts;          /*  16 */
    volatile uint32_t in_wait_ticks;  /*  20 */
    volatile uint32_t out_wait_ticks; /*  24 */
    volatile uint32_t wakes;          /*  28  reservation wakes           */
    volatile uint32_t timeouts;       /*  32  1 ms decrementer fires      */
    volatile uint32_t stage;          /*  36  0 idle, 1 tasks, 2 in, 3 convert, 4 out */
    volatile uint32_t ls_address;     /*  40  EA of the SPU's own echo    */
    volatile uint32_t faults;         /*  44  clamped indices / bad tasks */
    uint32_t pad[20];
} spu_vtx_echo;             /* 128 */

typedef struct __attribute__((aligned(128))) {
    uint64_t ring_ea;       /*   0  EA of the task ring in XDR */
    uint32_t ring_size;     /*   8 */
    uint32_t pad[29];
} spu_vtx_setup;            /* 128 */

/* one layout for spu-gcc and the PPE */
typedef char spu_vtx_layout_task[sizeof(spu_vtx_task) == 128 ? 1 : -1];
typedef char spu_vtx_layout_bell[sizeof(spu_vtx_bell) == 128 ? 1 : -1];
typedef char spu_vtx_layout_echo[sizeof(spu_vtx_echo) == 128 ? 1 : -1];
```

Sequence numbers: **there is no separate sequence word.** `head`/`tail` are
monotonic counters compared as `(int32_t)(a - b)`, which is
wrap-safe for differences < 2^31 (halo's `vertices_wait_until`,
`ps3_spu_vertices_done`). A `sequence` counter exists only in the *mixer*
(1 job in flight, so it needs one); a ring does not.

### Why a ring and not one mailbox job

The Mayo measurement (§1.1) is that a per-draw round trip costs more than the
work. With 1268 draws/frame and a round trip of ~1–3 µs, a request/response
design would add **1.3–3.8 ms/frame**. The ring lets the PPE commit a task and
**not look at it again until it needs the bytes**, and lets 32 tasks be in
flight. It converts a latency problem into a throughput problem; it does not
make the copy disappear.

### LS budget (256 KB)

| Region | Bytes | Notes |
| --- | --- | --- |
| `tasks[32]` (DMA list of 8 per `mfc_get` → 4 KB) | 4 096 | 128-aligned |
| `out[2][448]` | 32 256 | double-buffered, one `mfc_put` per buffer |
| `in_pos` 7 168 + 96 | 7 264 | |
| `in_tc0` 3 584 + 96 | 3 680 | |
| `in_tc1` 3 584 + 96 | 3 680 | |
| `in_col` 1 792 + 96 | 1 888 | |
| `echo` (LS copy) + `bell` (LS copy) | 256 | |
| **total** | **51.9 KB (20 % of 256 KB)** | doubling the input buffers costs +15.75 KB |

`SPU_VTX_CHUNK_VERTS = 448` is not arbitrary: one `mfc_put` may move ≤16 KB,
and 448 × 36 = 16 128 B = 126 × 128 B keeps the put 128-aligned *and* a
multiple of 128 (peak DMA). The **PPE** decides the real chunk per draw
(`min(448, floor((16384 - 96) / max(stride)))`) and writes it into
`task.verts`; the SPU asserts `verts <= 448` and clamps.

---

## 3. Data flow

```
PPE                                        SPU                         RSX
───                                        ───                         ───
engine client arrays (mapped            
va_vertex.ptr   float3 stride 12/16     ── mfc_get (line-rounded, ─┐
va_texcoord[0]  float2 stride 8            ±96 B slop, tag per     │
va_texcoord[1]  float2 stride 8            buffer)                 │
va_color        u8x4 stride 4  or f4    ──────────────────────────► │  gather,
                                                                    │  interleave,
                                                                    │  pack color
XDR staging 32 × 16 128 B  ◄──────────────  mfc_put (≤16 KB, ───────┘  scale
(128-aligned, memalign)                     tag OUTPUT+n)
        │
        │  memcpy() immediately after tail >= n  (~0.10–0.13 ms/frame for 274 KB)
        ▼
RSX vertex ring, rsxMemalign(128, 32 MB) ─────────────────────────►  vertex fetch
        │
        ▼
ps3gl_submit() → rsxDrawVertexArray (unchanged, PPE)
```

Reads: `ps3gl.va_vertex`, `ps3gl.va_texcoord[0]`, `ps3gl.va_texcoord[1]`,
`ps3gl.va_color` — plus, for indexed draws, the caller's index array.
Absent attributes are `0` EAs and the firmware forces `u=v=0` / `imm_color`,
which matches the current code's `o->u0 = o->v0 = 0.0f` / `o->color =
ps3gl.imm.color`.

Writes: expanded `ps3gl_vertex_t` (36 B: pos 16, tc0 8, tc1 8, color 4, byte
layout identical to today) into an XDR staging slot, `SPU_VTX_OUT_SLOT` per
slot, `SPU_VTX_RING` slots (516 096 B, `memalign(128, …)` at init).

Copy: **the PPE still copies**, `out_slot → ring + chunk*36`, with `memcpy`.
Cost per frame at today's numbers: 274 KB staged but **read 274 KB + write
274 KB** = the ~0.10–0.13 ms in §0. If `v`/frame ever reaches ~150 k the copy
is ~2.6 ms and §8-M4 (bind the vertex stream from main memory,
`GCM_LOCATION_CELL`, over FlexIO) becomes the only viable variant.

---

## 4. Host-side state machine

```
                     ps3gl_spu_init()          (from ps3gl_init(), after ps3gl_vring_init)
                     ─────────────────
spu off ──fail────► PPE-only  ◄──────────────────────────┐
   │                                                    │ any init error
   │ sysSpuInitialize(1,0)                              │ (log the s32 code)
   │ sysSpuImageImport(blob, SPU_IMAGE_PROTECT)         │
   │ memalign(128, RING*128) + memalign(128, RING*16128)│
   │ sysSpuThreadGroupCreate(1, 100)                    │
   │ sysSpuThreadInitialize(arg0=&bell, arg1=&echo,     │
   │                        arg2=&setup)                │
   │ sysSpuThreadGroupStart                            │
   │ wait echo.state == RUNNING, ≤100 ms ────timeout────┘
   ▼
spu up ──── ps3gl_spu_expand(...) per draw ────┬── wait timeout / EXITED ──► spu_failed = 1
                                               │                             (PPE path for this
                                               │                              draw and forever)
                                               ▼
                                    ps3gl_spu_shutdown() at exit (bell.quit, state EXITED)
```

Per draw (inside `ps3gl_expand_client_arrays()`), with `head`/`tail` locals:

```
chunks = ceil(count / chunk_verts)
acked  = 0
for (k = 0; k < chunks; k++) {
    /* 1. room in the ring: never wrap over an unread task */
    while ((uint32_t)(head - tail_xdr) >= SPU_VTX_RING) {
        if (!wait_for(head - SPU_VTX_RING + 1)) goto fallback;   /* 100 ms */
        copy_acked();
    }
    /* 2. fill task[head & 31] — all state comes from the PPE, the SPU is stateless */
    fill_task(&ring[head & 31], k, ...);
    /* 3. publish: full sync (the engine's vertex buffers are cached), then the bell store */
    __asm__ volatile("sync" ::: "memory");
    bell->head = ++head;                       /* the store ends the SPU's getllar reservation */
    copy_ready();                              /* copy every task whose tail has passed */
}
while (acked < head) { wait_for(acked + 1); copy_acked(); }
return count;                                  /* caller calls ps3gl_submit() once */
```

`wait_for(n)`: if `(int32_t)(tail - n) >= 0` return at once (the common case);
otherwise spin ~2000 × `or 31,31,31`, then `sysUsleep(20)`, up to
`SPU_VTX_TIMEOUT_US = 100000`. Tick the wait time into
`ps3gl.stats.spu_wait_us`.

`copy_acked()`: `memcpy((uint8_t *)out + acked*chunk_verts*36, slot(acked),
bytes)`; `acked++`. This is the only place staging bytes are read on the PPE.

`sys_spu_*` failures never abort: every step logs `ACPS3-SPU init <step>
0x%08x` and returns to the PPE path, exactly like the halo port.

### Detecting a silent SPU death

Three independent signals, because a wedged SPE produces **no error anywhere**:

1. **The bounded wait.** `wait_for()` exceeding 100 ms ⇒ dead. This is the only
   detector that fires on a *hung* SPU.
2. **`echo.state`.** Polled every dispatch; `EXITED` while `head > tail` (and
   `bell.quit == 0`) means the SPU crashed or returned, not exited cleanly.
3. **`echo.tail` stops moving while `head` does not.** Cheap liveness check in
   the per-frame report: log `spu_stall_frames` when `head > tail` for the whole
   frame.

On any of them, `ps3gl_spu_fail(reason)`:

* read the SPU's **own** echo out of LS with
  `sysSpuThreadReadLocalStorage(thread, echo.ls_address + i*8, &w, 8)` (8 bytes
  at a time, like `vertices_fail()`), so the log names the phase it died in
  (`stage`) and not a stale XDR copy;
* `ACPS3-SPU FAIL reason=<r> head=%u tail=%u stage=%u tasks=%u wakes=%u
  timeouts=%u ls_read=0x%08x`;
* `sysSpuThreadGroupTerminate` → `sysSpuThreadGroupJoin` →
  `sysSpuThreadGroupDestroy` → `sysSpuImageClose` (all guarded, each result
  logged once);
* latch `ps3gl.spu.failed = 1` and `spu.up = 0` — **the SPU is never retried in
  this run** (a wedged MFC stays wedged; halo does the same);
* the current draw completes through the existing PPE loop
  (`ps3gl_expand_client_arrays` has both paths in one function, so the fallback
  is a `goto ppe_path`, not a second entry point);
* outstanding ring tasks are dropped (`head = tail = head`) and counted in
  `ps3gl.stats.spu_dropped`. Each one is a draw the caller will re-issue on the
  PPE path, so nothing is lost visually.

### PPE still does, unchanged

`ps3gl_vring_alloc*`, the 128 B carve alignment, segment fences, the
`PS3GL_MAX_BATCH_VERTS` clamp, display-list recording, `ps3gl_submit`,
`ps3gl_apply_*`, stats and traces. The SPU never sees a GL state word; the task
descriptor is the entire interface.

---

## 5. Integration points in `src/ps3gl/ps3gl_draw.c`

| Item | Stays on PPE | Moves to SPU |
| --- | --- | --- |
| `ps3gl_vring_alloc(count, &offset)` | yes — RSX memory, write-combined, 128 B self-align | — |
| range clamp `count > PS3GL_MAX_BATCH_VERTS` | yes | — |
| display-list record (`ps3gl.list.compiling`) | yes, untouched | — |
| `PS3GL_CS_VERTEX` / `PS3GL_CS_TEX*` / `PS3GL_CS_COLOR` bits | read here, encoded as `flags` | — |
| default strides (`stride > 0 ? stride : 8/4`, `vcount*4`) | yes — **resolve before filling the task**, so the SPU has no defaults | — |
| `ps3gl_rs_scale_rgb()` | yes; pass `overbright` bits, set `VF_COL_SCALE` only when ≠ 1.0 | — |
| `idx_limit` decision | yes (still the PPE's security control) | — |
| index bound check per element | — | **yes, same clamp** (`idx >= limit → 0`, `echo.faults++`); the PPE drops the draw if `faults` moved |
| gather / interleave / `w=1.0f` / `pack_color` / `scale_color` | — | yes |
| `memcpy` staging→ring | **yes** (§3) | — |
| `ps3gl_submit()`, command label | yes, untouched | — |

Shape of the change (M2):

```c
int ps3gl_expand_client_arrays(...)
{
    /* ... existing early-out and security validation ... */
    if (ps3gl.spu.up && count >= ps3gl.spu.min_verts) {
        int n = ps3gl_spu_expand(mode, count, type, indices, first, out, max_out);
        if (n > 0) { ps3gl.stats.spu_draws++; return n; }
        /* n < 0: SPU path declined or failed → fall through, PPE loop below */
    }
    /* existing scalar loop, byte-for-byte unchanged */
}
```

`ps3gl_spu_expand()` lives in the new `src/ps3gl/ps3gl_spu.c` and returns
`-1` for "not offloaded" or the vertex count. Nothing else in `ps3gl_draw.c`
moves; `draw_client_geometry()` is untouched (it already allocates the ring
slice before calling, which the SPU path needs).

New state (`ps3gl_state_t`, `ps3gl.h`):

```c
struct {
    int      up, failed;        /* thread alive / latched off             */
    uint32_t min_verts;         /* cfg: offload draws >= this many verts  */
    spu_vtx_task *ring;
    void    *staging;
    spu_vtx_bell *bell;         /* 128-aligned; lives next to the ring    */
    spu_vtx_echo *echo;
    uint32_t head, tail;        /* PPE's cached copies                    */
    uint32_t tasks, verts;      /* this frame                             */
    uint32_t wait_us;           /* this frame, ticks → µs                 */
} spu;
```

Per-frame report, one line per `ACST_PASS_EVERY` (300) frames, appended to the
existing `ps3gl` frame line **and** emitted standalone so it survives a
`report_wanted()` filter:

```
ACPS3-SPU n=300 tasks=... verts=... wait_us=... copy_us=... busy_us=...
          inwait_us=... wakes=... timeouts=... faults=... up=1 fails=0
```

---

## 6. Build integration

Files that change:

| File | Change |
| --- | --- |
| `src/ps3gl/spu/spu_vtx_shared.h` | **new** (§2) |
| `src/ps3gl/spu/spu_vtx.c` | **new** — SPU program |
| `src/ps3gl/ps3gl_spu.c` | **new** — PPE host side |
| `src/ps3gl/ps3gl_spu.h` | **new** — PPE-facing API |
| `src/ps3gl/ps3gl.h` | `ps3gl_state_t.spu`, prototypes, stats |
| `src/ps3gl/ps3gl_main.c` | `ps3gl_spu_init()` in `ps3gl_init()`, `shutdown` at exit, report line |
| `src/ps3gl/ps3gl_draw.c` | 6-line dispatch in `ps3gl_expand_client_arrays()` |
| `build/config-client.mk` | SPU tool vars, `SPU_OBJS`, `SPU_BLOB_O` in `ALL_OBJS` |
| `build/Makefile.ps3client` | the rules below |

`build/config-client.mk` additions:

```make
# --- SPU program: ps3gl vertex expansion (docs/spu-vertex-plan.md) ----------
SPU_BIN    ?= $(PS3DEV)/spu/bin
SPU_GCC    := $(SPU_BIN)/spu-gcc
BIN2S      ?= $(PS3DEV)/bin/bin2s
SPU_DIR    := $(SRC_DIR)/ps3gl/spu
SPU_ELF    := $(OBJ_DIR)/spu_vtx.elf
SPU_BLOB_S := $(OBJ_DIR)/spu_vtx_elf.s
SPU_BLOB_O := $(OBJ_DIR)/spu_vtx_elf.o
SPU_OBJS   := $(SPU_BLOB_O)
ALL_OBJS   += $(SPU_OBJS)          # after the existing ALL_OBJS line
```

`build/Makefile.ps3client` additions (kept explicit, like every other rule in
that file — it deliberately does not include `ppu_rules`):

```make
# ---------------------------------------------------------------------------
# SPU program. spu-gcc compiles a SPU ELF; bin2s turns it into a PPU assembly
# blob that the PPU assembler folds into .rodata; ps3gl_spu.c references
# `spu_vtx_elf[]` / `spu_vtx_elf_size`.
#
# NOT via $(PSL1GHT)/spu_rules: this makefile states every flag explicitly
# (header comment), and an spu_mfcio-only program needs no PSL1GHT SPU
# libraries. When spu_vtx.c starts calling spu_thread_exit()/
# spu_read_event_status(), mirror spu_rules' -L$(PSL1GHT)/spu/lib -lsputhread.
# ---------------------------------------------------------------------------
$(OBJ_DIR)/spu_vtx_spu.o: $(SPU_DIR)/spu_vtx.c $(SPU_DIR)/spu_vtx_shared.h
	@mkdir -p $(OBJ_DIR)
	$(SPU_GCC) -O2 -Wall -W -I$(SPU_DIR) -c -o $@ $<

$(SPU_ELF): $(OBJ_DIR)/spu_vtx_spu.o
	$(SPU_GCC) -O2 -Wl,--gc-sections -o $@ $<
	@$(PS3DEV)/spu/bin/spu-size $@ | tail -1        # must stay well under 256 KB

$(SPU_BLOB_S): $(SPU_ELF)
	$(BIN2S) -a 64 $< > $@
	@grep -E '\.(global|globl)' $@                   # symbols are spu_vtx_elf[_size]

$(SPU_BLOB_O): $(SPU_BLOB_S)
	$(PPU_GCC) -c -o $@ $<
```

Notes that matter:

* `-a 64` puts the blob on a 64-byte boundary; the ELF is only read by
  `sysSpuImageImport`, which copies it, so 16/32/64/128 all work — 64 matches
  the `bin2s` call in the PSL1GHT samples.
* `.s` is assembled by **ppu-gcc**, not spu-gcc: the blob is PPU data.
* Dependency: `$(OBJ_DIR)/ps3gl_spu.o` must depend on the blob object, or a
  blob-only change relinks nothing:
  `$(OBJ_DIR)/ps3gl_spu.o: $(SPU_BLOB_O)`.
* **`tools/tests/glshim_test.sh` compiles every `src/ps3gl/*.c` with
  `-DPS3GL_HOST_NULL` and links no assembly.** So `ps3gl_spu.c` must put
  <sys/spu.h>, <sys/event_queue.h>, the `extern const uint8_t spu_vtx_elf[]`
  reference and every LV2 call inside `#ifndef PS3GL_HOST_NULL`, and expose
  no-op `ps3gl_spu_init/expand/shutdown` on the host. This is a hard gate:
  the host test must still build and pass.
* TOC: two new symbols (`spu_vtx_elf`, `spu_vtx_elf_size`) in `.rodata`, one
  new TU. `verify-toc` (already a prerequisite of `elf`) is the check; if
  `.got` moves, `-mminimal-toc` is already global in `PPU_CFLAGS`.
* The ELF grows by the SPU image (~2–4 KB). `spu-objcopy -O binary` is *not*
  needed: `sysSpuImageImport` takes the ELF.

---

## 7. Milestones

### M0 — measurement gate (do this first; ~1 h, no SPU code)

Instrument `ps3gl_expand_client_arrays()` with `acps3_microseconds()` around
the loop, per frame, and print in the 300-frame report:

```
ACPS3-EXP n=300 verts=... us=... us_per_draw=... us_per_vert=...
```

*Decision rule:* if `us/frame < 500` (i.e. < 3 % of 17.4 ms), **stop at M2** and
spend the effort on draw merging instead (§9). If it is > 1500 µs the model in
§0 is wrong and M3 is worth writing. Everything else here is written so that M0
can be answered without it.

Also record, once: `verts/draw` distribution (histogram of `count` in 8 buckets)
— it decides `spu.min_verts` and predicts the task count in M2.

### M1 — "SPU hello" (one job, byte-exact echo)

Scope: `spu_vtx_shared.h`, `spu_vtx.c` with **only** the echo path, `ps3gl_spu.c`
with init/dispatch/wait/fail/shutdown, Makefile rules, and a self-test called
from `ps3gl_init()` behind `-DPS3GL_SPU_SELFTEST=1`:

1. start the thread, wait for `echo.state == RUNNING`;
2. allocate two `memalign(128, 16384+128)` buffers of pseudo-random bytes
   (a fixed LCG, plus deliberately **odd-aligned** source start offsets 0, 1, 3,
   7, 15 to exercise the line-rounded `fetch_start` + slop path);
3. dispatch 3 tasks of 448, 7 and 1 vertices through the ring, each with
   `pos_ea/tc0_ea/tc1_ea/col_ea` pointing into the test buffers and `out_ea`
   into the staging slots;
4. wait, then `memcmp` the staging against a **PPE-side reference expansion in
   this file** — a copy of the current loop, in the test only;
5. log one line and nothing else:
   `ACPS3-SPU hello tasks=3 verts=456 bytes=16416 mismatches=0 ticks=...`
   plus, on any mismatch, the first differing byte offset and both values;
6. `bell.quit`, wait for `EXITED`, terminate.

Gates for M1 (all must pass before M2 is written):

* `make -f build/Makefile.ps3client elf` → `TOC OK`, `.got < 0x10000`, 0
  `long_branch` stubs;
* `ppu-nm build/out/ps3client/ac_client.elf | grep spu_vtx_elf` finds the blob;
* `sh tools/tests/glshim_test.sh` still passes (host build unaffected);
* boot on **hardware**: `ACPS3-SPU hello … mismatches=0`, and the game still
  renders (SPU path off by default);
* boot on **RPCS3**: same log line, or — if RPCS3 declines the SPU thread —
  `ACPS3-SPU init …` with a code and the game still playable. A RPCS3 pass is
  *not* a gate; a hardware pass is.
* `wait_us` and `busy_us` for the 456-vertex job are logged (they are the first
  real numbers for §9).

### M2 — single-batch offload behind a switch

* Real `spu_vtx_task` expansion in `spu_vtx.c` (gather by stride, u8x4 and
  float4 colour, `pack_color`, `scale_color` replication, indexed gather with
  `idx_limit` clamp, chunking).
* `ps3gl_spu_expand()` + the 6-line dispatch in `ps3gl_expand_client_arrays()`,
  selected by `ps3gl.spu.min_verts`, default **1024** (i.e. effectively off for
  AC's 6-vert draws) so the default build is byte-identical to today.
* Switch: an environment variable read once at init
  (`PS3GL_SPU_MIN_VERTS`, default 1024; `0` = offload everything,
  `-1` = disable) — `getenv` is fine here, it is init-time, and it avoids
  touching AC's cvar plumbing. Log the chosen value.
* Correctness gate: same map, same camera; `ps3gl` frame line's `verts`,
  `batches`, `max_batch` unchanged; a `ps3gl` screenshot (`src/ps3shot.c`) or
  the host `render_smoke.sh` PNG is **bit-identical to the SPU-off build**
  (run the SPU path via the self-test's reference comparison at real draw
  parameters, then the visual diff as a second check).
* Performance gate: `ACPS3-SPU` line plus `ACPS3-PASS`. **If `frame` does not
  improve, the offload is a loss and M3 is cancelled.**

### M3 — whole-frame pipelining (only if M0 and M2 justify it)

* Ring depth exploited: dispatch draw *N+1*'s tasks before copying draw *N*'s
  last chunk, so the copy of *N* overlaps the expansion of *N+1*. Requires a
  second staging bank (**+516 KB XDR**) and a `spu.submit_pending` list so
  `copy_acked()` runs against the right draw.
* `head`/`tail` per frame instead of per draw; the per-draw wait disappears in
  the common case (`wait_us → ~0`), and the cost model becomes: **expansion
  fully hidden, copies fully exposed** (~0.10–0.13 ms). That is the best case
  this architecture can reach, and it is the number to compare against M0's
  measured expansion cost.
* Statistics: `busy_us` (SPU) vs `copy_us` (PPE) per frame; they should sum to
  the M0 `ACPS3-EXP` savings or the design is wrong.
* Cancellation criterion, stated up front: if `copy_us + wait_us >= M0_us`, the
  SPU path is deleted (kept on a branch), exactly as Mayo's was.

---

## 8. Errors, edge cases and the rejected variants

| Case | Handling |
| --- | --- |
| count > `SPU_VTX_CHUNK_VERTS` | PPE splits into chunks, contiguous ring slices, **one** `ps3gl_submit()` at the end |
| stride too large for one chunk | PPE shrinks the chunk: `min(448, (16384-96)/max_stride)` |
| `pos_size == 2` | `VF_POS_Z` clear → `z = 0.0f` (matches `vcount > 2 ?`) |
| no colour array | `imm_color` = `ps3gl.imm.color`, after `scale_color` on the PPE |
| float colour array | `VF_COL_FLOAT`; replicate `(uint32_t)(c*255+0.5f)` + clamp exactly |
| overbright `scale` | passed as float bits; `VF_COL_SCALE` only when `scale` ∉ (0.999, 1.001) — that replicates `ps3gl_scale_color`'s early-out *and* its truncating multiply, so output is byte-identical |
| index ≥ `idx_limit` | SPU clamps to 0 and `echo.faults++`; PPE drops the draw → the security property of `ps3gl_draw.c:397` is preserved (no OOB read ever happens) |
| ring full mid-draw | bounded wait for the oldest task; on timeout → `spu_fail` → PPE path |
| SPU wedged | §4 |
| `count < min_verts` | PPE path, unchanged |
| `PS3GL_HOST_NULL` | all LV2 + blob references compiled out (§6) |

Rejected variants, with the evidence:

* **One mailbox job per draw** (Mayo's `ps3gl_spu.c`): measured dead end,
  §1.1(1). 1268 draws × ~1–3 µs = 1.3–3.8 ms/frame of pure round trip.
* **Per-attribute `memcpy` into the ring** (Mayo's Stage A, deinterleaved
  streams): writes to VRAM through the write-combine buffers; "splitting the
  vertex interleave loop (WC thrash)" is on Mayo's dead-end list. Only valid
  for an XDR ring.
* **SPU writes the ring directly**: impossible — `rsxMemalign` memory is RSX
  local and MFC cannot reach it (§1.1(2)).
* **Deferred copy at end of frame**: races the RSX vertex fetch — the vertices
  must be in the ring *before* `rsxDrawVertexArray` is emitted.

### M4 (variant, not this plan) — the only design where an SPE really pays

Bind the vertex stream from **main memory** (`GCM_LOCATION_CELL`, an RSX-mapped
1 MB-aligned region via `rsxInit`'s host buffer or `gcmMapMainMemory`) and let
the SPU write expansion output straight into the rotating buffer that is bound —
**zero PPE copy**. Then the saved expansion time is real and the only added cost
is the FlexIO vertex fetch (RSX reading XDR, ~15–20 GB/s theoretical, slower per
fetch). This is Mayo's Stage B and requires N ≥ 4 rotating buffers plus the
existing per-frame segment fence. It is a renderer-architecture change, not an
SPU task, and it is out of scope here.

---

## 9. Expected saving, and what would falsify it

**Numbers (§0 model, to be replaced by M0):**

| | PPE today | with one SPU (M3 best case) |
| --- | --- | --- |
| gather + interleave + pack + scale | 0.09–0.24 ms | ~0 (hidden behind the copy) |
| copy staging → ring (PPE) | — | 0.10–0.13 ms |
| per-task MFC + bell/echo (17 tasks if batched at 448 verts; 1268 if per draw) | — | 0.05–0.10 ms (17) … 1.5 ms+ (1268) |
| **net** | — | **−0.05 … +0.05 ms** |

So: **expect no measurable gain; best case +0.1 ms (0.6 %), worst case a
regression of the same order.** At 7623 vertices/frame no correct SPU design can
do better, because the offload does not remove the copy and the copy costs what
the loop costs.

**What would falsify the estimate — and what to do about each:**

1. **M0 shows `ACPS3-EXP` ≫ 500 µs/frame.** Then the loop costs far more than
   40 cycles/vertex (LHS stalls, or an unexpected float path in `va_color`) and
   the offload is worth M3. *This is the only result that justifies continuing.*
2. **`verts/draw` is much larger than 6 for the `strips` pass.** Re-bucket the
   histogram: if the strips pass alone is, say, 500 draws × 15 verts, per-draw
   task overhead is affordable. **Falsifies "too fine-grained to offload".**
3. **A well-batched SPU path measures `copy_us + wait_us < 0.5 × M0_us`** on
   hardware (via `ACPS3-SPU`). Then the copy is cheaper than estimated (write-
   combine buffers are doing better than 4 GB/s) and M3 pays.
4. **The reverse falsification, which is the likely one:** `ACPS3-SPU` shows
   `wait_us` ≥ `M0_us` at 6-vert draws, or `frame` in `ACPS3-PASS` is unchanged
   or worse on the same map and camera. Then the plan is over: keep the M1
   infrastructure, delete the M2 dispatch path, and spend the effort where the
   profile points (draw merging — the `ps3gl_main.c:1185` comment's "call-bound"
   regime — and the `strips` pass's state churn).

Also: any of these *independently* invalidates the whole thing and should be
checked before M3: fewer than ~64 vertices per offloaded draw on average;
`PS3GL_VRING` moved to main memory (then use M4 instead of a copy); or
`rsxMemalign`'s ring replaced by a mapped XDR region (§8 M4).

---

## 10. Risks

| # | Risk | Likelihood | Impact | Mitigation |
| --- | --- | --- | --- | --- |
| R1 | **It is a wash or a regression** (§9). The offload moves ~0.1 ms and adds ~0.1 ms of copy | **high** | the whole milestone is void | M0 before any SPU code; M2 has an explicit "cancel M3" criterion; SPU off by default (`min_verts=1024`) |
| R2 | **Per-task overhead with 6-vertex draws**: 1268 tasks × (4 `mfc_get` + 1 `mfc_put` + 1 `mfc_putf` + bell poll) ≈ 1.5 ms+ of MFC issue and latency | **high** if `min_verts` is left low | turns strips into a stall | `min_verts` gate, `echo.in_wait_ticks`, task-count in `ACPS3-SPU`; halo's answer is the same: only large tasks go to the SPU |
| R3 | **The ring is still written by the PPE**, so the dominant per-frame traffic (274 KB into VRAM, write-combined) is unchanged — and `memcpy` of 274 KB may itself be ~0.1 ms | certain | caps the win at 0 | stated in §0; M4 is the only structural fix |
| R4 | **LS is 256 KB** and the task ring + double-buffered input/output eats 52 KB before any cleverness; a `SPU_VTX_CHUNK_VERTS` raised past 448 breaks the 16 KB `mfc_put` rule and the SPU dies **silently** (Mayo's exact fault) | medium | hangs/lost geometry | static asserts in the shared header; `spu-size` in the build; every DMA size a compile-time constant; `echo.stage` names the phase on failure |
| R5 | **MFC alignment**: `EA & 15` must equal `LS & 15`; client arrays are engine pointers with no alignment contract (`va_vertex.stride` may be 12) | high if naively done | silent wedge | halo's `fetch_start` (round EA down to 16, DMA `[first, end)`, add `SPU_VTX_IN_SLOP`, read at `buf + (ea & 15)`); M1 tests offsets 0/1/3/7/15 |
| R6 | **Coherency**: the engine writes vertex buffers, then the ring is dispatched; a stale MFC read draws garbage | medium | visual corruption that looks like a rasteriser bug | full `sync` before the bell store (not just `lwsync`); M1/M2 compare against a PPE reference; if it still bites, `dcbf` the touched ranges and measure the cost before accepting it |
| R7 | **RPCS3 cannot validate it.** RPCS3 emulates SPUs (retail games need them) but its DMA/SPU **timing is not representative**, and `sysSpuThreadReadLocalStorage` may be stubbed. `docs/rpcs3-testing.md` says nothing about SPU — this is unverified until tried | medium | no cheap iteration loop | RPCS3 is used **only** for M1's functional byte-exactness and for "the game still boots with the SPU path on"; a refusal is fail-soft (PPE path) and is logged, not fatal. Every performance number comes from hardware (skill §9: never profile on RPCS3). The cheap hardware loop is the existing UDP log + `ACPS3-SPU`; the SPU has no debugger, so `echo.stage` + `ls_address` post-mortem is the whole diagnostic story |
| R8 | **TOC / build**: a new TU + two `.rodata` symbols; the host `glshim_test` compiles `ps3gl_spu.c` | low | boot hang or a broken host test | `verify-toc` already gates `elf`; `#ifndef PS3GL_HOST_NULL` around every LV2 include and the blob reference; run `sh tools/tests/glshim_test.sh` in the gate |
| R9 | **Concurrent edit of `src/ps3gl`** by another agent (today's session): `ps3gl.h`/`ps3gl_main.c` are already dirty | high | merge conflicts in the hottest files | the SPU path touches `ps3gl_draw.c` in one place; `ps3gl_state_t.spu` is one appended struct field; land M1 first (new files only, no shared edits) |

---

## 11. One-page summary

1. Copy halo's design, not Mayo's: **task ring + bell/echo in main memory**, no
   mailbox, no event queue on the vertex path.
2. The SPU is **stateless**: every GL-derived value is resolved on the PPE into
   a 128-byte `spu_vtx_task`.
3. One task = ≤448 vertices (16 128 B out, one `mfc_put`), double-buffered in
   LS, 32 slots in XDR (516 KB staging + 4 KB descriptors).
4. PPE: `ps3gl_vring_alloc` → fill task → `sync` → `bell.head++` → bounded wait
   on `echo.tail` → `memcpy` slot→ring → `ps3gl_submit` (unchanged).
5. `tail` is published **behind** the task's output (`mfc_putf`), so the PPE can
   never see a tail whose bytes are not in memory.
6. Dead SPU = 100 ms wait timeout, or `echo.state == EXITED`, or a tail that
   stops moving; diagnosed by reading the SPU's **own** LS echo
   (`sysSpuThreadReadLocalStorage`) which names the phase, then latch the SPU
   off for the run and finish on the PPE.
7. Build: `spu-gcc -O2 -c` → `spu-gcc -O2 -o spu_vtx.elf` → `bin2s -a 64` →
   `ppu-gcc -c` → into `ALL_OBJS`; explicit rules in `Makefile.ps3client` +
   `config-client.mk`, no `ppu_rules`; `ps3gl_spu.c` compiles to nothing under
   `PS3GL_HOST_NULL`.
8. M1 "hello" (byte-exact, odd alignments, `ACPS3-SPU hello … mismatches=0`,
   TOC/host gates), M2 single-draw offload behind `PS3GL_SPU_MIN_VERTS`
   (default off), M3 whole-frame pipelining — **only** if M0/M2 justify it.
9. Expected: **−0.05 … +0.05 ms/frame** today (0.0–0.6 %), because the PPE
   still copies 274 KB into RSX memory and that copy costs what the loop costs.
   Falsified by M0 showing >500 µs of expansion, or by per-draw vertex counts
   far above 6.
10. The only design that would really pay is M4: bind vertex data from main
    memory (`GCM_LOCATION_CELL`) so the SPU's output *is* the vertex stream and
    no copy exists — a renderer-architecture change, deliberately out of scope.
