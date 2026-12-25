/* b877 (light build only, included by prof.h in place of its empty stubs): what a drawn frame's cycles went to, one
   record a frame, for short events (a skill, the pause before a Persona).
     p4_lsec 0 (default) off; 1 the game's tasks and the draw queue's commands; 2 + s that and section s of prof.h
   Self time: a task without the draw commands run inside it, a command without the callbacks inside it, so the rows of
   a frame add up to its task list. Only one inner section at a time: the profiling build's hundreds of nested edges
   change what they measure. Keys: task update function | 1; command: the key psp_census.py gives p4_ot_end (callback
   address or node type, | 2 a particle emitter); 0xF0000000 | s a section.
   frame_log.h writes the rows with the frame's record (p4_flog 3). */
int p4_skipping(void);
enum { LS_KEYS = 512, LS_DEPTH = 32 };
typedef struct {
    unsigned key[LS_KEYS];
    struct { unsigned cyc, mem, calls; } sum[LS_KEYS];
    struct { unsigned cyc, mem, in_cyc, in_mem; } st[LS_DEPTH];
    int n, depth, lost;
} LightSec;
int p4_lsec = 0;
static int ls_on, ls_sel = -1; /* p4_lsec, taken at a tick's start: a poke in the middle would leave an edge open */
static LightSec *ls;
static const volatile unsigned *ls_regs;
static void ls_tick(void)
{
    if (ls_on == p4_lsec)
        return;
    if (!ls_regs) {
        unsigned a = (unsigned)sceKernelReferThreadProfiler();
        if (!a || a & 0x80000000u || (!ls && !(ls = calloc(1, sizeof *ls))))
            return;
        ls_regs = (const volatile unsigned *)a;
    }
    ls->depth = 0, ls_on = p4_lsec, ls_sel = p4_lsec > 1 ? p4_lsec - 2 : -1;
}
static void ls_push(void)
{
    int d = ls->depth++;
    if (d < LS_DEPTH)
        ls->st[d].in_cyc = ls->st[d].in_mem = 0, ls->st[d].mem = ls_regs[4], ls->st[d].cyc = ls_regs[2];
}
static void ls_pop(unsigned key)
{
    unsigned cyc = ls_regs[2], mem = ls_regs[4];
    if (ls->depth <= 0)
        return;
    int d = --ls->depth;
    if (d >= LS_DEPTH)
        return;
    cyc -= ls->st[d].cyc, mem -= ls->st[d].mem;
    if (d)
        ls->st[d - 1].in_cyc += cyc, ls->st[d - 1].in_mem += mem;
    key ^= p4_skipping() ? 0x40000000u : 0; /* b879: the undrawn ticks' rows apart */
    unsigned h = (key >> 2 ^ key << 3) * 2654435761u >> 23;
    for (int i = 0; i < LS_KEYS; i++, h = (h + 1) & (LS_KEYS - 1)) {
        if (ls->key[h] != key) {
            if (ls->key[h])
                continue;
            ls->key[h] = key;
        }
        ls->sum[h].cyc += cyc - ls->st[d].in_cyc, ls->sum[h].mem += mem - ls->st[d].in_mem, ls->sum[h].calls++;
        return;
    }
    ls->lost++;
}
#define prof_begin(s) ((void)(ls_sel == (s) ? ls_push() : (void)0))
#define prof_end(s) ((void)(ls_sel == (s) ? ls_pop(0xF0000000u | (s)) : (void)0))
unsigned p4_ot_type;
unsigned p4_ot_begin(void) { return ls_on ? (ls_push(), 1) : 0; }
unsigned p4_ot_begin_fn(unsigned fn) { (void)fn; return p4_ot_begin(); }
unsigned p4_ot_begin_type(unsigned type) { p4_ot_type = type; return p4_ot_begin(); }
void p4_ot_end(unsigned start, unsigned key) { if (start) ls_pop(key ? key : 4); }
void p4_sec(int id, int begin) /* prof.h's numbers: mdlAdvanceModel's parts, 19 the whole of it, 9 the draw state */
{
    int s = id < 9 ? PROF_AFRAME + id : id < 16 ? PROF_DSTATE + (id > 9 ? id - 8 : 0) : id < 20 ? PROF_ASCALE + id - 16 : id == 20 ? PROF_AMUL : PROF_ATICK;
    if (ls_sel == s)
        begin ? ls_push() : ls_pop(0xF0000000u | s);
}
static int run_task(KwlnTask *node)
{
    if (!ls_on)
        return kwlnTaskRunUpdate(node);
    unsigned key = (unsigned)node->update | 1;
    ls_push();
    int r = kwlnTaskRunUpdate(node);
    ls_pop(key);
    return r;
}
