/* edc.prx (user, from PSPLink, no game loaded, after edk.prx): what the CPU pays for RAM against the upper eDRAM: cached
   lines, uncached words, random access, writes, VFPU quads, and code executed from each (last: it may fault). Every test
   runs with the GE idle, with the GE filling pixels (eDRAM busy) and with the GE fetching vertices from RAM (bus busy).
   Best of 5 passes each. ns an access (a line for the cached walks). */
#include <pspkernel.h>
#include <psputils.h>
#include <pspgu.h>
#include <pspge.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
PSP_MODULE_INFO("edc", 0, 1, 0);
PSP_HEAP_SIZE_KB(8 * 1024);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);

enum { BYTES = 1 << 20, LINES = BYTES / 64, CODE = 64 << 10 };
typedef struct { float x, y, z; } V;
static unsigned glist[1 << 16] __attribute__((aligned(64)));
static V *geo;
static volatile unsigned sink;
static unsigned *order; /* a random permutation of the lines, read ahead of the timing as offsets */

enum { GE_IDLE, GE_FILL, GE_FETCH, GE_N };
static const char *const ge_name[GE_N] = { "GE idle", "GE fills eDRAM", "GE reads RAM" };
static void ge_start(int mode)
{
    if (mode == GE_IDLE)
        return;
    sceGuStart(GU_DIRECT, glist);
    sceGuDisable(GU_TEXTURE_2D);
    if (mode == GE_FILL) {
        sceGuScissor(0, 0, 480, 272);
        sceGuEnable(GU_BLEND);
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
        for (int i = 0; i < 400; i++) {
            V *v = sceGuGetMemory(2 * sizeof *v);
            v[0] = (V){ 0, 0, 0 }, v[1] = (V){ 480, 272, 0 };
            sceGuColor(0x40102030);
            sceGuDrawArray(GU_SPRITES, GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
        }
    } else {
        sceGuScissor(0, 0, 1, 1);
        for (int i = 0; i < 60; i++)
            sceGuDrawArray(GU_TRIANGLES, GU_VERTEX_32BITF | GU_TRANSFORM_2D, 60000, 0, geo);
    }
    sceGuFinish();
}
static int ge_busy(void) { return sceGeDrawSync(1) != 0; } /* 1: peek; 0 is done */

static void walk(unsigned base, unsigned step, unsigned n)
{
    unsigned s = 0;
    for (unsigned i = 0; i < n; i++)
        s += *(volatile unsigned *)(base + i * step);
    sink = s;
}
static void walk_random(unsigned base, unsigned n)
{
    unsigned s = 0;
    for (unsigned i = 0; i < n; i++)
        s += *(volatile unsigned *)(base + order[i & (LINES - 1)]);
    sink = s;
}
static void write_words(unsigned base, unsigned step, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        *(volatile unsigned *)(base + i * step) = i;
}
static void vfpu_read(unsigned base, unsigned n)
{
    unsigned p = base;
    __asm__ volatile("vzero.q C010\n" ::);
    for (unsigned i = 0; i < n; i++, p += 16)
        __asm__ volatile("lv.q C000, 0(%0)\n vadd.q C010, C010, C000\n" :: "r"(p) : "memory");
}
static void vfpu_write(unsigned base, unsigned n)
{
    unsigned p = base;
    for (unsigned i = 0; i < n; i++, p += 16)
        __asm__ volatile("sv.q C010, 0(%0)\n" :: "r"(p) : "memory");
}

enum { T_LINE, T_WORD_UNC, T_RAND, T_WRITE_LINE, T_WRITE_UNC, T_VREAD, T_VWRITE, T_VREAD_UNC, T_N };
static const char *const t_name[T_N] = { "cached read, a line", "uncached read, a word", "cached random, a line", "cached write, a line",
                                         "uncached write, a word", "VFPU lv.q cached, a quad", "VFPU sv.q cached, a quad",
                                         "VFPU lv.q uncached, a quad" };
/* returns ns an access; *ok 0 when the GE had finished before the CPU did */
static unsigned run(int t, unsigned base, int ge, int *ok)
{
    unsigned best = ~0u, n = 0;
    *ok = 1;
    for (int pass = 0; pass < 5; pass++) {
        sceKernelDcacheWritebackInvalidateAll();
        ge_start(ge);
        unsigned t0 = sceKernelGetSystemTimeLow();
        unsigned u = base | 0x40000000;
        switch (t) {
        case T_LINE: n = LINES, walk(base, 64, n); break;
        case T_WORD_UNC: n = 65536, walk(u, 4, n); break;
        case T_RAND: n = LINES, walk_random(base, n); break;
        case T_WRITE_LINE: n = LINES, write_words(base, 64, n), sceKernelDcacheWritebackInvalidateRange((void *)base, BYTES); break;
        case T_WRITE_UNC: n = 65536, write_words(u, 4, n); break;
        case T_VREAD: n = BYTES / 16, vfpu_read(base, n); break;
        case T_VWRITE: n = BYTES / 16, vfpu_write(base, n), sceKernelDcacheWritebackInvalidateRange((void *)base, BYTES); break;
        case T_VREAD_UNC: n = 32768, vfpu_read(u, n); break;
        }
        unsigned dt = sceKernelGetSystemTimeLow() - t0;
        if (ge != GE_IDLE && !ge_busy())
            *ok = 0;
        sceGeDrawSync(0);
        if (dt < best)
            best = dt;
    }
    return (unsigned)((unsigned long long)best * 1000 / n);
}

/* straight-line code of 64 KB (four times the instruction cache): every line misses on every call */
static unsigned run_code(unsigned *cpu_write, unsigned exec, int ge)
{
    for (unsigned i = 0; i < CODE / 4; i++)
        cpu_write[i] = 0x24420001; /* addiu v0, v0, 1 */
    cpu_write[CODE / 4 - 2] = 0x03e00008; /* jr ra */
    cpu_write[CODE / 4 - 1] = 0;
    sceKernelDcacheWritebackInvalidateAll();
    sceKernelIcacheInvalidateAll();
    unsigned best = ~0u;
    for (int pass = 0; pass < 5; pass++) {
        ge_start(ge);
        unsigned t0 = sceKernelGetSystemTimeLow();
        for (int k = 0; k < 10; k++)
            ((void (*)(void))exec)();
        unsigned dt = sceKernelGetSystemTimeLow() - t0;
        sceGeDrawSync(0);
        if (dt < best)
            best = dt;
    }
    return (unsigned)((unsigned long long)best * 1000 / (10 * (CODE / 64)));
}

int main(void)
{
    unsigned size = sceGeEdramGetSize();
    unsigned char *ram = memalign(64, BYTES), *code = memalign(64, CODE);
    geo = memalign(64, 60000 * sizeof *geo);
    order = memalign(64, LINES * 4);
    printf("edc: eDRAM %x\n", size);
    if (size < 0x400000 || !ram || !code || !geo || !order) {
        printf("edc: needs the 4 MB mode (edk.prx) and memory\n");
        sceKernelSleepThread();
    }
    memset(ram, 1, BYTES);
    for (int i = 0; i < 60000; i++)
        geo[i] = (V){ 100 + i % 3, 100 + i / 3 % 3, 0 };
    for (unsigned i = 0; i < LINES; i++)
        order[i] = i * 64;
    for (unsigned i = LINES - 1, r = 12345; i; i--) {
        r = r * 1103515245 + 12345;
        unsigned j = (r >> 8) % (i + 1), x = order[i];
        order[i] = order[j], order[j] = x;
    }
    for (unsigned k = 0; k < BYTES / 4; k++)
        ((volatile unsigned *)0x44200000)[k] = 1;
    sceKernelDcacheWritebackInvalidateAll();
    sceGuInit();
    sceGuStart(GU_DIRECT, glist);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, 512);
    sceGuDispBuffer(480, 272, (void *)0x88000, 512);
    sceGuDepthBuffer((void *)0x110000, 512);
    sceGuOffset(2048 - 240, 2048 - 136);
    sceGuViewport(2048, 2048, 480, 272);
    sceGuScissor(0, 0, 480, 272);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuFinish();
    sceGuSync(0, 0);
    sceGuDisplay(GU_TRUE);
    for (int t = 0; t < T_N; t++)
        for (int g = 0; g < GE_N; g++) {
            int ok_r, ok_v;
            unsigned r = run(t, (unsigned)ram, g, &ok_r), v = run(t, 0x04200000, g, &ok_v);
            printf("edc: %-27s %-15s RAM %4u ns%s  eDRAM %4u ns%s\n", t_name[t], ge_name[g], r, ok_r ? "" : " (GE done early)", v,
                   ok_v ? "" : " (GE done early)");
        }
    fflush(stdout);
    printf("edc: code from RAM\n");
    for (int g = 0; g < GE_N; g++)
        printf("edc: instruction line, %-15s RAM   %4u ns\n", ge_name[g], run_code((unsigned *)code, (unsigned)code, g));
    printf("edc: code from eDRAM, cached address (may fault)\n");
    fflush(stdout);
    sceKernelDelayThread(300000);
    for (int g = 0; g < GE_N; g++)
        printf("edc: instruction line, %-15s eDRAM %4u ns\n", ge_name[g], run_code((unsigned *)0x44200000, 0x04200000, g));
    printf("edc: done\n");
    fflush(stdout);
    sceKernelSleepThread();
    return 0;
}
