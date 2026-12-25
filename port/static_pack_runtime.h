/* Included after the static-list lifetime, guard and model-matrix helpers. */
/* b575: the rasters the static pack refused for alpha (sp_why 15) a window: texture name, size, swizzled, alpha range, geometry */
typedef struct { const Raster *r; char name[24]; int w, h, d, swz, amin, amax, nv, group, want, gen; unsigned count; } Sp15;
static Sp15 sp15[4];
#include "static_pack.h"
/* b451 p4_static_pack: static geometry prepared on the PC (tools/psp_static_pack.py -> p4static.bin), drawn from its
   own GE templates instead of a list recorded on the PSP.
   b530: p4static.bin v2 holds one group a disc file. When the game opens a file (files.c ADXF_Open, any thread) its
   path hash is queued; the drawing thread reads that file's group in one read into one arena block, checks and
   relocates every entry once there, and binds geometry to the loaded groups by the content key. b451 read each
   geometry at its first draw instead (open, seek, read; PPSSPP stress run, field 63: a 6.6 s first frame).
   A group stays while it is drawn. It goes before a movie (queued again for after it) and, least recently drawn
   first, when the arena has no room for a new one. With no usable p4static.bin the PSP makes the entries itself and
   keeps them on the memory stick (static_build.h).
   b532: off by default again. PSP, Heaven at the save-3 spot (b531, hitch log off): pack on 50 ms frames (cpu 36.4 ms,
   GE wait 13.7 ms), off 33.7 ms (cpu 29.0) = 30 FPS; b481-b529 30 FPS. The 16x16 scissor test brought the pack arm to
   33.6 ms with cpu 22 ms: the loss is GE time, not CPU (docs/static_pack_ge.md). The setting takes effect at the
   next field load.
   b533-b534: the cause was the entries' index buffers (the GE's scattered vertex reads); P4ST v3 entries are flat
   with 5650 colour. PSP, Heaven, full v3 pack: GE 24.5 ms a frame (off 24.4), 33.6 ms frames, picture the same. On
   again by default (b534). */
int p4_static_pack = 1;
#ifdef P4_HW_PROFILE
int p4_static_pack_check = 0;
#else
#define p4_static_pack_check 0
#endif
/* 1: b451 rule, a world box reaching the near plane goes to the CPU clip; 0: the GE clips it (ICO). b454: 1 again,
   0 showed bright cloud bands on the PSP (b453 Heaven bridge: 65 ms vs 79 ms, both far above the 40 ms base) */
int p4_static_near = 1;
#ifdef P4_HW_PROFILE
/* b760 diagnostic (docs/flat_render.md): 1 = world packets are not drawn, their atomics take the static lists and the
   guard path as with a pack built without them; the field-geometry world-pack A/B in one boot (reload the floor) */
int p4_exp_no_world = 0;
#else
#define p4_exp_no_world 0
#endif
/* SG_IDLE: frames a group must go undrawn before it may be freed for room; past the GE's lag (lists run at most two
   frames late), so its block goes at once. ponytail: an evicted group comes back only when the game opens its file
   again; its geometry meanwhile takes the static lists. A key -> group index would bring it back if that shows. */
enum { SG_SLOTS = 64, SG_QUEUE = 64, SG_IDLE = 8 };
typedef struct { unsigned path, part, bytes, count, used; char *block; int loading;
                 unsigned vram, vram_bytes; unsigned char vlive, vram_bad, vram_full; /* b601 vram_pool.h */
                 unsigned char field; /* b766: requested as a field pack part (p4_group_scene) */
                 unsigned req; /* b768: frame the game last opened its file (p4_group_scene) */
                 struct SgChunk *chunk; unsigned nchunk; /* b815: packets in these blocks; block holds the rows only */
                 unsigned pins; /* b816 rw_slim.h: slim geometries whose arrays only its packets hold */ } StaticGroupSlot; /* part 0: the PC pack; n + 1: made here, part n; loading: b535 read in flight (block 0 until it is in) */
/* b815 p4_group_chunk_kb: a group bigger than this is read into blocks of about this size (whole packets each) and a
   small block for its rows, not into one block: the arena had the room but not in one piece (s814 PSP, all-field pack,
   field 6 1: 3.4 MB free, largest free block 785 KB against a 1.9 MB group; one refusal on a reload). The rows' packet
   offsets are made relative to the rows block, so every reader still finds a packet at block + offset. Such a group
   gets no eDRAM copy (p4_vram_pool) and no quarantine fill. 0: one block a group, as b814. */
int p4_group_chunk_kb = 256;
typedef struct SgChunk { char *p; unsigned from, bytes; } SgChunk;
enum { SG_CHUNK_MAX = 64 };
static unsigned sg_chunked, sg_chunk_blocks, sg_chunk_live;
static P4StaticGroup *sg_table; /* the pack's group rows, sorted by path hash */
static unsigned sg_rows;
static StaticGroupSlot sg[SG_SLOTS];
static volatile unsigned sg_queue[SG_QUEUE], sg_head, sg_tail;
static volatile unsigned char sg_qfield[SG_QUEUE];
static unsigned sg_generation = 1; /* a group came: geometry without an entry looks again */
static unsigned sg_loads, sg_load_bytes, sg_load_us, sg_freed, sg_refused, sg_live_bytes;
static unsigned static_pack_hits, static_pack_misses, static_pack_bad, static_pack_checks, static_pack_diffs;
static unsigned static_pack_s8, static_pack_s16;
static unsigned static_world_out, static_world_calls, static_world_clips, static_world_words;
static int static_pack_tried;
typedef struct {
    const Geometry *g;
    const void *vertices, *uv, *prelit, *normals, *mesh;
    unsigned flags, mesh_flags, serial, count, meshes, gen;
    uint32_t key[2];
    const P4StaticHeader *h; /* the entry: in group `group`'s block, or (group >= SG_SLOTS) one made here; 0: none */
    int group, alpha[2];
    unsigned char want; /* no entry, none refused: static_build makes one */
    unsigned char slim_tried; /* b817 rw_slim.h gs_try: looked at once */
} StaticPackRef;
#include "rw_slim.h" /* b816 p4_rw_slim */

/* b531: a recorded pack draw's CALLs point into its packet: it goes with the binding (buried: the GE may be late) */
static int static_pack_drop_why = 2;
static unsigned static_pack_list_drops[3]; /* by the binding or another packet, before a new recording, the rest */
/* b556 p4_world_keep 1: a world packet crossing the guard band draws the same state and material words every frame;
   only its per-mesh run lists (static_world_lists) change with the camera. Its words are recorded once (as b531 records
   a whole pack draw: from the camera on, less the model matrix, which is sent each frame), in three copies (frame % 3:
   the GE may still run an earlier frame's), and each frame only every mesh's BASE + CALL pair is patched to that
   frame's run list (a mesh without runs: a shared RET). The GE's two CALL levels hold: frame list -> copy -> run list.
   Kept under the whole path's keys (state, bits, materials, lights, camera, rasters); an entry drawn twice in a frame
   takes the plain path the second time. 0: every frame as b553. */
int p4_world_keep = 1; /* b558: on (PSP b557, tank battle F240: 49.00 -> 48.17 ms, picture the same) */
typedef struct {
    const void *h, *g, *normals, *camera;
    unsigned *copy[3];
    int words, bytes;
    short at[64]; /* each run-list CALL: the index of its BASE word (a mesh may CALL twice: the GS alpha passes) */
    unsigned char mesh[64];
    int patches;
    unsigned state, bits, materials, light, draws, frame;
    StaticList k; /* raster keys only (sl_tex_keep / sl_tex_same) */
    /* b811 p4_world_fast: armed by a replay whose run lists came from world still (sp_fast_key: world direct's camera key) */
    const void *fws;
    unsigned farm, fcam, fepoch, fdelta, fopts;
    unsigned tepoch; /* b815: texture_epoch when k.texgen was last confirmed (wk_tex_same) */
    unsigned barm, bcam; /* b843 p4_world_batch: the words were confirmed by a full replay; the camera key of the last draw */
    SlUv *uv; /* b852 p4_uv_list: the copies' UV words, written at each replay */
    SlLive *live; /* b895 */
} WorldKeep;
/* b852: this frame's UV words into a world keep copy (cached; the caller writes the copy back) */
static void wk_uv(const WorldKeep *x, unsigned *c)
{
    for (int j = 0; x->uv && j < x->uv->n; j++) {
        unsigned *w = c + x->uv->mesh[j].at, o2 = w[2], o3 = w[3];
        sl_uv_write(w, &x->uv->mesh[j]);
        sl_uv_moved += w[2] != o2 || w[3] != o3, sl_uv_keeps++;
    }
}
/* b852: the UV sites of a recorded packet's words (pack list or world keep); 0 none or refused */
static SlUv *sp_uv_take(unsigned *list, int n, int *bad)
{
    SlUv *u = sl_uv_on && sl_uv_n ? sl_uv_take(list, n) : 0;
    *bad = !u && sl_uv_on && sl_uv_n;
    return u;
}
/* b811 p4_world_fast 1: a WD_PACK entry (world packet crossing the guard band, world direct) whose last draw replayed its
   world keep copy with world still lists, while world direct's camera key, the model matrix (checked by world direct)
   and every kept list stay the same: the copy is replayed straight from world_direct.h (static_pack_fast), without
   static_pack_try's group service, binding, material checks, guard matrix, box verdict, still key compare and state
   keys (s811 Junes all-field pack: 31 packets a frame, ~90 us each in static_pack_try). Nothing new is held: the same
   copies and still lists, patched by frame % 3 as before (words written only when they differ). Any still or keep
   drop or store bumps ws_epoch: every armed entry takes the full path once. 0: as b808. */
/* b815: on by default (s811 PSP: Junes CPU -1.6 ms, Heaven -0.5..-0.9 ms, moving neutral, 0 misses, no new memory).
   b815 also takes the render-state and bit keys from world direct's pass (computed once a pass, not once a packet), the
   textures from the changed-raster ring (as world direct's own entries), and leaves the material key to world direct's
   1-in-32-frames recheck (as its recorded-CALL entries); world direct queues the replay with its deferred entries
   instead of flushing them before it. */
int p4_world_fast = 1;
static unsigned sp_fast_key; /* world_direct.h: wd_camkey around its WD_PACK static_pack_try; 0: no arming */
/* b843 p4_world_batch 1: while the camera moves, every WD_PACK entry flushed world direct's queue and ran static_pack_try
   in place: decision, emission, run classification and key code evicted each other once a packet (s819: 3.8 ms a frame).
   An entry whose kept words are still valid is queued instead, and wd_flush works in phases: first the run lists of
   every queued packet (static_pack_batch_lists), then all emission in the game's order. Only when the camera key differs
   from the entry's last draw: a still view takes the full path, which makes the still lists. 0: as b842. */
int p4_world_batch = 1;
static unsigned wk_batch, wk_batch_body;
static unsigned ws_epoch = 1, wk_fast, wk_fast_miss;
static unsigned wk_hits, wk_records, wk_refused, wk_second, wk_waits;
static unsigned wk_ret[32][4] __attribute__((aligned(16))); /* a RET per mesh: its CALLs stay told apart */
static void wk_ret_init(void)
{
    if (wk_ret[0][0])
        return;
    for (int i = 0; i < 32; i++)
        wk_ret[i][0] = 0x0Bu << 24;
    sceKernelDcacheWritebackRange(wk_ret, sizeof wk_ret);
}
#ifdef P4_HW_PROFILE
extern int p4_still_why;
static unsigned sy_epoch[3]; /* b819 p4_still_why, below */
#endif
static void wk_drop(StaticList *e)
{
    WorldKeep *x = e->wkeep;
    if (!x)
        return;
    ws_epoch++;
#ifdef P4_HW_PROFILE
    sy_epoch[2] += p4_still_why != 0;
#endif
    for (int i = 0; i < 3; i++)
        sl_bury(x->copy[i]); /* the GE may still read them for a few frames */
    free(x->uv);
    free(x->live);
    free(x->k.tex);
    sl_bytes -= x->bytes * 3 + sizeof *x;
    free(x);
    e->wkeep = 0;
}
static void static_pack_list_drop(StaticList *e)
{
    if (!e->pack)
        return;
    static_pack_list_drops[static_pack_drop_why]++;
    if (e->uvp)
        sl_uv_unreg(e); /* b852 */
    free(e->live), e->live = 0;
    sl_bytes -= e->bytes;
    sl_bury(e->list);
    free(e->tex), e->tex = 0, e->ntex = 0;
    e->list = 0, e->words = e->bytes = e->draws = 0, e->q_scale = 0, e->pack = 0;
}
/* b752 p4_world_still 1 (perf-direct-render, off until measured): a world packet crossing the guard band rebuilds
   its per-mesh run lists (static_world_lists: run boxes, codes, CPU cuts) every frame, also while nothing moves.
   PSP b751 + Heaven-as-world-packets pack (s752, profiled): Heaven standing 10.4 M cycles a frame with the old pack
   (its local entries were one recorded CALL each) against 12.5 M with world packets (wdir 0.96 -> 2.50 M, wemit
   0.41 -> 1.50 M), while running sideways they win (17.6 -> 14.9 M). Here a view seen two frames running (projection =
   camera x model, near, eDRAM delta, target size and the world switches, compared word for word, no hash) keeps a
   copy of that frame's run lists and cut vertices (VADDRs into the frame's vertex pool relocated into the copy);
   while the view stays the same the copy's lists are used and nothing is classified. A new view: computed as before,
   the old copy is buried (the GE reads it up to two frames late). 0: every frame as b751.
   b754: N = a copy is made once the view has been the same N frames after the first (1 = b752; 2 default: b753
   PSP, running sideways made 115-386 copies per 256 frames for 12-248 hits, heap churn for nothing). No copy is made
   within 300 frames of an arena or heap refusal (issue #42 kind of pressure); kept copies stay (a few KB) and go with
   their entry (static_pack_drop: group freed, pressure flush, field load). p4_world_still_check 1: on a hit the lists
   are computed as well, compared word for word (cut vertex addresses by offset, cut vertex bytes by memcmp) and the
   computed ones drawn. */
int p4_world_still = 2;
#ifdef P4_HW_PROFILE
int p4_world_still_check = 0, p4_world_still_gate_test = 0;
#else
#define p4_world_still_check 0
#define p4_world_still_gate_test 0
#endif
extern unsigned p4_heap_short_total, p4_arena_fail_total;
extern int p4_world_inplace, p4_world_raw, p4_world_codes, p4_world_box_vfpu, p4_world_raw_vfpu; /* static_world.h */
static unsigned static_world_delta;
typedef struct {
    float m[16], near;
    unsigned delta, tw, th, opts;
} WsKey;
/* the run boxes' and codes' screen planes (static_world.h): 1.001 w */
static const float sw_sx = 1.001f, sw_sy = 1.001f;
typedef struct {
    unsigned magic; /* b755: WS_MAGIC while alive */
    const void *h;
    WsKey key, prev;
    int has_prev, run;
    unsigned bytes, vat, vbytes;
    char *block;
    const unsigned *list[32];
} WorldStill;
static unsigned ws_hits, ws_stores, ws_misses, ws_refused, ws_held_bytes, ws_peak, ws_entries, ws_gated, ws_checks, ws_diffs;
static unsigned ws_short_seen, ws_short_at, ws_diff_logged, ws_acct_bad;
#ifdef P4_HW_PROFILE
/* b819 p4_still_why (diagnostic): why world packets miss their fast replay and world still lists, per 256 frames.
   fast: the first failing condition of static_pack_fast_ok (1 epoch, 2 camera key, 3 still copy, 4 still dead, 5 header
   or geometry, 6 normals, 7 camera, 8 second draw, 9 eDRAM delta, 10 options, 11 switches, 12 render target, 13 group
   queue, 14 group retry, 15 locked, 16 pack switches, 17 state, 18 bits, 19 textures). still: a miss against the last
   frame's key (0 first, 1 same view, 2 matrix, 3 near, 4 eDRAM delta, 5 target size, 6 options); the matrix's largest
   element change in decades (<1e-6 .. >=1). Epoch bumps by cause (0 still drop, 1 still store, 2 keep). Camera key
   changes per pass; moved = world direct entries whose frame matrix changed, by decade, and the top geometries. */
int p4_still_why = 0;
static unsigned sy_fast[20], sy_ws[7], sy_dec[8], sy_epoch[3], sy_cam, sy_camlast, sy_mv[8];
static const void *sy_mvg[4];
static unsigned sy_mvn[4];
static int sy_decade(float d)
{
    int b = 0;
    for (float t = 1e-6f; b < 7 && d >= t; t *= 10.0f)
        b++;
    return b;
}
static float sy_maxdiff(const float *a, const float *b, int n)
{
    float m = 0;
    for (int i = 0; i < n; i++) {
        float d = a[i] - b[i];
        if (d < 0) d = -d;
        if (d > m) m = d;
    }
    return m;
}
static void sy_moved(const void *g, const float *a, const float *b)
{
    if (!p4_still_why)
        return;
    float m = 0;
    for (int i = 0; i < 16; i++)
        if ((i & 3) != 3) { /* RwMatrix: flags and pads in the w column */
            float d = sy_maxdiff(a + i, b + i, 1);
            m = d > m ? d : m;
        }
    sy_mv[sy_decade(m)]++;
    for (int i = 0; i < 4; i++)
        if (sy_mvg[i] == g || !sy_mvg[i]) {
            sy_mvg[i] = g, sy_mvn[i]++;
            return;
        }
}
#define SY(x) (p4_still_why ? (void)(x) : (void)0)
#else
#define SY(x) ((void)0)
#define sy_moved(g, a, b) ((void)0)
#endif
enum { WS_MAGIC = 0x57535431 };
/* b755: s754 showed the held bytes below zero (peak 0xFFFFFFE0): every subtraction checked. b756: the cause was the name;
   skin.h has its own static ws_bytes (weight-split stats, zeroed every 256 frames) and both tentative definitions were one
   object in rwsky.c's translation unit. Renamed ws_held_bytes. */
static void ws_sub(WorldStill *w, int where)
{
    if (w->magic != WS_MAGIC || ws_held_bytes < w->bytes) {
        if (ws_acct_bad++ < 4)
            p4_log("world still accounting %d: w %p magic %08x bytes %u held %u entries %u frame %u\n", where, w, w->magic, w->bytes, ws_held_bytes,
                   ws_entries, cache_frame);
        ws_held_bytes = ws_held_bytes < w->bytes ? 0 : ws_held_bytes - w->bytes;
    } else
        ws_held_bytes -= w->bytes;
}
/* 1: an arena block or a heap request was refused in the last 300 frames: no new copies */
static int ws_pressure(void)
{
    unsigned t = p4_heap_short_total + p4_arena_fail_total + p4_world_still_gate_test; /* b755 test poke: as a refusal */
    if (t != ws_short_seen)
        ws_short_seen = t, ws_short_at = cache_frame;
    return t && cache_frame - ws_short_at < 300;
}
static void ws_drop(StaticList *e)
{
    WorldStill *w = e->wstill;
    if (!w)
        return;
    ws_epoch++;
    SY(sy_epoch[0]++);
    sl_bury(w->block); /* the GE may still read it */
    sl_bytes -= w->bytes + sizeof *w;
    ws_sub(w, 1);
    ws_entries--;
    w->magic = 0;
    free(w);
    e->wstill = 0;
}
static unsigned ws_opts(void)
{
    return p4_static_near | p4_world_raw << 2 | p4_world_codes << 4 | p4_world_box_vfpu << 8 | (p4_static_pack & 3) << 10 |
           p4_world_raw_vfpu << 12;
}
static void ws_key(WsKey *k, Mat4 projection, float near)
{
    memcpy(k->m, projection, sizeof k->m);
    k->near = near, k->delta = static_world_delta, k->tw = target_w, k->th = target_h;
    k->opts = ws_opts();
}
/* the same view: a kept list depends on the view through its classification (b820-b821 kept lists across close views:
   p4_world_still_tol, removed, no gain on the PSP) */
static int ws_same(const WsKey *a, const WsKey *b)
{
    return !memcmp(a->m, b->m, sizeof a->m) && a->near == b->near && a->delta == b->delta && a->tw == b->tw && a->th == b->th &&
           a->opts == b->opts;
}
/* 1: lists[] taken from the kept copy */
static int ws_take(StaticList *e, const P4StaticHeader *h, const WsKey *k, const unsigned **lists)
{
    WorldStill *w = e->wstill;
    if (!w || w->h != h || !w->block)
        return 0;
    if (!ws_same(&w->key, k))
        return 0;
    for (unsigned i = 0; i < h->meshes; i++)
        lists[i] = w->list[i];
    ws_hits++;
    return 1;
}
/* after static_world_lists: keep this frame's lists when the same view was seen last frame */
static void ws_note(StaticList *e, const P4StaticHeader *h, const WsKey *k, const unsigned **lists, const char *v0, const char *v1)
{
    WorldStill *w = e->wstill;
    ws_misses++;
    if (w && w->h != h)
        ws_drop(e), w = 0;
    if (!w) {
        if (!(w = calloc(1, sizeof *w)))
            return;
        w->h = h, w->magic = WS_MAGIC;
        e->wstill = w;
        sl_bytes += sizeof *w;
        ws_entries++;
    }
    int same = w->has_prev && ws_same(&w->prev, k);
#ifdef P4_HW_PROFILE
    if (p4_still_why) {
        const WsKey *q = &w->prev;
        int why = !w->has_prev ? 0 : same ? 1 : memcmp(q->m, k->m, sizeof k->m) ? 2 : q->near != k->near ? 3 : q->delta != k->delta ? 4 :
                  q->tw != k->tw || q->th != k->th ? 5 : 6;
        sy_ws[why]++;
        if (why == 2)
            sy_dec[sy_decade(sy_maxdiff(q->m, k->m, 16))]++;
    }
#endif
    w->prev = *k, w->has_prev = 1;
    w->run = same ? w->run + 1 : 0;
    if (w->run < p4_world_still || h->meshes > 32)
        return;
    if (ws_pressure()) {
        ws_gated++;
        return;
    }
    unsigned words = 0;
    for (unsigned i = 0; i < h->meshes; i++) {
        if (!lists[i])
            continue;
        unsigned n = 0;
        while (n < 65536 && lists[i][n] != 0x0B000000u)
            n++;
        if (n == 65536) {
            ws_refused++;
            return;
        }
        words += n + 1;
    }
    unsigned vbytes = v1 - v0, wbytes = (words * 4 + 15) & ~15u, bytes = wbytes + vbytes;
    if (!sl_room(bytes)) {
        ws_refused++;
        return;
    }
    char *block = memalign(16, bytes ? bytes : 16);
    if (!block) {
        ws_refused++;
        return;
    }
    unsigned *out = (unsigned *)block, a0 = (unsigned)v0 & 0x0fffffff, a1 = (unsigned)v1 & 0x0fffffff;
    unsigned vat = (unsigned)(block + wbytes);
    const unsigned *list[32] = {0};
    for (unsigned i = 0; i < h->meshes; i++) {
        if (!lists[i])
            continue;
        list[i] = out;
        unsigned base = 0, n = 0;
        for (;; n++) {
            unsigned c = lists[i][n], op = c >> 24;
            out[n] = c;
            if (op == 0x0B)
                break;
            if (op == 0x10)
                base = c;
            if (op != 0x01 && op != 0x02)
                continue;
            unsigned at = (base & 0xf0000) << 8 | (c & 0xffffff);
            if (at < a0 || at >= a1)
                continue; /* the packet's own vertices (RAM or eDRAM): unchanged */
            if (op == 0x02 || n == 0 || out[n - 1] >> 24 != 0x10) { /* not a draw_address VADDR: not kept */
                free(block);
                ws_refused++;
                return;
            }
            unsigned na = vat + (at - a0);
            out[n - 1] = 0x10u << 24 | (na >> 8 & 0xf0000);
            out[n] = 0x01u << 24 | (na & 0xffffff);
        }
        out += n + 1;
    }
    if (vbytes)
        memcpy(block + wbytes, v0, vbytes);
    sceKernelDcacheWritebackRange(block, bytes ? bytes : 16);
    ws_epoch++;
    SY(sy_epoch[1]++);
    sl_bury(w->block);
    sl_bytes -= w->bytes;
    ws_sub(w, 2);
    w->block = block, w->bytes = bytes, w->key = *k, w->vat = vat & 0x0fffffff, w->vbytes = vbytes;
    memcpy(w->list, list, sizeof list);
    sl_bytes += bytes, ws_held_bytes += bytes;
    if (ws_held_bytes > ws_peak)
        ws_peak = ws_held_bytes;
    ws_stores++;
}
/* p4_world_still_check: the kept copy against this frame's computed lists; 1 per difference found */
static void ws_check(StaticList *e, const P4StaticHeader *h, const unsigned **lists, const char *v0, const char *v1)
{
    WorldStill *w = e->wstill;
    unsigned a0 = (unsigned)v0 & 0x0fffffff, a1 = (unsigned)v1 & 0x0fffffff, diff = 0, mesh = 0, at_n = 0, wa = 0, wb = 0;
    ws_checks++;
    if ((unsigned)(v1 - v0) != w->vbytes)
        diff = 1;
    else if (w->vbytes) {
        const char *k = w->block + (w->bytes - w->vbytes);
        for (unsigned o = 0; o < w->vbytes; o++)
            if (k[o] != v0[o]) {
                diff = 2, at_n = o, wa = (unsigned char)k[o], wb = (unsigned char)v0[o];
                break;
            }
    }
    for (unsigned i = 0; i < h->meshes && !diff; i++) {
        const unsigned *a = w->list[i], *b = lists[i];
        mesh = i;
        if (!a || !b) {
            if (a != b)
                diff = 3, wa = (unsigned)a, wb = (unsigned)b;
            continue;
        }
        unsigned base_a = 0, base_b = 0;
        for (unsigned n = 0; n < 65536 && !diff; n++) {
            unsigned ca = a[n], cb = b[n], op = cb >> 24;
            at_n = n, wa = ca, wb = cb;
            if (op == 0x10) {
                base_a = ca, base_b = cb;
                if (ca >> 24 != 0x10)
                    diff = 4;
                continue; /* compared with its VADDR */
            }
            if (op == 0x01) {
                unsigned at_b = (base_b & 0xf0000) << 8 | (cb & 0xffffff), at_a = (base_a & 0xf0000) << 8 | (ca & 0xffffff);
                if (ca >> 24 != 0x01)
                    diff = 5;
                else if (at_b >= a0 && at_b < a1)
                    diff = at_a - w->vat != at_b - a0 ? 6 : 0;
                else
                    diff = at_a != at_b ? 7 : 0;
            } else if (ca != cb)
                diff = 8;
            if (op == 0x0B)
                break;
        }
    }
    if (diff && ws_diff_logged < 6) { /* b755: what differs (1 vertex bytes size, 2 vertex byte, 3 a list null on one side, 4-5 address words, 6 cut address, 7 own address, 8 a word) */
        ws_diff_logged++;
        p4_log("world still diff %u: h %p meshes %u mesh %u at %u kept %08x fresh %08x vbytes %u/%u words %u\n", diff, h, h->meshes, mesh, at_n, wa, wb,
               w->vbytes, (unsigned)(v1 - v0), w->bytes - w->vbytes);
    }
    ws_diffs += !!diff;
}
static void static_pack_drop(StaticList *e)
{
    StaticPackRef *r = e->offline;
    ws_drop(e); /* b752 */
    wk_drop(e); /* b556 */
    static_pack_list_drop(e);
    if (r) {
        sl_bytes -= sizeof *r;
        free(r); /* the GE reads the group, never the binding */
        e->offline = 0;
    }
}

/* every binding into a group (or, >= SG_SLOTS, a made entry) */
static void static_pack_drop_group(int group)
{
    for (int k = 0; sl_table && k < SL_SLOTS; k++) {
        StaticPackRef *r = sl_table[k].offline;
        if (r && r->h && r->group == group)
            static_pack_drop(&sl_table[k]);
    }
    if (group < SG_SLOTS)
        skin_pack_drop(group); /* b883 */
}

static volatile unsigned sg_asked, sg_lost, sg_deepest; /* b882: does the queue overflow? */
static unsigned sg_held_peak, sg_live_peak; /* b883: slots and bytes */
/* files.c ADXF_Open, on whichever thread opens the file; field: a field pack part (field/pack/*.p0x) */
void p4_static_group_request(unsigned path, int field)
{
    if (!p4_static_pack)
        return;
    int intr = pspSdkDisableInterrupts();
    sg_asked++, sg_lost += sg_tail - sg_head >= SG_QUEUE;
    if (sg_tail - sg_head + 1 > sg_deepest)
        sg_deepest = sg_tail - sg_head + 1;
    if (sg_tail - sg_head < SG_QUEUE)
        sg_qfield[sg_tail % SG_QUEUE] = field != 0, sg_queue[sg_tail++ % SG_QUEUE] = path;
    pspSdkEnableInterrupts(intr);
}

static int static_pack_load_index(void)
{
    if (static_pack_tried) return sg_rows != 0;
    static_pack_tried = 1;
    SceUID fd = sceIoOpen(p4_path("p4static.bin"), PSP_O_RDONLY, 0);
    if (fd < 0) {
        p4_log("static pack: no p4static.bin, the PSP makes the entries (static/)\n");
        return 0;
    }
    unsigned h[4] = { 0 };
    int length = sceIoLseek32(fd, 0, PSP_SEEK_END);
    int ok = length >= 16 && sceIoLseek32(fd, 0, PSP_SEEK_SET) == 0 && sceIoRead(fd, h, 16) == 16 && h[0] == P4ST_MAGIC &&
             h[1] == P4ST_VERSION && h[2] && h[2] <= 65536 && h[3] == 16 + h[2] * sizeof(P4StaticGroup) && h[3] <= (unsigned)length;
    unsigned bytes = ok ? h[2] * sizeof(P4StaticGroup) : 0;
    ok = ok && (sg_table = malloc(bytes)) && sceIoRead(fd, sg_table, bytes) == (int)bytes;
    sceIoClose(fd);
    unsigned next = h[3];
    for (unsigned i = 0; ok && i < h[2]; i++) {
        const P4StaticGroup *g = sg_table + i;
        ok = g->offset == next && g->count && g->count <= 65536 && g->bytes >= g->count * sizeof(P4StaticIndex) &&
             g->bytes <= (unsigned)length - g->offset && (!i || g[-1].path < g->path);
        next = g->offset + g->bytes;
    }
    ok = ok && next == (unsigned)length;
    if (!ok) {
        free(sg_table), sg_table = 0;
        static_pack_bad++;
        p4_log("static pack: p4static.bin is not a version %d pack (prepare the game again); the PSP makes the entries (static/)\n",
               P4ST_VERSION);
        return 0;
    }
    sg_rows = h[2];
    sg_pack_length = (unsigned)length; /* b816: p4static.rst names the pack it was made with */
    p4_log("static pack: %u file groups\n", sg_rows);
    return 1;
}

/* the group's bindings dropped and its block freed now: callers make sure the GE no longer reads it (undrawn for
   SG_IDLE frames, or the GE idle before a movie) */
static void vp_group_gone(int i); /* b601 vram_pool.h */
static void sg_chunks_free(SgChunk *c, unsigned n, int later)
{
    for (unsigned k = 0; c && k < n; k++)
        if (later)
            ge_free_later(c[k].p);
        else
            free(c[k].p);
    free(c);
}
/* b770: every binding dropped; the caller frees or quarantines the block. b815 later: a chunked group's packet blocks
   go through ge_free_later (1) or now (0), as the caller does with the block */
static char *static_group_unbind(int i, int later)
{
    if (sg[i].pins)
        gs_restore_slot(i); /* b816: pinned groups are skipped by every release; a forced one gives the arrays back */
    vp_group_gone(i);
    static_pack_drop_group(i);
    char *block = sg[i].block;
    if (sg[i].chunk)
        sg_chunk_live -= sg[i].nchunk, sg_chunks_free(sg[i].chunk, sg[i].nchunk, later);
    sg_live_bytes -= sg[i].bytes, sg_freed++;
    memset(&sg[i], 0, sizeof sg[i]);
    return block;
}
static void static_group_free(int i)
{
    free(static_group_unbind(i, 0));
}

/* b770 p4_group_quarantine N (frames, 0: off; debug): a group released by policy (p4_group_scene, p4_static_group_trim)
   is filled with 0x7f and held N frames before it is freed, then checked. A word that changed means something wrote
   into a released group (CPU or GE): logged as "group quarantine: LATE WRITE". Freed blocks cannot be checked this way:
   the arena writes its free-list links into them and reuses them within frames. Readers draw spikes all the while.
   Costs up to SG_QUAR blocks of arena for N frames, so refusal counts are not comparable with runs without it.
   Room eviction (static_group_room) frees at once: it needs the memory now. */
int p4_group_quarantine = 0;
enum { SG_QUAR = 16 };
static struct { char *block; unsigned bytes, path, until; } *sg_quar; /* heap: debug .bss margin */
static unsigned sg_quar_n, sg_quar_bytes, sg_quar_checked, sg_quar_late;
static void static_group_quar_check(unsigned k)
{
    unsigned *w = (unsigned *)sg_quar[k].block, n = sg_quar[k].bytes / 4, bad = 0, first = 0;
    sceKernelDcacheWritebackInvalidateRange(w, sg_quar[k].bytes); /* see what the GE wrote too */
    for (unsigned j = 0; j < n; j++)
        if (w[j] != 0x7f7f7f7fu && !bad++)
            first = j;
    sg_quar_checked++;
    if (bad) {
        sg_quar_late++;
        p4_log("group quarantine: LATE WRITE into file %08x: %u words changed, first at +0x%x = %08x (%u KB block)\n",
               sg_quar[k].path, bad, first * 4, w[first], sg_quar[k].bytes >> 10);
    }
    free(sg_quar[k].block);
    sg_quar_bytes -= sg_quar[k].bytes;
    sg_quar[k] = sg_quar[--sg_quar_n];
}
static void static_group_quar_due(void) /* frame start */
{
    for (unsigned k = 0; k < sg_quar_n;)
        if ((int)(cache_frame - sg_quar[k].until) >= 0 || !p4_group_quarantine)
            static_group_quar_check(k);
        else
            k++;
}

/* b770: groups released by policy, remembered for the reload count (a revisited room loads them again) */
enum { SG_GONE = 32 };
static struct { unsigned path, frame, why; } *sg_gone; /* heap */ /* why: 1 scene, 2 trim */
static unsigned sg_gone_next, sg_reloads, sg_reload_bytes, sg_reload_us, sg_reload_us_max;
static unsigned sg_scene_freed;
static void static_group_totals(void) /* session totals, after each scene release and in the 256-frame report */
{
    p4_log("group totals: %u held KB, %u scene releases; %u reloads after a policy release (%u KB, %u ms, worst %u us)\n",
           sg_live_bytes >> 10, sg_scene_freed, sg_reloads, sg_reload_bytes >> 10, sg_reload_us / 1000, sg_reload_us_max);
    if (p4_group_quarantine || sg_quar_checked)
        p4_log("group quarantine %d: %u KB held, %u checked, %u late writes\n", p4_group_quarantine, sg_quar_bytes >> 10,
               sg_quar_checked, sg_quar_late);
}
static void static_group_retire(int i, unsigned why)
{
    unsigned path = sg[i].path, bytes = sg[i].bytes;
    if (sg_gone || (sg_gone = calloc(SG_GONE, sizeof *sg_gone))) {
        unsigned k = sg_gone_next++ % SG_GONE;
        sg_gone[k].path = path, sg_gone[k].frame = cache_frame, sg_gone[k].why = why;
    }
    if (!p4_group_quarantine || sg[i].chunk || (!sg_quar && !(sg_quar = calloc(SG_QUAR, sizeof *sg_quar)))) {
        /* b773: freed once the list being written now is done (ge_free_later), so no release waits for the GE:
           b772 PSP long route, the GE drain before each scene release took 10-30 ms (median 25 ms). The group was
           undrawn for SG_IDLE frames or more, as room eviction asks; the queue only covers the lists in flight. */
        ge_free_later(static_group_unbind(i, 1));
        return;
    }
    if (sg_quar_n == SG_QUAR) /* full: the oldest is checked early */
        static_group_quar_check(0);
    char *block = static_group_unbind(i, 0);
    memset(block, 0x7f, bytes), sceKernelDcacheWritebackRange(block, bytes);
    sg_quar[sg_quar_n].block = block, sg_quar[sg_quar_n].bytes = bytes, sg_quar[sg_quar_n].path = path;
    sg_quar[sg_quar_n++].until = cache_frame + (unsigned)p4_group_quarantine;
    sg_quar_bytes += bytes;
}

/* b815: the least recently drawn group undrawn for SG_IDLE frames freed (its slot returned); -1: none */
static int static_group_evict(void)
{
    int old = -1;
    for (int i = 0; i < SG_SLOTS; i++)
        if (sg[i].block && !sg[i].pins && cache_frame - sg[i].used >= SG_IDLE && (old < 0 || (int)(sg[i].used - sg[old].used) < 0))
            old = i;
    if (old >= 0)
        static_group_free(old);
    return old;
}
/* b817 p4_group_heap_kb N (0: off): a group block the arena cannot hold, even after freeing idle groups, comes from the
   game's heap while the heap keeps N KB free besides it (mallinfo free + unclaimed). The heap is where p4_rw_slim's
   freed arrays go back, so this is the one way world packets can use them. free() takes both kinds. The game's own
   loads come first: a short heap releases caches (main.c heap_release) but never a group, hence the margin. */
int p4_group_heap_kb = 0;
static unsigned sg_heap_taken, sg_heap_short;
unsigned p4_heap_unclaimed(void);
void *__real_memalign(size_t, size_t);
static char *sg_heap_take(unsigned bytes)
{
    if (p4_group_heap_kb <= 0)
        return 0;
    struct mallinfo m = mallinfo();
    char *b = (unsigned)m.fordblks + p4_heap_unclaimed() >= bytes + ((unsigned)p4_group_heap_kb << 10) ? __real_memalign(64, bytes) : 0;
    sg_heap_taken += b != 0, sg_heap_short += !b;
    return b;
}
/* b817: group blocks held in the heap (not the arena): blocks, bytes */
static unsigned sg_heap_held(unsigned *bytes)
{
    unsigned n = 0, b = 0;
    for (int i = 0; i < SG_SLOTS; i++) {
        if (sg[i].block && !p4_arena_owns(sg[i].block))
            n++, b += p4_heap_usable(sg[i].block);
        for (unsigned k = 0; sg[i].block && k < sg[i].nchunk; k++)
            if (sg[i].chunk[k].p && !p4_arena_owns(sg[i].chunk[k].p))
                n++, b += sg[i].chunk[k].bytes;
    }
    *bytes = b;
    return n;
}
/* b815: a block of bytes, idle groups freed for it; 0: none (counted as a refusal) */
static char *static_group_alloc(unsigned bytes)
{
    char *block;
    while (!(block = memalign(64, bytes)))
        if (static_group_evict() < 0) {
            if ((block = sg_heap_take(bytes)))
                return block;
            sg_refused++;
            return 0;
        }
    return block;
}
/* a block of bytes and a free slot for it; the least recently drawn idle group goes when there is no room. 0: none */
static char *static_group_room(unsigned bytes, int *slot)
{
    *slot = -1;
    for (int i = 0; i < SG_SLOTS && *slot < 0; i++)
        if (!sg[i].block && !sg[i].loading)
            *slot = i;
    char *block = 0;
    while (*slot < 0 || !(block = memalign(64, bytes))) {
        int old = -1;
        for (int i = 0; i < SG_SLOTS; i++)
            if (sg[i].block && !sg[i].pins && cache_frame - sg[i].used >= SG_IDLE && (old < 0 || (int)(sg[i].used - sg[old].used) < 0))
                old = i;
        if (old < 0) {
            if (*slot >= 0 && (block = sg_heap_take(bytes)))
                return block;
            sg_refused++;
            return 0;
        }
        static_group_free(old);
        if (*slot < 0)
            *slot = old;
    }
    return block;
}

/* b763 p4_static_group_trim KB (0: off): while the arena's largest free block is under this many KB, the least
   recently drawn group undrawn for p4_static_group_trim_idle frames (never under SG_IDLE) goes, one a frame. Held groups
   otherwise yield only to another group (static_group_room), never to the caches: PPSSPP, all-field pack, battle 578
   after three fields held 2.6 MB of field groups with 103 KB the largest free block (shipped pack: 822 KB, 1.8 MB).
   ponytail: a trimmed group comes back only when the game opens its file again, as an evicted one. */
/* b773 default 1536 together with p4_group_scene 30: PSP b772 long route (15 scenes, shipped v3 pack): defaults gave
   arena refusals at 7 scenes (562 in the second tank battle, largest free block down to 30 KB) and held 2.6 MB of groups
   for good; with both, 0 refusals, largest free block 1.06 MB or more, no crash, reloads inside the game's loads. */
int p4_static_group_trim = 1536, p4_static_group_trim_idle = 300;
static unsigned sg_trimmed;
static void static_group_trim(void)
{
    if (!p4_static_group_trim || !arena_ready || arena_largest() >= (unsigned)p4_static_group_trim << 10)
        return;
    unsigned idle = p4_static_group_trim_idle > SG_IDLE ? (unsigned)p4_static_group_trim_idle : SG_IDLE;
    int old = -1;
    for (int i = 0; i < SG_SLOTS; i++)
        if (sg[i].block && !sg[i].pins && cache_frame - sg[i].used >= idle && (old < 0 || (int)(sg[i].used - sg[old].used) < 0))
            old = i;
    if (old >= 0)
        static_group_retire(old, 2), sg_trimmed++;
}

/* b766 p4_group_scene W (frames, 0: off): obsolete groups go at a scene boundary, not under memory pressure. The game
   side calls p4_render_scene_boundary(1) at a level load (platform.c: field/pack .p00, every field room and battle
   arena; b809 dropped the sequence-change call) and p4_render_scene_boundary(0) at its later parts; 0 only extends
   a pending release, so a room's own load cannot release what it just requested. W frames after the last boundary of a chain, at a frame start with no list
   open and the GE drained, every group whose file the game has not opened since the chain's first boundary and that
   has not been drawn for W frames goes (b768: b766 asked for no draw since the boundary, but the old scene draws on
   through its fade-out after the sequence changes, so it kept almost everything: PPSSPP long route, held 3.3 MB):
   field pack parts only, or every group with p4_group_scene_all. Safety: the GE has finished every queued list (the
   drain), W >= SG_IDLE keeps buried world-keep/still copies out of reach, and static_group_free drops every binding,
   copy and VRAM copy into the block (as room eviction, static_group_room). p4_group_scene_check: the block is filled
   with 0x7f bytes before it is freed, so a late reader draws spikes. A returning scene opens its files again and the
   groups load again (the load screen pays for it). */
int p4_group_scene = 30, p4_group_scene_all = 0; /* b773: 30 by default (see p4_static_group_trim) */
#ifdef P4_HW_PROFILE
int p4_group_scene_check = 0;
#else
#define p4_group_scene_check 0
#endif
static volatile int sg_scene_signal; /* 1: a chain may start; 2: extend only */
static unsigned sg_scene_mark, sg_scene_due, sg_scene_events, sg_scene_bytes;
void p4_render_scene_boundary(int starts) /* any thread */
{
    if (starts || !sg_scene_signal)
        sg_scene_signal = starts ? 1 : 2;
}
static void static_group_scene(void) /* drawing thread, frame start (begin_frame) */
{
    int signal = sg_scene_signal;
    sg_scene_signal = 0;
    ge_free_poll(); /* b773: released groups waiting for their lists */
    if (sg_quar_n)
        static_group_quar_due(); /* b770 */
    if (!p4_group_scene) {
        sg_scene_due = 0;
        return;
    }
    unsigned wait = p4_group_scene > SG_IDLE ? (unsigned)p4_group_scene : SG_IDLE;
    if (signal == 1 && !sg_scene_due)
        sg_scene_mark = cache_frame, sg_scene_events++;
    if (signal && (sg_scene_due || signal == 1))
        sg_scene_due = cache_frame + wait;
    if (!sg_scene_due || (int)(cache_frame - sg_scene_due) < 0)
        return;
    sg_scene_due = 0;
    unsigned t0 = sceKernelGetSystemTimeLow(), n = 0, bytes = 0;
    /* b773: only the debug fills write into a block here and need the GE past every queued list first; a plain
       release unbinds now and frees through ge_free_later */
    while ((p4_group_scene_check || p4_group_quarantine) && (int)(ge_queued - ge_finished) > 0)
        sceKernelDelayThread(100);
    unsigned t1 = sceKernelGetSystemTimeLow(); /* b770: drain and release timed apart (device plan: spikes) */
    for (int i = 0; i < SG_SLOTS; i++)
        if (sg[i].block && !sg[i].loading && !sg[i].part && !sg[i].pins && (sg[i].field || p4_group_scene_all) &&
            (int)(sg[i].req - sg_scene_mark) <= 0 && cache_frame - sg[i].used >= wait) {
            if (p4_group_scene_check && !p4_group_quarantine && !sg[i].chunk) /* the quarantine fills it anyway */
                memset(sg[i].block, 0x7f, sg[i].bytes), sceKernelDcacheWritebackRange(sg[i].block, sg[i].bytes);
            n++, bytes += sg[i].bytes;
            static_group_retire(i, 1);
        }
    unsigned t2 = sceKernelGetSystemTimeLow();
    sg_scene_freed += n, sg_scene_bytes += bytes;
    /* p4_log lines stop at 160 characters */
    p4_log("group scene: boundary at frame %u, %u frames on: %u groups (%u KB) released; GE drain %u us, release %u us\n",
           sg_scene_mark, cache_frame - sg_scene_mark, n, bytes >> 10, t1 - t0, t2 - t1);
    static_group_totals();
}

/* a group read into block (rows, then packets): every packet checked and relocated (bad ones get bytes 0). Pure: the
   disk thread runs it too (b535). 0: rows not sorted */
static int static_group_check(char *block, unsigned bytes, unsigned count, unsigned *bad_out)
{
    P4StaticIndex *index = (P4StaticIndex *)block;
    unsigned start = (count * sizeof *index + 15) & ~15u, bad = 0;
    int ok = 1;
    for (unsigned i = 0; ok && i < count; i++) {
        P4StaticIndex *x = index + i;
        ok = !i || x[-1].key < x->key || (x[-1].key == x->key && x[-1].check < x->check); /* the lookup bisects */
        if (!x->bytes)
            continue; /* a geometry the packet cannot hold (static_build.h): known, not tried again */
        int fine = x->offset >= start && !(x->offset & 15) && x->offset <= bytes && x->bytes <= bytes - x->offset;
        if (!fine || !p4_static_accept(block + x->offset, x->bytes, x->hash))
            x->bytes = 0, bad++;
    }
    if (ok)
        sceKernelDcacheWritebackRange(block, bytes);
    *bad_out = bad;
    return ok;
}

/* a checked group in its slot (drawing thread). 0: refused, block freed */
static int static_group_publish(int slot, unsigned path, unsigned part, char *block, unsigned bytes, unsigned count, int ok,
                                unsigned bad, unsigned us, int blocking)
{
    if (!ok) {
        free(block);
        static_pack_bad++;
        p4_log("static pack: file %08x part %u refused: rows not sorted\n", path, part);
        return 0;
    }
    unsigned char field = sg[slot].field; /* b766-b768: set when it was requested */
    unsigned req = sg[slot].req;
    sg[slot] = (StaticGroupSlot){ path, part, bytes, count, cache_frame, block, 0 };
    sg[slot].field = field, sg[slot].req = req ? req : cache_frame;
    sg_live_bytes += bytes;
    unsigned held = 0;
    for (int i = 0; i < SG_SLOTS; i++)
        held += sg[i].block != 0;
    sg_held_peak = held > sg_held_peak ? held : sg_held_peak, sg_live_peak = sg_live_bytes > sg_live_peak ? sg_live_bytes : sg_live_peak;
    sg_generation++;
    static_pack_bad += bad;
    sg_loads++, sg_load_bytes += bytes, sg_load_us += us;
    for (unsigned k = 0; !part && k < SG_GONE && k < sg_gone_next; k++) /* b770: a group released by policy comes back */
        if (sg_gone[k].path == path) {
            sg_reloads++, sg_reload_bytes += bytes, sg_reload_us += us;
            if (us > sg_reload_us_max)
                sg_reload_us_max = us;
            p4_log("group reload: file %08x %u KB read and checked in %u us, %u frames after the request; released by %s "
                   "%u frames before\n", path, bytes >> 10, us, cache_frame - req, sg_gone[k].why == 1 ? "scene" : "trim",
                   cache_frame - sg_gone[k].frame);
            sg_gone[k].path = 0;
            break;
        }
    if (blocking) {
        extern unsigned p4_io_us, p4_io_bytes; /* files.c: the hitch line counts it as a read */
        p4_io_us += us, p4_io_bytes += bytes;
    }
    p4_log("static pack: file %08x%s, %u entries (%u bad), %u KB in %u us%s; %u KB in groups\n", path, part ? " (made here)" : "",
           count, bad, bytes >> 10, us, blocking ? "" : " (disk thread)", sg_live_bytes >> 10);
    return 1;
}

static int static_group_install(int slot, unsigned path, unsigned part, char *block, unsigned bytes, unsigned count, unsigned t0)
{
    unsigned bad = 0;
    int ok = static_group_check(block, bytes, count, &bad);
    return static_group_publish(slot, path, part, block, bytes, count, ok, bad, sceKernelGetSystemTimeLow() - t0, 1);
}

/* b535: a group read on the disk thread (disk_jobs.h): the pack stays open there, the drawing thread draws the plain
   way until finish() puts the group in its slot */
typedef struct { int slot, ok; unsigned path, offset, bytes, count, bad, us; char *block; } StaticGroupRead;
extern volatile unsigned p4_io_epoch;
static SceUID sg_fd = -1; /* the disk thread's */
static unsigned sg_fd_epoch;
static unsigned sg_async, sg_async_us_max;
static int sg_read_at(unsigned offset, void *dst, unsigned bytes)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        if (sg_fd < 0 || sg_fd_epoch != p4_io_epoch || attempt > 0) {
            if (sg_fd >= 0) {
                sceIoClose(sg_fd);
                sg_fd = -1;
            }
            int tries = (attempt > 0 || p4_io_epoch != 0) ? 60 : 1;
            for (int i = 0; i < tries; i++) {
                unsigned ep = p4_io_epoch;
                sg_fd = sceIoOpen(p4_path("p4static.bin"), PSP_O_RDONLY, 0);
                if (sg_fd >= 0) {
                    sg_fd_epoch = ep;
                    break;
                }
                if (i + 1 < tries)
                    sceKernelDelayThread(50000);
            }
            if (sg_fd < 0)
                return 0;
        }
        if (sceIoLseek32(sg_fd, offset, PSP_SEEK_SET) == (int)offset &&
            sceIoRead(sg_fd, dst, bytes) == (int)bytes)
            return 1;
    }
    return 0;
}
static void static_group_read_work(void *arg)
{
    StaticGroupRead *q = arg;
    unsigned t0 = sceKernelGetSystemTimeLow();
    q->ok = sg_read_at(q->offset, q->block, q->bytes);
    if (q->ok)
        q->ok = static_group_check(q->block, q->bytes, q->count, &q->bad) ? 1 : -1;
    q->us = sceKernelGetSystemTimeLow() - t0;
}
static void static_group_read_finish(void *arg)
{
    StaticGroupRead *q = arg;
    sg[q->slot].loading = 0;
    sg_async++;
    if (q->us > sg_async_us_max)
        sg_async_us_max = q->us;
    if (!q->ok) {
        free(q->block);
        static_pack_bad++;
    } else
        static_group_publish(q->slot, q->path, 0, q->block, q->bytes, q->count, q->ok > 0, q->bad, q->us, 0);
    free(q);
}

/* b574 p4_static_group_retry N: a group refused for memory (no room even after freeing idle groups) is loaded again
   N frames later, up to 16 times. Before, the refusal lasted until the game opened the file again: PSP b574, Junes
   loaded under p4_probe_bind_pose 6 then released kept its 16-times instanced geometry on RenderWare's body (sp_why 4,
   "not kept: multi" 1024 -> 12288 a window), 53 ms frames against 37 for as long as the field stayed. 0: as b573. */
int p4_static_group_retry = 128;
enum { SG_RETRY = 16 };
static struct { unsigned path, at; unsigned char tries; } sg_retry[SG_RETRY];
static unsigned sg_retry_n, sg_retried, sg_retry_lost;
static void static_group_refused(unsigned path)
{
    if (!p4_static_group_retry)
        return;
    for (unsigned i = 0; i < sg_retry_n; i++)
        if (sg_retry[i].path == path) {
            if (++sg_retry[i].tries >= 16)
                sg_retry[i] = sg_retry[--sg_retry_n], sg_retry_lost++;
            else
                sg_retry[i].at = cache_frame + (unsigned)p4_static_group_retry;
            return;
        }
    if (sg_retry_n == SG_RETRY) {
        sg_retry_lost++;
        return;
    }
    sg_retry[sg_retry_n].path = path, sg_retry[sg_retry_n].at = cache_frame + (unsigned)p4_static_group_retry;
    sg_retry[sg_retry_n++].tries = 0;
}
static void static_group_load(unsigned path, int field);
static void static_group_retry_due(void)
{
    for (unsigned i = 0; i < sg_retry_n; i++)
        if ((int)(cache_frame - sg_retry[i].at) >= 0) {
            unsigned path = sg_retry[i].path;
            sg_retry[i] = sg_retry[--sg_retry_n]; /* static_group_load notes it again if it is refused again */
            sg_retried++;
            static_group_load(path, 0); /* ponytail: a retried group is not scene-managed (p4_group_scene) */
            return; /* one a frame */
        }
}

/* b815 chunked group read (p4_group_chunk_kb): job 1 reads the rows into their own small block; the drawing thread then
   plans blocks of whole packets in file order and takes them from the arena (idle groups give way as for one block);
   job 2 reads each block, checks and relocates every packet where it landed and points its row at it. The slot stays
   "loading" throughout, as a one-block read. */
typedef struct {
    int slot, ok;
    unsigned path, offset, bytes, count, rows, bad, us, n, t0;
    char *block;
    SgChunk *chunk;
} StaticGroupChunked;
enum { SG_PLAN = 8 };
static StaticGroupChunked *sg_plan[SG_PLAN]; /* rows read, blocks still to take (static_group_service) */
static unsigned sg_plan_n;
static void sg_chunked_rows_work(void *arg)
{
    StaticGroupChunked *q = arg;
    q->t0 = sceKernelGetSystemTimeLow();
    q->ok = sg_read_at(q->offset, q->block, q->rows);
}
static void sg_chunked_abort(StaticGroupChunked *q, int refused)
{
    sg[q->slot].loading = 0, sg[q->slot].path = 0;
    sg_chunks_free(q->chunk, q->n, 0);
    free(q->block);
    if (refused)
        static_group_refused(q->path);
    else
        static_pack_bad++;
    free(q);
}
static void sg_chunked_rows_finish(void *arg)
{
    StaticGroupChunked *q = arg;
    if (!q->ok) {
        sg_chunked_abort(q, 0);
        return;
    }
    if (sg_plan_n == SG_PLAN) { /* never with one group a file at a time; refused as for memory, retried later */
        sg_chunked_abort(q, 1);
        return;
    }
    sg_plan[sg_plan_n++] = q;
}
static int sg_offset_cmp(const void *a, const void *b)
{
    const P4StaticIndex *x = *(const P4StaticIndex *const *)a, *y = *(const P4StaticIndex *const *)b;
    return x->offset < y->offset ? -1 : x->offset > y->offset;
}
static void sg_chunked_work(void *arg)
{
    StaticGroupChunked *q = arg;
    for (unsigned k = 0; q->ok && k < q->n; k++) {
        unsigned at = q->offset + q->chunk[k].from;
        q->ok = sg_read_at(at, q->chunk[k].p, q->chunk[k].bytes);
    }
    P4StaticIndex *index = (P4StaticIndex *)q->block;
    for (unsigned i = 0; q->ok && i < q->count; i++) {
        P4StaticIndex *x = index + i;
        if (!x->bytes)
            continue;
        if (!q->n)
            break;
        unsigned lo = 0, hi = q->n; /* the last block starting at or before the packet */
        while (hi - lo > 1) {
            unsigned mid = (lo + hi) / 2;
            if (q->chunk[mid].from <= x->offset) lo = mid;
            else hi = mid;
        }
        const SgChunk *c = &q->chunk[lo];
        char *packet = c->p + (x->offset - c->from);
        int fine = x->offset >= c->from && x->bytes <= c->bytes - (x->offset - c->from);
        if (fine && p4_static_accept(packet, x->bytes, x->hash)) {
            x->offset = (unsigned)packet - (unsigned)q->block; /* block + offset: the packet (wraps when below the block) */
        } else
            x->bytes = 0, q->bad++;
    }
    for (unsigned k = 0; q->ok && k < q->n; k++)
        sceKernelDcacheWritebackRange(q->chunk[k].p, q->chunk[k].bytes);
    sceKernelDcacheWritebackRange(q->block, q->rows);
    q->us = sceKernelGetSystemTimeLow() - q->t0;
}
static void sg_chunked_finish(void *arg)
{
    StaticGroupChunked *q = arg;
    sg_async++;
    if (q->us > sg_async_us_max)
        sg_async_us_max = q->us;
    if (!q->ok) {
        sg_chunked_abort(q, 0);
        return;
    }
    sg[q->slot].loading = 0;
    unsigned total = q->rows;
    for (unsigned k = 0; k < q->n; k++)
        total += q->chunk[k].bytes;
    if (!static_group_publish(q->slot, q->path, 0, q->block, total, q->count, 1, q->bad, q->us, 0)) {
        sg_chunks_free(q->chunk, q->n, 0);
        free(q);
        return;
    }
    sg[q->slot].chunk = q->chunk, sg[q->slot].nchunk = q->n;
    sg_chunked++, sg_chunk_blocks += q->n, sg_chunk_live += q->n;
    p4_log("static pack: file %08x in %u blocks (%u KB, rows %u B)\n", q->path, q->n, total >> 10, q->rows);
    free(q);
}
/* drawing thread: the rows read by job 1 checked, the packets' blocks planned and taken, job 2 posted */
static void sg_chunked_plan(StaticGroupChunked *q)
{
    P4StaticIndex *index = (P4StaticIndex *)q->block;
    unsigned start = (q->count * sizeof *index + 15) & ~15u, live = 0;
    P4StaticIndex **order = malloc(q->count * sizeof *order);
    if (!order) {
        sg_chunked_abort(q, 1);
        return;
    }
    for (unsigned i = 0; i < q->count; i++) {
        P4StaticIndex *x = index + i;
        if (i && !(x[-1].key < x->key || (x[-1].key == x->key && x[-1].check < x->check))) { /* the lookup bisects */
            free(order);
            p4_log("static pack: file %08x refused: rows not sorted\n", q->path);
            sg_chunked_abort(q, 0);
            return;
        }
        if (!x->bytes)
            continue;
        if (x->offset < start || (x->offset & 15) || x->offset > q->bytes || x->bytes > q->bytes - x->offset) {
            x->bytes = 0, q->bad++;
            continue;
        }
        order[live++] = x;
    }
    qsort(order, live, sizeof *order, sg_offset_cmp);
    unsigned want = (unsigned)p4_group_chunk_kb << 10, floor = q->bytes / SG_CHUNK_MAX + 1;
    if (want < floor)
        want = floor;
    SgChunk c[SG_CHUNK_MAX];
    unsigned n = 0;
    for (unsigned k = 0; k < live;) { /* a block takes packets in file order until it holds want bytes; it closes
                                         only where no packet in it runs on */
        unsigned from = order[k]->offset, end = from + order[k]->bytes;
        for (k++; k < live && (order[k]->offset < end || end - from < want); k++)
            if (order[k]->offset + order[k]->bytes > end)
                end = order[k]->offset + order[k]->bytes;
        if (n == SG_CHUNK_MAX) { /* cannot happen: every block but the last holds want >= bytes / SG_CHUNK_MAX + 1 */
            free(order);
            sg_chunked_abort(q, 0);
            return;
        }
        c[n].from = from, c[n].bytes = end - from, c[n].p = 0, n++;
    }
    free(order);
    q->chunk = calloc(n ? n : 1, sizeof *q->chunk);
    if (!q->chunk) {
        sg_chunked_abort(q, 1);
        return;
    }
    q->n = n;
    for (unsigned k = 0; k < n; k++) {
        q->chunk[k] = c[k];
        if (!(q->chunk[k].p = static_group_alloc(c[k].bytes))) {
            sg_chunked_abort(q, 1);
            return;
        }
    }
    disk_job_post(sg_chunked_work, sg_chunked_finish, q);
}
static void sg_chunked_service(void)
{
    while (sg_plan_n) {
        StaticGroupChunked *q = sg_plan[0];
        memmove(sg_plan, sg_plan + 1, --sg_plan_n * sizeof *sg_plan);
        sg_chunked_plan(q);
    }
}
/* 1: the read of a big group was started chunked */
static int sg_chunked_load(const P4StaticGroup *row, int field)
{
    if (!p4_group_chunk_kb || row->bytes <= (unsigned)p4_group_chunk_kb << 10 || row->count > 65536)
        return 0;
    int slot = -1;
    for (int i = 0; i < SG_SLOTS && slot < 0; i++)
        if (!sg[i].block && !sg[i].loading)
            slot = i;
    if (slot < 0)
        slot = static_group_evict();
    StaticGroupChunked *q = slot >= 0 ? calloc(1, sizeof *q) : 0;
    unsigned rows = row->count * sizeof(P4StaticIndex);
    char *block = q ? memalign(16, (rows + 15) & ~15u) : 0;
    if (!block) {
        free(q);
        if (slot >= 0)
            sg_refused++;
        static_group_refused(row->path);
        return 1;
    }
    q->slot = slot, q->path = row->path, q->offset = row->offset, q->bytes = row->bytes, q->count = row->count, q->rows = rows;
    q->block = block;
    sg[slot] = (StaticGroupSlot){ row->path, 0, 0, 0, cache_frame, 0, 1 };
    sg[slot].field = field, sg[slot].req = cache_frame;
    disk_job_post(sg_chunked_rows_work, sg_chunked_rows_finish, q);
    return 1;
}

static void static_group_load(unsigned path, int field)
{
    for (int i = 0; i < SG_SLOTS; i++)
        if ((sg[i].block || sg[i].loading) && sg[i].path == path && !sg[i].part) {
            sg[i].used = sg[i].req = cache_frame, sg[i].field |= field; /* opened again: claimed by the scene being loaded */
            return;
        }
    unsigned lo = 0, hi = sg_rows;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (sg_table[mid].path < path) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= sg_rows || sg_table[lo].path != path)
        return; /* no static geometry in this file */
    const P4StaticGroup *row = sg_table + lo;
    if (sg_chunked_load(row, field)) /* b815 */
        return;
    int slot;
    char *block = static_group_room(row->bytes, &slot);
    if (!block) {
        static_group_refused(path);
        return;
    }
    StaticGroupRead *q = malloc(sizeof *q);
    if (!q) {
        free(block);
        static_group_refused(path);
        return;
    }
    *q = (StaticGroupRead){ slot, 0, path, row->offset, row->bytes, row->count, 0, 0, block };
    sg[slot] = (StaticGroupSlot){ path, 0, 0, 0, cache_frame, 0, 1 };
    sg[slot].field = field, sg[slot].req = cache_frame;
    disk_job_post(static_group_read_work, static_group_read_finish, q);
}

#include "static_build.h"

static void static_group_service(void)
{
    disk_jobs_reap();
    if (sg_plan_n)
        sg_chunked_service(); /* b815: outside the reap (a finish must not post) */
    int pack = static_pack_load_index();
    if (pack && sg_retry_n)
        static_group_retry_due(); /* b574 */
    while (sg_head != sg_tail) {
        unsigned path = sg_queue[sg_head % SG_QUEUE], field = sg_qfield[sg_head % SG_QUEUE];
        sg_head++;
        if (pack)
            static_group_load(path, field);
        else if (field && p4_static_build_us > 0)
            static_local_switch(path);
    }
}

/* b883 skin_pack.h: the skin packet of the geometry at `offset` of file `path`, its group in *slot (its last use is now);
   0: *why. The group was asked for when the game opened the file; one still on its way is waited for, one released
   meanwhile is read again. Drawing thread. */
static int skin_pack_slot(unsigned path)
{
    for (int i = 0; i < SG_SLOTS; i++)
        if ((sg[i].block || sg[i].loading) && sg[i].path == path && !sg[i].part)
            return i;
    return -1;
}
static const P4SkinHeader *skin_pack_find(unsigned path, unsigned offset, int *slot, int *why)
{
    *why = SPK_NO_PACK;
    if (!p4_static_pack || !p4_arena_active() || !static_pack_load_index())
        return 0;
    int i = skin_pack_slot(path);
    if (i < 0) {
        static_group_service(); /* asked for this frame: not started yet */
        i = skin_pack_slot(path);
    }
    if (i < 0) {
        unsigned lo = 0, hi = sg_rows;
        while (lo < hi) {
            unsigned mid = lo + (hi - lo) / 2;
            if (sg_table[mid].path < path) lo = mid + 1;
            else hi = mid;
        }
        *why = SPK_NO_FILE;
        if (lo >= sg_rows || sg_table[lo].path != path)
            return 0;
        skin_pack_again++;
        static_group_load(path, 0);
        i = skin_pack_slot(path);
    }
    unsigned t0 = sceKernelGetSystemTimeLow(), waited = 0;
    while (i >= 0 && sg[i].loading) {
        if (dj_finished == dj_worked)
            sceKernelDelayThread(300);
        disk_jobs_reap();
        if (sg_plan_n)
            sg_chunked_service();
        i = skin_pack_slot(path), waited = 1;
    }
    if (waited) {
        t0 = sceKernelGetSystemTimeLow() - t0;
        skin_pack_waits++, skin_pack_wait_us += t0;
        if (t0 > skin_pack_wait_max)
            skin_pack_wait_max = t0;
    }
    *why = SPK_NO_ROOM;
    if (i < 0)
        return 0;
    const P4StaticIndex *index = (const void *)sg[i].block;
    unsigned lo = 0, hi = sg[i].count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (index[mid].key < offset || (index[mid].key == offset && index[mid].check < P4ST_SKIN_ROW)) lo = mid + 1;
        else hi = mid;
    }
    *why = SPK_NO_ROW;
    if (lo >= sg[i].count || index[lo].key != offset || index[lo].check != P4ST_SKIN_ROW)
        return 0;
    *why = SPK_BAD;
    if (!index[lo].bytes)
        return 0;
    sg[i].used = cache_frame;
    *slot = i;
    return (const void *)((unsigned)sg[i].block + index[lo].offset); /* wraps for a chunked group */
}
static void skin_pack_touch(int slot) { sg[slot].used = cache_frame; }
void skin_pack_report(void) /* every 256 frames, and the reasons since boot */
{
    unsigned entries = 0, held = 0, builds = 0;
    for (int i = 0; skin_cache && i < SKIN_GEOMETRIES; i++)
        entries += skin_cache[i].off != 0;
    for (int i = 0; i < SG_SLOTS; i++)
        held += sg[i].block != 0;
    for (int i = 0; i < SPK_REASONS; i++)
        builds += skin_pack_why[i];
    p4_log("skin pack %d: %u entries, %u bound, %u not from the pack; waits %u, %u us, longest %u; groups read again %u; sources %u, lost %u\n",
           p4_skin_static, entries, skin_pack_binds, builds, skin_pack_waits, skin_pack_wait_us, skin_pack_wait_max, skin_pack_again, spk_rows, spk_full);
    if (builds)
        p4_log("skin pack, built here: source %u pack %u file %u room %u row %u packet %u shape %u far %u\n", skin_pack_why[SPK_NO_SOURCE], skin_pack_why[SPK_NO_PACK], skin_pack_why[SPK_NO_FILE], skin_pack_why[SPK_NO_ROOM],
           skin_pack_why[SPK_NO_ROW], skin_pack_why[SPK_BAD], skin_pack_why[SPK_SHAPE], skin_pack_why[SPK_FAR]);
    p4_log("static groups: %u of %u slots (peak %u), %u KB (peak %u); asked %u, queue deepest %u of %u, lost %u\n", held, SG_SLOTS,
           sg_held_peak, sg_live_bytes >> 10, sg_live_peak >> 10, sg_asked, sg_deepest, SG_QUEUE, sg_lost);
}

/* before a movie, with the GE idle: every group and made entry goes, and is queued again for when the 3D comes back */
static unsigned static_group_release_all(void)
{
    disk_jobs_drain(); /* reads in flight land first */
    while (sg_plan_n || disk_jobs_busy()) { /* b815: a chunked read's second job too */
        sg_chunked_service();
        disk_jobs_drain();
    }
    unsigned before = sg_live_bytes + sb_live_bytes;
    static_local_release();
    for (int i = 0; i < SG_SLOTS; i++)
        if (sg[i].block && sg[i].pins) /* b816: its packets are the only copy of slim geometries' arrays */
            gs_pinned_kept++;
        else if (sg[i].block) {
            unsigned path = sg[i].path, part = sg[i].part;
            static_group_free(i);
            if (!part)
                p4_static_group_request(path, 0);
        }
    if (sb_owner)
        p4_static_group_request(sb_owner, 1);
    return before;
}

static void static_pack_touch(const StaticPackRef *r)
{
    if (r->group < SG_SLOTS)
        sg[r->group].used = cache_frame;
    else
        sb_local[r->group - SG_SLOTS].used = cache_frame;
}

static void static_pack_key(const Geometry *g, const V3 *normals, uint32_t key[2])
{
    const GeoSlim *slim = gs_slim(g); /* b816: its arrays are gone; the key they made is kept */
    if (slim) {
        memcpy(key, slim->key[normals != 0], 8);
        return;
    }
    unsigned head[7] = { g->numVertices, g->mesh->numMeshes, g->mesh->flags & MESH_PRIM_MASK,
                        normals != 0, g->numTexCoordSets != 0, g->preLit != 0, normals != 0 };
    key[0] = 2166136261u, key[1] = 5381;
    p4_static_hash(key, head, sizeof head);
    p4_static_hash(key, g->morphTarget->verts, g->numVertices * 12);
    if (g->numTexCoordSets) p4_static_hash(key, g->texCoords[0], g->numVertices * 8);
    if (g->preLit) p4_static_hash(key, g->preLit, g->numVertices * 4);
    if (normals) p4_static_hash(key, normals, g->numVertices * 12);
    const Mesh *m = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
        p4_static_hash(key, &m[i].numIndices, 4);
        p4_static_hash(key, m[i].indices, m[i].numIndices * 2);
    }
}

/* r's entry from the loaded groups by its key (kept: a new group needs no new hash) */
static void static_pack_attach(StaticPackRef *r, const Geometry *g, const V3 *normals)
{
    r->h = 0, r->group = -1, r->gen = sg_generation, r->want = 0;
    int known = 0; /* a row for it (a refused one too) */
    /* b579: two groups can hold the same geometry (a field file's world packet and another file's plain entry); the
       first slot used to win, so which one drew depended on where the groups had landed. PSP b578-b579, Junes after
       a pressure load: the carts (v991, 16 copies) bound to group 0's plain entry, which the alpha test refuses
       (sp_why 15), instead of the world packet a fresh boot used: RenderWare's body, 51 ms frames. A world packet
       wins now; the search goes on past a plain one. */
    int world_found = 0;
    for (int i = 0; i < SG_SLOTS && !world_found; i++) {
        if (!sg[i].block)
            continue;
        const P4StaticIndex *index = (const void *)sg[i].block;
        unsigned lo = 0, hi = sg[i].count;
        while (lo < hi) {
            unsigned mid = lo + (hi - lo) / 2;
            if (index[mid].key < r->key[0] || (index[mid].key == r->key[0] && index[mid].check < r->key[1])) lo = mid + 1;
            else hi = mid;
        }
        if (lo < sg[i].count && index[lo].key == r->key[0] && index[lo].check == r->key[1]) {
            known = 1;
            if (index[lo].bytes) {
                const P4StaticHeader *cand = (const void *)((unsigned)sg[i].block + index[lo].offset); /* b815: wraps for a chunked group */
                if (!r->h || cand->magic == P4ST_WORLD)
                    r->h = cand, r->group = i;
                world_found = cand->magic == P4ST_WORLD;
            }
        }
    }
    for (int i = 0; !known && sb_local && i < SB_LOCAL; i++) /* made here this visit */
        if (sb_local[i].state && sb_local[i].key == r->key[0] && sb_local[i].check == r->key[1]) {
            known = 1;
            if (sb_local[i].blob)
                r->h = (const void *)sb_local[i].blob, r->group = SG_SLOTS + i;
        }
    const P4StaticHeader *h = r->h;
    if (!h) {
        static_pack_misses++;
        r->want = !known && static_local_on();
        return;
    }
    if (h->vertices != (unsigned)g->numVertices || h->meshes != g->mesh->numMeshes || h->lit != (unsigned)(normals != 0)) {
        static_pack_bad++;
        r->h = 0, r->group = -1;
        return;
    }
    r->alpha[0] = r->alpha[1] = 255;
    if (h->magic == P4ST_WORLD) {
        const P4StaticMesh *m = (const void *)((const char *)h + h->mesh_offset);
        int c4444 = (h->vtype >> 2 & 7) == 6; /* b538: 16-bit colours, each mesh its own vertices; 5650 is opaque */
        r->alpha[1] = c4444 ? 0 : 255;
        for (unsigned k = 0; c4444 && k < h->meshes; k++, m++)
            for (unsigned i = 0; i < m->vertices; i++) {
                int a = (((const unsigned char *)h)[m->vertex + i * h->stride + 5] >> 4) * 17;
                if (a < r->alpha[0]) r->alpha[0] = a;
                if (a > r->alpha[1]) r->alpha[1] = a;
            }
    }
}

static StaticPackRef *static_pack_bind(StaticList *e, const Geometry *g, const V3 *normals)
{
    const void *uv = g->numTexCoordSets ? g->texCoords[0] : 0;
    StaticPackRef *r = e->offline;
    int same = r && r->g == g && r->vertices == g->morphTarget->verts && r->uv == uv && r->prelit == g->preLit &&
        r->normals == normals && r->mesh == g->mesh && r->flags == g->flags && r->serial == g->mesh->serial &&
        r->mesh_flags == g->mesh->flags && r->count == (unsigned)g->numVertices && r->meshes == g->mesh->numMeshes;
    if (same) {
        if (p4_static_pack_check && !(cache_frame & 63)) {
            uint32_t key[2];
            static_pack_key(g, normals, key);
            static_pack_checks++;
            if (memcmp(key, r->key, sizeof key)) {
                static_pack_diffs++;
                static_pack_drop(e);
                return 0;
            }
        }
        if (!r->h && !r->want && r->gen != sg_generation)
            static_pack_attach(r, g, normals);
        else if (r->h && (r->group >= SG_SLOTS || r->h->magic != P4ST_WORLD) && r->gen != sg_generation && p4_static_group_retry)
            static_pack_attach(r, g, normals); /* b578: a group came since an entry was made here: the pack's (a world
                                                  packet) wins. PSP b577: Junes' carts (v991, 16 copies) kept a local
                                                  entry made while their group was refused; local entries take the
                                                  alpha test (sp_why 15), so RenderWare's body drew them, 51 ms frames */
        return r;
    }
    static_pack_drop(e);
    if (sl_bytes > (unsigned)p4_static_list_budget || sizeof *r > (unsigned)p4_static_list_budget - sl_bytes) return 0;
    if (!(r = malloc(sizeof *r))) return 0;
    *r = (StaticPackRef){ .g=g, .vertices=g->morphTarget->verts, .uv=uv, .prelit=g->preLit, .normals=normals, .mesh=g->mesh,
        .flags=g->flags, .mesh_flags=g->mesh->flags, .serial=g->mesh->serial, .count=g->numVertices,
        .meshes=g->mesh->numMeshes };
    static_pack_key(g, normals, r->key);
    static_pack_attach(r, g, normals);
    e->offline = r;
    sl_bytes += sizeof *r;
    return r;
}

#include "static_world.h"
#include "vram_pool.h"

/* 1 drawn from the pack; 0 not (the static lists); -1 not yet: an entry is still to be made (static_build.h), the plain
   path draws it meanwhile without recording a list */
/* b531: the words of one whole pack draw (from..to, less the model matrix m0..m1 that mesh_state and the decode
   write) kept as e's list + RET. Only state words and CALLs to this packet's templates may be in it (the GE nests
   CALL two deep: RADR1/RADR2, so a template may not CALL again); the caller sets the model, the frame the camera.
   1: kept. */
static unsigned static_pack_list_hits, static_pack_lists, static_pack_list_refused, static_pack_list_churn, static_pack_list_why[6];
/* b860: sl_material_key with each colour's alpha only; the RGB colours hashed into *rgb (outside
   every list, live_call). alpha (b865 p4_skin_alpha_patch, else 0): their alpha apart too */
static unsigned sp_material_key(const Geometry *g, unsigned *rgb, unsigned *alpha)
{
    const Mesh *mesh = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned h = 2166136261u, c = 2166136261u, a = 2166136261u;
    for (int m = 0; m < g->mesh->numMeshes; m++) {
        const Material *mat = mesh[m].material;
        Raster *r = mat->texture ? *(Raster **)mat->texture : 0;
        unsigned w[8] = { (unsigned)mat, alpha ? 0 : mat->colour & 0xff000000u, 0, 0, (unsigned)r, r ? (unsigned)r->originalPixels : 0,
                          r ? (unsigned)r->palette : 0, (unsigned)mesh[m].indices };
        memcpy(&w[2], &mat->ambient, 4), memcpy(&w[3], &mat->diffuse, 4);
        h = hash_words(h, w, sizeof w);
        unsigned rgbw = mat->colour & 0xffffff;
        c = hash_words(c, &rgbw, 4); /* b862: mixed as hash_words does (the top bits folded down) */
        unsigned aw = mat->colour >> 24;
        a = hash_words(a, &aw, 4);
    }
    *rgb = c;
    if (alpha)
        *alpha = a;
    return h;
}
static int static_pack_keep(StaticList *e, const P4StaticHeader *h, const unsigned *from, const unsigned *m0, const unsigned *m1,
                            const unsigned *to, unsigned draws)
{
    int a = m0 - from, n = a + (to - m1);
    unsigned bytes = (n + 1) * 4;
    unsigned *list = from <= m0 && m0 <= m1 && m1 <= to && n > 0 && n <= 4096 &&
                     sl_room(bytes) ? memalign(16, bytes) : 0;
    if (!list) {
        static_pack_list_refused++;
        return 0;
    }
    memcpy(list, from, a * 4);
    memcpy(list + a, m1, (n - a) * 4);
    int bad = p4_static_list_words(h, (const uint32_t *)list, n);
    if (bad <= 0) {
        static unsigned logged;
        if (logged++ < 8)
            p4_log("static pack list refused: %d words, word %d = %08x\n", n, -bad - 1, bad < 0 ? list[-bad - 1] : 0);
        free(list);
        static_pack_list_refused++;
        return 0;
    }
    list[n] = 0x0Bu << 24; /* RET */
    int uvbad;
    SlUv *uv = sp_uv_take(list, n, &uvbad); /* b852 */
    int live_bad;
    SlLive *live = live_sites(list, n, &live_bad); /* b895 */
    if (uvbad || live_bad || (uv && !sl_uv_room())) {
        free(live), free(uv), free(list);
        static_pack_list_refused++;
        return 0;
    }
    KC_WB(list, bytes);
    KC((kc_rec[0]++, kc_rec_bytes[0] += bytes));
    static_pack_list_drop(e);
    if (e->uvp)
        sl_uv_unreg(e);
    if (uv)
        e->uvp = uv, sl_uv_reg[sl_uv_regn++] = e, sl_uv_lists++;
    e->list = list, e->words = n + 1, e->bytes = bytes, e->draws = draws, e->built = cache_frame, e->pack = h, e->live = live;
    e->q_scale = h->scale;
    memcpy(e->q_centre, h->centre, sizeof e->q_centre);
    sl_bytes += bytes;
    static_pack_lists++;
    return 1;
}

/* b556: keep a crossing packet's recorded words (from..to less m0..m1) in three copies, with the place of every mesh's
   run-list CALL; the run lists themselves are this frame's and are patched in at each replay */
static void wk_keep(StaticList *e, const P4StaticHeader *h, const unsigned *from, const unsigned *m0, const unsigned *m1,
                    const unsigned *to, const unsigned **lists, unsigned draws, unsigned state, unsigned bits, unsigned materials,
                    unsigned light, const V3 *normals, const Geometry *g)
{
    int a = m0 - from, n = a + (to - m1);
    wk_drop(e);
    unsigned bytes = (n + 1) * 4;
    if (!(from <= m0 && m0 <= m1 && m1 <= to && n > 0 && n <= 4096 && h->meshes <= 32) ||
        !sl_room(bytes * 3 + sizeof(WorldKeep))) {
        wk_refused++;
        return;
    }
    WorldKeep *x = calloc(1, sizeof *x);
    unsigned *w = x ? memalign(16, bytes) : 0;
    if (!w) {
        free(x);
        wk_refused++;
        return;
    }
    memcpy(w, from, a * 4);
    memcpy(w + a, m1, (n - a) * 4);
    unsigned base = 0, seen = 0;
    int found = 0;
    for (int k = 0; k + 1 < n; k++) { /* each CALL to a mesh's run list (or its RET), then NOPs for the check */
        if (w[k] >> 24 == 0x10)
            base = w[k];
        if (w[k] >> 24 != 0x10 || w[k + 1] >> 24 != 0x0A)
            continue;
        unsigned at = (base & 0xf0000) << 8 | (w[k + 1] & 0xffffff);
        for (unsigned i = 0; i < h->meshes; i++)
            if (((unsigned)(lists[i] ? lists[i] : wk_ret[i]) & 0x0fffffff) == at) {
                if (x->patches == 64)
                    break;
                x->at[x->patches] = k, x->mesh[x->patches++] = i, seen |= 1u << i;
                w[k] = w[k + 1] = 0;
                break;
            }
    }
    found = __builtin_popcount(seen);
    int bad = found == (int)h->meshes ? p4_static_list_words(h, (const uint32_t *)w, n) : 0;
    if (bad <= 0) {
        static unsigned logged;
        if (logged++ < 8)
            p4_log("world keep refused: %d words, %d of %u CALLs found, word %d = %08x\n", n, found, h->meshes, -bad - 1,
                   bad < 0 ? w[-bad - 1] : 0);
        free(w), free(x);
        wk_refused++;
        return;
    }
    w[n] = 0x0Bu << 24; /* RET */
    int uvbad;
    x->uv = sp_uv_take(w, n, &uvbad); /* b852 */
    int live_bad;
    x->live = live_sites(w, n, &live_bad); /* b895 */
    if (uvbad || live_bad) {
        free(x->live), free(x->uv), free(w), free(x);
        wk_refused++;
        return;
    }
    x->copy[0] = w;
    for (int i = 1; i < 3; i++) {
        if (!(x->copy[i] = memalign(16, bytes))) {
            for (int j = 0; j < i; j++)
                free(x->copy[j]);
            free(x->uv), free(x->live);
            free(x);
            wk_refused++;
            return;
        }
        memcpy(x->copy[i], w, bytes);
    }
    x->h = h, x->g = g, x->normals = normals, x->camera = current_camera, x->words = n + 1, x->bytes = bytes, x->draws = draws;
    x->state = state, x->bits = bits, x->materials = materials, x->light = light;
    x->frame = cache_frame;
    x->k.texgen = texture_generation, x->tepoch = texture_epoch;
    sl_tex_keep(&x->k);
    e->wkeep = x;
    sl_bytes += bytes * 3 + sizeof *x;
    wk_records++;
}

static int static_pack_try_inner(StaticList *e, const Geometry *g, const Matrix *model, const V3 *normals)
{
    /* opening a frame can release groups: hold pack references only after it, with the cache arena up (persona4-portable fork, b651) */
    if (!in_frame || !p4_arena_active())
        return 0;
    wp_mark(-1);
    wp_calls += wp_on;
    if (sg_head != sg_tail || disk_jobs_busy() || sg_retry_n || sg_plan_n) /* b574: refused groups again */
        static_group_service(); /* files the game opened since: their groups; b535: reads the disk thread finished */
    if (g->locked) { static_pack_drop(e); sp_why = 1; return 0; }
    if (!p4_static_pack || g->locked || g->numMorphTargets != 1 || g->numVertices < 1 || g->numVertices > 65535 ||
        !g->mesh->numMeshes || g->mesh->numMeshes > 32 || (g->flags & GEOMETRY_NATIVE) || p4_alpha_x2) { sp_why = 2; return 0; }
    /* b849 p4_uv_list: a UV-transformed geometry is drawn from its packet (draw_mesh_vertices composes the transform
       with the packet's UV decode). b852: its recorded pack list or world keep copies hold marker words for the UV
       scale/offset (sp_uv_take), written each frame (sl_uv_frame, wk_uv). Rotating transforms: RenderWare's body. */
    int uvg = !cutin_fits && matfx_geometry_uv(g);
    if (uvg && (!p4_uv_list || !matfx_geometry_uv_flat(g))) { sp_why = 17; return 0; }
    static_pack_load_index();
    StaticPackRef *r = static_pack_bind(e, g, normals);
    cull_atomic_field = r && r->group >= 0 && r->group < SG_SLOTS && sg[r->group].field; /* b818 rwsky.c cull_class */
    if (!r || (!r->h && !r->want)) { sp_why = !r ? 3 : 4; return 0; } /* 4: no packet (a refused row, or a miss) */
    int world = r->h && r->h->magic == P4ST_WORLD; /* made here: never a world packet */
    if (world && p4_exp_no_world) {
        /* b760: as without the packet (static lists, guard), for an A/B in one boot (b771-b776 p4_world_inside_list: removed) */
        wk_drop(e);
        static_pack_list_drop(e);
        sp_why = 4;
        return 0;
    }
    if (!world && p4_static_pack == 2) { sp_why = 5; return 0; }
    if (!world && (!render_state[RS_ZWRITE] || !render_state[RS_ZTEST] ||
        (sky_state[2] && (sky_state[2] & 0xff) != BLEND_NORMAL))) { sp_why = 6; return 0; }
    const Mesh *m = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    int modulate = (g->flags & 0x40) != 0, slim = gs_slim(g) != 0; /* b816: mesh indices gone (rw_slim.h) */
    for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
        int no = (!m[i].indices && !slim) || m[i].numIndices < 3 || m[i].numIndices > 65535 || !m[i].material ? 7 :
                 !world && m[i].material->colour >> 24 != 255 ? 8 : !normals && modulate && m[i].material->colour != 0xffffffff ? 9 :
                 matfx_env_entry(m[i].material) || (matfx_uv_matrix(m[i].material) && !uvg) ? 10 : /* b850: UV ones drawn live (uvg) */ (!world || !normals) && translucent_material(m[i].material, modulate) ? 11 : 0;
        if (no) { sp_why = no; return 0; }
    }
    if (!r->h) { /* drawable from a packet: make it, if this frame's budget allows */
        int made = static_build(r, g, normals);
        if (made <= 0) {
            sp_why = 12;
            return made;
        }
    }
    const P4StaticHeader *h = r->h;
    const P4StaticMesh *p = (const void *)((const char *)h + h->mesh_offset);
    const unsigned *lists[32];
    int verdict = P4ST_INSIDE, still_hit = 0;
    float near = *(const float *)((const char *)current_camera + CAMERA_NEAR);
    if (world) {
        if (*(const int *)((const char *)current_camera + CAMERA_PROJECTION) == 2) { sp_why = 13; return 0; }
        wp_mark(WP_CACHE);
        Mat4 projection;
        guard_matrix_cached(projection, model);
        verdict = p4_static_screen(h->lo, h->hi, projection, near, GUARD, 0, p4_static_near);
        if (verdict == P4ST_OUT) {
            e->stamp = cache_frame;
            static_pack_touch(r);
            static_world_out++;
            sp_why = 60; /* b555: culled by the packet's box */
            if (wd_watch) /* b854: the direct path tests the box itself next frames (WD_PACK), not RenderWare's body */
                wd_note(e, (const unsigned *)h, 0, model, normals, 2);
            return 1;
        }
        begin_frame();
        wp_mark(WP_CLASSIFY);
        /* b601: where the GE finds this packet's vertices (RAM, or the group's eDRAM copy) */
        static_world_delta = r->group < SG_SLOTS && sg[r->group].vlive ? sg[r->group].vram - (unsigned)sg[r->group].block : 0;
        if (verdict != P4ST_INSIDE) {
            WsKey wsk;
            int still = p4_world_still > 0 && !rtt_target, hit = 0;
            if (still) {
                ws_key(&wsk, projection, near);
                hit = ws_take(e, h, &wsk, lists);
            }
            if (!hit || p4_world_still_check) {
                const char *v0 = (const char *)(vertex_pool + vertex_used);
                LA_OPEN(la, LU_RUNS, e->atomic, g, model, normals != 0);
                LA(LC_RUNS, still ? LW_K_VIEW : LW_NEW);
                int ok = static_world_lists(h, p, projection, near, lists);
                LA_CLOSE(la);
                if (!ok) { sp_why = 14; return 0; }
                const char *v1 = (const char *)(vertex_pool + vertex_used);
                if (hit)
                    ws_check(e, h, lists, v0, v1); /* the computed lists are drawn */
                else if (still)
                    ws_note(e, h, &wsk, lists, v0, v1);
            }
            still_hit = hit && !p4_world_still_check;
            if (still_hit)
                LA_COUNT(LC_RUNS, LW_HIT);
        }
        wp_mark(WP_RUNS);
    } else {
        begin_frame();
        gu_mesh_begin();
        for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
            void **texture = m[i].material->texture;
            bind_raster(texture ? *texture : 0, GU_REPEAT);
            if (bound_alpha_min != 255) {
                sp_why = 15;
                { /* b575: which raster */
                    const Raster *t = texture ? *(Raster *const *)texture : 0;
                    int k = 0;
                    while (k < 4 && sp15[k].r && sp15[k].r != t)
                        k++;
                    if (k < 4 && !sp15[k].r) {
                        Sp15 *x = &sp15[k];
                        x->r = t, x->count = 0, x->nv = g->numVertices;
                        memcpy(x->name, (const char *)texture + 0x10, 23), x->name[23] = 0;
                        x->w = t ? t->width : 0, x->h = t ? t->height : 0, x->d = t ? t->depth : 0;
                        x->swz = t && t->originalPixels && swizzle_head(t->originalPixels);
                        x->amin = bound_alpha_min, x->amax = bound_alpha_max;
                        x->group = r->group, x->want = r->want, x->gen = (int)(sg_generation - r->gen); /* b579 */
                    }
                    if (k < 4)
                        sp15[k].count++;
                }
                return 0;
            }
        }
        float sphere[4];
        memcpy(sphere, g->morphTarget->sphere, sizeof sphere);
        sphere[3] += 0.25f;
        if (p4_guard_clip && guard_code && !replay_unguarded(model, sphere)) {
            guard_world_planes();
            if (!guard_sphere_world(model, sphere, near * 1.01f)) { sp_why = 16; return 0; }
        }
    }
    /* b531: a whole draw (world box inside, or a local entry past its guard test) is one recorded list: state and
       the per-mesh template CALLs, replayed as one CALL. The field's direct path (world_direct.h) learns it like any
       static list, so pack geometry no longer takes RenderWare's body every frame. */
    int whole = !world || verdict == P4ST_INSIDE;
    if (e->pack != h) {
        static_pack_drop_why = 0;
        static_pack_list_drop(e);
        static_pack_drop_why = 2;
    } /* another packet bound since: the old list may point into a freed group */
    if ((e->list && !e->pack) || e->meshes) { /* recorded or split before the group came: the pack draws it from now on */
        e->offline = 0;
        sl_drop(e);
        e->offline = r;
    }
    unsigned state = 0, bits = 0, materials = 0, lkey = 0, lhash = 0;
    int wait = 0; /* b900 sl_still */
    int live = live_on(normals); /* b895 */
    SceneLight now = {0};
    if (normals)
        now = scene_lights(), lhash = hash_words(2166136261u, &now, sizeof now);
    if (whole) {
        state = sl_state_key(), bits = sl_bits(), materials = sl_materials(g, live);
        if (!live && normals) /* b895: else outside the list */
            lkey = lhash;
        int why = !e->list || e->pack != h ? -1 : e->g != g || e->normals != normals ? 0 : e->camera != current_camera ? 1 :
                  e->state != state || e->bits != bits ? 2 : e->materials != materials ? 3 : e->light != lkey ? 4 :
                  !sl_tex_same(e, texture_generation) ? 5 : 6;
        if (why == 2 || why == 3)
            KC(kc_diff(0, &e->kc, g, bits, 0));
        sp_why = 40 + (why < 0 ? 7 : why); /* b554: 46 list hit, 40-45 the key that changed, 47 no list */
        if (why >= 0 && why < 6) {
            static_pack_list_why[why]++;
            wait = !sl_still(e, sl_inputs(e, g, normals, 0, state, bits, materials, lkey));
            static_pack_list_churn += wait;
        }
        LA(LC_PACK, why < 0 ? ((int)(e->retry - cache_frame) > 0 ? LW_P_CHURN : LW_NEW) : wait && e->vstill ? LW_P_CHURN : why == 0 ? LW_K_ARRAYS : why == 1 ? LW_K_CAMERA :
                    why == 2 ? (e->state != state ? LW_K_STATE : LW_K_BITS) : why == 3 ? LW_K_MATERIAL : why == 4 ? LW_K_LIGHT : why == 5 ? LW_K_TEX : LW_HIT);
        if (why == 6) {
            e->vstill = 0;
            if (wd_watch)
                wd_note(e, e->list, e->draws, model, normals, 0);
            begin_frame();
            gu_mesh_begin();
            set_camera();
            sl_model(e, model);
            live_call(e->list, e->live, &now, lhash);
            sl_forget();
            replay.valid = 0;
            mesh_draw_calls += e->draws;
            draws_since_stall += e->draws;
            if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
                stall_flush();
            e->stamp = cache_frame;
            static_pack_touch(r);
            static_pack_hits++, static_pack_list_hits++;
            LI(li_list(normals != 0, g->mesh->numMeshes));
            if (h->bits == 8) static_pack_s8++; else static_pack_s16++;
            return 1;
        }
    }
    unsigned wk_state = 0, wk_bits = 0, wk_materials = 0, wk_light = 0;
    int wk_rec = 0;
    if (world && !whole && p4_world_keep) {
        wk_state = sl_state_key(), wk_bits = sl_bits(), wk_materials = sl_materials(g, live);
        wk_light = live ? 0 : lhash;
        WorldKeep *x = e->wkeep;
        int same = x && x->h == h && x->g == g && x->normals == normals && x->camera == current_camera && x->state == wk_state &&
                   x->bits == wk_bits && x->materials == wk_materials && x->light == wk_light && sl_tex_same(&x->k, texture_generation);
        if (same && x->frame == cache_frame)
            wk_second++; /* drawn twice in a frame: the copy for this frame is taken */
        if (same)
            e->vstill = 0;
        else if (x) { /* b900; other keys now: the fast replays (static_pack_fast_ok, static_pack_batch_ok) do not look at the materials */
            wait = !sl_still(e, sl_inputs(&x->k, g, normals, 0, wk_state, wk_bits, wk_materials, wk_light));
            wk_waits += wait, x->farm = 0, x->barm = 0;
        }
        if (same)
            LA(LC_KEEP, x->frame == cache_frame ? LW_TWICE : LW_HIT);
        else
            LA(LC_KEEP, !x ? LW_NEW : wait && e->vstill ? LW_P_CHURN : x->camera != current_camera ? LW_K_CAMERA :
                        x->h != h || x->g != g || x->normals != normals ? LW_K_ARRAYS : x->state != wk_state ? LW_K_STATE : x->bits != wk_bits ? LW_K_BITS :
                        x->materials != wk_materials ? LW_K_MATERIAL : x->light != wk_light ? LW_K_LIGHT : LW_K_TEX);
        if (same && x->frame == cache_frame)
            ;
        else if (same) { /* replay: model, then the copy with this frame's run lists */
            x->frame = cache_frame;
            begin_frame();
            gu_mesh_begin();
            set_camera();
            StaticList decode = { .q_scale=h->scale };
            memcpy(decode.q_centre, h->centre, sizeof decode.q_centre);
            sl_model(&decode, model);
            unsigned *c = x->copy[cache_frame % 3];
            for (int q = 0; q < x->patches; q++) {
                int i = x->mesh[q];
                unsigned t = (unsigned)(lists[i] ? lists[i] : wk_ret[i]);
                c[x->at[q]] = 0x10u << 24 | (t >> 8 & 0xf0000);
                c[x->at[q] + 1] = 0x0Au << 24 | (t & 0xffffff);
            }
            wk_uv(x, c); /* b852 */
            sceKernelDcacheWritebackRange(c, x->words * 4);
            live_call(c, x->live, &now, lhash);
            sl_forget();
            replay.valid = 0;
            mesh_draw_calls += x->draws;
            draws_since_stall += x->draws;
            if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
                stall_flush();
            e->stamp = cache_frame;
            static_pack_touch(r);
            static_pack_hits++;
            if (h->bits == 8) static_pack_s8++; else static_pack_s16++;
            wk_hits++;
            sp_why = 63; /* b556: replayed */
            LI(li_list(normals != 0, g->mesh->numMeshes));
            if (sp_fast_key && still_hit && e->wstill) { /* b811: arm static_pack_fast */
                x->fws = e->wstill, x->fcam = sp_fast_key, x->fepoch = ws_epoch, x->fdelta = static_world_delta;
                x->fopts = ws_opts(), x->farm = 1;
            } else
                x->farm = 0;
            x->barm = sp_fast_key != 0, x->bcam = sp_fast_key;
            if (wd_watch)
                wd_note(e, (const unsigned *)h, x->draws, model, normals, 2);
            wp_mark(WP_MESHES);
            return 1;
        } else
            wk_rec = !wait && list_room_id(LK_WORLD, e->atomic, g, 0);
    }
    unsigned *from = 0, late = late_queued, calls = mesh_draw_calls;
    int uv_on_saved = sl_uv_on; /* b852 */
    if (whole && !wait && (int)(e->retry - cache_frame) <= 0 && list_room_id(LK_WORLD, e->atomic, g, 0)) { /* record from a forgotten state, as sl_draw; the camera and the fog stay outside */
        begin_frame();
        gu_mesh_begin();
        set_camera();
        if (live)
            live_dirs(&now, lhash);
        sl_forget();
        replay.valid = 0;
        from = gu_list->current;
        sl_recording = 1, sl_ntex = 0;
        sl_uv_on = uvg, sl_uv_n = 0; /* b852: UV marker words in the record */
        gu_object_stack_depth++; /* no stall-address update inside the words */
        sp_why = 50; /* b554: recorded now */
    } else if (wk_rec) { /* b556: a crossing packet's words, recorded as the whole path does */
        wk_ret_init();
        begin_frame();
        gu_mesh_begin();
        set_camera();
        if (live)
            live_dirs(&now, lhash);
        sl_forget();
        replay.valid = 0;
        from = gu_list->current;
        sl_recording = 1, sl_ntex = 0;
        sl_uv_on = uvg, sl_uv_n = 0; /* b852: UV marker words in the record */
        gu_object_stack_depth++;
    } else if (whole)
        sp_why = wait || (int)(e->retry - cache_frame) > 0 ? 51 : 52; /* 51: churn wait, 52: no list room */
    mesh_model_begin = 0;
    SceneLight light = mesh_state(model, normals != 0);
    unsigned *m0 = mesh_model_begin;
    StaticList decode = { .q_scale=h->scale };
    memcpy(decode.q_centre, h->centre, sizeof decode.q_centre);
    sl_model(&decode, model);
    unsigned *m1 = gu_list->current;
    bind_texscale(h->uv);
    draw_uv_decode = h->uv; /* b849 */
    wp_mark(WP_STATE);
    draw_prelit = g->preLit, draw_count = g->numVertices, draw_alpha_known = 1, draw_prelit_min = r->alpha[0];
    draw_fixed_alpha = r->alpha;
    draw_site = DS_SLPLAY;
    draw_material_ge = 0;
    for (unsigned i = 0; i < h->meshes; i++) {
        const unsigned *commands = world && verdict != P4ST_INSIDE ? lists[i] : (const void *)((const char *)h + p[i].commands);
        if (!commands && wk_rec)
            commands = wk_ret[i]; /* b556: every mesh's state in the record; its CALL patched each frame */
        if (!commands) continue;
        void **texture = m[i].material->texture;
        bind_mask(m[i].material->colour >> 24);
        bind_raster(texture ? *texture : 0, GU_REPEAT);
        /* b605 p4_vram_lists: a packet's own template from the eDRAM copy; run lists are this frame's, in RAM */
        p4_static_list_delta = 0;
        if (p4_vram_lists && r->group < SG_SLOTS && sg[r->group].vlive && (unsigned)commands - (unsigned)sg[r->group].block < sg[r->group].bytes) {
            p4_static_list_delta = sg[r->group].vram - (unsigned)sg[r->group].block;
            commands = (const void *)((const char *)commands + p4_static_list_delta);
        }
        draw_static_template = commands;
        draw_mesh_vertices(world ? GU_TRIANGLES : p[i].prim, p[i].vtype, p[i].count,
            p[i].index ? (const char *)h + p[i].index : 0, (const char *)h + p[i].vertex, m[i].material, modulate, &light);
        draw_static_template = 0;
        if (world && verdict == P4ST_INSIDE) static_world_calls++, static_world_words += p[i].words;
    }
    draw_fixed_alpha = 0;
    draw_site = DS_OTHER;
    wp_mark(WP_MESHES);
    draw_uv_decode = 0;
    bind_texscale(0);
    if (from && wk_rec) {
        gu_object_stack_depth--;
        sl_recording = 0;
        wk_keep(e, h, from, m0 ? m0 : m1, m1, gu_list->current, lists, mesh_draw_calls - calls, wk_state, wk_bits, wk_materials, wk_light, normals, g);
        sl_inline(); /* b891 */
        LA_RES(e->wkeep ? LR_RECORDED : LR_KEEP);
        from = 0;
        if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
            stall_flush();
    }
    if (from) {
        gu_object_stack_depth--;
        sl_recording = 0;
        static_pack_drop_why = 1;
        static_pack_list_drop(e); /* a list for other keys must not stay behind for the direct path */
        static_pack_drop_why = 2;
        if (late_queued == late)
            static_pack_keep(e, h, from, m0 ? m0 : m1, m1, gu_list->current, mesh_draw_calls - calls);
        else
            static_pack_list_refused++, sp_why = 53; /* b554: recorded, refused (a late draw inside) */
        sl_inline(); /* b891 */
        if (e->pack == h) {
            LA_RES(LR_RECORDED);
            e->g = g, e->normals = normals, e->camera = current_camera, e->state = state, e->bits = bits;
            e->materials = materials, e->light = lkey, e->texgen = texture_generation;
            KC(kc_take(&e->kc, g, bits, 0));
            sl_tex_keep(e);
        }
        if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
            stall_flush();
    }
    sl_uv_on = uv_on_saved;
    replay.valid = 0;
    e->stamp = cache_frame;
    static_pack_touch(r);
    static_pack_hits++;
    if (h->bits == 8) static_pack_s8++; else static_pack_s16++;
    if (world)
        sp_why = whole ? 62 : 61; /* b555: drawn from the packet (61: crossing) */
    if (wd_watch && world && (!whole || !(e->list && e->pack == h))) /* b538: world_direct.h keeps this atomic as WD_PACK (list: the header); b854: also a whole one left without a pack list (no list room, refused) */
        wd_note(e, (const unsigned *)h, mesh_draw_calls - calls, model, normals, 2);
    wp_mark(WP_TAIL);
    return 1;
}
/* b816: a geometry a world packet drew (recorded, replayed or culled by its box) may go slim (rw_slim.h) */
static int static_pack_try(StaticList *e, const Geometry *g, const Matrix *model, const V3 *normals)
{
    gs_exercise_tick();
    int drawn = static_pack_try_inner(e, g, model, normals);
    StaticPackRef *r = e->offline;
    if (p4_rw_slim && drawn > 0 && r && !r->slim_tried && r->h && r->h->magic == P4ST_WORLD)
        gs_try((Geometry *)g, r, normals);
    return drawn;
}

/* b815: x's rasters against those changed since it was confirmed (world_direct.h wd_tex_same's ring); all of them
   (sl_tex_same) when the ring lost some */
static int wk_tex_same(WorldKeep *x)
{
    if (x->k.texgen == texture_generation)
        return 1;
    if (x->tepoch == texture_epoch && !rgen_full && x->k.ntex != 255 && (x->k.tex || !x->k.ntex) &&
        (rchg_n < RCHG || rchg[rchg_n & (RCHG - 1)].gen <= x->k.texgen + 1)) {
        int hit = 0;
        for (unsigned k = 0; k < RCHG && k < rchg_n && !hit; k++)
            if (rchg[k].gen > x->k.texgen)
                for (int t = 0; t < x->k.ntex; t++)
                    hit |= x->k.tex[t] == rchg[k].r;
        if (!hit) {
            x->k.texgen = texture_generation;
            return 1;
        }
    }
    if (!sl_tex_same(&x->k, texture_generation))
        return 0;
    x->k.texgen = texture_generation, x->tepoch = texture_epoch;
    return 1;
}

/* b811 p4_world_fast: 1 the armed copy may be replayed now (static_pack_fast_emit), 0 the full path (static_pack_try).
   b815: state and slbits are the caller's sl_state_key() and sl_bits() of this moment (world direct's pass keys); the
   material key is world direct's recheck. A copy said yes to is taken for this frame (a second draw: the full path). */
static int static_pack_fast_ok(StaticList *e, const Geometry *g, const V3 *normals, unsigned camkey, unsigned state, unsigned slbits)
{
    StaticPackRef *r = e->offline;
    WorldKeep *x = e->wkeep;
    const WorldStill *ws = e->wstill;
    if (!p4_world_fast || !x || !x->farm || !r || !r->h || !ws || !in_frame || !p4_arena_active())
        return 0;
    const P4StaticHeader *h = r->h;
    unsigned delta = r->group < SG_SLOTS && sg[r->group].vlive ? sg[r->group].vram - (unsigned)sg[r->group].block : 0;
    int why = x->fepoch != ws_epoch ? 1 : x->fcam != camkey ? 2 : x->fws != ws ? 3 : ws->magic != WS_MAGIC || ws->h != h || !ws->block ? 4 :
              x->h != h || x->g != g ? 5 : x->normals != normals ? 6 : x->camera != current_camera ? 7 : x->frame == cache_frame ? 8 :
              x->fdelta != delta ? 9 : x->fopts != ws_opts() ? 10 : !p4_world_keep || p4_world_still <= 0 || p4_world_still_check ? 11 :
              rtt_target ? 12 : sg_head != sg_tail ? 13 : sg_retry_n ? 14 : g->locked ? 15 :
              !p4_static_pack || p4_exp_no_world ? 16 : x->state != state ? 17 : /* b812: the recorded state words */
              x->bits != slbits ? 18 : !wk_tex_same(x) ? 19 : 0;
    if (why) {
        SY(sy_fast[why]++);
        wk_fast_miss++;
        return 0;
    }
    x->frame = cache_frame;
    return 1;
}

/* b843 p4_world_batch: 1 the kept words may be drawn this frame with run lists made by static_pack_batch_lists. As
   static_pack_fast_ok without the still copy; the light key is world direct's. Pending group work: the full path. */
static int static_pack_batch_ok(StaticList *e, const Geometry *g, const V3 *normals, unsigned camkey, unsigned state, unsigned slbits)
{
    const StaticPackRef *r = e->offline;
    WorldKeep *x = e->wkeep;
    if (!p4_world_batch || !x || !x->barm || x->bcam == camkey || !r || !r->h || !in_frame || !p4_arena_active())
        return 0;
    if (x->h != r->h || x->g != g || x->normals != normals || x->camera != current_camera || x->frame == cache_frame || x->state != state ||
        x->bits != slbits || g->locked || !p4_world_keep || p4_static_pack != 1 || p4_exp_no_world || p4_alpha_x2 || p4_world_still_check ||
        rtt_target || sg_head != sg_tail || sg_retry_n || sg_plan_n || disk_jobs_busy() || !wk_tex_same(x))
        return 0;
    x->bcam = camkey;
    return 1;
}

/* this frame's run lists of a packet static_pack_batch_ok took, patched into its copy. 1: ready for
   static_pack_fast_emit, 0: wholly outside, -1: no room (the caller draws the body) */
static int static_pack_batch_lists(StaticList *e, const Matrix *model)
{
    StaticPackRef *r = e->offline;
    WorldKeep *x = e->wkeep;
    const P4StaticHeader *h = r->h;
    const unsigned *lists[32];
    float near = *(const float *)((const char *)current_camera + CAMERA_NEAR);
    Mat4 projection;
    guard_matrix_cached(projection, model);
    int verdict = p4_static_screen(h->lo, h->hi, projection, near, GUARD, 0, p4_static_near);
    if (verdict == P4ST_OUT) {
        e->stamp = cache_frame;
        static_pack_touch(r);
        static_world_out++;
        return 0;
    }
    if (verdict == P4ST_INSIDE)
        x->barm = 0; /* right this way too; the next frame's full path takes the recorded whole list */
    static_world_delta = r->group < SG_SLOTS && sg[r->group].vlive ? sg[r->group].vram - (unsigned)sg[r->group].block : 0;
    if (!static_world_lists(h, (const void *)((const char *)h + h->mesh_offset), projection, near, lists)) {
        x->barm = 0;
        return -1;
    }
    unsigned *c = x->copy[cache_frame % 3];
    for (int q = 0; q < x->patches; q++) {
        unsigned t = (unsigned)(lists[x->mesh[q]] ? lists[x->mesh[q]] : wk_ret[x->mesh[q]]);
        c[x->at[q]] = 0x10u << 24 | (t >> 8 & 0xf0000);
        c[x->at[q] + 1] = 0x0Au << 24 | (t & 0xffffff);
    }
    wk_uv(x, c); /* b852 */
    sceKernelDcacheWritebackRange(c, x->words * 4);
    x->frame = cache_frame;
    x->farm = 0; /* the still copy is not this view's */
    wk_batch++;
    return 1;
}

/* the copy said yes to by static_pack_fast_ok, replayed (in the same frame, no body drawn since); b843 patched: its run
   lists are already in (static_pack_batch_lists) */
static void static_pack_fast_emit(StaticList *e, const Matrix *model, int patched, const SceneLight *light, unsigned lkey)
{
    gs_exercise_tick();
    StaticPackRef *r = e->offline;
    cull_atomic_field = r->group >= 0 && r->group < SG_SLOTS && sg[r->group].field; /* b818 */
    WorldKeep *x = e->wkeep;
    const WorldStill *ws = e->wstill;
    const P4StaticHeader *h = r->h;
    begin_frame();
    gu_mesh_begin();
    set_camera();
    StaticList decode = { .q_scale=h->scale };
    memcpy(decode.q_centre, h->centre, sizeof decode.q_centre);
    sl_model(&decode, model);
    unsigned *c = x->copy[cache_frame % 3];
    int dirty = 0;
    for (int q = 0; !patched && q < x->patches; q++) {
        int i = x->mesh[q];
        unsigned t = (unsigned)(ws->list[i] ? ws->list[i] : wk_ret[i]);
        unsigned w0 = 0x10u << 24 | (t >> 8 & 0xf0000), w1 = 0x0Au << 24 | (t & 0xffffff);
        if (c[x->at[q]] != w0 || c[x->at[q] + 1] != w1)
            c[x->at[q]] = w0, c[x->at[q] + 1] = w1, dirty = 1;
    }
    if (x->uv && !patched)
        wk_uv(x, c), dirty = 1; /* b852 */
    if (dirty)
        sceKernelDcacheWritebackRange(c, x->words * 4);
    live_call(c, x->live, light, lkey);
    sl_forget();
    replay.valid = 0;
    mesh_draw_calls += x->draws;
    draws_since_stall += x->draws;
    if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
        stall_flush();
    e->stamp = cache_frame;
    static_pack_touch(r);
    static_pack_hits++;
    if (h->bits == 8) static_pack_s8++; else static_pack_s16++;
    wk_hits++, wk_fast += !patched;
    LI_DRAW((const Geometry *)x->g, x->normals != 0); /* b892 */
    LI(li_list(x->normals != 0, ((const Geometry *)x->g)->mesh->numMeshes));
    sp_why = 64; /* b811: replayed by static_pack_fast */
    if (p4_rw_slim && r->g && !r->slim_tried)
        gs_try((Geometry *)r->g, r, 0); /* b817: geometry the fast replay met first */
}

static void static_pack_report(void)
{
    vram_pool_report();
    gs_report(); /* b816 */
    if (p4_world_still || ws_hits || ws_stores)
        p4_log("world still %d per 256 frames: hits %u misses %u stores %u refused %u gated %u checks %u diffs %u; held %u entries %u bytes, peak %u, accounting %u\n",
               p4_world_still, ws_hits, ws_misses, ws_stores, ws_refused, ws_gated, ws_checks, ws_diffs, ws_entries, ws_held_bytes, ws_peak, ws_acct_bad);
    ws_hits = ws_misses = ws_stores = ws_refused = ws_gated = ws_checks = ws_diffs = ws_diff_logged = 0;
    if (p4_static_pack || static_pack_hits || static_pack_bad)
        p4_log("static pack %d hits %u (list %u) s8 %u s16 %u misses %u bad %u checks %u diffs %u per 256; lists %u refused %u churn %u drops %u/%u/%u why g/cam/st/mat/l/tex %u/%u/%u/%u/%u/%u\n",
            p4_static_pack, static_pack_hits, static_pack_list_hits, static_pack_s8, static_pack_s16, static_pack_misses, static_pack_bad,
            static_pack_checks, static_pack_diffs, static_pack_lists, static_pack_list_refused, static_pack_list_churn, static_pack_list_drops[0], static_pack_list_drops[1], static_pack_list_drops[2],
            static_pack_list_why[0], static_pack_list_why[1], static_pack_list_why[2], static_pack_list_why[3], static_pack_list_why[4],
            static_pack_list_why[5]);
    if (static_pack_list_churn) /* b859: the why counters, cut off the line above */
        p4_log("pack list keys g/cam/st/mat/l/tex %u/%u/%u/%u/%u/%u\n",
               static_pack_list_why[0], static_pack_list_why[1], static_pack_list_why[2], static_pack_list_why[3], static_pack_list_why[4],
               static_pack_list_why[5]);
    if (lt_checks)
        p4_log("list check %u lists, %u differ\n", lt_checks, lt_diffs);
    lt_checks = lt_diffs = 0;
    kc_report();
    static_pack_list_hits = static_pack_lists = static_pack_list_refused = static_pack_list_churn = 0;
    memset(static_pack_list_why, 0, sizeof static_pack_list_why);
    memset(static_pack_list_drops, 0, sizeof static_pack_list_drops);
    if (sg_loads || sg_freed || sg_refused || sg_live_bytes) {
        p4_log("static pack groups: %u KB held; loaded %u (%u KB, %u ms) freed %u (trimmed %u) refused %u per 256 frames; chunked %u (%u blocks), %u blocks held\n",
               sg_live_bytes >> 10, sg_loads, sg_load_bytes >> 10, sg_load_us / 1000, sg_freed, sg_trimmed, sg_refused, sg_chunked,
               sg_chunk_blocks, sg_chunk_live);
        sg_chunked = sg_chunk_blocks = 0;
        if (p4_group_heap_kb > 0 || sg_heap_taken) { /* b817 */
            unsigned hb, hn = sg_heap_held(&hb);
            p4_log("static pack groups in the heap (p4_group_heap_kb %d): %u blocks %u KB held; taken %u, heap short %u since boot\n",
                   p4_group_heap_kb, hn, hb >> 10, sg_heap_taken, sg_heap_short);
        }
        if (sg_reloads || sg_scene_freed || sg_quar_checked || p4_group_quarantine)
            static_group_totals(); /* b770 */
    }
    if (sg_retry_n || sg_retried || sg_retry_lost) /* b574 */
        p4_log("static pack group retry %d: waiting %u retried %u given up %u\n", p4_static_group_retry, sg_retry_n, sg_retried,
               sg_retry_lost);
    sg_retried = sg_retry_lost = 0;
    sg_loads = sg_load_bytes = sg_load_us = sg_freed = sg_refused = sg_trimmed = 0;
    for (int k = 0; k < 4 && sp15[k].r; k++) /* b575 */
        p4_log("static pack alpha refusal: texture %s raster %p %dx%d d%d swizzled %d alpha %d..%d geometry v%d group %d want %d gens %d, %u times\n",
               sp15[k].name, (const void *)sp15[k].r, sp15[k].w, sp15[k].h, sp15[k].d, sp15[k].swz, sp15[k].amin, sp15[k].amax,
               sp15[k].nv, sp15[k].group, sp15[k].want, sp15[k].gen, sp15[k].count);
    memset(sp15, 0, sizeof sp15);
    static_local_report();
    if (p4_static_pack && (static_world_out || static_world_calls || static_world_words))
        p4_log("static world per 256 frames: culled %u whole calls %u runs %u ranges %u merged %u CPU clip runs %u (short edges spared %u) cut tris %u list words %u inplace %d bad %u\n",
               static_world_out, static_world_calls, static_world_runs, static_world_ranges, static_world_merged, static_world_clips, sw_short, static_world_cut_tris,
               static_world_words, p4_world_inplace, static_world_inplace_bad);
    static_world_out = static_world_calls = static_world_clips = static_world_words = static_world_inplace_bad = sw_short = 0;
    if (p4_world_keep)
        p4_log("world keep per 256 frames: replays %u recorded %u refused %u second draws %u waits %u; fast %d %u missed %u; batch %d %u body %u\n", wk_hits,
               wk_records, wk_refused, wk_second, wk_waits, p4_world_fast, wk_fast, wk_fast_miss, p4_world_batch, wk_batch, wk_batch_body);
    wk_hits = wk_records = wk_refused = wk_second = wk_waits = wk_fast = wk_fast_miss = wk_batch = wk_batch_body = 0;
#ifdef P4_HW_PROFILE
    if (p4_still_why) {
        unsigned *f = sy_fast;
        p4_log("still why fast: epoch %u camkey %u copy %u dead %u geo %u normals %u camera %u second %u delta %u opts %u sw %u rtt %u queue %u retry %u locked %u pack %u state %u bits %u tex %u\n",
               f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15], f[16], f[17], f[18], f[19]);
        p4_log("still why lists: first %u same %u matrix %u near %u delta %u target %u opts %u; matrix change <1e-6 %u <1e-5 %u <1e-4 %u <1e-3 %u <1e-2 %u <0.1 %u <1 %u more %u; epoch bumps drop %u store %u keep %u; camera key changes %u\n",
               sy_ws[0], sy_ws[1], sy_ws[2], sy_ws[3], sy_ws[4], sy_ws[5], sy_ws[6], sy_dec[0], sy_dec[1], sy_dec[2], sy_dec[3], sy_dec[4], sy_dec[5],
               sy_dec[6], sy_dec[7], sy_epoch[0], sy_epoch[1], sy_epoch[2], sy_cam);
        p4_log("still why moved: <1e-6 %u <1e-5 %u <1e-4 %u <1e-3 %u <1e-2 %u <0.1 %u <1 %u more %u; top %p %u, %p %u, %p %u, %p %u\n",
               sy_mv[0], sy_mv[1], sy_mv[2], sy_mv[3], sy_mv[4], sy_mv[5], sy_mv[6], sy_mv[7], sy_mvg[0], sy_mvn[0], sy_mvg[1], sy_mvn[1],
               sy_mvg[2], sy_mvn[2], sy_mvg[3], sy_mvn[3]);
    }
    memset(sy_fast, 0, sizeof sy_fast), memset(sy_ws, 0, sizeof sy_ws), memset(sy_dec, 0, sizeof sy_dec);
    memset(sy_epoch, 0, sizeof sy_epoch), memset(sy_mv, 0, sizeof sy_mv), memset(sy_mvg, 0, sizeof sy_mvg), memset(sy_mvn, 0, sizeof sy_mvn);
    sy_cam = 0;
#endif
    static_world_runs = static_world_ranges = static_world_merged = static_world_cut_tris = 0;
    static_world_clip_report();
    static_pack_hits = static_pack_s8 = static_pack_s16 = static_pack_misses = static_pack_bad = static_pack_checks = static_pack_diffs = 0;
}
