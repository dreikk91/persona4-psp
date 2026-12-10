/* b258 p4_static_list: a static atomic drawn as one CALL to a list prepared earlier, as native PSP games do (Crisis
   Core: data in GE form at load, per object only matrices and a draw). Included by rwsky.c before atomic_render_body.

   b257 Heaven, profiled: the static mesh path took 5.8 M cycles a frame for 117 calls (~50 k each), and 146
   instruction-cache misses a call: the cost is walking the general path (state, keys, slots, lights, ring lookups),
   not the GE. Here a hit is: a small entry, a key of the inputs the list depends on, the guard-band sphere test, the
   model matrix and BASE + CALL.

   Recording: the first time (and after any input changes) the atomic is drawn through draw_meshes_body as usual, but
   from a forgotten state shadow (so every state the draw needs is in its words) and with the per-mesh CALL replays off
   (so the words are inline). Kept when the words hold no flow command, every vertex and index address lies in a
   mesh cache slot the draw used, and nothing went to the late pass: the words (minus the model matrix) and copies of
   those slots become the entry's own list, addresses moved to the copies, ending in RET. The cache can evict its
   slots afterwards; the list does not read them.

   The key: geometry and its arrays (and RenderWare's lock flag, as the PS2's instancing used it: a locked geometry
   goes the slow way, which clears the flag, and is recorded again), camera, render and sky state, pixel mask,
   materials (pointer, colour, light terms, raster, its pixels and palette), texture generation, the GE light when lit,
   and the switches the draw path reads. Camera matrices and the model matrix are sent outside the list.
   Check (p4_static_list_check 1): every 64th frame a hit is recorded again and its words compared with the list's
   (vertex and index addresses aside); differences are logged and the new recording kept. */
int p4_static_list = 1, p4_static_list_check = 0, p4_static_list_budget = 4 << 20;
int p4_static_flat = 1; /* b400: on by the user's choice (the b396 Heaven-load crash is still open). b399: off. b393: sl_flatten. b397: on (PSP b396 Entrance: 67.2 -> 50.5 ms, CPU -15 ms, picture unchanged; +458 KB) */
/* b402 p4_sl_rtt: static lists also while the game draws into a camera texture (the field shadow camera: PSP b400
   Junes, 7 props x 4 passes cost 3 ms on the general path). Their own entries, found by the atomic's address + 1, so
   a prop drawn into the shadow and onto the screen keeps two lists; rtt is in the key bits. */
int p4_static_colour16 = 1; /* b411: see sl_flatten */
float p4_ge_s8_step = 0.35f, p4_ge_s16_step = 2.0f;
int p4_ge_strips = 1; /* b438: triangle lists of compiled static lists as strips (sl_compile). 0: as b437 */
int p4_sl_rtt = 1; /* b404: on (PPSSPP Junes: shadow camera textures identical to off, alpha diff at the noise level) */
static unsigned sl_rtt_hits;
/* b581 p4_static_split_retry 1: an atomic split into per-mesh lists (its whole list refused: size, slots, or near the
   camera) is tried as one list again later. Before, the split lasted the entry's life: PSP b580, Junes after a
   pressure load, the carts (v991, 16 copies) stayed split (static mesh lists hits 0 -> 7424 a window), so the field's
   direct path saw several lists ("not kept: multi") and RenderWare's body drew them: 51 ms frames against 37. */
int p4_static_split_retry = 1;
static unsigned sl_split_retries;
int p4_static_mesh_lists = 1; /* b264: independent lists/bounds per mesh; real-PSP battle A/B saves ~1 ms */
enum { SL_SLOTS = 2048, /* b277: 512 (256 pairs) thrashed in Heaven: ~21 atomics a frame evicted each other, "new" forever */ SL_MESHES = 16, SL_GRAVE = 128, SL_PART = 32, SL_PARTS = 256 };
typedef struct {
    const void *atomic;
    const Geometry *g;
    const void *verts, *uv, *prelit, *normals, *camera;
    unsigned state, materials, light, texgen, bits, stamp, retry, built, churn;
    int count, modulate, words, draws, bytes;
    unsigned *list;   /* own words + RET */
    void *data;       /* own copies of the mesh cache slots the words point into */
    float q_centre[3], q_scale; /* b436 p4_ge_compile: s8/s16 positions around this centre; q_scale 0: none */
    const void **tex; /* b439: the rasters the list binds (ntex), keyed by their own generations (texkey) */
    unsigned texkey;
    unsigned char ntex; /* 255: too many rasters, the global texture_generation decides as before */
    float (*parts)[4]; /* b259: spheres of up to SL_PART triangles (model space), for an atomic whose own sphere crosses the guard band */
    int nparts;
    int split;
    unsigned split_at, split_wait; /* b581: when split was set, and the wait before the whole list is tried again */
    struct SlMeshSet *meshes;
    unsigned *gview;  /* b288: recorded from guard results: the view (SL_VIEW words) the cut triangles are for */
    unsigned gchurn;  /* b289: guard lists dropped soon after recording, in a row */
    unsigned char indexed; /* b418: kept its index lists (p4_static_flat off or sl_flatten refused) */
    unsigned char envb; /* b627: recorded with sl_env_base */
    unsigned char vstill; /* b741: frames in a row this entry saw the same view (p4_sl_guard_still) */
    unsigned vhash;       /* b741: that view's hash */
    unsigned char slotless; /* b619: refused once because its meshes were not cached yet */
    unsigned char why; /* b355: why the last list was refused or dropped (SL_WHY_*), for the no-list counters */
    void *offline; /* source binding and an immutable relocated geometry packet */
    const void *pack; /* b531: list holds a pack draw (state + CALLs into this packet); dropped with the binding */
    void *wkeep; /* b556 p4_world_keep: a crossing world packet's recorded words (WorldKeep) */
    void *wstill; /* b752 p4_world_still: a crossing world packet's run lists kept for one view (WorldStill) */
} StaticList;
typedef struct {
    Geometry geometry;
    MorphTarget target;
    struct { MeshHeader header; Mesh mesh; } draw;
    Mesh source;
    StaticList entry;
    unsigned short mi; /* the source mesh */
} SlMeshPart;
typedef struct SlMeshSet {
    const Geometry *source;
    const MeshHeader *header;
    const void *verts, *uv, *prelit, *normals;
    unsigned flags, mesh_flags;
    int count, nverts, ge_mode;
    int nmeshes;
    unsigned short serial;
    SlMeshPart part[];
} SlMeshSet;
static StaticList *sl_table;
static struct SlGrave { void *p; unsigned frame; } *sl_grave; /* heap: .bss is full */
static unsigned sl_bytes;
/* b775 p4_list_reserve_kb: recorded lists (static, pack, world keep, world still) are a cache over geometry that also
   draws without them. A record that would leave the arena with less than this many KB free is refused (the draw keeps
   its usual path), so the pack groups, the geometry itself, keep their room under pressure. 0: off (b774). */
int p4_list_reserve_kb = 0;
static unsigned sl_reserve_refused;
static int sl_room(unsigned bytes)
{
    if (sl_bytes + bytes > (unsigned)p4_static_list_budget)
        return 0;
    if (p4_list_reserve_kb > 0 && arena_free_bytes() < ((unsigned)p4_list_reserve_kb << 10) + bytes) {
        sl_reserve_refused++;
        return 0;
    }
    return 1;
}
static int sl_nslots;
static MeshCache *sl_slot[SL_MESHES];
static unsigned sl_size_why[4], sl_size_logged;
int p4_static_slotless = 1; /* b619, see sl_keep; 0: split at the first refusal, as b618 */
static unsigned sl_evictions; /* b277: an entry drawn within 8 frames dropped for another atomic */
static unsigned sl_hits, sl_records, sl_refused[8], sl_checks, sl_check_diffs, sl_misses[8];
static unsigned sl_mesh_hits, sl_mesh_fallback, sl_mesh_builds;
/* b355: draws without a list, by cause: not seen the frame before, then waiting after a guard view change, input churn,
   guard result not ready at recording, late pass, refused by sl_keep (size, slots, flow), and none (recorded now). */
enum { SL_WHY_UNSEEN, SL_WHY_VIEW, SL_WHY_CHURN, SL_WHY_GUARD, SL_WHY_LATE, SL_WHY_KEEP, SL_WHY_NOW, SL_WHY_N };
static unsigned sl_nolist[SL_WHY_N], sl_nolist_parts[SL_WHY_N];
static int sl_in_part; /* sl_draw called for a mesh part of a split atomic */
/* What an offline (PC-built) static pack could save: time spent recording lists, in total and in the worst frame. */
static unsigned sl_record_us, sl_record_frame_us, sl_record_worst_us, sl_record_frame;
/* b773 p4_sl_record_budget us (0: off): once a frame has spent this long recording lists, entries that would record
   take the body this frame and try again the next (the picture is the same: recording draws through the body too).
   b741 PSP: a camera that rested 3 frames at a turn recorded every big guarded piece in one frame (worst 199 ms);
   b772 field 20 on the shipped pack: 7.9 ms of recording a frame, worst frame 28 ms.
   b775 default 2000 with p4_sl_guard_still 3 (PSP, shipped pack, field 20 entered from field 6, A/B/A): the entry
   window's recording 490 -> 362 ms, its worst frame 274 -> 46 ms (base again: 489 / 273); steady state the same
   (s774: floor 110 run 34.0 / 33.9 ms, field 20 run 43.3 / 43.0 ms); no crash in either session. */
int p4_sl_record_budget = 2000;
static unsigned sl_budget_skips;
static unsigned sl_keep_us; /* the part of it that is not the draw itself: copying, packing, mesh-list builds */
static void sl_record_time(unsigned us)
{
    if (sl_record_frame != cache_frame)
        sl_record_frame = cache_frame, sl_record_frame_us = 0;
    sl_record_us += us, sl_record_frame_us += us;
    if (sl_record_frame_us > sl_record_worst_us)
        sl_record_worst_us = sl_record_frame_us;
}

static void sl_note(MeshCache *slot)
{
    if (sl_nslots < SL_MESHES)
        sl_slot[sl_nslots] = slot;
    sl_nslots++;
}
/* b288 p4_static_guard_lists: a static part near the camera is cut on the CPU against the guard band
   (draw_guarded_compact) every frame; with a still camera the cut is a cached guard result (b236), but its words
   went to the GE through the whole mesh path, and the list recorder refused it (no mesh cache slot: b286 Heaven, 21
   parts a frame). Now the recorder also copies the guard result (kept indices, cut vertices) and the list keeps the
   result's view key (model, camera, guard options): drawn only while that view is exactly the same, dropped when it
   changes and recorded again once the camera is still. Same triangles, same words as the guarded draw.
   0: as b287 (such parts are refused, drawn the long way). */
int p4_static_guard_lists = 1;
enum { SL_VIEW = 38, SL_EXTRA = 16 }; /* GuardResultKey model[12] camera[18] options[8], contiguous */
static const void *sl_xp[SL_EXTRA];
static unsigned sl_xb[SL_EXTRA];
static int sl_nextra, sl_gbad, sl_gview_set;
static unsigned sl_uv_slots;
static unsigned sl_gview_rec[SL_VIEW];
/* b741 p4_sl_guard_still 1: an entry refused because its guard result was not ready (SL_WHY_GUARD) records again only
   after its view (model + camera + guard options, as the guard result's key) was the same in two frames in a row:
   the result is stored on the second sighting of a key and found on the third. b740 PSP, Heaven field 28 running:
   the camera's view changed in 254 of 256 frames, ~9.5 such recordings a frame were refused at ~127 k cycles each
   (1.21 M a frame) and thrown away; a plain body draw costs ~64 k. 0: retry every 2 frames, as b288.
   b742: a value N above 2 asks for N frames of the same view (b741 unprofiled: a 3-frame rest at a turn recorded the
   big guarded pieces and dropped them when the walk went on, worst frame 199 ms). b775: 3 by default, with
   p4_sl_record_budget (its comment has the PSP numbers). */
int p4_sl_guard_still = 3;
static unsigned sl_guard_still_skips;
static unsigned sl_guard_lists, sl_guard_moved, sl_guard_refused, sl_guard_hits, sl_guard_churned, sl_guard_why[3];
/* Keep the packed vertices and only the index portion of their original cache slot. */
static int sl_note_uv(MeshCache *slot, const void *data, unsigned bytes)
{
    if (sl_nslots <= 0 || sl_nslots > SL_MESHES || sl_slot[sl_nslots - 1] != slot || sl_nextra >= SL_EXTRA) return 0;
    sl_uv_slots |= 1u << (sl_nslots - 1);
    sl_xp[sl_nextra] = data; sl_xb[sl_nextra++] = bytes;
    return 1;
}
/* b290: the camera key holds the view rows with their fourth words (RwMatrix flags and pads); the projection does not
   read them, and the flags may change while the matrix stays (b289 Heaven: every list dropped for "camera" while the
   guard results, keyed with those words too, hit from two entries). Zero them in a list's view. */
static void sl_view_mask(unsigned *view)
{
    view[12 + 4] = view[12 + 8] = view[12 + 12] = 0;
}
static void sl_guard_note(const void *slot, const void *data, unsigned bytes, const GuardResultKey *k)
{
    if (!p4_static_guard_lists || !sl_recording)
        return;
    sl_note((MeshCache *)slot);
    if (sl_nextra < SL_EXTRA)
        sl_xp[sl_nextra] = data, sl_xb[sl_nextra] = bytes;
    sl_nextra++;
    unsigned view[SL_VIEW];
    memcpy(view, k->model, sizeof view);
    sl_view_mask(view);
    if (!sl_gview_set)
        memcpy(sl_gview_rec, view, sizeof sl_gview_rec), sl_gview_set = 1;
    else if (memcmp(sl_gview_rec, view, sizeof sl_gview_rec))
        sl_gbad = 1;
}
static void sl_guard_unowned(void)
{
    if (p4_static_guard_lists && sl_recording)
        sl_gbad = 1;
}
static void sl_view_now(unsigned out[SL_VIEW], const Matrix *model)
{
    GuardResultKey k;
    memset(&k, 0, sizeof k);
    guard_key_view(&k, model);
    memcpy(out, k.model, SL_VIEW * 4);
    sl_view_mask(out);
}
/* b291: the same view for a guard list. b290 Heaven, still camera: the camera position alternates by 2 ULP from frame
   to frame (pos.x 0x44145a79 / 0x44145a7b, ~593.4), so an exact key dropped every list on the next frame (the guard
   results kept one entry per value). The cut lies on the guard planes, 8 x the view (1920 px across, 1088 px down
   from the centre, inside the GE's 2048 px each side) and at 1.01 x near: a view within a few ULP moves those cut
   edges by far less than a pixel and keeps them inside the window, and every on-screen pixel is the same. Exact: model, camera pointer, near,
   far, options. Rotation rows within 1e-6 (~8 ULP), position within min(1e-4 x (|p| + 1), 1e-3 x near). */
static int sl_view_near(const unsigned *a, const unsigned *b)
{
    for (int i = 0; i < SL_VIEW; i++) {
        if (a[i] == b[i])
            continue;
        int rotation = (i >= 13 && i <= 15) || (i >= 17 && i <= 19) || (i >= 21 && i <= 23), position = i >= 25 && i <= 27;
        if (!rotation && !position)
            return 0;
        float x, y, near;
        memcpy(&x, a + i, 4), memcpy(&y, b + i, 4), memcpy(&near, b + 28, 4);
        float tol = rotation ? 1e-6f : fminf(1e-4f * (fabsf(y) + 1.0f), 1e-3f * fabsf(near));
        if (!(fabsf(x - y) <= tol))
            return 0;
    }
    return 1;
}
_Static_assert(offsetof(GuardResultKey, options) + sizeof(((GuardResultKey *)0)->options) - offsetof(GuardResultKey, model) == SL_VIEW * 4,
               "the view words of GuardResultKey are contiguous");
/* a list the GE may still be reading (up to 2 frames late): freed after 4 frames */
static void sl_bury(void *p)
{
    if (!p)
        return;
    if (!sl_grave && !(sl_grave = calloc(SL_GRAVE, sizeof *sl_grave))) {
        pipe_texture_wait();
        free(p);
        return;
    }
    for (unsigned i = 0; i < SL_GRAVE; i++)
        if (sl_grave[i].p && cache_frame - sl_grave[i].frame > 4)
            free(sl_grave[i].p), sl_grave[i].p = 0;
    for (unsigned i = 0; i < SL_GRAVE; i++)
        if (!sl_grave[i].p) {
            sl_grave[i].p = p, sl_grave[i].frame = cache_frame;
            return;
        }
    pipe_texture_wait(); /* full: wait for the GE, then everything buried can go */
    for (unsigned i = 0; i < SL_GRAVE; i++)
        free(sl_grave[i].p), sl_grave[i].p = 0;
    free(p);
}
static void static_pack_drop(StaticList *e);
static void sl_drop(StaticList *e)
{
    static_pack_drop(e);
    if (e->meshes) {
        for (int i = 0; i < e->meshes->count; i++) {
            sl_drop(&e->meshes->part[i].entry);
        }
        sl_bytes -= sizeof(SlMeshSet) + e->meshes->count * sizeof(SlMeshPart);
        free(e->meshes);
        e->meshes = 0;
    }
    free(e->parts), e->parts = 0, e->nparts = 0; /* CPU only */
    free(e->gview), e->gview = 0;
    free(e->tex), e->tex = 0, e->ntex = 0;
    if (e->list) {
        sl_bytes -= e->bytes;
        sl_bury(e->list), sl_bury(e->data);
    }
    e->list = 0, e->data = 0, e->words = 0, e->bytes = 0;
}
/* b375: every prepared list dropped and the graves emptied; the caller has waited for the GE */
static unsigned sl_release_all(void)
{
    unsigned before = sl_bytes;
    for (int i = 0; sl_table && i < SL_SLOTS; i++)
        sl_drop(&sl_table[i]);
    for (unsigned i = 0; sl_grave && i < SL_GRAVE; i++)
        free(sl_grave[i].p), sl_grave[i].p = 0;
    return before - sl_bytes;
}
P4_HOT static unsigned sl_state_key_full(void)
{
    unsigned h = hash_words(2166136261u, render_state, sizeof render_state);
    h = hash_words(h, sky_state, sizeof sky_state);
    return hash_words(h, &pixel_mask, 4);
}
P4_HOT static unsigned sl_state_key(void) { return sl_state_key_full(); }
P4_HOT static unsigned sl_material_key(const Geometry *g)
{
    const Mesh *mesh = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned h = 2166136261u;
    for (int m = 0; m < g->mesh->numMeshes; m++) {
        const Material *mat = mesh[m].material;
        Raster *r = mat->texture ? *(Raster **)mat->texture : 0;
        unsigned w[8] = { (unsigned)mat, mat->colour, 0, 0, (unsigned)r, r ? (unsigned)r->originalPixels : 0, r ? (unsigned)r->palette : 0,
                          (unsigned)mesh[m].indices };
        memcpy(&w[2], &mat->ambient, 4), memcpy(&w[3], &mat->diffuse, 4);
        h = hash_words(h, w, sizeof w);
    }
    return h;
}
static unsigned sl_fog_key(void);
P4_HOT static unsigned sl_compile_key(void)
{
    unsigned s8, s16;
    memcpy(&s8, &p4_ge_s8_step, sizeof s8);
    memcpy(&s16, &p4_ge_s16_step, sizeof s16);
    return 0xb436u ^ s8 * 0x9e3779b1u ^ s16 * 0x85ebca6bu ^ (unsigned)p4_ge_strips * 0xc2b2ae35u; /* b438: strips */
}

P4_HOT static unsigned sl_bits(void)
{
    return state_bits() ^ (unsigned)p4_light_prelit << 20 ^ (unsigned)p4_light_unprelit << 21 ^ (unsigned)p4_light_char << 22 /* b633 */ ^
           (unsigned)p4_light_world << 23 ^ sl_fog_key() ^
           (unsigned)p4_static_uv_pack * 0x9e3779b1u ^
           (unsigned)p4_static_flat * 0xc2b2ae35u /* b393 */ ^ (unsigned)(rtt_target != 0) * 0x165667b1u /* b402 */ ^
           (unsigned)p4_static_colour16 * 0x27d4eb2fu ^ (p4_vram_lists ? (vp_epoch << 1 | 1) * 0x9e3779b9u : 0) /* b607; b627: the copies it was recorded with */ ^ sl_compile_key();
}
P4_HOT static StaticList *sl_find(const void *atomic)
{
    if (!sl_table && !(sl_table = calloc(SL_SLOTS, sizeof *sl_table)))
        return 0;
    unsigned h = ((unsigned)atomic >> 4) * 2654435761u;
    h ^= h >> 15;
    StaticList *a = &sl_table[(h & (SL_SLOTS / 2 - 1)) * 2], *b = a + 1;
    if (a->atomic == atomic)
        return a;
    if (b->atomic == atomic)
        return b;
    StaticList *e = !a->atomic ? a : !b->atomic ? b : (int)(a->stamp - b->stamp) <= 0 ? a : b;
    if (e->atomic && e->stamp == cache_frame)
        return 0; /* both used this frame: leave them */
    if (e->atomic && cache_frame - e->stamp < 8)
        sl_evictions++;
    sl_drop(e);
    memset(e, 0, sizeof *e);
    e->atomic = atomic;
    return e;
}
/* the words of a GE address: BASE (bits 24-27) and the 24-bit low part */
static inline unsigned sl_address(unsigned base, unsigned low) { return (base & 0xf0000) << 8 | (low & 0xffffff); }

/* words from..to (the draw just made) into e; 0 refused (reason in sl_refused) */
/* b393 p4_static_flat: a recorded list's draws without index lists, as b392's p4_skin_flat (PSP Margaret dialogue:
   CPU -5 ms, by the bus the GE's scattered vertex reads share). Each PRIM's vertices are written in drawing order
   into one new block (a run per VADDR, the GE advances VADDR after a non-indexed draw), IADDR becomes a NOP and
   VTYPE loses its index bits; the game's PRIM types and triangle order stay. The BOUNDINGBOX prefix's box is copied
   the same way. Returns the new block (the old one is then unused) or 0 to keep the list as it is. */

static unsigned sl_flat_lists, sl_flat_refused, sl_flat_in, sl_flat_out;
/* b411 p4_static_colour16 (with p4_static_flat): 8888 vertex colours written as 5650 (5-6-5 bits, as Burnout Legends'
   world vertices: u16 UV, 16-bit colour, s16 position, 12 bytes), when every coloured vertex of the list has alpha
   255 (5650 has none: the GE takes it as opaque). An unlit static vertex 16 -> 12 bytes, a lit one 20 -> 16. Banding
   in smooth prelit gradients is the price: compare the picture. */
static unsigned sl_c16_lists, sl_c16_alpha;
/* the byte offset and size of each part of a GE vertex: weights, UV, colour, normal, position (-1: absent) */
static void sl_vertex_parts(unsigned vt, int off[5], int size[5])
{
    static const unsigned char comp[4] = {0, 1, 2, 4}, colour[8] = {0, 0, 0, 0, 2, 2, 2, 4};
    const unsigned elem[5] = {comp[vt >> 9 & 3], comp[vt & 3], colour[vt >> 2 & 7], comp[vt >> 5 & 3], comp[vt >> 7 & 3]};
    const unsigned count[5] = {(vt >> 14 & 7) + 1, 2, 1, 3, 3};
    int at = 0;
    for (int i = 0; i < 5; i++) {
        off[i] = -1, size[i] = 0;
        if (!elem[i])
            continue;
        at = (at + elem[i] - 1) & ~(int)(elem[i] - 1);
        off[i] = at, size[i] = elem[i] * count[i];
        at += size[i];
    }
}
static unsigned short sl_colour565(unsigned c) /* GE 8888 (R in the low byte) -> 5650, rounded */
{
    unsigned r = c & 0xff, g = c >> 8 & 0xff, b = c >> 16 & 0xff;
    return (unsigned short)((r * 31 + 127) / 255 | (g * 63 + 127) / 255 << 5 | (b * 31 + 127) / 255 << 11);
}
static char *sl_flatten(unsigned *list, int k, int *bytes)
{
    unsigned total = 0;
    int conv = 0; /* pass 0 decides: 8888 colours as 5650 */
    for (int pass = 0; pass < 3; pass++) {
        char *out = 0;
        if (pass == 2) {
            out = memalign(16, total ? total : 16);
            if (!out)
                return 0;
        }
        unsigned vtype = 0, cursor = 0, base = 0;
        const char *vaddr = 0, *iaddr = 0;
        int vword = -1, vbase = -1, base_at = -1, fresh = 0, alpha_ok = 1, any8888 = 0;
        for (int i = 0; i < k; i++) {
            unsigned w = list[i], cmd = w >> 24;
            if (cmd == 0x12) {
                vtype = w & 0xffffff;
                if (pass == 2) {
                    unsigned nv = w & ~(unsigned)GU_INDEX_BITS;
                    if (conv && (vtype >> 2 & 7) == 7)
                        nv = (nv & ~(7u << 2)) | (4u << 2); /* GU_COLOR_5650 */
                    list[i] = nv;
                }
            } else if (cmd == 0x10) {
                base = w, base_at = i;
            } else if (cmd == 0x01) {
                vaddr = (const char *)sl_address(base, w), vword = i, vbase = base_at, fresh = 1;
            } else if (cmd == 0x02) {
                iaddr = (const char *)sl_address(base, w);
                if (pass == 2)
                    list[i] = 0; /* NOP */
            } else if (cmd == 0x05 || cmd == 0x06) { /* BEZIER, SPLINE */
                return 0;
            } else if (cmd == 0x04 || cmd == 0x07) { /* PRIM, BOUNDINGBOX */
                unsigned count = w & 0xffff, stride = gd_vertex_size(vtype), isz = vtype >> 11 & 3;
                if (vword < 0 || vbase < 0 || !stride || isz == 3 || (isz && !iaddr)) {
                    free(out);
                    return 0;
                }
                int is8888 = (vtype >> 2 & 7) == 7, off[5], size[5], noff[5], nsize[5];
                unsigned ostride = stride;
                if (is8888) {
                    sl_vertex_parts(vtype, off, size);
                    if (conv) {
                        unsigned nvt = (vtype & ~(7u << 2)) | (4u << 2);
                        sl_vertex_parts(nvt, noff, nsize);
                        ostride = gd_vertex_size(nvt);
                    }
                }
                if (fresh) { /* a new run: its own VADDR at the cursor */
                    cursor = (cursor + 15) & ~15u;
                    if (pass == 2) {
                        unsigned at = ((unsigned)out + cursor) & 0x0fffffff;
                        list[vbase] = 0x10u << 24 | (at >> 8 & 0xf0000);
                        list[vword] = 0x01u << 24 | (at & 0xffffff);
                    }
                    fresh = 0;
                }
                for (unsigned j = 0; pass != 1 && j < count; j++) {
                    unsigned v = isz == 2 ? ((const unsigned short *)iaddr)[j] : isz == 1 ? ((const unsigned char *)iaddr)[j] : j;
                    const char *src = vaddr + v * stride;
                    if (pass == 0) { /* the colours' alpha */
                        if (is8888) {
                            any8888 = 1;
                            alpha_ok &= (unsigned char)src[off[2] + 3] == 0xff;
                        }
                        continue;
                    }
                    char *dst = out + cursor + j * ostride;
                    if (!(conv && is8888)) {
                        memcpy(dst, src, stride);
                        continue;
                    }
                    memset(dst, 0, ostride);
                    for (int c = 0; c < 5; c++) {
                        if (off[c] < 0)
                            continue;
                        if (c == 2) {
                            unsigned colour;
                            memcpy(&colour, src + off[2], 4);
                            unsigned short q = sl_colour565(colour);
                            memcpy(dst + noff[2], &q, 2);
                        } else
                            memcpy(dst + noff[c], src + off[c], size[c]);
                    }
                }
                cursor += count * ostride;
                if (isz)
                    iaddr += count * (isz == 2 ? 2 : 1);
                else
                    vaddr += count * stride;
            }
        }
        if (pass == 0) {
            conv = p4_static_colour16 && alpha_ok && any8888;
            sl_c16_lists += conv, sl_c16_alpha += any8888 && !alpha_ok;
            continue;
        }
        if (pass == 1) {
            total = cursor;
            continue;
        }
        sl_flat_in += *bytes, sl_flat_out += total;
        *bytes = total;
        return out;
    }
    return 0;
}

/* b436 p4_ge_compile: every recorded static list made GE-native once, after sl_flatten (as Crisis Core and Burnout
   Legends ship their world: one CALL of prepared words, small vertices, hardware box rejection):
   - positions s8 or s16 around the list's own box centre, the decode (centre, scale) folded into the replayed model
     matrix (sl_model). s8 when a step (half extent / 127) is at most p4_ge_s8_step world units (flowers, props),
     else s16 when its step is at most p4_ge_s16_step, else the list keeps floats. Rounding, not exact: adjacent
     lists can differ by half a step at a seam (s16 at a 15000-unit floor: ~0.25 units);
   - an unlit list whose vertices all have one colour loses the vertex colour: the GE takes MATERIAL AMBIENT (AMC/AMA)
     instead, set before the first draw and back to white after it;
   - every list starts with BOUNDINGBOX/BJUMP over the geometry's box (sl_keep's prefix), so the GE skips what is
     off screen on its own; the box is quantized with the vertices.
   UVs (u16 where p4_static_uv_pack made them), normals and colour formats otherwise stay as recorded. Lists with
   indices, weights or morph targets stay as they are. 0: off (as b435). */
static unsigned slc_lists, slc_s8, slc_s16, slc_plain, slc_in, slc_out;
static unsigned slc_rgba(unsigned format, const unsigned char *p) /* a vertex colour as GE 8888 */
{
    if (format == 7)
        return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
    unsigned v = p[0] | p[1] << 8, r = v & 31, g = v >> 5 & 63, b = v >> 11 & 31; /* 5650 */
    return (r * 255 + 15) / 31 | ((g * 255 + 31) / 63) << 8 | ((b * 255 + 15) / 31) << 16 | 0xffu << 24;
}
/* p4_ge_strips: defined with p4_ge_compile */
static unsigned slc_strips;
/* count vertices of format vtype (float positions) into format nv: position quantized around centre, the rest copied */
static void slc_convert(char *dst, const char *src, unsigned count, unsigned vtype, unsigned nv, const float centre[3],
                        float scale, float unit, int bits)
{
    unsigned stride = gd_vertex_size(vtype), nstride = gd_vertex_size(nv);
    int off[5], size[5], noff[5], nsize[5];
    sl_vertex_parts(vtype, off, size);
    sl_vertex_parts(nv, noff, nsize);
    for (unsigned j = 0; j < count; j++, src += stride, dst += nstride) {
        memset(dst, 0, nstride);
        for (int c = 1; c < 4; c++) /* UV, colour, normal as recorded */
            if (off[c] >= 0 && noff[c] >= 0)
                memcpy(dst + noff[c], src + off[c], size[c]);
        float p[3];
        memcpy(p, src + off[4], 12);
        for (int c = 0; c < 3; c++) {
            float f = (p[c] - centre[c]) / scale * unit, lim = unit - 1;
            f = f < -lim ? -lim : f > lim ? lim : f;
            int q = (int)(f < 0 ? f - 0.5f : f + 0.5f);
            if (bits == 8)
                dst[noff[4] + c] = (signed char)q;
            else {
                short s = (short)q;
                memcpy(dst + noff[4] + c * 2, &s, 2);
            }
        }
    }
}
/* Strips over a non-indexed triangle list q (count vertices of nstride bytes): order[] holds vertex numbers into q,
   the strips' vertices (len[] each) first, then the single triangles (3 each). Winding kept: a strip's triangle t is
   (s[t], s[t+1], s[t+2]) for even t and (s[t+1], s[t], s[t+2]) for odd t, as the GE draws it. */
typedef struct { char *q; int nstrips, singles, out; unsigned short *len; int *order; } SlcStrips;
static unsigned slc_hash(const char *p, unsigned n)
{
    unsigned h = 2166136261u;
    for (unsigned i = 0; i < n; i++)
        h = (h ^ (unsigned char)p[i]) * 16777619u;
    return h;
}
static SlcStrips *slc_stripify(const char *q, unsigned count, unsigned nstride)
{
    int ntri = count / 3, cap = 1, ecap = 1;
    while (cap < (int)count * 2)
        cap <<= 1;
    while (ecap < ntri * 3 * 2)
        ecap <<= 1;
    int *vhash = malloc(cap * sizeof *vhash), *id = malloc(count * sizeof *id), *rep = malloc(count * sizeof *rep);
    unsigned *ekey = calloc(ecap, sizeof *ekey);
    int *etri = malloc(ecap * sizeof *etri), *tv = malloc(ntri * 3 * sizeof *tv), *single = malloc(ntri * sizeof *single);
    unsigned char *used = calloc(ntri, 1);
    SlcStrips *r = malloc(sizeof *r + ntri * sizeof(unsigned short) + (ntri * 3 + 8) * sizeof(int) + 4);
    int ok = vhash && id && rep && ekey && etri && tv && used && single && r, nid = 0, live = 0;
    if (ok) { /* vertex identity by bytes */
        memset(vhash, 255, cap * sizeof *vhash);
        for (unsigned v = 0; v < count; v++) {
            const char *p = q + v * nstride;
            unsigned h = slc_hash(p, nstride) & (cap - 1);
            while (vhash[h] >= 0 && memcmp(q + rep[vhash[h]] * nstride, p, nstride))
                h = (h + 1) & (cap - 1);
            if (vhash[h] < 0)
                vhash[h] = nid, rep[nid++] = v;
            id[v] = vhash[h];
        }
        ok = nid <= 65535;
    }
    for (int t = 0; ok && t < ntri; t++) { /* the directed edges a->b of each triangle's winding */
        int a = id[t * 3], b = id[t * 3 + 1], c = id[t * 3 + 2];
        tv[t * 3] = a, tv[t * 3 + 1] = b, tv[t * 3 + 2] = c;
        if (a == b || b == c || c == a) {
            used[t] = 1; /* degenerate: nothing to draw */
            continue;
        }
        live++;
        int e[3][2] = { { a, b }, { b, c }, { c, a } };
        for (int x = 0; x < 3; x++) {
            unsigned key = ((unsigned)e[x][0] << 16 | e[x][1]) + 1, h = key * 2654435761u & (ecap - 1);
            while (ekey[h])
                h = (h + 1) & (ecap - 1);
            ekey[h] = key, etri[h] = t;
        }
    }
    int nsingle = 0, at = 0;
    if (ok && live) {
        r->len = (unsigned short *)(r + 1);
        r->order = (int *)((char *)r->len + ((ntri * sizeof(unsigned short) + 3) & ~3u));
        r->nstrips = 0;
        for (int t0 = 0; t0 < ntri; t0++) {
            if (used[t0])
                continue;
            enum { LOOK = 64 };
            int best[LOOK], bt[LOOK], blen = 0, bns = 0;
            for (int rot = 0; rot < 3; rot++) { /* the start rotation that runs longest (up to LOOK vertices) */
                int s[LOOK], st[LOOK], len = 3, ns = 0;
                s[0] = tv[t0 * 3 + rot], s[1] = tv[t0 * 3 + (rot + 1) % 3], s[2] = tv[t0 * 3 + (rot + 2) % 3];
                used[t0] = 2;
                while (len < LOOK) {
                    int x = s[len - 2], y = s[len - 1], odd = (len - 2) & 1, from = odd ? y : x, to = odd ? x : y;
                    unsigned key = ((unsigned)from << 16 | to) + 1, h = key * 2654435761u & (ecap - 1);
                    int found = -1;
                    for (; ekey[h]; h = (h + 1) & (ecap - 1))
                        if (ekey[h] == key && !used[etri[h]]) {
                            found = etri[h];
                            break;
                        }
                    if (found < 0)
                        break;
                    used[found] = 2, st[ns++] = found;
                    s[len++] = tv[found * 3] + tv[found * 3 + 1] + tv[found * 3 + 2] - from - to;
                }
                for (int j = 0; j < ns; j++)
                    used[st[j]] = 0;
                used[t0] = 0;
                if (len > blen)
                    memcpy(best, s, len * sizeof *s), memcpy(bt, st, ns * sizeof *st), blen = len, bns = ns;
            }
            used[t0] = 1;
            for (int j = 0; j < bns; j++)
                used[bt[j]] = 1;
            if (blen == 3) {
                single[nsingle++] = t0;
                continue;
            }
            for (int j = 0; j < blen; j++)
                r->order[at++] = rep[best[j]];
            r->len[r->nstrips++] = blen;
        }
        for (int j = 0; j < nsingle; j++)
            for (int c = 0; c < 3; c++)
                r->order[at++] = rep[tv[single[j] * 3 + c]];
        r->singles = nsingle, r->out = at, r->q = 0;
    }
    free(single), free(vhash), free(id), free(rep), free(ekey), free(etri), free(tv), free(used);
    if (!ok || !live) {
        free(r);
        return 0;
    }
    return r;
}
/* 1: the list (maybe reallocated, *plist/*pk) and *pdata/*pbytes are compiled; 0: left as they are */
static int sl_compile(float q_centre[3], float *q_scale, unsigned **plist, int *pk, char **pdata, int *pbytes)
{
    unsigned *list = *plist;
    int k = *pk;
    float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
    unsigned vtype = 0, base = 0, colour = 0;
    const char *vaddr = 0;
    int lit = 0, coloured = 1, uniform = 1, format = -1, prims = 0;
    for (int i = 0; i < k; i++) {
        unsigned w = list[i], cmd = w >> 24;
        if (cmd == 0x12)
            vtype = w & 0xffffff;
        else if (cmd == 0x10)
            base = w;
        else if (cmd == 0x01)
            vaddr = (const char *)sl_address(base, w);
        else if (cmd == 0x05 || cmd == 0x06)
            return 0;
        else if (cmd == 0x04 || cmd == 0x07) {
            unsigned count = w & 0xffff, stride = gd_vertex_size(vtype);
            if (!vaddr || !stride || (vtype >> 11 & 3) || (vtype & 0x600) || (vtype >> 18 & 7) || (vtype >> 7 & 3) != 3 || (vtype & 0x800000))
                return 0; /* indexed, weighted, morphing, packed already, or 2D */
            int off[5], size[5];
            sl_vertex_parts(vtype, off, size);
            if (cmd == 0x04) {
                prims++;
                lit |= (vtype >> 5 & 3) != 0;
                int f = vtype >> 2 & 7;
                if (!f)
                    coloured = 0;
                else if (format < 0)
                    format = f;
                else if (format != f)
                    uniform = 0;
            }
            for (unsigned j = 0; j < count; j++) {
                const char *v = vaddr + j * stride;
                float p[3];
                memcpy(p, v + off[4], 12);
                for (int c = 0; c < 3; c++) {
                    if (!isfinite(p[c]))
                        return 0;
                    if (p[c] < lo[c]) lo[c] = p[c];
                    if (p[c] > hi[c]) hi[c] = p[c];
                }
                if (cmd == 0x04 && off[2] >= 0 && uniform) {
                    unsigned c = 0;
                    memcpy(&c, v + off[2], size[2]);
                    if (prims == 1 && j == 0)
                        colour = c;
                    else if (c != colour)
                        uniform = 0;
                }
            }
            vaddr += count * stride;
        }
    }
    if (!prims)
        return 0;
    float half = 0, centre[3];
    for (int c = 0; c < 3; c++) {
        centre[c] = (lo[c] + hi[c]) * 0.5f;
        float h = (hi[c] - lo[c]) * 0.5f;
        if (h > half) half = h;
    }
    if (!(half > 1e-4f))
        half = 1e-4f;
    int bits = half / 127 <= p4_ge_s8_step ? 8 : half / 32767 <= p4_ge_s16_step ? 16 : 0;
    if (!bits)
        return 0;
    float scale = bits == 8 ? half * 128 / 127 : half * 32768 / 32767, unit = bits == 8 ? 128 : 32768; /* GE decode: q / unit */
    int plain = !lit && coloured && uniform && (format == 7 || format == 4) &&
                k >= 6 && list[3] >> 24 == 0x07 && list[5] >> 24 == 0x09;
    unsigned rgba = plain ? slc_rgba(format, (const unsigned char *)&colour) : 0;
    /* b437: triangle-list draws become triangle strips (PRIM auto-advances VADDR: one PRIM per strip, no VADDR
       between them; leftover single triangles in one list PRIM after them). The strips are found on the converted
       vertices, so a vertex several triangles share is one vertex. Kept as a list when strips would not be shorter.
       Pass 0 sizes the block and the words, pass 1 writes them into a new list. */
    SlcStrips **tri = calloc(k, sizeof *tri);
    if (!tri)
        return 0;
    char *out = 0;
    unsigned *nw = 0;
    unsigned total = 0;
    int words = 0, stripped = 0;
    for (int pass = 0; pass < 2; pass++) {
        unsigned cursor = 0;
        int n = 0, vword = -1, vbase = -1, base_at = -1, fresh = 0;
        vtype = 0, base = 0, vaddr = 0;
        for (int i = 0; i < k; i++) {
            unsigned w = list[i], cmd = w >> 24;
            if (plain && i == 6) { /* after the box test: a culled list skips both colour writes */
                if (pass == 1) {
                    nw[n] = 0x55u << 24 | (rgba & 0xffffff);
                    nw[n + 1] = 0x58u << 24 | rgba >> 24;
                }
                n += 2;
            }
            if (cmd == 0x12) {
                vtype = w & 0xffffff;
                unsigned nv = (vtype & ~0x180u) | (bits == 8 ? 0x080u : 0x100u);
                if (plain && (vtype >> 2 & 7))
                    nv &= ~0x1cu;
                if (pass == 1)
                    nw[n] = 0x12u << 24 | nv;
                n++;
                continue;
            }
            if (cmd == 0x10)
                base = w, base_at = n;
            else if (cmd == 0x01)
                vaddr = (const char *)sl_address(base, w), vword = n, vbase = base_at, fresh = 1;
            if (cmd != 0x04 && cmd != 0x07) {
                if (pass == 1)
                    nw[n] = w;
                n++;
                continue;
            }
            unsigned count = w & 0xffff, stride = gd_vertex_size(vtype), prim = w >> 16 & 7;
            unsigned nv = (vtype & ~0x180u) | (bits == 8 ? 0x080u : 0x100u);
            if (plain && cmd == 0x04)
                nv &= ~0x1cu;
            unsigned nstride = gd_vertex_size(nv);
            if (fresh) {
                cursor = (cursor + 15) & ~15u;
                if (pass == 1) {
                    unsigned at = ((unsigned)out + cursor) & 0x0fffffff;
                    nw[vbase] = 0x10u << 24 | (at >> 8 & 0xf0000);
                    nw[vword] = 0x01u << 24 | (at & 0xffffff);
                }
                fresh = 0;
            }
            int strip = cmd == 0x04 && prim == GU_TRIANGLES && p4_ge_strips && count >= 6 && count % 3 == 0;
            if (strip && pass == 0) { /* quantize into scratch, find the strips, keep them for pass 1 */
                char *q = malloc(count * nstride);
                if (q) {
                    slc_convert(q, vaddr, count, vtype, nv, centre, scale, unit, bits);
                    tri[i] = slc_stripify(q, count, nstride);
                    if (tri[i] && tri[i]->out >= (int)count) {
                        free(tri[i]);
                        tri[i] = 0;
                    }
                    if (!tri[i])
                        free(q);
                    else
                        tri[i]->q = q;
                }
            }
            if (tri[i]) {
                SlcStrips *t = tri[i];
                if (pass == 1) {
                    int at = 0;
                    for (int sidx = 0; sidx < t->nstrips; sidx++) {
                        for (int j = 0; j < t->len[sidx]; j++, at++)
                            memcpy(out + cursor + at * nstride, t->q + t->order[at] * nstride, nstride);
                        nw[n + sidx] = 0x04u << 24 | GU_TRIANGLE_STRIP << 16 | t->len[sidx];
                    }
                    for (; at < t->out; at++)
                        memcpy(out + cursor + at * nstride, t->q + t->order[at] * nstride, nstride);
                    if (t->singles)
                        nw[n + t->nstrips] = 0x04u << 24 | GU_TRIANGLES << 16 | t->singles * 3;
                    stripped++;
                }
                n += t->nstrips + (t->singles != 0);
                cursor += t->out * nstride;
            } else {
                if (pass == 1) {
                    slc_convert(out + cursor, vaddr, count, vtype, nv, centre, scale, unit, bits);
                    nw[n] = w;
                }
                n++;
                cursor += count * nstride;
            }
            vaddr += count * stride;
        }
        if (plain) { /* white again before the RET */
            if (pass == 1) {
                nw[n] = 0x55u << 24 | 0xffffff;
                nw[n + 1] = 0x58u << 24 | 0xff;
            }
            n += 2;
        }
        if (pass == 0) {
            total = cursor, words = n;
            out = memalign(16, total ? total : 16);
            nw = memalign(16, (words + 1) * 4);
            if (!out || !nw) {
                free(out), free(nw);
                for (int i = 0; i < k; i++)
                    if (tri[i])
                        free(tri[i]->q), free(tri[i]);
                free(tri);
                return 0;
            }
        }
    }
    for (int i = 0; i < k; i++)
        if (tri[i])
            free(tri[i]->q), free(tri[i]);
    free(tri);
    nw[words] = 0x0Bu << 24; /* RET */
    if (words >= 6 && nw[3] >> 24 == 0x07 && nw[5] >> 24 == 0x09) { /* the box test jumps to the new RET */
        unsigned end = (unsigned)(nw + words) & 0x0fffffff;
        nw[4] = 0x10u << 24 | (end >> 8 & 0xf0000);
        nw[5] = 0x09u << 24 | (end & 0xffffff);
    }
    free(list);
    *plist = nw, *pk = words;
    slc_plain += plain, slc_strips += stripped;
    slc_in += *pbytes, slc_out += total;
    free(*pdata);
    *pdata = out, *pbytes = total;
    q_centre[0] = centre[0], q_centre[1] = centre[1], q_centre[2] = centre[2];
    *q_scale = scale;
    slc_lists++, slc_s8 += bits == 8, slc_s16 += bits == 16;
    return 1;
}

static int sl_env_base; /* b616 env_list.h: sl_try called for an env-mapped atomic */
static int sl_keep(StaticList *e, const unsigned *from, const unsigned *to, int check, const Geometry *geometry)
{
    const unsigned *m0 = mesh_model_begin, *m1 = mesh_model_mark;
    if (!m0 || !m1 || m0 < from || m1 < m0 || m1 > to) {
        sl_refused[0]++;
        return 0;
    }
    int prefix = 6; /* b436: every compiled list starts with its box */
    int n = (m0 - from) + (to - m1) + prefix, draws = 0;
    if (n <= 0 || n > 4096 || sl_nslots <= 0 || sl_nslots > SL_MESHES || sl_nextra > SL_EXTRA) {
        /* b619: no slot only means the meshes are not in the cache yet (the first record after a load): the next try finds
           them there. Splitting at once left such atomics on a list a mesh, tried again as a whole after 256 frames, when the
           whole meshes had left the cache again, then 512 up to 8192. PSP b618, tank battle: 14 of the enemy's 18 env-mapped
           atomics. A second refusal in a row still splits. */
        if (sl_nslots != 0 || n <= 0 || n > 4096 || e->slotless++ || !p4_static_slotless)
            e->split = 1, e->split_at = cache_frame;
        sl_refused[1]++;
        sl_size_why[n <= 0 ? 0 : n > 4096 ? 1 : sl_nslots <= 0 ? 2 : 3]++;
        if (sl_size_logged++ < 32)
            p4_log("static record refused g %p verts %d meshes %u indices %u words %d slots %d\n",
                   geometry, geometry->numVertices, geometry->mesh->numMeshes, geometry->mesh->totalIndices, n, sl_nslots);
        return 0;
    }
    /* the copies of the slots (and b288 of the guard results): one block */
    enum { SL_REGIONS = SL_MESHES + SL_EXTRA };
    const char *rp[SL_REGIONS];
    unsigned rb[SL_REGIONS];
    int nreg = 0, bytes = 0, offset[SL_REGIONS];
    for (int i = 0; i < sl_nslots; i++) {
        if (!sl_slot[i]->v || sl_slot[i]->capacity <= 0) {
            sl_refused[2]++;
            return 0;
        }
        if (sl_uv_slots >> i & 1) {
            rp[nreg] = (const char *)sl_slot[i]->idx;
            rb[nreg++] = sl_slot[i]->indices * sizeof(unsigned short);
        } else {
            rp[nreg] = sl_slot[i]->v, rb[nreg++] = sl_slot[i]->capacity;
        }
    }
    for (int i = 0; i < sl_nextra; i++) {
        if (!sl_xp[i] || !sl_xb[i]) {
            sl_refused[2]++;
            return 0;
        }
        rp[nreg] = sl_xp[i], rb[nreg++] = sl_xb[i];
    }
    for (int i = 0; i < nreg; i++) {
        offset[i] = bytes;
        bytes += (rb[i] + 15) & ~15;
    }
    int box_offset = bytes;
    if (prefix) bytes += 8 * 3 * sizeof(float);
    if (!check && !sl_room(bytes + (n + 1) * 4)) {
        sl_refused[3]++;
        return 0;
    }
    unsigned *list = memalign(16, (n + 1) * 4);
    char *data = memalign(16, bytes);
    if (!list || !data) {
        free(list), free(data);
        sl_refused[3]++;
        return 0;
    }
    int k = prefix, base_at = -1;
    for (const unsigned *w = from; w < to; w++) {
        if (w == m0)
            w = m1;
        if (w >= to)
            break;
        unsigned cmd = *w >> 24;
        if (cmd == 0x08 || cmd == 0x0a || cmd == 0x0b || cmd == 0x0c || cmd == 0x0f) { /* JUMP, CALL, RET, END, FINISH */
            free(list), free(data);
            sl_refused[4]++;
            return 0;
        }
        list[k] = *w;
        if (cmd == 0x10)
            base_at = k;
        if (cmd == 0x01 || cmd == 0x02) { /* VADDR, IADDR: must be in a slot the draw used */
            if (base_at < 0) {
                free(list), free(data);
                sl_refused[5]++;
                return 0;
            }
            unsigned at = sl_address(list[base_at], *w), moved = 0;
            int found = 0;
            for (int i = 0; i < nreg && !found; i++) {
                unsigned lo = (unsigned)rp[i] & 0x0fffffff;
                if (at >= lo && at < lo + rb[i])
                    found = 1, moved = (((unsigned)data + offset[i]) & 0x0fffffff) + (at - lo);
            }
            if (!found) {
                free(list), free(data);
                sl_refused[5]++;
                return 0;
            }
            list[base_at] = 0x10u << 24 | (moved >> 8 & 0xf0000);
            list[k] = cmd << 24 | (moved & 0xffffff);
        }
        draws += cmd == 0x04;
        k++;
    }
    list[k] = 0x0Bu << 24; /* RET */
    if (prefix) {
        float lo[3] = {1e30f,1e30f,1e30f}, hi[3] = {-1e30f,-1e30f,-1e30f};
        const V3 *v = geometry->morphTarget->verts;
        for (int i = 0; i < geometry->numVertices; i++) {
            float xyz[3] = {v[i].x,v[i].y,v[i].z};
            for (int j=0;j<3;j++) { if(xyz[j]<lo[j])lo[j]=xyz[j]; if(xyz[j]>hi[j])hi[j]=xyz[j]; }
        }
        float (*box)[3] = (float (*)[3])(data + box_offset);
        for (int i=0;i<8;i++) for (int j=0;j<3;j++) box[i][j] = i>>j&1 ? hi[j] : lo[j];
        unsigned at = (unsigned)box, end = (unsigned)(list+k);
        list[0] = 0x12u<<24 | GU_VERTEX_32BITF;
        list[1] = 0x10u<<24 | (at>>8 & 0xf0000);
        list[2] = 0x01u<<24 | (at & 0xffffff);
        list[3] = 0x07u<<24 | 8; /* BOUNDINGBOX */
        list[4] = 0x10u<<24 | (end>>8 & 0xf0000);
        list[5] = 0x09u<<24 | (end & 0xffffff); /* BJUMP to RET when outside */
    }
    if (check) { /* the old list against this recording, addresses aside */
        int same = e->list && e->words == k + 1;
        for (int i = 0; same && i < k; i++) {
            unsigned c = list[i] >> 24;
            if (c != 0x10 && c != 0x01 && c != 0x02 && c != 0x09 && list[i] != e->list[i])
                same = 0;
        }
        sl_checks++;
        if (!same && sl_check_diffs++ < 8)
            p4_log("TRACE static list differs: atomic %p geometry %p words %d recorded %d\n", e->atomic, (void *)e->g, k + 1, e->words);
    }
    for (int i = 0; i < nreg; i++)
        memcpy(data + offset[i], rp[i], rb[i]);
    int indexed = 1; /* b418 */
    if (p4_static_flat) { /* b393 */
        char *flat = sl_flatten(list, k, &bytes);
        if (flat)
            free(data), data = flat, sl_flat_lists++, indexed = 0;
        else
            sl_flat_refused++;
    }
    float q_centre[3] = { 0, 0, 0 }, q_scale = 0;
    if (!indexed && !sl_env_base) /* b436; b616: an env-mapped atomic keeps float positions */
        sl_compile(q_centre, &q_scale, &list, &k, &data, &bytes);
    sceKernelDcacheWritebackRange(data, bytes);
    sceKernelDcacheWritebackRange(list, (k + 1) * 4);
    sl_drop(e);
    e->indexed = indexed;
    e->list = list, e->data = data, e->words = k + 1, e->draws = draws, e->bytes = bytes + (k + 1) * 4;
    memcpy(e->q_centre, q_centre, sizeof q_centre), e->q_scale = q_scale;
    e->split = 0, e->slotless = 0;
    sl_bytes += e->bytes;
    sl_records++;
    return 1;
}

/* b259: the atomic's triangles in runs of SL_PART, each run's bounding sphere (model space). b258 Heaven: 19 atomics a
   frame (the floor, the stairs) have a sphere past the guard band while every chunk the body tests is inside it. */
static void sl_parts(StaticList *e, const Geometry *g)
{
    const MeshHeader *header = g->mesh;
    const Mesh *mesh = (const Mesh *)((const char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    int strip = (header->flags & MESH_PRIM_MASK) == MESH_TRISTRIP, n = 0;
    const V3 *v = g->morphTarget->verts;
    float (*parts)[4] = malloc(SL_PARTS * sizeof *parts);
    if (!parts)
        return;
    for (int m = 0; m < header->numMeshes; m++) {
        const unsigned short *ix = mesh[m].indices;
        int ni = mesh[m].numIndices, tris = strip ? ni - 2 : ni / 3;
        for (int t0 = 0; t0 < tris; t0 += SL_PART) {
            if (n >= SL_PARTS) {
                free(parts);
                return;
            }
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
            for (int t = t0; t < tris && t < t0 + SL_PART; t++)
                for (int c = 0; c < 3; c++) {
                    int j = strip ? ix[t + c] : ix[t * 3 + c];
                    const float *p = &v[j].x;
                    for (int k = 0; k < 3; k++) {
                        if (p[k] < lo[k]) lo[k] = p[k];
                        if (p[k] > hi[k]) hi[k] = p[k];
                    }
                }
            float dx = hi[0] - lo[0], dy = hi[1] - lo[1], dz = hi[2] - lo[2];
            parts[n][0] = (lo[0] + hi[0]) * 0.5f, parts[n][1] = (lo[1] + hi[1]) * 0.5f, parts[n][2] = (lo[2] + hi[2]) * 0.5f;
            parts[n][3] = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz) * 1.001f + 1e-3f;
            if (!(parts[n][3] < 1e30f)) {
                free(parts);
                return;
            }
            n++;
        }
    }
    e->parts = parts, e->nparts = n;
}
P4_HOT static int sl_inside(const StaticList *e, const Matrix *model, const float *sphere)
{
    if (replay_unguarded(model, sphere))
        return 1;
    if (!e->parts || !p4_guard_clip || !guard_code)
        return 0;
    float near = *(float *)((char *)current_camera + CAMERA_NEAR) * 1.01f;
    for (int i = 0; i < e->nparts; i++)
        if (!guard_sphere_world(model, e->parts[i], near))
            return 0;
    return 1;
}

/* forget the non-camera part of the state shadow: what follows sends every state again. b323: the fog parameters
   too (a list being recorded must carry FOG1/FOG2/colour, not rely on what was sent before it), and a list called
   may leave GU_FOG on, so leaving the 3D pass turns it off. */
P4_HOT static void sl_forget(void)
{
    memset(&gs, 0, CALL_CAM0);
    memset((char *)&gs + CALL_CAM1, 0, sizeof gs - CALL_CAM1);
    fog_sent.known = 0;
    if (p4_fog)
        gu_fog_active = 1;
}
/* b323: what a recorded list's fog depends on beyond the render and Sky state of the key: the camera's fog and far
   planes (bind_fog). 0 with fog off. */
P4_HOT static unsigned sl_fog_key(void)
{
    if (!p4_fog || !current_camera)
        return 0;
    return hash_words(2166136261u, (const char *)current_camera + CAMERA_FAR, 2 * 4) | 1;
}

/* b264 mesh preparation. Each header retains the source primitive and index order; only its sphere is tighter.
   There is no geometry reduction or clipping bypass. Keep the wrappers alive while their cache keys are in use. */
P4_HOT static int sl_mesh_same(const SlMeshSet *s, const Geometry *g, const V3 *normals)
{
    if (g->locked || s->source != g || s->header != g->mesh || s->nmeshes != g->mesh->numMeshes || s->serial != g->mesh->serial ||
        s->mesh_flags != g->mesh->flags || s->flags != g->flags || s->nverts != g->numVertices || s->verts != g->morphTarget->verts ||
        s->uv != (g->numTexCoordSets ? g->texCoords[0] : 0) || s->prelit != g->preLit || s->normals != normals)
        return 0;
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    for (int i = 0; i < s->count; i++) {
        const Mesh *mi = &m[s->part[i].mi];
        if (s->part[i].source.indices != mi->indices || s->part[i].source.numIndices != mi->numIndices ||
            s->part[i].source.material != mi->material || translucent_material(mi->material, g->flags & 0x40))
            return 0;
    }
    return 1;
}
static SlMeshSet *sl_mesh_build(const Geometry *g, const V3 *normals, const Matrix *model)
{
    int nm = g->mesh->numMeshes;
    if (g->locked || nm < 1 || nm > 128 || g->numVertices <= 0 || !g->morphTarget->verts)
        return 0;
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    int n = nm;
    unsigned bytes = sizeof(SlMeshSet) + n * sizeof(SlMeshPart);
    if (sl_bytes + bytes > (unsigned)p4_static_list_budget)
        return 0;
    SlMeshSet *s = calloc(1, bytes);
    if (!s)
        return 0;
    s->source = g, s->header = g->mesh, s->count = n, s->nverts = g->numVertices;
    s->nmeshes = nm;
    s->serial = g->mesh->serial, s->mesh_flags = g->mesh->flags, s->flags = g->flags;
    s->verts = g->morphTarget->verts, s->uv = g->numTexCoordSets ? g->texCoords[0] : 0, s->prelit = g->preLit, s->normals = normals;
    for (int i = 0; i < nm; i++) {
        SlMeshPart *p = &s->part[i];
        /* Late passes and moving arrays stay together on the original path. */
        if (!m[i].indices || m[i].numIndices <= 0 || !m[i].material || translucent_material(m[i].material, g->flags & 0x40))
            goto refused;
        Mesh piece = m[i];
        p->mi = i;
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
        for (int j = 0; j < piece.numIndices; j++) {
            unsigned v = piece.indices[j];
            if (v >= (unsigned)g->numVertices)
                goto refused;
            const V3 *point = &g->morphTarget->verts[v];
            float xyz[3] = { point->x, point->y, point->z };
            for (int k = 0; k < 3; k++) {
                if (!isfinite(xyz[k]))
                    goto refused;
                if (xyz[k] < lo[k]) lo[k] = xyz[k];
                if (xyz[k] > hi[k]) hi[k] = xyz[k];
            }
        }
        p->geometry = *g;
        /* A freed wrapper's address can be reused. Force the first body draw to refresh LockMemo rather than
           trusting the previous wrapper's sampled hashes/UV shift at that same address. */
        p->geometry.locked = 1;
        p->target = *g->morphTarget;
        p->geometry.mesh = &p->draw.header;
        p->geometry.morphTarget = &p->target;
        p->target.parentGeom = &p->geometry;
        p->draw.header = *g->mesh;
        p->draw.header.numMeshes = 1;
        p->draw.header.totalIndices = piece.numIndices;
        p->draw.header.firstMeshOffset = (char *)&p->draw.mesh - (char *)(&p->draw.header + 1);
        p->draw.mesh = piece;
        p->source = m[p->mi];
        float dx = hi[0] - lo[0], dy = hi[1] - lo[1], dz = hi[2] - lo[2];
        for (int k = 0; k < 3; k++)
            p->target.sphere[k] = (lo[k] + hi[k]) * 0.5f;
        p->target.sphere[3] = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz) * 1.001f + 1e-3f;
        if (!(p->target.sphere[3] < 1e30f))
            goto refused;
        p->entry.atomic = &p->geometry;
        p->entry.stamp = cache_frame - 1; /* parent already passed the first-sight rule */
    }
    sl_bytes += bytes;
    sl_mesh_builds++;
    return s;
refused:
    free(s);
    return 0;
}


/* Uniform positive scale leaves unlit geometry and winding unchanged; translation stays in world units. */
P4_HOT static void sl_model(const StaticList *e, const Matrix *model)
{
    if (e->q_scale) { /* b436: model x translate(centre) x scale */
        Matrix m = model ? *model : (Matrix){.right={1,0,0},.up={0,1,0},.at={0,0,1}};
        const float *c = e->q_centre, s = e->q_scale;
        m.pos.x += m.right.x * c[0] + m.up.x * c[1] + m.at.x * c[2];
        m.pos.y += m.right.y * c[0] + m.up.y * c[1] + m.at.y * c[2];
        m.pos.z += m.right.z * c[0] + m.up.z * c[1] + m.at.z * c[2];
        m.right.x *= s; m.right.y *= s; m.right.z *= s;
        m.up.x *= s; m.up.y *= s; m.up.z *= s;
        m.at.x *= s; m.at.y *= s; m.at.z *= s;
        set_matrix(GU_MODEL, &m);
        return;
    }
    set_matrix(GU_MODEL, model);
}

/* b281 p4_inst_call: the next atomic of the same geometry, drawn right after a verified hit in the same state, takes the
   same list with its own matrix: no keys, no lookup. The list is in model space and starts from a forgotten GE state,
   so it serves every instance (Heaven: 84 flowers a frame, before b281 copied to world space every frame by
   p4_inst_batch). The guard-band test stays per instance. Same frame, camera, render and sky state, pixel mask,
   texture generation and no normals (lights), else the usual path. 0: as b280. */
int p4_inst_call = 1;
static struct {
    const Geometry *g;
    const StaticList *e;
    const void *camera;
    unsigned frame, texgen, mask, draws, compile_key;
    unsigned *list;
    int render[MAX_STATE];
    unsigned sky[8];
    int lit, uv_pack;
    SceneLight light;
} sl_memo;
static unsigned sl_memo_hits, sl_memo_why[8]; /* b282: why the memo was not taken (same geometry only) */
P4_HOT static void sl_memo_set(const StaticList *e, const Geometry *g, const V3 *normals)
{
    if (!p4_inst_call)
        return;
    if (e->gview || e->pack) { /* b288: cut for this model's view; b531: pack lists keep their own box test */
        sl_memo.g = 0;
        return;
    }
    sl_memo.lit = normals != 0;
    sl_memo.uv_pack = p4_static_uv_pack;
    sl_memo.compile_key = sl_compile_key();
    if (normals) /* b282: lit instances too, while the scene's lights stay (GE lights are in the world) */
        sl_memo.light = scene_lights();
    sl_memo.g = g, sl_memo.e = e, sl_memo.camera = current_camera, sl_memo.frame = cache_frame;
    sl_memo.texgen = texture_generation, sl_memo.mask = pixel_mask, sl_memo.list = e->list, sl_memo.draws = e->draws;
    memcpy(sl_memo.render, render_state, sizeof sl_memo.render);
    memcpy(sl_memo.sky, sky_state, sizeof sl_memo.sky);
}
/* 1: drawn from the memo */
P4_HOT static int sl_memo_try(const Geometry *g, const Matrix *model, const V3 *normals)
{
    if (!p4_inst_call || sl_memo.g != g)
        return 0;
    int why = sl_memo.lit != (normals != 0) || sl_memo.uv_pack != p4_static_uv_pack ||
              sl_memo.compile_key != sl_compile_key() ? 1 :
              sl_memo.frame != cache_frame || sl_memo.camera != current_camera ? 2 :
              sl_memo.texgen != texture_generation || sl_memo.mask != pixel_mask ? 3 : sl_memo.e->list != sl_memo.list || !sl_memo.list ? 4 :
              shadow_shear_m || rtt_target || draw_fixed_alpha || draw_skin_alpha ? 5 : memcmp(sl_memo.sky, sky_state, sizeof sl_memo.sky) ? 6 :
              memcmp(sl_memo.render, render_state, sizeof sl_memo.render) ? 7 : 0;
    if (!why && normals) {
        SceneLight now = scene_lights();
        why = memcmp(&now, &sl_memo.light, sizeof now) ? 1 : 0;
    }
    if (!why && !sl_inside(sl_memo.e, model, g->morphTarget->sphere))
        why = 8;
    if (why) {
        sl_memo_why[why & 7]++;
        return 0;
    }
    begin_frame();
    gu_mesh_begin();
    set_camera();
    sl_model(sl_memo.e, model);
    unsigned *l = gu_list->current;
    l[0] = 0x10u << 24 | ((unsigned)sl_memo.list >> 8 & 0xf0000); /* BASE */
    l[1] = 0x0Au << 24 | ((unsigned)sl_memo.list & 0xffffff);      /* CALL */
    gu_list->current = l + 2;
    sl_forget();
    replay.valid = 0;
    sl_memo_hits++;
    if (wd_watch)
        wd_note(sl_memo.e, sl_memo.list, sl_memo.draws, model, normals, 1);
    mesh_draw_calls += sl_memo.draws;
    draws_since_stall += sl_memo.draws;
    if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
        stall_flush();
    return 1;
}

/* b439: the list's rasters and their generations, with the global epoch */
P4_HOT static unsigned sl_tex_hash(const void *const *tex, int n)
{
    unsigned h = 2166136261u ^ texture_epoch * 0x9e3779b1u;
    for (int i = 0; i < n; i++) {
        unsigned w[2] = { (unsigned)tex[i], raster_gen(tex[i]) };
        h = hash_words(h, w, sizeof w);
    }
    return h;
}
P4_HOT static int sl_tex_same(const StaticList *e, unsigned texgen)
{
    if (rgen_full || e->ntex == 255 || (e->ntex && !e->tex))
        return e->texgen == texgen;
    return e->texkey == sl_tex_hash(e->tex, e->ntex);
}
static void sl_tex_keep(StaticList *e)
{
    free(e->tex), e->tex = 0, e->ntex = 255;
    if (sl_ntex > SL_TEX || (sl_ntex && !(e->tex = malloc(sl_ntex * sizeof *e->tex))))
        return;
    memcpy(e->tex, sl_tex, sl_ntex * sizeof *e->tex);
    e->ntex = sl_ntex;
    e->texkey = sl_tex_hash(e->tex, e->ntex);
}
/* 1: the entry is drawn (from its list, or through the body while recording). */
P4_HOT static int sl_draw(StaticList *e, const void *atomic, const Geometry *g, const Matrix *model, const V3 *normals)
{
    float (*uv)[2] = g->numTexCoordSets ? g->texCoords[0] : 0;
    int modulate = (g->flags & 0x40) != 0;
    const float *sphere = g->morphTarget->sphere;
    unsigned last = e->stamp;
    if (!e->list && last + 1 != cache_frame) { /* b259: recorded from the second frame in a row it is seen */
        e->stamp = cache_frame;
        sl_misses[1]++;
        (sl_in_part ? sl_nolist_parts : sl_nolist)[SL_WHY_UNSEEN]++;
        return 0;
    }
    if (e->list && e->gview) { /* b288: cut for one view; another view takes the body again */
        unsigned now[SL_VIEW];
        sl_view_now(now, model);
        if (!p4_static_guard_lists || !sl_view_near(now, e->gview)) {
            sl_guard_why[memcmp(now, e->gview, 12 * 4) ? 0 : memcmp(now + 12, e->gview + 12, 18 * 4) ? 1 : 2]++;
            static unsigned logged;
            if (logged < 12) {
                int w = 0;
                while (w < SL_VIEW - 1 && now[w] == e->gview[w])
                    w++;
                logged++;
                p4_log("TRACE guard list view: entry %p word %d was %08x now %08x; camera %08x/%08x frame %u built %u\n", (void *)e, w,
                       e->gview[w], now[w], e->gview[12], now[12], cache_frame, e->built);
            }
            /* the guard result needs the new view still for two frames first; a view that keeps changing (a camera
               that drifts, a moving part) goes the long way for a while instead of recording again and again */
            e->gchurn = cache_frame - e->built < 32 ? e->gchurn + 1 : 0;
            e->retry = cache_frame + (e->gchurn >= 2 ? 300 : 2);
            e->why = SL_WHY_VIEW;
            sl_guard_churned += e->gchurn >= 2;
            sl_drop(e);
            e->stamp = cache_frame;
            sl_guard_moved++;
            return 0;
        }
        sl_guard_hits++;
    } else if (e->list && !sl_inside(e, model, sphere)) { /* near the camera: the body cuts it on the CPU */
        e->split = 1, e->split_at = cache_frame;
        e->stamp = cache_frame;
        sl_misses[0]++;
        return 0;
    }
    prof_begin(PROF_LSTATE); /* b445: the parts of a list hit, profiled */
    unsigned state = sl_state_key();
    prof_end(PROF_LSTATE);
    prof_begin(PROF_LMAT);
    unsigned materials = sl_material_key(g), texgen = texture_generation;
    prof_end(PROF_LMAT);
    prof_begin(PROF_LBITS);
    unsigned bits = sl_bits(), light = 0;
    prof_end(PROF_LBITS);
    if (normals) {
        prof_begin(PROF_LLIGHT);
        SceneLight l = scene_lights();
        light = hash_words(2166136261u, &l, sizeof l);
        prof_end(PROF_LLIGHT);
    }
    int same = e->g == g && e->verts == g->morphTarget->verts && e->uv == uv && e->prelit == g->preLit && e->normals == normals &&
               e->count == g->numVertices && e->modulate == modulate && e->camera == current_camera && e->envb == sl_env_base;
    prof_begin(PROF_LTEX);
    int hit = e->list && same && !g->locked && e->state == state && e->materials == materials && sl_tex_same(e, texgen) && e->bits == bits &&
              e->light == light;
    prof_end(PROF_LTEX);
    e->stamp = cache_frame;
    if (hit && !((p4_static_list_check || p4_static_uv_check) && !(cache_frame & 63))) {
        prof_begin(PROF_LCALL);
        if (wd_watch) /* b453 world_direct.h learns this call */
            wd_note(e, e->list, e->draws, model, normals, 0);
        begin_frame();
        gu_mesh_begin();
        set_camera();
        sl_model(e, model);
        unsigned *l = gu_list->current;
        l[0] = 0x10u << 24 | ((unsigned)e->list >> 8 & 0xf0000); /* BASE */
        l[1] = 0x0Au << 24 | ((unsigned)e->list & 0xffffff);      /* CALL */
        gu_list->current = l + 2;
        sl_forget(); /* the list left the GE in its own state */
        replay.valid = 0;
        sl_hits++;
        ds_draws[e->indexed][DS_SLPLAY] += e->draws; /* b418 */
        if (e->atomic) /* a whole atomic's entry, not a mesh part's */
            sl_memo_set(e, g, normals);
        mesh_draw_calls += e->draws;
        draws_since_stall += e->draws;
        if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
            stall_flush();
        prof_end(PROF_LCALL);
        return 1;
    }
    if (!hit) {
        sl_misses[!e->list ? 1 : !same ? 2 : g->locked ? 3 : e->state != state ? 4 : e->materials != materials ? 5 : !sl_tex_same(e, texgen) ? 6 : 7]++;
        if (!e->list)
            (sl_in_part ? sl_nolist_parts : sl_nolist)[(int)(e->retry - cache_frame) > 0 ? e->why : SL_WHY_NOW]++;
        if ((int)(e->retry - cache_frame) > 0)
            return 0; /* refused or changing lately: the usual path for a while */
        if (!e->list && e->why == SL_WHY_GUARD && p4_sl_guard_still) { /* b741: record only on a view seen in 3 frames running */
            unsigned now[SL_VIEW];
            sl_view_now(now, model);
            unsigned h = hash_words(2166136261u, now, sizeof now);
            if (h != e->vhash)
                e->vhash = h, e->vstill = 0;
            else if (e->vstill < 255)
                e->vstill++;
            if (e->vstill < (p4_sl_guard_still > 2 ? p4_sl_guard_still : 2)) { /* b742: N > 2 = N still frames */
                e->retry = cache_frame + 1;
                sl_guard_still_skips++;
                return 0;
            }
        }
        if (e->list && cache_frame - e->built < 8 && ++e->churn >= 3) { /* inputs that keep changing */
            sl_drop(e);
            e->churn = 0, e->retry = cache_frame + 256;
            e->why = SL_WHY_CHURN;
            return 0;
        }
    }
    if (!hit && p4_sl_record_budget > 0 && sl_record_frame == cache_frame && sl_record_frame_us >= (unsigned)p4_sl_record_budget) {
        e->retry = cache_frame + 1; /* b773: over this frame's recording budget */
        sl_budget_skips++;
        return 0;
    }
    /* record: the body from a forgotten state, inline */
    unsigned record_t0 = sceKernelGetSystemTimeLow();
    begin_frame();
    gu_mesh_begin();
    set_camera();
    sl_forget();
    replay.valid = 0;
    unsigned late = late_queued;
    unsigned *from = gu_list->current;
    sl_recording = 1, sl_nslots = 0, sl_ntex = 0;
    sl_nextra = 0, sl_gbad = 0, sl_gview_set = 0, sl_uv_slots = 0, sl_uv_short = 0;
    mesh_model_begin = mesh_model_mark = 0;
    gu_object_stack_depth++; /* no stall-address update inside the words */
    draw_geometry = (Geometry *)g;
    draw_site = DS_SLREC; /* b418 */
    draw_meshes_body(g->mesh, g->morphTarget->verts, uv, g->preLit, g->numVertices, model, modulate, normals, sphere);
    draw_site = DS_OTHER;
    draw_geometry = 0;
    draw_material_ge = 0;
    gu_object_stack_depth--;
    sl_recording = 0;
    if (sl_uv_short) /* b353: record with packed UVs once temporary memory is back */
        sl_gbad = 1, static_uv_retries++;
    unsigned view[SL_VIEW];
    if (sl_gview_set && !sl_gbad) { /* the cut was made for the matrix this entry is drawn with */
        sl_view_now(view, model);
        if (memcmp(view, sl_gview_rec, sizeof view))
            sl_gbad = 1;
    }
    unsigned *gview = sl_gview_set && !sl_gbad ? malloc(sizeof view) : 0;
    if (sl_gview_set && !sl_gbad && !gview)
        sl_gbad = 1;
    unsigned keep_t0 = sceKernelGetSystemTimeLow();
    int kept = late_queued == late && !sl_gbad && sl_keep(e, from, gu_list->current, hit, g);
    sl_keep_us += sceKernelGetSystemTimeLow() - keep_t0;
    if (late_queued != late)
        sl_refused[6]++;
    else if (sl_gbad && !sl_uv_short)
        sl_guard_refused++;
    if (kept && gview) {
        memcpy(gview, view, sizeof view);
        e->gview = gview, gview = 0;
        sl_guard_lists++;
    }
    free(gview);
    if (kept) {
        e->built = cache_frame;
        sl_parts(e, g); /* checked only when the atomic's own sphere is not inside */
        e->g = g, e->verts = g->morphTarget->verts, e->uv = uv, e->prelit = g->preLit, e->normals = normals, e->count = g->numVertices;
        e->modulate = modulate, e->camera = current_camera, e->state = state, e->materials = materials, e->texgen = texgen;
        e->envb = sl_env_base;
        sl_tex_keep(e); /* b439 */
        e->bits = bits, e->light = light;
        /* b590: the next instance in this frame takes the memo instead of recording its own copy. After a load every
           copy of a prop is recorded in the same frame, and from the next one the memo draws them all from the first:
           PSP b589, Junes: 27 such lists, 857 KB, never read again. Not after a texture changed while recording. */
        if (e->atomic && texture_generation == texgen)
            sl_memo_set(e, g, normals);
    } else if (!hit) {
        sl_drop(e);
        /* try again later (a mesh not in the cache yet records on a later frame); b288: a guard result not ready yet
           (moving camera, or the result's two frames) soon */
        e->retry = cache_frame + (sl_gbad && late_queued == late ? 2 : 32);
        e->why = late_queued != late ? SL_WHY_LATE : sl_gbad ? SL_WHY_GUARD : SL_WHY_KEEP;
    }
    sl_record_time(sceKernelGetSystemTimeLow() - record_t0);
    if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
        stall_flush();
    return 1;
}

P4_HOT static int sl_mesh_draw(SlMeshSet *s, const Matrix *model, const V3 *normals)
{
    begin_frame();
    gu_mesh_begin();
    for (int i = 0; i < s->count; i++) {
        SlMeshPart *p = &s->part[i];
        const V3 *part_normals = normals;
        unsigned hits = sl_hits;
        sl_in_part = 1;
        int drawn = sl_draw(&p->entry, &p->geometry, &p->geometry, model, part_normals);
        sl_in_part = 0;
        if (!drawn) {
            draw_geometry = &p->geometry;
            draw_meshes(p->geometry.mesh, p->target.verts, p->geometry.numTexCoordSets ? p->geometry.texCoords[0] : 0,
                        p->geometry.preLit, p->geometry.numVertices, model, p->geometry.flags & 0x40, part_normals, p->target.sphere);
            draw_geometry = 0;
        }
        sl_mesh_hits += sl_hits != hits;
        sl_mesh_fallback += sl_hits == hits;
    }
    return 1;
}

#include "static_pack_runtime.h"
#include "camlog.h" /* b536 p4_camlog */
/* The complete atomic stays the first choice. Split only entries refused while recording or crossing the band. */
P4_HOT static int sl_try(const void *atomic, const Geometry *g, const Matrix *model, const V3 *normals)
{
    if (!p4_static_list || !p4_state_cache || p4_draw_batch <= 1 || shadow_shear_m || (rtt_target && !p4_sl_rtt) || p4_mesh_frustum || p4_probe_depth_mode ||
        p4_probe_3d || p4_hide_material || (normals && !p4_ge_light) ||
        !(g->morphTarget->sphere[3] > 0) || !current_camera || draw_fixed_alpha || draw_skin_alpha) {
        sp_why = 20;
        return 0;
    }
    if (g->mesh->numMeshes > SL_MESHES && !p4_static_mesh_lists) {
        sp_why = 21;
        return 0;
    }
    prof_begin(PROF_LFIND);
    StaticList *e = sl_find(rtt_target ? (const char *)atomic + 1 : atomic); /* b402: own entries in camera textures */
    prof_end(PROF_LFIND);
    if (!e) {
        sp_why = 22;
        return 0;
    }
    if (p4_camlog)
        camlog_atomic(atomic, g, model, normals);
    sp_why = 0;
    int packed = sl_env_base ? 0 : static_pack_try(e, g, model, normals); /* the pack refuses env maps */
    if (packed)
        return packed > 0; /* -1: its packet is still to be made; the plain path, no list recorded */
    if (gs_slim(g))
        return 0; /* b816: no RenderWare arrays to record from; the body restores them first */
    if (e->pack)
        return 0; /* b531: drawn again in a state the pack refuses (battle: every frame): the plain path, so the
                     recorded pack list and its binding stay for the next frame */
    sl_rtt_hits += rtt_target != 0;
    if (e->meshes && (!p4_static_mesh_lists || !sl_mesh_same(e->meshes, g, normals))) {
        sl_drop(e);
        e->retry = 0;
    }
    if (e->split && p4_static_split_retry && cache_frame - e->split_at >= (e->split_wait ? e->split_wait : 256u)) {
        /* b581: a split is tried as one list again (256 frames, doubling to 8192 while it keeps splitting) */
        e->split_wait = e->split_wait ? (e->split_wait < 8192 ? e->split_wait * 2 : 8192) : 512;
        e->split = 0, e->slotless = 0;
        sl_drop(e);
        sl_split_retries++;
    }
    if (p4_static_mesh_lists && !e->meshes && !g->locked && e->stamp + 1 == cache_frame &&
        (e->split || g->mesh->numMeshes > SL_MESHES)) {
        unsigned t0 = sceKernelGetSystemTimeLow();
        SlMeshSet *s = sl_mesh_build(g, normals, model);
        unsigned us = sceKernelGetSystemTimeLow() - t0;
        sl_record_time(us);
        sl_keep_us += us; /* all of it is preparation: nothing is drawn here */
        if (s) {
            sl_drop(e);
            e->meshes = s;
        }
    }
    if (e->meshes) {
        e->stamp = cache_frame;
        return sl_mesh_draw(e->meshes, model, normals);
    }
    if (g->mesh->numMeshes > SL_MESHES) {
        e->stamp = cache_frame;
        return 0;
    }
    return sl_draw(e, atomic, g, model, normals);
}
#ifdef P4_HW_PROFILE
/* b740 p4_move_census: what an sl_try call ended as, and its cycles (profiler cycles when live, else us x 333).
   Outcomes from the counters sl_try/sl_draw already keep, in this order: hit, record kept, record refused (guard
   result not ready), record refused (other), view moved (guard list dropped), not inside (split), unseen (first
   frame), waiting (retry time, why), drawn otherwise (pack, parts), not tried. */
enum { SLO_HIT, SLO_KEPT, SLO_GUARD, SLO_REFUSED, SLO_VIEW, SLO_INSIDE, SLO_UNSEEN, SLO_WAIT, SLO_OTHER, SLO_NONE, SLO_N };
static const char *const slo_name[SLO_N] = { "hit", "kept", "refused-guard", "refused-other", "view-moved", "not-inside", "unseen", "waiting",
                                             "drawn-other", "not-tried" };
static unsigned slo_calls[SLO_N];
static unsigned long long slo_cyc[SLO_N];
static unsigned slo_wait_why[SL_WHY_N];
enum { SLO_TOP = 16 };
static struct { const Geometry *g; unsigned calls[SLO_N]; unsigned long long cyc; int nv, nt, nm; } slo_top[SLO_TOP];
static inline unsigned slo_now(void)
{
    return prof_state > 0 ? prof_regs[1 + prof_index[0]] : sceKernelGetSystemTimeLow() * 333u;
}
static int sl_try(const void *atomic, const Geometry *g, const Matrix *model, const V3 *normals);
static int sl_try_census(const void *atomic, const Geometry *g, const Matrix *model, const V3 *normals)
{
    if (!p4_move_census)
        return sl_try(atomic, g, model, normals);
    unsigned hits = sl_hits, recs = sl_records, guard = sl_guard_refused, moved = sl_guard_moved, inside = sl_misses[0];
    unsigned unseen = sl_nolist[SL_WHY_UNSEEN] + sl_nolist_parts[SL_WHY_UNSEEN], refused = 0, waits[SL_WHY_N];
    for (int i = 0; i < 8; i++)
        refused += sl_refused[i];
    for (int i = 0; i < SL_WHY_N; i++)
        waits[i] = sl_nolist[i] + sl_nolist_parts[i];
    unsigned t0 = slo_now();
    int r = sl_try(atomic, g, model, normals);
    unsigned dt = slo_now() - t0, refused2 = 0;
    for (int i = 0; i < 8; i++)
        refused2 += sl_refused[i];
    int o = sl_hits != hits ? SLO_HIT : sl_records != recs ? SLO_KEPT : sl_guard_refused != guard ? SLO_GUARD : refused2 != refused ? SLO_REFUSED :
            sl_guard_moved != moved ? SLO_VIEW : sl_misses[0] != inside ? SLO_INSIDE :
            sl_nolist[SL_WHY_UNSEEN] + sl_nolist_parts[SL_WHY_UNSEEN] != unseen ? SLO_UNSEEN : r ? SLO_OTHER : SLO_NONE;
    if (o == SLO_NONE)
        for (int i = 0; i < SL_WHY_N; i++)
            if (sl_nolist[i] + sl_nolist_parts[i] != waits[i])
                o = SLO_WAIT, slo_wait_why[i]++;
    slo_calls[o]++, slo_cyc[o] += dt;
    if (o != SLO_HIT && o != SLO_NONE) { /* the costly ones by geometry */
        int k = 0, low = 0;
        for (; k < SLO_TOP && slo_top[k].g != g; k++)
            if (slo_top[k].cyc < slo_top[low].cyc)
                low = k;
        if (k == SLO_TOP) {
            k = low;
            memset(&slo_top[k], 0, sizeof slo_top[k]);
            slo_top[k].g = g, slo_top[k].nv = g->numVertices, slo_top[k].nt = g->numTriangles, slo_top[k].nm = g->mesh->numMeshes;
        }
        slo_top[k].calls[o]++, slo_top[k].cyc += dt;
    }
    return r;
}
__attribute__((noinline, cold)) static void slo_report(unsigned frames)
{
    if (!p4_move_census || !frames)
        return;
    /* two lines: the log cuts a line at ~256 characters */
#define SLO_K(o) slo_calls[o], (unsigned)(slo_cyc[o] / 1000)
    p4_log("move census asl 0 per 256 frames (calls/kcycles): hit %u/%uk kept %u/%uk refused-guard %u/%uk refused-other %u/%uk view-moved %u/%uk\n",
           SLO_K(SLO_HIT), SLO_K(SLO_KEPT), SLO_K(SLO_GUARD), SLO_K(SLO_REFUSED), SLO_K(SLO_VIEW));
    p4_log("move census asl 1 per 256 frames (calls/kcycles): not-inside %u/%uk unseen %u/%uk waiting %u/%uk drawn-other %u/%uk not-tried %u/%uk\n",
           SLO_K(SLO_INSIDE), SLO_K(SLO_UNSEEN), SLO_K(SLO_WAIT), SLO_K(SLO_OTHER), SLO_K(SLO_NONE));
#undef SLO_K
    p4_log("move census asl waiting by why: unseen %u view %u churn %u guard %u late %u keep %u now %u\n", slo_wait_why[0], slo_wait_why[1],
           slo_wait_why[2], slo_wait_why[3], slo_wait_why[4], slo_wait_why[5], slo_wait_why[6]);
    for (int k = 0; k < SLO_TOP; k++) {
        if (!slo_top[k].g || slo_top[k].cyc < 100000)
            continue;
        p4_log("move census asl geometry %p v%d t%d meshes %d: %uk cycles; kept %u refused-guard %u refused-other %u view %u inside %u unseen %u wait %u other %u\n",
               (const void *)slo_top[k].g, slo_top[k].nv, slo_top[k].nt, slo_top[k].nm, (unsigned)(slo_top[k].cyc / 1000), slo_top[k].calls[SLO_KEPT],
               slo_top[k].calls[SLO_GUARD], slo_top[k].calls[SLO_REFUSED], slo_top[k].calls[SLO_VIEW], slo_top[k].calls[SLO_INSIDE],
               slo_top[k].calls[SLO_UNSEEN], slo_top[k].calls[SLO_WAIT], slo_top[k].calls[SLO_OTHER]);
    }
    memset(slo_calls, 0, sizeof slo_calls), memset(slo_cyc, 0, sizeof slo_cyc), memset(slo_wait_why, 0, sizeof slo_wait_why);
    memset(slo_top, 0, sizeof slo_top);
}
#else
#define sl_try_census sl_try
#endif
#ifdef P4_HW_PROFILE
/* b588 memory audit (p4_mem_audit): what the static lists' bytes are. Rows by what the pack holds for the geometry
   (world packet, plain entry, none, never asked), for lists that carry their own vertices; then pack lists (words
   only), WorldKeep copies and the parts of split atomics. idle: not drawn for 300 frames (a list the field's direct
   path replays is stamped too). copies: same geometry and vertices as an earlier row's list. */
static void sl_audit(void)
{
    enum { A_WORLD, A_PLAIN, A_NONE, A_UNASKED, A_PACK, A_KEEP, A_PART, A_N };
    static const char *const name[A_N] = { "own vertices, world packet exists", "own vertices, plain pack entry exists",
        "own vertices, no pack entry", "own vertices, pack never asked", "pack list (words)", "world keep (3 copies)", "split parts" };
    struct { unsigned n, bytes, words, idle, idle_bytes, copies, copy_bytes; } row[A_N] = { 0 };
    struct { const Geometry *g; unsigned bytes, n, cls; } top[12] = { { 0 } };
    int shown = 0;
    for (int i = 0; sl_table && i < SL_SLOTS; i++) {
        const StaticList *e = &sl_table[i];
        const StaticPackRef *r = e->offline;
        if (e->wkeep)
            row[A_KEEP].n++, row[A_KEEP].bytes += ((const WorldKeep *)e->wkeep)->bytes * 3 + sizeof(WorldKeep);
        for (int p = -1; p < (e->meshes ? e->meshes->count : 0); p++) {
            const StaticList *x = p < 0 ? e : &e->meshes->part[p].entry;
            if (!x->list)
                continue;
            int c = p >= 0 ? A_PART : x->pack ? A_PACK : !r ? A_UNASKED : !r->h ? A_NONE : r->h->magic == P4ST_WORLD ? A_WORLD : A_PLAIN;
            row[c].n++, row[c].bytes += x->bytes, row[c].words += x->words * 4;
            if (cache_frame - x->stamp > 300)
                row[c].idle++, row[c].idle_bytes += x->bytes;
            if (c == A_UNASKED && shown++ < 12)
                p4_log("slaudit unasked: atomic %08x rtt %u geometry %08x verts %d bytes %d built %u stamp %u now %u retry %d why %u split %d gview %d\n",
                       (unsigned)x->atomic & ~1u, (unsigned)x->atomic & 1u, (unsigned)x->g, x->count, x->bytes, x->built, x->stamp,
                       cache_frame, (int)(x->retry - cache_frame), x->why, x->split, x->gview != 0);
            for (int j = 0; p < 0 && !x->pack && j < i; j++) {
                const StaticList *y = &sl_table[j];
                if (y->list && !y->pack && y->verts == x->verts && y->g == x->g) {
                    row[c].copies++, row[c].copy_bytes += x->bytes;
                    break;
                }
            }
            int k = 0;
            while (k < 12 && top[k].g && top[k].g != x->g)
                k++;
            if (k < 12)
                top[k].g = x->g, top[k].bytes += x->bytes, top[k].n++, top[k].cls = c;
        }
    }
    p4_log("slaudit total %u KB, table %u KB\n", sl_bytes >> 10, (unsigned)(SL_SLOTS * sizeof *sl_table) >> 10);
    for (int c = 0; c < A_N; c++)
        p4_log("slaudit %s: %u lists %u KB (words %u KB) idle %u %u KB copies %u %u KB\n", name[c], row[c].n, row[c].bytes >> 10,
               row[c].words >> 10, row[c].idle, row[c].idle_bytes >> 10, row[c].copies, row[c].copy_bytes >> 10);
    for (int k = 0; k < 12 && top[k].g; k++)
        p4_log("slaudit geometry %08x: %u lists %u B, class %u\n", (unsigned)top[k].g, top[k].n, top[k].bytes, top[k].cls);
}
#endif
static void sl_report(void)
{
#ifdef P4_HW_PROFILE
    { extern int p4_mem_audit; if (p4_mem_audit) sl_audit(); }
#endif
    static_pack_report();
    p4_log("static UV pack %d check %d: vertices %u vertex_bytes_saved %u temp_bytes %u refused %u checks %u diffs %u per 256 frames\n",
           p4_static_uv_pack, p4_static_uv_check, static_uv_vertices, static_uv_bytes, static_uv_temp_bytes, static_uv_refused, static_uv_checks, static_uv_diffs);
    p4_log("static UV kept float: small %u translucent %u matfx %u format %u range %u memory %u (lists retried %u) per 256 frames\n",
           static_uv_why[0], static_uv_why[1], static_uv_why[2], static_uv_why[3], static_uv_why[4], static_uv_why[5], static_uv_retries);
    static_uv_retries = 0;
    memset(static_uv_why, 0, sizeof static_uv_why);
    if (p4_static_flat) /* b393: lists recorded since the last line; data bytes indexed -> flat */
        p4_log("static flat: lists %u refused %u bytes %u -> %u\n", sl_flat_lists, sl_flat_refused, sl_flat_in, sl_flat_out);
    if (p4_static_flat) /* b411 */
        p4_log("static colour16 %d: lists %u, kept 8888 for alpha %u\n", p4_static_colour16, sl_c16_lists, sl_c16_alpha);
    sl_c16_lists = sl_c16_alpha = 0;
    p4_log("ge compile: lists %u (s8 %u s16 %u, no vertex colour %u, strip draws %u) bytes %u -> %u\n", slc_lists, slc_s8, slc_s16, slc_plain, slc_strips, slc_in, slc_out);
    slc_lists = slc_s8 = slc_s16 = slc_plain = slc_strips = slc_in = slc_out = 0;
    if (p4_sl_rtt) /* b402 */
        p4_log("static lists in camera textures: tries %u per 256 frames\n", sl_rtt_hits);
    sl_rtt_hits = 0;
    sl_flat_lists = sl_flat_refused = sl_flat_in = sl_flat_out = 0;
    static_uv_vertices = static_uv_bytes = static_uv_refused = static_uv_checks = static_uv_diffs = 0;
    p4_log("static list %d check %d per 256 frames: hits %u records %u, %u KB; misses new %u changed %u guard %u locked %u state %u material %u texture %u other %u\n",
           p4_static_list, p4_static_list_check, sl_hits, sl_records, sl_bytes / 1024, sl_misses[1], sl_misses[2], sl_misses[0], sl_misses[3],
           sl_misses[4], sl_misses[5], sl_misses[6], sl_misses[7]);
    p4_log("static list refused: marks %u size %u slot %u memory %u flow %u address %u late %u; checks %u diffs %u; evictions %u; reserve %d KB refused %u\n", sl_refused[0], sl_refused[1],
           sl_refused[2], sl_refused[3], sl_refused[4], sl_refused[5], sl_refused[6], sl_checks, sl_check_diffs, sl_evictions,
           p4_list_reserve_kb, sl_reserve_refused);
    sl_reserve_refused = 0;
    p4_log("static record size reasons: empty %u words %u no_slots %u many_slots %u per 256 frames\n",
           sl_size_why[0], sl_size_why[1], sl_size_why[2], sl_size_why[3]);
    p4_log("static guard lists %d per 256 frames: hits %u records %u view changed %u (model %u camera %u options %u) held %u not ready %u; still %d skipped %u\n",
           p4_static_guard_lists, sl_guard_hits, sl_guard_lists, sl_guard_moved, sl_guard_why[0], sl_guard_why[1], sl_guard_why[2],
           sl_guard_churned, sl_guard_refused, p4_sl_guard_still, sl_guard_still_skips);
    sl_guard_still_skips = 0;
    sl_guard_hits = sl_guard_lists = sl_guard_moved = sl_guard_refused = sl_guard_churned = 0;
    memset(sl_guard_why, 0, sizeof sl_guard_why);
#ifdef P4_HW_PROFILE
    slo_report(256); /* b740 */
#endif
    memset(sl_size_why, 0, sizeof sl_size_why);
    sl_evictions = 0;
    p4_log("inst call %d: instances %u per 256 frames; not taken: guard %u lit %u frame %u texture %u list %u pass %u sky %u render %u\n",
           p4_inst_call, sl_memo_hits, sl_memo_why[0], sl_memo_why[1], sl_memo_why[2], sl_memo_why[3], sl_memo_why[4], sl_memo_why[5],
           sl_memo_why[6], sl_memo_why[7]);
    sl_memo_hits = 0;
    memset(sl_memo_why, 0, sizeof sl_memo_why);
    p4_log("static mesh lists %d per 256 frames: hits %u fallback %u builds %u\n", p4_static_mesh_lists, sl_mesh_hits, sl_mesh_fallback, sl_mesh_builds);
    p4_log("static split retry %d: %u\n", p4_static_split_retry, sl_split_retries), sl_split_retries = 0; /* b581 */
    sl_mesh_hits = sl_mesh_fallback = sl_mesh_builds = 0;
    p4_log("static no-list draws (whole/parts) per 256 frames: unseen %u/%u view %u/%u churn %u/%u guard %u/%u late %u/%u keep %u/%u now %u/%u\n",
           sl_nolist[0], sl_nolist_parts[0], sl_nolist[1], sl_nolist_parts[1], sl_nolist[2], sl_nolist_parts[2], sl_nolist[3], sl_nolist_parts[3],
           sl_nolist[4], sl_nolist_parts[4], sl_nolist[5], sl_nolist_parts[5], sl_nolist[6], sl_nolist_parts[6]);
    memset(sl_nolist, 0, sizeof sl_nolist), memset(sl_nolist_parts, 0, sizeof sl_nolist_parts);
    p4_log("static record time: %u us (keep %u us), worst frame %u us per 256 frames; budget %d skips %u\n", sl_record_us, sl_keep_us,
           sl_record_worst_us, p4_sl_record_budget, sl_budget_skips);
    sl_record_us = sl_keep_us = sl_record_worst_us = sl_budget_skips = 0;
    sl_hits = sl_records = sl_checks = 0;
    memset(sl_refused, 0, sizeof sl_refused);
    memset(sl_misses, 0, sizeof sl_misses);
}
