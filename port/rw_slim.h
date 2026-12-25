/* b816 p4_rw_slim: a geometry drawn from a world packet gives up RenderWare's render-only arrays.

   What RenderWare holds for a field geometry, and who reads it (b815 disassembly, RpGeometryCreate func_003c2630 and
   _rpMeshHeaderCreate p4r_003c5d10; Junes census: create blocks 324 KB, morph targets 431 KB, mesh headers 74 KB):
     create block   struct | prelight colours (4 a vertex) | texture coordinates (8 a vertex) | triangles (8 each)
     morph block    morph target | positions (12 a vertex) | normals (12 a vertex)
     mesh block     header | meshes (12 each) | indices (2 each)
   Collision (collision.h, RW's RpAtomicForAllIntersections) reads the triangles and positions; the lit draws read the
   normals. Prelight, texture coordinates and mesh indices are read only to draw (static lists, the immediate path, the
   pack key), and a world packet carries them in its own form. Those three go: the triangles move down over them, the
   create block shrinks in place, and so does the mesh block (newlib keeps a shrunk block where it is; chkmem's own
   size stays, so its accounting at the free is unchanged). Positions, normals, triangles, materials and the mesh
   headers stay.

   Who may still need them, and what happens then:
   - the atomic's body (rwsky.c atomic_render_inner): a slim geometry tries the static pack first (sl_try); any other
     path, a camera texture or a shadow restores it first.
   - RpGeometryLock (any mode, the game's own effects lock theirs) restores it before the lock.
   - RpGeometryDestroy (func_003c2a80) forgets it (and frees restored arrays after RenderWare's own free).
   - a group freed while it backs slim geometries (static_group_unbind) restores them; eviction, trim, the scene release
     and the movie release skip such groups (pins).
   Restoring reads the arrays back from p4static.rst (tools/psp_static_pack.py, written with the pack: one record a
   world entry, rows sorted by key, a page index of every 256th key held here) into one heap block, checked against the
   packet's key (the key hashes these very arrays), so what comes back is exact. A restored geometry stays restored.
   The pack key of a slim geometry is the one kept here (static_pack_key).
   b817: a geometry the fast replay (static_pack_fast_emit) meets first goes slim too; each binding looks once
   (StaticPackRef.slim_tried). PSP s817: restores are synchronous memory-stick reads on the drawing thread, 5.7 ms
   each on average and 110 ms at worst (a group of 42 at once: 244 ms), so a restore is a hitch; play itself made none
   (s816, s817: 0 outside p4_slim_exercise).

   GE: the GE never reads these arrays (every path copies them into lists or packets), so they go at once.
   0: off (default until measured on the PSP). */
int p4_rw_slim = 0;
void *__real_realloc(void *, size_t); /* main.c wraps realloc; a shrink in place needs newlib's own */
void *__real_memalign(size_t, size_t); void *__real_calloc(size_t, size_t);
#ifdef P4_HW_PROFILE
/* b817 diagnostic: every N frames one slim geometry is restored on purpose, by turns through RpGeometryLock (mode 0),
   the body path, its whole group (gs_restore_slot, the group stays) and the body path with RenderWare's lock flag set
   for one frame (the packet binding is dropped and found again from the restored arrays). Each restore is checked:
   the pack key made from the restored arrays must be the packet's. 0: off. */
int p4_slim_exercise = 0;
#endif
static int matfx_geometry_env(const Geometry *g);
static int matfx_geometry_uv(const Geometry *g);
void p4_log_flush(void);
typedef struct {
    Geometry *g;
    uint32_t key[2][2]; /* the pack key without and with the morph target's normals */
    uint32_t rkey[2]; /* the bound packet's key: its restore record */
    void *rest; /* restored arrays (heap) */
    unsigned freed;
    unsigned short group;
    unsigned char state, flags;
} GeoSlim;
enum { GS_EMPTY = 0, GS_SLIM = 1, GS_RESTORED = 2, GS_LOST = 3, GS_GONE = 4 };
enum { GSF_UV = 1, GSF_PRELIT = 2, GSF_BLACK = 4, GSF_LIT = 8, GSF_NORMALS = 16 };
enum { GS_SLOTS = 2048, GS_MAX = 1536 };
static GeoSlim *gs_tab;
static unsigned gs_n, gs_used; /* entries live; slots not empty (tombstones too) */
static unsigned gs_slims, gs_restores, gs_restore_lock, gs_restore_body, gs_restore_group, gs_lost, gs_layout, gs_gone;
static unsigned gs_freed_now, gs_freed_arrays, gs_freed_indices, gs_restore_us, gs_restore_worst, gs_pinned_kept;
/* b817: since boot; the normals slim geometries keep (bytes; _lit: their packet's key holds them) */
static unsigned gs_all_slims, gs_all_restores, gs_all_gone, gs_all_restore_us, gs_normals_now, gs_normals_lit;
static unsigned gs_ex_n, gs_ex_ok, gs_ex_bad, gs_ex_next, gs_ex_frame, gs_check_bad;
static Geometry *gs_ex_locked;
static int gs_rst_fd = -1, gs_rst_state; /* 0 unknown, 1 usable, -1 not */
static unsigned gs_rst_rows, gs_rst_page, gs_rst_rows_at;
static uint32_t *gs_rst_pages;
static unsigned sg_pack_length; /* static_pack_load_index */
static int gs_restore(GeoSlim *s, int why);

static unsigned gs_hash(const void *g) { return ((unsigned)g >> 4) * 2654435761u >> 21; } /* 11 bits: GS_SLOTS */
static GeoSlim *gs_find(const Geometry *g)
{
    if (!gs_n)
        return 0;
    for (unsigned i = gs_hash(g), k = 0; k < GS_SLOTS; k++, i = (i + 1) & (GS_SLOTS - 1)) {
        GeoSlim *s = gs_tab + i;
        if (s->state == GS_EMPTY)
            return 0;
        if (s->g == g && s->state != GS_GONE)
            return s;
    }
    return 0;
}
static inline GeoSlim *gs_slim(const Geometry *g)
{
    GeoSlim *s = gs_n ? gs_find(g) : 0;
    return s && s->state == GS_SLIM ? s : 0;
}
static unsigned gs_normals(const GeoSlim *s) { return s->flags & GSF_NORMALS ? s->g->numVertices * 12 : 0; }
static void gs_forget(GeoSlim *s)
{
    if (s->state == GS_SLIM) {
        gs_normals_now -= gs_normals(s), gs_normals_lit -= s->flags & GSF_LIT ? gs_normals(s) : 0;
        if (s->group < SG_SLOTS && sg[s->group].pins)
            sg[s->group].pins--;
    }
    s->state = GS_GONE, s->g = 0, s->rest = 0;
    gs_n--;
}

/* p4static.rst next to p4static.bin, made with it (the same length and group count) */
static int gs_rst_open(void)
{
    if (gs_rst_state)
        return gs_rst_state > 0;
    gs_rst_state = -1;
    SceUID fd = sceIoOpen(p4_path("p4static.rst"), PSP_O_RDONLY, 0);
    unsigned h[8] = { 0 };
    if (fd < 0 || sceIoRead(fd, h, 32) != 32 || h[0] != 0x53523450u || h[1] != 1 || !h[2] || h[3] != 256 ||
        h[4] != sg_pack_length || h[5] != sg_rows) {
        p4_log("rw slim: no p4static.rst for this pack (%x %u %u, pack %u %u): off\n", h[0], h[4], h[5], sg_pack_length, sg_rows);
        if (fd >= 0) sceIoClose(fd);
        return 0;
    }
    unsigned pages = (h[2] + 255) / 256;
    if (!(gs_rst_pages = malloc(pages * 8)) || sceIoRead(fd, gs_rst_pages, pages * 8) != (int)(pages * 8)) {
        free(gs_rst_pages), gs_rst_pages = 0;
        sceIoClose(fd);
        return 0;
    }
    gs_rst_fd = fd, gs_rst_rows = h[2], gs_rst_page = pages, gs_rst_rows_at = h[6], gs_rst_state = 1;
    p4_log("rw slim: p4static.rst %u rows, %u pages\n", h[2], pages);
    return 1;
}
static int gs_key_less(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1) { return a0 < b0 || (a0 == b0 && a1 < b1); }
/* the record of key: file offset and bytes; 0: none */
static int gs_rst_find(const uint32_t key[2], unsigned *offset, unsigned *bytes)
{
    if (!gs_rst_open())
        return 0;
    unsigned lo = 0, hi = gs_rst_page; /* the last page whose first key <= key */
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (gs_key_less(key[0], key[1], gs_rst_pages[mid * 2], gs_rst_pages[mid * 2 + 1])) hi = mid;
        else lo = mid + 1;
    }
    if (!lo)
        return 0;
    unsigned page = lo - 1, first = page * 256, n = gs_rst_rows - first < 256 ? gs_rst_rows - first : 256;
    uint32_t *rows = malloc(n * 16);
    int ok = rows && sceIoLseek32(gs_rst_fd, gs_rst_rows_at + first * 16, PSP_SEEK_SET) == (int)(gs_rst_rows_at + first * 16) &&
             sceIoRead(gs_rst_fd, rows, n * 16) == (int)(n * 16);
    int found = 0;
    for (unsigned a = 0, b = ok ? n : 0; a < b;) {
        unsigned mid = (a + b) / 2;
        uint32_t *r = rows + mid * 4;
        if (r[0] == key[0] && r[1] == key[1]) {
            *offset = r[2], *bytes = r[3], found = 1;
            break;
        }
        if (gs_key_less(r[0], r[1], key[0], key[1])) a = mid + 1;
        else b = mid;
    }
    free(rows);
    return found;
}

static const Mesh *gs_meshes(const Geometry *g)
{
    return (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
}
static void *gs_block(const void *payload) /* chkmem: payload - 4 holds the heap block; 0: not one */
{
    char *block = *(char *const *)((const char *)payload - 4);
    unsigned gap = (const char *)payload - block;
    return gap >= 24 && gap <= 24 + 64 && !p4_arena_owns(block) && p4_heap_usable(block) ? block : 0;
}

static void static_pack_key(const Geometry *g, const V3 *normals, uint32_t key[2]);
/* after a world packet drew g (static_pack_try): slim it if its layout is RenderWare's own */
/* r->slim_tried: looked at once (slim now, or never: its layout, key or record); a new binding looks again */
static void gs_try(Geometry *g, StaticPackRef *r, const V3 *normals)
{
    (void)normals;
    if (!p4_rw_slim || r->slim_tried || r->group >= SG_SLOTS || !sg[r->group].block || shadow_shear_m || rtt_target || sl_env_base)
        return;
    if (gs_n && gs_find(g)) {
        r->slim_tried = 1;
        return; /* slim, restored or lost: once */
    }
    if (gs_n >= GS_MAX || (!gs_tab && !(gs_tab = __real_calloc(GS_SLOTS, sizeof *gs_tab)))) /* heap: the arena is the packets' */
        return;
    int nv = g->numVertices, nt = g->numTriangles, sets = g->numTexCoordSets;
    if (g->locked || (short)g->refCount <= 0 || g->numMorphTargets != 1 || sets > 1 || (g->flags & GEOMETRY_NATIVE) ||
        SKIN_OF_GEOMETRY(g) || matfx_geometry_env(g) || matfx_geometry_uv(g) || !g->triangles || nt <= 0 || (!g->preLit && !sets) || !g->mesh)
        return;
    if (!gs_rst_open())
        return;
    char *pre = (char *)g->preLit, *uv = sets ? (char *)g->texCoords[0] : 0, *tri = g->triangles;
    char *start = pre ? pre : uv, *end = uv ? uv + nv * 8 : pre + nv * 4;
    char *block = gs_block(g);
    MeshHeader *mh = g->mesh;
    Mesh *m = (Mesh *)gs_meshes(g);
    unsigned nm = mh->numMeshes, total = 0;
    char *mblock = gs_block(mh), *idx = nm ? (char *)m[0].indices : 0;
    int ok = block && start > (char *)g && (!pre || !uv || uv == pre + nv * 4) && end == tri &&
             p4_heap_usable(block) >= (unsigned)(tri + nt * 8 - block) && mblock && idx >= (char *)(m + nm) && idx < (char *)(m + nm) + 16;
    for (unsigned i = 0; ok && i < nm; i++) {
        ok = m[i].indices == (unsigned short *)idx + total && m[i].numIndices > 0;
        total += m[i].numIndices;
    }
    ok = ok && p4_heap_usable(mblock) >= (unsigned)(idx + total * 2 - mblock);
    uint32_t k0[2], k1[2] = { 0, 0 };
    static_pack_key(g, 0, k0);
    if (ok && g->morphTarget->normals)
        static_pack_key(g, g->morphTarget->normals, k1);
    ok = ok && (!memcmp(r->key, k0, 8) || !memcmp(r->key, k1, 8));
    unsigned rbytes = 0, roff = 0;
    ok = ok && gs_rst_find(r->key, &roff, &rbytes) && rbytes == (unsigned)(end - start) + total * 2;
    r->slim_tried = 1;
    if (!ok) {
        gs_layout++;
        return;
    }
    GeoSlim *s = 0;
    if (gs_used >= GS_SLOTS * 3 / 4) { /* tombstones: rebuild in place */
        GeoSlim *old = gs_tab;
        if (!(gs_tab = __real_calloc(GS_SLOTS, sizeof *gs_tab))) {
            gs_tab = old;
            return;
        }
        gs_used = 0;
        for (unsigned i = 0; i < GS_SLOTS; i++)
            if (old[i].state != GS_EMPTY && old[i].state != GS_GONE) {
                unsigned j = gs_hash(old[i].g);
                while (gs_tab[j].state != GS_EMPTY) j = (j + 1) & (GS_SLOTS - 1);
                gs_tab[j] = old[i], gs_used++;
            }
        free(old);
    }
    for (unsigned i = gs_hash(g);; i = (i + 1) & (GS_SLOTS - 1))
        if (gs_tab[i].state == GS_EMPTY || gs_tab[i].state == GS_GONE) {
            gs_used += gs_tab[i].state == GS_EMPTY;
            s = gs_tab + i;
            break;
        }
    *s = (GeoSlim){ .g=g, .group=(unsigned short)r->group, .state=GS_SLIM };
    memcpy(s->key[0], k0, 8), memcpy(s->key[1], k1, 8), memcpy(s->rkey, r->key, 8);
    s->flags = (uv ? GSF_UV : 0) | (pre ? GSF_PRELIT : 0) | (!memcmp(r->key, k1, 8) && memcmp(k0, k1, 8) ? GSF_LIT : 0) |
               (g->morphTarget->normals ? GSF_NORMALS : 0);
    if ((g->flags & 0x20) && pre) { /* rwsky.c's black test, answered now */
        int black = 1;
        for (int i = 0; i < nv && black; i++)
            black = !(((unsigned *)pre)[i] & 0xffffff);
        s->flags |= black ? GSF_BLACK : 0;
    }
    /* the triangles down over the arrays, both blocks shrunk where they are */
    memmove(start, tri, nt * 8);
    g->triangles = start, g->preLit = 0, g->texCoords[0] = 0;
    void *b2 = __real_realloc(block, (unsigned)(start + nt * 8 - block));
    for (unsigned i = 0; i < nm; i++)
        m[i].indices = 0;
    void *m2 = __real_realloc(mblock, (unsigned)(idx - mblock));
    if (b2 != block || m2 != mblock) /* newlib never moves a shrink; if it did, the geometry is gone */
        p4_log("rw slim: realloc moved a block (%p -> %p, %p -> %p)\n", block, b2, mblock, m2), p4_log_flush();
    s->freed = (unsigned)(end - start) + total * 2;
    sg[r->group].pins++;
    gs_n++, gs_slims++, gs_all_slims++;
    gs_freed_now += s->freed, gs_freed_arrays += end - start, gs_freed_indices += total * 2;
    gs_normals_now += gs_normals(s), gs_normals_lit += s->flags & GSF_LIT ? gs_normals(s) : 0;
}

/* the arrays back from p4static.rst: why 0 body, 1 lock, 2 group. 0: lost (the geometry is not drawn by RenderWare) */
static int gs_restore(GeoSlim *s, int why)
{
    if (s->state != GS_SLIM)
        return s->state == GS_RESTORED;
    unsigned t0 = sceKernelGetSystemTimeLow();
    Geometry *g = s->g;
    int nv = g->numVertices;
    Mesh *m = (Mesh *)gs_meshes(g);
    unsigned nm = g->mesh->numMeshes, total = 0;
    for (unsigned i = 0; i < nm; i++)
        total += m[i].numIndices;
    unsigned uvb = s->flags & GSF_UV ? nv * 8 : 0, preb = s->flags & GSF_PRELIT ? nv * 4 : 0, offset = 0, bytes = 0;
    char *rest = 0;
    int ok = gs_rst_find(s->rkey, &offset, &bytes) && bytes == preb + uvb + total * 2 && (rest = __real_memalign(16, bytes)) &&
             sceIoLseek32(gs_rst_fd, offset, PSP_SEEK_SET) == (int)offset && sceIoRead(gs_rst_fd, rest, bytes) == (int)bytes;
    if (ok) { /* the record holds uv | prelit | indices (source_bytes' order); the key proves them */
        int lit = (s->flags & GSF_LIT) != 0;
        unsigned head[7] = { nv, nm, g->mesh->flags & MESH_PRIM_MASK, lit, uvb != 0, preb != 0, lit };
        uint32_t key[2] = { 2166136261u, 5381 };
        p4_static_hash(key, head, sizeof head);
        p4_static_hash(key, g->morphTarget->verts, nv * 12);
        p4_static_hash(key, rest, uvb + preb);
        if (lit) p4_static_hash(key, g->morphTarget->normals, nv * 12);
        const unsigned short *ix = (const unsigned short *)(rest + uvb + preb);
        for (unsigned i = 0, at = 0; i < nm; at += m[i].numIndices, i++) {
            p4_static_hash(key, &m[i].numIndices, 4);
            p4_static_hash(key, ix + at, m[i].numIndices * 2);
        }
        ok = key[0] == s->rkey[0] && key[1] == s->rkey[1];
    }
    if (s->group < SG_SLOTS && sg[s->group].pins)
        sg[s->group].pins--;
    gs_freed_now -= s->freed; /* not slim from here, restored or lost */
    gs_normals_now -= gs_normals(s), gs_normals_lit -= s->flags & GSF_LIT ? gs_normals(s) : 0;
    if (!ok) {
        free(rest);
        s->state = GS_LOST;
        gs_lost++;
        p4_log("rw slim: restore of %p (key %08x) failed: not drawn by RenderWare\n", (void *)g, s->rkey[0]);
        return 0;
    }
    g->texCoords[0] = uvb ? (void *)rest : 0;
    g->preLit = preb ? (unsigned *)(rest + uvb) : 0;
    unsigned short *ix = (unsigned short *)(rest + uvb + preb);
    for (unsigned i = 0, at = 0; i < nm; at += m[i].numIndices, i++)
        m[i].indices = ix + at;
    s->rest = rest, s->state = GS_RESTORED;
    gs_restores++, gs_all_restores++;
    gs_restore_body += why == 0, gs_restore_lock += why == 1, gs_restore_group += why == 2;
    unsigned us = sceKernelGetSystemTimeLow() - t0;
    gs_restore_us += us, gs_all_restore_us += us;
    if (us > gs_restore_worst) gs_restore_worst = us;
    return 1;
}
/* a group goes while it backs slim geometries: they get their arrays back first */
static void gs_restore_slot(int slot)
{
    for (unsigned i = 0; gs_tab && sg[slot].pins && i < GS_SLOTS; i++)
        if (gs_tab[i].state == GS_SLIM && gs_tab[i].group == slot)
            gs_restore(gs_tab + i, 2);
    sg[slot].pins = 0;
}

/* b817: the table against the counters: slim entries a group = its pins, their bytes = gs_freed_now */
static unsigned gs_check(void) /* returns the entries slim now */
{
    unsigned pins[SG_SLOTS] = { 0 }, freed = 0, n = 0, normals = 0, bad = 0, slim = 0;
    for (unsigned i = 0; gs_tab && i < GS_SLOTS; i++) {
        GeoSlim *s = gs_tab + i;
        if (s->state == GS_EMPTY || s->state == GS_GONE)
            continue;
        n++;
        if (s->state != GS_SLIM)
            continue;
        freed += s->freed, normals += gs_normals(s), slim++;
        if (s->group < SG_SLOTS) pins[s->group]++;
        bad += s->g->preLit || s->g->texCoords[0] || s->g->locked;
    }
    for (int i = 0; i < SG_SLOTS; i++)
        bad += pins[i] != sg[i].pins || (pins[i] && !sg[i].block);
    bad += n != gs_n || freed != gs_freed_now || normals != gs_normals_now;
    if (bad && gs_check_bad++ < 8)
        p4_log("rw slim check: BAD %u (entries %u/%u, freed %u/%u, normals %u/%u)\n", bad, n, gs_n, freed, gs_freed_now, normals, gs_normals_now);
    return slim;
}
static void gs_report(void)
{
    if (!p4_rw_slim && !gs_n)
        return;
    unsigned slim = gs_check();
    p4_log("rw slim %d: %u slim now of %u entries (%u KB freed: arrays %u KB, indices %u KB), new %u, restored %u (body %u lock %u group %u) "
           "%u us worst %u, lost %u, layout %u, gone %u\n", p4_rw_slim, slim, gs_n, gs_freed_now >> 10, gs_freed_arrays >> 10, gs_freed_indices >> 10,
           gs_slims, gs_restores, gs_restore_body, gs_restore_lock, gs_restore_group, gs_restore_us, gs_restore_worst, gs_lost, gs_layout, gs_gone);
    p4_log("rw slim since boot: slim %u restored %u (%u us) gone %u; normals kept %u KB (%u KB in lit keys); table %u slots used; "
           "exercise %u: checked %u bad %u; check bad %u\n", gs_all_slims, gs_all_restores, gs_all_restore_us, gs_all_gone,
           gs_normals_now >> 10, gs_normals_lit >> 10, gs_used, gs_ex_n, gs_ex_ok, gs_ex_bad, gs_check_bad);
    gs_slims = gs_restores = gs_restore_body = gs_restore_lock = gs_restore_group = gs_restore_us = gs_restore_worst = gs_layout = gs_gone = 0;
}

/* RpGeometryLock (census promoted C; this replaces it): a slim geometry gets its arrays back first */
extern void func_003c5760(void *mesh); /* _rpMeshDestroy */
void *RpGeometryLock(void *geometry, int mode)
{
    Geometry *g = geometry;
    GeoSlim *s = gs_slim(g);
    if (s)
        gs_restore(s, 1);
    g->locked |= (unsigned short)mode;
    if ((mode & 1) && g->mesh) {
        func_003c5760(g->mesh);
        g->mesh = 0;
    }
    return geometry;
}
/* RpGeometryDestroy: the last reference forgets the entry (its lock-all inside must not restore) */
extern int p4r_003c2a80(void *geometry);
int func_003c2a80(void *geometry)
{
    Geometry *g = geometry;
    GeoSlim *s = gs_n ? gs_find(g) : 0;
    void *rest = 0;
    if (s && (short)g->refCount - 1 <= 0) {
        if (s->state == GS_SLIM)
            gs_freed_now -= s->freed;
        rest = s->rest;
        gs_forget(s);
        gs_gone++, gs_all_gone++;
    }
    if ((short)g->refCount - 1 <= 0)
        spk_forget(g); /* b883 */
    if (g == gs_ex_locked && (short)g->refCount - 1 <= 0)
        gs_ex_locked = 0;
#ifdef P4_LIGHT_PROF
    lc_geometry_gone(g, (short)g->refCount); /* b879 */
#endif
    int result = p4r_003c2a80(geometry);
    free(rest);
    return result;
}

#ifdef P4_HW_PROFILE
/* b817 p4_slim_exercise: one restore every N frames (drawing thread, from static_pack_try) */
static void gs_exercise(void)
{
    if (gs_ex_locked) { /* last turn's lock flag off: the next draw binds the packet from the restored arrays */
        gs_ex_locked->locked &= ~2;
        gs_ex_locked = 0;
    }
    if (!gs_tab || !gs_n)
        return;
    GeoSlim *s = 0;
    for (unsigned k = 0; k < GS_SLOTS && !s; k++, gs_ex_next = (gs_ex_next + 1) & (GS_SLOTS - 1))
        if (gs_tab[gs_ex_next].state == GS_SLIM)
            s = gs_tab + gs_ex_next;
    if (!s)
        return;
    Geometry *g = s->g;
    int ok, mode = gs_ex_n++ & 3;
    if (mode == 0) RpGeometryLock(g, 0), ok = s->state == GS_RESTORED;
    else if (mode == 2) gs_restore_slot(s->group), ok = s->state == GS_RESTORED;
    else ok = gs_restore(s, 0);
    if (ok) {
        uint32_t key[2];
        static_pack_key(g, s->flags & GSF_LIT ? g->morphTarget->normals : 0, key);
        ok = key[0] == s->rkey[0] && key[1] == s->rkey[1];
    }
    if (ok && mode == 3 && !g->locked)
        g->locked |= 2, gs_ex_locked = g; /* as RpGeometryLock(vertices) until next turn */
    gs_ex_ok += ok, gs_ex_bad += !ok;
    if (!ok)
        p4_log("rw slim exercise: %p mode %d: restore or key BAD (state %d)\n", (void *)g, mode, s->state);
}
static inline void gs_exercise_tick(void)
{
    if (p4_slim_exercise > 0 && cache_frame != gs_ex_frame && !(cache_frame % (unsigned)p4_slim_exercise))
        gs_ex_frame = cache_frame, gs_exercise();
}
#else
static inline void gs_exercise_tick(void) {}
#endif
