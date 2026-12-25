/* b880 p4_skin_fetch: a model's prepared skins (skin_disk.h) are there before its first draw. PSP b879: Lucifer's three
   files, read by the drawing thread at the first draw, took 115 ms of a 133 ms frame (61 ms of it sceIoOpen), and
   again at every cast: the game loads the Persona again, and the cache knows a geometry by its address.
   The game makes the draw buckets of every model once, when it is ready (sdkClumpCreateBuckets, wrapped), for a Persona
   half a second before it is seen. There, for each skinned geometry of the model:
     - an entry with the same content that no model has drawn for a few frames is given to this geometry: no reading;
     - else its file is read on the disk thread (disk_jobs.h) and unpacked at the next frame's start.
   What is missed (no file yet, no room, another thread) is built or read at the first draw as before. */
int p4_skin_fetch = 1;
#ifndef LC
#define LC(...) ((void)0) /* skin_trace.h, light build */
#define SKIN_KEY_PARTS(...) ((void)0)
#endif
enum { SF_JOBS = 24, SF_IDLE = 4 /* frames an entry must be undrawn: past the GE's lag */ };
typedef struct {
    const Geometry *g;
    const V3 *verts;
    int vertices, nbones, lit, nrm, cap, size;
    unsigned sample, key[2], fading[2], seq;
    unsigned char *file; /* the bytes, until they are unpacked */
    int busy;            /* the slot, until its job is finished: the ring still points here after an early take */
    unsigned open_us, read_us;
    char path[2][160]; /* the model as it is now, and as its fade in draws it */
} SkinFetch;
static SkinFetch sf_job[SF_JOBS];
static int sf_live;
static unsigned sf_reused, sf_posted, sf_done, sf_failed, sf_waits, sf_wait_us, sf_us;

static void skin_fetch_work(void *arg)
{
    SkinFetch *f = arg;
    unsigned t0 = sceKernelGetSystemTimeLow();
    SceUID fd = (sceIoOpen)(f->path[0], PSP_O_RDONLY, 0); /* (): not skin_trace.h's macros, another thread's */
    if (fd < 0 && f->path[1][0] && (fd = (sceIoOpen)(f->path[1], PSP_O_RDONLY, 0)) >= 0)
        f->key[0] = f->fading[0], f->key[1] = f->fading[1];
    unsigned t1 = sceKernelGetSystemTimeLow();
    f->open_us = t1 - t0;
    if (fd >= 0) {
        int n = (sceIoRead)(fd, f->file, f->cap);
        f->read_us = sceKernelGetSystemTimeLow() - t1;
        f->size = n < f->cap ? n : -1; /* a file that fills the buffer may go on */
        (sceIoClose)(fd);
    }
}
static void skin_fetch_identity(SkinGeometry *e, const SkinFetch *f)
{
    e->g = f->g, e->verts = f->verts, e->vertices = f->vertices, e->lit = f->lit, e->nrm = f->nrm, e->sample = f->sample;
    e->frame = cache_frame;
}
/* on the drawing thread: the bytes into a cache entry */
static void skin_fetch_take(SkinFetch *f)
{
    unsigned t0 = sceKernelGetSystemTimeLow();
    SkinGeometry *e = 0;
    for (int i = 0; i < SKIN_GEOMETRIES; i++) {
        SkinGeometry *c = &skin_cache[i];
        if (!c->g ? !e || e->g : cache_frame - c->frame > SF_IDLE && (!e || (e->g && c->frame < e->frame)))
            e = c; /* empty, or the longest unused */
    }
    int ok = 0;
    if (e && f->size > 0) {
        skin_free(e);
        skin_fetch_identity(e, f);
        if (!(ok = skin_disk_unpack(e, f->file, f->size, f->key, f->nbones)))
            skin_free(e);
    }
    free(f->file), f->file = 0;
    sf_live--, sf_done += ok, sf_failed += !ok;
    t0 = sceKernelGetSystemTimeLow() - t0, sf_us += t0;
    LC("%u f%u skin of %x: ok %d bytes %d, open %u read %u us on the disk thread, unpack %u us\n", sceKernelGetSystemTimeLow(), ge_queued + 1,
       (unsigned)f->g, ok, f->size, f->open_us, f->read_us, t0);
    f->g = 0;
}
static void skin_fetch_finish(void *arg)
{
    SkinFetch *f = arg;
    if (f->file) /* 0: the first draw came before the frame's start and took it */
        skin_fetch_take(f);
    f->busy = 0;
}
/* skin_geometry found no entry for g: 1 when its file was on its way and the entry is there now */
static int skin_fetch_wait(const Geometry *g)
{
    if (!sf_live)
        return 0;
    for (int i = 0; i < SF_JOBS; i++) {
        SkinFetch *f = &sf_job[i];
        if (!f->file || f->g != g || f->verts != g->morphTarget->verts)
            continue;
        unsigned t0 = sceKernelGetSystemTimeLow(), done = sf_done;
        while ((int)(dj_worked - f->seq) <= 0)
            sceKernelDelayThread(500);
        skin_fetch_take(f);
        sf_waits++, sf_wait_us += sceKernelGetSystemTimeLow() - t0;
        return sf_done != done;
    }
    return 0;
}
static void *skin_fetch_atomic(void *atomic, void *data)
{
    (void)data;
    Geometry *g = *(Geometry **)((char *)atomic + ATOMIC_GEOMETRY);
    const Skin *skin = g ? SKIN_OF_GEOMETRY(g) : 0;
    const Hierarchy *h = HIERARCHY_OF_ATOMIC(atomic);
    if (!skin || !skin->skinToBone || !h || !g->mesh || !g->morphTarget || !g->morphTarget->verts || g->numVertices <= 0 || g->numVertices > MAX_GUARDED)
        return atomic;
    if (p4_skin_static && spk_source(g).g) /* b883: its data is in the pack; what is not there is built at its first draw */
        return atomic;
    int nbones = skin->numBones < h->numNodes ? skin->numBones : h->numNodes;
    int lit = (g->flags & 0x20) && g->morphTarget->normals; /* rpGEOMETRYLIGHT: how the draw asks for it */
    if (nbones <= 0 || nbones > MAX_BONES)
        return atomic;
    SkinFetch n = { .g = g, .verts = g->morphTarget->verts, .vertices = g->numVertices, .nbones = nbones, .lit = lit, .nrm = lit, .sample = skin_sample(g) }, *f = 0;
    for (int i = 0; i < SF_JOBS; i++) {
        if (!sf_job[i].busy)
            f = &sf_job[i];
        else if (sf_job[i].file && sf_job[i].g == g && sf_job[i].verts == n.verts)
            return atomic;
    }
    for (int i = 0; i < SKIN_GEOMETRIES; i++) /* a clone shares its source's geometry */
        if (skin_cache[i].g == g && skin_cache[i].verts == n.verts && skin_cache[i].sample == n.sample && skin_cache[i].lit == lit && skin_cache[i].batches)
            return atomic;
    unsigned t0 = sceKernelGetSystemTimeLow();
    skin_disk_key(g, skin, nbones, lit, lit, n.sample, n.key, n.fading);
    t0 = sceKernelGetSystemTimeLow() - t0;
    for (int i = 0; i < SKIN_GEOMETRIES; i++) {
        SkinGeometry *e = &skin_cache[i];
        if (e->batches && ((e->key[0] == n.key[0] && e->key[1] == n.key[1]) || (e->key[0] == n.fading[0] && e->key[1] == n.fading[1])) && cache_frame - e->frame > SF_IDLE && e->nradius == nbones) {
            sk_free(e->list), e->list = 0; /* the recorded list holds the old model's textures */
            skin_fetch_identity(e, &n);
            sf_reused++;
            LC("%u f%u skin of %x reused, hash %u us\n", sceKernelGetSystemTimeLow(), ge_queued + 1, (unsigned)g, t0);
            return atomic;
        }
    }
    if (!f || !dj_start() || dj_posted - dj_finished >= DJ_SLOTS) /* a full ring would make this thread wait */
        return atomic;
    n.cap = g->numVertices * 64 + 8192; /* ~50 bytes a vertex (4 to 152 KB files); a bigger file waits for the first draw */
    if (!(n.file = malloc(n.cap)))
        return atomic;
    snprintf(n.path[0], sizeof n.path[0], "%s", skin_disk_path(n.key));
    if (n.fading[0] != n.key[0] || n.fading[1] != n.key[1])
        snprintf(n.path[1], sizeof n.path[1], "%s", skin_disk_path(n.fading));
    *f = n;
    f->busy = 1, f->seq = dj_posted;
    sf_live++, sf_posted++;
    disk_job_post(skin_fetch_work, skin_fetch_finish, f);
    LC("%u f%u skin of %x asked, %08x%08x or %08x%08x, %d vertices lit %d, hash %u us\n", sceKernelGetSystemTimeLow(), ge_queued + 1, (unsigned)g,
       n.key[0], n.key[1], n.fading[0], n.fading[1], n.vertices, lit, t0);
    SKIN_KEY_PARTS("ready", g, nbones);
    return atomic;
}
extern void *RpClumpForAllAtomics(void *clump, void *(*callback)(void *, void *), void *data);
void *__real_sdkClumpCreateBuckets(void *clump);
void *__wrap_sdkClumpCreateBuckets(void *clump)
{
    if (p4_skin_fetch && clump && skin_disk_usable() && sceKernelGetThreadId() == cache_thread &&
        (skin_cache || (skin_cache = calloc(SKIN_GEOMETRIES, sizeof *skin_cache))))
        RpClumpForAllAtomics(clump, skin_fetch_atomic, 0);
    return __real_sdkClumpCreateBuckets(clump);
}
void skin_fetch_report(void)
{
    if (sf_reused | sf_posted | sf_waits)
        p4_log("skin fetch %d: reused %u posted %u done %u failed %u, unpack %u us; draws that waited %u, %u us\n", p4_skin_fetch,
               sf_reused, sf_posted, sf_done, sf_failed, sf_us, sf_waits, sf_wait_us);
    sf_reused = sf_posted = sf_done = sf_failed = sf_waits = sf_wait_us = sf_us = 0;
}
