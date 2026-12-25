/* b844: the frame as a call tree with exclusive counters (profiling builds under profmode t; included by prof.h).
   Poke p4_prof_tree N: over the next N task-list runs every task, ordering-table node, sub-key and profiler section is a
   node under the one that called it, kept apart for drawn and undrawn (frameskip) ticks, with its own cycles, memory
   stall cycles, i-cache and d-cache misses (children subtracted) and its inclusive cycles; then one dump ("ptree" lines,
   tools/prof_tree.py sums them by subsystem). The profiler's own work is measured at every edge and booked to the
   header ("prof"), not to the parent. The older tables stand still meanwhile. The counters are the game thread's
   (profmode t): other threads and interrupts are not in them, their cache evictions are. 0: off. */
int p4_prof_tree = 0;
enum { PX_NODES = 2048, PX_HASH = 4096, PX_STACK = 48, PX_SKIP = 0x10000000u,
       PX_SEC = 0x01000000u, PX_TASK = 0x02000000u, PX_SITE = 0x03000000u, PX_OT = 0x04000000u, PX_TICK = 0x05000000u, PX_TOKEN = 0x50540000u };
typedef struct { unsigned parent, kind, key, label, calls; unsigned long long self[PC_COUNT], incl; } PxNode;
typedef struct { unsigned node, sec; unsigned at[PC_COUNT], child[PC_COUNT]; } PxFrame;
static struct { PxNode n[PX_NODES]; unsigned short hash[PX_HASH]; PxFrame st[PX_STACK]; } *px;
static int px_on, px_depth, px_count, px_left;
static unsigned px_lost, px_ticks[2], px_bad, px_total0;
static unsigned long long px_over[PC_COUNT];

static __attribute__((noinline)) void px_push(unsigned kind, unsigned key)
{
    unsigned in[PC_COUNT];
    prof_read(in);
    if (px_depth >= PX_STACK) {
        px_lost++, px_depth++;
        return;
    }
    unsigned parent = px_depth ? px->st[px_depth - 1].node : 0;
    unsigned h = ((parent * 0x9E3779B1u) ^ (kind + key) * 2654435761u) >> 20;
    unsigned i;
    while ((i = px->hash[h]) && (px->n[i].parent != parent || px->n[i].kind != kind || px->n[i].key != key))
        h = (h + 1) & (PX_HASH - 1);
    if (!i) {
        if (px_count < PX_NODES) {
            i = px_count++, px->hash[h] = (unsigned short)i;
            px->n[i].parent = parent, px->n[i].kind = kind, px->n[i].key = key;
        } else
            px_lost++; /* node 0 takes it */
    }
    PxFrame *f = &px->st[px_depth++];
    f->node = i, f->sec = kind + key;
    prof_read(f->at);
    for (int k = 0; k < PC_COUNT; k++)
        f->child[k] = in[k]; /* until the pop: the counters at entry, before the profiler's own work */
}
/* a section left open by an early return is closed with its parent: the pop names what it closes, a section or task by
   its key, an ordering-table part by the depth its push returned (below PX_STACK); 0: the innermost */
static __attribute__((noinline)) void px_pop(unsigned what, unsigned label)
{
    unsigned end[PC_COUNT], out[PC_COUNT];
    prof_read(end);
    if (px_depth > PX_STACK) {
        px_depth--;
        return;
    }
    int d = px_depth - 1;
    if (what && what < 0x10000u)
        d = (int)what - 1 < d ? (int)what - 1 : d;
    else
        while (what && d >= 0 && px->st[d].sec != what)
            d--;
    if (d < 0) {
        px_bad++;
        return;
    }
    px_bad += px_depth - 1 - d;
    PxFrame *f = &px->st[d];
    PxNode *n = &px->n[f->node];
    n->calls++, n->label = label ? label : n->label;
    n->incl += end[0] - f->at[0];
    for (int k = 0; k < PC_COUNT; k++)
        n->self[k] += end[k] - f->at[k];
    px_depth = d;
    prof_read(out);
    for (int k = 0; k < PC_COUNT; k++) {
        unsigned whole = out[k] - f->child[k], inside = end[k] - f->at[k];
        px_over[k] += whole - inside;
        if (d)
            px->n[px->st[d - 1].node].self[k] -= whole; /* exclusive: what ran in the child, profiler included */
    }
}
static void px_tick_begin(int skip)
{
    if (!px_on && p4_prof_tree > 0 && prof_state > 0) {
        if (!px && !(px = malloc(sizeof *px))) {
            p4_log("ptree: no memory\n"), p4_prof_tree = 0;
            return;
        }
        memset(px, 0, sizeof *px);
        px_count = 1, px_depth = 0, px_lost = px_bad = px_ticks[0] = px_ticks[1] = 0, px_left = p4_prof_tree;
        memset(px_over, 0, sizeof px_over);
        px_on = 1, px_total0 = sceKernelGetSystemTimeLow();
    }
    if (px_on)
        px_ticks[skip != 0]++, px_push(PX_TICK, skip != 0);
}
static void px_tick_end(void)
{
    if (!px_on)
        return;
    px_pop(0, 0);
    if (px_depth)
        px_bad += px_depth, px_depth = 0;
    if (--px_left > 0)
        return;
    unsigned us = sceKernelGetSystemTimeLow() - px_total0;
    px_on = 0, p4_prof_tree = 0;
    p4_log("ptree begin nodes %d drawn %u skipped %u us %u lost %u bad %u prof cyc_k %u mem_k %u imiss %u dmiss %u\n", px_count,
           px_ticks[0], px_ticks[1], us, px_lost, px_bad, (unsigned)(px_over[0] / 1000), (unsigned)(px_over[2] / 1000), (unsigned)px_over[3], (unsigned)px_over[4]);
    for (int i = 1; i < px_count; i++) { /* id parent kind+key label calls self(cyc_k stall_k mem_k imiss dmiss) incl_k */
        PxNode *n = &px->n[i];
        if (n->calls)
            p4_log("ptree %d %u %x:%x %x %u %d %d %d %d %d %u\n", i, n->parent, n->kind >> 24, n->key, n->label, n->calls,
                   (int)((long long)n->self[0] / 1000), (int)((long long)n->self[1] / 1000), (int)((long long)n->self[2] / 1000),
                   (int)(long long)n->self[3], (int)(long long)n->self[4], (unsigned)(n->incl / 1000));
        if ((i & 31) == 0)
            sceKernelDelayThread(20000); /* the console keeps up */
    }
    p4_log("ptree end\n");
    free(px), px = 0;
}
