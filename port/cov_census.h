/* b761 p4_cov_census (profiling builds): which geometry still takes RenderWare's body (atomic_render_body) and
   where it goes from there. Every atomic the body sees gets a class (the first that applies: shadow, camera
   texture, skinned, MatFX env, translucent, lit, moving rigid, still rigid) and a path (culled, instance batch, memo,
   far proxy, prepared list, world packet, env list, GE skin, CPU skin, CPU guard cut, plain draw, fx_direct, other); calls,
   vertices and cycles per class x path, and for the still/moving rigid ones that did not end on a world packet the
   static pack's reason (sp_why). The atomics world_direct.h draws without the body (WD_CALL, WD_PACK) are not here:
   its "world direct check" line counts them. docs/flat_render.md, "Coverage". */
#ifdef P4_HW_PROFILE
int p4_cov_census = 0;
enum { CC_STILL, CC_MOVING, CC_LIT, CC_ALPHA, CC_ENV, CC_SKIN, CC_SHADOW, CC_RTT, CC_N };
enum { CP_CULL, CP_IB, CP_MEMO, CP_FP, CP_LIST, CP_PACK, CP_ENVLIST, CP_GESKIN, CP_CPUSKIN, CP_GUARD, CP_PLAIN, CP_FX, CP_OTHER, CP_N };
static const char *const cc_name[CC_N] = { "still", "moving", "lit", "alpha", "env", "skin", "shadow", "rtt" };
static const char *const cp_name[CP_N] = { "cull", "ib", "memo", "fp", "list", "pack", "envlist", "geskin", "cpuskin", "guard", "plain", "fx", "other" };
static struct { unsigned calls, verts; unsigned long long cyc; } *cc_cell; /* [CC_N][CP_N], calloc'd on first use */
static unsigned (*cc_why)[100]; /* [CC_N]: per class, not drawn from a packet, the static pack's last sp_why; calloc'd with cc_cell (b764: 3.2 KB out of .bss) */
static int cc_path, cc_lit;
enum { CC_SEEN = 1024 };
static struct { const void *atomic; float x, y, z; } *cc_seen;

static int cc_moving(const void *atomic, const Matrix *m)
{
    if (!cc_seen && !(cc_seen = calloc(CC_SEEN, sizeof *cc_seen)))
        return 0;
    unsigned h = ((unsigned)atomic >> 4) * 2654435761u >> 22;
    int moved = cc_seen[h].atomic == atomic && (cc_seen[h].x != m->pos.x || cc_seen[h].y != m->pos.y || cc_seen[h].z != m->pos.z);
    cc_seen[h].atomic = atomic, cc_seen[h].x = m->pos.x, cc_seen[h].y = m->pos.y, cc_seen[h].z = m->pos.z;
    return moved;
}

static int cc_translucent(const Geometry *g)
{
    const Mesh *m = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    int modulate = (g->flags & 0x40) != 0;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++)
        if (m[i].material && ((modulate && m[i].material->colour >> 24 != 255) || translucent_material(m[i].material, modulate)))
            return 1;
    return 0;
}


/* b856 p4_cov_census 2: the rejection audit. Every body call keyed by (class, path, sp_why, list miss key) with calls,
   vertices and cycles; and per atomic, compared with its previous draw, whether its geometry data (vertex, normal,
   prelit, UV arrays: pointers and 8 samples each) changed, or only GE state: the model matrix, the materials
   (texture, colour, MatFX UV matrix) or the lights. "geometry same, state changed" atomics on a body path are the
   ones a prepared list could keep with a few state words written per frame. docs/reject_audit.md. */
enum { RA_ROWS = 256, RA_SEEN = 2048, RA_TOP = 20 };
typedef struct { unsigned key, calls, verts, gsame, mch, sch, lch, gch; unsigned long long cyc; } RaRow;
typedef struct {
    const void *atomic;
    const Geometry *g;
    unsigned key, last, ghash, mhash, shash, lhash;
    unsigned calls, verts, gch, mch, sch, lch, frames;
    unsigned long long cyc;
    int nv, nm, flags; /* kept: the geometry may be gone by the report */
} RaSeen;
static RaRow *ra_row;
static RaSeen *ra_seen;
static unsigned ra_lost;
static unsigned ra_sample(unsigned h, const void *base, int n, int stride)
{
    h = h * 16777619u ^ (unsigned)base;
    if (!base || n <= 0)
        return h;
    for (int i = 0; i < 8; i++) {
        const unsigned *w = (const unsigned *)((const char *)base + (unsigned)(n - 1) * i / 7 * stride);
        for (int k = 0; k < stride / 4; k++)
            h = (h ^ w[k]) * 16777619u;
    }
    return h;
}
static unsigned ra_geometry_hash(const Geometry *g)
{
    const MorphTarget *t = g->morphTarget;
    int n = g->numVertices;
    unsigned h = 2166136261u ^ (unsigned)g ^ (unsigned)n * 31u ^ g->locked;
    h = ra_sample(h, t->verts, n, 12);
    h = ra_sample(h, t->normals, n, 12);
    h = ra_sample(h, g->preLit, n, 4);
    h = ra_sample(h, g->numTexCoordSets ? g->texCoords[0] : 0, n, 8);
    return h;
}
static unsigned ra_state_hash(const Geometry *g)
{
    const Mesh *m = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned h = 2166136261u;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
        const Material *mt = m[i].material;
        if (!mt)
            continue;
        void *const *tex = mt->texture;
        unsigned w[3] = { (unsigned)mt, mt->colour, tex ? (unsigned)*tex : 0 };
        h = hash_words(h, w, sizeof w);
        const Matrix *uv = matfx_uv_matrix(mt);
        if (uv)
            h = hash_words(h, uv, sizeof *uv);
    }
    return h;
}
static void ra_note(const void *atomic, const Geometry *g, const Matrix *model, int c, int p, int miss, unsigned dt, int normals)
{
    if (!ra_row) {
        ra_row = calloc(RA_ROWS, sizeof *ra_row), ra_seen = calloc(RA_SEEN, sizeof *ra_seen);
        if (!ra_row || !ra_seen) {
            free(ra_row), free(ra_seen), ra_row = 0, ra_seen = 0;
            return;
        }
    }
    unsigned key = (unsigned)c << 24 | (unsigned)p << 16 | ((unsigned)sp_why & 0xff) << 8 | (unsigned)miss;
    unsigned gh = ra_geometry_hash(g), mh = hash_words(2166136261u, model, sizeof *model), sh = ra_state_hash(g), lh = 0;
    if (normals) {
        SceneLight l = scene_lights();
        lh = hash_words(2166136261u, &l, sizeof l);
    }
    unsigned slot = (((unsigned)atomic >> 4) ^ (unsigned)c * 0x9e37u) * 2654435761u >> 21; /* 2048 */
    RaSeen *s = 0;
    for (int k = 0; k < 8 && !s; k++) {
        RaSeen *x = &ra_seen[(slot + k) & (RA_SEEN - 1)];
        if ((x->atomic == atomic && (x->key >> 24) == (unsigned)c) || !x->atomic)
            s = x;
    }
    int known = 0, gc = 0, mc = 0, scg = 0, lc = 0;
    if (!s)
        ra_lost++;
    else {
        known = s->atomic == atomic && s->g == g;
        if (!s->atomic || s->g != g)
            memset(s, 0, sizeof *s), s->atomic = atomic, s->g = g, s->nv = g->numVertices, s->nm = g->mesh->numMeshes, s->flags = g->flags;
        if (known)
            gc = s->ghash != gh, mc = s->mhash != mh, scg = s->shash != sh, lc = s->lhash != lh;
        s->frames += s->last != cache_frame;
        s->key = key, s->last = cache_frame, s->ghash = gh, s->mhash = mh, s->shash = sh, s->lhash = lh;
        s->calls++, s->verts += g->numVertices, s->cyc += dt, s->gch += gc, s->mch += mc, s->sch += scg, s->lch += lc;
    }
    RaRow *r = 0;
    for (int k = 0; k < 16 && !r; k++) {
        RaRow *x = &ra_row[(key * 2654435761u >> 24) + k & (RA_ROWS - 1)];
        if (x->key == key || !x->calls)
            r = x;
    }
    if (!r) {
        ra_lost++;
        return;
    }
    r->key = key, r->calls++, r->verts += g->numVertices, r->cyc += dt;
    if (known)
        r->gsame += !gc, r->gch += gc, r->mch += mc, r->sch += scg, r->lch += lc;
}
static const char *ra_why_name(int w)
{
    static const char *const low[] = { "list-key", "locked", "unpackable", "no-pack-row", "no-packet", "local-pack-off", "zwrite/blend",
                                       "mesh-indices", "mat-alpha", "colour-no-normals", "env/uv-mat", "translucent", "build-budget",
                                       "parallel-cam", "world-lists", "tex-alpha", "near-sphere", "uv-rotation" };
    if (w >= 0 && w < (int)(sizeof low / sizeof *low))
        return low[w];
    switch (w) {
    case 20: return "sl-state-off";
    case 21: return "many-meshes";
    case 22: return "no-entry";
    case 30: return "env";
    case 31: return "ib";
    case 32: return "memo";
    case 33: return "far-proxy";
    case 40: return "key-geom";
    case 41: return "key-camera";
    case 42: return "key-state";
    case 43: return "key-material";
    case 44: return "key-light";
    case 45: return "key-texture";
    case 46: return "pack-list-hit";
    case 47: return "pack-no-list";
    case 50: return "pack-recorded";
    case 51: return "pack-churn-wait";
    case 52: return "pack-no-room";
    case 53: return "pack-late-refused";
    case 60: return "box-culled";
    case 61: return "crossing";
    case 62: return "whole-packet";
    case 63: return "replayed";
    case 64: return "fast";
    case 98: return "no-list-path";
    case 99: return "world-direct";
    }
    return "?";
}

static void *atomic_render_inner(void *atomic);
static void *atomic_render_body(void *atomic)
{
    if (!p4_cov_census)
        return atomic_render_inner(atomic);
    if (!cc_why) {
        cc_cell = calloc(CC_N * CP_N, sizeof *cc_cell), cc_why = calloc(CC_N, sizeof *cc_why);
        if (!cc_cell || !cc_why) {
            free(cc_cell), free(cc_why), cc_cell = 0, cc_why = 0;
            return atomic_render_inner(atomic);
        }
    }
    int outer = cc_path, outer_lit = cc_lit; /* a body may run another body (nested): each keeps its own path */
    cc_path = -1, cc_lit = 0;
    int meshes = guard_meshes, before = atomics_drawn, pre = shadow_shear_m ? CC_SHADOW : rtt_target ? CC_RTT : -1; /* the body may clear them */
    unsigned miss0[8], sk0[8] = { sk_hits, sk_records, sk_misses[0], sk_misses[1], sk_misses[2],
                                  sk_refused[0] + sk_refused[1] + sk_refused[2] + sk_refused[3], skin_ge_fallbacks, 0 };
    memcpy(miss0, sl_misses, sizeof miss0);
    skin_why_now = -1;
    unsigned t0 = slo_now();
    void *r = atomic_render_inner(atomic);
    unsigned dt = slo_now() - t0;
    int p = cc_path, lit = cc_lit;
    cc_path = outer, cc_lit = outer_lit;
    if (atomics_drawn == before) /* ptank, fx, probes, skipped: not geometry this census is about */
        return r;
    Geometry *g = *(Geometry **)((char *)atomic + ATOMIC_GEOMETRY);
    char *frame = *(char **)((char *)atomic + ATOMIC_FRAME);
    int c = pre >= 0 ? pre : SKIN_OF_GEOMETRY(g) ? CC_SKIN : matfx_geometry_env(g) ? CC_ENV :
            cc_translucent(g) ? CC_ALPHA : lit ? CC_LIT : cc_moving(atomic, p4r_003e9700(frame)) ? CC_MOVING : CC_STILL;
    if (p < 0) {
        static unsigned logged;
        if (logged++ < 4)
            p4_log("cov census other: geometry %p v%d flags %x meshes %d sp_why %d from %p\n", (void *)g, g->numVertices, g->flags,
                   g->mesh->numMeshes, sp_why, __builtin_return_address(0));
        p = CP_OTHER;
    }
    if (p == CP_PLAIN && guard_meshes != meshes)
        p = CP_GUARD; /* drawn through draw_guarded_chunks: the CPU cut at the guard band */
    cc_cell[c * CP_N + p].calls++, cc_cell[c * CP_N + p].verts += g->numVertices, cc_cell[c * CP_N + p].cyc += dt;
    if (p != CP_PACK && p != CP_FX && c != CC_SKIN && (unsigned)sp_why < 100)
        cc_why[c][sp_why]++;
    if (p4_cov_census >= 2) {
        int miss = 0; /* sl_draw's key that missed: 1 no list, 2 geometry/arrays/camera, 3 locked, 4 state, 5 materials, 6 texture, 7 bits/light */
        for (int i = 1; i < 8 && !miss; i++)
            miss = sl_misses[i] != miss0[i] ? i : 0;
        if (!miss && sl_misses[0] != miss0[0])
            miss = 8; /* not inside: split */
        if (c == CC_SKIN) { /* skin list: 11 hit, 12 recorded, 13 key, 14 twice a frame, 15 retry, 16 refused, 17 bone outside the band;
                               CPU skin: 20 + skin_why_now (CW_*: 20 GE off, 21 env, 22 bones, 23 no slot, 24 too big, 25 scratch,
                               26 build failed, 27 radius, 28 guard) */
            unsigned sk1[7] = { sk_hits, sk_records, sk_misses[0], sk_misses[1], sk_misses[2],
                                sk_refused[0] + sk_refused[1] + sk_refused[2] + sk_refused[3], skin_ge_fallbacks };
            miss = 0;
            for (int i = 0; i < 7 && !miss; i++)
                miss = sk1[i] != sk0[i] ? 11 + i : 0;
            if (p == CP_CPUSKIN && skin_why_now >= 0)
                miss = 20 + skin_why_now;
        }
        ra_note(atomic, g, p4r_003e9700(frame), c, p, miss, dt, lit);
    }
    return r;
}

__attribute__((noinline, cold)) static void cc_report(void)
{
    if (!p4_cov_census || !cc_why)
        return;
    for (int c = 0; c < CC_N; c++) {
        char line[512];
        int n = snprintf(line, sizeof line, "cov census %s:", cc_name[c]);
        unsigned any = 0;
        for (int p = 0; p < CP_N; p++) {
            const typeof(*cc_cell) *x = &cc_cell[c * CP_N + p];
            if (x->calls && n < (int)sizeof line - 48)
                n += snprintf(line + n, sizeof line - n, " %s %u/%uv/%uus", cp_name[p], x->calls, x->verts, (unsigned)(x->cyc / 333));
            any |= x->calls;
        }
        if (any)
            p4_log("%s (per 256 frames: calls/vertices/us)\n", line);
    }
    for (int c = 0; c < CC_N; c++) {
        char line[512];
        int n = snprintf(line, sizeof line, "cov census %s not on a packet, sp_why:", cc_name[c]), any = 0;
        for (int w = 0; w < 100; w++)
            if (cc_why[c][w] && n < (int)sizeof line - 16)
                n += snprintf(line + n, sizeof line - n, " %d:%u", w, cc_why[c][w]), any = 1;
        if (any)
            p4_log("%s\n", line);
    }

    if (ra_row) {
        unsigned long long all = 0;
        for (int i = 0; i < RA_ROWS; i++)
            all += ra_row[i].cyc;
        for (int pass = 0; pass < 40; pass++) { /* rows by cycles, largest first */
            int best = -1;
            for (int i = 0; i < RA_ROWS; i++)
                if (ra_row[i].calls && (best < 0 || ra_row[i].cyc > ra_row[best].cyc))
                    best = i;
            if (best < 0)
                break;
            RaRow *x = &ra_row[best];
            int c = x->key >> 24, p = x->key >> 16 & 0xff, w = x->key >> 8 & 0xff, miss = x->key & 0xff;
            p4_log("ra row %s %s w%d %s m%d: n %u v %u us %u %u%% | gsame %u gch %u M %u S %u L %u\n", cc_name[c], cp_name[p], w,
                   ra_why_name(w), miss, x->calls, x->verts, (unsigned)(x->cyc / 333), all ? (unsigned)(x->cyc * 100 / all) : 0,
                   x->gsame, x->gch, x->mch, x->sch, x->lch);
            x->calls = 0;
        }
        p4_log("ra total body us %u per 256 frames; table lost %u\n", (unsigned)(all / 333), ra_lost);
        for (int pass = 0; pass < RA_TOP; pass++) { /* atomics off prepared lists, by cycles */
            int best = -1;
            for (int i = 0; i < RA_SEEN; i++) {
                const RaSeen *x = &ra_seen[i];
                int p = x->key >> 16 & 0xff;
                if (x->calls && p != CP_LIST && p != CP_PACK && p != CP_CULL && (best < 0 || x->cyc > ra_seen[best].cyc))
                    best = i;
            }
            if (best < 0)
                break;
            RaSeen *x = &ra_seen[best];
            int c = x->key >> 24, p = x->key >> 16 & 0xff, w = x->key >> 8 & 0xff;
            p4_log("ra top %08x g%08x v%d m%d f%x %s %s w%d %s m%d: n %u fr %u us %u | gch %u M %u S %u L %u\n", (unsigned)x->atomic,
                   (unsigned)x->g, x->nv, x->nm, x->flags, cc_name[c], cp_name[p], w, ra_why_name(w), x->key & 0xff, x->calls, x->frames,
                   (unsigned)(x->cyc / 333), x->gch, x->mch, x->sch, x->lch);
            x->calls = 0, x->cyc = 0;
        }
        memset(ra_row, 0, RA_ROWS * sizeof *ra_row);
        for (int i = 0; i < RA_SEEN; i++) /* keep the hashes: the next window compares against them */
            ra_seen[i].calls = ra_seen[i].verts = ra_seen[i].gch = ra_seen[i].mch = ra_seen[i].sch = ra_seen[i].lch = ra_seen[i].frames = 0,
            ra_seen[i].cyc = 0;
        ra_lost = 0;
    }
    memset(cc_cell, 0, CC_N * CP_N * sizeof *cc_cell);
    memset(cc_why, 0, CC_N * sizeof *cc_why);
}
#define CC_PATH(p) (cc_path = (p))
#define CC_LIT(l) do { cc_lit = (l); LA_LIT(l); } while (0)
#else
#define atomic_render_inner atomic_render_body
#define CC_PATH(p) ((void)0)
#define CC_LIT(l) LA_LIT(l)
static void cc_report(void) {}
#endif
