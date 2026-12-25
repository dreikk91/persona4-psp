/* b892 p4_light_audit (light and profiling builds, off): the figures to know before the scene lights and the fog leave the
   GE lists (docs/list_audit.md). Per 256 frames:
     li meshes   what is drawn, by what its light would leave in a list: unlit; prelit (one word a mesh, the emissive,
                 depends on the light); black (a prelight of zeroes, one alpha) and plain (no prelight): no word does
     li lists    recorded lists called, by their number of meshes
     li light    the highest light seen and how many lit draws had one over 1 (the shared form clamps it before the
                 material: tools/light_audit.py); how often the GE's lights would be sent: once a frame, when the light
                 changes between lit draws, and again after a lit env pass (el_ge_lights leaves its own); fog values
     light audit set   every new light (1/1000), for tools/light_audit.py --logs
   Not counted: effects, particles, capsule shadows.
   A culled packet counts as drawn when the body or the direct path asked for it. Reads only. */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
int p4_light_audit = 0;
enum { LI_RIGID, LI_SKIN, LI_SECTOR, LI_KINDS };
enum { LI_UNLIT, LI_PRELIT, LI_BLACK, LI_PLAIN, LI_CLASSES };
enum { LI_SETS = 512 };
typedef struct {
    unsigned nset, set[LI_SETS], since, lit_frame, light, dirty, fog_frame, fog, lit;
    struct {
        float top[3];
        unsigned atomics[LI_KINDS][LI_CLASSES], meshes[LI_KINDS][LI_CLASSES], lists[2][4], draws, over, frames, changes, again, fogs;
    } w; /* this window's */
} LightAudit;
static LightAudit *li; /* heap: .bss is full */
static int li_black(const Geometry *g);
static int li_ready(void)
{
    if (!li && (li = calloc(1, sizeof *li)))
        li->since = cache_frame;
    return li != 0;
}
static int li_class(const Geometry *g, int lit) { return !lit ? LI_UNLIT : !(g->flags & 8) ? LI_PLAIN : li_black(g) ? LI_BLACK : LI_PRELIT; }
/* before the draw's own words: an env pass of the same atomic comes after it */
__attribute__((noinline, cold)) static void li_draw(int kind, int meshes, int cls)
{
    if (!li_ready())
        return;
    li->lit = cls != LI_UNLIT;
    li->w.atomics[kind][cls]++, li->w.meshes[kind][cls] += meshes;
    if (p4_fog && render_state[RS_FOG_ENABLE] && render_state[RS_FOG_TYPE] == 1) { /* bind_fog's inputs */
        unsigned f[2] = { render_state[RS_FOG_COLOR], sky_state[SKY_FAR_FOG_PLANE] }, h = hash_words(2166136261u, f, sizeof f);
        li->w.fogs += li->fog_frame != cache_frame || li->fog != h;
        li->fog_frame = cache_frame, li->fog = h;
    }
    if (!li->lit)
        return;
    SceneLight l = scene_lights();
    const float *c[3] = { &l.ambient.x, &scene_dir_colour(&l, 0)->x, &scene_dir_colour(&l, 1)->x };
    int over = 0, v[9];
    for (int i = 0; i < 9; i++) {
        float x = c[i / 3][i % 3];
        over |= x > 1.0f;
        if (x > li->w.top[i / 3])
            li->w.top[i / 3] = x;
        v[i] = (int)(x * 1000.0f + 0.5f);
    }
    li->w.draws++, li->w.over += over;
    unsigned h = hash_words(2166136261u, &l, sizeof l), s = hash_words(2166136261u, v, sizeof v);
    if (li->lit_frame != cache_frame)
        li->w.frames++;
    else if (li->light != h)
        li->w.changes++;
    else
        li->w.again += li->dirty;
    li->lit_frame = cache_frame, li->light = h, li->dirty = 0;
    unsigned k = 0;
    while (k < li->nset && li->set[k] != s)
        k++;
    if (k == li->nset && k < LI_SETS) {
        li->set[li->nset++] = s;
        p4_log("light audit set amb %d %d %d d0 %d %d %d d1 %d %d %d\n", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]);
    }
}
__attribute__((noinline, cold)) static void li_list(int lit, int meshes)
{
    if (li_ready())
        li->w.lists[lit != 0][meshes <= 2 ? (meshes > 1) : meshes <= 4 ? 2 : 3]++;
}
__attribute__((noinline, cold)) static void li_report(void)
{
    if (!li)
        return;
    unsigned frames = cache_frame - li->since;
    static const char *const kn[LI_KINDS] = { "rigid", "skin", "sector" };
    if (p4_light_audit && frames) {
        p4_log("li window: frames %u sets %u\n", frames, li->nset);
        for (int k = 0; k < LI_KINDS; k++) {
            const unsigned *m = li->w.meshes[k], *a = li->w.atomics[k];
            if (a[0] | a[1] | a[2] | a[3])
                p4_log("li meshes %s: unlit %u prelit %u black %u plain %u; atomics %u %u %u %u\n", kn[k], m[0], m[1], m[2], m[3], a[0], a[1], a[2], a[3]);
        }
        const unsigned *u = li->w.lists[0], *l = li->w.lists[1];
        p4_log("li lists of 1/2/3-4/5+ meshes: lit %u %u %u %u unlit %u %u %u %u\n", l[0], l[1], l[2], l[3], u[0], u[1], u[2], u[3]);
        p4_log("li light: top amb %d d0 %d d1 %d, over 1 in %u of %u lit draws; sent first %u changed %u after env %u; fog values %u\n",
               (int)(li->w.top[0] * 1000.0f + 0.5f), (int)(li->w.top[1] * 1000.0f + 0.5f), (int)(li->w.top[2] * 1000.0f + 0.5f), li->w.over,
               li->w.draws, li->w.frames, li->w.changes, li->w.again, li->w.fogs);
    }
    li->since = cache_frame;
    memset(&li->w, 0, sizeof li->w);
}
#define LI(x) do { if (p4_light_audit) { x; } } while (0)
#define LI_DRAW(g, lit) LI(li_draw(SKIN_OF_GEOMETRY(g) ? LI_SKIN : LI_RIGID, (g)->mesh->numMeshes, li_class(g, lit)))
#else
#define LI(x) do { } while (0)
#define LI_DRAW(g, lit) do { } while (0)
#define li_report() do { } while (0)
#endif
