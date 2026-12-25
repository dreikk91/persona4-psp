/* b879 (light build only, included by rwsky.c round skin.h): where a skin cache miss spends its time, and what became of
   the model before it. Every hook is a macro here, not a line in skin.h or skin_disk.h: their text is the key of the
   prepared files (skin_code_hash), and a changed key empties the folder on the memory stick.
     p4_sktrace 1 (default 0): one "SKT" line a miss, "LC" lines for the model's life (wraps below)
   SKT: geometry, its vertices, count, lit/normals; twin = another live entry holding the same vertices at another
   address (the RAM cache had the data); then us (and run cycles / memory stall cycles, in 1024) of: hash (the key),
   and in the reader open, seek, read (bytes), close, alloc (calls), copy (bytes), wb (cache writeback), free, total. */
int p4_sktrace = 0;
typedef struct { unsigned us, cyc, mem; } SkT;
static struct {
    int on, closed, n_alloc, twin;
    const void *g, *verts;
    int nv, lit, nrm;
    unsigned sample, bytes, copied;
    SkT t0, hash, open, seek, read, close, alloc, copy, wb, freed, end;
    char path[64];
} skt_rec;
static inline SkT sk_now(void)
{
    SkT t = { sceKernelGetSystemTimeLow(), ls_regs ? ls_regs[2] : 0, ls_regs ? ls_regs[4] : 0 };
    return t;
}
static inline void sk_add(SkT *to, SkT from)
{
    SkT n = sk_now();
    to->us += n.us - from.us, to->cyc += n.cyc - from.cyc, to->mem += n.mem - from.mem;
}
static void sk_miss(const void *g, const void *verts, int nv, unsigned sample, int lit, int nrm);
static void skin_key_parts(const char *when, const Geometry *g, int nbones);
#define SKIN_KEY_PARTS(...) ((void)(p4_sktrace ? skin_key_parts(__VA_ARGS__) : (void)0))
static void sk_path(const char *name)
{
    if (skt_rec.on && !skt_rec.open.us && !strncmp(name, "skin/", 5) && name[5] != 'b') {
        strncpy(skt_rec.path, name, sizeof skt_rec.path - 1);
        skt_rec.hash.us = 0, skt_rec.hash.cyc = skt_rec.hash.mem = 0;
        sk_add(&skt_rec.hash, skt_rec.t0);
    }
}
static __attribute__((noinline, cold)) void sk_done(void)
{
    skt_rec.on = 0;
    sk_add(&skt_rec.end, skt_rec.t0);
#define SK3(x) skt_rec.x.us, skt_rec.x.cyc >> 10, skt_rec.x.mem >> 10
    p4_log("SKT f%u g %x v %x n %d lit %d nrm %d twin %d %s bytes %u hash %u/%u/%u open %u/%u/%u seek %u read %u/%u/%u close %u\n", ge_queued + 1,
           (unsigned)skt_rec.g, (unsigned)skt_rec.verts, skt_rec.nv, skt_rec.lit, skt_rec.nrm, skt_rec.twin, skt_rec.path, skt_rec.bytes, SK3(hash), SK3(open), skt_rec.seek.us, SK3(read), skt_rec.close.us);
    p4_log("SKT2 at %u alloc %u/%u/%u x%d copy %u/%u/%u b%u wb %u/%u/%u free %u total %u/%u/%u\n", skt_rec.t0.us, SK3(alloc), skt_rec.n_alloc, SK3(copy), skt_rec.copied,
           SK3(wb), skt_rec.freed.us, SK3(end));
#undef SK3
}
#define SK_V(field_, expr_) ({ SkT t_ = { 0, 0, 0 }; int on_ = skt_rec.on; if (on_) t_ = sk_now(); __auto_type r_ = (expr_); if (on_) sk_add(&skt_rec.field_, t_); r_; })
#define SK_0(field_, expr_) ({ SkT t_ = { 0, 0, 0 }; int on_ = skt_rec.on; if (on_) t_ = sk_now(); expr_; if (on_) sk_add(&skt_rec.field_, t_); (void)0; })
/* the life of a model: file asked for, its RenderWare objects made, the unit's release, the model's end */
#define LC(...) ((void)(p4_sktrace ? p4_log("LC " __VA_ARGS__) : (void)0))
static unsigned lc_geo, lc_atomic, lc_in;
static void lc_geometry_gone(const void *g, int refs) { if (refs <= 1) LC("%u f%u geometry %x gone\n", sceKernelGetSystemTimeLow(), ge_queued + 1, (unsigned)g); }
void *__real_H_Cdvd_AcquireDirectory(const char *path, int mode);
void *__wrap_H_Cdvd_AcquireDirectory(const char *path, int mode)
{
    LC("%u f%u file asked %s\n", sceKernelGetSystemTimeLow(), ge_queued + 1, path);
    return __real_H_Cdvd_AcquireDirectory(path, mode);
}
void *__real_mdlCreateModelObjectFromResource(unsigned type, unsigned short id, void *res, unsigned flags);
void *__wrap_mdlCreateModelObjectFromResource(unsigned type, unsigned short id, void *res, unsigned flags)
{
    unsigned t = sceKernelGetSystemTimeLow();
    void *m = __real_mdlCreateModelObjectFromResource(type, id, res, flags);
    LC("%u f%u model %x type %u id %x created in %u us\n", t, ge_queued + 1, (unsigned)m, type, id, sceKernelGetSystemTimeLow() - t);
    return m;
}
int __real_mdlAdvanceAuxLoad(void *model);
int __wrap_mdlAdvanceAuxLoad(void *model)
{
    unsigned t = sceKernelGetSystemTimeLow(), g = lc_geo, a = lc_atomic;
    lc_in++;
    int r = __real_mdlAdvanceAuxLoad(model);
    lc_in--;
    LC("%u f%u model %x parse step: %d, %u us, geometries %u atomics %u\n", t, ge_queued + 1, (unsigned)model, r, sceKernelGetSystemTimeLow() - t, lc_geo - g, lc_atomic - a);
    return r;
}
void *__real_func_003c2630(int nv, int nt, unsigned format); /* RpGeometryCreate */
void *__wrap_func_003c2630(int nv, int nt, unsigned format)
{
    void *g = __real_func_003c2630(nv, nt, format);
    lc_geo++;
    if (lc_in) LC("%u f%u geometry %x v %d t %d format %x\n", sceKernelGetSystemTimeLow(), ge_queued + 1, (unsigned)g, nv, nt, format);
    return g;
}
void *__real_func_003c00e0(void); /* RpAtomicCreate */
void *__wrap_func_003c00e0(void) { lc_atomic++; return __real_func_003c00e0(); }
void __real_btlUnitReleaseModel(void *unit);
void __wrap_btlUnitReleaseModel(void *unit)
{
    LC("%u f%u unit %x releases its model\n", sceKernelGetSystemTimeLow(), ge_queued + 1, (unsigned)unit);
    __real_btlUnitReleaseModel(unit);
}
void __real_mdlDestroyModelObject(void *model);
void __wrap_mdlDestroyModelObject(void *model)
{
    unsigned t = sceKernelGetSystemTimeLow();
    LC("%u f%u model %x destroy\n", t, ge_queued + 1, (unsigned)model);
    __real_mdlDestroyModelObject(model);
}
#define mesh_scratch(n_) (SKIN_KEY_PARTS("draw", g, nbones), sk_miss(g, verts, g->numVertices, sample, lit, nrm), mesh_scratch(n_))
#define p4_path(name_) ({ const char *n_ = (name_); sk_path(n_); p4_path(n_); })
#undef malloc
#undef calloc
#undef memalign
#undef free
#define malloc(n_) (skt_rec.n_alloc++, SK_V(alloc, p4a_malloc(n_)))
#define calloc(a_, b_) (skt_rec.n_alloc++, SK_V(alloc, p4a_calloc(a_, b_)))
#define memalign(a_, n_) (skt_rec.n_alloc++, SK_V(alloc, p4a_memalign(a_, n_)))
#define free(p_) ({ SK_0(freed, p4a_free(p_)); if (skt_rec.on && skt_rec.closed) sk_done(); (void)0; })
#define memcpy(a_, b_, n_) ({ unsigned c_ = (n_); if (skt_rec.on && skt_rec.closed) { SK_0(copy, __builtin_memcpy(a_, b_, c_)); skt_rec.copied += c_; } else __builtin_memcpy(a_, b_, n_); (void)0; })
#define sceKernelDcacheWritebackRange(p_, n_) SK_0(wb, (sceKernelDcacheWritebackRange)(p_, n_))
#define sceIoOpen(p_, f_, m_) SK_V(open, (sceIoOpen)(p_, f_, m_))
#define sceIoLseek32(f_, o_, w_) SK_V(seek, (sceIoLseek32)(f_, o_, w_))
#define sceIoRead(f_, p_, n_) ({ int r2_ = SK_V(read, (sceIoRead)(f_, p_, n_)); skt_rec.bytes += skt_rec.on && r2_ > 0 ? r2_ : 0; r2_; })
#define sceIoClose(f_) ({ int r3_ = SK_V(close, (sceIoClose)(f_)); skt_rec.closed = skt_rec.on; r3_; })
