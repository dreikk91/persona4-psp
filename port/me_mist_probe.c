/* Standalone hardware probe: PSP CPU Scratchpad (16 KB) + Media Engine MIST +
 * ME RAM window (>= 0x09000000) + ME eDRAM + sceSasCore (512-sample grain) coexistence.
 *
 * Does not touch Persona 4 game code. Build with tools/psp_me_mist_probe.py.
 * Run on a real PSP (333 MHz, ARK/CFW with KUBridge) via PSPLink or XMB EBOOT.
 * Logs to ms0:/PSP/GAME/P4MIST/mist.log and stdout (PSPLink).
 *
 * MIST (Media Engine Injected Syscall using Transfer) registers, witness words,
 * DMACplus sequence, and unlock macros are adapted from mcidclan's MIT-licensed
 * psp-media-engine-mist and psp-media-engine-custom-core (Copyright (c) 2026 mcidclan).
 */
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <psppower.h>
#include <pspsdk.h>
#include <pspsascore.h>
#include <pspaudio.h>
#include <psputility.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <malloc.h>
#include <pspaudiocodec.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("P4MIST", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-4096);
PSP_HEAP_THRESHOLD_SIZE_KB(4096);

#define LOG_PATH "ms0:/PSP/GAME/P4MIST/mist.log"
#define hw(addr) (*((volatile unsigned int *)(addr)))
#define CACHED_KERNEL_MASK   0x80000000U
#define UNCACHED_USER_MASK   0x40000000U
#define UNCACHED_KERNEL_MASK 0xA0000000U

#define SCRATCHPAD_CACHED   0x00010000U
#define SCRATCHPAD_UNCACHED 0x40010000U
#define SCRATCHPAD_BYTES    16384U

#define ME_CORE_BASE_ADDR   0x88300000U
#define ME_WITNESS_ADDR     0x88300018U
#define ME_WITNESS_T2       0x279c637cU /* Slim / 3000+ (t2img) */
#define ME_WITNESS_OG       0x279c1d44U /* Phat 1000 (ogimg) */
#define ME_SYSCALL_TBL_T2   0x003ce870U
#define ME_SYSCALL_TBL_OG   0x0018a210U
#define ME_EDRAM_ALLOC_T2   (ME_CORE_BASE_ADDR + 0x000216f8U)
#define ME_EDRAM_FREE_T2    (ME_CORE_BASE_ADDR + 0x00021884U)
#define ME_EDRAM_ALLOC_OG   (ME_CORE_BASE_ADDR + 0x00013018U)
#define ME_EDRAM_FREE_OG    0U /* not mapped on ogimg */
#define ME_HANDLER_RETURN   0x883004c0U
#define MIST_SYSCALL_INDEX  13U
#define MIST_PARAMS_BASE    0xbfc00600U
#define MIST_STATUS_ADDR    0xbfc00700U
#define MIST_CUSTOM_MAGIC   0x00C0FFEEU
#define MIST_DONE_STATUS    (-567)

/* KUBridge kernel call struct (ARK / psp-cfw-sdk). */
struct KernelCallArg {
    unsigned int arg1, arg2, arg3, arg4, arg5, arg6;
    unsigned int arg7, arg8, arg9, arg10, arg11, arg12;
    unsigned int ret1, ret2;
};
extern int kuKernelCall(void *func_addr, struct KernelCallArg *args);

/* ---------- Logging ---------- */
static SceUID g_log_fd = -1;

static void plog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    pspDebugScreenPrintf("%s", buf);
    sceIoWrite(1, buf, n);
    if (g_log_fd >= 0) sceIoWrite(g_log_fd, buf, n);
}

static void log_open(void) {
    sceIoMkdir("ms0:/PSP/GAME/P4MIST", 0777);
    g_log_fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
}

static void log_close(void) {
    if (g_log_fd >= 0) {
        sceIoClose(g_log_fd);
        g_log_fd = -1;
    }
}

/* ---------- Real clock check (never trust scePowerGetCpuClockFrequency alone) ---------- */
static unsigned int measure_cpu_mhz(void) {
    unsigned int t0 = sceKernelGetSystemTimeLow();
    unsigned int x = 1;
    __asm__ volatile(
        ".set push\n.set noreorder\n"
        "li $t0, 1000000\n"
        "1:\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addu %0, %0, $t0\n"
        "addiu $t0, $t0, -1\n"
        "bnez $t0, 1b\n"
        "nop\n"
        ".set pop\n"
        : "+r"(x) :: "$t0"
    );
    unsigned int dt = sceKernelGetSystemTimeLow() - t0;
    (void)x;
    /* 1,000,000 iters * 10 cycles = 10,000,000 cycles -> dt us => MHz = 10000000 / dt */
    return dt ? (10000000U / dt) : 0;
}

/* ---------- Test 1: CPU Scratchpad (16 KB at 0x00010000 / 0x40010000) ---------- */
static unsigned int g_ram_bench[4096] __attribute__((aligned(64)));
static volatile unsigned int g_sink;

static void test_scratchpad(void) {
    plog("\n=== TEST 1: CPU Scratchpad (16 KB) ===\n");
    volatile unsigned int *sp_u = (volatile unsigned int *)SCRATCHPAD_UNCACHED;
    unsigned int *sp_c = (unsigned int *)SCRATCHPAD_CACHED;

    /* 1A. Full 16 KB read/write verification (uncached). */
    for (unsigned int i = 0; i < 4096; i++)
        sp_u[i] = 0xA5000000U ^ (i * 0x01010001U);
    __asm__ volatile("sync" ::: "memory");
    unsigned int bad_u = 0;
    for (unsigned int i = 0; i < 4096; i++) {
        if (sp_u[i] != (0xA5000000U ^ (i * 0x01010001U))) bad_u++;
    }

    /* 1B. Cached view verification. */
    for (unsigned int i = 0; i < 4096; i++)
        sp_c[i] = 0x5A000000U ^ (i * 0x00010101U);
    sceKernelDcacheWritebackInvalidateRange(sp_c, SCRATCHPAD_BYTES);
    unsigned int bad_c = 0;
    for (unsigned int i = 0; i < 4096; i++) {
        if (sp_u[i] != (0x5A000000U ^ (i * 0x00010101U))) bad_c++;
    }
    plog("scratchpad 16KB verify: uncached_err=%u cached_err=%u\n", bad_u, bad_c);

    /* 1C. Pointer-chase latency: 16384 dependent loads (64-byte stride = 256 slots * 64 wraps). */
    const unsigned int N = 256; /* 256 * 64B = 16 KB */
    for (unsigned int i = 0; i < N; i++) {
        unsigned int next = ((i + 1) % N) * 16; /* in words (64 bytes) */
        sp_u[i * 16] = next;
        g_ram_bench[i * 16] = next;
    }
    sceKernelDcacheWritebackInvalidateRange(g_ram_bench, sizeof(g_ram_bench));

    /* Uncached scratchpad chase */
    unsigned int idx = 0, t0 = sceKernelGetSystemTimeLow();
    for (unsigned int k = 0; k < 16384; k++) idx = sp_u[idx];
    unsigned int dt_sp_u = sceKernelGetSystemTimeLow() - t0;

    g_sink = idx;
    volatile unsigned int *sp_d = (volatile unsigned int *)SCRATCHPAD_CACHED;
    idx = 0; t0 = sceKernelGetSystemTimeLow();
    for (unsigned int k = 0; k < 16384; k++) idx = sp_d[idx];
    unsigned int dt_sp_d = sceKernelGetSystemTimeLow() - t0;
    g_sink = idx;
    plog("scratchpad via 0x00010000: %u us (%u ns/ld)\n", dt_sp_d, (dt_sp_d * 1000U) / 16384U);

    /* Uncached main RAM chase */
    volatile unsigned int *ram_u = (volatile unsigned int *)(UNCACHED_USER_MASK | (unsigned int)g_ram_bench);
    idx = 0; t0 = sceKernelGetSystemTimeLow();
    for (unsigned int k = 0; k < 16384; k++) idx = ram_u[idx];
    unsigned int dt_ram_u = sceKernelGetSystemTimeLow() - t0;

    /* Cached L1 hit chase (16 KB fits in 16 KB D-cache once warm) */
    idx = 0;
    for (unsigned int k = 0; k < N; k++) idx = g_ram_bench[idx]; /* warm */
    g_sink = idx;
    t0 = sceKernelGetSystemTimeLow();
    for (unsigned int k = 0; k < 16384; k++) idx = g_ram_bench[idx];
    unsigned int dt_l1 = sceKernelGetSystemTimeLow() - t0;

    g_sink = idx;
    plog("16384 dependent loads: L1=%u us (%u ns/ld) | scratchpad_u=%u us (%u ns/ld) | ram_u=%u us (%u ns/ld)\n",
         dt_l1, (dt_l1 * 1000U) / 16384U,
         dt_sp_u, (dt_sp_u * 1000U) / 16384U,
         dt_ram_u, (dt_ram_u * 1000U) / 16384U);
}

/* ---------- Shared ME <-> SC mailbox (aligned to 64B, accessed uncached) ---------- */
enum MeCmd {
    ME_CMD_NOP = 0,
    ME_CMD_READ_REGS = 1,
    ME_CMD_UNLOCK_MEM = 2,      /* 0xBC000000..0xBC00002C = -1 */
    ME_CMD_UNLOCK_HWUSER = 3,   /* 0xBC000030..0xBC000044 = -1 */
    ME_CMD_PROBE_ADDR = 4,      /* read/write test at target_addr (64B) */
    ME_CMD_EDRAM_TEST = 5,      /* meCoreEDRAMAlloc + 64KB fill/check + FPU bench + free */
    ME_CMD_FPU_WORK = 6,        /* FPU batch on target_addr (count floats * iters) */
    ME_CMD_KERNEL = 7,          /* bench_kernel(kind, target_addr, count words, iters units) */
    ME_CMD_WORKER = 8           /* persistent worker loop on the WkBlock at target_addr until quit */
};

typedef struct __attribute__((aligned(64))) {
    volatile unsigned int seq;          /* bumped by SC before trigger */
    volatile unsigned int done_seq;     /* written by ME before meMistFinish */
    volatile unsigned int cmd;
    volatile unsigned int target_addr;
    volatile unsigned int count;
    volatile unsigned int iters;
    volatile unsigned int edram_alloc_fn;
    volatile unsigned int edram_free_fn;
    volatile unsigned int result0;
    volatile unsigned int result1;
    volatile unsigned int result2;
    volatile unsigned int result3;
    volatile unsigned int regs[18];     /* 0xBC000000..0xBC000044 (18 words) */
    volatile unsigned int kind;
    volatile unsigned int pad1;
} MeMailbox;

static MeMailbox g_mb_storage __attribute__((aligned(64)));

/* Persistent worker job block (accessed uncached by both sides). */
enum WkJob { WK_NOP = 0, WK_KERNEL = 1, WK_KERNEL_NOSYNC = 2 };
typedef struct __attribute__((aligned(64))) {
    volatile unsigned int seq;      /* SC bumps to post a job */
    volatile unsigned int done;     /* ME writes seq when the job is finished */
    volatile unsigned int quit;     /* SC sets 1 to stop the loop */
    volatile unsigned int state;    /* ME: 1 running, 2 stopped */
    volatile unsigned int backoff;  /* ME idle nops between polls */
    volatile unsigned int job, kind, addr, n, total;
    volatile unsigned int cycles;   /* ME Count cycles of the last kernel */
    volatile unsigned int polls;    /* idle polls, written at quit */
    volatile unsigned int pad[4];
} WkBlock;
static WkBlock g_wk_storage __attribute__((aligned(64)));
static volatile WkBlock *g_wk;
static volatile MeMailbox *g_mb;

/* Low-RAM buffer (< 0x09000000, in probe's own .bss). */
static float g_low_buf[1024] __attribute__((aligned(64)));

/* ---------- ME-side code (MUST NOT call libc or syscalls!) ---------- */
#pragma GCC push_options
#pragma GCC optimize("no-tree-loop-distribute-patterns", "no-jump-tables")

static inline void me_sync(void) {
    __asm__ volatile("sync" ::: "memory");
}

static void me_dcache_inv_range(unsigned int addr, unsigned int size) {
    unsigned int p = addr & ~63U;
    unsigned int end = (addr + size + 63U) & ~63U;
    me_sync();
    while (p < end) {
        __asm__ volatile("cache 0x19, 0(%0)" :: "r"(p) : "memory"); /* hit invalidate */
        p += 64;
    }
    me_sync();
}

static void me_dcache_wb_range(unsigned int addr, unsigned int size) {
    unsigned int p = addr & ~63U;
    unsigned int end = (addr + size + 63U) & ~63U;
    me_sync();
    while (p < end) {
        __asm__ volatile("cache 0x1a, 0(%0)" :: "r"(p) : "memory"); /* hit writeback */
        p += 64;
    }
    me_sync();
}

static inline unsigned int me_read_count(void) {
    unsigned int c;
    __asm__ volatile("mfc0 %0, $9" : "=r"(c));
    return c;
}

static inline void me_write_count(unsigned int c) {
    __asm__ volatile("mtc0 %0, $9" :: "r"(c));
}

static void __attribute__((noreturn)) me_mist_finish(void) {
    __asm__ volatile(
        ".set push\n.set noreorder\n.set volatile\n.set noat\n"
        "li $t0, 0xbfc00700\n"
        "li $t1, -567\n"
        "jr %0\n"
        "sw $t1, 0($t0)\n"
        ".set pop\n"
        :: "r"(ME_HANDLER_RETURN) : "$t0", "$t1", "memory"
    );
    __builtin_unreachable();
}

/* Benchmark kernels, run unchanged by both the SC and the ME.
 * KIND_F: x = x*0.999+0.001 over n floats (compute bound; units = elements).
 * KIND_M: +1 on one word per 64-byte line over n words (miss bound; units = lines). */
#define KIND_F 0U
#define KIND_M 1U
static void __attribute__((noinline)) bench_kernel(unsigned int kind, unsigned int addr,
                                                   unsigned int n, unsigned int total) {
    if (kind == KIND_F) {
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

/* Entry point invoked by ME firmware syscall table (index 13). */
static int me_mist_task(int index, void *param) {
    (void)index;
    volatile MeMailbox *mb = (volatile MeMailbox *)(UNCACHED_KERNEL_MASK | ((unsigned int)param & 0x1FFFFFFFU));
    unsigned int cmd = mb->cmd;

    if (cmd == ME_CMD_NOP) {
        mb->result0 = 0x12345678U;
    } else if (cmd == ME_CMD_READ_REGS) {
        for (unsigned int i = 0; i < 18; i++)
            mb->regs[i] = hw(0xBC000000U + i * 4U);
        mb->result0 = 18;
    } else if (cmd == ME_CMD_UNLOCK_MEM) {
        for (unsigned int r = 0xBC000000U; r <= 0xBC00002CU; r += 4U)
            hw(r) = 0xFFFFFFFFU;
        me_sync();
        for (unsigned int i = 0; i < 18; i++)
            mb->regs[i] = hw(0xBC000000U + i * 4U);
        mb->result0 = 1;
    } else if (cmd == ME_CMD_UNLOCK_HWUSER) {
        for (unsigned int r = 0xBC000030U; r <= 0xBC000044U; r += 4U)
            hw(r) = 0xFFFFFFFFU;
        me_sync();
        for (unsigned int i = 0; i < 18; i++)
            mb->regs[i] = hw(0xBC000000U + i * 4U);
        mb->result0 = 1;
    } else if (cmd == ME_CMD_PROBE_ADDR) {
        unsigned int addr = mb->target_addr;
        unsigned int cached = CACHED_KERNEL_MASK | (addr & 0x1FFFFFFFU);
        me_dcache_inv_range(cached, 256);
        volatile unsigned int *p = (volatile unsigned int *)cached;
        unsigned int sum = 0;
        for (unsigned int i = 0; i < 64; i++) {
            unsigned int v = p[i];
            sum += v;
            p[i] = v ^ 0x5A5A5A5AU;
        }
        me_dcache_wb_range(cached, 256);
        mb->result0 = sum;
        mb->result1 = 0xCAFEBABEU;
    } else if (cmd == ME_CMD_EDRAM_TEST) {
        typedef void *(*EdramAllocFn)(unsigned int);
        typedef unsigned int (*EdramFreeFn)(void *);
        EdramAllocFn alloc_fn = (EdramAllocFn)mb->edram_alloc_fn;
        EdramFreeFn free_fn = (EdramFreeFn)mb->edram_free_fn;
        void *blk = alloc_fn ? alloc_fn(65536U) : (void *)0;
        mb->result0 = (unsigned int)blk;
        if (blk) {
            volatile unsigned int *ep = (volatile unsigned int *)blk;
            unsigned int words = 16384U; /* 64 KB */
            for (unsigned int i = 0; i < words; i++)
                ep[i] = 0xE0000000U ^ (i * 0x01010101U);
            me_sync();
            unsigned int errs = 0;
            for (unsigned int i = 0; i < words; i++) {
                if (ep[i] != (0xE0000000U ^ (i * 0x01010101U))) errs++;
            }
            mb->result1 = errs;

            /* FPU compute benchmark inside ME eDRAM (1024 floats * 256 passes). */
            float *fp = (float *)blk;
            for (unsigned int i = 0; i < 1024; i++) fp[i] = (float)(i & 63) * 0.125f;
            me_write_count(0);
            unsigned int c0 = me_read_count();
            for (unsigned int it = 0; it < 256; it++) {
                for (unsigned int i = 0; i < 1024; i++) {
                    float a = fp[i];
                    fp[i] = a * 0.999f + 0.001f;
                }
            }
            unsigned int c1 = me_read_count();
            mb->result2 = c1 - c0;
            if (free_fn) free_fn(blk);
        }
    } else if (cmd == ME_CMD_KERNEL) {
        unsigned int addr = CACHED_KERNEL_MASK | (mb->target_addr & 0x1FFFFFFFU);
        unsigned int n = mb->count, total = mb->iters, kind = mb->kind;
        me_dcache_inv_range(addr, n * 4U);
        me_write_count(0);
        unsigned int c0 = me_read_count();
        bench_kernel(kind, addr, n, total);
        unsigned int c1 = me_read_count();
        me_dcache_wb_range(addr, n * 4U);
        mb->result0 = c1 - c0;
    } else if (cmd == ME_CMD_WORKER) {
        volatile WkBlock *w = (volatile WkBlock *)(UNCACHED_KERNEL_MASK | (mb->target_addr & 0x1FFFFFFFU));
        unsigned int last = w->seq, polls = 0;
        w->state = 1;
        me_sync();
        for (;;) {
            unsigned int q = w->seq;
            if (q != last) {
                last = q;
                unsigned int job = w->job;
                if (job != WK_NOP) {
                    unsigned int addr = CACHED_KERNEL_MASK | (w->addr & 0x1FFFFFFFU);
                    unsigned int n = w->n;
                    if (job == WK_KERNEL) me_dcache_inv_range(addr, n * 4U);
                    me_write_count(0);
                    unsigned int c0 = me_read_count();
                    bench_kernel(w->kind, addr, n, w->total);
                    unsigned int c1 = me_read_count();
                    if (job == WK_KERNEL) me_dcache_wb_range(addr, n * 4U);
                    w->cycles = c1 - c0;
                }
                me_sync();
                w->done = q;
                me_sync();
            } else if (w->quit) {
                break;
            } else {
                polls++;
                for (unsigned int k = w->backoff; k; k--) __asm__ volatile("nop");
            }
        }
        w->polls = polls;
        w->state = 2;
        me_sync();
    } else if (cmd == ME_CMD_FPU_WORK) {
        unsigned int addr = CACHED_KERNEL_MASK | (mb->target_addr & 0x1FFFFFFFU);
        unsigned int cnt = mb->count;
        unsigned int iters = mb->iters;
        me_dcache_inv_range(addr, cnt * 4U);
        float *fp = (float *)addr;
        me_write_count(0);
        unsigned int c0 = me_read_count();
        for (unsigned int it = 0; it < iters; it++) {
            for (unsigned int i = 0; i < cnt; i++) {
                float a = fp[i];
                fp[i] = a * 0.999f + 0.001f;
            }
        }
        unsigned int c1 = me_read_count();
        me_dcache_wb_range(addr, cnt * 4U);
        mb->result0 = c1 - c0;
        mb->result1 = (unsigned int)(fp[0] * 1000.0f);
    }

    me_sync();
    mb->done_seq = mb->seq;
    me_sync();
    me_mist_finish();
}

#pragma GCC pop_options

/* ---------- Kernel-mode helpers (run via kuKernelCall) ---------- */
static unsigned int g_syscall_table_addr = 0;
static unsigned int g_witness_word = 0;
static unsigned int g_edram_alloc_addr = 0;
static unsigned int g_edram_free_addr = 0;
static unsigned int g_dma_word[16] __attribute__((aligned(64)));

static int k_empty(void) {
    return 42;
}

static int k_mist_init(void) {
    g_witness_word = hw(ME_WITNESS_ADDR);
    if (g_witness_word == ME_WITNESS_T2) {
        g_syscall_table_addr = ME_SYSCALL_TBL_T2;
        g_edram_alloc_addr = ME_EDRAM_ALLOC_T2;
        g_edram_free_addr = ME_EDRAM_FREE_T2;
    } else if (g_witness_word == ME_WITNESS_OG) {
        g_syscall_table_addr = ME_SYSCALL_TBL_OG;
        g_edram_alloc_addr = ME_EDRAM_ALLOC_OG;
        g_edram_free_addr = ME_EDRAM_FREE_OG;
    } else {
        return -1;
    }

    /* Refresh ME (adapted from mcidclan me-mist.c, using RMW on 0xBC10004C to preserve USB bit 6). */
    int intr = sceKernelCpuSuspendIntr();
    hw(0xbfc0071cU) = 0x71e6cU;
    hw(0xbfc00704U) = 0x1fU;
    __asm__ volatile("sync" ::: "memory");

    hw(0xbfc00060U) = 0x20090003U;
    hw(0xbfc00064U) = 0x3c048840U;
    hw(0xbfc00068U) = 0U;
    __asm__ volatile("sync" ::: "memory");

    unsigned int reset_reg = hw(0xbc10004cU);
    hw(0xbc10004cU) = reset_reg | 0x34U;
    __asm__ volatile("sync" ::: "memory");
    hw(0xbc10004cU) = reset_reg & ~0x34U;
    __asm__ volatile("sync" ::: "memory");

    sceKernelCpuResumeIntrWithSync(intr);
    return (g_witness_word == ME_WITNESS_T2) ? 2 : 3;
}

static int k_mist_inject(unsigned int index, unsigned int handler_addr) {
    unsigned int dst = g_syscall_table_addr + index * 4U;
    g_dma_word[0] = handler_addr;
    sceKernelDcacheWritebackRange(g_dma_word, 64);

    int state = sceKernelSuspendDispatchThread();
    int intr = sceKernelCpuSuspendIntr();
    hw(0xBC800190U) = 0;
    hw(0xBC8001b0U) = 0;
    hw(0xBC8001d0U) = 0;
    __asm__ volatile("sync" ::: "memory");

    /* DMACplus SC -> ME, 4 bytes (width=2, size=1). */
    hw(0xBC800180U) = (unsigned int)g_dma_word;
    hw(0xBC800184U) = dst;
    hw(0xBC800188U) = 0;
    hw(0xBC80018cU) = (1U << 31) | (1U << 25) | (2U << 21) | (2U << 18) | (1U << 15) | (1U << 12) | 1U;
    hw(0xBC800190U) = 1U;
    __asm__ volatile("sync" ::: "memory");

    while (hw(0xBC800190U) || hw(0xBC8001b0U) || hw(0xBC8001d0U)) {
        __asm__ volatile("nop;nop;nop;nop;sync" ::: "memory");
    }
    hw(0xBC800010U) = 0xffffffffU;
    hw(0xBC800008U) = 0xffffffffU;
    __asm__ volatile("sync" ::: "memory");
    sceKernelCpuResumeIntrWithSync(intr);
    sceKernelResumeDispatchThread(state);
    return 0;
}

static int k_mist_trigger(unsigned int index, unsigned int param_addr) {
    volatile unsigned int *p = (volatile unsigned int *)MIST_PARAMS_BASE;
    p[0] = index;
    p[1] = 0;
    p[2] = index;
    p[3] = param_addr;
    p[4] = MIST_CUSTOM_MAGIC;
    p[5] = 0; p[6] = 0; p[7] = 0; p[8] = 0; p[9] = 0;

    hw(MIST_STATUS_ADDR) = 0;
    __asm__ volatile("sync" ::: "memory");
    hw(MIST_PARAMS_BASE) = index;

    /* DDR flush (channel 5). */
    __asm__ volatile("sync" ::: "memory");
    hw(0xbd000004U) = 5U;
    while (hw(0xbd000004U) != 0U) {
        __asm__ volatile("nop;nop;nop;nop" ::: "memory");
    }
    __asm__ volatile("sync" ::: "memory");

    /* Emit soft interrupt to ME. */
    hw(0xbc100044U) = 1U;
    __asm__ volatile("sync" ::: "memory");
    return 0;
}

static int run_kcall0(void *fn) {
    struct KernelCallArg a;
    memset(&a, 0, sizeof(a));
    kuKernelCall((void *)(CACHED_KERNEL_MASK | (unsigned int)fn), &a);
    return (int)a.ret1;
}

static int run_kcall2(void *fn, unsigned int a1, unsigned int a2) {
    struct KernelCallArg a;
    memset(&a, 0, sizeof(a));
    a.arg1 = a1;
    a.arg2 = a2;
    kuKernelCall((void *)(CACHED_KERNEL_MASK | (unsigned int)fn), &a);
    return (int)a.ret1;
}

/* Start an ME kernel job without waiting; returns the seq to poll for. */
static unsigned int mist_start_kernel(unsigned int kind, unsigned int addr, unsigned int n,
                                      unsigned int total) {
    unsigned int next_seq = g_mb->seq + 1U;
    g_mb->cmd = ME_CMD_KERNEL;
    g_mb->kind = kind;
    g_mb->target_addr = addr;
    g_mb->count = n;
    g_mb->iters = total;
    g_mb->result0 = 0;
    __asm__ volatile("sync" ::: "memory");
    g_mb->seq = next_seq;
    __asm__ volatile("sync" ::: "memory");
    run_kcall2((void *)k_mist_trigger, MIST_SYSCALL_INDEX, (unsigned int)&g_mb_storage);
    return next_seq;
}

static int mist_wait(unsigned int seq, unsigned int timeout_us) {
    unsigned int t0 = sceKernelGetSystemTimeLow();
    while (g_mb->done_seq != seq) {
        if ((sceKernelGetSystemTimeLow() - t0) > timeout_us) return -1;
        sceKernelDelayThread(200);
    }
    return 0;
}

/* Trigger ME task and spin on uncached mailbox done_seq with timeout_us. */
static int mist_exec(unsigned int cmd, unsigned int target_addr, unsigned int count,
                     unsigned int iters, unsigned int timeout_us, unsigned int *out_us) {
    unsigned int next_seq = g_mb->seq + 1U;
    g_mb->cmd = cmd;
    g_mb->target_addr = target_addr;
    g_mb->count = count;
    g_mb->iters = iters;
    g_mb->edram_alloc_fn = g_edram_alloc_addr;
    g_mb->edram_free_fn = g_edram_free_addr;
    g_mb->result0 = 0;
    g_mb->result1 = 0;
    g_mb->result2 = 0;
    g_mb->result3 = 0;
    __asm__ volatile("sync" ::: "memory");
    g_mb->seq = next_seq;
    __asm__ volatile("sync" ::: "memory");

    unsigned int t0 = sceKernelGetSystemTimeLow();
    run_kcall2((void *)k_mist_trigger, MIST_SYSCALL_INDEX, (unsigned int)&g_mb_storage);

    while (g_mb->done_seq != next_seq) {
        if ((sceKernelGetSystemTimeLow() - t0) > timeout_us) {
            if (out_us) *out_us = sceKernelGetSystemTimeLow() - t0;
            return -1;
        }
    }
    if (out_us) *out_us = sceKernelGetSystemTimeLow() - t0;
    return 0;
}

/* ---------- SAS audio worker (512-sample grain = 11.6 ms, like P4) ---------- */
#define SAS_GRAIN 512
static SceSasCore g_sas __attribute__((aligned(64)));
static short g_sas_pcm[2][SAS_GRAIN * 2] __attribute__((aligned(64)));
static short g_tone[SAS_GRAIN] __attribute__((aligned(64)));
static volatile int g_sas_stop = 0;
static volatile unsigned int g_sas_blocks = 0;
static volatile unsigned int g_sas_errors = 0;
static volatile unsigned int g_sas_max_us = 0;

static int sas_worker(SceSize args, void *argp) {
    (void)args; (void)argp;
    int buf = 0;
    while (!g_sas_stop) {
        unsigned int t0 = sceKernelGetSystemTimeLow();
        int r = __sceSasCore(&g_sas, g_sas_pcm[buf]);
        unsigned int dt = sceKernelGetSystemTimeLow() - t0;
        if (dt > g_sas_max_us) g_sas_max_us = dt;
        if (r < 0) {
            g_sas_errors++;
            sceKernelDelayThread(1000);
            continue;
        }
        r = sceAudioOutput2OutputBlocking(0x4000, g_sas_pcm[buf]);
        if (r < 0) g_sas_errors++;
        g_sas_blocks++;
        buf ^= 1;
    }
    return 0;
}

static int start_sas(SceUID *out_thid) {
    int r1 = sceUtilityLoadAvModule(PSP_AV_MODULE_AVCODEC);
    int r2 = sceUtilityLoadAvModule(PSP_AV_MODULE_SASCORE);
    plog("load AV modules: avcodec=0x%08x sascore=0x%08x\n", (unsigned)r1, (unsigned)r2);
    if (r2 < 0 && (unsigned)r2 != 0x80110f02U) return -1;

    int r = __sceSasInit(&g_sas, SAS_GRAIN, 32, 0, 44100);
    if (r < 0) { plog("__sceSasInit failed: 0x%08x\n", (unsigned)r); return -1; }

    for (int i = 0; i < SAS_GRAIN; i++)
        g_tone[i] = (short)((i & 32) ? 1200 : -1200);
    sceKernelDcacheWritebackRange(g_tone, sizeof(g_tone));

    for (int v = 0; v < 8; v++) {
        __sceSasSetVoicePCM(&g_sas, v, g_tone, SAS_GRAIN, 1);
        __sceSasSetPitch(&g_sas, v, 4096 + v * 256);
        __sceSasSetVolume(&g_sas, v, 0x0400, 0x0400, 0, 0);
        __sceSasSetKeyOn(&g_sas, v);
    }

    r = sceAudioOutput2Reserve(SAS_GRAIN);
    if (r < 0) { plog("sceAudioOutput2Reserve failed: 0x%08x\n", (unsigned)r); return -1; }

    g_sas_stop = 0;
    g_sas_blocks = 0;
    g_sas_errors = 0;
    g_sas_max_us = 0;
    SceUID th = sceKernelCreateThread("mist_sas", sas_worker, 0x16, 16 * 1024, PSP_THREAD_ATTR_USER, 0);
    if (th < 0) return -1;
    sceKernelStartThread(th, 0, 0);
    *out_thid = th;
    return 0;
}

static void stop_sas(SceUID thid) {
    if (thid < 0) return;
    g_sas_stop = 1;
    SceUInt to = 500000;
    sceKernelWaitThreadEnd(thid, &to);
    sceKernelDeleteThread(thid);
    sceAudioOutput2Release();
}

static void log_regs(const char *tag) {
    plog("  ME regs [%s]:\n", tag);
    plog("    00..1c: %08x %08x %08x %08x %08x %08x %08x %08x\n",
         g_mb->regs[0], g_mb->regs[1], g_mb->regs[2], g_mb->regs[3],
         g_mb->regs[4], g_mb->regs[5], g_mb->regs[6], g_mb->regs[7]);
    plog("    20..3c: %08x %08x %08x %08x %08x %08x %08x %08x\n",
         g_mb->regs[8], g_mb->regs[9], g_mb->regs[10], g_mb->regs[11],
         g_mb->regs[12], g_mb->regs[13], g_mb->regs[14], g_mb->regs[15]);
    plog("    40..44: %08x %08x\n", g_mb->regs[16], g_mb->regs[17]);
}

static unsigned int probe_high_buffer(const char *label, unsigned int *buf) {
    for (unsigned int i = 0; i < 64; i++) buf[i] = 0x11000000U + i;
    sceKernelDcacheWritebackInvalidateRange(buf, 256);
    unsigned int us = 0;
    int rc = mist_exec(ME_CMD_PROBE_ADDR, (unsigned int)buf, 64, 0, 300000, &us);
    if (rc < 0) {
        plog("  probe %s @ 0x%08x: TIMEOUT (%u us) -> bus error / inaccessible\n",
             label, (unsigned int)buf, us);
        return 0;
    }
    sceKernelDcacheInvalidateRange(buf, 256);
    unsigned int errs = 0;
    for (unsigned int i = 0; i < 64; i++) {
        if (buf[i] != ((0x11000000U + i) ^ 0x5A5A5A5AU)) errs++;
    }
    plog("  probe %s @ 0x%08x: PASS (%u us, errs=%u, magic=0x%08x)\n",
         label, (unsigned int)buf, us, errs, g_mb->result1);
    return (errs == 0) ? 1U : 0U;
}


/* ---------- Test 6: CPU / ME / GE memory contention ---------- */
#define GE_SPRITES 8
#define GE_PX_PER_LIST (GE_SPRITES * 120U * 68U)
static unsigned int g_ge_list[16384] __attribute__((aligned(64)));
static unsigned int g_ge_sub[4096] __attribute__((aligned(64)));
static unsigned char g_tex[512 * 512] __attribute__((aligned(64)));
static unsigned int g_clut[256] __attribute__((aligned(64)));
static volatile int g_ge_run = 0;
static volatile unsigned int g_ge_lists = 0;
struct GeVtx { unsigned short u, v; short x, y, z; };

static int ge_worker(SceSize args, void *argp) {
    (void)args; (void)argp;
    while (g_ge_run) {
        sceGuStart(GU_DIRECT, g_ge_list);
        sceGuCallList(g_ge_sub);
        sceGuFinish();
        sceGuSync(0, 0);
        g_ge_lists++;
    }
    return 0;
}

static int g_ge_ready = 0;
static void ge_setup(void) {
    if (g_ge_ready) return;
    g_ge_ready = 1;
    unsigned int x = 12345;
    for (unsigned int i = 0; i < sizeof(g_tex); i++) { x = x * 1103515245U + 12345U; g_tex[i] = (unsigned char)(x >> 16); }
    for (unsigned int i = 0; i < 256; i++) g_clut[i] = 0xFF000000U | (i * 0x010101U);
    sceKernelDcacheWritebackAll();
    sceGuInit();
    sceGuStart(GU_DIRECT, g_ge_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0x88000, 512);
    sceGuDispBuffer(480, 272, (void *)0, 512);
    sceGuDepthBuffer((void *)0x110000, 512);
    sceGuOffset(2048 - 240, 2048 - 136);
    sceGuViewport(2048, 2048, 480, 272);
    sceGuScissor(0, 0, 480, 272);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_BLEND);
    sceGuFinish();
    sceGuSync(0, 0);
    sceGuDisplay(GU_TRUE);

    /* Heavy texturing: 8 full-screen sprites, unswizzled 512x512 CLUT8 in main RAM, minified. */
    sceGuStart(GU_CALL, g_ge_sub);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuClutMode(GU_PSM_8888, 0, 0xff, 0);
    sceGuClutLoad(256 / 8, g_clut);
    sceGuTexMode(GU_PSM_T8, 0, 0, 0);
    sceGuTexImage(0, 512, 512, 512, g_tex);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_REPEAT, GU_REPEAT);
    for (int sp = 0; sp < GE_SPRITES; sp++) {
        struct GeVtx *v = (struct GeVtx *)sceGuGetMemory(2 * sizeof(struct GeVtx));
        short x0 = (short)((sp & 3) * 120), y0 = (short)((sp >> 2) * 68);
        v[0].u = (unsigned short)(sp * 37); v[0].v = (unsigned short)(sp * 11); v[0].x = x0; v[0].y = y0; v[0].z = 0;
        v[1].u = (unsigned short)(sp * 37 + 512); v[1].v = (unsigned short)(sp * 11 + 512);
        v[1].x = (short)(x0 + 120); v[1].y = (short)(y0 + 68); v[1].z = 0;
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
    }
    sceGuDisable(GU_TEXTURE_2D);
    sceGuFinish();
    sceKernelDcacheWritebackInvalidateAll();
}

static SceUID ge_start(void) {
    g_ge_run = 1;
    g_ge_lists = 0;
    SceUID th = sceKernelCreateThread("mist_ge", ge_worker, 0x18, 16 * 1024, PSP_THREAD_ATTR_USER, 0);
    if (th >= 0) sceKernelStartThread(th, 0, 0);
    return th;
}

static void ge_stop(SceUID th) {
    g_ge_run = 0;
    SceUInt to = 1000000;
    if (th >= 0) { sceKernelWaitThreadEnd(th, &to); sceKernelDeleteThread(th); }
}

/* GE throughput in pixels/us x10 over a window. */
static unsigned int ge_rate10(unsigned int lists, unsigned int us) {
    return us ? (unsigned int)(((unsigned long long)lists * GE_PX_PER_LIST * 10ULL) / us) : 0;
}

static unsigned int kunits(unsigned int kind, unsigned int n) { return kind == KIND_F ? n : n / 16U; }
static unsigned int ktotal(unsigned int kind, unsigned int n) {
    unsigned int u = kunits(kind, n);
    return u > 262144U ? u : 262144U;
}

/* SC runs the kernel in chunks over cpu_buf until the ME job seq is done (seq != 0)
 * or until window_us passes (seq == 0). Returns units done; *us = elapsed. */
static unsigned int cpu_run_window(unsigned int kind, unsigned int *buf, unsigned int n,
                                   unsigned int seq, unsigned int window_us, unsigned int *us) {
    unsigned int chunk = n < 16384U ? n : 16384U, off = 0, units = 0;
    unsigned int t0 = sceKernelGetSystemTimeLow();
    for (;;) {
        if (seq ? (g_mb->done_seq == seq) : ((sceKernelGetSystemTimeLow() - t0) >= window_us)) break;
        bench_kernel(kind, (unsigned int)(buf + off), chunk, kunits(kind, chunk));
        units += kunits(kind, chunk);
        off += chunk;
        if (off >= n) off = 0;
    }
    *us = sceKernelGetSystemTimeLow() - t0;
    return units;
}

/* cycles per unit x10: SC from us at 333 MHz, ME from Count cycles. */
static unsigned int cpu_cpu10(unsigned int us, unsigned int units) {
    return units ? (unsigned int)(((unsigned long long)us * 3330ULL) / units) : 0;
}
static unsigned int me_cpu10(unsigned int cycles, unsigned int units) {
    return units ? (unsigned int)(((unsigned long long)cycles * 10ULL) / units) : 0;
}

static void test_contention(void) {
    plog("\n=== TEST 6: CPU / ME / GE contention (cycles per unit x10; F unit = float, M unit = 64B line) ===\n");
    unsigned int *cbuf = (unsigned int *)memalign(64, 4U << 20);
    unsigned int *mbuf = (unsigned int *)memalign(64, 4U << 20);
    if (!cbuf || !mbuf) { plog("alloc 2x4 MB failed\n"); free(cbuf); free(mbuf); return; }
    plog("cpu_buf=0x%08x me_buf=0x%08x\n", (unsigned)cbuf, (unsigned)mbuf);
    for (unsigned int i = 0; i < (1U << 20); i++) { ((float *)cbuf)[i] = 0.5f; ((float *)mbuf)[i] = 0.5f; }
    sceKernelDcacheWritebackInvalidateAll();

    ge_setup();
    SceUID ge = ge_start();
    sceKernelDelayThread(400 * 1000);
    unsigned int ge_l = g_ge_lists;
    ge_stop(ge);
    unsigned int ge0 = ge_rate10(ge_l, 400 * 1000);
    plog("GE alone: %u lists in 400 ms = %u.%u px/us\n", ge_l, ge0 / 10, ge0 % 10);
    if (!ge0) ge0 = 1;

    static const unsigned int sizes[6] = { 4096, 16384, 32768, 262144, 1048576, 4194304 };
    unsigned int me_m4_cycles = 0, cpu_m4_us = 0, me_f4_cycles = 0, cpu_f4_us = 0;
    plog("kind size    | cpu  | me   | cpu||me      | cpu||me||ge       ge%%\n");
    for (unsigned int kind = 0; kind < 2; kind++) {
        for (int si = 0; si < 6; si++) {
            unsigned int n = sizes[si] / 4U, total = ktotal(kind, n), us = 0;
            /* SC alone */
            bench_kernel(kind, (unsigned int)cbuf, n, kunits(kind, n)); /* warm */
            unsigned int t0 = sceKernelGetSystemTimeLow();
            bench_kernel(kind, (unsigned int)cbuf, n, total);
            unsigned int cpu_us = sceKernelGetSystemTimeLow() - t0;
            /* ME alone */
            unsigned int seq = mist_start_kernel(kind, (unsigned int)mbuf, n, total);
            if (mist_wait(seq, 3000000) < 0) { plog("ME kernel TIMEOUT\n"); goto out; }
            unsigned int me_cyc = g_mb->result0;
            /* concurrent */
            seq = mist_start_kernel(kind, (unsigned int)mbuf, n, total);
            unsigned int cu = cpu_run_window(kind, cbuf, n, seq, 0, &us);
            if (mist_wait(seq, 3000000) < 0) { plog("ME kernel TIMEOUT\n"); goto out; }
            unsigned int c_cpu = cpu_cpu10(us, cu), c_me = me_cpu10(g_mb->result0, total);
            /* concurrent + GE */
            ge = ge_start();
            sceKernelDelayThread(20 * 1000);
            unsigned int l0 = g_ge_lists, gt0 = sceKernelGetSystemTimeLow();
            seq = mist_start_kernel(kind, (unsigned int)mbuf, n, total);
            cu = cpu_run_window(kind, cbuf, n, seq, 0, &us);
            int rc = mist_wait(seq, 3000000);
            unsigned int gl = g_ge_lists - l0, gus = sceKernelGetSystemTimeLow() - gt0;
            ge_stop(ge);
            if (rc < 0) { plog("ME kernel TIMEOUT\n"); goto out; }
            unsigned int g_cpu = cpu_cpu10(us, cu), g_me = me_cpu10(g_mb->result0, total);
            unsigned int gpct = (ge_rate10(gl, gus) * 100U) / ge0;
            plog("%c %7u | %4u | %4u | %4u / %4u | %4u / %4u  %3u%%\n",
                 kind == KIND_F ? 'F' : 'M', sizes[si],
                 cpu_cpu10(cpu_us, total), me_cpu10(me_cyc, total), c_cpu, c_me, g_cpu, g_me, gpct);
            if (kind == KIND_M && si == 5) { me_m4_cycles = me_cyc; cpu_m4_us = cpu_us; }
            if (kind == KIND_F && si == 0) { me_f4_cycles = me_cyc; cpu_f4_us = cpu_us; }
        }
    }

    /* Cross: one core computes in cache (F 4 KB), the other streams RAM (M 4 MB). */
    {
        unsigned int us = 0, nf = 1024, nm = 1U << 20;
        unsigned int tf = ktotal(KIND_F, nf), tm = ktotal(KIND_M, nm);
        unsigned int seq = mist_start_kernel(KIND_F, (unsigned int)mbuf, nf, tf);
        unsigned int cu = cpu_run_window(KIND_M, cbuf, nm, seq, 0, &us);
        if (mist_wait(seq, 3000000) < 0) { plog("ME kernel TIMEOUT\n"); goto out; }
        plog("cross ME F4K || CPU M4M: me %u (alone %u) | cpu %u (alone %u)\n",
             me_cpu10(g_mb->result0, tf), me_cpu10(me_f4_cycles, tf), cpu_cpu10(us, cu), cpu_cpu10(cpu_m4_us, tm));
        seq = mist_start_kernel(KIND_M, (unsigned int)mbuf, nm, tm);
        cu = cpu_run_window(KIND_F, cbuf, nf, seq, 0, &us);
        if (mist_wait(seq, 3000000) < 0) { plog("ME kernel TIMEOUT\n"); goto out; }
        plog("cross ME M4M || CPU F4K: me %u (alone %u) | cpu %u (alone %u)\n",
             me_cpu10(g_mb->result0, tm), me_cpu10(me_m4_cycles, tm), cpu_cpu10(us, cu), cpu_cpu10(cpu_f4_us, tf));
    }

    /* GE heavy texturing vs RAM streaming on each core (~400 ms windows). */
    {
        unsigned int nm = 1U << 20, tm = ktotal(KIND_M, nm);
        unsigned int me_us = me_m4_cycles / 333U;
        unsigned int reps = me_us ? (400000U + me_us - 1U) / me_us : 1U;
        unsigned int tlong = tm * reps, us = 0;
        for (int mode = 1; mode <= 3; mode++) {
            ge = ge_start();
            sceKernelDelayThread(20 * 1000);
            unsigned int l0 = g_ge_lists, gt0 = sceKernelGetSystemTimeLow(), cu = 0, seq = 0;
            int rc = 0;
            if (mode & 2) seq = mist_start_kernel(KIND_M, (unsigned int)mbuf, nm, tlong);
            if (mode & 1) cu = cpu_run_window(KIND_M, cbuf, nm, seq, 400000, &us);
            if (seq) rc = mist_wait(seq, 5000000);
            unsigned int gl = g_ge_lists - l0, gus = sceKernelGetSystemTimeLow() - gt0;
            ge_stop(ge);
            if (rc < 0) { plog("ME kernel TIMEOUT\n"); goto out; }
            unsigned int gr = ge_rate10(gl, gus);
            plog("GE + %-8s M4M: ge %u.%u px/us (%u%%)", mode == 1 ? "CPU" : mode == 2 ? "ME" : "CPU+ME",
                 gr / 10, gr % 10, (gr * 100U) / ge0);
            if (mode & 1) plog(" | cpu %u", cpu_cpu10(us, cu));
            if (mode & 2) plog(" | me %u", me_cpu10(g_mb->result0, tlong));
            plog("\n");
        }
    }
out:
    free(cbuf);
    free(mbuf);
}


/* ---------- Test 7: persistent ME worker ---------- */
static unsigned long g_codec[65] __attribute__((aligned(64)));
static volatile int g_codec_rc[3];
static int codec_thread(SceSize args, void *argp) {
    int mode = *(int *)argp;
    (void)args;
    if (mode == 0) {
        memset(g_codec, 0, sizeof(g_codec));
        g_codec_rc[0] = sceAudiocodecCheckNeedMem(g_codec, PSP_CODEC_MP3);
        g_codec_rc[1] = sceAudiocodecGetEDRAM(g_codec, PSP_CODEC_MP3);
    }
    g_codec_rc[2] = sceAudiocodecInit(g_codec, PSP_CODEC_MP3);
    return 0;
}
/* Runs the codec calls on a helper thread: if the ME firmware does not answer we time out instead of hanging. */
static int codec_check(int mode, const char *tag) {
    static int arg;
    arg = mode;
    g_codec_rc[0] = g_codec_rc[1] = g_codec_rc[2] = 0x7fffffff;
    SceUID th = sceKernelCreateThread("mist_codec", codec_thread, 0x20, 16 * 1024, PSP_THREAD_ATTR_USER, 0);
    if (th < 0) return -1;
    unsigned int t0 = sceKernelGetSystemTimeLow();
    sceKernelStartThread(th, sizeof(arg), &arg);
    SceUInt to = 2000000;
    int r = sceKernelWaitThreadEnd(th, &to);
    unsigned int us = sceKernelGetSystemTimeLow() - t0;
    if (r < 0) {
        plog("codec %s: TIMEOUT after %u us (ME firmware not answering)\n", tag, us);
        return -1;
    }
    sceKernelDeleteThread(th);
    plog("codec %s: need=0x%08x edram=0x%08x init=0x%08x (%u us) buf[2..5]=%08lx %08lx %08lx %08lx\n", tag,
         (unsigned)g_codec_rc[0], (unsigned)g_codec_rc[1], (unsigned)g_codec_rc[2], us,
         g_codec[2], g_codec[3], g_codec[4], g_codec[5]);
    return g_codec_rc[2] < 0 ? -1 : 0;
}

static int wk_post(unsigned int job, unsigned int kind, unsigned int addr, unsigned int n, unsigned int total) {
    unsigned int seq = g_wk->seq + 1U;
    g_wk->job = job; g_wk->kind = kind; g_wk->addr = addr; g_wk->n = n; g_wk->total = total;
    __asm__ volatile("sync" ::: "memory");
    g_wk->seq = seq;
    __asm__ volatile("sync" ::: "memory");
    return (int)seq;
}
static int wk_wait(unsigned int seq, unsigned int timeout_us) {
    unsigned int t0 = sceKernelGetSystemTimeLow(), spins = 0;
    while (g_wk->done != seq) {
        if (!(++spins & 255) && (sceKernelGetSystemTimeLow() - t0) > timeout_us) return -1;
    }
    return 0;
}
static int wk_run(unsigned int job, unsigned int kind, unsigned int addr, unsigned int n, unsigned int total) {
    return wk_wait((unsigned int)wk_post(job, kind, addr, n, total), 2000000);
}
static void mist_wait_spin(unsigned int seq) {
    unsigned int t0 = sceKernelGetSystemTimeLow();
    while (g_mb->done_seq != seq && (sceKernelGetSystemTimeLow() - t0) < 2000000U) {}
}

/* SC streaming rate (cycles/line x10) over a window, and GE rate x10 over a window. */
static unsigned int sc_stream10(unsigned int *buf) {
    unsigned int us = 0, u = cpu_run_window(KIND_M, buf, 1U << 20, 0, 200000, &us);
    return cpu_cpu10(us, u);
}
static unsigned int ge_window10(void) {
    SceUID ge = ge_start();
    sceKernelDelayThread(20 * 1000);
    unsigned int l0 = g_ge_lists, t0 = sceKernelGetSystemTimeLow();
    sceKernelDelayThread(300 * 1000);
    unsigned int l = g_ge_lists - l0, us = sceKernelGetSystemTimeLow() - t0;
    ge_stop(ge);
    return ge_rate10(l, us);
}

static int g_t7_sas = 1, g_t7_codec = 1;
static void test_worker(void) {
    plog("\n=== TEST 7: persistent ME worker ===\n");
    unsigned int *cbuf = (unsigned int *)memalign(64, 4U << 20);
    float *jbuf = (float *)memalign(64, 4096);
    if (!cbuf || !jbuf) { plog("alloc failed\n"); free(cbuf); free(jbuf); return; }
    for (unsigned int i = 0; i < (1U << 20); i++) cbuf[i] = i;
    for (unsigned int i = 0; i < 1024; i++) jbuf[i] = 0.5f;
    sceKernelDcacheWritebackInvalidateAll();
    ge_setup();

    int r = sceUtilityLoadAvModule(PSP_AV_MODULE_AVCODEC);
    plog("load avcodec: 0x%08x\n", (unsigned)r);
    int codec_ok = g_t7_codec ? codec_check(0, "before worker") == 0 : 0;

    /* Baselines with the ME idle in firmware. */
    unsigned int sc0 = sc_stream10(cbuf), ge0 = ge_window10();
    plog("ME idle (firmware): sc stream %u | ge %u.%u px/us\n", sc0, ge0 / 10, ge0 % 10);
    if (!ge0) ge0 = 1;

    /* MIST reference: 10 small jobs as 10 triggers, and as one batched trigger. */
    unsigned int t0 = sceKernelGetSystemTimeLow();
    for (int i = 0; i < 10; i++) mist_wait_spin(mist_start_kernel(KIND_F, (unsigned int)jbuf, 1024, 1024));
    unsigned int mist10 = sceKernelGetSystemTimeLow() - t0;
    t0 = sceKernelGetSystemTimeLow();
    mist_wait_spin(mist_start_kernel(KIND_F, (unsigned int)jbuf, 1024, 10240));
    unsigned int mist1 = sceKernelGetSystemTimeLow() - t0;
    plog("MIST 10 small jobs: 10 triggers %u us, 1 batched trigger %u us\n", mist10, mist1);

    /* Start SAS for the whole worker lifetime. */
    SceUID sas_th = -1;
    int sas_ok = g_t7_sas ? start_sas(&sas_th) == 0 : 0;
    unsigned int sas_t0 = sceKernelGetSystemTimeLow(), sas_b0 = g_sas_blocks, sas_e0 = g_sas_errors;
    g_sas_max_us = 0;

    /* Launch the worker. */
    g_wk = (volatile WkBlock *)(UNCACHED_USER_MASK | (unsigned int)&g_wk_storage);
    memset(&g_wk_storage, 0, sizeof(g_wk_storage));
    sceKernelDcacheWritebackInvalidateRange(&g_wk_storage, sizeof(g_wk_storage));
    unsigned int us = 0;
    t0 = sceKernelGetSystemTimeLow();
    unsigned int wseq;
    {
        unsigned int next_seq = g_mb->seq + 1U;
        g_mb->cmd = ME_CMD_WORKER;
        g_mb->target_addr = (unsigned int)&g_wk_storage;
        __asm__ volatile("sync" ::: "memory");
        g_mb->seq = next_seq;
        __asm__ volatile("sync" ::: "memory");
        run_kcall2((void *)k_mist_trigger, MIST_SYSCALL_INDEX, (unsigned int)&g_mb_storage);
        wseq = next_seq;
    }
    while (g_wk->state != 1 && (sceKernelGetSystemTimeLow() - t0) < 1000000U) {}
    us = sceKernelGetSystemTimeLow() - t0;
    if (g_wk->state != 1) { plog("worker did not start (%u us)\n", us); goto stop_sas_only; }
    plog("worker started in %u us\n", us);

    for (int pass = 0; pass < 2; pass++) {
        unsigned int backoff = pass ? 256U : 0U;
        g_wk->backoff = backoff;
        /* NOP dispatch latency */
        t0 = sceKernelGetSystemTimeLow();
        for (int i = 0; i < 1000; i++) if (wk_run(WK_NOP, 0, 0, 0, 0) < 0) { plog("worker NOP TIMEOUT\n"); goto quit; }
        unsigned int nop_ns = (sceKernelGetSystemTimeLow() - t0);  /* us per 1000 = ns each */
        /* 4 KB job with cache sync on both sides, 100x */
        unsigned int cyc = 0;
        t0 = sceKernelGetSystemTimeLow();
        for (int i = 0; i < 100; i++) {
            sceKernelDcacheWritebackInvalidateRange(jbuf, 4096);
            if (wk_run(WK_KERNEL, KIND_F, (unsigned int)jbuf, 1024, 1024) < 0) { plog("worker job TIMEOUT\n"); goto quit; }
            cyc += g_wk->cycles;
            sceKernelDcacheInvalidateRange(jbuf, 4096);
        }
        unsigned int job_us10 = (sceKernelGetSystemTimeLow() - t0) / 10U; /* x10 per job */
        unsigned int work_us10 = cyc / 3330U;
        /* 10 jobs a frame through the worker */
        t0 = sceKernelGetSystemTimeLow();
        for (int i = 0; i < 10; i++) wk_run(WK_KERNEL, KIND_F, (unsigned int)jbuf, 1024, 1024);
        unsigned int wk10 = sceKernelGetSystemTimeLow() - t0;
        /* contention while idle-polling */
        unsigned int sc1 = sc_stream10(cbuf), ge1 = ge_window10();
        plog("backoff %3u: nop dispatch %u ns | 4KB job+sync %u.%u us (ME work %u.%u us) | 10 jobs %u us (MIST 10 triggers %u us, 1 batched %u us)\n",
             backoff, nop_ns, job_us10 / 10, job_us10 % 10, work_us10 / 10, work_us10 % 10, wk10, mist10, mist1);
        plog("             idle polling: sc stream %u (%u%% of idle ME) | ge %u.%u px/us (%u%%)\n",
             sc1, sc0 ? (sc1 * 100U) / sc0 : 0, ge1 / 10, ge1 % 10, (ge1 * 100U) / ge0);
    }

    /* ME eDRAM from the firmware's own allocator (MP3 codec block), only if it looks like ME-local memory. */
    if (codec_ok) {
        unsigned int ed = (unsigned int)g_codec[3] & 0x1FFFFFFFU;
        if (ed && ed < 0x00200000U) {
            unsigned int sz = 4096; /* stay inside the codec's block */
            g_wk->backoff = 0;
            if (wk_run(WK_KERNEL_NOSYNC, KIND_F, ed, sz / 4U, 262144) == 0) {
                unsigned int c_ed = g_wk->cycles;
                wk_run(WK_KERNEL, KIND_F, (unsigned int)jbuf, 1024, 262144);
                plog("ME eDRAM 0x%08x F4K: %u (main RAM %u) cycles/unit x10\n", ed, me_cpu10(c_ed, 262144), me_cpu10(g_wk->cycles, 262144));
                /* uncached-style pressure: M kernel over the 4 KB eDRAM block never misses to DDR */
                unsigned int seq = (unsigned int)wk_post(WK_KERNEL_NOSYNC, KIND_M, ed, sz / 4U, 4000000);
                unsigned int u2 = cpu_run_window(KIND_M, cbuf, 1U << 20, 0, 200000, &us);
                wk_wait(seq, 3000000);
                plog("ME M-loop in eDRAM while SC streams: sc %u (idle ME %u)\n", cpu_cpu10(us, u2), sc0);
            } else {
                plog("ME eDRAM job TIMEOUT - worker lost\n");
                codec_ok = 0;
                goto stop_sas_only;
            }
        } else {
            plog("codec edram address 0x%08x does not look ME-local, skipped\n", ed);
        }
    }

quit:
    g_wk->quit = 1;
    __asm__ volatile("sync" ::: "memory");
    t0 = sceKernelGetSystemTimeLow();
    mist_wait_spin(wseq);
    us = sceKernelGetSystemTimeLow() - t0;
    plog("worker quit: state=%u polls=%u done_seq_ok=%d (%u us)\n", g_wk->state, g_wk->polls, g_mb->done_seq == wseq, us);

stop_sas_only:
    if (sas_ok) {
        unsigned int el = sceKernelGetSystemTimeLow() - sas_t0;
        unsigned int b = g_sas_blocks - sas_b0, e = g_sas_errors - sas_e0;
        plog("SAS during worker: %u blocks in %u ms (expected ~%u) errors=%u max_call=%u us\n",
             b, el / 1000U, el / 11610U, e, g_sas_max_us);
        stop_sas(sas_th);
    }
    if (g_wk && g_wk->state == 2) {
        if (codec_ok) codec_check(1, "after worker (re-init)");
        /* MIST still usable after the worker? */
        unsigned int seq = mist_start_kernel(KIND_F, (unsigned int)jbuf, 1024, 1024);
        plog("MIST after worker: %s\n", mist_wait(seq, 500000) == 0 ? "PASS" : "TIMEOUT");
    }
    if (codec_ok) sceAudiocodecReleaseEDRAM(g_codec);
    free(cbuf);
    free(jbuf);
}

static int exit_cb(int arg1, int arg2, void *common) {
    (void)arg1; (void)arg2; (void)common;
    sceKernelExitGame();
    return 0;
}

static int cb_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    int cbid = sceKernelCreateCallback("ExitCB", exit_cb, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

int main(int argc, char *argv[]) {
    /* Optional arg: "unlock_mem" (only 0xBC000000..2C), "unlock_all" (default: both), "none". */
    const char *mode = (argc > 1 && argv[1]) ? argv[1] : "unlock_all";
    /* Optional 2nd arg "noedram": skip Test 4 (its fixed allocator address hung the ME on an 11g). */
    int skip_edram = 0, skip_sas = 0, skip_cont = 0, skip_worker = 0;
    for (int i = 2; i < argc; i++) {
        if (!argv[i]) continue;
        if (strcmp(argv[i], "noedram") == 0) skip_edram = 1;
        if (strcmp(argv[i], "nosas") == 0) skip_sas = 1;
        if (strcmp(argv[i], "nocont") == 0) skip_cont = 1;
        if (strcmp(argv[i], "noworker") == 0) skip_worker = 1;
        if (strcmp(argv[i], "w_nosas") == 0) g_t7_sas = 0;
        if (strcmp(argv[i], "w_nocodec") == 0) g_t7_codec = 0;
    }

    SceUID cb = sceKernelCreateThread("cb_th", cb_thread, 0x11, 0xFA0, 0, 0);
    if (cb >= 0) sceKernelStartThread(cb, 0, 0);

    scePowerSetClockFrequency(333, 333, 166);
    pspDebugScreenInit();
    log_open();

    unsigned int stack_var = 0;
    unsigned int mhz = measure_cpu_mhz();
    plog("P4 MIST + Scratchpad Probe (mode=%s)\n", mode);
    plog("clock: measured=%u MHz (getter cpu=%d bus=%d)\n",
         mhz, scePowerGetCpuClockFrequency(), scePowerGetBusClockFrequency());
    plog("mem: free=%u KB max=%u KB stack=0x%08x low_buf=0x%08x\n",
         (unsigned)(sceKernelTotalFreeMemSize() / 1024U),
         (unsigned)(sceKernelMaxFreeMemSize() / 1024U),
         (unsigned)&stack_var, (unsigned)g_low_buf);

    /* Test 1: Scratchpad (user mode, works everywhere). */
    test_scratchpad();

    /* Allocate a high-RAM buffer (>= 0x09000000, ideally >= 0x0A000000 on 64 MB PSP). */
    SceUID hi_uid = sceKernelAllocPartitionMemory(PSP_MEMORY_PARTITION_USER, "mist_hi",
                                                  PSP_SMEM_High, 16384, NULL);
    unsigned int *hi_buf = (hi_uid >= 0) ? (unsigned int *)sceKernelGetBlockHeadAddr(hi_uid) : NULL;
    if (hi_buf) hi_buf = (unsigned int *)(((unsigned int)hi_buf + 63U) & ~63U);
    plog("high_buf: uid=0x%08x addr=0x%08x\n", (unsigned)hi_uid, (unsigned)hi_buf);

    /* Check if KUBridge is linked. A resolved user->kernel import is 'jr $ra; syscall N',
     * so the first word is always 'jr $ra'; an unresolved stub keeps 'nop' in the delay slot. */
    unsigned int stub_w0 = ((volatile unsigned int *)(void *)kuKernelCall)[0];
    unsigned int stub_w1 = ((volatile unsigned int *)(void *)kuKernelCall)[1];
    plog("kuKernelCall stub: %08x %08x\n", stub_w0, stub_w1);
    if (stub_w1 == 0) {
        plog("\nKUBridge kuKernelCall is NOT linked (OFW or PPSSPP without ARK).\n");
        plog("Skipping MIST kernel tests. Run on a real PSP with ARK CFW.\n");
        goto done;
    }

    /* Test 2: MIST init & overhead. */
    plog("\n=== TEST 2: MIST Init & Overhead ===\n");
    g_mb = (volatile MeMailbox *)(UNCACHED_USER_MASK | (unsigned int)&g_mb_storage);
    memset(&g_mb_storage, 0, sizeof(g_mb_storage));
    sceKernelDcacheWritebackInvalidateRange(&g_mb_storage, sizeof(g_mb_storage));

    unsigned int t0 = sceKernelGetSystemTimeLow();
    int kret = run_kcall0((void *)k_empty);
    unsigned int dt_kcall = sceKernelGetSystemTimeLow() - t0;
    plog("empty kuKernelCall: ret=%d time=%u us\n", kret, dt_kcall);

    int tbl = run_kcall0((void *)k_mist_init);
    plog("mist_init: table=%d witness=0x%08x syscall_tbl=0x%08x\n",
         tbl, g_witness_word, g_syscall_table_addr);
    if (tbl < 0) {
        plog("Unsupported ME witness word; stopping MIST tests.\n");
        goto done;
    }

    run_kcall2((void *)k_mist_inject, MIST_SYSCALL_INDEX, CACHED_KERNEL_MASK | (unsigned int)me_mist_task);
    plog("mist_inject: index=%u handler=0x%08x\n", MIST_SYSCALL_INDEX, (unsigned)me_mist_task);

    /* Warmup + 100 NOP triggers. */
    unsigned int us = 0;
    if (mist_exec(ME_CMD_NOP, 0, 0, 0, 300000, &us) < 0) {
        plog("MIST NOP TIMEOUT (%u us) - ME did not reply!\n", us);
        goto done;
    }
    plog("MIST first NOP: PASS (%u us, res=0x%08x)\n", us, g_mb->result0);

    unsigned int sum_us = 0, min_us = 0xFFFFFFFFU, max_us = 0;
    for (int i = 0; i < 100; i++) {
        if (mist_exec(ME_CMD_NOP, 0, 0, 0, 300000, &us) < 0) {
            plog("MIST NOP iter %d TIMEOUT\n", i);
            goto done;
        }
        sum_us += us;
        if (us < min_us) min_us = us;
        if (us > max_us) max_us = us;
    }
    plog("MIST 100x NOP round-trip: avg=%u us min=%u us max=%u us\n",
         sum_us / 100U, min_us, max_us);

    /* Test 3: ME memory protection registers & RAM window (>= 0x09000000). */
    plog("\n=== TEST 3: ME Memory Window & Unlock ===\n");
    if (mist_exec(ME_CMD_READ_REGS, 0, 0, 0, 300000, &us) == 0)
        log_regs("default");

    probe_high_buffer("low_buf (<0x09000000)", (unsigned int *)g_low_buf);
    if (hi_buf) probe_high_buffer("high_buf before unlock", hi_buf);

    if (strcmp(mode, "none") != 0) {
        if (mist_exec(ME_CMD_UNLOCK_MEM, 0, 0, 0, 300000, &us) == 0)
            log_regs("after 0xBC000000..2C");
        if (strcmp(mode, "unlock_all") == 0) {
            if (mist_exec(ME_CMD_UNLOCK_HWUSER, 0, 0, 0, 300000, &us) == 0)
                log_regs("after 0xBC000030..44");
        }
    }

    unsigned int high_ok = 0;
    if (hi_buf) {
        high_ok = probe_high_buffer("high_buf (>=0x09000000)", hi_buf);
    }

    /* Test 4: ME eDRAM under MIST. */
    plog("\n=== TEST 4: ME eDRAM (via firmware allocator) ===\n");
    if (skip_edram) {
        plog("skipped (noedram)\n");
    } else if (g_edram_alloc_addr) {
        if (mist_exec(ME_CMD_EDRAM_TEST, 0, 0, 0, 500000, &us) == 0) {
            plog("ME eDRAM 64KB: ptr=0x%08x verify_err=%u fpu_256x1024=%u cycles (%u us total)\n",
                 g_mb->result0, g_mb->result1, g_mb->result2, us);
        } else {
            plog("ME eDRAM test TIMEOUT (%u us)\n", us);
        }
    } else {
        plog("ME eDRAM allocator not mapped on this firmware table.\n");
    }

    /* Compare same FPU workload in main RAM (low_buf or hi_buf). */
    float *work_buf = (high_ok && hi_buf) ? (float *)hi_buf : g_low_buf;
    for (int i = 0; i < 1024; i++) work_buf[i] = (float)(i & 63) * 0.125f;
    sceKernelDcacheWritebackRange(work_buf, 4096);
    if (mist_exec(ME_CMD_FPU_WORK, (unsigned int)work_buf, 1024, 256, 500000, &us) == 0) {
        plog("ME mainRAM (0x%08x) fpu_256x1024=%u cycles (%u us total)\n",
             (unsigned)work_buf, g_mb->result0, us);
    } else {
        plog("ME mainRAM FPU work TIMEOUT (%u us) - ME is not answering, skipping SAS test\n", us);
        goto done;
    }

    if (!skip_cont) test_contention();
    if (!skip_worker) test_worker();

    /* Test 5: Coexistence with sceSasCore (512-sample grain = 11.6 ms). */
    plog("\n=== TEST 5: MIST + sceSasCore (512 grain) Coexistence ===\n");
    SceUID sas_th = -1;
    if (!skip_sas && start_sas(&sas_th) == 0) {
        sceKernelDelayThread(500 * 1000); /* 0.5 s audio baseline */
        unsigned int b0 = g_sas_blocks, e0 = g_sas_errors;
        plog("SAS baseline 0.5s: blocks=%u errors=%u max_sas_us=%u\n", b0, e0, g_sas_max_us);

        /* Run 30 frames of ~3 ms ME work in parallel with SAS. */
        unsigned int ok_cnt = 0, me_sum_us = 0, me_max_us = 0;
        g_sas_max_us = 0;
        for (int f = 0; f < 30; f++) {
            if (mist_exec(ME_CMD_FPU_WORK, (unsigned int)work_buf, 1024, 128, 300000, &us) == 0) {
                ok_cnt++;
                me_sum_us += us;
                if (us > me_max_us) me_max_us = us;
            } else {
                plog("  frame %d MIST TIMEOUT under SAS!\n", f);
                break;
            }
            sceKernelDelayThread(16 * 1000); /* ~30 FPS pacing */
        }
        unsigned int b1 = g_sas_blocks - b0, e1 = g_sas_errors - e0;
        plog("30x parallel MIST+SAS: ok=%u/30 me_avg=%u us me_max=%u us | sas_blocks=%u sas_err=%u sas_max_us=%u\n",
             ok_cnt, ok_cnt ? (me_sum_us / ok_cnt) : 0, me_max_us, b1, e1, g_sas_max_us);

        sceKernelDelayThread(300 * 1000);
        plog("SAS post-MIST 0.3s: total_blocks=%u total_err=%u\n", g_sas_blocks, g_sas_errors);
        stop_sas(sas_th);
    }

done:
    if (g_ge_ready) sceGuTerm();
    if (hi_uid >= 0) sceKernelFreePartitionMemory(hi_uid);
    plog("\nDONE. Log saved to %s\n", LOG_PATH);
    log_close();

    /* Keep screen readable briefly on XMB launch; exit cleanly on any button or 5s. */
    SceCtrlData pad;
    unsigned int t_end = sceKernelGetSystemTimeLow();
    while ((sceKernelGetSystemTimeLow() - t_end) < 5000000U) {
        sceCtrlPeekBufferPositive(&pad, 1);
        if (pad.Buttons & (PSP_CTRL_CROSS | PSP_CTRL_CIRCLE | PSP_CTRL_START)) break;
        sceDisplayWaitVblankStart();
    }
    sceKernelExitGame();
    return 0;
}
