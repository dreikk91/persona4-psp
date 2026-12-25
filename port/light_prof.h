/* b868 P4_LIGHT_PROF (tools/psp_hw_debug.py --light): a release build (no P4_HW_PROFILE, so no section or per-object
   hooks) that reads the clock and the thread profiler's counters only at the edges of a tick and of the three field
   passes. The log lines have hwperf's / hwtick's form, so the benchmark scripts read them.
     lprof drawn/undrawn: a tick, present to present (the drawn one without the present itself), cycles in thousands
     lprof world: the three passes of a drawn tick together, inclusive (characters and bodies drawn inside them too)
   The counters need PSPLink's profmode t before the start; without it only the clock columns are filled. */
#ifdef P4_LIGHT_PROF
#include <pspdebug.h>
enum { LP_DRAWN, LP_UNDRAWN, LP_WORLD, LP_KINDS, LP_PC = 5 };
typedef struct { unsigned us, c[LP_PC]; } LpRead;
static const volatile unsigned *lp_regs;
static int lp_state; /* 0 not tried, 1 counters, -1 clock only */
static LpRead lp_from, lp_wfrom;
static struct { unsigned n, us; unsigned long long c[LP_PC]; } lp_sum[LP_KINDS];
static unsigned lp_ge_us, lp_present_us, lp_window, lp_cpu_us, lp_sync_at, lp_passes;

static void ft_note(int kind, unsigned us), ft_heap(void), ft_report(void); /* rwsky.c: the hwft histograms */
static inline void lp_read(LpRead *r)
{
    r->us = sceKernelGetSystemTimeLow();
    if (lp_state > 0) { /* cpuck, internal stall, memory stall, i_miss, d_miss: prof.h's p4_prof_index words */
        r->c[0] = lp_regs[2], r->c[1] = lp_regs[3], r->c[2] = lp_regs[4], r->c[3] = lp_regs[13], r->c[4] = lp_regs[14];
    }
}
static unsigned lp_add(int k, const LpRead *a)
{
    LpRead b;
    lp_read(&b);
    lp_sum[k].us += b.us - a->us;
    if (lp_state > 0)
        for (int i = 0; i < LP_PC; i++)
            lp_sum[k].c[i] += b.c[i] - a->c[i];
    return b.us - a->us;
}
static void lp_world_begin(void) { lp_read(&lp_wfrom); }
static void lp_world_end(void) { lp_add(LP_WORLD, &lp_wfrom), lp_passes++; }
static void lp_undrawn(void) /* a tick frameskip left undrawn ends */
{
    if (lp_from.us)
        lp_cpu_us += sceKernelGetSystemTimeLow() - lp_from.us, ft_note(2, lp_add(LP_UNDRAWN, &lp_from)), lp_sum[LP_UNDRAWN].n++;
    lp_read(&lp_from);
}
static void lp_drawn(void) /* the drawn tick's work ends: the present begins */
{
    lp_sync_at = sceKernelGetSystemTimeLow();
    if (lp_from.us)
        lp_cpu_us += lp_sync_at - lp_from.us, ft_note(1, lp_add(LP_DRAWN, &lp_from)), lp_sum[LP_DRAWN].n++;
}
static void lp_synced(void)
{
    unsigned t = sceKernelGetSystemTimeLow();
    lp_ge_us += t - lp_sync_at, lp_sync_at = t;
}
static __attribute__((noinline, cold)) void lp_report(unsigned now)
{
    static const char *const name[LP_KINDS] = { "drawn", "undrawn", "world" };
    unsigned n = lp_sum[LP_DRAWN].n;
    p4_log("hwperf n=%u ms=%u cpu_us=%u ge_wait_us=%u present_us=%u mhz=%d resets=0\n", n, (now - lp_window) / 1000, lp_cpu_us / n,
           lp_ge_us / n, lp_present_us / n, scePowerGetCpuClockFrequencyInt());
    unsigned u = lp_sum[LP_UNDRAWN].n;
    p4_log("hwtick drawn %u us %u undrawn %u us %u\n", n, lp_sum[LP_DRAWN].us / n, u, u ? lp_sum[LP_UNDRAWN].us / u : 0);
    for (int k = 0; k < LP_KINDS; k++) {
        unsigned d = k == LP_UNDRAWN ? u : n;
        if (d)
            p4_log("lprof %s n %u us %u cyc_k %u int_k %u mem_k %u imiss %u dmiss %u passes %u\n", name[k], d, lp_sum[k].us / d,
                   (unsigned)(lp_sum[k].c[0] / d / 1000), (unsigned)(lp_sum[k].c[1] / d / 1000), (unsigned)(lp_sum[k].c[2] / d / 1000),
                   (unsigned)(lp_sum[k].c[3] / d), (unsigned)(lp_sum[k].c[4] / d), k == LP_WORLD ? lp_passes / d : 0);
    }
    ft_report();
    memset(lp_sum, 0, sizeof lp_sum);
    lp_ge_us = lp_present_us = lp_cpu_us = lp_passes = 0;
}
static void lp_presented(void) /* the next tick begins */
{
    unsigned now = sceKernelGetSystemTimeLow();
    lp_present_us += now - lp_sync_at;
    ft_heap();
    if (!lp_state) {
        unsigned a = (unsigned)sceKernelReferThreadProfiler();
        lp_state = a && !(a & 0x80000000u) ? 1 : -1;
        lp_regs = (const volatile unsigned *)a;
        p4_log("lprof thread regs %x: %s\n", a, lp_state > 0 ? "live" : "none, clock only");
        memset(lp_sum, 0, sizeof lp_sum);
        lp_ge_us = lp_present_us = lp_cpu_us = lp_passes = 0, lp_window = now;
    } else if (lp_sum[LP_DRAWN].n >= 128) {
        lp_report(now);
        lp_window = sceKernelGetSystemTimeLow();
    }
    lp_read(&lp_from);
}
#else
#define lp_world_begin() ((void)0)
#define lp_world_end() ((void)0)
#define lp_undrawn() ((void)0)
#define lp_drawn() ((void)0)
#define lp_synced() ((void)0)
#define lp_presented() ((void)0)
#endif
