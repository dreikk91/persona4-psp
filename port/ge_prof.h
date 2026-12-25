/* b711 p4_ge_prof: the GE's own execution time per frame, everything it runs included (prepared static lists, world
   and clump direct CALLs, static packs, hardware skin, MatFX env passes, 2D), next to the CPU's.

   Why it can be exact here: with p4_pipeline 1 and p4_list_double 1 (the defaults) the present first waits until list
   N-1 is shown, then opens the gate for list N (its stall address moves to its end): the GE is idle at that moment and
   list N is all there. So the GE works on N from that release until it reaches N's last word. A SIGNAL (0x0E, mode 2:
   the GE goes on; then END, as sceGuSignal writes it) placed as N's last word before the release calls on_ge_signal,
   which takes the time. p4_exp_ge_time (b80-b482) instead ran the GE dry around each piece (serial, pipeline off) and
   never saw static-list hits; the GE wait of hwperf is the CPU's wait, near zero whenever the CPU is the slower one.

   1: frame totals, one SIGNAL a frame: GE busy (release to its last word), the part of it while the CPU worked on the
      next frame (overlap) and while the CPU waited (GE-bound), the GE idle rest, the CPU's own work. One interrupt a
      frame; the list gains two words.
   2: also by kind of work: a SIGNAL at each change of kind (the profiler's sections in profiling builds: asl/afp/aib
      prepared lists, wpass world direct, geskin, envp, 2d, ptank; clump direct always), so each kind's GE time is the
      time between its signals. Consecutive pieces of one kind share a signal; a signal left with nothing behind it is
      taken back out of the list. Never while a list is being recorded (sl_recording, sk_recording, objects). Costs an
      interrupt per signal on the GE and CPU (a few us each; the log gives the count): read totals from mode 1. Needs
      the default pipeline (gated list); otherwise mode 2 acts as 1. 0: off. */
#if defined(P4_HW_PROFILE) || defined(P4_LIGHT_PROF) /* b884: the light build has mode 1; its sections are not hooked for 2 */
int p4_ge_prof = 0;
#else
#define p4_ge_prof 0
#endif
enum { GC_IMM, GC_LIST, GC_WORLD, GC_CLUMP, GC_SKIN, GC_ENV, GC_2D, GC_PTANK, GC_N };
enum { GE_SIG_END = 0x100 }; /* the label of a frame's last signal */
static void ge_cat_set(int c, int pop);
static int gc_now, gc_stack[8], gc_depth;
static inline void ge_cat_push(int c)
{
    if (p4_ge_prof < 2)
        return;
    if (gc_depth < 8)
        gc_stack[gc_depth] = gc_now;
    gc_depth++;
    if (c != gc_now)
        gc_now = c, ge_cat_set(c, 0);
}
static inline void ge_cat_pop(void)
{
    if (p4_ge_prof < 2 || !gc_depth)
        return;
    int c = --gc_depth < 8 ? gc_stack[gc_depth] : gc_now;
    if (c != gc_now)
        gc_now = c, ge_cat_set(c, 1);
}
static void ge_prof_edge(int section, int begin); /* prof.h's sections, profiling builds */
static void ge_prof_present(unsigned wait_from, int pipe);
static void on_ge_signal(int id);
static unsigned gp_pending; /* a released list whose last signal is still to be read */
