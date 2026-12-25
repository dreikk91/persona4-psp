/* b889 p4_list_audit (light and profiling builds, off): what every GE list cache answers, why it refuses, what really
   changed, and what the draw then costs. docs/list_audit.md.
   A "unit" is one draw being timed: an atomic's body, a mesh part, the env pass, a world packet drawn in place, the run
   lists of a crossing packet. Its time is its own (nested units taken out). The caches report their answer with LA();
   the last answer in a unit is the one its time is booked on.
   1: rows of answers with their time (cheap). 2: also what changed: the inputs are compared with the atomic's previous
   draw and with the draw its list was recorded or last replayed for. 2 reads much more memory: take times from 1.
   Reads only: nothing drawn or kept depends on it. */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
int p4_list_audit = 0;
enum { LU_BODY, LU_PART, LU_ENV, LU_DIRECT, LU_RUNS, LU_SHADOW, LU_RTT, LU_WD, LU_N };
static const char *const lu_name[LU_N] = { "body", "part", "envpass", "direct", "runs", "shadow", "rtt", "wd" };
enum { LC_NONE, LC_BASE, LC_PACK, LC_KEEP, LC_RUNS, LC_ENV, LC_SKIN, LC_FAR, LC_DIRECT, LC_N };
static const char *const lc_name[LC_N] = { "-", "base", "pack", "wkeep", "runs", "env", "skin", "far", "direct" };
/* HIT..NEW; K_*: a list is there and this part of its key differs; P_*: no list, waiting after ...; the rest */
enum { LW_NONE, LW_HIT, LW_NEW, LW_K_ARRAYS, LW_K_CAMERA, LW_K_LOCK, LW_K_STATE, LW_K_BITS, LW_K_MATERIAL, LW_K_LIGHT, LW_K_TEX, LW_K_VIEW,
       LW_P_CHURN, LW_P_VIEW, LW_P_GUARD, LW_P_LATE, LW_P_KEEP, LW_P_BUDGET, LW_UNSEEN, LW_SPLIT, LW_PACKBOUND, LW_TWICE, LW_ROOM,
       LW_REFUSED, LW_KEY, LW_CPU, LW_QUEUE, LW_N };
static const char *const lw_name[LW_N] = { "-", "hit", "new", "key:arrays", "key:camera", "key:locked", "key:state", "key:bits", "key:material", "key:light",
       "key:texture", "key:view", "pause:churn", "pause:view", "pause:guard", "pause:late", "pause:keep", "pause:budget",
       "unseen", "split", "pack-bound", "twice", "no-room", "refused", "key", "cpu", "queue" };
/* world_direct.h (field and clump): why the body ran although an entry exists; W_* + 1, then its 8 frames' wait and a changed material */
static const char *const la_wd_name[16] = { "", "new", "forced", "valpha", "matrix", "visible", "list", "camera", "state", "tex", "guard", "fade", "off", "far",
       "wait8", "material" };
enum { LR_NONE, LR_RECORDED, LR_LATE, LR_GUARD, LR_KEEP, LR_N };
static const char *const lr_name[LR_N] = { "", ">rec", ">late", ">guard", ">nokeep" };
/* what an input change means for a recorded list */
enum { LX_ARRAYS, LX_VERTS, LX_INDICES, LX_LOCKED, /* geometry */
       LX_STATE, LX_CAMERA, LX_BITS, LX_RASTER, LX_PIXELS, LX_TRANSP, /* which GE commands */
       LX_FOGCOL, LX_LIGHT, LX_RGB, LX_ALPHA, LX_AMBDIFF, LX_UVMAT, LX_ENVCOEF, /* only the values in them */
       LX_MATRIX, LX_VIEW, /* sent outside the list, but a guard cut depends on them */
       LX_TEXGEN, LX_N }; /* the global texture generation: no input of the draw */
static const char *const lk_name[LX_N] = { "arrays", "verts", "indices", "lock", "state", "camera", "bits", "raster", "pixels", "transp", "fogcol",
       "light", "rgb", "alpha", "ambdiff", "uvmat", "envcoef", "matrix", "view", "texgen" };
enum { LA_GEO = 0xf, LA_CMD = 0x3f << LX_STATE, LA_VAL = 0x7f << LX_FOGCOL, LA_VIEW = 3 << LX_MATRIX, LA_UNKNOWN = 1 << 31 };
typedef struct LaUnit {
    struct LaUnit *outer;
    unsigned t0, child;
    const void *atomic;
    const Geometry *g;
    const Matrix *model;
    unsigned char on, kind, cache, why, res, lit, envb, wd;
    int cuts;
} LaUnit;
typedef struct {
    unsigned key, n, us, cls[6], still, twice, twice_diff, comp[LX_N];
} LaRow;
typedef struct {
    const void *atomic;
    const Geometry *g;
    unsigned kind, last, key, n, us, still, cause, twice_diff;
    unsigned prev[LX_N], rec[LX_N];
    int nv, nm, flags;
    unsigned char has_rec, crs[3];
} LaSeen;
enum { LA_ROWS = 320, LA_SEEN = 1024, LA_POOL = 96, LA_TOP = 24 };
static LaUnit *la_cur;
static LaRow *la_row; /* heap: .bss is full */
static LaSeen *la_seen;
static struct { int rs[64]; unsigned sky[8], pm; } *la_pool; /* the distinct render states, fog colour left out */
static unsigned (*la_n)[LW_N], *la_rs; /* answers per cache; which render state (64 + 8 sky) differed, per refused draw */
static unsigned la_pool_n, la_lost, la_since, la_since_us, la_wd;
static int sp_why, sl_env_base;
static unsigned sl_bits(void);

static void la_verdict(int cache, int why)
{
    if (la_n)
        la_n[cache][why]++;
    if (la_cur)
        la_cur->cache = cache, la_cur->why = why, la_cur->res = LR_NONE, la_cur->envb = sl_env_base != 0;
}
#define LA(cache, why) do { if (p4_list_audit) la_verdict(cache, why); } while (0)
#define LA_COUNT(cache, why) do { if (p4_list_audit && la_n) la_n[cache][why]++; } while (0)
#define LA_WD(w) do { if (p4_list_audit) la_wd = (w); } while (0)
#define LA_RES(r) do { if (p4_list_audit && la_cur) la_cur->res = (r); } while (0)
#define LA_LIT(l) do { if (p4_list_audit && la_cur) la_cur->lit = (l) != 0; } while (0)
__attribute__((noinline, cold)) static void la_open_(LaUnit *u, int kind, const void *atomic, const Geometry *g, const Matrix *model, int lit)
{
    if (!la_row) {
        la_row = calloc(LA_ROWS, sizeof *la_row), la_seen = calloc(LA_SEEN, sizeof *la_seen), la_pool = calloc(LA_POOL, sizeof *la_pool);
        la_n = calloc(LC_N, sizeof *la_n), la_rs = calloc(72, sizeof *la_rs);
        if (!la_row || !la_seen || !la_pool || !la_n || !la_rs) {
            free(la_row), free(la_seen), free(la_pool), free(la_n), free(la_rs);
            la_row = 0, la_seen = 0, la_pool = 0, la_n = 0, la_rs = 0, p4_list_audit = 0;
            p4_log("list audit: no memory\n");
            return;
        }
        la_since = cache_frame, la_since_us = sceKernelGetSystemTimeLow();
    }
    *u = (LaUnit){ .outer = la_cur, .on = 1, .kind = kind, .atomic = atomic, .g = g, .model = model, .lit = lit, .cuts = guard_meshes, .wd = la_wd };
    la_wd = 0;
    la_cur = u;
    u->t0 = sceKernelGetSystemTimeLow();
}
static unsigned la_sample(unsigned h, const void *base, int n, int stride)
{
    for (int i = 0; base && n > 0 && i < 8; i++)
        h = hash_words(h, (const char *)base + (unsigned)(n - 1) * i / 7 * stride, stride);
    return h;
}
static int la_state(void)
{
    int fog = render_state[RS_FOG_COLOR], at = 255;
    render_state[RS_FOG_COLOR] = 0;
    for (unsigned i = 0; i < la_pool_n && at == 255; i++)
        if (la_pool[i].pm == pixel_mask && !memcmp(la_pool[i].sky, sky_state, sizeof la_pool[i].sky) &&
            !memcmp(la_pool[i].rs, render_state, sizeof la_pool[i].rs))
            at = i;
    if (at == 255 && la_pool_n < LA_POOL) {
        at = la_pool_n++;
        memcpy(la_pool[at].rs, render_state, sizeof la_pool[at].rs), memcpy(la_pool[at].sky, sky_state, sizeof la_pool[at].sky);
        la_pool[at].pm = pixel_mask;
    }
    render_state[RS_FOG_COLOR] = fog;
    return at;
}
static void la_take(unsigned f[LX_N], const Geometry *g, const Matrix *model, int lit)
{
    const MorphTarget *t = g->morphTarget;
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    const void *uv = g->numTexCoordSets ? g->texCoords[0] : 0;
    const unsigned h0 = 2166136261u;
    unsigned a[5] = { (unsigned)t->verts, (unsigned)t->normals, (unsigned)g->preLit, (unsigned)uv, (unsigned)g->numVertices };
    f[LX_ARRAYS] = hash_words(h0, a, sizeof a);
    f[LX_VERTS] = la_sample(la_sample(la_sample(la_sample(h0, t->verts, g->numVertices, 12), t->normals, g->numVertices, 12), g->preLit, g->numVertices, 4),
                            uv, g->numVertices, 8);
    f[LX_LOCKED] = g->locked;
    f[LX_STATE] = la_state(), f[LX_CAMERA] = (unsigned)current_camera, f[LX_BITS] = sl_bits();
    f[LX_FOGCOL] = render_state[RS_FOG_COLOR], f[LX_TEXGEN] = texture_generation;
    static const int per_mesh[] = { LX_INDICES, LX_RASTER, LX_PIXELS, LX_TRANSP, LX_RGB, LX_ALPHA, LX_AMBDIFF, LX_UVMAT, LX_ENVCOEF };
    for (unsigned i = 0; i < sizeof per_mesh / sizeof *per_mesh; i++)
        f[per_mesh[i]] = h0;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
        const Material *mt = m[i].material;
        unsigned w[3] = { (unsigned)m[i].indices, (unsigned)m[i].numIndices, (unsigned)mt };
        f[LX_INDICES] = hash_words(f[LX_INDICES], w, 12);
        if (!mt)
            continue;
        const Raster *r = mt->texture ? *(Raster *const *)mt->texture : 0;
        w[0] = (unsigned)r, f[LX_RASTER] = hash_words(f[LX_RASTER], w, 4);
        w[0] = r ? (unsigned)r->originalPixels : 0, w[1] = r ? (unsigned)r->palette : 0, w[2] = r ? raster_gen(r) : 0;
        f[LX_PIXELS] = hash_words(f[LX_PIXELS], w, 12);
        unsigned al = mt->colour >> 24;
        w[0] = al == 255 ? 2 : al != 0, w[1] = translucent_material(mt, (g->flags & 0x40) != 0) != 0;
        f[LX_TRANSP] = hash_words(f[LX_TRANSP], w, 8);
        w[0] = mt->colour & 0xffffff, f[LX_RGB] = hash_words(f[LX_RGB], w, 4);
        f[LX_ALPHA] = hash_words(f[LX_ALPHA], &al, 4);
        memcpy(&w[0], &mt->ambient, 4), memcpy(&w[1], &mt->diffuse, 4), f[LX_AMBDIFF] = hash_words(f[LX_AMBDIFF], w, 8);
        const Matrix *u = matfx_uv_matrix(mt);
        if (u)
            f[LX_UVMAT] = hash_words(f[LX_UVMAT], u, sizeof *u);
        const unsigned char *e = matfx_env_entry(mt);
        if (e)
            f[LX_ENVCOEF] = hash_words(f[LX_ENVCOEF], e + 8, 4);
    }
    f[LX_LIGHT] = 0;
    if (lit) {
        SceneLight l = scene_lights();
        f[LX_LIGHT] = hash_words(h0, &l, sizeof l);
    }
    f[LX_MATRIX] = model ? hash_words(h0, model, sizeof *model) : 0;
    guard_world_planes();
    f[LX_VIEW] = hash_words(h0, guard_world.key, sizeof guard_world.key);
}
static unsigned la_diff(const unsigned a[LX_N], const unsigned b[LX_N])
{
    unsigned m = 0;
    for (int i = 0; i < LX_N; i++)
        m |= (unsigned)(a[i] != b[i]) << i;
    return m;
}
static int la_class(unsigned m)
{
    return m & LA_UNKNOWN ? 5 : m & LA_GEO ? 0 : m & LA_CMD ? 1 : m & LA_VAL ? 2 : m & LA_VIEW ? 3 : 4;
}
static int la_paused(int why) { return (why >= LW_P_CHURN && why <= LW_P_BUDGET) || why == LW_PACKBOUND; }
__attribute__((noinline, cold)) static void la_note(const LaUnit *u, unsigned us)
{
    int cut = guard_meshes != u->cuts;
    unsigned key = u->kind | u->cache << 3 | u->why << 7 | u->res << 12 | (unsigned)(sp_why & 127) << 15 | (unsigned)u->lit << 22 |
                   (unsigned)cut << 23 | (unsigned)u->envb << 24 | (unsigned)u->wd << 25 | 1u << 31;
    LaRow *r = 0;
    for (int k = 0; k < LA_ROWS && !r; k++) {
        LaRow *x = &la_row[((key * 2654435761u >> 20) + k) % LA_ROWS];
        if (x->key == key || !x->key)
            r = x;
    }
    if (!r) {
        la_lost++;
        return;
    }
    r->key = key, r->n++, r->us += us;
    const Geometry *g = u->g;
    if (p4_list_audit < 2 || !g || !g->mesh || !g->morphTarget || !g->numVertices)
        return;
    unsigned kind = u->kind == LU_DIRECT ? LU_BODY : u->kind; /* one atomic, whoever draws it */
    LaSeen *s = 0, *old = 0;
    unsigned slot = (((unsigned)u->atomic >> 4) + kind * 0x9e37u) * 2654435761u >> 22;
    for (int k = 0; k < 8 && !s; k++) {
        LaSeen *x = &la_seen[(slot + k) & (LA_SEEN - 1)];
        if (!x->atomic || (x->atomic == u->atomic && x->kind == kind))
            s = x;
        else if (!old || (int)(x->last - old->last) < 0)
            old = x;
    }
    if (!s)
        s = old, la_lost++;
    int known = s->atomic == u->atomic && s->kind == kind && s->g == g;
    if (!known) {
        memset(s, 0, sizeof *s);
        s->atomic = u->atomic, s->kind = kind, s->g = g, s->nv = g->numVertices, s->nm = g->mesh->numMeshes, s->flags = g->flags;
        s->cause = LA_UNKNOWN;
    }
    unsigned now[LX_N];
    la_take(now, g, u->model, u->lit);
    unsigned dprev = known ? la_diff(now, s->prev) : LA_UNKNOWN, keep = LA_GEO | LA_CMD | LA_VAL;
    int again = known && s->last == cache_frame, hit = u->why == LW_HIT;
    r->twice += again, r->twice_diff += again && dprev & keep;
    s->twice_diff += again && dprev & keep;
    if (!hit || u->wd) {
        /* a pause is booked on what changed when it began; a key that differs on what differs from the recorded draw */
        if (!la_paused(u->why)) {
            s->cause = kind == LU_RUNS ? dprev : s->has_rec ? la_diff(now, s->rec) : LA_UNKNOWN;
            int k = 0;
            memset(s->crs, 255, sizeof s->crs);
            if (s->has_rec && now[LX_STATE] < LA_POOL && s->rec[LX_STATE] < LA_POOL && now[LX_STATE] != s->rec[LX_STATE]) {
                const typeof(*la_pool) *a = &la_pool[now[LX_STATE]], *b = &la_pool[s->rec[LX_STATE]];
                for (int i = 0; i < 72 && k < 3; i++)
                    if (i < 64 ? a->rs[i] != b->rs[i] : a->sky[i - 64] != b->sky[i - 64])
                        s->crs[k++] = i;
            }
        }
        r->cls[la_class(s->cause)]++;
        for (int i = 0; i < LX_N; i++)
            r->comp[i] += !(s->cause & LA_UNKNOWN) && s->cause >> i & 1;
        for (int k = 0; k < 3; k++)
            if (s->crs[k] < 72)
                la_rs[s->crs[k]]++;
        int still = known && !(dprev & keep);
        r->still += still, s->still += still;
        s->n++, s->us += us, s->key = key;
    }
    if (hit || u->res == LR_RECORDED)
        memcpy(s->rec, now, sizeof now), s->has_rec = 1;
    memcpy(s->prev, now, sizeof now);
    s->last = cache_frame;
}
__attribute__((noinline, cold)) static void la_close_(LaUnit *u)
{
    unsigned dt = sceKernelGetSystemTimeLow() - u->t0;
    la_cur = u->outer;
    if (p4_list_audit)
        la_note(u, dt > u->child ? dt - u->child : 0);
    if (u->outer) /* the audit's own time goes with it */
        u->outer->child += sceKernelGetSystemTimeLow() - u->t0;
}
#define LA_OPEN(u, kind, atomic, g, model, lit) \
    LaUnit u; \
    u.on = 0; \
    if (p4_list_audit) \
        la_open_(&u, kind, atomic, g, model, lit)
#define LA_CLOSE(u) do { if (u.on) la_close_(&u); } while (0)
static int la_comps(char *s, int room, const unsigned comp[LX_N])
{
    int o = 0;
    unsigned c[LX_N];
    memcpy(c, comp, sizeof c);
    for (int k = 0; k < 9; k++) {
        int b = 0;
        for (int i = 1; i < LX_N; i++)
            if (c[i] > c[b]) b = i;
        if (!c[b] || o > room - 20)
            break;
        o += snprintf(s + o, room - o, " %s:%u", lk_name[b], c[b]), c[b] = 0;
    }
    return o;
}
static int la_keyname(char *s, int room, unsigned key)
{
    return snprintf(s, room, "%s %s %s%s sp%u%s%s%s%s%s", lu_name[key & 7], lc_name[(key >> 3 & 15) % LC_N], lw_name[(key >> 7 & 31) % LW_N], lr_name[(key >> 12 & 7) % LR_N],
                    key >> 15 & 127, key >> 22 & 1 ? " lit" : "", key >> 23 & 1 ? " cut" : "", key >> 24 & 1 ? " envb" : "", key >> 25 & 31 ? " wd:" : "",
                    la_wd_name[(key >> 25 & 31) % 16]);
}
__attribute__((noinline, cold)) static void la_report(void)
{
    if (!la_row)
        return;
    unsigned now = sceKernelGetSystemTimeLow(), frames = cache_frame - la_since, us = now - la_since_us, total = 0, refused = 0;
    la_since = cache_frame, la_since_us = now;
    char line[200];
    if (p4_list_audit && frames) {
        for (int i = 0; i < LA_ROWS; i++)
            total += la_row[i].us, refused += (la_row[i].key >> 7 & 31) != LW_HIT ? la_row[i].us : 0;
        p4_log("la window %d: frames %u us %u units us %u not-hit us %u lost %u states %u\n", p4_list_audit, frames, us, total, refused, la_lost, la_pool_n);
        for (int c = 1; c < LC_N; c++) {
            int o = 0, any = 0;
            for (int w = 1; w < LW_N; w++)
                if (la_n[c][w] && o < 125)
                    o += snprintf(line + o, sizeof line - o, " %s %u", lw_name[w], la_n[c][w]), any = 1;
            if (any)
                p4_log("la answers %s:%s\n", lc_name[c], line);
        }
        for (int pass = 0; pass < 48; pass++) {
            LaRow *x = 0;
            for (int i = 0; i < LA_ROWS; i++)
                if (la_row[i].n && (!x || la_row[i].us > x->us))
                    x = &la_row[i];
            if (!x)
                break;
            la_keyname(line, sizeof line, x->key);
            p4_log("la row %d %s | n %u us %u\n", pass, line, x->n, x->us);
            if (p4_list_audit >= 2 && ((x->key >> 7 & 31) != LW_HIT || x->key >> 25 & 31)) {
                line[0] = 0, la_comps(line, sizeof line, x->comp);
                p4_log("la chg %d geo %u cmd %u val %u view %u none %u unk %u still %u twice %u/%u\n", pass, x->cls[0], x->cls[1], x->cls[2], x->cls[3],
                       x->cls[4], x->cls[5], x->still, x->twice, x->twice_diff);
                p4_log("la cmp %d;%s\n", pass, line);
            }
            x->n = 0;
        }
        if (p4_list_audit >= 2) {
            int o = 0;
            line[0] = 0;
            for (int i = 0; i < 72 && o < 140; i++)
                if (la_rs[i])
                    o += snprintf(line + o, sizeof line - o, " %s%d:%u", i < 64 ? "rs" : "sky", i < 64 ? i : i - 64, la_rs[i]);
            p4_log("la states:%s\n", line);
            for (int pass = 0; pass < LA_TOP; pass++) {
                LaSeen *x = 0;
                for (int i = 0; i < LA_SEEN; i++)
                    if (la_seen[i].n && (!x || la_seen[i].us > x->us))
                        x = &la_seen[i];
                if (!x)
                    break;
                la_keyname(line, sizeof line, x->key);
                p4_log("la top %08x g%08x v%d m%d f%x n %u us %u %s\n", (unsigned)x->atomic, (unsigned)x->g, x->nv, x->nm, x->flags, x->n, x->us, line);
                p4_log("la tpc %08x cause %08x rs %d %d %d still %u twice_diff %u\n", (unsigned)x->atomic, x->cause, (signed char)x->crs[0],
                       (signed char)x->crs[1], (signed char)x->crs[2], x->still, x->twice_diff);
                x->n = 0;
            }
        }
    }
    memset(la_row, 0, LA_ROWS * sizeof *la_row), memset(la_n, 0, LC_N * sizeof *la_n), memset(la_rs, 0, 72 * sizeof *la_rs);
    for (int i = 0; i < LA_SEEN; i++) /* the snapshots stay: the next window compares with them */
        la_seen[i].n = la_seen[i].us = la_seen[i].still = la_seen[i].twice_diff = 0;
    la_lost = 0;
}
#else
#define LA(cache, why) do { } while (0)
#define LA_COUNT(cache, why) do { } while (0)
#define LA_WD(w) do { } while (0)
#define LA_RES(r) do { } while (0)
#define LA_LIT(l) do { } while (0)
#define LA_OPEN(u, kind, atomic, g, model, lit) do { } while (0)
#define LA_CLOSE(u) do { } while (0)
#define la_report() do { } while (0)
#endif
