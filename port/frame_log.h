/* b875 (profile and light builds only): one record a presented frame, for events too short for the 128-frame windows
   (the pause before a Persona appears, a skill of a few seconds). Kept in a ring on the heap and printed only on
   request, so nothing is logged while it is measured.
     p4_flog 1 (default) record; 0 hold; 2 (poked) hold and print the ring, "flog" lines, then record again
     p4_flog 3 (poked, light build, b877): the same with each frame's counters, reads and cost rows (light_sec.h) to
       ms0 frames.bin, for tools/frame_costs.py
   A line: seq, start, then us after start: present (CPU done), resumed (wait for the frame before), gate (the GE may
   run this list), gedone, shown; undrawn ticks, full/partial screen copies, KB copied, blur quads read from the front
   buffer / from a copy / small or off-screen ones left alone, and the injected button. */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
enum { FL_N = 1024 };
typedef struct {
    unsigned seq, start, present, resumed, gate, gedone, shown, bytes;
    unsigned char undrawn, copies, rects, front, copied, left;
    unsigned short pad;
#ifdef P4_LIGHT_PROF
    unsigned c[LP_PC], io_us, io_bytes, /* the tick(s) up to the present: cycles, internal, memory, i, d misses; files.c reads */
        rd_us, rd_bytes, main_us, idle_us; /* every sceIoRead of any thread; the main thread's part; the CPU idle */
#endif
} FlRec;
int p4_flog = 1;
static FlRec *fl_ring;
static unsigned fl_at, fl_to;
extern volatile unsigned p4_pad_press, p4_pad_reads;
static inline FlRec *fl_rec(unsigned seq)
{
    static FlRec none;
    FlRec *e = fl_ring ? &fl_ring[seq & (FL_N - 1)] : &none;
    return e->seq == seq ? e : &none;
}
#define FL_NOW(seq_, field_) ((void)(p4_flog == 1 ? (fl_rec(seq_)->field_ = sceKernelGetSystemTimeLow()) : 0))
#define FL_ADD(field_, n_) ((void)(p4_flog == 1 ? (fl_rec(ge_queued + 1)->field_ += (n_)) : 0))
#ifdef P4_LIGHT_PROF
#include "paths.h"
typedef struct { unsigned short cyc, mem, calls; } FlCost; /* 1024 cycles */
static FlCost (*fl_cost)[LS_KEYS];
static LpRead fl_from;
static unsigned fl_io[6];
static unsigned rd_us, rd_bytes, rd_main_us;
static SceUID rd_main;
int __real_sceIoRead(SceUID fd, void *to, SceSize size);
int __wrap_sceIoRead(SceUID fd, void *to, SceSize size)
{
    unsigned t = sceKernelGetSystemTimeLow();
    int n = __real_sceIoRead(fd, to, size);
    t = sceKernelGetSystemTimeLow() - t;
    rd_us += t, rd_bytes += n > 0 ? n : 0;
    if (sceKernelGetThreadId() == rd_main)
        rd_main_us += t;
    return n;
}
static unsigned fl_idle(void)
{
    SceKernelSystemStatus s;
    memset(&s, 0, sizeof s), s.size = sizeof s;
    return sceKernelReferSystemStatus(&s) >= 0 ? s.idleClocks.low : 0;
}
extern unsigned p4_io_us, p4_io_bytes; /* files.c */
static void fl_costs_from(void)
{
    lp_read(&fl_from), fl_io[0] = p4_io_us, fl_io[1] = p4_io_bytes;
    fl_io[2] = rd_us, fl_io[3] = rd_bytes, fl_io[4] = rd_main_us, fl_io[5] = fl_idle(), rd_main = sceKernelGetThreadId();
    if (ls_on)
        memset(ls->sum, 0, sizeof ls->sum);
}
static void fl_costs(void) /* the CPU's work ends, the present begins */
{
    LpRead now;
    lp_read(&now);
    if (p4_flog != 1 || !fl_ring)
        return;
    FlRec *e = fl_rec(ge_queued + 1);
    if (lp_state > 0)
        for (int i = 0; i < LP_PC; i++)
            e->c[i] = now.c[i] - fl_from.c[i];
    e->io_us = p4_io_us - fl_io[0], e->io_bytes = p4_io_bytes - fl_io[1];
    e->rd_us = rd_us - fl_io[2], e->rd_bytes = rd_bytes - fl_io[3], e->main_us = rd_main_us - fl_io[4], e->idle_us = fl_idle() - fl_io[5];
    if (!ls_on || (!fl_cost && !(fl_cost = calloc(FL_N, sizeof *fl_cost))))
        return;
    FlCost *to = fl_cost[(ge_queued + 1) & (FL_N - 1)];
    for (int i = 0; i < LS_KEYS; i++)
        to[i].cyc = (ls->sum[i].cyc + 512) >> 10, to[i].mem = (ls->sum[i].mem + 512) >> 10, to[i].calls = ls->sum[i].calls;
}
static __attribute__((noinline, cold)) void fl_write(void)
{
    char path[P4_PATH_MAX];
    snprintf(path, sizeof path, "%sframes.bin", p4_game_dir);
    SceUID fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    unsigned h[8] = { 0x314C4650, FL_N, sizeof(FlRec), LS_KEYS, fl_cost ? sizeof *fl_cost : 0, p4_lsec, ls ? ls->lost : 0, ge_queued };
    int ok = fd >= 0 && sceIoWrite(fd, h, sizeof h) == sizeof h && sceIoWrite(fd, fl_ring, FL_N * sizeof *fl_ring) == (int)(FL_N * sizeof *fl_ring);
    if (ok && fl_cost)
        ok = sceIoWrite(fd, ls->key, sizeof ls->key) == sizeof ls->key && sceIoWrite(fd, fl_cost, FL_N * sizeof *fl_cost) == (int)(FL_N * sizeof *fl_cost);
    if (fd >= 0)
        sceIoClose(fd);
    p4_log("flog file %s\n", ok ? "written" : "FAILED");
}
#else
#define fl_costs() ((void)0)
#define fl_costs_from() ((void)0)
#endif
static void fl_begin(void) /* the present ends: the frame ge_queued + 1 begins */
{
    unsigned seq = ge_queued + 1;
    if (!fl_ring) {
        if ((fl_ring = malloc(FL_N * sizeof *fl_ring)))
            memset(fl_ring, 0, FL_N * sizeof *fl_ring);
        return;
    }
#ifdef P4_LIGHT_PROF
    if (p4_flog == 3)
        fl_write(), p4_flog = 1;
#endif
    if (p4_flog == 2) {
        if (!fl_to)
            fl_to = seq - 3, fl_at = seq > FL_N ? seq - FL_N + 4 : 1;
        for (int i = 0; i < 4 && (int)(fl_to - fl_at) >= 0; i++, fl_at++) {
            const FlRec *e = &fl_ring[fl_at & (FL_N - 1)];
            if (e->seq == fl_at && e->shown)
                p4_log("flog %u %u %d %d %d %d %d u%u c%u r%u b%u f%u o%u l%u p%x\n", e->seq, e->start, (int)(e->present - e->start),
                       (int)(e->resumed - e->start), (int)(e->gate - e->start), (int)(e->gedone - e->start), (int)(e->shown - e->start),
                       e->undrawn, e->copies, e->rects, e->bytes >> 10, e->front, e->copied, e->left, e->pad);
        }
        if ((int)(fl_to - fl_at) < 0)
            p4_log("flog end\n"), fl_to = 0, p4_flog = 1;
        return;
    }
    if (p4_flog != 1)
        return;
    FlRec *e = &fl_ring[seq & (FL_N - 1)];
    unsigned gate = e->seq == seq ? e->gate : 0; /* the gate opens inside the present, before this */
    memset(e, 0, sizeof *e);
    e->seq = seq, e->gate = gate, e->start = sceKernelGetSystemTimeLow();
    fl_costs_from();
}
static inline void fl_pad(void)
{
    if (p4_pad_reads && p4_flog == 1)
        fl_rec(ge_queued + 1)->pad |= p4_pad_press;
}
static unsigned fb_copies, fb_copy_bytes; /* a hwperf window's totals */
#define FB_COPY(full_, bytes_) (fb_copies++, fb_copy_bytes += (bytes_), FL_ADD(bytes, bytes_), (full_) ? FL_ADD(copies, 1) : FL_ADD(rects, 1))
#else
#define FL_NOW(seq_, field_) ((void)0)
#define FL_ADD(field_, n_) ((void)0)
#define fl_begin() ((void)0)
#define fl_costs() ((void)0)
#define fl_pad() ((void)0)
#define FB_COPY(full_, bytes_) ((void)0)
#endif
