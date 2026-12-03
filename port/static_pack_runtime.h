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
int p4_static_pack = 1, p4_static_pack_check = 0;
/* 1: b451 rule, a world box reaching the near plane goes to the CPU clip; 0: the GE clips it (ICO). b454: 1 again,
   0 showed bright cloud bands on the PSP (b453 Heaven bridge: 65 ms vs 79 ms, both far above the 40 ms base) */
int p4_static_near = 1;
/* SG_IDLE: frames a group must go undrawn before it may be freed for room; past the GE's lag (lists run at most two
   frames late), so its block goes at once. ponytail: an evicted group comes back only when the game opens its file
   again; its geometry meanwhile takes the static lists. A key -> group index would bring it back if that shows. */
enum { SG_SLOTS = 64, SG_QUEUE = 64, SG_IDLE = 8 };
typedef struct { unsigned path, part, bytes, count, used; char *block; int loading;
                 unsigned vram, vram_bytes; unsigned char vlive, vram_bad, vram_full; /* b601 vram_pool.h */ } StaticGroupSlot; /* part 0: the PC pack; n + 1: made here, part n; loading: b535 read in flight (block 0 until it is in) */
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
} StaticPackRef;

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
    unsigned state, bits, materials, light, draws, frame, built, churn, retry;
    StaticList k; /* raster keys only (sl_tex_keep / sl_tex_same) */
} WorldKeep;
static unsigned wk_hits, wk_records, wk_refused, wk_second, wk_churned;
static unsigned wk_ret[32][4] __attribute__((aligned(16))); /* a RET per mesh: its CALLs stay told apart */
static void wk_ret_init(void)
{
    if (wk_ret[0][0])
        return;
    for (int i = 0; i < 32; i++)
        wk_ret[i][0] = 0x0Bu << 24;
    sceKernelDcacheWritebackRange(wk_ret, sizeof wk_ret);
}
static void wk_drop(StaticList *e)
{
    WorldKeep *x = e->wkeep;
    if (!x)
        return;
    for (int i = 0; i < 3; i++)
        sl_bury(x->copy[i]); /* the GE may still read them for a few frames */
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
    sl_bytes -= e->bytes;
    sl_bury(e->list);
    free(e->tex), e->tex = 0, e->ntex = 0;
    e->list = 0, e->words = e->bytes = e->draws = 0, e->q_scale = 0, e->pack = 0;
}
static void static_pack_drop(StaticList *e)
{
    StaticPackRef *r = e->offline;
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
}

/* files.c ADXF_Open, on whichever thread opens the file; field: a field pack part (field/pack/*.p0x) */
void p4_static_group_request(unsigned path, int field)
{
    if (!p4_static_pack)
        return;
    int intr = pspSdkDisableInterrupts();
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
    p4_log("static pack: %u file groups\n", sg_rows);
    return 1;
}

/* the group's bindings dropped and its block freed now: callers make sure the GE no longer reads it (undrawn for
   SG_IDLE frames, or the GE idle before a movie) */
static void vp_group_gone(int i); /* b601 vram_pool.h */
static void static_group_free(int i)
{
    vp_group_gone(i);
    static_pack_drop_group(i);
    free(sg[i].block);
    sg_live_bytes -= sg[i].bytes, sg_freed++;
    memset(&sg[i], 0, sizeof sg[i]);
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
            if (sg[i].block && cache_frame - sg[i].used >= SG_IDLE && (old < 0 || (int)(sg[i].used - sg[old].used) < 0))
                old = i;
        if (old < 0) {
            sg_refused++;
            return 0;
        }
        static_group_free(old);
        if (*slot < 0)
            *slot = old;
    }
    return block;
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
        if (fine) {
            uint32_t hash[2] = { 2166136261u, 5381 };
            p4_static_hash(hash, block + x->offset, x->bytes);
            fine = hash[0] == x->hash && p4_static_validate(block + x->offset, x->bytes);
        }
        if (fine)
            p4_static_relocate(block + x->offset, (unsigned)(block + x->offset));
        else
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
    sg[slot] = (StaticGroupSlot){ path, part, bytes, count, cache_frame, block, 0 };
    sg_live_bytes += bytes;
    sg_generation++;
    static_pack_bad += bad;
    sg_loads++, sg_load_bytes += bytes, sg_load_us += us;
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
static SceUID sg_fd = -1; /* the disk thread's */
static unsigned sg_async, sg_async_us_max;
static void static_group_read_work(void *arg)
{
    StaticGroupRead *q = arg;
    unsigned t0 = sceKernelGetSystemTimeLow();
    if (sg_fd < 0)
        sg_fd = sceIoOpen(p4_path("p4static.bin"), PSP_O_RDONLY, 0);
    q->ok = sg_fd >= 0 && sceIoLseek32(sg_fd, q->offset, PSP_SEEK_SET) == (int)q->offset &&
            sceIoRead(sg_fd, q->block, q->bytes) == (int)q->bytes;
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
static void static_group_load(unsigned path);
static void static_group_retry_due(void)
{
    for (unsigned i = 0; i < sg_retry_n; i++)
        if ((int)(cache_frame - sg_retry[i].at) >= 0) {
            unsigned path = sg_retry[i].path;
            sg_retry[i] = sg_retry[--sg_retry_n]; /* static_group_load notes it again if it is refused again */
            sg_retried++;
            static_group_load(path);
            return; /* one a frame */
        }
}

static void static_group_load(unsigned path)
{
    for (int i = 0; i < SG_SLOTS; i++)
        if ((sg[i].block || sg[i].loading) && sg[i].path == path && !sg[i].part) {
            sg[i].used = cache_frame;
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
    disk_job_post(static_group_read_work, static_group_read_finish, q);
}

#include "static_build.h"

static void static_group_service(void)
{
    disk_jobs_reap();
    int pack = static_pack_load_index();
    if (pack && sg_retry_n)
        static_group_retry_due(); /* b574 */
    while (sg_head != sg_tail) {
        unsigned path = sg_queue[sg_head % SG_QUEUE], field = sg_qfield[sg_head % SG_QUEUE];
        sg_head++;
        if (pack)
            static_group_load(path);
        else if (field && p4_static_build_us > 0)
            static_local_switch(path);
    }
}

/* before a movie, with the GE idle: every group and made entry goes, and is queued again for when the 3D comes back */
static unsigned static_group_release_all(void)
{
    disk_jobs_drain(); /* reads in flight land first */
    unsigned before = sg_live_bytes + sb_live_bytes;
    static_local_release();
    for (int i = 0; i < SG_SLOTS; i++)
        if (sg[i].block) {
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
                const P4StaticHeader *cand = (const void *)(sg[i].block + index[lo].offset);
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
static int static_pack_keep(StaticList *e, const P4StaticHeader *h, const unsigned *from, const unsigned *m0, const unsigned *m1,
                            const unsigned *to, unsigned draws)
{
    int a = m0 - from, n = a + (to - m1);
    unsigned bytes = (n + 1) * 4;
    unsigned *list = from <= m0 && m0 <= m1 && m1 <= to && n > 0 && n <= 4096 &&
                     sl_bytes + bytes <= (unsigned)p4_static_list_budget ? memalign(16, bytes) : 0;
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
    sceKernelDcacheWritebackRange(list, bytes);
    static_pack_list_drop(e);
    e->list = list, e->words = n + 1, e->bytes = bytes, e->draws = draws, e->built = cache_frame, e->pack = h;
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
    WorldKeep *old = e->wkeep;
    unsigned retry = 0, churn = 0;
    if (old) { /* keys that keep changing: the plain path a while (as the whole path's churn) */
        churn = cache_frame - old->built < 8 ? old->churn + 1 : 0;
        if (churn >= 3)
            retry = cache_frame + 256, churn = 0, wk_churned++;
    }
    wk_drop(e);
    unsigned bytes = (n + 1) * 4;
    if (!(from <= m0 && m0 <= m1 && m1 <= to && n > 0 && n <= 4096 && h->meshes <= 32) ||
        sl_bytes + bytes * 3 + sizeof(WorldKeep) > (unsigned)p4_static_list_budget) {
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
    x->copy[0] = w;
    for (int i = 1; i < 3; i++) {
        if (!(x->copy[i] = memalign(16, bytes))) {
            for (int j = 0; j < i; j++)
                free(x->copy[j]);
            free(x);
            wk_refused++;
            return;
        }
        memcpy(x->copy[i], w, bytes);
    }
    x->h = h, x->g = g, x->normals = normals, x->camera = current_camera, x->words = n + 1, x->bytes = bytes, x->draws = draws;
    x->state = state, x->bits = bits, x->materials = materials, x->light = light;
    x->frame = cache_frame, x->built = cache_frame, x->churn = churn, x->retry = retry;
    x->k.texgen = texture_generation;
    sl_tex_keep(&x->k);
    e->wkeep = x;
    sl_bytes += bytes * 3 + sizeof *x;
    wk_records++;
}

static int static_pack_try(StaticList *e, const Geometry *g, const Matrix *model, const V3 *normals)
{
    wp_mark(-1);
    wp_calls += wp_on;
    if (sg_head != sg_tail || disk_jobs_busy() || sg_retry_n) /* b574: refused groups again */
        static_group_service(); /* files the game opened since: their groups; b535: reads the disk thread finished */
    if (g->locked) { static_pack_drop(e); sp_why = 1; return 0; }
    if (!p4_static_pack || g->locked || g->numMorphTargets != 1 || g->numVertices < 1 || g->numVertices > 65535 ||
        !g->mesh->numMeshes || g->mesh->numMeshes > 32 || (g->flags & GEOMETRY_NATIVE) || p4_alpha_x2) { sp_why = 2; return 0; }
    static_pack_load_index();
    StaticPackRef *r = static_pack_bind(e, g, normals);
    if (!r || (!r->h && !r->want)) { sp_why = !r ? 3 : 4; return 0; } /* 4: no packet (a refused row, or a miss) */
    int world = r->h && r->h->magic == P4ST_WORLD; /* made here: never a world packet */
    if (!world && p4_static_pack == 2) { sp_why = 5; return 0; }
    if (!world && (!render_state[RS_ZWRITE] || !render_state[RS_ZTEST] ||
        (sky_state[2] && (sky_state[2] & 0xff) != BLEND_NORMAL))) { sp_why = 6; return 0; }
    const Mesh *m = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    int modulate = (g->flags & 0x40) != 0;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
        int no = !m[i].indices || m[i].numIndices < 3 || m[i].numIndices > 65535 || !m[i].material ? 7 :
                 !world && m[i].material->colour >> 24 != 255 ? 8 : !normals && modulate && m[i].material->colour != 0xffffffff ? 9 :
                 matfx_env_entry(m[i].material) ? 10 : (!world || !normals) && translucent_material(m[i].material, modulate) ? 11 : 0;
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
    int verdict = P4ST_INSIDE;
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
            if (wd_watch && p4_world_learn_out)
                wd_note(e, (const unsigned *)h, 0, model, normals, 2);
            return 1;
        }
        begin_frame();
        wp_mark(WP_CLASSIFY);
        /* b601: where the GE finds this packet's vertices (RAM, or the group's eDRAM copy) */
        static_world_delta = r->group < SG_SLOTS && sg[r->group].vlive ? sg[r->group].vram - (unsigned)sg[r->group].block : 0;
        if (verdict != P4ST_INSIDE && !static_world_lists(h, p, projection, near, lists)) { sp_why = 14; return 0; }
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
    unsigned state = 0, bits = 0, materials = 0, lkey = 0;
    if (whole) {
        state = sl_state_key(), bits = sl_bits(), materials = sl_material_key(g);
        if (normals) {
            SceneLight l = scene_lights();
            lkey = hash_words(2166136261u, &l, sizeof l);
        }
        int why = !e->list || e->pack != h ? -1 : e->g != g || e->normals != normals ? 0 : e->camera != current_camera ? 1 :
                  e->state != state || e->bits != bits ? 2 : e->materials != materials ? 3 : e->light != lkey ? 4 :
                  !sl_tex_same(e, texture_generation) ? 5 : 6;
        sp_why = 40 + (why < 0 ? 7 : why); /* b554: 46 list hit, 40-45 the key that changed, 47 no list */
        if (why >= 0 && why < 6) {
            static_pack_list_why[why]++;
            if (cache_frame - e->built < 8 && ++e->churn >= 3) { /* inputs that keep changing: the plain path a while */
                static_pack_list_drop(e);
                e->churn = 0, e->retry = cache_frame + 256;
                static_pack_list_churn++;
            }
        }
        if (why == 6) {
            if (wd_watch)
                wd_note(e, e->list, e->draws, model, normals, 0);
            begin_frame();
            gu_mesh_begin();
            set_camera();
            sl_model(e, model);
            unsigned *l = gu_list->current;
            l[0] = 0x10u << 24 | ((unsigned)e->list >> 8 & 0xf0000); /* BASE */
            l[1] = 0x0Au << 24 | ((unsigned)e->list & 0xffffff);      /* CALL */
            gu_list->current = l + 2;
            sl_forget();
            replay.valid = 0;
            mesh_draw_calls += e->draws;
            draws_since_stall += e->draws;
            if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
                stall_flush();
            e->stamp = cache_frame;
            static_pack_touch(r);
            static_pack_hits++, static_pack_list_hits++;
            if (h->bits == 8) static_pack_s8++; else static_pack_s16++;
            return 1;
        }
    }
    unsigned wk_state = 0, wk_bits = 0, wk_materials = 0, wk_light = 0;
    int wk_rec = 0;
    if (world && !whole && p4_world_keep) {
        wk_state = sl_state_key(), wk_bits = sl_bits(), wk_materials = sl_material_key(g);
        if (normals) {
            SceneLight l = scene_lights();
            wk_light = hash_words(2166136261u, &l, sizeof l);
        }
        WorldKeep *x = e->wkeep;
        int same = x && x->h == h && x->g == g && x->normals == normals && x->camera == current_camera && x->state == wk_state &&
                   x->bits == wk_bits && x->materials == wk_materials && x->light == wk_light && sl_tex_same(&x->k, texture_generation);
        if (same && x->frame == cache_frame)
            wk_second++; /* drawn twice in a frame: the copy for this frame is taken */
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
            sceKernelDcacheWritebackRange(c, x->words * 4);
            unsigned *l = gu_list->current;
            l[0] = 0x10u << 24 | ((unsigned)c >> 8 & 0xf0000);
            l[1] = 0x0Au << 24 | ((unsigned)c & 0xffffff);
            gu_list->current = l + 2;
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
            if (wd_watch)
                wd_note(e, (const unsigned *)h, x->draws, model, normals, 2);
            wp_mark(WP_MESHES);
            return 1;
        } else
            wk_rec = (!x || (int)(x->retry - cache_frame) <= 0) && list_room();
    }
    unsigned *from = 0, late = late_queued, calls = mesh_draw_calls;
    if (whole && (int)(e->retry - cache_frame) <= 0 && list_room()) { /* record from a forgotten state, as sl_draw; the camera stays outside */
        set_camera();
        sl_forget();
        replay.valid = 0;
        from = gu_list->current;
        sl_recording = 1, sl_ntex = 0;
        gu_object_stack_depth++; /* no stall-address update inside the words */
        sp_why = 50; /* b554: recorded now */
    } else if (wk_rec) { /* b556: a crossing packet's words, recorded as the whole path does */
        wk_ret_init();
        set_camera();
        sl_forget();
        replay.valid = 0;
        from = gu_list->current;
        sl_recording = 1, sl_ntex = 0;
        gu_object_stack_depth++;
    } else if (whole)
        sp_why = (int)(e->retry - cache_frame) > 0 ? 51 : 52; /* 51: churn wait, 52: no list room */
    mesh_model_begin = 0;
    SceneLight light = mesh_state(model, normals != 0);
    unsigned *m0 = mesh_model_begin;
    StaticList decode = { .q_scale=h->scale };
    memcpy(decode.q_centre, h->centre, sizeof decode.q_centre);
    sl_model(&decode, model);
    unsigned *m1 = gu_list->current;
    bind_texscale(h->uv);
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
    bind_texscale(0);
    if (from && wk_rec) {
        gu_object_stack_depth--;
        sl_recording = 0;
        wk_keep(e, h, from, m0 ? m0 : m1, m1, gu_list->current, lists, mesh_draw_calls - calls, wk_state, wk_bits, wk_materials, wk_light, normals, g);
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
        if (e->pack == h) {
            e->g = g, e->normals = normals, e->camera = current_camera, e->state = state, e->bits = bits;
            e->materials = materials, e->light = lkey, e->texgen = texture_generation;
            sl_tex_keep(e);
        }
        if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
            stall_flush();
    }
    replay.valid = 0;
    e->stamp = cache_frame;
    static_pack_touch(r);
    static_pack_hits++;
    if (h->bits == 8) static_pack_s8++; else static_pack_s16++;
    if (world)
        sp_why = whole ? 62 : 61; /* b555: drawn from the packet (61: crossing) */
    if (wd_watch && world && !whole) /* b538: world_direct.h keeps this atomic as WD_PACK (list: the header) */
        wd_note(e, (const unsigned *)h, mesh_draw_calls - calls, model, normals, 2);
    wp_mark(WP_TAIL);
    return 1;
}

static void static_pack_report(void)
{
    vram_pool_report();
    if (p4_static_pack || static_pack_hits || static_pack_bad)
        p4_log("static pack %d hits %u (list %u) s8 %u s16 %u misses %u bad %u checks %u diffs %u per 256; lists %u refused %u churn %u drops %u/%u/%u why g/cam/st/mat/l/tex %u/%u/%u/%u/%u/%u\n",
            p4_static_pack, static_pack_hits, static_pack_list_hits, static_pack_s8, static_pack_s16, static_pack_misses, static_pack_bad,
            static_pack_checks, static_pack_diffs, static_pack_lists, static_pack_list_refused, static_pack_list_churn, static_pack_list_drops[0], static_pack_list_drops[1], static_pack_list_drops[2],
            static_pack_list_why[0], static_pack_list_why[1], static_pack_list_why[2], static_pack_list_why[3], static_pack_list_why[4],
            static_pack_list_why[5]);
    static_pack_list_hits = static_pack_lists = static_pack_list_refused = static_pack_list_churn = 0;
    memset(static_pack_list_why, 0, sizeof static_pack_list_why);
    memset(static_pack_list_drops, 0, sizeof static_pack_list_drops);
    if (sg_loads || sg_freed || sg_refused || sg_live_bytes)
        p4_log("static pack groups: %u KB held; loaded %u (%u KB, %u ms) freed %u refused %u per 256 frames\n",
               sg_live_bytes >> 10, sg_loads, sg_load_bytes >> 10, sg_load_us / 1000, sg_freed, sg_refused);
    if (sg_retry_n || sg_retried || sg_retry_lost) /* b574 */
        p4_log("static pack group retry %d: waiting %u retried %u given up %u\n", p4_static_group_retry, sg_retry_n, sg_retried,
               sg_retry_lost);
    sg_retried = sg_retry_lost = 0;
    sg_loads = sg_load_bytes = sg_load_us = sg_freed = sg_refused = 0;
    for (int k = 0; k < 4 && sp15[k].r; k++) /* b575 */
        p4_log("static pack alpha refusal: texture %s raster %p %dx%d d%d swizzled %d alpha %d..%d geometry v%d group %d want %d gens %d, %u times\n",
               sp15[k].name, (const void *)sp15[k].r, sp15[k].w, sp15[k].h, sp15[k].d, sp15[k].swz, sp15[k].amin, sp15[k].amax,
               sp15[k].nv, sp15[k].group, sp15[k].want, sp15[k].gen, sp15[k].count);
    memset(sp15, 0, sizeof sp15);
    static_local_report();
    if (p4_static_pack && (static_world_out || static_world_calls || static_world_words))
        p4_log("static world per 256 frames: culled %u whole calls %u runs %u ranges %u CPU clip runs %u cut tris %u list words %u\n",
               static_world_out, static_world_calls, static_world_runs, static_world_ranges, static_world_clips, static_world_cut_tris,
               static_world_words);
    static_world_out = static_world_calls = static_world_clips = static_world_words = 0;
    if (p4_world_keep)
        p4_log("world keep per 256 frames: replays %u recorded %u refused %u second draws %u churned %u\n", wk_hits, wk_records,
               wk_refused, wk_second, wk_churned);
    wk_hits = wk_records = wk_refused = wk_second = wk_churned = 0;
    static_world_runs = static_world_ranges = static_world_cut_tris = 0;
    static_world_clip_report();
    static_pack_hits = static_pack_s8 = static_pack_s16 = static_pack_misses = static_pack_bad = static_pack_checks = static_pack_diffs = 0;
}
