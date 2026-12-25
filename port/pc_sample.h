/* b845: program-counter samples of the running game (profiling builds; included by prof.h). Needs KUBridge and
   p4samp.prx (tools/pc_sample.py build) next to the EBOOT. Poke p4_pc_sample N: N samples, one every
   p4_pc_sample_period us, are written to pcs.bin in the game folder ("pc samples" in the log); tools/pc_sample.py report
   resolves them. The counters stay free (profmode o) and nothing but the alarm is added to the frame. 0: off. */
int p4_pc_sample = 0, p4_pc_sample_period = 500;
SceUID kuKernelLoadModule(const char *path, int flags, SceKernelLMOption *option);
static struct { volatile unsigned at, want, period; unsigned *pcs; } samp;
static void pc_sample_poll(void)
{
    static int loaded;
    if (!samp.pcs) {
        if (p4_pc_sample <= 0)
            return;
        unsigned n = p4_pc_sample;
        p4_pc_sample = 0;
        if (!loaded) {
            char path[128];
            strncpy(path, p4_path("p4samp.prx"), sizeof path - 1), path[sizeof path - 1] = 0;
            SceUID mod = kuKernelLoadModule(path, 0, NULL);
            char arg[16];
            unsigned a = (unsigned)&samp;
            arg[0] = 'p', arg[1] = 0;
            for (int i = 0; i < 8; i++)
                arg[2 + i] = "0123456789abcdef"[a >> (28 - 4 * i) & 15];
            arg[10] = 0;
            int status = 0, r = mod < 0 ? mod : sceKernelStartModule(mod, 11, arg, &status, NULL);
            p4_log("pc samples: module %08x start %08x status %d\n", mod, r, status);
            if (r < 0)
                return;
            loaded = 1;
        }
        if (!(samp.pcs = malloc(n * 4))) {
            p4_log("pc samples: no memory\n");
            return;
        }
        samp.at = 0, samp.period = p4_pc_sample_period, samp.want = n; /* want last: the alarm looks at it */
        return;
    }
    if (samp.at < samp.want)
        return;
    unsigned n = samp.at;
    samp.want = samp.at = 0;
    SceUID fd = sceIoOpen(p4_path("pcs.bin"), PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    int wrote = fd < 0 ? fd : sceIoWrite(fd, samp.pcs, n * 4);
    if (fd >= 0)
        sceIoClose(fd);
    free(samp.pcs), samp.pcs = 0;
    p4_log("pc samples: %u written %d\n", n, wrote);
}
