/* edk.prx (kernel, run from PSPLink, no game loaded): the GE eDRAM size before and after sceGeEdramSetSize(4 MB), then a
   proof that the upper 2 MB is memory of its own and not a mirror of the lower one. Writes over the screen. Prints to
   stdout (PSPLink). Started with an argument "2" it sets 2 MB back. */
#include <pspkernel.h>
#include <pspsysmem_kernel.h>
#include <stdarg.h>
PSP_MODULE_INFO("edk", PSP_MODULE_KERNEL, 1, 0);
PSP_NO_CREATE_MAIN_THREAD();

unsigned p4c_find_function(const char *module, const char *library, unsigned nid);
#define NID_HWSIZE 0xc576e897
#define NID_GETSIZE 0x1f6752ad
#define NID_SETSIZE 0x5baa5439

/* no newlib in a kernel module: %s %d %u %x %08x only */
static void say(const char *f, ...)
{
    static char b[320];
    int n = 0;
    va_list a;
    va_start(a, f);
    for (; *f && n < 300; f++) {
        if (*f != '%') { b[n++] = *f; continue; }
        f++;
        int width = 0;
        if (*f == '0') f++;
        while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
        if (*f == 's') { const char *p = va_arg(a, const char *); while (*p && n < 300) b[n++] = *p++; continue; }
        unsigned v = va_arg(a, unsigned), base = *f == 'x' ? 16 : 10;
        char t[12];
        int k = 0;
        if (*f == 'd' && (int)v < 0) b[n++] = '-', v = -v;
        do t[k++] = "0123456789abcdef"[v % base], v /= base; while (v);
        while (k < width) t[k++] = '0';
        while (k) b[n++] = t[--k];
    }
    va_end(a);
    sceIoWrite(1, b, n);
}
static unsigned find(unsigned nid)
{
    const char *libs[] = { "sceGe_driver", "sceGe_user", 0 };
    for (int i = 0; libs[i]; i++) {
        unsigned f = p4c_find_function("sceGE_Manager", libs[i], nid);
        if (f)
            return f;
    }
    return 0;
}

static int test(SceSize args, void *argp)
{
    int back = 0; /* "2" anywhere in the last argument */
    for (unsigned k = 1; k < args; k++)
        back |= ((const char *)argp)[k - 1] == ' ' || ((const char *)argp)[k - 1] == 0 ? ((const char *)argp)[k] == '2' : 0;
    say("edk: model %d\n", (int)sceKernelGetModel());
    int (*hw)(void) = (void *)find(NID_HWSIZE);
    int (*get)(void) = (void *)find(NID_GETSIZE);
    int (*set)(int) = (void *)find(NID_SETSIZE);
    say("edk: found hwsize %08x getsize %08x setsize %08x\n", (unsigned)hw, (unsigned)get, (unsigned)set);
    if (!get || !set)
        return 0;
    say("edk: before: hw %x size %x\n", hw ? (unsigned)hw() : 0, (unsigned)get());
    int r = set(back ? 0x200000 : 0x400000);
    say("edk: SetSize(%x) = %08x\n", back ? 0x200000 : 0x400000, r);
    say("edk: after: hw %x size %x\n", hw ? (unsigned)hw() : 0, (unsigned)get());
    if (back)
        return 0;
    /* alias probe: a word in the low half, another in the high half at the same offset, both read again */
    volatile unsigned *lo = (volatile unsigned *)0x44000000, *hi = (volatile unsigned *)0x44200000;
    unsigned off[] = { 0, 0x4, 0x1000, 0x88000, 0xff000, 0x1ffff0 };
    int alias = 0, bad = 0;
    for (int i = 0; i < 6; i++) {
        unsigned k = off[i] / 4;
        lo[k] = 0x11110000u | i, hi[k] = 0x22220000u | i;
        unsigned a1 = lo[k], b1 = hi[k];
        alias += a1 != (0x11110000u | i);
        bad += b1 != (0x22220000u | i);
        say("edk: offset %06x low reads %08x high reads %08x%s\n", off[i], a1, b1, a1 == b1 ? "  SAME" : "");
    }
    say("edk: alias mismatches: low overwritten %d, high not kept %d\n", alias, bad);
    /* the whole 4 MB with an address pattern, then read back: any mirror shows as a wrong word */
    volatile unsigned *all = (volatile unsigned *)0x44000000;
    unsigned wrong = 0, first = 0;
    for (unsigned k = 0; k < 0x400000 / 4; k++)
        all[k] = k * 2654435761u ^ 0x5bd1e995u;
    for (unsigned k = 0; k < 0x400000 / 4; k++)
        if (all[k] != (k * 2654435761u ^ 0x5bd1e995u)) {
            if (!wrong++)
                first = k * 4;
        }
    say("edk: 4 MB address pattern: %u wrong words%s%08x\n", wrong, wrong ? ", first at " : " ", wrong ? first : 0u);
    return 0;
}
static char keep[32];
static int thread_main(SceSize args, void *argp)
{
    return test(args, argp);
}
int module_start(SceSize args, void *argp)
{
    for (unsigned k = 0; k < sizeof keep; k++)
        keep[k] = k < args ? ((const char *)argp)[k] : 0;
    SceUID t = sceKernelCreateThread("edk", thread_main, 0x20, 0x2000, 0, 0);
    if (t >= 0)
        sceKernelStartThread(t, args < sizeof keep ? args : 0, keep);
    return 0;
}
int module_stop(SceSize args, void *argp) { return 0; }
