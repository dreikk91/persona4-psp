/* p4samp.prx: the kernel half of the program-counter sampler (port/pc_sample.h loads it; profiling sessions only, not
   part of the game). Started with "a path\0", then the address of the game's P4Samp as 8 hex digits. An alarm reads the
   PC the last exception interrupted (COP0 EPC) into the game's buffer; with no samples wanted it looks again every
   20 ms. Kernel addresses are the idle thread, interrupts and syscalls. */
#include <pspkernel.h>
PSP_MODULE_INFO("p4samp", PSP_MODULE_KERNEL, 1, 0);
PSP_NO_CREATE_MAIN_THREAD();
typedef struct { volatile unsigned at, want, period; unsigned *pcs; } P4Samp;
static P4Samp *job;

static SceUInt tick(void *arg)
{
    unsigned epc;
    (void)arg;
    __asm__ volatile("mfc0 %0, $14" : "=r"(epc));
    if (job->at >= job->want)
        return 20000;
    job->pcs[job->at++] = epc;
    return job->period;
}
int module_start(SceSize n, void *p)
{
    const char *s = p;
    unsigned i = 0, v = 0;
    while (i < n && s[i])
        i++;
    for (i++; i < n && s[i]; i++)
        v = v << 4 | (unsigned)(s[i] <= '9' ? s[i] - '0' : s[i] - 'a' + 10);
    if (v < 0x08800000 || v >= 0x0c000000)
        return 1;
    job = (P4Samp *)v;
    return sceKernelSetAlarm(20000, tick, 0) < 0;
}
int module_stop(SceSize n, void *p) { (void)n, (void)p; return 0; }
