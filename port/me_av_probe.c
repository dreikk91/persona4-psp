/* ME jobs + the game's real SAS audio and movie player (b840 experiment, not part of the game build).
 * Batched MIST jobs (me_mist.h) share one lock with __sceSasCore (audio.c's p4_me_sas_enter/leave):
 *   1. job sweep 1/2/4/6/8 ms a frame at 30 FPS (8 s each), BGM + effects playing
 *   2. 60 s stress, random 1..8 ms a frame
 *   3. the attract movie (P4CTOP2) after the ME work
 *   4. ME eDRAM blocks of our own (sceAudiocodecGetEDRAM on contexts nobody inits or decodes with)
 * After PSPLink reset: ldstart host0:/meav/probe.prx [sweep_seconds] [stress_seconds] [full|nomist|initonly|...|diag|diagorig]
 * Uses ms0:/PSP/GAME/P4/{SOUND,VIDEO}; log ms0:/PSP/GAME/P4/meav.log and stdout. */
#include <pspkernel.h>
#include <psppower.h>
#include <pspdebug.h>
#include <pspaudio.h>
#include <pspaudiocodec.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "audio.h"
#include "video.h"
#include "me_mist.h"
#include "paths.h"
PSP_MODULE_INFO("P4MeAvProbe", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);
PSP_MAIN_THREAD_STACK_SIZE_KB(128);
PSP_HEAP_SIZE_KB(24 * 1024);

extern volatile unsigned p4_audio_blocks, p4_audio_errors, p4_audio_underruns;
extern volatile unsigned video_shown;
volatile unsigned p4_io_epoch; /* main.c in the game: bumped on resume */
static int log_fd = -1;
void p4_log(const char *format, ...) {
    char text[512];
    va_list ap;
    va_start(ap, format);
    vsnprintf(text, sizeof text, format, ap);
    va_end(ap);
    if (log_fd >= 0) sceIoWrite(log_fd, text, strlen(text));
    printf("%s", text);
}
static unsigned now(void) { return sceKernelGetSystemTimeLow(); }

/* ---------- the shared ME lock and audio-side stats ---------- */
static SceUID me_lock = -1;
static volatile unsigned a_calls, a_wait_sum, a_wait_max, a_miss, a_gap_max, a_rest_min, a_last;
void p4_me_sas_enter(void) {
    if (me_lock < 0) return;
    unsigned t = now();
    sceKernelWaitSema(me_lock, 1, 0);
    unsigned w = now() - t;
    a_wait_sum += w;
    if (w > a_wait_max) a_wait_max = w;
}
void p4_me_sas_leave(void) {
    if (me_lock < 0) return;
    int rest = sceAudioOutput2GetRestSample();
    unsigned t = now();
    if (a_calls) {
        if (rest == 0) a_miss++;
        if ((unsigned)rest < a_rest_min) a_rest_min = (unsigned)rest;
        if (t - a_last > a_gap_max) a_gap_max = t - a_last;
    }
    a_last = t;
    a_calls++;
    sceKernelSignalSema(me_lock, 1);
}
static void audio_stats_reset(void) {
    sceKernelWaitSema(me_lock, 1, 0);
    a_calls = a_wait_sum = a_wait_max = a_miss = a_gap_max = 0;
    a_rest_min = 0xffffffffu;
    sceKernelSignalSema(me_lock, 1);
}

/* ---------- job phases ---------- */
static float *jbuf;
static unsigned cpf_x1000; /* ME cycles per float x1000 for the F kernel on 4 KB */
static unsigned units_for_us(unsigned us) {
    unsigned long long u = (unsigned long long)us * 333ULL * 1000ULL / cpf_x1000;
    u &= ~1023ULL;
    return u < 1024 ? 1024 : (unsigned)u;
}
static int me_dead;
/* One locked job; returns wall us of the job (lock wait excluded) or -1. */
static int locked_job(unsigned cmd, unsigned kind, unsigned addr, unsigned n, unsigned total, unsigned *lock_wait) {
    unsigned t0 = now();
    sceKernelWaitSema(me_lock, 1, 0);
    unsigned t1 = now();
    if (lock_wait) *lock_wait = t1 - t0;
    unsigned seq = mm_start(cmd, kind, addr, n, total);
    int rc = mm_wait(seq, 100000, 100);
    unsigned t2 = now();
    if (rc < 0) {
        me_dead = 1; /* keep the lock: SAS must not reach a wedged ME RPC */
        p4_log("MEAV ME job TIMEOUT cmd %u total %u - ME lost, lock kept\n", cmd, total);
        return -1;
    }
    sceKernelSignalSema(me_lock, 1);
    return (int)(t2 - t1);
}
static unsigned rng = 12345;
static int phase(const char *name, unsigned ms_fixed, unsigned seconds) {
    unsigned frames = seconds * 30, lw_sum = 0, lw_max = 0, jw_sum = 0, jw_max = 0, done = 0;
    unsigned long long me_cycles = 0;
    unsigned b0 = p4_audio_blocks, e0 = p4_audio_errors, u0 = p4_audio_underruns, t_begin = now();
    audio_stats_reset();
    for (unsigned f = 0; f < frames; f++) {
        unsigned t_frame = now();
        unsigned ms = ms_fixed;
        if (!ms) { rng = rng * 1103515245u + 12345u; ms = 1 + (rng >> 16) % 8; }
        unsigned lw = 0;
        int jw = locked_job(MM_KERNEL, MM_KIND_F, (unsigned)jbuf, 1024, units_for_us(ms * 1000), &lw);
        if (jw < 0) return -1;
        done++;
        me_cycles += mm_box->result0;
        lw_sum += lw; jw_sum += (unsigned)jw;
        if (lw > lw_max) lw_max = lw;
        if ((unsigned)jw > jw_max) jw_max = (unsigned)jw;
        if (f % 150 == 0) p4_audio_effect(0, (f / 150) % 4, 0, (f / 150) % 10);
        if (!ms_fixed && f % 300 == 299)
            p4_log("MEAV %s %us: audio calls %u miss %u wait max %u us gap max %u us, errors %u underruns %u\n", name, (f + 1) / 30,
                   a_calls, a_miss, a_wait_max, a_gap_max, p4_audio_errors - e0, p4_audio_underruns - u0);
        unsigned spent = now() - t_frame;
        if (spent < 33333) sceKernelDelayThread(33333 - spent);
    }
    unsigned wall = now() - t_begin, calls = a_calls;
    p4_log("MEAV %s: %u jobs | main lock wait avg %u max %u us | job wall avg %u max %u us (ME count avg %u us) | audio calls %u (expected %u) "
           "lock wait avg %u max %u us, misses %u, rest min %u, gap max %u us | blocks +%u errors +%u underruns +%u\n",
           name, done, lw_sum / done, lw_max, jw_sum / done, jw_max, (unsigned)(me_cycles / done / 333ULL), calls, wall / 11610u, calls ? a_wait_sum / calls : 0, a_wait_max,
           a_miss, a_rest_min, a_gap_max, p4_audio_blocks - b0, p4_audio_errors - e0, p4_audio_underruns - u0);
    return 0;
}

/* ---------- diag: ME firmware memory snapshots and clocks ---------- */
#define SNAP_ME 0x100000u  /* 0x88300000..0x883FFFFF, read uncached */
#define SNAP_BOOT 0x1000u  /* 0xBFC00000..0xBFC00FFF */
static int k_copy(unsigned dst, unsigned src, unsigned bytes) {
    volatile unsigned *s = (volatile unsigned *)src;
    unsigned *d = (unsigned *)dst;
    for (unsigned i = 0; i < bytes / 4u; i++) d[i] = s[i];
    return 0;
}
static int k_regs(unsigned dst, unsigned unused) {
    (void)unused;
    unsigned *d = (unsigned *)dst;
    d[0] = MM_HW(0xBC200000u); d[1] = MM_HW(0xBC200004u);
    for (int i = 0; i < 16; i++) d[2 + i] = MM_HW(0xBC100040u + 4u * i);
    return 0;
}
static int k_sc_count(unsigned us, unsigned unused) { /* SC Count ticks over us microseconds */
    (void)unused;
    unsigned c0, c1, t0 = sceKernelGetSystemTimeLow();
    __asm__ volatile("mfc0 %0, $9" : "=r"(c0));
    while (sceKernelGetSystemTimeLow() - t0 < us) {}
    __asm__ volatile("mfc0 %0, $9" : "=r"(c1));
    return (int)(c1 - c0);
}
static void kcall3(void *fn, unsigned a1, unsigned a2, unsigned a3) {
    struct KernelCallArg a;
    memset(&a, 0, sizeof(a));
    a.arg1 = a1; a.arg2 = a2; a.arg3 = a3;
    kuKernelCall((void *)(MM_KSEG0 | (unsigned)fn), &a);
}
static unsigned *snap(const char *name) {
    unsigned *b = (unsigned *)memalign(64, SNAP_ME + SNAP_BOOT);
    if (!b) { p4_log("MEAV snap %s: no memory\n", name); return 0; }
    kcall3((void *)k_copy, (unsigned)b, 0xA8300000u, SNAP_ME);
    kcall3((void *)k_copy, (unsigned)b + SNAP_ME, 0xBFC00000u, SNAP_BOOT);
    return b;
}
static void snap_save(const char *name, unsigned *b) {
    char path[64];
    snprintf(path, sizeof path, "host0:/meav/snap%s.bin", name);
    int fd = sceIoOpen(path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    int w = fd >= 0 ? sceIoWrite(fd, b, SNAP_ME + SNAP_BOOT) : fd;
    if (fd >= 0) sceIoClose(fd);
    p4_log("MEAV snap %s saved %d\n", name, w);
}
static void snap_diff(const char *what, const unsigned *a, const unsigned *b) {
    unsigned me = 0, boot = 0, first = 0xffffffffu, last = 0;
    for (unsigned i = 0; i < SNAP_ME / 4u; i++)
        if (a[i] != b[i]) { me++; if (first == 0xffffffffu) first = i; last = i; }
    for (unsigned i = SNAP_ME / 4u; i < (SNAP_ME + SNAP_BOOT) / 4u; i++) boot += a[i] != b[i];
    p4_log("MEAV diff %s: %u words differ in 0x883xxxxx (first %08x last %08x), %u in 0xbfc00xxx\n", what, me,
           first == 0xffffffffu ? 0 : 0x88300000u + first * 4u, 0x88300000u + last * 4u, boot);
}
static void clocks(const char *tag) {
    unsigned r[18];
    kcall3((void *)k_regs, (unsigned)r, 0, 0);
    struct KernelCallArg a;
    memset(&a, 0, sizeof(a));
    a.arg1 = 10000;
    kuKernelCall((void *)(MM_KSEG0 | (unsigned)k_sc_count), &a);
    p4_log("MEAV clocks %s: cpu %d bus %d | BC200000 %08x BC200004 %08x | SC Count %u per 10 ms\n", tag,
           scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt(), r[0], r[1], a.ret1);
    p4_log("MEAV sysreg 40..7c: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", r[2], r[3], r[4],
           r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15], r[16], r[17]);
}
/* ME Count rate: spin jobs of two lengths, wall from the SC; the slope removes the trigger cost. */
static void me_clock(const char *tag, int locked) {
    unsigned n[2] = { 333000u, locked ? 1665000u : 3330000u }, wall[2], cyc[2];
    for (int i = 0; i < 2; i++) {
        if (locked) sceKernelWaitSema(me_lock, 1, 0);
        unsigned t0 = now();
        unsigned seq = mm_start(MM_SPIN, 0, 0, n[i], 0);
        int rc = mm_wait(seq, 200000, 0);
        wall[i] = now() - t0;
        cyc[i] = mm_box->result0;
        if (locked) sceKernelSignalSema(me_lock, 1);
        if (rc < 0) { p4_log("MEAV ME clock %s TIMEOUT\n", tag); me_dead = 1; return; }
    }
    unsigned dw = wall[1] - wall[0], dc = cyc[1] - cyc[0];
    p4_log("MEAV ME clock %s: %u cycles in %u us, %u cycles in %u us -> %u.%u Count cycles per us (trigger+wait %d us)\n", tag, cyc[0],
           wall[0], cyc[1], wall[1], dw ? dc / dw : 0, dw ? dc * 10u / dw % 10u : 0, (int)wall[0] - (int)(cyc[0] / (dw ? dc / dw : 333u)));
}

/* ---------- movie (as audio_video_probe.c) ---------- */
static unsigned movie_buttons(void) { return video_shown >= 90 ? 0x8u : 0; }
static int movie(void) {
    unsigned before = p4_audio_blocks;
    int suspended = p4_audio_suspend_for_video();
    if (suspended < 0) { p4_audio_resume_after_video(); p4_audio_pause(0); return -3; }
    p4_video_buttons = movie_buttons;
    unsigned t0 = now();
    int r = p4_video_play("ms0:/PSP/GAME/P4/", "P4CTOP2", 0);
    p4_video_buttons = NULL;
    p4_video_shutdown();
    unsigned us = now() - t0;
    if (p4_audio_resume_after_video() < 0) return -4;
    sceKernelDelayThread(2000000);
    p4_log("MEAV movie result=%d frames shown %u in %u ms, audio blocks after resume +%u\n", r, video_shown, us / 1000,
           p4_audio_blocks - before);
    if (p4_audio_blocks == before) return -5;
    return r;
}

/* ---------- ME eDRAM of our own ---------- */
static unsigned long cbufs[4][65] __attribute__((aligned(64)));
static int sc_window_units(unsigned *buf, unsigned seq, unsigned *us) {
    unsigned t0 = now(), off = 0, units = 0, n = 1u << 20;
    while (!mm_done(seq)) {
        mm_kernel(MM_KIND_M, (unsigned)(buf + off), 16384, 1024);
        units += 1024;
        off = (off + 16384) & (n - 1);
    }
    *us = now() - t0;
    return (int)units;
}
static void edram_test(void) {
    int got[4] = { 0, 0, 0, 0 };
    sceKernelWaitSema(me_lock, 1, 0);
    for (int i = 0; i < 4; i++) {
        int type = i == 0 ? PSP_CODEC_AT3PLUS : PSP_CODEC_MP3;
        memset(cbufs[i], 0, sizeof cbufs[i]);
        int r0 = sceAudiocodecCheckNeedMem(cbufs[i], type);
        int r1 = r0 < 0 ? r0 : sceAudiocodecGetEDRAM(cbufs[i], type);
        got[i] = r0 >= 0 && r1 >= 0;
        p4_log("MEAV edram ctx %d type %x: need %08x get %08x addr %08lx size %08lx\n", i, type, (unsigned)r0, (unsigned)r1,
               cbufs[i][3], cbufs[i][4]);
    }
    sceKernelSignalSema(me_lock, 1);
    unsigned *cbuf = (unsigned *)memalign(64, 4u << 20);
    int speed_done = 0;
    for (int i = 0; i < 4 && !me_dead; i++) {
        unsigned a = (unsigned)cbufs[i][3] & 0x1FFFFFFFu, sz = (unsigned)cbufs[i][4];
        if (!got[i] || !a || a >= 0x00200000u || sz < 4096) continue;
        unsigned n = (sz / 4u) & ~63u, ea = MM_KSEG1 | a;
        if (locked_job(MM_FILL, 0, ea, n, 0x5A5A0000u + i, 0) < 0) break;
        if (locked_job(MM_CHECK, 0, ea, n, 0x5A5A0000u + i, 0) < 0) break;
        unsigned bad = mm_box->result1;
        p4_log("MEAV edram ctx %d @%08x: %u words written and read back by the ME, %u wrong\n", i, a, n, bad);
        if (speed_done || bad) continue;
        speed_done = 1;
        /* speed: one word per line, uncached, eDRAM vs DDR (4 KB) */
        unsigned du = MM_KSEG1 | ((unsigned)jbuf & 0x1FFFFFFFu);
        locked_job(MM_RAW, MM_KIND_M, ea, 1024, 65536, 0);
        unsigned c_ed = mm_box->result0;
        locked_job(MM_RAW, MM_KIND_M, du, 1024, 65536, 0);
        unsigned c_dd = mm_box->result0;
        p4_log("MEAV uncached line RMW on the ME: eDRAM %u.%u cycles, DDR %u.%u cycles\n", c_ed * 10 / 65536 / 10, c_ed * 10 / 65536 % 10,
               c_dd * 10 / 65536 / 10, c_dd * 10 / 65536 % 10);
        if (!cbuf) continue;
        /* SC streaming DDR while the ME hammers eDRAM, and while it hammers DDR (uncached, ~4 ms each) */
        /* ~4 ms of ME work each: lines = 4,000,000 ns / ns a line, whole passes of 64 lines */
        unsigned us = 0, ns_ed = c_ed / 65536u * 1000u / 333u + 1u, ns_dd = c_dd / 65536u * 1000u / 333u + 1u;
        unsigned lines_ed = (4000000u / ns_ed + 63u) & ~63u, lines_dd = (4000000u / ns_dd + 63u) & ~63u;
        unsigned t0 = now();
        mm_kernel(MM_KIND_M, (unsigned)cbuf, 1u << 20, 65536);
        unsigned alone = now() - t0;
        sceKernelWaitSema(me_lock, 1, 0);
        unsigned seq = mm_start(MM_RAW, MM_KIND_M, ea, 1024, lines_ed);
        int u1 = sc_window_units(cbuf, seq, &us);
        unsigned us1 = us;
        seq = mm_start(MM_RAW, MM_KIND_M, du, 1024, lines_dd);
        int u2 = sc_window_units(cbuf, seq, &us);
        sceKernelSignalSema(me_lock, 1);
        p4_log("MEAV SC DDR stream ns/line: alone %u | ME on eDRAM %u | ME on DDR %u\n", alone * 1000u / 65536u,
               u1 ? us1 * 1000u / (unsigned)u1 : 0, u2 ? us * 1000u / (unsigned)u2 : 0);
    }
    free(cbuf);
    if (me_dead) return;
    sceKernelWaitSema(me_lock, 1, 0);
    /* capacity: more MP3 contexts until the firmware says no, then give them all back */
    static unsigned long more[64][65] __attribute__((aligned(64)));
    unsigned k = 0, bytes = 0, lo = 0xffffffffu, hi = 0, last = 0;
    for (; k < 64; k++) {
        memset(more[k], 0, sizeof more[k]);
        int r0 = sceAudiocodecCheckNeedMem(more[k], PSP_CODEC_MP3);
        int r1 = r0 < 0 ? r0 : sceAudiocodecGetEDRAM(more[k], PSP_CODEC_MP3);
        if (r0 < 0 || r1 < 0 || !more[k][3]) { last = (unsigned)(r0 < 0 ? r0 : r1); break; }
        unsigned a = (unsigned)more[k][3] & 0x1FFFFFFFu;
        bytes += (unsigned)more[k][4];
        if (a < lo) lo = a;
        if (a + (unsigned)more[k][4] > hi) hi = a + (unsigned)more[k][4];
    }
    p4_log("MEAV edram capacity: %u more MP3 blocks (%u bytes, %08x..%08x), stopped with %08x\n", k, bytes, k ? lo : 0, hi, last);
    for (unsigned j = 0; j < k; j++) sceAudiocodecReleaseEDRAM(more[j]);
    for (int i = 0; i < 4; i++)
        if (got[i]) p4_log("MEAV edram ctx %d release %08x\n", i, (unsigned)sceAudiocodecReleaseEDRAM(cbufs[i]));
    sceKernelSignalSema(me_lock, 1);
}

/* diag [orig]: boot words, firmware memory before/after the MIST reset and injection, ME/SC clocks with and without
   audio, a 4 ms job phase, the eDRAM test, then the movie and memory after it. Snapshots go to host0:/meav/. */
static int run_diag(int orig) {
    clocks("start");
    mm_init_flags = 3; /* read the boot words, no reset, no injection */
    int r = mm_init();
    p4_log("MEAV boot words before init: 060 %08x 064 %08x 068 %08x 704 %08x 71c %08x\n", mm_boot_words[0], mm_boot_words[1],
           mm_boot_words[2], mm_boot_words[3], mm_boot_words[4]);
    if (r < 0) { p4_log("MEAV mm_init %d\n", r); return r; }
    unsigned *A = snap("A");
    mm_init_flags = orig ? 8 : 0;
    p4_log("MEAV diag: ME reset with %s boot code\n", orig ? "the firmware's" : "MIST's");
    sceKernelDelayThread(300000);
    mm_kcall((void *)mm_k_init, 0, 0);
    sceKernelDelayThread(100000);
    unsigned *B = snap("B");
    p4_log("MEAV diag: reset done, injecting\n");
    sceKernelDelayThread(300000);
    mm_kcall((void *)mm_k_inject, MM_SYSCALL_INDEX, MM_KSEG0 | (unsigned)mm_task);
    unsigned *C = snap("C");
    if (A && B && C) { snap_diff("A->B (reset)", A, B); snap_diff("B->C (inject)", B, C); }
    jbuf = (float *)memalign(64, 4096);
    for (int i = 0; i < 1024; i++) jbuf[i] = 0.5f;
    sceKernelDcacheWritebackInvalidateAll();
    unsigned seq = mm_start(MM_KERNEL, MM_KIND_F, (unsigned)jbuf, 1024, 65536);
    if (mm_wait(seq, 500000, 0) < 0) { p4_log("MEAV calibration TIMEOUT - ME does not answer\n"); me_dead = 1; return -9; }
    cpf_x1000 = (unsigned)((unsigned long long)mm_box->result0 * 1000ULL / 65536ULL);
    p4_log("MEAV ME F kernel %u.%03u cycles a float\n", cpf_x1000 / 1000, cpf_x1000 % 1000);
    me_clock("no audio", 0);
    clocks("after MIST");
    if (A) snap_save("A", A);
    if (B) snap_save("B", B);
    if (C) snap_save("C", C);
    free(B);
    me_lock = sceKernelCreateSema("p4_me", 0, 1, 1, 0);
    if ((r = p4_audio_init()) < 0) { p4_log("MEAV audio init %d\n", r); return r; }
    if (!p4_audio_play_path(0, "BGM/01.ADX")) return -2;
    sceKernelDelayThread(1000000);
    clocks("audio");
    me_clock("audio", 1);
    if (phase("job 4 ms", 4, 4) < 0) return -6;
    edram_test();
    if (me_dead) return -10;
    me_clock("after eDRAM", 1);
    unsigned *D = snap("D");
    if (C && D) snap_diff("C->D (audio + jobs + eDRAM)", C, D);
    int rm = movie();
    unsigned *E = snap("E");
    if (D && E) snap_diff("D->E (movie)", D, E);
    if (D) snap_save("D", D);
    if (E) snap_save("E", E);
    free(A); free(C); free(D); free(E);
    return rm;
}

/* unlock: does the ME memory-protection unlock (me_mist_probe's unlock_all) break the movie or slow the jobs?
   Unlock, 4 ms jobs, movie; put the registers back, 4 ms jobs, movie again. */
static unsigned me_regs_buf[18] __attribute__((aligned(64)));
static void me_regs(const char *tag, unsigned kind, unsigned *keep) {
    if (keep && kind == 2) memcpy(me_regs_buf, keep, sizeof me_regs_buf);
    sceKernelDcacheWritebackInvalidateRange(me_regs_buf, sizeof me_regs_buf);
    if (me_lock >= 0) sceKernelWaitSema(me_lock, 1, 0);
    unsigned seq = mm_start(MM_REGS, kind, (unsigned)me_regs_buf, 0, 0);
    int rc = mm_wait(seq, 200000, 0);
    if (me_lock >= 0) sceKernelSignalSema(me_lock, 1);
    sceKernelDcacheInvalidateRange(me_regs_buf, sizeof me_regs_buf);
    if (rc < 0) { p4_log("MEAV ME regs %s TIMEOUT\n", tag); me_dead = 1; return; }
    if (keep && kind == 0) memcpy(keep, me_regs_buf, sizeof me_regs_buf);
    unsigned *r = me_regs_buf;
    p4_log("MEAV ME regs %s: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x | %08x %08x %08x %08x %08x %08x\n", tag, r[0], r[1],
           r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15], r[16], r[17]);
}
static int run_unlock(void) {
    unsigned keep[18];
    int r = mm_init();
    if (r < 0) { p4_log("MEAV mm_init %d\n", r); return r; }
    jbuf = (float *)memalign(64, 4096);
    for (int i = 0; i < 1024; i++) jbuf[i] = 0.5f;
    sceKernelDcacheWritebackInvalidateAll();
    unsigned seq = mm_start(MM_KERNEL, MM_KIND_F, (unsigned)jbuf, 1024, 65536);
    if (mm_wait(seq, 500000, 0) < 0) { p4_log("MEAV calibration TIMEOUT\n"); me_dead = 1; return -9; }
    cpf_x1000 = (unsigned)((unsigned long long)mm_box->result0 * 1000ULL / 65536ULL);
    me_regs("as booted", 0, keep);
    me_regs("unlocked", 1, 0);
    if (me_dead) return -9;
    me_clock("unlocked", 0);
    me_lock = sceKernelCreateSema("p4_me", 0, 1, 1, 0);
    if ((r = p4_audio_init()) < 0) { p4_log("MEAV audio init %d\n", r); return r; }
    if (!p4_audio_play_path(0, "BGM/01.ADX")) return -2;
    sceKernelDelayThread(1000000);
    if (phase("unlocked job 4 ms", 4, 4) < 0) return -6;
    int rm1 = movie();
    p4_log("MEAV unlocked movie %d\n", rm1);
    if (!p4_audio_play_path(0, "BGM/01.ADX")) return -2;
    sceKernelDelayThread(500000);
    me_regs("restored", 2, keep);
    if (me_dead) return -9;
    if (phase("restored job 4 ms", 4, 4) < 0) return -6;
    int rm2 = movie();
    p4_log("MEAV restored movie %d\n", rm2);
    return rm1 < 0 ? rm1 : rm2;
}

int main(int argc, char **argv) {
    unsigned sweep = argc > 1 ? (unsigned)atoi(argv[1]) : 8, stress = argc > 2 ? (unsigned)atoi(argv[2]) : 60;
    /* argv[3]: full (default) | initonly (MIST init, no jobs, then the movie) | nomist (no MIST at all: control) */
    const char *mode = argc > 3 ? argv[3] : "full";
    int nomist = !strcmp(mode, "nomist"), initonly = !strcmp(mode, "initonly") || !strcmp(mode, "resetonly") || !strcmp(mode, "injectonly") || !strcmp(mode, "resetsame");
    if (!strcmp(mode, "resetonly")) mm_init_flags = 2;
    if (!strcmp(mode, "injectonly")) mm_init_flags = 1;
    if (!strcmp(mode, "resetsame")) mm_init_flags = 4;
    scePowerSetClockFrequency(333, 333, 166);
    log_fd = sceIoOpen("ms0:/PSP/GAME/P4/meav.log", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    p4_log("MEAV start clock=%d sweep=%us stress=%us mode=%s\n", scePowerGetCpuClockFrequencyInt(), sweep, stress, mode);
    p4_paths_init(NULL, "ms0:/PSP/GAME/P4"); /* SOUND/ and VIDEO/ of the installed game */
    int r = 0, rm;
    if (!strcmp(mode, "diag") || !strcmp(mode, "diagorig")) { r = run_diag(!strcmp(mode, "diagorig")); goto done; }
    if (!strcmp(mode, "unlock")) { r = run_unlock(); goto done; }
    if (nomist) {
        me_dead = 1; /* nothing of ours on the ME; skips the lock and the eDRAM test */
        if ((r = p4_audio_init()) < 0 || !p4_audio_play_path(0, "BGM/01.ADX")) { p4_log("MEAV audio init %d\n", r); goto done0; }
        sceKernelDelayThread(3000000);
        r = movie();
        goto done0;
    }
    r = mm_init();
    p4_log("MEAV boot words before init: 060 %08x 064 %08x 068 %08x 704 %08x 71c %08x (flags %u)\n", mm_boot_words[0],
           mm_boot_words[1], mm_boot_words[2], mm_boot_words[3], mm_boot_words[4], mm_init_flags);
    if (r < 0) { p4_log("MEAV mm_init %d\n", r); goto done; }
    jbuf = (float *)memalign(64, 4096);
    for (int i = 0; i < 1024; i++) jbuf[i] = 0.5f;
    sceKernelDcacheWritebackInvalidateAll();
    if (mm_init_flags & 2) { cpf_x1000 = 18000; goto calibrated; } /* nothing injected: no job can run */
    /* calibrate before SAS exists (no lock needed yet) */
    unsigned seq = mm_start(MM_KERNEL, MM_KIND_F, (unsigned)jbuf, 1024, 65536);
    if (mm_wait(seq, 500000, 0) < 0) { p4_log("MEAV calibration TIMEOUT\n"); goto done; }
    cpf_x1000 = (unsigned)((unsigned long long)mm_box->result0 * 1000ULL / 65536ULL);
    p4_log("MEAV ME F kernel %u.%03u cycles a float; 1 ms = %u floats\n", cpf_x1000 / 1000, cpf_x1000 % 1000, units_for_us(1000));
calibrated:
    me_lock = sceKernelCreateSema("p4_me", 0, 1, 1, 0);
    if ((r = p4_audio_init()) < 0) { p4_log("MEAV audio init %d\n", r); goto done; }
    if (!p4_audio_play_path(0, "BGM/01.ADX")) { r = -2; goto done; }
    sceKernelDelayThread(1000000);
    static const unsigned sizes[5] = { 1, 2, 4, 6, 8 };
    char name[32];
    if (initonly) sweep = stress = 0;
    for (int i = 0; i < 5 && sweep; i++) {
        snprintf(name, sizeof name, "job %u ms", sizes[i]);
        if (phase(name, sizes[i], sweep) < 0) { r = -6; goto done; }
    }
    if (stress && phase("stress 1..8 ms", 0, stress) < 0) { r = -7; goto done; }
    rm = movie(); /* a failed movie does not stop the eDRAM test */
    if (initonly) { r = rm; goto done; }
    if (!p4_audio_play_path(0, "BGM/01.ADX")) { r = -2; goto done; }
    sceKernelDelayThread(500000);
    edram_test();
    if (!me_dead && phase("after eDRAM 4 ms", 4, 4) < 0) r = -8;
    if (rm < 0 && r >= 0) r = rm;
done:
    if (!me_dead) { p4_audio_shutdown(); p4_video_shutdown(); }
    if (0) {
done0:
        p4_audio_shutdown();
        p4_video_shutdown();
    }
    p4_log("MEAV DONE result=%d me_dead=%d\n", r, me_dead);
    if (log_fd >= 0) sceIoClose(log_fd);
    sceKernelExitDeleteThread(r);
    return r;
}
