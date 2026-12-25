/* b883 p4_skin_static: a skinned model's GE data comes prepared in its file's group of p4static.bin (P4ST_SKIN packets,
   tools/psp_static_pack.py), read by the disk thread when the game opens the file, as the static geometry in it is.
   A geometry is named by where it was read from: its file's path hash and the offset of its chunk in the file.
     - files.c notes every finished disc read (spk_file_read): buffer, bytes, path;
     - RpGeometryStreamRead looks its memory stream's address up there and notes the geometry's source (spk_table);
     - skin_geometry's first draw of it finds the packet (skin_pack_find, static_pack_runtime.h). The entry points into the
       group: nothing is copied, allocated or hashed. Later draws compare the geometry's address only;
     - RpGeometryDestroy forgets the source and marks the entry, so a new geometry at the address looks again.
   A group whose entries are drawn is not released (its last use is noted at each draw); one released while its model lives
   is read again at the next draw. What has no packet is built on the PSP as before; skin_pack_why counts the reasons and
   the first ones are logged. b882 PSP: 81 of 81 drawn models were found so, every array equal to the disc's. */
int p4_skin_static = 1; /* 0: built here or read from skin/, as b880 (kept until the pack has been measured) */
enum { SPK_NO_SOURCE, SPK_NO_PACK, SPK_NO_FILE, SPK_NO_ROOM, SPK_NO_ROW, SPK_BAD, SPK_SHAPE, SPK_FAR, SPK_REASONS };
static const char *const spk_reason[SPK_REASONS] = { "made by the game, not read", "no pack", "its file has no group", "no memory for its group",
    "its group has no row for it", "its packet was refused", "drawn in another shape", "a far build" };
static unsigned skin_pack_why[SPK_REASONS], skin_pack_binds, skin_pack_waits, skin_pack_wait_us, skin_pack_wait_max, skin_pack_again;
static const P4SkinHeader *skin_pack_find(unsigned path, unsigned offset, int *slot, int *why);
static void skin_pack_touch(int slot);
_Static_assert(sizeof(SkinBatch) == sizeof(P4SkinBatch) && sizeof(SkinGroup) == sizeof(P4SkinGroup) &&
               __builtin_offsetof(SkinBatch, call) == __builtin_offsetof(P4SkinBatch, call) && __builtin_offsetof(SkinBatch, grp) == __builtin_offsetof(P4SkinBatch, grp) &&
               __builtin_offsetof(SkinGroup, v) == __builtin_offsetof(P4SkinGroup, v), "skin.h and static_pack.h: one layout");

/* any thread below: the loading thread reads files and geometry; short, with interrupts off */
typedef struct { const void *g; unsigned path, offset; } SpkSource;
enum { SPK_SLOTS = 1024, SPK_READS = 256 };
static SpkSource *spk_table; /* open addressing by address; skinned geometries only */
static unsigned spk_rows, spk_full;
static struct { unsigned at, bytes, path; } *spk_read; /* the last SPK_READS disc reads */
static unsigned spk_reads;
static unsigned spk_hash(const void *g) { return ((unsigned)g >> 4) * 0x9e3779b1u >> 22; } /* 10 bits: SPK_SLOTS */

void spk_file_read(const void *buffer, unsigned bytes, unsigned path)
{
    if (!spk_read && !(spk_read = calloc(SPK_READS, sizeof *spk_read))) /* one reader at a time: files.c's lock */
        return;
    int intr = pspSdkDisableInterrupts();
    unsigned i = spk_reads++ % SPK_READS;
    spk_read[i].at = (unsigned)buffer & 0x0fffffffu, spk_read[i].bytes = bytes, spk_read[i].path = path;
    pspSdkEnableInterrupts(intr);
}
static SpkSource *spk_find(const void *g) /* with interrupts off: a removed row moves others */
{
    for (unsigned i = spk_hash(g), n = 0; spk_table && n < SPK_SLOTS && spk_table[i].g; i = (i + 1) % SPK_SLOTS, n++)
        if (spk_table[i].g == g)
            return &spk_table[i];
    return 0;
}
static SpkSource spk_source(const void *g) /* .g 0: not known */
{
    int intr = pspSdkDisableInterrupts();
    const SpkSource *s = spk_find(g);
    SpkSource out = s ? *s : (SpkSource){ 0 };
    pspSdkEnableInterrupts(intr);
    return out;
}
static void spk_note(const void *g, unsigned path, unsigned offset)
{
    if (!spk_table && !(spk_table = calloc(SPK_SLOTS, sizeof *spk_table)))
        return;
    int intr = pspSdkDisableInterrupts();
    SpkSource *s = spk_find(g);
    if (!s && spk_rows < SPK_SLOTS * 3 / 4) {
        unsigned i = spk_hash(g);
        while (spk_table[i].g)
            i = (i + 1) % SPK_SLOTS;
        s = &spk_table[i], spk_rows++;
    }
    if (s)
        *s = (SpkSource){ g, path, offset };
    else
        spk_full++;
    pspSdkEnableInterrupts(intr);
}
/* RpGeometryDestroy's last reference (rw_slim.h) */
static void spk_forget(const void *g)
{
    int intr = pspSdkDisableInterrupts();
    SpkSource *s = spk_find(g);
    if (s) {
        unsigned hole = s - spk_table, i = hole;
        for (;;) { /* the rows after it move up where their own place allows: no tombstones */
            i = (i + 1) % SPK_SLOTS;
            if (!spk_table[i].g)
                break;
            if (((i - spk_hash(spk_table[i].g)) % SPK_SLOTS) >= ((i - hole) % SPK_SLOTS))
                spk_table[hole] = spk_table[i], hole = i;
        }
        spk_table[hole].g = 0;
        spk_rows--;
        for (i = 0; skin_cache && i < SKIN_GEOMETRIES; i++)
            if (skin_cache[i].off && skin_cache[i].g == g)
                skin_cache[i].g = (const Geometry *)4; /* no geometry's address: the entry goes when its slot is needed */
    }
    pspSdkEnableInterrupts(intr);
}
/* RpGeometryStreamRead: the stream stands behind the chunk's 12 byte header */
extern void *p4r_003c30b0(const int *stream);
void *func_003c30b0(const int *stream)
{
    unsigned path = 0, offset = 0;
    if (stream[0] == 3 && spk_read) { /* rwSTREAMMEMORY: position, size, block */
        unsigned at = ((unsigned)stream[5] + stream[3] - 12) & 0x0fffffffu;
        int intr = pspSdkDisableInterrupts();
        for (unsigned i = 1; i <= SPK_READS && i <= spk_reads && !path; i++) { /* newest first */
            unsigned k = (spk_reads - i) % SPK_READS;
            if (at - spk_read[k].at < spk_read[k].bytes)
                path = spk_read[k].path, offset = at - spk_read[k].at;
        }
        pspSdkEnableInterrupts(intr);
    }
    void *g = p4r_003c30b0(stream);
    if (g && path && SKIN_OF_GEOMETRY(g))
        spk_note(g, path, offset);
    return g;
}

/* the entry for g from the pack, or 0 and the reason counted */
static const P4SkinHeader *skin_pack_header(const Geometry *g, int nbones, int lit, int nrm, int *slot)
{
    const SpkSource s = spk_source(g);
    int why = skin_bones_now ? SPK_FAR : SPK_NO_SOURCE;
    const P4SkinHeader *h = s.g && !skin_bones_now ? skin_pack_find(s.path, s.offset, slot, &why) : 0;
    if (h && (h->vertices != (unsigned)g->numVertices || h->meshes != g->mesh->numMeshes || h->bones != (unsigned)nbones || h->lit != (unsigned)lit || nrm != lit))
        h = 0, why = SPK_SHAPE;
    if (h) {
        skin_pack_binds++;
        return h;
    }
    static unsigned logged;
    skin_pack_why[why]++;
    if (logged++ < 64)
        p4_log("skin pack: %x v %d bones %d lit %d/%d built here: %s (file %08x, offset %u)\n", (unsigned)g, g->numVertices, nbones, lit, nrm, spk_reason[why],
               s.path, s.offset);
    return 0;
}
static void skin_pack_entry(SkinGeometry *e, const P4SkinHeader *h, int slot)
{
    e->off = h, e->slot = slot;
    e->batches = h->batches, e->batch = (SkinBatch *)((char *)h + h->batch);
    e->radius = (float *)((char *)h + h->radius), e->box = (float *)((char *)h + h->box), e->nradius = h->bones;
    e->packed = h->packed;
    memcpy(e->used, h->used, sizeof e->used);
    memcpy(e->pack, h->pack, sizeof e->pack);
}
/* a group goes: the entries into it too (undrawn for SG_IDLE frames, or the GE idle) */
static void skin_free(SkinGeometry *e);
static void skin_pack_drop(int slot)
{
    for (int i = 0; skin_cache && i < SKIN_GEOMETRIES; i++)
        if (skin_cache[i].off && skin_cache[i].slot == slot)
            skin_free(&skin_cache[i]);
}
