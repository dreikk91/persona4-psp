/* b722 (issue #38): what fills a frame list. Included at the end of rwsky.c (every counter it reads is declared above).

   A b632 PSP battle frame took 131173 words where the same arena takes 31-51 K in PPSSPP. The b721 split by kind says
   which kind; this says which draws. Once a frame passes 3/4 of the list (list_room_id), every check of the rest of the
   frame opens a record: what it draws (atomic, sector, raster; geometry, its vertices, triangles, meshes, materials and
   first texture name), the list before it, the camera, the RTT target, the ordering-table node, and at the next check
   the words it took, split into GE commands, data in the list (sceGuGetMemory blocks) and blocks moved to the vertex
   pool, its draw calls, and which prepared-list paths ran (counters that moved). Records are summed by (draw, camera),
   so a draw repeated in one pass shows as a count. Refused checks and blocks are kept with their limit and reason.
   At present: one report (p4_log, so the crash file's log ring holds it, and ms0:/PSP/GAME/P4/p4list.txt), at most
   LH_REPORTS a boot, a later one only for a bigger frame or the first refusal. Fixed buffers in .bss, nothing allocated;
   in a normal frame this costs nothing past the 3/4 test in list_room_id. Release builds too. */
#include <malloc.h>
#include <stdarg.h>
#include "paths.h"
enum { LH_RECS = 256, LH_KEYS = 64, LH_REFS = 8, LH_REPORTS = 4, LH_C = 15 };
typedef struct {
    const void *key, *geo, *cam;
    unsigned before, words, data, pool;
    unsigned short verts, tris, draws, ot, path;
    unsigned char kind, meshes, mats, flags;
} LhRec;
typedef struct {
    const void *key, *geo, *cam;
    unsigned count, words, data, pool, draws, first, verts;
    unsigned short tris, ot, path;
    unsigned char kind, meshes, mats, flags;
    char name[16];
} LhKey;
typedef struct { const void *key, *geo; unsigned used, limit, asked; unsigned char kind; const char *why; } LhRef;
enum { LH_RTT = 1, LH_SKIP = 2, LH_REFUSED = 4 };
/* b760: the record and key tables in the image's VU block (vu_place.h); used only while frames are drawn */
typedef struct { LhRec rec[LH_RECS]; LhKey key[LH_KEYS]; } VuListHunt;
_Static_assert(sizeof(VuListHunt) <= VU_LIST_HUNT_SIZE, "vu_place.h: the list hunt tables grew");
#define lh_rec (VU_PLACE(VuListHunt, VU_LIST_HUNT).rec)
#define lh_key (VU_PLACE(VuListHunt, VU_LIST_HUNT).key)
static LhRec lh_spare, *lh_cur;
static LhRef lh_ref[LH_REFS];
static unsigned lh_n, lh_dropped, lh_keys_full, lh_ref_n, lh_start_used, lh_reports, lh_best, lh_refusal_reported;
static unsigned lh_c0[LH_C], lh_cs[LH_C], lh_b0, lh_p0, lh_d0;
static const char lh_kind[LK_N][7] = { "3d", "world", "2d", "im3d", "fx", "env", "shadow", "late", "other" };
static const char lh_path_letters[LH_C + 1] = "RSsKkCcPWEuGmxe";
extern unsigned p4_ot_type;
void p4_scene_where(int *sequence, int *field, int *room, int *encounter);
unsigned p4_heap_unclaimed(void);

static unsigned lh_sum(const unsigned *a, int n)
{
    unsigned s = 0;
    for (int i = 0; i < n; i++)
        s += a[i];
    return s;
}
/* the prepared-list paths, as counters: one bit each when it moves during an operation (lh_path_letters) */
static void lh_counters(unsigned *c)
{
    c[0] = replay_draws;                              /* R instance replay */
    c[1] = sl_hits + sl_memo_hits;                    /* S static list hit */
    c[2] = sl_records;                                /* s static list recorded */
    c[3] = sk_hits;                                   /* K skin list hit */
    c[4] = sk_records;                                /* k skin list recorded */
    c[5] = call_hits[0] + call_hits[1];               /* C GE call hit */
    c[6] = call_records[0] + call_records[1];         /* c GE call recorded */
    c[7] = static_pack_hits + static_pack_list_hits;  /* P static pack */
    c[8] = wk_hits;                                   /* W world keep */
    c[9] = el_hits;                                   /* E env list */
    c[10] = skin_cpu_batches;                         /* u skinned on the CPU */
    c[11] = skin_ge_draws;                            /* G skinned on the GE */
    c[12] = lh_sum(sl_misses, 8) + lh_sum(sk_misses, 3) + call_misses[0] + call_misses[1] + static_pack_misses; /* m */
    c[13] = lh_sum(sl_refused, 8) + lh_sum(sk_refused, 4) + call_refused + static_pack_list_refused;          /* x */
    c[14] = cache_emergencies + cache_trimmed;        /* e mesh cache freed */
}
static const char *lh_path(unsigned bits, char *out)
{
    char *o = out;
    for (int i = 0; i < LH_C; i++)
        if (bits & 1u << i)
            *o++ = lh_path_letters[i];
    if (o == out)
        *o++ = '-';
    *o = 0;
    return out;
}

static void lh_start(unsigned used)
{
    lh_on = 1;
    lh_n = lh_dropped = lh_keys_full = lh_ref_n = 0;
    lh_start_used = used;
    lh_cur = 0;
    memset(lh_key, 0, sizeof lh_key);
    lh_counters(lh_cs);
}
static void lh_open(int kind, unsigned used)
{
    LhRec *r = lh_n < LH_RECS ? &lh_rec[lh_n++] : (lh_dropped++, &lh_spare);
    memset(r, 0, sizeof *r);
    r->key = lk_key, r->geo = lk_geo, r->cam = current_camera, r->before = used, r->kind = (unsigned char)kind;
    r->ot = (unsigned short)p4_ot_type;
    r->flags = (rtt_target ? LH_RTT : 0) | (skip_frame ? LH_SKIP : 0);
    const Geometry *g = lk_geo;
    if (g) {
        r->verts = (unsigned short)(g->numVertices > 65535 ? 65535 : g->numVertices);
        r->tris = (unsigned short)(g->numTriangles > 65535 ? 65535 : g->numTriangles);
        r->meshes = (unsigned char)(g->mesh && g->mesh->numMeshes < 255 ? g->mesh->numMeshes : 255);
        int mats = (int)(size_t)g->matList[1];
        r->mats = (unsigned char)(mats < 0 ? 0 : mats > 255 ? 255 : mats);
    } else
        r->verts = (unsigned short)(lk_n > 65535 ? 65535 : lk_n);
    lh_counters(lh_c0);
    lh_b0 = list_block_words, lh_p0 = list_spill_words, lh_d0 = mesh_draw_calls;
    lh_cur = r;
}
static void lh_name(char *out, const Geometry *g)
{
    out[0] = 0;
    if (!g || !g->mesh || !g->mesh->numMeshes)
        return;
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    const char *t = m->material ? (const char *)m->material->texture : 0;
    if (t)
        for (int i = 0; i < 15 && (out[i] = t[0x10 + i]); i++)
            out[i + 1] = 0;
}
static void lh_close(unsigned used)
{
    LhRec *r = lh_cur;
    if (!r)
        return;
    lh_cur = 0;
    unsigned c[LH_C], bits = 0;
    lh_counters(c);
    for (int i = 0; i < LH_C; i++)
        bits |= (c[i] != lh_c0[i]) << i;
    unsigned pool = list_spill_words - lh_p0, blocks = list_block_words - lh_b0;
    r->words = used - r->before, r->pool = pool, r->data = blocks > pool ? blocks - pool : 0;
    r->draws = (unsigned short)(mesh_draw_calls - lh_d0), r->path = (unsigned short)bits;
    unsigned h = ((unsigned)r->key >> 4 ^ (unsigned)r->cam >> 6) * 2654435761u >> 26;
    for (unsigned probe = 0; probe < LH_KEYS; probe++) {
        LhKey *k = &lh_key[(h + probe) & (LH_KEYS - 1)];
        if (k->count && (k->key != r->key || k->cam != r->cam || k->kind != r->kind))
            continue;
        if (!k->count) {
            k->key = r->key, k->geo = r->geo, k->cam = r->cam, k->kind = r->kind, k->first = r->before;
            k->verts = r->verts, k->tris = r->tris, k->meshes = r->meshes, k->mats = r->mats, k->ot = r->ot;
            lh_name(k->name, r->geo);
        }
        k->count++, k->words += r->words, k->data += r->data, k->pool += r->pool, k->draws += r->draws;
        k->path |= r->path, k->flags |= r->flags;
        return;
    }
    /* table full: a draw bigger than the smallest one summed so far takes its place (counted) */
    lh_keys_full++;
    LhKey *low = &lh_key[0];
    for (int i = 1; i < LH_KEYS; i++)
        if (lh_key[i].words < low->words)
            low = &lh_key[i];
    if (r->words <= low->words)
        return;
    *low = (LhKey){ r->key, r->geo, r->cam, 1, r->words, r->data, r->pool, r->draws, r->before, r->verts, r->tris, r->ot,
                    r->path, r->kind, r->meshes, r->mats, r->flags, { 0 } };
    lh_name(low->name, r->geo);
}
static void lh_refused(int kind, unsigned limit, unsigned asked, const char *why)
{
    unsigned used = list_used();
    if (lh_cur)
        lh_cur->flags |= LH_REFUSED;
    if (lh_ref_n < LH_REFS)
        lh_ref[lh_ref_n] = (LhRef){ asked ? 0 : lk_key, asked ? 0 : lk_geo, used, limit, asked, (unsigned char)kind, why };
    lh_ref_n++;
}

/* the report: p4_log and p4list.txt, a line at a time through one buffer */
static SceUID lh_fd = -1;
static void lh_line(const char *fmt, ...)
{
    static char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof line - 2)
        n = sizeof line - 2;
    line[n] = '\n', line[n + 1] = 0;
    p4_log("%s", line);
    if (lh_fd >= 0)
        sceIoWrite(lh_fd, line, n + 1);
}
static void lk_top_log(const char *head, const LkTop *t)
{
    char line[200];
    int n = 0;
    for (int i = 0; i < LK_TOP && n < (int)sizeof line - 40; i++)
        if (t[i].words)
            n += snprintf(line + n, sizeof line - n, " %s %x:%u", lh_kind[t[i].kind < LK_N ? t[i].kind : LK_OTHER],
                          (unsigned)t[i].key, t[i].words);
    if (n)
        p4_log("%s%s\n", head, line);
}
static void lh_report(unsigned used, int frame)
{
    lh_close(used);
    int refusal = lh_ref_n && !lh_refusal_reported;
    if (lh_reports >= LH_REPORTS || (lh_reports && used < lh_best + 4096 && !refusal))
        return;
    lh_reports++;
    if (used > lh_best)
        lh_best = used;
    lh_refusal_reported |= lh_ref_n != 0;
    lh_fd = sceIoOpen(p4_path("p4list.txt"), PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    int seq = -1, field = -1, room = -1, enc = -1;
    p4_scene_where(&seq, &field, &room, &enc);
    lh_line("LISTHUNT report %u: frame %d tick %u, %u of %u words (detail from %u), skip %d run %d skipped %u; "
            "sequence %d field %d room %d encounter %d", lh_reports, frame, skip_ticks, used,
            (unsigned)LIST_CAP, lh_start_used, skip_frame, skip_run, skipped_frames, seq, field, room, enc);
    unsigned data = list_block_words > list_frame_pool ? list_block_words - list_frame_pool : 0;
    lh_line("LISTHUNT words: GE commands %u, data in the list %u (of which reserved, never written %u; given back %u), "
            "in the vertex pool %u; lost %u", used > data ? used - data : 0, data, list_frame_unused, list_frame_given,
            list_frame_pool, list_lost);
    list_kinds_log("LISTHUNT kinds: ", lk_words, list_block_words);
    struct mallinfo mi = mallinfo();
    lh_line("LISTHUNT memory: heap free %u KB (top block %u KB, not yet taken %u KB), arena %u KB; cache arena used %u KB "
            "largest free %u KB; mesh cache %u KB, emergencies %u", (unsigned)mi.fordblks >> 10, (unsigned)mi.keepcost >> 10,
            p4_heap_unclaimed() >> 10, (unsigned)mi.arena >> 10, arena_used >> 10, arena_largest() >> 10, cache_bytes >> 10,
            cache_emergencies);
    lh_line("LISTHUNT pool: vertices %d used + %d taken of %d, indices %d of %d; camera %x rtt %x ot node %x",
            vertex_used, flat_taken, vertex_cap, index_used, index_cap, (unsigned)current_camera, (unsigned)rtt_target,
            p4_ot_type);
    unsigned taken = 0; /* the frame's 8 largest operations from its start, largest first */
    for (int row = 0; row < LK_TOP; row++) {
        int best = -1;
        for (int i = 0; i < LK_TOP; i++)
            if (lk_top[i].words && !(taken & 1u << i) && (best < 0 || lk_top[i].words > lk_top[best].words))
                best = i;
        if (best < 0)
            break;
        taken |= 1u << best;
        const LkTop *t = &lk_top[best];
        char name[16];
        lh_name(name, t->geo); /* this frame's draw: its geometry is still there */
        lh_line("LISTHUNT frame top %d: %s key %x geo %x '%s' %u words at %u", row, lh_kind[t->kind < LK_N ? t->kind : LK_OTHER],
                (unsigned)t->key, (unsigned)t->geo, name, t->words, t->before);
    }
    /* past the trigger: the draws by words, then the repeated ones by count, then the largest single operations */
    static unsigned char shown[LH_KEYS];
    char path[LH_C + 1];
    memset(shown, 0, sizeof shown);
    for (int row = 0; row < 16; row++) {
        int best = -1;
        for (int i = 0; i < LH_KEYS; i++)
            if (lh_key[i].count && !shown[i] && (best < 0 || lh_key[i].words > lh_key[best].words))
                best = i;
        if (best < 0)
            break;
        shown[best] = 1;
        const LhKey *k = &lh_key[best];
        lh_line("LISTHUNT draw %2d: %s key %x geo %x '%s' cam %x%s x%u: %u words (data %u pool %u), mesh draws %u, v%u t%u m%u mat%u, "
                "ot %x, path %s, first at %u%s", row, lh_kind[k->kind], (unsigned)k->key, (unsigned)k->geo, k->name,
                (unsigned)k->cam, k->flags & LH_RTT ? " rtt" : "", k->count, k->words, k->data, k->pool, k->draws, k->verts,
                k->tris, k->meshes, k->mats, k->ot, lh_path(k->path, path), k->first, k->flags & LH_REFUSED ? " REFUSED" : "");
    }
    memset(shown, 0, sizeof shown);
    for (int row = 0; row < 8; row++) {
        int best = -1;
        for (int i = 0; i < LH_KEYS; i++)
            if (lh_key[i].count > 1 && !shown[i] && (best < 0 || lh_key[i].count > lh_key[best].count))
                best = i;
        if (best < 0)
            break;
        shown[best] = 1;
        const LhKey *k = &lh_key[best];
        lh_line("LISTHUNT repeat %d: %s key %x geo %x '%s' cam %x: drawn %u times, %u words", row, lh_kind[k->kind],
                (unsigned)k->key, (unsigned)k->geo, k->name, (unsigned)k->cam, k->count, k->words);
    }
    static unsigned char op_shown[LH_RECS];
    memset(op_shown, 0, sizeof op_shown);
    for (int row = 0; row < 12; row++) {
        int best = -1;
        for (unsigned i = 0; i < lh_n; i++)
            if (!op_shown[i] && (best < 0 || lh_rec[i].words > lh_rec[best].words))
                best = (int)i;
        if (best < 0 || !lh_rec[best].words)
            break;
        op_shown[best] = 1;
        const LhRec *r = &lh_rec[best];
        lh_line("LISTHUNT op %d: %s key %x geo %x cam %x%s: %u -> %u (%u words: data %u pool %u), mesh draws %u, v%u t%u, ot %x, "
                "path %s%s", best, lh_kind[r->kind], (unsigned)r->key, (unsigned)r->geo, (unsigned)r->cam,
                r->flags & LH_RTT ? " rtt" : "", r->before, r->before + r->words, r->words, r->data, r->pool, r->draws,
                r->verts, r->tris, r->ot, lh_path(r->path, path), r->flags & LH_REFUSED ? " REFUSED" : "");
    }
    for (unsigned i = 0; i < lh_ref_n && i < LH_REFS; i++) {
        const LhRef *f = &lh_ref[i];
        lh_line("LISTHUNT refused %u: %s key %x geo %x at %u words, limit %u (%d left), asked %u words: %s", i,
                lh_kind[f->kind < LK_N ? f->kind : LK_OTHER], (unsigned)f->key, (unsigned)f->geo, f->used, f->limit,
                (int)f->limit - (int)f->used, f->asked, f->why);
    }
    unsigned c[LH_C];
    lh_counters(c);
    lh_line("LISTHUNT paths past the trigger: replay %u, static list hit %u rec %u, skin list hit %u rec %u, GE call hit %u rec %u, "
            "pack %u, keep %u, env %u", c[0] - lh_cs[0], c[1] - lh_cs[1], c[2] - lh_cs[2], c[3] - lh_cs[3], c[4] - lh_cs[4],
            c[5] - lh_cs[5], c[6] - lh_cs[6], c[7] - lh_cs[7], c[8] - lh_cs[8], c[9] - lh_cs[9]);
    lh_line("LISTHUNT paths past the trigger: skinned cpu %u ge %u; misses %u, refused %u, mesh cache freed %u; refusals %u; "
            "records %u (not kept %u), draws %u (table full %u)", c[10] - lh_cs[10], c[11] - lh_cs[11], c[12] - lh_cs[12],
            c[13] - lh_cs[13], c[14] - lh_cs[14], lh_ref_n, lh_n, lh_dropped, lh_n + lh_dropped, lh_keys_full);
    if (lh_fd >= 0)
        sceIoClose(lh_fd), lh_fd = -1;
}
