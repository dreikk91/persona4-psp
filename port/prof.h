/* The profiler (moved from rwsky.c, b322; included once, at the same place): sections read off the CPU
   counters (profmode t), the game task table (hwtask) and the ordering-table node table (hwot), the wraps that
   time RenderWare calls, p4_clock_prof, and kwlnTaskRunList with the tick count. */
enum { PROF_FRAME, PROF_ATOMIC, PROF_MESH, PROF_GUARD, PROF_SKIN, PROF_PTANK, PROF_2D, PROF_SYNC, PROF_VBLANK, PROF_SETUP, PROF_SHADE, PROF_EMIT, PROF_SUBMIT, PROF_HIT, PROF_GDRAW, PROF_KEY, PROF_UVSCAN, PROF_LIGHTS, PROF_HEMPTY, PROF_HBIND, PROF_DLIGHT, PROF_DDRAW, PROF_GCLASS, PROF_GLOOP, PROF_GCLIP, PROF_GSUB,
      PROF_MFRUST, PROF_MSLOT, PROF_MCOPY, PROF_ALTM, PROF_ABLACK, PROF_ACOVER, PROF_GESKIN, PROF_SECTOR, PROF_TASKS,
      PROF_SBONES, PROF_SGUARD, PROF_SDRAW, PROF_SMAT, PROF_SBIND, PROF_STEST,
      PROF_QMODEL, PROF_QATTACH, PROF_QSORT, PROF_QEFFECT, PROF_QFLD, PROF_QPRIM,
      PROF_AFRAME, PROF_AATTACH, PROF_ALAYER, PROF_ACTRL, PROF_AFX, PROF_AMOTION,
      PROF_ABLEND, PROF_AREBASE, PROF_APOSE, PROF_KADD, PROF_KSET, PROF_KBLEND, PROF_KMAT, PROF_KANIM, PROF_KFRAME, PROF_KINTERP, PROF_TBIND, PROF_LBIND,
      PROF_DSTATE, PROF_DSKIP, PROF_DPOSE, PROF_DRESTORE, PROF_DCOLOR, PROF_DVIS, PROF_DFX, PROF_DFRAME,
      PROF_RPLAY, PROF_RLIGHT, PROF_RGUARD, PROF_FSYNC, PROF_FTRANS, PROF_ASCALE, PROF_AHANDLE, PROF_ACHILD, PROF_AADV, PROF_QFX, PROF_AENV, PROF_AIB, PROF_AFP, PROF_ASL,
      PROF_2STATE, PROF_2VERT, PROF_2FIN, PROF_2FLUSH,
      PROF_LFIND, PROF_LSTATE, PROF_LMAT, PROF_LBITS, PROF_LLIGHT, PROF_LTEX, PROF_LCALL,
      PROF_WPASS, PROF_WDIR, PROF_WLTM, PROF_WKEY, PROF_WVIS, PROF_WEMIT,
      PROF_CWORLD, PROF_CWALL, PROF_CFLOOR, PROF_CATOM, PROF_CRW, PROF_CBOX, PROF_CGRID, PROF_MSCALE, PROF_MHAND, PROF_MMODE, PROF_AMUL, PROF_ATICK, PROF_PEMIT, PROF_PUPD, PROF_PCOMMIT, PROF_PDATA, PROF_PKEY, PROF_PTRAIL, PROF_WFLUSH, PROF_ENVP, PROF_SECTIONS }; /* b477: particles */ /* b475: mdlAdvanceModel's callees */ /* b464: field collision */ /* b454: world_direct.h */ /* b1398: inside 2d; b445: inside asl */
#ifdef P4_HW_PROFILE
#include <pspdebug.h>
enum { PC_COUNT = 5 };
/* counter words read per section edge: cpu cycles, stall, memory stall, imiss, dmiss (b73 read all 19, which itself
   cost a visible part of the frame at ~800 section edges a frame) */
/* b239: the words are read as prof_regs[1 + index] and PspDebugProfilerRegs starts with `enable`, so index k is the
   k-th counter after it: 0 systemck, 1 cpuck, 2 internal, 3 memory, 4 copz, ... 12 i_miss, 13 d_miss, 14 d_writeback.
   Up to b238 the table was { 1, 2, 4, 13, 14 }: the column printed as "mem_k" was copz, "imiss" was d_miss and
   "dmiss" was d_writeback; instruction-cache misses were never read. b239 checked it on a walk of 4096 uncached
   lines. Not const: pokeable. */
unsigned char p4_prof_index[PC_COUNT] = { 1, 2, 3, 12, 13 };
#define prof_index p4_prof_index
static const char *const prof_names[PROF_SECTIONS] = { "frame", "atomic", "mesh", "guard", "skin", "ptank", "2d", "gesync", "vblank", "msetup", "mshade", "memit", "msubmit", "mhit", "mgdraw", "mkey", "muvscan", "mlights", "hempty", "hbind", "dlight", "ddraw", "gclass", "gloop", "gclip", "gsub",
    "mfrust", "mslot", "mcopy", "altm", "ablack", "acover", "geskin", "sector", "tasks", "sbones", "sguard", "sdraw", "smat", "sbind", "stest",
    "qmodel", "qattach", "qsort", "qeffect", "qfld", "qprim",
    "aframe", "aattach", "alayer", "actrl", "afx", "amotion",
    "ablend", "arebase", "apose", "kadd", "kset", "kblend", "kmat", "kanim", "kframe", "kinterp", "tbind", "lbind",
    "dstate", "dskip", "dpose", "drestore", "dcolor", "dvis", "dfx", "dframe", "rplay", "rlight", "rguard", "fsync", "ftrans", "ascale", "ahandle", "achild", "aadv", "qfx", "aenv", "aib", "afp", "asl", "2state", "2vert", "2fin", "2flush",
    "lfind", "lstate", "lmat", "lbits", "llight", "ltex", "lcall",
    "wpass", "wdir", "wltm", "wkey", "wvis", "wemit",
    "cworld", "cwall", "cfloor", "catom", "crw", "cbox", "cgrid", "mscale", "mhand", "mmode", "amul", "atick", "pemit", "pupd", "pcommit", "pdata", "pkey", "ptrail", "wflush", "envp" };
static const volatile unsigned *prof_regs;
static int prof_state; /* 0 not tried, 1 live, -1 none */
static unsigned (*prof_at)[PC_COUNT], prof_depth[PROF_SECTIONS], prof_calls[PROF_SECTIONS]; /* b862: prof_at on the heap (prof_live) */
static unsigned long long (*prof_sum)[PC_COUNT]; /* b860a: heap (PROF_SECTIONS rows, prof_live), .bss is full */
static unsigned long long *prof_mono; /* cycles, never reset: the task table subtracts nested render work. b865: heap (prof_live) */
/* b572: the render sections again, split by the OT command they ran under (5 bucketed models, 9 whole clumps, 0x1c
   draw-state update, 0x0a world sectors): "hwotsec" rows. Set by p4_ot_begin_type (census FIX in sdkOtFlushBuckets). */
enum { OT_CMDS = 4 };
static const unsigned ot_cmd_type[OT_CMDS] = { 5, 9, 0x1c, 0x0a };
static int ot_cmd = -1;
static unsigned long long (*ot_sec)[PROF_SECTIONS][PC_COUNT]; /* heap: .bss is full */
static unsigned (*ot_sec_calls)[PROF_SECTIONS];
static unsigned prof_shaded, prof_emitted;

/* b356 p4_prof_clock 1 (poke it): without the thread profiler (PPSSPP, or no profmode t) the render sections are timed
   by the system clock (microseconds x 333, so cpu_k stays roughly kcycles at 333 MHz); the other columns stay 0. In
   PPSSPP that clock follows the emulated instruction count: work, not device time (no cache misses). 0: off. */
int p4_prof_clock = 0;
static void prof_read(unsigned out[PC_COUNT])
{
    if (prof_state <= 0) {
        out[0] = sceKernelGetSystemTimeLow() * 333u;
        for (int i = 1; i < PC_COUNT; i++)
            out[i] = 0;
        return;
    }
    for (int i = 0; i < PC_COUNT; i++)
        out[i] = prof_regs[1 + prof_index[i]];
}

/* b124: writing GE words cost ~100 cycles each (bone matrices 1600 a matrix) with or without GE fill. Store speed
   into the display list's memory vs a plain buffer, and where libpspgu writes. */
static unsigned *prof_store_scratch; /* diagnostic-only heap storage: keep space below fixed .p4image */
static void prof_store_test(void);
static int prof_live(void)
{
    if (!prof_sum && !(prof_sum = calloc(PROF_SECTIONS, sizeof *prof_sum)))
        return 0;
    if (!prof_at && !(prof_at = calloc(PROF_SECTIONS, sizeof *prof_at)))
        return 0;
    if (!prof_mono && !(prof_mono = calloc(PROF_SECTIONS, sizeof *prof_mono)))
        return 0;
    if (prof_state == 0) {
        const volatile PspDebugProfilerRegs *r = sceKernelReferThreadProfiler();
        unsigned a = (unsigned)r;
        prof_state = a && !(a & 0x80000000u) ? 1 : -1;
        p4_log("hwprof thread regs %x: %s\n", a, prof_state > 0 ? "live" : "none (PSPLINK profmode t, reset)");
        if (prof_state > 0) {
            prof_regs = (const volatile unsigned *)r;
            unsigned b[PC_COUNT], e[PC_COUNT];
            prof_read(b);
            for (volatile int i = 0; i < 1000000; i++)
                ;
            prof_read(e);
            p4_log("hwprof spin: cpuck %u stall %u mem %u imiss %u dmiss %u\n", e[0] - b[0], e[1] - b[1], e[2] - b[2], e[3] - b[3], e[4] - b[4]);
            prof_read(b);
            for (int i = 0; i < 1000; i++) {
                unsigned t[PC_COUNT];
                prof_read(t);
                prof_read(t);
            }
            prof_read(e);
            p4_log("hwprof one section begin+end costs %u cycles\n", (e[0] - b[0]) / 1000);
            prof_store_test();
        }
    }
    return prof_state > 0 || p4_prof_clock;
}

#include "prof_tree.h"
#include "paths.h"
#include "pc_sample.h"
static void prof_begin(int s)
{
    if (px_on && s != PROF_FRAME) { /* b844 */
        if (prof_depth[s]++ == 0)
            px_push(PX_SEC, s);
        return;
    }
    if (p4_ge_prof >= 2) /* b711: the GE's time by kind of work */
        ge_prof_edge(s, 1);
    if (prof_live() && prof_depth[s]++ == 0)
        prof_read(prof_at[s]);
}

static void prof_end(int s)
{
    if (px_on && s != PROF_FRAME) {
        if (prof_depth[s] && --prof_depth[s] == 0)
            px_pop(PX_SEC + s, 0);
        return;
    }
    if (p4_ge_prof >= 2)
        ge_prof_edge(s, 0);
    if ((prof_state <= 0 && !p4_prof_clock) || !prof_depth[s] || --prof_depth[s])
        return;
    unsigned now[PC_COUNT];
    prof_read(now);
    for (int i = 0; i < PC_COUNT; i++)
        prof_sum[s][i] += now[i] - prof_at[s][i];
    prof_mono[s] += now[0] - prof_at[s][0];
    prof_calls[s]++;
    if (ot_cmd >= 0 && ot_sec) {
        for (int i = 0; i < PC_COUNT; i++)
            ot_sec[ot_cmd][s][i] += now[i] - prof_at[s][i];
        ot_sec_calls[ot_cmd][s]++;
    }
}

static void task_report(unsigned frames);
int p4_skipping(void);
/* b191: hwtask and hwot keys (function addresses, node types) with this bit are ticks frameskip left undrawn: what
   still runs there for nobody to see (perf_status.md, plan item 5) */
#define SKIP_KEY 0x80000000u
extern unsigned kmat_nodes, kmat_flags_or;
static void ot_report(unsigned frames);
static void pose_census_report(unsigned frames);
/* per frame: CPU kcycles, stall kcycles (total, memory), cache misses, FPU/VFPU instructions (k) */
static void prof_report(unsigned frames)
{
    if ((prof_state <= 0 && !p4_prof_clock) || !frames || px_on || !prof_sum)
        return;
    for (int s = 0; s < PROF_SECTIONS; s++) {
        unsigned long long *v = prof_sum[s];
        p4_log("hwprof %s calls %u cpu_k %u stall_k %u mem_k %u imiss %u dmiss %u\n",
               prof_names[s], prof_calls[s] / frames, (unsigned)(v[0] / frames / 1000), (unsigned)(v[1] / frames / 1000),
               (unsigned)(v[2] / frames / 1000), (unsigned)(v[3] / frames), (unsigned)(v[4] / frames));
    }
    prof_store_test();
    p4_log("hwprof vertices shaded %u emitted %u per frame\n", prof_shaded / frames, prof_emitted / frames);
    prof_shaded = prof_emitted = 0;
    task_report(frames);
    ot_report(frames);
    pose_census_report(frames);
    p4_log("hwanim hierarchy nodes %u per frame, flags seen %x\n", kmat_nodes / frames, kmat_flags_or);
    kmat_nodes = 0, kmat_flags_or = 0;
    memset(prof_sum, 0, PROF_SECTIONS * sizeof *prof_sum);
    memset(prof_calls, 0, sizeof prof_calls);
}

/* The game's frame by task: kwlnTaskRunList (src/Kernel/sdkTask.c, FUN_004515B0), the same walk, with each
   kwlnTaskRunUpdate timed and booked to the task's update callback. This definition wins the link (port objects come
   first, --allow-multiple-definition); kwlnTaskRunFrame reaches it through its R_MIPS_26 call and keeps only s
   registers across it. "self" leaves out the renderer sections that ran inside the callback. */
enum { TASK_STATS = 128 };
typedef struct { unsigned fn, calls; unsigned long long cycles, self, miss[3]; char name[0x19]; } TaskStat;
/* b570: memory stall cycles, i-cache and d-cache misses of a task or OT node, inclusive (profmode t only, else 0) */
static inline void prof_miss_now(unsigned out[3])
{
    if (prof_state > 0)
        out[0] = prof_regs[1 + prof_index[2]], out[1] = prof_regs[1 + prof_index[3]], out[2] = prof_regs[1 + prof_index[4]];
    else
        out[0] = out[1] = out[2] = 0;
}
static TaskStat *task_stats; /* b258: heap on first use (.bss is full) */
static unsigned task_overflow, task_lists;
static unsigned long long task_list_cycles;
static unsigned long long render_mono(void)
{
    if (!prof_mono)
        return 0;
    return prof_mono[PROF_ATOMIC] + prof_mono[PROF_SECTOR] + prof_mono[PROF_2D] + prof_mono[PROF_SYNC] + prof_mono[PROF_VBLANK];
}
static void task_book(const KwlnTask *task, unsigned fn, unsigned cycles, unsigned long long render, const unsigned miss[3])
{
    unsigned h = (fn >> 2) * 2654435761u >> 25;
    if (!task_stats && !(task_stats = calloc(TASK_STATS, sizeof *task_stats))) {
        task_overflow++;
        return;
    }
    for (unsigned probe = 0; probe < TASK_STATS; probe++) {
        TaskStat *e = &task_stats[(h + probe) & (TASK_STATS - 1)];
        if (e->fn != fn && e->fn)
            continue;
        if (!e->fn) {
            e->fn = fn;
            memcpy(e->name, task->name, 0x18);
            e->name[0x18] = 0;
        }
        e->calls++;
        e->cycles += cycles;
        e->self += cycles > render ? cycles - render : 0;
        for (int i = 0; i < 3; i++)
            e->miss[i] += miss[i];
        return;
    }
    task_overflow++;
}
void hanim_scan_after(const char *task, unsigned fn);
/* p4_clock_prof 1 (poke it live, no profmode t or reset needed): without the thread profiler, the hwtask and hwot
   tables are timed with the system clock (microseconds x 333, so "cpu_k" stays roughly kcycles at 333 MHz) and logged
   every 128 frames. Inclusive only: the render sections are not timed then. Each timed call costs a system call, so
   the totals run a little high. 0: off, as before. */
int p4_clock_prof = 0;
static inline unsigned clock_cycles(void) { return sceKernelGetSystemTimeLow() * 333u; }
static int run_task(KwlnTask *node)
{
    if (px_on) { /* b844 */
        unsigned fn = (unsigned)node->update;
        px_push(PX_TASK, fn - 0x08800000u);
        int r = kwlnTaskRunUpdate(node);
        px_pop(PX_TASK + fn - 0x08800000u, 0);
        return r;
    }
    if (prof_state <= 0 && !p4_clock_prof)
        return kwlnTaskRunUpdate(node);
    unsigned fn = (unsigned)node->update;
    unsigned long long render = render_mono();
    unsigned miss0[3], miss1[3];
    prof_miss_now(miss0);
    unsigned before = prof_state > 0 ? prof_regs[1 + prof_index[0]] : clock_cycles();
    int r = kwlnTaskRunUpdate(node);
    unsigned cycles = (prof_state > 0 ? prof_regs[1 + prof_index[0]] : clock_cycles()) - before;
    prof_miss_now(miss1);
    for (int i = 0; i < 3; i++)
        miss1[i] -= miss0[i];
    task_book(node, fn ^ (p4_skipping() ? SKIP_KEY : 0), cycles, render_mono() - render, miss1);
    hanim_scan_after(node->name, fn);
    return r;
}
/* the 24 costliest update callbacks per frame: inclusive and self kcycles */
static void task_report(unsigned frames)
{
    p4_log("hwtask lists %u per frame cpu_k %u overflow %u\n", task_lists / frames, (unsigned)(task_list_cycles / frames / 1000), task_overflow);
    for (int k = 0; k < 24 && task_stats; k++) { /* b191: 24, the undrawn ticks take rows too */
        TaskStat *best = 0;
        for (int i = 0; i < TASK_STATS; i++)
            if (task_stats[i].calls && (!best || task_stats[i].cycles > best->cycles))
                best = &task_stats[i];
        if (!best)
            break;
        p4_log("hwtask %2d fn %08x%s %-24s calls %u cpu_k %u self_k %u mem_k %u imiss %u dmiss %u\n", k, best->fn & ~SKIP_KEY,
               best->fn & SKIP_KEY ? " SKIP" : "", best->name, best->calls / frames, (unsigned)(best->cycles / frames / 1000),
               (unsigned)(best->self / frames / 1000), (unsigned)(best->miss[0] / frames / 1000), (unsigned)(best->miss[1] / frames),
               (unsigned)(best->miss[2] / frames));
        best->calls = 0;
    }
    if (task_stats)
        memset(task_stats, 0, TASK_STATS * sizeof *task_stats);
    task_overflow = task_lists = 0;
    task_list_cycles = 0;
}

/* sdkOtFlushBuckets (census FIXES): every ordering-table node of the frame, timed by its start callback, its command
   (the node type, 0x109 for clump atomics, or the atomic's render callback) and its end callback. "self" leaves out the
   renderer sections inside, as the task table does: what the game's own draw code costs per kind. */
enum { OT_STATS = 128 }; /* b827: 128 (sub-keys), on the heap */
typedef struct { unsigned key, calls; unsigned long long cycles, self, miss[3]; } OtStat;
static OtStat *ot_stats;
static unsigned long long ot_render_at[8];
static unsigned ot_miss_at[8][3]; /* b570 */
static signed char ot_cmd_prev[8]; /* b572 */
static int ot_depth;
__attribute__((noinline)) unsigned p4_ot_begin(void)
{
    if (px_on) { /* b844: the part is named by p4_ot_end */
        px_push(PX_SITE, (unsigned)__builtin_return_address(0) - 0x08800000u);
        return PX_TOKEN | (unsigned)px_depth;
    }
    if (prof_state <= 0 && !p4_clock_prof)
        return 0;
    if (ot_depth < 8)
        ot_render_at[ot_depth] = render_mono(), prof_miss_now(ot_miss_at[ot_depth]), ot_cmd_prev[ot_depth] = (signed char)ot_cmd;
    ot_depth++;
    return prof_state > 0 ? prof_regs[1 + prof_index[0]] : clock_cycles();
}
unsigned p4_ot_begin_fn(unsigned fn) /* b845: a part whose name is known before it runs: one tree node a function */
{
    if (px_on) {
        px_push(PX_SITE, fn - 0x08800000u);
        return PX_TOKEN | (unsigned)px_depth;
    }
    return p4_ot_begin();
}
void p4_ot_end(unsigned start, unsigned key)
{
    if (px_on) {
        if ((start & 0xffff0000u) == PX_TOKEN)
            px_pop(start & 0xffffu, key);
        return;
    }
    if ((prof_state <= 0 && !p4_clock_prof) || ot_depth <= 0)
        return;
    unsigned cycles = (prof_state > 0 ? prof_regs[1 + prof_index[0]] : clock_cycles()) - start;
    ot_depth--;
    unsigned long long render = ot_depth < 8 ? render_mono() - ot_render_at[ot_depth] : 0;
    unsigned miss[3] = { 0, 0, 0 };
    if (ot_depth < 8)
        ot_cmd = ot_cmd_prev[ot_depth];
    if (ot_depth < 8) {
        prof_miss_now(miss);
        for (int i = 0; i < 3; i++)
            miss[i] -= ot_miss_at[ot_depth][i];
    }
    key ^= p4_skipping() ? SKIP_KEY : 0; /* b191: ticks frameskip leaves undrawn booked apart */
    if (!ot_stats && !(ot_stats = calloc(OT_STATS, sizeof *ot_stats)))
        return;
    unsigned h = (key >> 2) * 2654435761u >> 25;
    for (unsigned probe = 0; probe < OT_STATS; probe++) {
        OtStat *e = &ot_stats[(h + probe) & (OT_STATS - 1)];
        if (e->key != key && e->calls)
            continue;
        e->key = key;
        e->calls++;
        e->cycles += cycles;
        e->self += cycles > render ? cycles - render : 0;
        for (int i = 0; i < 3; i++)
            e->miss[i] += miss[i];
        return;
    }
}
unsigned p4_ot_type; /* b722: the ordering-table node being drawn (list_hunt.h) */
unsigned p4_ot_begin_type(unsigned type) /* b572 */
{
    p4_ot_type = type;
    if (px_on) {
        px_push(PX_OT, type);
        return PX_TOKEN | (unsigned)px_depth;
    }
    unsigned start = p4_ot_begin();
    if (prof_state <= 0)
        return start;
    if (!ot_sec && (ot_sec = calloc(OT_CMDS, sizeof *ot_sec)))
        ot_sec_calls = calloc(OT_CMDS, sizeof *ot_sec_calls);
    if (!ot_sec_calls)
        return start;
    for (int k = 0; k < OT_CMDS; k++)
        if (ot_cmd_type[k] == type)
            ot_cmd = k;
    return start;
}
/* b827: queued 2D primitives (OT node 11, census FIXES in sdkOtFlushBuckets): by RenderWare primitive type, vertices,
   start / end callbacks, 4-vertex strips, and pairs: the next node is another one of the same type with no end
   callback here and no start callback there (what a merged draw could take). */
static unsigned otp_nodes, otp_type[8], otp_verts, otp_start, otp_end, otp_pairs, otp_quads;
void p4_ot_prim_note(const void *node)
{
    const unsigned *n = node, *next = (const unsigned *)n[0];
    unsigned prim = n[7], count = n[9];
    otp_nodes++, otp_type[prim & 7]++, otp_verts += count;
    otp_start += n[2] != 0, otp_end += n[3] != 0;
    otp_quads += prim == 4 && count == 4;
    otp_pairs += next && ((const unsigned short *)next)[12] == 11 && !n[3] && !next[2] && next[7] == prim;
}
static void ot_report(unsigned frames)
{
    p4_log("ot prim per frame x10: nodes %u verts %u types tri %u strip %u fan %u other %u; start cb %u end cb %u quads %u pairs %u\n",
           otp_nodes * 10 / frames, otp_verts * 10 / frames, otp_type[3] * 10 / frames, otp_type[4] * 10 / frames,
           otp_type[5] * 10 / frames, (otp_nodes - otp_type[3] - otp_type[4] - otp_type[5]) * 10 / frames, otp_start * 10 / frames,
           otp_end * 10 / frames, otp_quads * 10 / frames, otp_pairs * 10 / frames);
    otp_nodes = otp_verts = otp_start = otp_end = otp_pairs = otp_quads = 0;
    memset(otp_type, 0, sizeof otp_type);
    for (int k = 0; k < OT_CMDS && ot_sec; k++) { /* b572: the 10 costliest sections under each command */
        for (int row = 0; row < 10; row++) {
            int best = -1;
            for (int t = 0; t < PROF_SECTIONS; t++)
                if (ot_sec_calls[k][t] && (best < 0 || ot_sec[k][t][0] > ot_sec[k][best][0]))
                    best = t;
            if (best < 0)
                break;
            unsigned long long *v = ot_sec[k][best];
            p4_log("hwotsec %x %s calls %u cpu_k %u mem_k %u imiss %u dmiss %u\n", ot_cmd_type[k], prof_names[best],
                   ot_sec_calls[k][best] / frames, (unsigned)(v[0] / frames / 1000), (unsigned)(v[2] / frames / 1000),
                   (unsigned)(v[3] / frames), (unsigned)(v[4] / frames));
            ot_sec_calls[k][best] = 0;
        }
        memset(ot_sec[k], 0, sizeof ot_sec[k]);
        memset(ot_sec_calls[k], 0, sizeof ot_sec_calls[k]);
    }
    for (int k = 0; k < 48 && ot_stats; k++) { /* b191: 24, the undrawn ticks take rows too; b827: 48 (sub-keys) */
        OtStat *best = 0;
        for (int i = 0; i < OT_STATS; i++)
            if (ot_stats[i].calls && (!best || ot_stats[i].self > best->self))
                best = &ot_stats[i];
        if (!best)
            break;
        p4_log("hwot %2d key %08x%s calls %u cpu_k %u self_k %u mem_k %u imiss %u dmiss %u\n", k, best->key & ~SKIP_KEY,
               best->key & SKIP_KEY ? " SKIP" : "", best->calls / frames, (unsigned)(best->cycles / frames / 1000),
               (unsigned)(best->self / frames / 1000), (unsigned)(best->miss[0] / frames / 1000), (unsigned)(best->miss[1] / frames),
               (unsigned)(best->miss[2] / frames));
        best->calls = 0;
    }
    if (ot_stats)
        memset(ot_stats, 0, OT_STATS * sizeof *ot_stats);
}

/* What resrcMngRenderTask ("draw scene(linkOt)", ~3 Mcycles of its own in Heaven, b137) spends in its callees:
   timed through --wrap in the profiling build only (tools/psp_hw_debug.py). All take integer arguments. */
#define P4_WRAP(ret, name, section, params, args) \
    ret __real_##name params; \
    ret __wrap_##name params { prof_begin(section); ret r = __real_##name args; prof_end(section); return r; }
#define P4_WRAP_VOID(name, section, params, args) \
    void __real_##name params; \
    void __wrap_##name params { prof_begin(section); __real_##name args; prof_end(section); }
/* b415 p4_model_census (poke): the models queued for drawing (mdlQueueModelForDraw, which advances each one) by
   type and id (MdlFileModel +0xD4/+0xD6): calls a tick and the time in them, every 256 ticks. Field 63 room 1:
   ~520 queued models a drawn frame, mdlAdvanceModel 22 M cycles, with a narrow corridor on screen. */
int p4_model_census = 0;
static unsigned mc_now = ~0u, mc_pose_upd, mc_pose_same, mc_pose_shared, mc_last_key = ~0u, mc_last_hash;
extern unsigned p4_anim_tick;
enum { MC_KEYS = 96 };
typedef struct { unsigned key, calls, us; const void *last; unsigned models, upd, same, shared, unseen, unseen_us; } McKey;
static unsigned drawn_tick_of(const void *root); /* rwsky.c, b425 */
/* b422 (with p4_prof_clock or the thread profiler): the profiler sections inside a queued model, by model key */
static const unsigned char mc_sec[] = { PROF_AFRAME, PROF_AATTACH, PROF_ALAYER, PROF_ACTRL, PROF_AFX, PROF_AMOTION, PROF_ABLEND,
    PROF_AREBASE, PROF_APOSE, PROF_KADD, PROF_KSET, PROF_KMAT, PROF_KINTERP, PROF_KFRAME, PROF_DSTATE, PROF_DPOSE, PROF_DVIS,
    PROF_DFX, PROF_DFRAME, PROF_FTRANS, PROF_ASCALE, PROF_AHANDLE, PROF_ACHILD, PROF_AADV, PROF_QATTACH, PROF_QEFFECT, PROF_QFX, PROF_MSCALE, PROF_MHAND, PROF_MMODE, PROF_AMUL, PROF_ATICK };
enum { MC_SECS = sizeof mc_sec };
enum { MC_POSES = 1024 };
/* b760: the census tables on the heap, made when the census is first on (24 KB out of .bss: the merged build's .bss
   reached the data image) */
static struct { McKey key[MC_KEYS]; unsigned cyc[MC_KEYS][MC_SECS]; struct { const void *h; unsigned hash; } pose[MC_POSES]; } *mc;
#define mc_key (mc->key)
#define mc_cyc (mc->cyc)
#define mc_pose (mc->pose)
static unsigned mc_tick0, mc_other;
void __real_mdlQueueModelForDraw(void *queue, void *model);
void __wrap_mdlQueueModelForDraw(void *queue, void *model)
{
    if (!p4_model_census || !model || (!mc && !(mc = calloc(1, sizeof *mc)))) {
        prof_begin(PROF_QMODEL);
        __real_mdlQueueModelForDraw(queue, model);
        prof_end(PROF_QMODEL);
        return;
    }
    unsigned key = (unsigned)*(const unsigned short *)((const char *)model + 0xD4) << 16 | *(const unsigned short *)((const char *)model + 0xD6);
    unsigned upd0 = mc_pose_upd, same0 = mc_pose_same, shared0 = mc_pose_shared, sec0[MC_SECS];
    for (int k = 0; k < MC_SECS; k++)
        sec0[k] = prof_sum ? (unsigned)prof_sum[mc_sec[k]][0] : 0;
    mc_now = key;
    unsigned t0 = sceKernelGetSystemTimeLow();
    prof_begin(PROF_QMODEL);
    __real_mdlQueueModelForDraw(queue, model);
    prof_end(PROF_QMODEL);
    unsigned us = sceKernelGetSystemTimeLow() - t0;
    mc_now = ~0u;
    int i = 0;
    while (i < MC_KEYS && mc_key[i].calls && mc_key[i].key != key)
        i++;
    if (i == MC_KEYS)
        mc_other++;
    else {
        if (!mc_key[i].calls)
            mc_key[i].key = key;
        mc_key[i].calls++, mc_key[i].us += us;
        { /* b425: not drawn on screen in the last 3 ticks (frameskip leaves at most 2 in a row undrawn) */
            const char *clump = *(const char **)((const char *)model + 0xdc), *frame = clump ? *(const char **)(clump + 4) : 0;
            const void *root = frame ? *(const void **)(frame + 160) : 0;
            if (root && p4_anim_tick - drawn_tick_of(root) > 3)
                mc_key[i].unseen++, mc_key[i].unseen_us += us;
        }
        for (int k = 0; k < MC_SECS; k++)
            mc_cyc[i][k] += (prof_sum ? (unsigned)prof_sum[mc_sec[k]][0] : 0) - sec0[k];
        mc_key[i].upd += mc_pose_upd - upd0, mc_key[i].same += mc_pose_same - same0, mc_key[i].shared += mc_pose_shared - shared0;
        if (mc_key[i].last < (const void *)model) /* distinct models: counted while they come in rising order */
            mc_key[i].models++;
        mc_key[i].last = model;
    }
    if (!mc_tick0)
        mc_tick0 = p4_anim_tick;
    unsigned ticks = p4_anim_tick - mc_tick0;
    if (ticks >= 256) {
        unsigned all = 0, all_us = 0;
        for (int k = 0; k < MC_KEYS && mc_key[k].calls; k++)
            all += mc_key[k].calls, all_us += mc_key[k].us;
        p4_log("model census per tick over %u ticks: %u queued, %u us; other keys %u\n", ticks, all / ticks, all_us / ticks, mc_other);
        for (int n = 0; n < 12; n++) { /* the 12 costliest */
            int best = -1;
            for (int k = 0; k < MC_KEYS && mc_key[k].calls; k++)
                if (mc_key[k].us != ~0u && (best < 0 || mc_key[k].us > mc_key[best].us))
                    best = k;
            if (best < 0)
                break;
            p4_log("model census type %u id %u: %u.%02u a tick, %u us a tick (%u us each), runs %u; pose updates %u unchanged %u as the previous copy %u; unseen %u.%02u a tick (%u us a tick)\n", mc_key[best].key >> 16, mc_key[best].key & 0xffff,
                   mc_key[best].calls / ticks, mc_key[best].calls * 100 / ticks % 100, mc_key[best].us / ticks, mc_key[best].us / mc_key[best].calls,
                   mc_key[best].models, mc_key[best].upd, mc_key[best].same, mc_key[best].shared,
                   mc_key[best].unseen / ticks, mc_key[best].unseen * 100 / ticks % 100, mc_key[best].unseen_us / ticks);
            if (n < 4) { /* the costliest four: their sections, us each */
                char line[256];
                int at = 0, part = 0;
                for (int k = 0; k <= MC_SECS; k++) { /* b474: lines of 6 sections (p4_log cuts long lines) */
                    unsigned us = k < MC_SECS ? mc_cyc[best][k] / 333u / mc_key[best].calls : 0;
                    if (us)
                        at += snprintf(line + at, sizeof line - at, " %s %u", prof_names[mc_sec[k]], us), part++;
                    if (at && (part == 6 || k == MC_SECS)) {
                        line[at] = 0;
                        p4_log("model census sections type %u id %u (us each):%s\n", mc_key[best].key >> 16, mc_key[best].key & 0xffff, line);
                        at = part = 0;
                    }
                }
            }
            mc_key[best].us = ~0u;
        }
        memset(mc_key, 0, sizeof mc_key);
        memset(mc_cyc, 0, sizeof mc_cyc);
        mc_other = 0, mc_tick0 = p4_anim_tick;
    }
}
/* b475: what mdlAdvanceModel calls outside its sections (Heaven field model 102: ~2 ms a tick unsectioned) */
P4_WRAP_VOID(mdlEffectListSetUniformScale, PROF_MSCALE, (int *list, float *scale), (list, scale))
P4_WRAP_VOID(mdlEffectListReleaseHandles, PROF_MHAND, (unsigned *list), (list))
P4_WRAP_VOID(mdlEffectListRefreshHandles, PROF_MHAND, (void *list), (list))
P4_WRAP_VOID(mdlSetWrapperValue, PROF_MHAND, (unsigned draw, void *model), (draw, model))
P4_WRAP_VOID(mdlClearWrapperHandle, PROF_MHAND, (unsigned draw), (draw))
P4_WRAP_VOID(mdlRefreshSecondaryEffect, PROF_MHAND, (void *draw, void *model), (draw, model))
P4_WRAP(int, mdlHasActiveMode, PROF_MMODE, (void *model), (model))
/* b477: Heaven's ParticleReleaseEmitterAndUpdate (~0.67 M cycles a drawn frame): the emitter, the particle pass and its
   per-particle effect objects */
P4_WRAP_VOID(mdlEffectAdvanceEmitter, PROF_PEMIT, (void *object), (object))
P4_WRAP_VOID(ParticleUpdateScaled, PROF_PUPD, (void *particle, float scale), (particle, scale))
P4_WRAP_VOID(mdlEffectCommitChild, PROF_PCOMMIT, (void *record), (record))
P4_WRAP_VOID(mdlEffectUpdateChildData, PROF_PDATA, (void *record, void *data), (record, data))
P4_WRAP_VOID(mdlEffectSampleKeyState, PROF_PKEY, (void *particle, void *parameters, int frame, void *previous), (particle, parameters, frame, previous))
P4_WRAP_VOID(mdlEffectUpdateParticleTrail, PROF_PTRAIL, (void *emitter, void *particle), (emitter, particle))
P4_WRAP(int, mdlComputeIndexedAttachMatrix, PROF_QATTACH, (void *model, int index, void *destination), (model, index, destination))
P4_WRAP_VOID(qsort, PROF_QSORT, (void *base, unsigned count, unsigned size, int (*compare)(const void *, const void *)), (base, count, size, compare))
P4_WRAP_VOID(mdlEffectFlushWithTable, PROF_QEFFECT, (void *table, void *effect), (table, effect))
P4_WRAP_VOID(mdlEffectAdvanceAndFlushWithTable, PROF_QEFFECT, (void *table, void *effect), (table, effect))
P4_WRAP_VOID(FldResource_QueueDrawCallbacks, PROF_QFLD, (void *list, void *resource), (list, resource))
P4_WRAP_VOID(FldResource_QueueDrawCallbacksPrimary, PROF_QFLD, (void *list, void *resource), (list, resource))
P4_WRAP_VOID(FldResource_QueueDrawCallbacksSecondary, PROF_QFLD, (void *list, void *resource), (list, resource))
P4_WRAP(void *, PrimAllocQueueNode, PROF_QPRIM, (void), ())
P4_WRAP_VOID(PrimAppendNode, PROF_QPRIM, (void *list, void *node), (list, node))
/* b464: the field's collision. func_00394d70 = RpCollisionWorldForAllIntersections (retail MIPS, reassembled): its
   triangle callback counted (col_tris), FldFrame_RaycastFieldWorlds the three sweeps a moving actor makes a tick,
   FldFrame_RaycastSelectedWorld its floor ray. */
unsigned p4_col_tris, p4_col_queries;
static void *col_cb_real;
static void *col_cb(void *i, void *sector, void *triangle, float distance, void *data)
{
    p4_col_tris++;
    return ((void *(*)(void *, void *, void *, float, void *))col_cb_real)(i, sector, triangle, distance, data);
}
void *__real_func_00394d70(void *world, void *intersection, void *callback, void *data);
void *__wrap_func_00394d70(void *world, void *intersection, void *callback, void *data)
{
    prof_begin(PROF_CWORLD);
    void *saved = col_cb_real;
    col_cb_real = callback;
    p4_col_queries++;
    void *r = __real_func_00394d70(world, intersection, col_cb, data);
    col_cb_real = saved;
    prof_end(PROF_CWORLD);
    return r;
}
/* func_00394e70 = RpAtomicForAllIntersections (reassembled): the field's sphere sweeps go atomic by atomic through it */
unsigned p4_col_atoms, p4_col_atris;
static void *col_acb_real;
static void *col_acb(void *i, void *triangle, float distance, void *data)
{
    p4_col_atris++;
    return ((void *(*)(void *, void *, float, void *))col_acb_real)(i, triangle, distance, data);
}
void *__real_func_00394e70(void *atomic, void *intersection, void *callback, void *data);
void *__wrap_func_00394e70(void *atomic, void *intersection, void *callback, void *data)
{
    prof_begin(PROF_CATOM);
    void *saved = col_acb_real;
    col_acb_real = callback;
    p4_col_atoms++;
    void *r = __real_func_00394e70(atomic, intersection, col_acb, data);
    col_acb_real = saved;
    prof_end(PROF_CATOM);
    return r;
}
P4_WRAP(int, FldFrame_RaycastFieldWorlds, PROF_CWALL, (float *origin, float *vector, float fraction, int field), (origin, vector, fraction, field))
P4_WRAP(unsigned, FldFrame_RaycastSelectedWorld, PROF_CFLOOR, (const void *line, void *hit), (line, hit))
P4_WRAP_VOID(mdlEffectListInvokeEach, PROF_QFX, (int context, void *list), (context, list)) /* b279: the effects a queued model runs */
/* RenderWare animation toolkit called from mdlAdvanceLayer (b141): RtAnimInterpolatorAddAnimTime, SetCurrentTime,
   Blend, SetCurrentAnim and RpHAnimHierarchyUpdateMatrices */
int __real_func_003d5bc0(void *interpolator, float time);
/* b168: AddAnimTime calls the scheme's interpolate callback (per node: slerp of the rotation, lerp of the offset) through
   the interpolator's pointer at +0x44, so it cannot be wrapped by name. For the call the pointer is swapped for a timed
   trampoline: kinterp is the math, kadd minus kinterp the key search and bookkeeping. Seen in PPSSPP: RpHAnim's
   p4r_00415bc0 (slerp + lerp) and the game's mdlKeyFrameInterpolateCopy; both are timed. */
typedef void (*KInterp)(void *out, void *in1, void *in2, float time, void *data);
static KInterp kinterp_now; /* the callback of the AddAnimTime in progress (animation runs on one thread) */
static void kinterp_timed(void *out, void *in1, void *in2, float time, void *data)
{
    prof_begin(PROF_KINTERP);
    kinterp_now(out, in1, in2, time, data);
    prof_end(PROF_KINTERP);
}
KInterp p4_interp_pick(KInterp cb);
int __wrap_func_003d5bc0(void *interpolator, float time)
{
    KInterp *cb = (KInterp *)((char *)interpolator + 0x44), saved = *cb;
    int swap = saved && saved != kinterp_timed;
    if (swap)
        kinterp_now = p4_interp_pick(saved), *cb = kinterp_timed;
    prof_begin(PROF_KADD);
    int r = __real_func_003d5bc0(interpolator, time);
    prof_end(PROF_KADD);
    if (swap)
        *cb = saved;
    return r;
}
int __real_func_003d5e40(void *interpolator, float time);
int __wrap_func_003d5e40(void *interpolator, float time) { prof_begin(PROF_KSET); int r = __real_func_003d5e40(interpolator, time); prof_end(PROF_KSET); return r; }
int __real_func_003d5e90(void *out, void *in1, void *in2, float alpha);
int __wrap_func_003d5e90(void *out, void *in1, void *in2, float alpha) { prof_begin(PROF_KBLEND); int r = __real_func_003d5e90(out, in1, in2, alpha); prof_end(PROF_KBLEND); return r; }
int __real_func_003d5840(void *interpolator, void *animation);
int __wrap_func_003d5840(void *interpolator, void *animation) { prof_begin(PROF_KANIM); int r = __real_func_003d5840(interpolator, animation); prof_end(PROF_KANIM); return r; }
int __real_func_00397c40(void *hierarchy);
unsigned kmat_nodes, kmat_flags_or;
int p4_hanim_dispatch(unsigned *h, int (*original)(void *));
/* b420 (p4_model_census): does a hierarchy's pose change from one update to the next? A hash of its matrices after
   each update, against the last one of the same hierarchy; summed by the model being queued (mc_now). */
static void mc_pose_note(const void *hierarchy)
{
    if (!mc)
        return;
    /* the local pose: the interpolator's frames (36 frame size, 76 first frame), not the world matrices */
    int n = ((const int *)hierarchy)[1];
    const char *interp = ((const char *const *)hierarchy)[8];
    if (!interp || n <= 0 || n > 256)
        return;
    int size = ((const int *)interp)[9];
    if (size <= 0 || size > 256 || size & 3)
        return;
    const unsigned *m = (const unsigned *)(interp + 76);
    unsigned hash = 2166136261u;
    for (int i = 0; i < n * size / 4; i++)
        hash = (hash ^ m[i]) * 16777619u;
    unsigned slot = ((unsigned)hierarchy >> 4) * 2654435761u >> 22; /* 10 bits */
    for (int k = 0; k < 8; k++, slot = (slot + 1) & (MC_POSES - 1))
        if (mc_pose[slot].h == hierarchy || !mc_pose[slot].h) {
            int same = mc_pose[slot].h == hierarchy && mc_pose[slot].hash == hash;
            mc_pose[slot].h = hierarchy, mc_pose[slot].hash = hash;
            mc_pose_upd++, mc_pose_same += same;
            mc_pose_shared += mc_last_key == mc_now && mc_last_hash == hash; /* the same pose as the copy before it */
            mc_last_key = mc_now, mc_last_hash = hash;
            return;
        }
}
/* b545 p4_pose_census (diagnostic): every hierarchy update (RpHAnimHierarchyUpdateMatrices) by who asked for it:
   the model advance (mc_now set: model census on), mdlUpdateDrawState's shadow pose (sec 10), its no-shadow path on
   an undrawn tick (sec 9 while skipping), the rest of mdlUpdateDrawState, other. Per context: calls, those whose
   world matrices came out bit-identical to what they were before the call (nothing to do), and those of a hierarchy
   already updated in the same game tick. */
int p4_pose_census = 0;
static int pc_sec9, pc_sec10, pc_skip;
static unsigned pc_calls[5], pc_same[5], pc_again[5];
enum { PC_SLOTS = 256 };
static struct PcLast { const void *h; unsigned tick; } *pc_last; /* b859: heap at the first census call (.bss room) */
static unsigned pc_hash(const void *hierarchy)
{
    const int *h = hierarchy;
    const unsigned *m = (const unsigned *)h[2];
    int n = h[1];
    unsigned hash = 2166136261u;
    for (int i = 0; m && n > 0 && n <= 256 && i < n * 16; i++)
        hash = (hash ^ m[i]) * 16777619u;
    return hash;
}
static void pose_census_report(unsigned frames)
{
    static const char *const names[5] = { "advance", "shadow pose", "undrawn tick", "draw state other", "other" };
    if (!p4_pose_census)
        return;
    for (int k = 0; k < 5; k++)
        if (pc_calls[k])
            p4_log("pose census %s: %u updates, %u unchanged, %u again in the same tick per %u frames\n", names[k], pc_calls[k], pc_same[k],
                   pc_again[k], frames);
    memset(pc_calls, 0, sizeof pc_calls), memset(pc_same, 0, sizeof pc_same), memset(pc_again, 0, sizeof pc_again);
}
extern unsigned p4_anim_tick;
int __wrap_func_00397c40(void *hierarchy)
{
    kmat_nodes += ((int *)hierarchy)[1];
    kmat_flags_or |= ((unsigned *)hierarchy)[0];
    int ctx = -1;
    unsigned before = 0;
    if (p4_pose_census) {
        ctx = mc_now != ~0u ? 0 : pc_sec10 ? 1 : pc_sec9 && pc_skip ? 2 : pc_sec9 ? 3 : 4;
        before = pc_hash(hierarchy);
        if (!pc_last && !(pc_last = calloc(PC_SLOTS, sizeof *pc_last)))
            p4_pose_census = 0, ctx = -1;
    }
    if (ctx >= 0) {
        unsigned slot = ((unsigned)hierarchy >> 4) * 2654435761u >> 24;
        pc_again[ctx] += pc_last[slot].h == hierarchy && pc_last[slot].tick == p4_anim_tick;
        pc_last[slot].h = hierarchy, pc_last[slot].tick = p4_anim_tick;
    }
    prof_begin(PROF_KMAT);
    int r = p4_hanim_dispatch(hierarchy, __real_func_00397c40);
    prof_end(PROF_KMAT);
    if (ctx >= 0) {
        pc_calls[ctx]++;
        pc_same[ctx] += pc_hash(hierarchy) == before;
    }
    if (mc_now != ~0u)
        mc_pose_note(hierarchy);
    return r;
}
/* b263: RenderWare's frame sync (_rwFrameSyncDirty, called by RwCameraBeginUpdate: every dirty root's whole frame
   tree gets its LTM again) and RwFrameTransform (mdlAdvanceModel moves each model's root frame every tick) */
void __real_p4r_003ed7e0(void);
void __wrap_p4r_003ed7e0(void) { prof_begin(PROF_FSYNC); __real_p4r_003ed7e0(); prof_end(PROF_FSYNC); }
void *__real_func_003e9cb0(void *frame, const void *matrix, int combine);
void *__wrap_func_003e9cb0(void *frame, const void *matrix, int combine) { prof_begin(PROF_FTRANS); void *r = __real_func_003e9cb0(frame, matrix, combine); prof_end(PROF_FTRANS); return r; }
void *__real_func_003e9680(void *frame);
void *__wrap_func_003e9680(void *frame) { prof_begin(PROF_KFRAME); void *r = __real_func_003e9680(frame); prof_end(PROF_KFRAME); return r; }
/* census FIXES hooks in mdlAdvanceModel (b139): id 0..5 = aframe..amotion, 6..8 = ablend, arebase, apose (b141);
   mdlUpdateDrawState (b182): 9 the whole call (dstate, or dskip in a frame frameskip leaves undrawn), 10 dpose,
   11 drestore, 12 dcolor, 13 dvis, 14 dfx, 15 dframe; mdlAdvanceModel again (b269): 16 ascale, 17 ahandle, 18 achild */
int p4_skipping(void);
void p4_sec(int id, int begin)
{
    if (id == 9)
        pc_sec9 = begin, pc_skip = begin && p4_skipping();
    if (id == 10)
        pc_sec10 = begin;
    if (id >= 9 && id <= 15) {
        static int dstate_skip;
        int s = id != 9 ? PROF_DSTATE + id - 8 : (begin ? (dstate_skip = p4_skipping()) : dstate_skip) ? PROF_DSKIP : PROF_DSTATE;
        if (begin)
            prof_begin(s);
        else
            prof_end(s);
        return;
    }
    if (id >= 0 && id < 9) {
        if (begin)
            prof_begin(PROF_AFRAME + id);
        else
            prof_end(PROF_AFRAME + id);
    }
    if (id == 20 || id == 21) { /* b476: amul, atick */
        if (begin)
            prof_begin(id == 20 ? PROF_AMUL : PROF_ATICK);
        else
            prof_end(id == 20 ? PROF_AMUL : PROF_ATICK);
    }
    if (id >= 16 && id <= 19) { /* b279: 19 aadv, mdlAdvanceModel as mdlQueueModelForDraw calls it (inclusive) */
        if (begin)
            prof_begin(PROF_ASCALE + id - 16);
        else
            prof_end(PROF_ASCALE + id - 16);
    }
}
#else
#ifdef P4_LIGHT_PROF
#include <pspdebug.h>
#include "light_sec.h"
#else
#define prof_begin(s) ((void)0)
#define prof_end(s) ((void)0)
#endif
int __real_func_00397c40(void *hierarchy);
int p4_hanim_dispatch(unsigned *h, int (*original)(void *));
int __wrap_func_00397c40(void *hierarchy)
{
    return p4_hanim_dispatch(hierarchy, __real_func_00397c40);
}
#ifndef P4_LIGHT_PROF
unsigned p4_ot_begin(void) { return 0; }
unsigned p4_ot_begin_fn(unsigned fn) { (void)fn; return 0; }
unsigned p4_ot_type; /* b722: the ordering-table node being drawn (list_hunt.h) */
unsigned p4_ot_begin_type(unsigned type) { p4_ot_type = type; return 0; } /* b572 */
void p4_sec(int id, int begin) { (void)id, (void)begin; }
void p4_ot_end(unsigned start, unsigned key) { (void)start, (void)key; }
#define run_task kwlnTaskRunUpdate
#endif
void p4_ot_prim_note(const void *node) { (void)node; } /* b827 */
#endif
/* b176: outside the profiler too; release builds need the tick for the far animation LOD */
unsigned p4_anim_tick; /* b171: one per game tick (task list run), for the bone-update decisions */
void kwlnTaskRunList(void)
{
    p4_anim_tick++;
#ifdef P4_HW_PROFILE
    px_tick_begin(p4_skipping()); /* b844 */
#endif
#ifdef P4_LIGHT_PROF
    ls_tick();
#endif
    prof_begin(PROF_TASKS);
#ifdef P4_HW_PROFILE
    unsigned before = prof_state > 0 ? prof_regs[1 + prof_index[0]] : 0;
#endif
    KwlnTask *node = iGpffffba04;
    while (node) {
        iGpffffba14 = node;
        if (run_task(node)) {
            if (node != iGpffffba14) {
                if ((iGpffffba14->flags & 0xF) != 2)
                    kAssertFail(D_00710568, 0x22F);
                node = iGpffffba14 ? iGpffffba14->listNext : iGpffffba04;
            } else {
                if ((node->flags & 0xF) != 2)
                    kAssertFail(D_00710568, 0x236);
                node = node->listNext;
            }
        } else {
            node = iGpffffba14 ? iGpffffba14->listNext : iGpffffba04->listNext;
        }
    }
#ifdef P4_HW_PROFILE
    if (prof_state > 0)
        task_list_cycles += prof_regs[1 + prof_index[0]] - before, task_lists++;
#endif
    prof_end(PROF_TASKS);
#ifdef P4_HW_PROFILE
    px_tick_end();
    pc_sample_poll(); /* b845 */
#endif
}
#ifdef P4_HW_PROFILE
#define PROF_COUNT(var, n) (var += (n))
#else
#define PROF_COUNT(var, n) ((void)0)
#endif
/* b827: clock-profiler sub-keys inside an ordering-table node: hwot key 0xa0TTSSSS, TT the node type being drawn
   (p4_ot_type), SSSS the part (0x100.. atomic render, 0x200.. 2D draw, 0x300.. queued 2D primitive); printed with the
   skip bit flipped (2.TT.SSSS for a drawn tick). Profiling builds only. */
#ifdef P4_HW_PROFILE
#define P4_SUB_BEGIN() p4_ot_begin()
#define P4_SUB_END(t, sub) p4_ot_end((t), 0xa0000000u | (p4_ot_type & 0xffu) << 16 | (sub))
#else
#define P4_SUB_BEGIN() 0u
#define P4_SUB_END(t, sub) ((void)(t))
#endif
