/* b885 p4_env_why (light and profiling builds, off): why a lit env pass has no list (env_list.h el_try), per geometry and
   window. Reads the inputs only. Per draw the inputs are compared with the geometry's draw before it, so a pause that
   outlives its cause shows as "paused, nothing changed". The vertices and normals are summed on every 16th frame. */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
int p4_env_why = 0;
/* the first six: the old "refused state" taken apart */
enum { EY_OFF, EY_NORMALS, EY_MODEL, EY_LITOFF, EY_RTT, EY_PROBE, EY_BATCH, EY_SCISSOR, EY_MORPH, EY_TABLE, EY_LIGHT, EY_MATERIAL, EY_SLOT, EY_PAUSE,
       EY_RECORD, EY_KEPT, EY_HIT, EY_N };
static const char *const ey_name[EY_N] = { "off", "no-normals", "no-model", "lit-off", "camera-texture", "probe", "batch", "scissor", "morph", "table",
                                           "light>1", "material", "slot", "pause", "record-failed", "recorded", "hit" };
/* what differs from the draw before: arrays, content of the vertices/normals, lock, camera, bits, cull,
   material RGB / alpha / ambient+diffuse / coefficient / texture, scene light */
enum { EF_ARRAY, EF_VERTS, EF_LOCK, EF_CAMERA, EF_BITS, EF_CULL, EF_PIXEL, EF_RGB, EF_ALPHA, EF_AMBDIFF, EF_COEF, EF_TEXTURE, EF_LIGHT, EF_N };
static const char *const ef_name[EF_N] = { "arrays", "vertices", "locked", "camera", "bits", "cull", "pixel-mask", "rgb", "alpha", "amb/diff", "coef",
                                           "texture", "light" };
typedef struct {
    const void *g;
    int rs[64], sky[8];
    unsigned f[EF_N], frame, key;
    unsigned n[EY_N], d[EF_N], rsd[64], skyd[8], draws, twice, twice_diff, changed, still, verts;
} EwAtom;
enum { EW_N = 32 };
static EwAtom *ew_tab; /* heap: .bss is full */
static unsigned ew_full, ew_early[EY_N];
static EwAtom *ew_now;
static unsigned ew_sum(const void *p, unsigned bytes) { return hash_words(2166136261u, p, bytes); }
__attribute__((noinline, cold)) static void ew_take(const Geometry *g, const V3 *normals, int locked)
{
    ew_now = 0;
    if (!ew_tab && !(ew_tab = calloc(EW_N, sizeof *ew_tab)))
        return;
    EwAtom *a = 0;
    for (int i = 0; i < EW_N && !a; i++)
        if (!ew_tab[i].g || ew_tab[i].g == g)
            a = &ew_tab[i];
    if (!a) {
        ew_full++;
        return;
    }
    ew_now = a;
    int first = !a->g, any = 0;
    unsigned f[EF_N];
    const void *arrays[5] = { g->morphTarget->verts, normals, g->preLit, g->mesh, (void *)g->numVertices };
    f[EF_ARRAY] = ew_sum(arrays, sizeof arrays);
    f[EF_VERTS] = first || !(cache_frame & 15) ? ew_sum(g->morphTarget->verts, g->numVertices * 12) ^ ew_sum(normals, g->numVertices * 12) * 31u : a->f[EF_VERTS];
    f[EF_LOCK] = locked, f[EF_CAMERA] = (unsigned)current_camera, f[EF_BITS] = sl_bits();
    f[EF_CULL] = cull_class(cull_atomic_flags), f[EF_PIXEL] = pixel_mask;
    f[EF_RGB] = f[EF_ALPHA] = f[EF_AMBDIFF] = f[EF_COEF] = f[EF_TEXTURE] = 2166136261u;
    const Mesh *mesh = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned verts = 0;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++, mesh++) {
        const Material *m = mesh->material;
        const unsigned char *e = matfx_env_entry(m);
        if (!e)
            continue;
        verts += g->numVertices;
        unsigned w[2] = { m->colour & 0xffffff, 0 };
        f[EF_RGB] = hash_words(f[EF_RGB], w, 4);
        w[0] = m->colour >> 24, f[EF_ALPHA] = hash_words(f[EF_ALPHA], w, 4);
        memcpy(&w[0], &m->ambient, 4), memcpy(&w[1], &m->diffuse, 4), f[EF_AMBDIFF] = hash_words(f[EF_AMBDIFF], w, 8);
        f[EF_COEF] = hash_words(f[EF_COEF], e + 8, 4);
        w[0] = (unsigned)**(void ***)(e + 4), w[1] = (unsigned)m->texture, f[EF_TEXTURE] = hash_words(f[EF_TEXTURE], w, 8);
    }
    f[EF_LIGHT] = env_light ? hash_words(2166136261u, env_light, sizeof *env_light) : 0;
    a->verts = verts, a->draws++;
    int same_frame = !first && a->frame == cache_frame;
    if (!first) {
        for (int k = 0; k < EF_N; k++) {
            int c = k == EF_LOCK ? locked != 0 : f[k] != a->f[k]; /* locked: every locked draw, not the change */
            a->d[k] += c, any |= c && k != EF_LIGHT; /* the light is not in the GE-lit key */
        }
        for (int k = 0; k < 64; k++)
            if (render_state[k] != a->rs[k])
                a->rsd[k]++, any = 1;
        for (int k = 0; k < 8; k++)
            if (sky_state[k] != a->sky[k])
                a->skyd[k]++, any = 1;
        a->changed += any, a->twice += same_frame, a->twice_diff += same_frame && any;
    }
    a->still = !any;
    a->g = g, a->frame = cache_frame;
    memcpy(a->f, f, sizeof f), memcpy(a->rs, render_state, sizeof a->rs), memcpy(a->sky, sky_state, sizeof a->sky);
}
static unsigned ew_pause_still;
static int ew_end(int why, int r)
{
    if (ew_now)
        ew_now->n[why]++, ew_pause_still += why == EY_PAUSE && ew_now->still;
    else
        ew_early[why]++;
    ew_now = 0;
    return r;
}
__attribute__((noinline, cold)) static void ew_report(void)
{
    if (!p4_env_why || !ew_tab)
        return;
    unsigned n[EY_N], d[EF_N] = { 0 }, rsd[64] = { 0 }, skyd[8] = { 0 }, draws = 0, twice = 0, twice_diff = 0, changed = 0;
    memcpy(n, ew_early, sizeof n);
    for (int i = 0; i < EW_N && ew_tab[i].g; i++) {
        EwAtom *a = &ew_tab[i];
        draws += a->draws, twice += a->twice, twice_diff += a->twice_diff, changed += a->changed;
        for (int k = 0; k < EY_N; k++) n[k] += a->n[k];
        for (int k = 0; k < EF_N; k++) d[k] += a->d[k];
        for (int k = 0; k < 64; k++) rsd[k] += a->rsd[k];
        for (int k = 0; k < 8; k++) skyd[k] += a->skyd[k];
        if (a->draws)
            p4_log("env why %p v%u: draws %u hit %u recorded %u pause %u other %u; changed %u rgb %u coef %u amb %u vert %u lock %u\n", a->g, a->verts, a->draws,
                   a->n[EY_HIT], a->n[EY_KEPT], a->n[EY_PAUSE], a->draws - a->n[EY_HIT] - a->n[EY_KEPT] - a->n[EY_PAUSE], a->changed, a->d[EF_RGB],
                   a->d[EF_COEF], a->d[EF_AMBDIFF], a->d[EF_VERTS] + a->d[EF_ARRAY], a->d[EF_LOCK]);
    }
    char line[200];
    int o = 0;
    for (int k = 0; k < EY_N && o < 150; k++)
        if (n[k]) o += snprintf(line + o, sizeof line - o, " %s %u", ey_name[k], n[k]);
    p4_log("env why result:%s; paused with nothing changed %u\n", o ? line : " none", ew_pause_still);
    o = 0, line[0] = 0;
    for (int k = 0; k < EF_N && o < 150; k++)
        if (d[k]) o += snprintf(line + o, sizeof line - o, " %s %u", ef_name[k], d[k]);
    p4_log("env why inputs: draws %u changed %u, twice a frame %u (other key %u);%s\n", draws, changed, twice, twice_diff, line);
    o = 0, line[0] = 0;
    for (int k = 0; k < 64 && o < 150; k++)
        if (rsd[k]) o += snprintf(line + o, sizeof line - o, " rs%d %u", k, rsd[k]);
    for (int k = 0; k < 8 && o < 170; k++)
        if (skyd[k]) o += snprintf(line + o, sizeof line - o, " sky%d %u", k, skyd[k]);
    p4_log("env why states:%s\n", line);
    if (ew_full) p4_log("env why: table full %u\n", ew_full);
    for (int i = 0; i < EW_N; i++) {
        EwAtom *a = &ew_tab[i];
        if (!a->draws) { a->g = 0; } /* the table is searched to its first empty entry: closed below */
        memset(a->n, 0, sizeof a->n), memset(a->d, 0, sizeof a->d), memset(a->rsd, 0, sizeof a->rsd), memset(a->skyd, 0, sizeof a->skyd);
        a->draws = a->twice = a->twice_diff = a->changed = 0;
    }
    for (int i = 0, to = 0; i < EW_N; i++)
        if (ew_tab[i].g) {
            if (i != to) ew_tab[to] = ew_tab[i], ew_tab[i].g = 0;
            to++;
        }
    memset(ew_early, 0, sizeof ew_early), ew_full = ew_pause_still = 0;
}
#define EW_TAKE(g, n, l) do { ew_now = 0; if (p4_env_why) ew_take(g, n, l); } while (0)
/* b889: and the answer for list_audit.h */
static int ew_audit(int why, int r)
{
    LA(LC_ENV, why == EY_HIT ? LW_HIT : why == EY_KEPT ? LW_KEY : why == EY_PAUSE ? LW_P_CHURN : LW_REFUSED);
    LA_RES(why == EY_KEPT ? LR_RECORDED : why == EY_RECORD ? LR_KEEP : LR_NONE);
    return r;
}
#define EW(why, r) (p4_list_audit && ew_audit(why, 0), p4_env_why ? ew_end(why, r) : (r))
#else
#define EW_TAKE(g, n, l) do { } while (0)
#define EW(why, r) (r)
#define ew_report() do { } while (0)
#endif
