/* me_mist.h: run small self-contained jobs on the Media Engine through MIST (b840+ experiments).
 *
 * MIST (Media Engine Injected Syscall using Transfer): our handler is written into the ME firmware's syscall
 * table (index 13) by DMACplus, then triggered like a firmware RPC (params at 0xBFC00600, soft interrupt
 * 0xBC100044). Register sequence, witness words and handler return adapted from mcidclan's MIT-licensed
 * psp-media-engine-mist (Copyright (c) 2026 mcidclan). Needs KUBridge (ARK/PRO/ME CFW): kuKernelCall.
 *
 * Probe results (port/me_mist_probe.c, PSP 11g at 333 MHz): one trigger costs ~126 us of SC time (the kernel
 * call); in-cache math on the ME does not slow the SC at all; DDR streaming on both shares the bus.
 * On 6.xx __sceSasCore itself is an ME RPC (SceMediaEngineRpc): a MIST trigger bypasses the firmware's RPC
 * mutex, so every job must hold the same lock as the SAS call (p4_me_sas_enter/leave in audio.c), and must
 * be short enough for the audio grain (11.6 ms).
 *
 * The ME runs code from main RAM: everything it calls must be in the pragma block below (no libc, no
 * syscalls, no VFPU, no soft-float helpers). Check with psp-objdump that mm_task only calls mm_* code.
 */
#ifndef P4_ME_MIST_H
#define P4_ME_MIST_H
#include <pspkernel.h>
#include <string.h>

#define MM_HW(a) (*((volatile unsigned int *)(a)))
#define MM_KSEG0 0x80000000U
#define MM_KSEG1 0xA0000000U
#define MM_USER_UNCACHED 0x40000000U

#define MM_WITNESS_ADDR 0x88300018U
#define MM_WITNESS_T2 0x279c637cU /* slim and later */
#define MM_WITNESS_OG 0x279c1d44U /* PSP-1000 */
#define MM_SYSCALL_TBL_T2 0x003ce870U
#define MM_SYSCALL_TBL_OG 0x0018a210U
#define MM_HANDLER_RETURN 0x883004c0U
#define MM_SYSCALL_INDEX 13U
#define MM_PARAMS 0xbfc00600U
#define MM_STATUS 0xbfc00700U

struct KernelCallArg {
    unsigned int arg1, arg2, arg3, arg4, arg5, arg6;
    unsigned int arg7, arg8, arg9, arg10, arg11, arg12;
    unsigned int ret1, ret2;
};
extern int kuKernelCall(void *func_addr, struct KernelCallArg *args);

enum MmCmd {
    MM_NOP = 0,
    MM_KERNEL = 1, /* bench kernel on a cached view of addr: invalidate before, write back after */
    MM_RAW = 2,    /* bench kernel on addr as given (KSEG1 = uncached), no cache operations */
    MM_FILL = 3,   /* addr as given: word i = pattern(i, total) for n words */
    MM_CHECK = 4,  /* addr as given: count words != pattern(i, total) -> result1 */
    MM_SPIN = 5,   /* spin until n Count cycles passed (no memory traffic) -> result0 = cycles */
    MM_REGS = 6,   /* ME's 0xBC000000..0xBC000044 (18 words) via addr (uncached): kind 0 read, 1 write -1, 2 write from addr */
    MM_CALL = 7    /* call addr(box) on the ME: a job function of the caller's (same rules as mm_task) */
};
#define MM_KIND_F 0U /* x = x*0.999+0.001 over n floats; units = floats */
#define MM_KIND_M 1U /* +1 on one word per 64-byte line over n words; units = lines */

typedef struct __attribute__((aligned(64))) {
    volatile unsigned int seq, done_seq, cmd, kind, addr, n, total;
    volatile unsigned int result0; /* ME Count cycles of the kernel */
    volatile unsigned int result1;
    volatile unsigned int pad[7];
} MmBox;
static MmBox mm_box_storage __attribute__((aligned(64)));
static volatile MmBox *mm_box;
static unsigned int mm_syscall_table;

/* ---------- ME side ---------- */
#pragma GCC push_options
#pragma GCC optimize("no-tree-loop-distribute-patterns", "no-jump-tables")
static inline void mm_sync(void) { __asm__ volatile("sync" ::: "memory"); }
static void mm_dcache_inv(unsigned int addr, unsigned int size) {
    unsigned int p = addr & ~63U, end = (addr + size + 63U) & ~63U;
    mm_sync();
    for (; p < end; p += 64) __asm__ volatile("cache 0x19, 0(%0)" :: "r"(p) : "memory");
    mm_sync();
}
static void mm_dcache_wb(unsigned int addr, unsigned int size) {
    unsigned int p = addr & ~63U, end = (addr + size + 63U) & ~63U;
    mm_sync();
    for (; p < end; p += 64) __asm__ volatile("cache 0x1a, 0(%0)" :: "r"(p) : "memory");
    mm_sync();
}
static inline unsigned int mm_count(void) {
    unsigned int c;
    __asm__ volatile("mfc0 %0, $9" : "=r"(c));
    return c;
}
/* Also run by the SC for comparisons. */
static void __attribute__((noinline)) mm_kernel(unsigned int kind, unsigned int addr, unsigned int n, unsigned int total) {
    if (kind == MM_KIND_F) {
        float *p = (float *)addr;
        for (unsigned int done = 0; done < total; done += n)
            for (unsigned int i = 0; i < n; i++) p[i] = p[i] * 0.999f + 0.001f;
    } else {
        volatile unsigned int *p = (volatile unsigned int *)addr;
        unsigned int lines = n / 16U;
        for (unsigned int done = 0; done < total; done += lines)
            for (unsigned int i = 0; i < n; i += 64U) {
                p[i] += 1U; p[i + 16] += 1U; p[i + 32] += 1U; p[i + 48] += 1U;
            }
    }
}
static inline unsigned int mm_pattern(unsigned int i, unsigned int seed) { return (i * 0x9E3779B1U) ^ seed; }
static void __attribute__((noreturn)) mm_finish(void) {
    __asm__ volatile(".set push\n.set noreorder\n.set volatile\n.set noat\n"
                     "li $t0, 0xbfc00700\n"
                     "li $t1, -567\n"
                     "jr %0\n"
                     "sw $t1, 0($t0)\n"
                     ".set pop\n" :: "r"(MM_HANDLER_RETURN) : "$t0", "$t1", "memory");
    __builtin_unreachable();
}
static int mm_task(int index, void *param) {
    (void)index;
    volatile MmBox *b = (volatile MmBox *)(MM_KSEG1 | ((unsigned int)param & 0x1FFFFFFFU));
    unsigned int cmd = b->cmd, kind = b->kind, n = b->n, total = b->total, addr = b->addr;
    if (cmd == MM_KERNEL || cmd == MM_RAW) {
        if (cmd == MM_KERNEL) addr = MM_KSEG0 | (addr & 0x1FFFFFFFU), mm_dcache_inv(addr, n * 4U);
        __asm__ volatile("mtc0 $zero, $9");
        unsigned int c0 = mm_count();
        mm_kernel(kind, addr, n, total);
        b->result0 = mm_count() - c0;
        if (cmd == MM_KERNEL) mm_dcache_wb(addr, n * 4U);
    } else if (cmd == MM_SPIN) {
        unsigned int c0 = mm_count(), c;
        do c = mm_count() - c0; while (c < n);
        b->result0 = c;
    } else if (cmd == MM_CALL) {
        ((void (*)(volatile MmBox *))(MM_KSEG0 | (addr & 0x1FFFFFFFU)))(b);
    } else if (cmd == MM_REGS) {
        volatile unsigned int *buf = (volatile unsigned int *)(MM_KSEG1 | (addr & 0x1FFFFFFFU));
        for (unsigned int i = 0; i < 18U; i++) {
            if (kind == 1U) MM_HW(0xBC000000U + i * 4U) = 0xffffffffU;
            else if (kind == 2U) MM_HW(0xBC000000U + i * 4U) = buf[i];
            mm_sync();
            buf[i] = MM_HW(0xBC000000U + i * 4U);
        }
    } else if (cmd == MM_FILL) {
        volatile unsigned int *p = (volatile unsigned int *)addr;
        for (unsigned int i = 0; i < n; i++) p[i] = mm_pattern(i, total);
        mm_sync();
    } else if (cmd == MM_CHECK) {
        volatile unsigned int *p = (volatile unsigned int *)addr;
        unsigned int bad = 0;
        for (unsigned int i = 0; i < n; i++) bad += p[i] != mm_pattern(i, total);
        b->result1 = bad;
    }
    mm_sync();
    b->done_seq = b->seq;
    mm_sync();
    mm_finish();
}
#pragma GCC pop_options

/* ---------- kernel mode (kuKernelCall) ---------- */
static unsigned int mm_init_flags; /* test only: 1 skip the ME reset, 2 skip the injection, 4 reset with the boot words as found,
                                      8 MIST's 704/71c but the firmware's 060..068 */
static unsigned int mm_boot_words[5]; /* 0xbfc00060/64/68/704/71c before mm_k_init */
static int mm_k_init(void) {
    unsigned int w = MM_HW(MM_WITNESS_ADDR);
    if (w == MM_WITNESS_T2) mm_syscall_table = MM_SYSCALL_TBL_T2;
    else if (w == MM_WITNESS_OG) mm_syscall_table = MM_SYSCALL_TBL_OG;
    else return -1;
    mm_boot_words[0] = MM_HW(0xbfc00060U); mm_boot_words[1] = MM_HW(0xbfc00064U); mm_boot_words[2] = MM_HW(0xbfc00068U);
    mm_boot_words[3] = MM_HW(0xbfc00704U); mm_boot_words[4] = MM_HW(0xbfc0071cU);
    if (mm_init_flags & 1) return 0;
    int intr = sceKernelCpuSuspendIntr();
    if (!(mm_init_flags & 4)) {
        MM_HW(0xbfc0071cU) = 0x71e6cU;
        MM_HW(0xbfc00704U) = 0x1fU;
        mm_sync();
        if (!(mm_init_flags & 8)) { /* 8: keep the firmware's boot code words, MIST's 704/71c only */
            MM_HW(0xbfc00060U) = 0x20090003U;
            MM_HW(0xbfc00064U) = 0x3c048840U;
            MM_HW(0xbfc00068U) = 0U;
        }
    }
    mm_sync();
    unsigned int reset = MM_HW(0xbc10004cU); /* read-modify-write: keep the USB bit (PSPLink) */
    MM_HW(0xbc10004cU) = reset | 0x34U;
    mm_sync();
    MM_HW(0xbc10004cU) = reset & ~0x34U;
    mm_sync();
    sceKernelCpuResumeIntrWithSync(intr);
    return 0;
}
static int mm_k_boot_word(void) { return (int)MM_HW(0xbfc00060U); }
static int mm_k_peek(unsigned int addr) { return (int)MM_HW(addr); } /* kernel-only words: 0xbfc00600.., 0xbc100044 */
static unsigned int mm_dma_word[16] __attribute__((aligned(64)));
static int mm_k_inject(unsigned int index, unsigned int handler) {
    unsigned int dst = mm_syscall_table + index * 4U;
    mm_dma_word[0] = handler;
    sceKernelDcacheWritebackRange(mm_dma_word, 64);
    int state = sceKernelSuspendDispatchThread();
    int intr = sceKernelCpuSuspendIntr();
    MM_HW(0xBC800190U) = 0; MM_HW(0xBC8001b0U) = 0; MM_HW(0xBC8001d0U) = 0;
    mm_sync();
    MM_HW(0xBC800180U) = (unsigned int)mm_dma_word;
    MM_HW(0xBC800184U) = dst;
    MM_HW(0xBC800188U) = 0;
    MM_HW(0xBC80018cU) = (1U << 31) | (1U << 25) | (2U << 21) | (2U << 18) | (1U << 15) | (1U << 12) | 1U;
    MM_HW(0xBC800190U) = 1U;
    mm_sync();
    while (MM_HW(0xBC800190U) || MM_HW(0xBC8001b0U) || MM_HW(0xBC8001d0U)) __asm__ volatile("nop;nop;nop;nop;sync" ::: "memory");
    MM_HW(0xBC800010U) = 0xffffffffU;
    MM_HW(0xBC800008U) = 0xffffffffU;
    mm_sync();
    sceKernelCpuResumeIntrWithSync(intr);
    sceKernelResumeDispatchThread(state);
    return 0;
}
static int mm_k_trigger(unsigned int index, unsigned int param) {
    volatile unsigned int *p = (volatile unsigned int *)MM_PARAMS;
    p[0] = index; p[1] = 0; p[2] = index; p[3] = param; p[4] = 0x00C0FFEEU;
    p[5] = 0; p[6] = 0; p[7] = 0; p[8] = 0; p[9] = 0;
    MM_HW(MM_STATUS) = 0;
    mm_sync();
    MM_HW(MM_PARAMS) = index;
    mm_sync();
    MM_HW(0xbd000004U) = 5U; /* DDR flush */
    while (MM_HW(0xbd000004U) != 0U) __asm__ volatile("nop;nop;nop;nop" ::: "memory");
    mm_sync();
    MM_HW(0xbc100044U) = 1U; /* soft interrupt to the ME */
    mm_sync();
    return 0;
}
static int mm_kcall(void *fn, unsigned int a1, unsigned int a2) {
    struct KernelCallArg a;
    memset(&a, 0, sizeof(a));
    a.arg1 = a1;
    a.arg2 = a2;
    kuKernelCall((void *)(MM_KSEG0 | (unsigned int)fn), &a);
    return (int)a.ret1;
}

/* ---------- SC API ---------- */
/* 0 ok; -1 no KUBridge (resolved stubs are 'jr ra; syscall', unresolved keep 'nop'); -2 unknown ME image. */
static int mm_init(void) {
    if (((volatile unsigned int *)(void *)kuKernelCall)[1] == 0) return -1;
    mm_box = (volatile MmBox *)(MM_USER_UNCACHED | (unsigned int)&mm_box_storage);
    memset(&mm_box_storage, 0, sizeof(mm_box_storage));
    sceKernelDcacheWritebackInvalidateRange(&mm_box_storage, sizeof(mm_box_storage));
    if (mm_kcall((void *)mm_k_init, 0, 0) < 0) return -2;
    if (!(mm_init_flags & 2)) mm_kcall((void *)mm_k_inject, MM_SYSCALL_INDEX, MM_KSEG0 | (unsigned int)mm_task);
    return 0;
}
/* Caller holds the ME lock (shared with the SAS call) until the job is done. */
static unsigned int mm_start(unsigned int cmd, unsigned int kind, unsigned int addr, unsigned int n, unsigned int total) {
    unsigned int seq = mm_box->seq + 1U;
    mm_box->cmd = cmd; mm_box->kind = kind; mm_box->addr = addr; mm_box->n = n; mm_box->total = total;
    mm_box->result0 = 0; mm_box->result1 = 0;
    mm_sync();
    mm_box->seq = seq;
    mm_sync();
    mm_kcall((void *)mm_k_trigger, MM_SYSCALL_INDEX, (unsigned int)&mm_box_storage);
    return seq;
}
static inline int mm_done(unsigned int seq) { return mm_box->done_seq == seq; }
static int mm_wait(unsigned int seq, unsigned int timeout_us, unsigned int poll_us) {
    unsigned int t0 = sceKernelGetSystemTimeLow();
    while (!mm_done(seq)) {
        if (sceKernelGetSystemTimeLow() - t0 > timeout_us) return -1;
        if (poll_us) sceKernelDelayThread(poll_us);
    }
    return 0;
}
#endif
