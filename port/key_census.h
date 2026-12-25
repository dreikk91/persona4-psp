/* b860a p4_key_census (profiling builds): why a kept pack or skin list misses its key, split by what changed (which
   render state, which material part), and the memory work of records and patches. Logged by kc_report. Diagnostic
   only: it reads the keys' inputs and changes nothing that is drawn. */
#ifdef P4_HW_PROFILE
int p4_key_census = 1;
typedef struct { int rs[64]; unsigned sky[8], pm; } KcState;
enum { KC_POOL = 96 };
static KcState *kc_pool; /* the distinct states lists were recorded in (heap: .bss is full) */
static unsigned kc_pool_n;
/* m: 0 material and index pointers (the meshes themselves), 1 colour alphas, 2 colour RGB, 3 rasters, pixels and
   palettes, 4 ambient and diffuse */
typedef struct { unsigned char st; unsigned m[5], bits, fog; } KcSnap;
static KcSnap kc_pending;
static unsigned (*kc_rs)[64], (*kc_sky)[8]; /* heap, 3 rows each: .bss is full */
static unsigned kc_pm[3], kc_mat[3][5], kc_bits[3], kc_fogk[3], kc_nost[3], kc_seen[3];
static unsigned kc_rec[2], kc_rec_bytes[2], kc_bury, kc_bury_wait, kc_wb, kc_wb_bytes;
static unsigned kc_skkey[6], kc_skcam, kc_skretry, kc_sktwice, kc_sknew;
__attribute__((noinline, cold)) static unsigned char kc_state_now(void)
{
    if (!kc_pool && !(kc_pool = malloc(KC_POOL * sizeof *kc_pool)))
        return 255;
    for (unsigned i = 0; i < kc_pool_n; i++)
        if (!memcmp(kc_pool[i].rs, render_state, sizeof render_state) && !memcmp(kc_pool[i].sky, sky_state, sizeof sky_state) &&
            kc_pool[i].pm == pixel_mask)
            return i;
    if (kc_pool_n >= KC_POOL)
        return 255;
    memcpy(kc_pool[kc_pool_n].rs, render_state, sizeof render_state);
    memcpy(kc_pool[kc_pool_n].sky, sky_state, sizeof sky_state);
    kc_pool[kc_pool_n].pm = pixel_mask;
    return kc_pool_n++;
}
__attribute__((noinline, cold)) static void kc_take(KcSnap *s, const Geometry *g, unsigned bits, unsigned fog)
{
    if (!p4_key_census)
        return;
    const Mesh *mesh = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned h[5] = { 2166136261u, 2166136261u, 2166136261u, 2166136261u, 2166136261u };
    for (int k = 0; k < g->mesh->numMeshes; k++) {
        const Material *mat = mesh[k].material;
        Raster *r = mat->texture ? *(Raster **)mat->texture : 0;
        unsigned w[3] = { (unsigned)r, r ? (unsigned)r->originalPixels : 0, r ? (unsigned)r->palette : 0 }, ad[2];
        memcpy(&ad[0], &mat->ambient, 4), memcpy(&ad[1], &mat->diffuse, 4);
        h[0] = (h[0] ^ (unsigned)mat ^ (unsigned)mesh[k].indices * 31u) * 16777619u;
        h[1] = (h[1] ^ (mat->colour >> 24)) * 16777619u;
        h[2] = (h[2] ^ (mat->colour & 0xffffff)) * 16777619u;
        h[3] = hash_words(h[3], w, sizeof w);
        h[4] = hash_words(h[4], ad, sizeof ad);
    }
    s->st = kc_state_now();
    memcpy(s->m, h, sizeof h);
    s->bits = bits, s->fog = fog;
}
/* what (0 pack, 1 skin, 2 static list, b862): a list recorded with s missed its state or material key now */
__attribute__((noinline, cold)) static void kc_diff(int what, const KcSnap *s, const Geometry *g, unsigned bits, unsigned fog)
{
    if (!p4_key_census)
        return;
    KcSnap now;
    kc_take(&now, g, bits, fog);
    kc_seen[what]++;
    for (int k = 0; k < 5; k++)
        kc_mat[what][k] += now.m[k] != s->m[k];
    kc_bits[what] += now.bits != s->bits, kc_fogk[what] += now.fog != s->fog;
    if (!kc_rs && !(kc_rs = calloc(3, sizeof *kc_rs)))
        return;
    if (!kc_sky && !(kc_sky = calloc(3, sizeof *kc_sky)))
        return;
    if (s->st == 255 || now.st == 255) {
        kc_nost[what]++;
        return;
    }
    const KcState *a = &kc_pool[s->st], *b = &kc_pool[now.st];
    for (int k = 0; k < 64; k++)
        kc_rs[what][k] += a->rs[k] != b->rs[k];
    for (int k = 0; k < 8; k++)
        kc_sky[what][k] += a->sky[k] != b->sky[k];
    kc_pm[what] += a->pm != b->pm;
}
/* b865 p4_env_census (profiling, off): per env-mapped atomic and pass (0 its base list, sl_env_base; 1 its env pass, el_try)
   the keys it is drawn with in a window: distinct pass states (render/sky state) and distinct full keys (state, materials,
   bits, light), how often the key changes, and the hits a cache of 1-4 list variants per atomic would get (LRU over the
   full keys; 1 is the one list kept now). Reads the keys only. */
int p4_env_census = 0;
enum { EC_N = 64, EC_KEYS = 16, EC_LRU = 4 };
typedef struct {
    const void *g;
    unsigned char kind, nkeys, nst, nlru, over;
    unsigned keys[EC_KEYS], st[EC_KEYS], lru[EC_LRU], draws, changes, hit[EC_LRU];
} EcAtom;
static EcAtom *ec_tab; /* heap: .bss is full */
static unsigned ec_full;
static int ec_add(unsigned *set, unsigned char *n, unsigned key)
{
    for (int k = 0; k < *n; k++)
        if (set[k] == key)
            return 0;
    if (*n >= EC_KEYS)
        return 1;
    set[(*n)++] = key;
    return 0;
}
__attribute__((noinline, cold)) static void ec_note(int kind, const void *g, unsigned state, unsigned key)
{
    if (!ec_tab && !(ec_tab = calloc(EC_N, sizeof *ec_tab)))
        return;
    EcAtom *a = 0, *spare = 0;
    for (int i = 0; i < EC_N && !a; i++)
        if (ec_tab[i].g == g && ec_tab[i].kind == kind)
            a = &ec_tab[i];
        else if (!ec_tab[i].g && !spare)
            spare = &ec_tab[i];
    if (!a && !(a = spare)) {
        ec_full++;
        return;
    }
    a->g = g, a->kind = kind, a->draws++;
    a->over |= ec_add(a->keys, &a->nkeys, key) | ec_add(a->st, &a->nst, state);
    int p = 0;
    while (p < a->nlru && a->lru[p] != key)
        p++;
    for (int c = p; p < a->nlru && c < EC_LRU; c++) /* a cache of c + 1 variants holds it */
        a->hit[c]++;
    a->changes += a->nlru && a->lru[0] != key;
    int n = p < a->nlru ? p : a->nlru < EC_LRU ? a->nlru++ : EC_LRU - 1;
    memmove(a->lru + 1, a->lru, n * sizeof *a->lru);
    a->lru[0] = key;
}
__attribute__((noinline, cold)) static void ec_report(void)
{
    if (!ec_tab)
        return;
    static const char *kn[2] = { "base", "env" };
    for (int kind = 0; kind < 2; kind++) {
        unsigned atoms = 0, draws = 0, keys = 0, sts = 0, maxk = 0, maxs = 0, over = 0, changes = 0, hit[EC_LRU] = { 0 };
        for (int i = 0; i < EC_N; i++) {
            const EcAtom *a = &ec_tab[i];
            if (!a->g || a->kind != kind)
                continue;
            atoms++, draws += a->draws, keys += a->nkeys, sts += a->nst, over += a->over, changes += a->changes;
            maxk = a->nkeys > maxk ? a->nkeys : maxk, maxs = a->nst > maxs ? a->nst : maxs;
            for (int c = 0; c < EC_LRU; c++)
                hit[c] += a->hit[c];
        }
        if (!atoms)
            continue;
        p4_log("env census %s: atomics %u draws %u; states %u (max %u) keys %u (max %u, over %u); key changes %u; hits with 1/2/3/4 variants %u %u %u %u\n",
               kn[kind], atoms, draws, sts, maxs, keys, maxk, over, changes, hit[0], hit[1], hit[2], hit[3]);
        for (int i = 0, shown = 0; i < EC_N && shown < 6; i++) {
            const EcAtom *a = &ec_tab[i];
            if (!a->g || a->kind != kind || a->draws - a->hit[0] < 8)
                continue;
            shown++;
            p4_log("env census %s atomic %p: draws %u states %u keys %u changes %u hits %u %u %u %u\n", kn[kind], a->g, a->draws, a->nst,
                   a->nkeys, a->changes, a->hit[0], a->hit[1], a->hit[2], a->hit[3]);
        }
    }
    if (ec_full)
        p4_log("env census: table full %u\n", ec_full);
    memset(ec_tab, 0, EC_N * sizeof *ec_tab);
    ec_full = 0;
}
__attribute__((noinline, cold)) static void kc_report(void)
{
    if (p4_env_census)
        ec_report();
    if (!p4_key_census)
        return;
    static const char *mn[5] = { "meshes", "alpha", "rgb", "texture", "amb/diff" };
    static const char *wn[3] = { "pack", "skin", "static" };
    for (int w = 0; w < 3; w++) {
        if (!kc_seen[w])
            continue;
        char line[200];
        int o = snprintf(line, sizeof line, "key census %s: %u misses; rs", wn[w], kc_seen[w]);
        for (int k = 0; kc_rs && k < 64 && o < 150; k++)
            if (kc_rs[w][k])
                o += snprintf(line + o, sizeof line - o, " %d:%u", k, kc_rs[w][k]);
        for (int k = 0; kc_sky && k < 8 && o < 170; k++)
            if (kc_sky[w][k])
                o += snprintf(line + o, sizeof line - o, " sky%d:%u", k, kc_sky[w][k]);
        p4_log("%s pm %u nostate %u\n", line, kc_pm[w], kc_nost[w]);
        p4_log("key census %s material: %s %u %s %u %s %u %s %u %s %u; bits %u fogkey %u\n", wn[w], mn[0], kc_mat[w][0],
               mn[1], kc_mat[w][1], mn[2], kc_mat[w][2], mn[3], kc_mat[w][3], mn[4], kc_mat[w][4], kc_bits[w], kc_fogk[w]);
    }
    if (kc_sknew || kc_skcam || kc_skretry || kc_sktwice || kc_skkey[0] || kc_skkey[1] || kc_skkey[3] || kc_skkey[4] || kc_skkey[5])
        p4_log("key census skin why: new %u camera %u key st %u mat %u light %u tex %u bits %u draw %u; retry wait %u twice %u\n",
               kc_sknew, kc_skcam, kc_skkey[0], kc_skkey[1], kc_skkey[2], kc_skkey[3], kc_skkey[4], kc_skkey[5],
               kc_skretry, kc_sktwice);
    p4_log("key census memory: records pack %u (%u KB) skin %u (%u KB); buried %u (GE waits %u); write-backs %u (%u KB)\n",
           kc_rec[0], kc_rec_bytes[0] / 1024, kc_rec[1], kc_rec_bytes[1] / 1024, kc_bury,
           kc_bury_wait, kc_wb, kc_wb_bytes / 1024);
    if (kc_rs)
        memset(kc_rs, 0, 3 * sizeof *kc_rs);
    if (kc_sky)
        memset(kc_sky, 0, 3 * sizeof *kc_sky);
    memset(kc_pm, 0, sizeof kc_pm), memset(kc_mat, 0, sizeof kc_mat);
    memset(kc_bits, 0, sizeof kc_bits), memset(kc_fogk, 0, sizeof kc_fogk), memset(kc_nost, 0, sizeof kc_nost), memset(kc_seen, 0, sizeof kc_seen);
    memset(kc_skkey, 0, sizeof kc_skkey);
    kc_bury = kc_bury_wait = kc_wb = kc_wb_bytes = 0;
    memset(kc_rec, 0, sizeof kc_rec), memset(kc_rec_bytes, 0, sizeof kc_rec_bytes);
    kc_skcam = kc_skretry = kc_sktwice = kc_sknew = 0;
}
#define KC(x) do { if (p4_key_census) { x; } } while (0)
#define EC(x) do { if (p4_env_census) { x; } } while (0)
#define KC_WB(p, n) do { kc_wb++, kc_wb_bytes += (n); sceKernelDcacheWritebackRange(p, n); } while (0)
#else
#define KC(x) do { } while (0)
#define EC(x) do { } while (0)
#define KC_WB(p, n) sceKernelDcacheWritebackRange(p, n)
#define kc_report() do { } while (0)
#endif
