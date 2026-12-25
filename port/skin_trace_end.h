/* b879: after skin.h: skin_trace.h's macros go, and the part that needs skin.h's cache */
#undef mesh_scratch
#undef p4_path
#undef malloc
#undef calloc
#undef memalign
#undef free
#undef memcpy
#undef sceKernelDcacheWritebackRange
#undef sceIoOpen
#undef sceIoLseek32
#undef sceIoRead
#undef sceIoClose
#define malloc(n) p4a_malloc(n)
#define calloc(a, b) p4a_calloc(a, b)
#define memalign(a, n) p4a_memalign(a, n)
#define free(p) p4a_free(p)
/* the parts of a prepared skin's key that may change between loading and drawing */
static void skin_key_parts(const char *when, const Geometry *g, int nbones)
{
    const MeshHeader *header = g->mesh;
    const Mesh *mesh = (const Mesh *)((const char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    char line[160];
    int at = 0;
    for (int m = 0; m < header->numMeshes && at < 130; m++) {
        void **texture = mesh[m].material->texture;
        at += snprintf(line + at, sizeof line - at, " %x/%d", (unsigned)(mesh[m].material->colour >> 24), raster_opaque(texture ? (const Raster *)*texture : 0));
    }
    line[at] = 0;
    p4_log("LC key of %x at %s: bones %d sample %x meshes%s\n", (unsigned)g, when, nbones, skin_sample(g), line);
}
static void sk_miss(const void *g, const void *verts, int nv, unsigned sample, int lit, int nrm)
{
    if (!p4_sktrace)
        return;
    memset(&skt_rec, 0, sizeof skt_rec);
    skt_rec.g = g, skt_rec.verts = verts, skt_rec.nv = nv, skt_rec.sample = sample, skt_rec.lit = lit, skt_rec.nrm = nrm;
    for (int i = 0; i < SKIN_GEOMETRIES; i++) {
        const SkinGeometry *e = &skin_cache[i];
        skt_rec.twin += e->batches && e->sample == sample && e->vertices == nv && e->lit == lit && e->nrm == nrm && (e->g != g || e->verts != verts);
    }
    skt_rec.t0 = sk_now(), skt_rec.on = 1;
}
/* b880 p4_opentest N (poked): N rounds of sceIoOpen on the drawing thread, for what an open costs: a name that is not there
   at each level of the path (the walk alone), prepared skins, a seek + read on a file kept open. us and CPU idle us;
   a sample during which another thread read a file is counted apart. Printed after the last round. */
int p4_opentest = 0;
/* p4_skin_forget 1 (poked): no entry is given to a new model by its content (skin_fetch.h), so the next ones read their files */
int p4_skin_forget = 0;
void open_test(void)
{
    if (p4_skin_forget) {
        for (int i = 0; skin_cache && i < SKIN_GEOMETRIES; i++)
            skin_cache[i].key[0] = skin_cache[i].key[1] = 0;
        p4_skin_forget = 0;
        p4_log("skin forget: done\n");
    }
    static const char *const what[] = { "ms0:/zz.bin", "ms0:/PSP/zz.bin", "ms0:/PSP/GAME/zz.bin", "ms0:/PSP/GAME/P4/zz.bin", "ms0:/PSP/GAME/P4/skin/zz.bin",
        "ms0:/PSP/GAME/P4/skin/9ffcc5419766a62d.bin", "ms0:/PSP/GAME/P4/skin/64e6750bfbd580fd.bin", "ms0:/PSP/GAME/P4/skin/a35f0e23ad26a9e5.bin",
        "ms0:/PSP/GAME/P4/p4strips.bin", "kept 4K", "kept 48K", "kept 152K" };
    enum { NW = sizeof what / sizeof *what, FILES = 9 };
    static struct { unsigned n, us, idle, min, max; } r[NW][2];
    int rounds = p4_opentest;
    p4_opentest = 0;
    memset(r, 0, sizeof r);
    SceUID kept = sceIoOpen(what[8], PSP_O_RDONLY, 0);
    unsigned char *buf = memalign(64, 152 << 10);
    int found = 0;
    for (int k = 0; k < rounds; k++)
        for (int w = 0; w < NW; w++) {
            unsigned others = rd_us - rd_main_us, idle = fl_idle(), t = sceKernelGetSystemTimeLow();
            if (w < FILES) {
                SceUID fd = sceIoOpen(what[w], PSP_O_RDONLY, 0);
                t = sceKernelGetSystemTimeLow() - t;
                if (fd >= 0)
                    found |= 1 << w, sceIoClose(fd);
            } else {
                int n = w == 9 ? 4 << 10 : w == 10 ? 48 << 10 : 152 << 10;
                sceIoLseek32(kept, (k * 7 + w) % 16 * 65536, PSP_SEEK_SET);
                if (buf)
                    sceIoRead(kept, buf, n);
                t = sceKernelGetSystemTimeLow() - t;
            }
            idle = fl_idle() - idle;
            int c = rd_us - rd_main_us != others;
            r[w][c].n++, r[w][c].us += t, r[w][c].idle += idle;
            if (!r[w][c].min || t < r[w][c].min) r[w][c].min = t;
            if (t > r[w][c].max) r[w][c].max = t;
            sceKernelDelayThread(3000);
        }
    if (kept >= 0)
        sceIoClose(kept);
    free(buf);
    for (int w = 0; w < NW; w++)
        for (int c = 0; c < 2; c++)
            if (r[w][c].n)
                p4_log("OPT %-44s %s there %d n %u avg %u min %u max %u idle %u\n", what[w], c ? "busy " : "quiet", found >> w & 1, r[w][c].n,
                       r[w][c].us / r[w][c].n, r[w][c].min, r[w][c].max, r[w][c].idle / r[w][c].n);
}
