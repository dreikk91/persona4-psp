/* me_bones.h (b840, experiment, OFF by default): hierarchy bone matrices on the Media Engine.
 *
 * p4_me_bones: 0 = CPU (p4_hanim_update as before), 1 = ME, skeleton topology read from DDR (the node info),
 *              2 = ME, topology kept in ME eDRAM (blocks taken with sceAudiocodecGetEDRAM, released before movies).
 * What moves: for hierarchies p4_hanim_update would update with lazy bone frames and the stock key conversion (or the
 * scale hook over it), the per-node key -> local matrix -> times parent. The SC still marks the frames lazy and
 * links the dirty root; it queues one job per hierarchy (parent matrix copied, the hook's two special keys converted
 * on the SC) and hands the whole queue to the ME in one MIST trigger (me_mist.h, ~126 us of kernel call).
 * When: at the frame's first draw (begin_frame); p4_me_bones_kick > 0 also hands it over during logic once that
 * many nodes are queued. Readers wait for it: lazy bone frames (flz_find), a hierarchy updated again or destroyed,
 * a child hierarchy on a queued parent, the pose update, skinning and shadows (MB_NEED), the present. With
 * p4_me_bones_wait 0 the SC waits right after the kick at the first draw (no reader can see an old pose);
 * 1 waits at the first reader (overlap with the world draw).
 * Sync with every firmware ME user: one semaphore taken around each __sceSasCore call (audio.c's p4_me_sas_enter/
 * leave) and each kick; a SAS call waits until the ME batch is done. Movies (video.c p4_me_video_begin/end) flush,
 * release the eDRAM and stop kicks; afterwards the boot word is checked and MIST re-installed if the firmware
 * re-booted the ME.
 * p4_me_bones_check N: every Nth batch is recomputed by the CPU path and compared (differing floats, max diff).
 * Needs KUBridge (ARK): without it the switch falls back to 0. */
#include <pspaudiocodec.h>
#include "me_mist.h"

int p4_me_bones = 0;
int p4_me_bones_wait = 0;
int p4_me_bones_kick = 0;
int p4_me_bones_budget = 1500; /* nodes per ME batch: the batch runs under the SAS lock, keep it near 4-5 ms */
int p4_me_bones_check = 0;

#define MB_JOBS 96
typedef struct __attribute__((aligned(64))) {
    unsigned out, key, stride, n;
    unsigned info, topo, build, pad0;
    int ov_i[2];
    unsigned pad1[2];
    float parent[16];
    float ov[2][16];
} MbJob;
_Static_assert(sizeof(MbJob) == 256, "MbJob");
static MbJob (*mb_q)[MB_JOBS]; /* [2][MB_JOBS], from the heap when first switched on (the BSS has no room) */
static const unsigned *(*mb_h)[MB_JOBS];
static unsigned mb_nj[2], mb_nodes[2];
static int mb_fill;              /* the queue being filled */
static int mb_fly = -1;          /* the queue the ME has, or -1 */
static volatile unsigned mb_fly_seq;
static SceUID mb_lock = -1;
static int mb_inited, mb_dead, mb_video, mb_recheck, mb_mode, mb_epoch;
extern volatile unsigned p4_io_epoch;

/* stats, per report */
static unsigned mbs_batches, mbs_kick_logic, mbs_jobs, mbs_nodes, mbs_not[6], mbs_flush[8], mbs_audio_waits;
static unsigned long long mbs_rec_us, mbs_prep_us, mbs_kcall_us, mbs_wait_us, mbs_lock_us, mbs_audio_us, mbs_me_cycles;
static unsigned mbs_audio_max, mbs_me_max, mbs_wait_max;
static unsigned mbs_chk_batches, mbs_chk_floats, mbs_chk_diff;
static float mbs_chk_max;
static unsigned mbs_init, mbs_reinit, mbs_edram_alloc, mbs_edram_release, mbs_topo_built, mbs_topo_miss;
enum { MBN_LAZY, MBN_CALLBACK, MBN_ALIGN, MBN_BIG, MBN_VIDEO, MBN_DEAD };
enum { MBF_LAZY, MBF_AGAIN, MBF_PARENT, MBF_DESTROY, MBF_POSE, MBF_NEED, MBF_PRESENT, MBF_FULL };

/* ---------- ME side (rules of me_mist.h: no libc, no syscalls, no VFPU) ---------- */
#pragma GCC push_options
#pragma GCC optimize("no-tree-loop-distribute-patterns", "no-jump-tables")
static void __attribute__((noinline)) mb_me_run(volatile MmBox *b)
{
    unsigned nj = b->n, jt = MM_KSEG0 | (b->kind & 0x1FFFFFFFU), nodes = 0;
    unsigned c0 = mm_count();
    mm_dcache_inv(jt, nj * sizeof(MbJob));
    for (unsigned j = 0; j < nj; j++) {
        const MbJob *J = (const MbJob *)(jt + j * sizeof(MbJob));
        unsigned n = J->n, stride = J->stride;
        const char *key = (const char *)(MM_KSEG0 | (J->key & 0x1FFFFFFFU));
        const unsigned *info = (const unsigned *)(MM_KSEG0 | (J->info & 0x1FFFFFFFU));
        unsigned char *topo = J->topo ? (unsigned char *)(MM_KSEG0 | J->topo) : 0;
        float *out = (float *)(MM_KSEG0 | (J->out & 0x1FFFFFFFU));
        mm_dcache_inv((unsigned)key, n * stride);
        if (!topo || J->build)
            mm_dcache_inv((unsigned)info, n * 16U);
        if (topo && J->build)
            for (unsigned i = 0; i < n; i++)
                topo[i] = (unsigned char)(info[i * 4 + 2] & 3U);
        const float *P = J->parent;
        const float *stack[64];
        int depth = 0;
        for (unsigned i = 0; i < n; i++, key += stride) {
            float l[12];
            unsigned lf;
            if ((int)i == J->ov_i[0] || (int)i == J->ov_i[1]) {
                const float *o = (int)i == J->ov_i[0] ? J->ov[0] : J->ov[1];
                l[0] = o[0], l[1] = o[1], l[2] = o[2], l[3] = o[4], l[4] = o[5], l[5] = o[6];
                l[6] = o[8], l[7] = o[9], l[8] = o[10], l[9] = o[12], l[10] = o[13], l[11] = o[14];
                lf = ((const unsigned *)o)[3];
            } else { /* hanim_node_vfpu's operations: 2x.., 1 - (2yy + 2zz) and so on */
                const float *q = (const float *)(key + 8), *t = (const float *)(key + 24);
                float x2 = q[0] + q[0], y2 = q[1] + q[1], z2 = q[2] + q[2], w2 = q[3] + q[3];
                float xx = x2 * q[0], xy = y2 * q[0], xz = z2 * q[0], yy = y2 * q[1], yz = z2 * q[1], zz = q[2] * z2;
                float wx = x2 * q[3], wy = y2 * q[3], wz = z2 * q[3];
                (void)w2;
                l[0] = 1.0f - (yy + zz), l[1] = xy + wz, l[2] = xz - wy;
                l[3] = xy - wz, l[4] = 1.0f - (xx + zz), l[5] = yz + wx;
                l[6] = xz + wy, l[7] = yz - wx, l[8] = 1.0f - (xx + yy);
                l[9] = t[0], l[10] = t[1], l[11] = t[2];
                lf = 3;
            }
            float *o = out + i * 16;
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++)
                    o[r * 4 + c] = l[r * 3] * P[c] + l[r * 3 + 1] * P[4 + c] + l[r * 3 + 2] * P[8 + c];
            for (int c = 0; c < 3; c++)
                o[12 + c] = l[9] * P[c] + l[10] * P[4 + c] + l[11] * P[8 + c] + P[12 + c];
            ((unsigned *)o)[3] = lf & ((const unsigned *)P)[3];
            o[7] = o[11] = o[15] = 0.0f;
            unsigned code = topo ? topo[i] : info[i * 4 + 2] & 3U;
            if (code == 0) P = o;
            else if (code == 1) { if (depth > 0) P = stack[--depth]; }
            else if (code == 2) { if (depth < 64) stack[depth++] = P; P = o; }
        }
        mm_dcache_wb((unsigned)out, n * 64U);
        if (topo && J->build)
            mm_dcache_wb((unsigned)topo, n);
        nodes += n;
    }
    b->result0 = mm_count() - c0;
    b->result1 = nodes;
}
#pragma GCC pop_options

/* ---------- ME eDRAM: topology bytes per hierarchy ---------- */
#define MB_EBLK 2
#define MB_TOPO 128
static unsigned long mb_ectx[MB_EBLK][65] __attribute__((aligned(64))); /* 520 bytes */
static unsigned mb_eaddr[MB_EBLK], mb_esize[MB_EBLK], mb_eblocks, mb_eused[MB_EBLK];
static struct { const unsigned *h; unsigned info, n, addr; } mb_topo[MB_TOPO];
static unsigned mb_ntopo;
static void mb_edram_release(void) /* lock held, ME idle */
{
    for (unsigned i = 0; i < mb_eblocks; i++)
        sceAudiocodecReleaseEDRAM(mb_ectx[i]), mbs_edram_release++;
    mb_eblocks = 0, mb_ntopo = 0;
}
static void mb_edram_alloc(void) /* lock held, ME idle */
{
    if (mb_eblocks)
        return;
    for (unsigned i = 0; i < MB_EBLK; i++) {
        memset(mb_ectx[i], 0, sizeof mb_ectx[i]);
        if (sceAudiocodecCheckNeedMem(mb_ectx[i], PSP_CODEC_MP3) < 0 || sceAudiocodecGetEDRAM(mb_ectx[i], PSP_CODEC_MP3) < 0 || !mb_ectx[i][3])
            break;
        mb_eaddr[i] = (unsigned)mb_ectx[i][3] & 0x1FFFFFFFU, mb_esize[i] = (unsigned)mb_ectx[i][4], mb_eused[i] = 0;
        mb_eblocks++, mbs_edram_alloc++;
    }
    mb_ntopo = 0;
}
static unsigned mb_topo_for(const unsigned *h, unsigned n, unsigned *build)
{
    unsigned info = h[4];
    for (unsigned i = 0; i < mb_ntopo; i++)
        if (mb_topo[i].h == h && mb_topo[i].info == info && mb_topo[i].n == n) {
            *build = 0;
            return mb_topo[i].addr;
        }
    unsigned need = (n + 63U) & ~63U; /* whole cache lines: the ME writes them back */
    for (unsigned b = 0; b < mb_eblocks && mb_ntopo < MB_TOPO; b++) {
        unsigned a = (mb_eaddr[b] + 63U) & ~63U;
        unsigned room = mb_eaddr[b] + mb_esize[b] - a;
        if (mb_eused[b] + need > room)
            continue;
        unsigned at = a + mb_eused[b];
        mb_eused[b] += need;
        mb_topo[mb_ntopo].h = h, mb_topo[mb_ntopo].info = info, mb_topo[mb_ntopo].n = n, mb_topo[mb_ntopo].addr = at, mb_ntopo++;
        *build = 1;
        mbs_topo_built++;
        return at;
    }
    mbs_topo_miss++;
    *build = 0;
    return 0;
}

/* ---------- SC: lock, kick, wait ---------- */
static inline unsigned mb_now(void) { return sceKernelGetSystemTimeLow(); }
/* b841: the ME sometimes takes a trigger late (s840b: batch 82 done after > 100 ms, the box says it ran in 156 us; the
   firmware's RPC word 0xbfc00600 read 0x100 afterwards, not our index). After MB_NUDGE_US without done the trigger is
   sent again with the same box (lock held: no SAS call in flight); the batch is idempotent, a second run writes the same
   matrices. Dead only after 1 s. */
#define MB_NUDGE_US 3000
static unsigned mbs_nudges, mbs_late_max, mb_stall_logs;
static void mb_stall_log(const char *who, unsigned seq, unsigned us)
{
    if (mb_stall_logs >= 8)
        return;
    mb_stall_logs++;
    p4_log("me bones: %s stall seq %u done %u after %u us: rpc %08x %08x status %08x irq %08x\n", who, seq, mm_box->done_seq, us,
           mm_kcall((void *)mm_k_peek, MM_PARAMS, 0), mm_kcall((void *)mm_k_peek, MM_PARAMS + 12, 0),
           mm_kcall((void *)mm_k_peek, MM_STATUS, 0), mm_kcall((void *)mm_k_peek, 0xbc100044U, 0));
}
/* spin until seq is done; locked: the caller holds mb_lock. 0 done, -1 gone */
static int mb_spin(unsigned seq, int locked, int audio)
{
    unsigned t0 = mb_now(), next = MB_NUDGE_US, nudged = 0;
    while (!mm_done(seq)) {
        unsigned w = mb_now() - t0;
        if (w > 1000000)
            return -1;
        if (w > next) {
            if (!locked)
                sceKernelWaitSema(mb_lock, 1, 0);
            if (!mm_done(seq)) {
                mb_stall_log(audio ? "audio" : "frame", seq, w);
                mm_kcall((void *)mm_k_trigger, MM_SYSCALL_INDEX, (unsigned)&mm_box_storage);
                mbs_nudges++, nudged = 1;
            }
            if (!locked)
                sceKernelSignalSema(mb_lock, 1);
            next = w + MB_NUDGE_US;
        }
        if (audio)
            sceKernelDelayThread(50);
    }
    if (nudged) {
        unsigned w = mb_now() - t0;
        if (w > mbs_late_max) mbs_late_max = w;
        if (mb_stall_logs < 8)
            p4_log("me bones: seq %u done after %u us\n", seq, w), mb_stall_logs++;
    }
    return 0;
}
/* caller holds mb_lock: the ME batch (if any) is finished afterwards */
static void mb_settle(int audio)
{
    if (!mb_fly_seq)
        return;
    unsigned t0 = mb_now();
    if (mb_spin(mb_fly_seq, 1, audio) < 0) {
        mb_dead = 1;
        p4_log("me bones: ME batch did not finish in 1 s, ME work off\n");
    }
    mb_fly_seq = 0;
    if (audio) {
        unsigned w = mb_now() - t0;
        mbs_audio_waits++, mbs_audio_us += w;
        if (w > mbs_audio_max) mbs_audio_max = w;
    }
}
void p4_me_sas_enter(void)
{
    if (mb_lock < 0)
        return;
    sceKernelWaitSema(mb_lock, 1, 0);
    mb_settle(1);
}
void p4_me_sas_leave(void)
{
    if (mb_lock >= 0)
        sceKernelSignalSema(mb_lock, 1);
}
static void mb_check(int q);
/* the batch in flight done: drop the SC's lines of its matrices, stats, check */
static void mb_wait(int why)
{
    if (mb_fly < 0)
        return;
    int q = mb_fly;
    unsigned t0 = mb_now();
    unsigned seq = mb_fly_seq;
    if (seq && mb_spin(seq, 0, 0) < 0) {
        mb_dead = 1;
        p4_log("me bones: wait gave up after 1 s, ME work off\n");
    }
    unsigned w = mb_now() - t0;
    mbs_wait_us += w;
    if (w > mbs_wait_max) mbs_wait_max = w;
    if (why >= 0)
        mbs_flush[why]++;
    for (unsigned j = 0; j < mb_nj[q]; j++)
        sceKernelDcacheInvalidateRange((void *)mb_q[q][j].out, mb_q[q][j].n * 64U);
    unsigned c = mm_box->result0;
    mbs_me_cycles += c;
    if (c > mbs_me_max) mbs_me_max = c;
    if (p4_me_bones_check > 0 && (mbs_batches % (unsigned)p4_me_bones_check) == 0)
        mb_check(q);
    mb_nj[q] = mb_nodes[q] = 0;
    mb_fly = -1;
}
static void mb_kick(void)
{
    int q = mb_fill;
    if (!mb_nj[q])
        return;
    mb_wait(-1); /* one batch on the ME at a time */
    unsigned t0 = mb_now();
    sceKernelDcacheWritebackAll(); /* the queue, the keys; the SC holds no line of the outputs afterwards */
    for (unsigned j = 0; j < mb_nj[q]; j++)
        sceKernelDcacheWritebackInvalidateRange((void *)mb_q[q][j].out, mb_q[q][j].n * 64U);
    unsigned t1 = mb_now();
    sceKernelWaitSema(mb_lock, 1, 0);
    mb_settle(0);
    unsigned t2 = mb_now();
    mb_fly_seq = mm_start(MM_CALL, (unsigned)mb_q[q], (unsigned)mb_me_run, mb_nj[q], 0);
    sceKernelSignalSema(mb_lock, 1);
    unsigned t3 = mb_now();
    mbs_prep_us += t1 - t0, mbs_lock_us += t2 - t1, mbs_kcall_us += t3 - t2;
    mbs_batches++, mbs_jobs += mb_nj[q], mbs_nodes += mb_nodes[q];
    mb_fly = q;
    mb_fill = q ^ 1;
}
static int mb_any; /* something queued or on the ME */
static void mb_flush(int why)
{
    if (!mb_any)
        return;
    mb_kick();
    mb_wait(why);
    mb_any = 0;
}
static int mb_pending(const void *h)
{
    for (int q = 0; q < 2; q++)
        if (q == mb_fill || q == mb_fly)
            for (unsigned j = 0; j < mb_nj[q]; j++)
                if (mb_h[q][j] == h)
                    return 1;
    return 0;
}
/* a reader of h's matrices (or of its parent's): wait for the ME when either is queued or in flight */
void p4_me_bones_need_why(const void *h, int why)
{
    if (!mb_any || !h)
        return;
    const unsigned *hh = h;
    if (mb_pending(h) || ((hh[0] & 1) && hh[6] && mb_pending((const void *)hh[6])))
        mb_flush(why);
}
void p4_me_bones_need(const void *h) { p4_me_bones_need_why(h, MBF_NEED); }
void p4_me_bones_pose(const void *h) { p4_me_bones_need_why(h, MBF_POSE); }

/* switching on, after movies and resume: MIST in place (lock held) */
static int mb_ready(void)
{
    if (mb_dead)
        return 0;
    if (!mb_q) {
        mb_q = memalign(64, 2 * sizeof *mb_q);
        mb_h = malloc(2 * sizeof *mb_h);
        if (!mb_q || !mb_h) {
            p4_log("me bones: no memory for the queues, ME work off\n");
            free(mb_q), free(mb_h), mb_q = 0, mb_h = 0;
            mb_dead = 1;
            return 0;
        }
        memset(mb_q, 0, 2 * sizeof *mb_q);
    }
    if (!mb_inited || mb_recheck || mb_epoch != (int)p4_io_epoch) {
        if (mb_lock < 0)
            mb_lock = sceKernelCreateSema("p4_me_bones", 0, 1, 1, 0);
        sceKernelWaitSema(mb_lock, 1, 0);
        mb_settle(0);
        int ok = 1;
        if (!mb_inited || mm_kcall((void *)mm_k_boot_word, 0, 0) != 0x20090003) {
            int r = mm_init();
            if (r < 0) {
                p4_log("me bones: MIST init %d (no KUBridge or unknown ME image), ME work off\n", r);
                mb_dead = 1, ok = 0;
            } else {
                mbs_init += !mb_inited, mbs_reinit += mb_inited;
                p4_log("me bones: MIST %s\n", mb_inited ? "re-installed (the firmware had re-booted the ME)" : "installed");
                mb_inited = 1;
                mb_eblocks = 0, mb_ntopo = 0; /* a reset ME: our blocks belong to the old firmware run */
            }
        }
        mb_recheck = 0, mb_epoch = (int)p4_io_epoch;
        sceKernelSignalSema(mb_lock, 1);
        if (!ok)
            return 0;
    }
    return 1;
}
int p4_me_movie_test = 0; /* test: N > 0 plays the attract movie (90 frames) before the next frame, N times, one a frame */
int p4_video_test_stem(const char *stem, unsigned frames);
/* the frame's first draw (im2d.h begin_frame) */
static void mb_frame_begin(void)
{
    if (p4_me_movie_test > 0) {
        p4_me_movie_test--;
        p4_log("me bones: movie test (mode %d, eDRAM blocks %u)\n", mb_mode, mb_eblocks);
        p4_video_test_stem("P4CTOP2", 90);
    }
    int want = mb_dead || mb_video ? 0 : p4_me_bones;
    if (want != mb_mode) {
        mb_flush(MBF_PRESENT);
        if (want && !mb_ready())
            want = 0;
        if (mb_inited) {
            sceKernelWaitSema(mb_lock, 1, 0);
            mb_settle(0);
            if (want == 2) mb_edram_alloc();
            else mb_edram_release();
            sceKernelSignalSema(mb_lock, 1);
        }
        p4_log("me bones: mode %d -> %d (eDRAM blocks %u)\n", mb_mode, want, mb_eblocks);
        mb_mode = want;
    }
    if (mb_any) {
        mb_kick();
        if (!p4_me_bones_wait)
            mb_flush(MBF_NEED);
    }
}
static void mb_present(void) { mb_flush(MBF_PRESENT); }

/* movies: video.c */
void p4_me_video_begin(void)
{
    mb_flush(MBF_PRESENT);
    mb_video = 1;
    if (mb_inited && mb_lock >= 0) {
        sceKernelWaitSema(mb_lock, 1, 0);
        mb_settle(0);
        mb_edram_release();
        sceKernelSignalSema(mb_lock, 1);
        if (mb_mode)
            p4_log("me bones: movie, eDRAM released, ME work paused\n");
    }
    mb_mode = 0; /* mb_frame_begin switches back (re-check, eDRAM again) */
}
void p4_me_video_end(void)
{
    mb_video = 0;
    mb_recheck = 1;
}

/* p4_hanim_update: queue h for the ME; 1 when taken (the caller then only marks the frames) */
static int mb_take(const unsigned *h, const Matrix *parent, const char *key, int stride, int n, void (*k2m)(Matrix *, const char *),
                   const char *hook_a, const char *hook_b)
{
    unsigned t0 = mb_now();
    if ((unsigned)n > 256 || !n) { mbs_not[MBN_BIG]++; return 0; }
    if ((h[2] & 63) || (stride & 3)) { mbs_not[MBN_ALIGN]++; return 0; }
    int q = mb_fill;
    if (mb_nj[q] == MB_JOBS || mb_nodes[q] + (unsigned)n > (unsigned)p4_me_bones_budget) {
        mbs_flush[MBF_FULL]++;
        mb_kick(); /* the ME takes this one; the next queue fills meanwhile */
        q = mb_fill;
    }
    MbJob *J = &mb_q[q][mb_nj[q]];
    J->out = h[2], J->key = (unsigned)key, J->stride = (unsigned)stride, J->n = (unsigned)n, J->info = h[4];
    J->build = 0;
    J->topo = mb_mode == 2 ? mb_topo_for(h, (unsigned)n, &J->build) : 0;
    memcpy(J->parent, parent, 64);
    J->ov_i[0] = J->ov_i[1] = -1;
    const char *ka[2] = { hook_a, hook_b };
    for (int k = 0; k < 2; k++)
        if (ka[k]) {
            int i = (int)((ka[k] - key) / stride);
            if (i >= 0 && i < n && key + i * stride == ka[k]) {
                k2m((Matrix *)J->ov[k], ka[k]);
                J->ov_i[k] = i;
            }
        }
    mb_h[q][mb_nj[q]] = h;
    mb_nj[q]++, mb_nodes[q] += (unsigned)n;
    mb_any = 1;
    if (p4_me_bones_kick > 0 && mb_nodes[q] >= (unsigned)p4_me_bones_kick && mb_fly < 0) {
        mbs_kick_logic++;
        mb_kick();
    }
    mbs_rec_us += mb_now() - t0;
    return 1;
}

/* p4_hanim_update's branch: 1 when h went to the ME queue (its bone frames are marked lazy here, as the C path does) */
int p4_me_bones_take(unsigned *h, const void *parent, const char *key, int stride, int n, void *k2m_, int lazy)
{
    if (!mb_mode || mb_video || mb_dead) {
        mbs_not[MBN_VIDEO] += mb_mode != 0;
        return 0;
    }
    void (*k2m)(Matrix *, const char *) = (void (*)(Matrix *, const char *))k2m_;
    const char *hook_a = 0, *hook_b = 0;
    if (!lazy) { mbs_not[MBN_LAZY]++; return 0; }
    if (!hanim_convertible(k2m_) && !hanim_hook_stock(k2m_, &hook_a, &hook_b)) { mbs_not[MBN_CALLBACK]++; return 0; }
    if (!mb_take(h, (const Matrix *)parent, key, stride, n, k2m, hook_a, hook_b))
        return 0;
    const unsigned *info = (const unsigned *)h[4];
    for (int i = 0; i < n; i++, info += 4) {
        unsigned char *f = (unsigned char *)info[3];
        if (f) {
            if (p4_frame_census)
                fc_mark(f);
            f[3] = (f[3] & ~(4 | FRAME_FRESH)) | 8 | FRAME_LAZY;
            flz_nodes++;
        }
    }
    return 1;
}
/* top of p4_hanim_update: h queued again, or its parent hierarchy queued */
void p4_me_bones_update_begin(const unsigned *h)
{
    if (mb_pending(h))
        mb_flush(MBF_AGAIN);
    else if ((h[0] & 1) && h[6] && mb_pending((const void *)h[6]))
        mb_flush(MBF_PARENT);
}
void p4_me_bones_flush(int why) { mb_flush(why); }

/* validation: the CPU path (hanim_node_vfpu / hanim_mul) on the same keys, against what the ME wrote */
static Matrix *mb_ref; /* 256, heap, on the first check */
static void mb_check(int q)
{
    if (!mb_ref && !(mb_ref = memalign(64, 256 * sizeof(Matrix))))
        return;
    mbs_chk_batches++;
    for (unsigned j = 0; j < mb_nj[q]; j++) {
        const MbJob *J = &mb_q[q][j];
        Matrix parent0 __attribute__((aligned(16)));
        memcpy(&parent0, J->parent, 64);
        const Matrix *parent = &parent0, *stack[64];
        int depth = 0;
        const char *key = (const char *)J->key;
        const unsigned *info = (const unsigned *)J->info;
        for (unsigned i = 0; i < J->n; i++, key += J->stride) {
            Matrix local __attribute__((aligned(16)));
            if ((int)i == J->ov_i[0] || (int)i == J->ov_i[1]) {
                memcpy(&local, J->ov[(int)i == J->ov_i[0] ? 0 : 1], 64);
                hanim_mul(&mb_ref[i], &local, parent);
            } else
                hanim_node_vfpu(&mb_ref[i], &local, key, parent);
            switch (info[i * 4 + 2] & 3) {
            case 0: parent = &mb_ref[i]; break;
            case 1: if (depth > 0) parent = stack[--depth]; break;
            case 2: if (depth < 64) stack[depth++] = parent; parent = &mb_ref[i]; break;
            default: break;
            }
        }
        const float *me = (const float *)J->out, *cpu = &mb_ref[0].right.x;
        for (unsigned k = 0; k < J->n * 16; k++) {
            if ((k & 3) == 3)
                continue;
            float d = me[k] - cpu[k];
            if (d < 0) d = -d;
            float s = cpu[k] < 0 ? -cpu[k] : cpu[k];
            mbs_chk_floats++;
            if (d > 1e-4f * (s > 1 ? s : 1)) mbs_chk_diff++;
            if (d > mbs_chk_max) mbs_chk_max = d;
        }
    }
}

static void mb_report(void)
{
    if (!mb_mode && !mbs_batches && !mbs_init)
        return;
    unsigned b = mbs_batches ? mbs_batches : 1;
    p4_log("me bones mode %d wait %d kick %d: batches %u (logic %u) jobs %u nodes %u; not taken: lazy %u callback %u align %u big %u video %u\n",
           mb_mode, p4_me_bones_wait, p4_me_bones_kick, mbs_batches, mbs_kick_logic, mbs_jobs, mbs_nodes, mbs_not[MBN_LAZY], mbs_not[MBN_CALLBACK],
           mbs_not[MBN_ALIGN], mbs_not[MBN_BIG], mbs_not[MBN_VIDEO]);
    p4_log("me bones flushes: lazy %u again %u parent %u destroy %u pose %u need %u present %u full %u\n", mbs_flush[MBF_LAZY],
           mbs_flush[MBF_AGAIN], mbs_flush[MBF_PARENT], mbs_flush[MBF_DESTROY], mbs_flush[MBF_POSE], mbs_flush[MBF_NEED],
           mbs_flush[MBF_PRESENT], mbs_flush[MBF_FULL]);
    p4_log("me bones us per batch: record %u prep %u lock %u kcall %u wait %u (max %u); ME %u us (max %u); audio waits %u avg %u max %u us; nudges %u late max %u us\n",
           (unsigned)(mbs_rec_us / b), (unsigned)(mbs_prep_us / b), (unsigned)(mbs_lock_us / b), (unsigned)(mbs_kcall_us / b),
           (unsigned)(mbs_wait_us / b), mbs_wait_max, (unsigned)(mbs_me_cycles / b / 333), mbs_me_max / 333, mbs_audio_waits,
           mbs_audio_waits ? (unsigned)(mbs_audio_us / mbs_audio_waits) : 0, mbs_audio_max, mbs_nudges, mbs_late_max);
    p4_log("me bones check %d: batches %u floats %u differing %u max diff %d/1000000 | eDRAM blocks %u alloc %u release %u topo %u built %u miss %u | "
           "init %u reinit %u dead %d\n", p4_me_bones_check, mbs_chk_batches, mbs_chk_floats, mbs_chk_diff, (int)(mbs_chk_max * 1000000),
           mb_eblocks, mbs_edram_alloc, mbs_edram_release, mb_ntopo, mbs_topo_built, mbs_topo_miss, mbs_init, mbs_reinit, mb_dead);
    mbs_batches = mbs_kick_logic = mbs_jobs = mbs_nodes = mbs_audio_waits = 0;
    memset(mbs_not, 0, sizeof mbs_not), memset(mbs_flush, 0, sizeof mbs_flush);
    mbs_rec_us = mbs_prep_us = mbs_kcall_us = mbs_wait_us = mbs_lock_us = mbs_audio_us = mbs_me_cycles = 0;
    mbs_audio_max = mbs_me_max = mbs_wait_max = mbs_nudges = mbs_late_max = 0;
    mbs_chk_batches = mbs_chk_floats = mbs_chk_diff = 0, mbs_chk_max = 0;
    mbs_edram_alloc = mbs_edram_release = mbs_topo_built = mbs_topo_miss = mbs_init = mbs_reinit = 0;
}
