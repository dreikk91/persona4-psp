/* edu.prx (user, from PSPLink, no game loaded): can the GE read vertices, indices, textures and CALLed lists from eDRAM,
   low half and high half, and what does it cost the CPU's cache misses? Every case draws the same picture; the
   picture's checksum against the RAM case says whether the GE read the right data. The last control changes one
   vertex in the high half and must give another checksum. Run edk.prx first for the 4 MB. */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspge.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <malloc.h>
PSP_MODULE_INFO("edu", 0, 1, 0);
PSP_HEAP_SIZE_KB(12 * 1024);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);

typedef struct { float u, v; unsigned colour; float x, y, z; } Vert;
enum { GRID = 12, NV = (GRID + 1) * (GRID + 1), NI = GRID * GRID * 6, TEX = 64 };
enum { P_RAM, P_LOW, P_HIGH, P_N };
static const char *const place_name[P_N] = { "RAM", "eDRAM low", "eDRAM high" };
static unsigned lists[2][1 << 16] __attribute__((aligned(64)));
static Vert v_ram[NV] __attribute__((aligned(64)));
static unsigned short i_ram[NI] __attribute__((aligned(64)));
static unsigned t_ram[TEX * TEX] __attribute__((aligned(64)));
/* uncached CPU addresses of the test data in eDRAM, 64 bytes aligned: past the frame buffers (0x110000) */
static unsigned base_of(int place) { return place == P_LOW ? 0x180000 : 0x280000; }
static void *at(int place, unsigned off)
{
    return place == P_RAM ? 0 : (void *)(0x44000000 + base_of(place) + off);
}
/* as the GE sees it: cached RAM is written back, eDRAM is addressed at 0x04000000 */
static void *ge_addr(int place, unsigned off) { return (void *)(0x04000000 + base_of(place) + off); }
static void put(int place, unsigned off, const void *src, unsigned n)
{
    if (place == P_RAM)
        sceKernelDcacheWritebackRange(src, n);
    else
        memcpy(at(place, off), src, n);
}
static unsigned hash_screen(void)
{
    const volatile unsigned *p = (const volatile unsigned *)0x44000000;
    unsigned h = 2166136261u;
    for (int y = 0; y < 272; y++)
        for (int x = 0; x < 480; x += 2)
            h = (h ^ p[y * 512 + x]) * 16777619u;
    return h;
}
enum { D_VERT = 1, D_INDEX = 2, D_TEX = 4, D_LIST = 8 };
static const Vert *vp[P_N];
static const unsigned short *ip[P_N];
static const unsigned *tp[P_N];
static const unsigned *lp[P_N];
static int hi_ok = 1;

static void setup(int place)
{
    vp[place] = place == P_RAM ? v_ram : ge_addr(place, 0);
    ip[place] = place == P_RAM ? i_ram : ge_addr(place, 0x10000);
    tp[place] = place == P_RAM ? t_ram : ge_addr(place, 0x20000);
    lp[place] = place == P_RAM ? lists[1] : ge_addr(place, 0x30000);
}
static unsigned *emit_list(unsigned *w, const Vert *v, const unsigned short *ix, int tri)
{
    unsigned type = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_INDEX_16BIT | GU_TRANSFORM_2D;
    *w++ = 0x12000000 | type;
    *w++ = 0x10000000 | ((unsigned)v >> 8 & 0xf0000);
    *w++ = 0x01000000 | ((unsigned)v & 0xffffff);
    *w++ = 0x10000000 | ((unsigned)ix >> 8 & 0xf0000);
    *w++ = 0x02000000 | ((unsigned)ix & 0xffffff);
    *w++ = 0x04000000 | GU_TRIANGLES << 16 | (unsigned)tri;
    *w++ = 0x0b000000; /* RET */
    return w;
}
static void frame(int what, int place)
{
    const Vert *v = what & D_VERT ? vp[place] : vp[P_RAM];
    const unsigned short *ix = what & D_INDEX ? ip[place] : ip[P_RAM];
    const unsigned *tx = what & D_TEX ? tp[place] : tp[P_RAM];
    sceGuStart(GU_DIRECT, lists[0]);
    sceGuClearColor(0);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexImage(0, TEX, TEX, TEX, tx);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    if (what & D_LIST) { /* the draw itself as a CALLed sub list at the place under test */
        unsigned *cpu = place == P_RAM ? lists[1] : at(place, 0x30000), *end = emit_list(cpu, v, ix, NI);
        if (place == P_RAM)
            sceKernelDcacheWritebackRange(lists[1], (char *)end - (char *)lists[1]);
        sceGuCallList(lp[place]);
    } else
        sceGuDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_INDEX_16BIT | GU_TRANSFORM_2D, NI, ix, v);
    sceGuFinish();
    sceGuSync(0, 0);
}
static void build(void)
{
    for (int y = 0; y <= GRID; y++)
        for (int x = 0; x <= GRID; x++) {
            Vert *q = &v_ram[y * (GRID + 1) + x];
            q->u = x * TEX / (float)GRID, q->v = y * TEX / (float)GRID;
            q->colour = 0xff000000 | (x * 20) | (y * 20) << 8 | ((x * y * 3) & 255) << 16;
            q->x = 20 + x * 36.0f + 4 * sinf(y * 0.7f), q->y = 10 + y * 20.0f + 3 * cosf(x * 0.9f), q->z = 0;
        }
    int n = 0;
    for (int y = 0; y < GRID; y++)
        for (int x = 0; x < GRID; x++) {
            int a = y * (GRID + 1) + x, b = a + 1, c = a + GRID + 1, d = c + 1;
            i_ram[n++] = a, i_ram[n++] = b, i_ram[n++] = c, i_ram[n++] = b, i_ram[n++] = d, i_ram[n++] = c;
        }
    for (int i = 0; i < TEX * TEX; i++)
        t_ram[i] = 0xff000000 | ((i * 37) & 255) | ((i * 91) & 255) << 8 | ((i / TEX * 8) & 255) << 16;
}
static void fill(int place)
{
    put(place, 0, v_ram, sizeof v_ram);
    put(place, 0x10000, i_ram, sizeof i_ram);
    put(place, 0x20000, t_ram, sizeof t_ram);
    setup(place);
}

/* bus contention: the GE draws the same large batch (PASSES times, off the screen's fill by a small scissor) while the CPU
   takes cache misses over a 4 MB RAM buffer. The GE reads vertices from RAM, eDRAM low or high. */
enum { BIG = 60000, WALK = 2 << 20 };
static Vert *big_ram;
static unsigned *walk;
static unsigned big_low_off, big_high_off;
static unsigned cpu_walk(int rounds)
{
    unsigned s = 0;
    volatile unsigned *w = (volatile unsigned *)walk;
    for (int r = 0; r < rounds; r++)
        for (unsigned i = 0; i < WALK / 4; i += 16) /* one read a 64-byte line: every read misses (buffer 2x the cache x 128) */
            s += w[i];
    return s;
}
static unsigned bench(int place, int draws, int rounds, unsigned *ge_us, unsigned *cpu_us, unsigned *sum)
{
    const void *v = place == P_RAM ? (void *)big_ram : (void *)(0x04000000 + (place == P_LOW ? big_low_off : big_high_off));
    sceGuStart(GU_DIRECT, lists[0]);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuScissor(0, 0, 1, 1); /* vertex work stays, the pixels go */
    sceGuEnable(GU_SCISSOR_TEST);
    for (int d = 0; d < draws; d++)
        sceGuDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TEXTURE_32BITF | GU_TRANSFORM_2D, BIG, 0, v);
    sceGuFinish();
    unsigned t0 = sceKernelGetSystemTimeLow();
    sceGuSync(1, 1); /* 1: the list's start; the GE runs while the CPU walks */
    unsigned c0 = sceKernelGetSystemTimeLow();
    *sum += cpu_walk(rounds);
    unsigned c1 = sceKernelGetSystemTimeLow();
    sceGuSync(0, 0);
    unsigned t1 = sceKernelGetSystemTimeLow();
    *ge_us = t1 - t0, *cpu_us = c1 - c0;
    return 0;
}

int main(int argc, char **argv)
{
    unsigned size = sceGeEdramGetSize();
    printf("edu: eDRAM size %x\n", size);
    hi_ok = size >= 0x400000;
    build();
    sceGuInit();
    sceGuStart(GU_DIRECT, lists[0]);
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
    setup(P_RAM);
    fill(P_RAM);
    for (int p = P_LOW; p < P_N; p++)
        if (p != P_HIGH || hi_ok)
            fill(p);
    unsigned ref = 0;
    static const struct { int bits; const char *name; } what[] = { { D_VERT, "vertices" }, { D_INDEX, "indices" }, { D_TEX, "texture" },
                                                                    { D_LIST, "CALLed list" }, { 15, "all four" } };
    frame(15, P_RAM);
    ref = hash_screen();
    frame(0, P_RAM);
    unsigned ref_direct = hash_screen();
    printf("edu: reference checksum (list) %08x, (direct) %08x\n", ref, ref_direct);
    for (unsigned w = 0; w < sizeof what / sizeof *what; w++)
        for (int p = P_RAM; p < P_N; p++) {
            if (p == P_HIGH && !hi_ok)
                continue;
            for (int rep = 0; rep < 3; rep++) {
                frame(what[w].bits, p);
                unsigned h = hash_screen(), want = (what[w].bits & D_LIST) ? ref : ref_direct;
                if (rep == 0 || h != want)
                    printf("edu: %-11s from %-10s rep %d checksum %08x %s\n", what[w].name, place_name[p], rep, h, h == want ? "OK" : "WRONG");
            }
        }
    /* control: one vertex in the place under test changed must change the checksum (else the test sees nothing) */
    for (int p = P_LOW; p < P_N; p++) {
        if (p == P_HIGH && !hi_ok)
            continue;
        Vert *v = (Vert *)at(p, 0);
        float old = v[NV / 2].x;
        v[NV / 2].x = old + 30;
        frame(D_VERT, p);
        unsigned h = hash_screen();
        v[NV / 2].x = old;
        printf("edu: control %s: moved vertex checksum %08x %s\n", place_name[p], h, h != ref_direct ? "differs, OK" : "SAME: the test is blind");
    }
    /* the bus test */
    big_ram = memalign(64, BIG * sizeof(Vert));
    walk = memalign(64, WALK);
    if (big_ram && walk) {
        for (int i = 0; i < BIG; i++) {
            Vert *q = &big_ram[i];
            *q = (Vert){ 0, 0, 0xffffffff, 100 + (i % 3) * 2, 100 + (i / 3 % 3) * 2, 0 };
        }
        memset(walk, 1, WALK);
        sceKernelDcacheWritebackAll();
        big_low_off = 0x200000 - 0x10000 - 0x1000; /* not used: the batch is too large for the free low part */
        unsigned bytes = BIG * sizeof(Vert);
        printf("edu: batch %u vertices, %u KB\n", BIG, bytes >> 10);
        int place_n = hi_ok ? 2 : 0; /* RAM and high: 1.4 MB of geometry only fits in the upper 2 MB */
        big_high_off = 0x200000;
        if (hi_ok)
            memcpy((void *)(0x44000000 + big_high_off), big_ram, bytes);
        unsigned sum = 0;
        static const int places[2] = { P_RAM, P_HIGH };
        for (int round = 0; round < 3; round++)
            for (int i = 0; i < place_n || i == 0; i++) {
                unsigned ge, cpu;
                bench(places[i], 8, 4, &ge, &cpu, &sum);
                printf("edu: GE vertices from %-10s: GE+wait %u us, CPU walk of %u lines %u us (%u ns a line)\n", place_name[places[i]], ge,
                       WALK / 64 * 4, cpu, cpu * 1000 / (WALK / 64 * 4));
                if (i + 1 >= place_n)
                    break;
            }
        /* the walk with the GE idle: what a miss costs without contention */
        unsigned c0 = sceKernelGetSystemTimeLow();
        sum += cpu_walk(4);
        unsigned c1 = sceKernelGetSystemTimeLow();
        printf("edu: CPU walk, GE idle: %u us (%u ns a line) [%u]\n", c1 - c0, (c1 - c0) * 1000 / (WALK / 64 * 4), sum & 1);
    } else
        printf("edu: no memory for the bus test\n");
    sceGuTerm();
    printf("edu: done\n");
    fflush(stdout);
    sceKernelSleepThread();
    return 0;
}
