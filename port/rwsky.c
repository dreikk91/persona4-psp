/* The hardware half of RenderWare's PS2 driver, on the PSP. A function here named after a retail
   address replaces that address for C and reassembled code alike. */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <psppower.h>
#include <pspsuspend.h>
#include <pspdmac.h>
#include <pspgu.h>
#include <pspge.h>
#include <pspgum.h>
#include <pspctrl.h>
#include <pspiofilemgr.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include <math.h>
#include "swizzle.h"
/* b446: the functions every drawn atomic runs through, kept together in one block of code (the profile:
   ~84 instruction-cache misses an atomic, the code spread over the whole renderer) */
#ifdef P4_PGO_USE /* b627: the profile places them (psp_hw_debug.py pgo_order), split like the others */
#define P4_HOT
#else
#define P4_HOT __attribute__((section(".text.p4hot")))
#endif

#define R32(a) (*(volatile unsigned *)((a) + P4_K))
#define R8(a) (*(volatile unsigned char *)((a) + P4_K))
#define G32(off) (*(volatile int *)(P4_GP + (off)))

#define SCREEN_W 480
#define SCREEN_H 272
#define STRIDE 512

void p4_log(const char *fmt, ...);

/* Allegrex counters per section of the render thread (PSPLINK "profmode t" then "reset" before ldstart; the kernel keeps
   them per thread, sceKernelReferThreadProfiler gives a user-readable block). Words 0x04..0x4C in PSPTEK's order.
   Sections nest and are inclusive; "frame" runs present to present. */
typedef struct KwlnTask KwlnTask;
struct KwlnTask {
    char name[0x18];
    int nameSum;
    unsigned flags;
    int unk20;
    unsigned unk24, unk28;
    unsigned short unk2C, unk2E;
    void *update, *destroy;
    unsigned char *work;
    KwlnTask *listNext;
};
extern KwlnTask *iGpffffba04, *iGpffffba14;
extern char D_00710568[];
void kAssertFail(const void *file, unsigned line);
int kwlnTaskRunUpdate(KwlnTask *task);
/* p4_shuffle_force_bonus (census FIXES in btlShuffleBonusRoll): 1 = Shuffle Time's Arcana Chance roll always passes
   once the game's flags allow it. 0: the retail roll. */
int p4_shuffle_force_bonus = 0;
#include "ge_prof.h" /* b711 p4_ge_prof: the GE's own time (its hooks sit in prof.h's sections) */
#include "prof.h" /* the profiler and the task runner */
#include "light_prof.h" /* b868: a release build's frame and field pass counters */
#include "arena.h" /* b376: the caches' own memory */
/* b840 p4_me_bones (me_bones.h, included after hanim.h): bone matrices on the Media Engine, readers wait here */
static int mb_any, mb_mode, mb_video, mb_dead;
static void mb_frame_begin(void);
static void mb_present(void);
static void mb_report(void);
void p4_me_bones_need(const void *h);
void p4_me_bones_need_why(const void *h, int why);
void p4_me_bones_flush(int why);
void p4_me_bones_update_begin(const unsigned *h);
int p4_me_bones_take(unsigned *h, const void *parent, const char *key, int stride, int n, void *k2m, int lazy);
#define MB_NEED(h) do { if (mb_any) p4_me_bones_need(h); } while (0)
static void disk_jobs_reap(void); /* b535 disk_jobs.h */
void p4_backtrace(void);

/* DI/EI wrappers: game code runs in threads, nothing here races an interrupt handler yet. */
int func_0042ba20(void) { return 0; }
int func_0042ba70(void) { return 0; }

/* The shadow pass has no vblank interrupt to hang off here. */
int FldShadow_InstallIntcHandler(void) { return 1; }

/* Everything RenderWare reads from a raster, at its retail offsets. */
typedef struct {
    void *parent;
    unsigned char *cpPixels, *palette;
    int width, height, depth, stride;
    short nOffsetX, nOffsetY;
    unsigned char cType, cFlags, privateFlags, cFormat;
    unsigned char *originalPixels;
    int originalWidth, originalHeight, originalStride;
} Raster;

enum { TYPE_ZBUFFER = 1, TYPE_CAMERA = 2, TYPE_MASK = 7, DONT_ALLOCATE = 0x80 };

/* CPU/GE pipeline: the GE draws frame N while the CPU builds frame N+1 in the other list and pool half. Frame N is
   shown once its list is done, so the picture is one frame later than the game state. b72: CPU 59 ms then GE 16 ms
   one after the other. 0: build, finish, wait, show, as b75. Default 1 since b98: b97 on the PSP, Heaven 117 -> 101 ms,
   Dojima's room 74 -> 57 ms, no flicker. */
int p4_pipeline = 1;
/* b325: two frame lists of LIST_WORDS each, on the heap (allocated in func_003fe700). They were 64 K words in .bss
   with nothing bounding a frame: battles with fog wrote up to 67927 words and ran over the following memory (crashes in
   btlUnitColorPacketUpdate and sdkOtFlushBuckets with garbage pointers). Draws are now refused near the end
   (list_room).
   b721 (issue #38): b632 still wrote a battle list 101 words past its end (frame 1961: 131173 of 131072) and then
   crashed in mdlSyncAtomicMatFx on a frame pointer that held a GE word (BadVAddr 3d0289f7, a VIEWD command); the
   frames before it refused the battle menu (it flashed). list_room kept 4096 words for "the next draw", but world
   sectors were never checked, the 2D drawn after the scene was refused first, wd_flush emitted its queue unchecked
   and a sceGuGetMemory block (Im3D vertices, static world cuts, late copies) could be any size. Now 3D draws stop
   LIST_RESERVE words before the end, so the 2D drawn after the scene still fits; 2D draws stop LIST_TAIL words before
   the end; no check hands out the tail: it holds the bounded state words written between two checks and the frame's
   last words. A sceGuGetMemory block that would pass the 3D limit comes from the top of the frame's vertex pool
   instead (list_spill). */
enum { LIST_WORDS = 128 * 1024, LIST_RESERVE = 16 * 1024, LIST_TAIL = 4096 };
#ifdef P4_HW_PROFILE
/* b721 diagnostic: the limits as if the frame list held only this many words (0: LIST_WORDS), to run them in PPSSPP */
int p4_exp_list_cap = 0;
#define LIST_CAP ((unsigned)(p4_exp_list_cap > 2 * LIST_RESERVE && p4_exp_list_cap < LIST_WORDS ? p4_exp_list_cap : LIST_WORDS))
#else
#define LIST_CAP LIST_WORDS
#endif
static unsigned (*list_store)[LIST_WORDS];
static unsigned *list;
static unsigned list_refused_draws;
static void *draw_buffer;
/* Frameskip (b147). The game advances a fixed 1/30 s a frame (iGpffff8040 = 0x3D088889): at 15 FPS it ran at half
   speed. When the game falls behind real time by more than half a tick, the next frame runs its logic and draws
   nothing: camera begin and clear, 2D, atomics, world sectors and Im3D return at once, and present neither waits nor
   flips. p4_frameskip: 0 off, else on; p4_frameskip_max: skipped frames in a row. */
int p4_frameskip = 1, p4_frameskip_max = 2; /* b147 Heaven: off 15 FPS at 50% speed; on 11-14 FPS at ~98% speed */
#ifdef P4_HW_PROFILE
int p4_frameskip_force = 0; /* b407: 1 skips every other tick whatever the time (to profile undrawn ticks in PPSSPP) */
#else
#define p4_frameskip_force 0
#endif
#ifdef P4_HW_PROFILE
int p4_slow_us = 0; /* b408: each drawn tick waits this long (PPSSPP at PSP speed: about 35000 gives 15 FPS with frameskip) */
#else
#define p4_slow_us 0
#endif
static int skip_frame, skip_run, skip_cap = 2;
static int skip_debt_us;
static unsigned skip_last_us, skipped_frames, skip_ticks;
#define SKIPPING (skip_frame)
int p4_skipping(void) { return skip_frame; }
/* Skip preparation only after the shared tick has selected an undrawn frame. */
int p4_font_skip = 0, p4_calendar_skip = 0;
static unsigned font_glyphs_skipped, calendar_ticks_skipped;
/* b846: 2D work on ticks frameskip leaves undrawn. Bit 1 p4_ot_prim_draw steps over a run of quads without reading or
   copying it, bit 2 the field party panel steps its row motions but builds no sprites, bit 4 the field colour filter
   advances its blend but queues one node (its state callbacks) instead of 56 quads. 0: as b845. */
int p4_skip_2d = 0;
int p4_skip_2d_now(int bit) { return (p4_skip_2d & bit) && skip_frame; }
/* b846 p4_filter_keep: the field colour filter's 224 vertex colours stay when nothing they depend on has changed (no
   blend running, same entry, brightness, scale and table); only the nodes are queued. 0: rebuilt every tick. */
int p4_filter_keep = 0;
int p4_filter_same(int entry, float blend, int brightness, int scale, const void *table)
{
    static int key_entry = -1, key_brightness, key_scale;
    static const void *key_table;
    if (!p4_filter_keep || blend < 1.0f) {
        key_entry = -1;
        return 0;
    }
    if (entry == key_entry && brightness == key_brightness && scale == key_scale && table == key_table)
        return 1;
    key_entry = entry, key_brightness = brightness, key_scale = scale, key_table = table;
    return 0;
}
int p4_font_skip_prepare(void)
{
    if (!p4_font_skip || !skip_frame) return 0;
    font_glyphs_skipped++;
    return 1;
}
int p4_calendar_skip_prepare(void)
{
    if (!p4_calendar_skip || !skip_frame) return 0;
    calendar_ticks_skipped++;
    return 1;
}

/* b278 (census FIXES in mdlAdvanceModel): in an undrawn tick skip what the next drawn tick rebuilds from scratch.
   Bits: 1 root frame + attached model matrices, 2 effect transforms, 4 child models' indexed matrices. 0: as b277. */
int p4_skip_model_lite = 7; /* b279 default: Heaven -3..4 ms CPU (b278 A/B), picture unchanged */
int p4_tick_lite(int bit) { return (p4_skip_model_lite & bit) && skip_frame; }
/* Issue #48: bit 1 skips the model's root frame only when the frame already holds this matrix. Game logic reads frame
   LTMs between drawn ticks too: a social-link NPC's "!" is placed once at actor init from its head bone, and a model
   whose root was never written (its ticks so far all undrawn) gave a model-space head (bubble near the room origin). */
int p4_root_lite_last;
int p4_root_lite(void *frame, const void *matrix)
{
    const float *f = (const float *)((char *)frame + 16), *m = matrix;
    int same = p4_tick_lite(1);
    for (int k = 0; same && k < 15; k++)
        if ((k & 3) != 3 && f[k] != m[k])
            same = 0;
    return p4_root_lite_last = same;
}
/* b198: avoid audited render-only preparation in undrawn ticks. OT callbacks, animation,
 * blend tracks, child/effect progression and queue construction still execute. */
int p4_skip_visual_bits = 7; /* bit 1: material draw-pass walks, bit 2: model material tint, bit 4: plain PTank prep */
static unsigned skip_visual_passes, skip_visual_colors, skip_visual_particles;
int p4_skip_visual_prep(int kind)
{
    if (!skip_frame || !(p4_skip_visual_bits & kind)) return 0;
    if (kind == 1) skip_visual_passes++;
    if (kind == 2) skip_visual_colors++;
    if (kind == 4) skip_visual_particles++;
    return 1;
}
/* b287 (census FIXES in mdlEffectFlushTreeFrame): an effect child's draw callback (kind table +0x0C) left out in an
   undrawn tick. Shuffle Time runs its effect tree three times a presented frame (docs/shuffle_time_perf.md).
   0: as b286. */
int p4_fx_skip_draw = 0;
static unsigned fx_draws_skipped;
int p4_fx_draw_skipped(void)
{
    if (!skip_frame || !p4_fx_skip_draw) return 0;
    fx_draws_skipped++;
    return 1;
}
static void skip_visual_report(unsigned frames)
{
    if (p4_font_skip || p4_calendar_skip || font_glyphs_skipped || calendar_ticks_skipped)
        p4_log("UI skip font %d glyphs %u calendar %d ticks %u per %u drawn frames\n",
               p4_font_skip, font_glyphs_skipped, p4_calendar_skip, calendar_ticks_skipped, frames);
    font_glyphs_skipped = calendar_ticks_skipped = 0;

    p4_log("skip visual bits %d: passes %u colors %u particles %u per %u frames; fx skip draw %d: %u\n",
           p4_skip_visual_bits, skip_visual_passes, skip_visual_colors, skip_visual_particles, frames, p4_fx_skip_draw, fx_draws_skipped);
    skip_visual_passes = skip_visual_colors = skip_visual_particles = fx_draws_skipped = 0;
}

/* b183: mdlUpdateDrawState (census FIXES) takes its no-shadow path in a frame frameskip leaves undrawn; 0: as b182 */
int p4_shadow_skip_on = 1;
static unsigned shadow_skips;
int p4_shadow_skip(void)
{
    int skip = p4_shadow_skip_on && skip_frame;
    shadow_skips += skip;
    return skip;
}
/* b217 p4_fpu_chop: the EE's FPU rounds toward zero (PCSX2 "Chop"); the PSP's rounds to nearest. Izanagi (the PC port
   of the same decompilation, docs/porting.md "EE float mode") runs all game code in round-toward-zero and names the
   boss fight's 180-degree quaternion among what depends on it. 1: FCR31 rounding mode toward zero on the game thread
   (set once a frame here, the thread that runs the game's ticks); 3: also flush denormals (FS); 0: nearest, as before. */
int p4_fpu_chop = 0;
static void fpu_mode_apply(void)
{
    unsigned fcr, want;
    __asm__ volatile("cfc1 %0, $31" : "=r"(fcr));
    want = (fcr & ~(3u | 1u << 24 | 0x1f << 7)) | (p4_fpu_chop & 1) | (p4_fpu_chop & 2 ? 1u << 24 : 0); /* traps stay off */
    if (want != fcr)
        __asm__ volatile("ctc1 %0, $31" : : "r"(want));
}
static void skip_decide(int cap)
{
    fpu_mode_apply();
    unsigned now = sceKernelGetSystemTimeLow();
    int target = cap * 16683;
    if (skip_last_us) {
        skip_debt_us += (int)(now - skip_last_us) - target;
        if (skip_debt_us > 3 * target) /* a load or a stall: do not race to catch up */
            skip_debt_us = 3 * target;
        if (skip_debt_us < -target)
            skip_debt_us = -target;
    }
    skip_last_us = now;
    skip_ticks++;
    if (p4_frameskip_force) { /* b407 diagnostic: every other tick undrawn, as on the PSP at 15 FPS (PPSSPP keeps up) */
        skip_frame = skip_run == 0;
        skip_run = skip_frame;
    } else if (p4_frameskip && skip_debt_us > target / 2 && skip_run < p4_frameskip_max) {
        skip_frame = 1;
        skip_run++;
    } else {
        skip_frame = 0;
        skip_run = 0;
    }
    if (p4_slow_us > 0 && !skip_frame) { /* b408: a drawn tick as slow as on the PSP; frameskip then follows by itself */
        while ((int)(sceKernelGetSystemTimeLow() - now) < p4_slow_us)
            ;
    }
}
static int pipe_set, pipe_peak_v, pipe_peak_i, pipe_peak_t, pipe_peak_top; /* b817: _t vertex_used + flat_taken, _top flat_taken */
extern int ge_list_executed[];
/* Frame lists finished by the CPU and reached by the GE. Not sceGeListSync on the list id: a finished list frees its
   id and the next sceGuStart gets it again, so the sync waited on the new, unfinished list (b76: black screen, main
   thread in GELISTSYNC for good in PPSSPP). */
static unsigned ge_queued;
static volatile unsigned ge_finished;
/* b120 Heaven: p4flip polling every 200 us took 12% of the CPU (thinfo RunClocks: 2.56 s of 21 s) and preempted
   user_main ~3500 times a second. Now it sleeps on an event flag: bit 1 is set by the GE finish callback and by a
   frame handed over, bit 2 by a frame shown. The timeouts keep the old behaviour if a set is ever lost. */
int p4_flip_event = 1; /* 0: poll as before b120 */
enum { FLIP_WORK = 1, FLIP_SHOWN = 2 };
static int flip_event = -1;
static volatile int flip_event_error;
static unsigned flip_wakeups;
static void flip_signal(unsigned bits)
{
    if (flip_event >= 0) {
        int r = sceKernelSetEventFlag(flip_event, bits);
        if (r < 0)
            flip_event_error = r;
    }
}
/* b363 p4_timeline N (poke it): the next N presented frames log where their time goes, in microseconds from the
   frame's start (the end of the previous present): the first draw handed to the GE, the present (CPU done), the end
   of the wait for the frame before to be shown, the gate opening (the GE may draw this list), the GE finishing it,
   and the vblank flip that shows it. b360 PSP, Margaret: CPU 47.8 ms and the GE alone 26 ms, yet 67 ms a frame with
   19 ms waited at the present: is the GE idle (late draws) or slow (sharing the bus)? Frame k is logged when frame
   k + 3 is presented. 0: off. */
#ifdef P4_HW_PROFILE
int p4_timeline = 0;
#else
#define p4_timeline 0
#endif
#include "frame_log.h" /* b875 */
typedef struct { unsigned start, first, present, resumed, gate, gedone, shown; } TlFrame;
static TlFrame tl_frame[8];
static inline unsigned tl_now(void) { return sceKernelGetSystemTimeLow(); }
static void on_ge_finish(int arg)
{
    (void)arg;
    ge_finished++;
    FL_NOW(ge_finished, gedone);
    if (p4_timeline)
        tl_frame[ge_finished & 7].gedone = tl_now();
    flip_signal(FLIP_WORK);
}
/* b494: memory the GE may still read (a destroyed raster's texels and palette, a dropped 2D/CLUT8 copy) is freed
   only once the list being written is done: with p4_list_double the GE runs list N while the CPU writes N + 1, and
   an immediate free let malloc hand the texels to someone else under the GE (fork QA03, RESONANCE01 raster/CLUT
   lifetime). Same rule as the static lists' seq. */
enum { GE_FREE_N = 1024 };
static struct { void *p; unsigned seq; } ge_free_q[GE_FREE_N];
static unsigned ge_free_head, ge_free_tail, ge_free_overflow;
static void ge_free_poll(void)
{
    while (ge_free_tail != ge_free_head && (int)(ge_finished - ge_free_q[ge_free_tail & (GE_FREE_N - 1)].seq) >= 0)
        p4a_free(ge_free_q[ge_free_tail++ & (GE_FREE_N - 1)].p);
}
static void ge_free_later(void *p)
{
    if (!p)
        return;
    ge_free_poll();
    if (ge_free_head - ge_free_tail == GE_FREE_N) {
        /* ponytail: full queue (a scene change dropping >1024 blocks in one frame) waits for the queued lists and
           frees the oldest at once; the open list may still name it. A bigger queue if the log ever shows this. */
        while ((int)(ge_queued - ge_finished) > 0)
            sceKernelDelayThread(100);
        if (ge_free_overflow++ < 4)
            p4_log("ge_free queue full: freed before the open list is done\n");
        p4a_free(ge_free_q[ge_free_tail++ & (GE_FREE_N - 1)].p);
    }
    ge_free_q[ge_free_head & (GE_FREE_N - 1)].p = p;
    ge_free_q[ge_free_head++ & (GE_FREE_N - 1)].seq = ge_queued + 1; /* the list now being written */
}
static void flip_wait(unsigned bits, SceUInt timeout_us)
{
    if (!p4_flip_event || flip_event < 0) {
        sceKernelDelayThread(bits == FLIP_WORK ? 200 : 100);
        return;
    }
    u32 got;
    SceUInt timeout = timeout_us;
    sceKernelWaitEventFlag(flip_event, bits, PSP_EVENT_WAITOR | PSP_EVENT_WAITCLEAR, &got, &timeout);
}

/* Pipeline display (b82). b81 Heaven: CPU 76 ms and GE 72 ms of work, but one after the other 118 ms. With two
   framebuffers the GE may draw frame N+1 only into the buffer that is no longer shown, so:
   - the p4flip thread shows frame N's buffer at the first vblank after its list is done (shown_seq = N);
   - list N+1 is built behind a gate: its stall address stays at its start (libpspgu skips stall updates while
     gu_object_stack_depth is set) until shown_seq reaches N, then the GE catches up while the CPU builds on.
   b72's pipeline drew N+1 into the buffer still on screen: the HUD flickered. */
/* b321 (from MeMeNT0xMoRii's fork): an FPS file next to the EBOOT shows the presented frame rate (tenths) in the
   bottom-left corner, counted at the flip. */
int p4_fps_overlay;
static unsigned fps_started, fps_frames, fps_window_valid;
static volatile unsigned fps_tenths;
static void fps_draw(void);

static void fps_presented(void)
{
    if (!p4_fps_overlay)
        return;
    unsigned now = sceKernelGetSystemTimeLow();
    if (!fps_window_valid) {
        fps_started = now;
        fps_frames = 0;
        fps_window_valid = 1;
        return;
    }
    unsigned elapsed = now - fps_started;
    ++fps_frames;
    if (elapsed >= 1000000) {
        fps_tenths = (unsigned)((fps_frames * 10000000ULL + elapsed / 2) / elapsed);
        fps_started = now;
        fps_frames = 0;
    }
}


static volatile unsigned flip_seq, shown_seq;
static void *volatile flip_fb;
static int flip_thread = -1;
static unsigned gate_seq, texture_waits;
static int gate_closed;
int p4_list_double = 1; /* b400: on by the user's choice. b399: off. b364, see gate_poll. b398: on by the user's choice (PSP b396 Entrance with everything flat: CPU 47 -> 42 ms; one more frame of latency) */
static int gate_at_present;
/* b496 p4_shot: a screenshot for PSPLink without PSPLink's own scrshot, which builds its BMP at 0x88300000 over the
   Media Engine's program (the next movie hung in sceMpegInit, the audio with it), and without a savemem of VRAM, which
   froze the game. PSPLink's savemem only reads 0x08800000-0x09FFFFFF (and the kernel's 0x88000000-0x883FFFFF): the
   heap (above 0x0A000000) and the volatile block (0x08400000) both gave empty files. b498: the frame goes as RGB565
   (480x272x2 = 255 KB) into video.c's 256 KB low hole (0x094xxxxx), reserved and unused outside movies.
   1 (poked): the next shown frame is copied; 2: ready at p4_shot_buf; 3 (poked): done, back to 0; 4: no hole (a movie). */
volatile int p4_shot;
void *volatile p4_shot_buf;
void *p4_video_low_scratch(unsigned bytes);
static void shot_rtt(unsigned short *out);
static void shot_poll(const void *fb)
{
    if (p4_shot == 3) {
        p4_shot_buf = NULL, p4_shot = 0;
        return;
    }
    if (p4_shot != 1)
        return;
    unsigned short *out = p4_video_low_scratch(480 * 272 * 2);
    if (!out) {
        p4_shot = 4;
        return;
    }
    const unsigned *in = (const unsigned *)(0x44000000 + (unsigned)fb);
    for (int y = 0; y < 272; y++)
        for (int x = 0; x < 480; x++) {
            unsigned c = in[y * STRIDE + x]; /* ABGR */
            out[y * 480 + x] = (unsigned short)(((c >> 3) & 0x1f) << 11 | ((c >> 10) & 0x3f) << 5 | ((c >> 19) & 0x1f));
        }
    shot_rtt(out);
    sceKernelDcacheWritebackRange(out, 480 * 272 * 2);
    p4_shot_buf = out, p4_shot = 2;
}
extern int gu_object_stack_depth;
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
/* b866 benchmark (measurement only): frame time histograms in 0.5 ms buckets, logged sparse at each hwperf window as
   "hwft" lines so the host takes median/P95/P99 over a whole run: s = shown frame to shown frame (the flip), d = drawn
   tick, u = undrawn (frameskip) tick, both present to present. "hwft heap min": free heap (malloc free + unclaimed),
   sampled every 32 drawn frames. Tables on the heap (.bss is full). */
enum { FT_BUCKETS = 256 };
static unsigned short *ft_hist; /* [3][FT_BUCKETS] */
static unsigned ft_last_shown, ft_heap_min = ~0u, ft_drawn;
unsigned p4_heap_unclaimed(void);
static void ft_note(int kind, unsigned us)
{
    unsigned short *h = ft_hist;
    if (!h)
        return;
    unsigned b = us / 500;
    if (b >= FT_BUCKETS)
        b = FT_BUCKETS - 1;
    if (h[kind * FT_BUCKETS + b] < 0xffff)
        h[kind * FT_BUCKETS + b]++;
}
static void ft_shown(void)
{
    unsigned t = sceKernelGetSystemTimeLow();
    if (ft_last_shown)
        ft_note(0, t - ft_last_shown);
    ft_last_shown = t;
}
static void ft_heap(void)
{
    if (++ft_drawn & 31)
        return;
    struct mallinfo m = mallinfo();
    unsigned f = (unsigned)m.fordblks + p4_heap_unclaimed();
    if (f < ft_heap_min)
        ft_heap_min = f;
}
static void ft_report(void)
{
    if (!ft_hist) {
        unsigned short *h = malloc(3 * FT_BUCKETS * sizeof *h);
        if (h)
            memset(h, 0, 3 * FT_BUCKETS * sizeof *h), ft_hist = h;
        return;
    }
    static const char kn[3] = { 's', 'd', 'u' };
    for (int k = 0; k < 3; k++) {
        char line[160];
        int o = 0, n = 0;
        for (int b = 0; b < FT_BUCKETS; b++) {
            unsigned c = ft_hist[k * FT_BUCKETS + b];
            if (!c)
                continue;
            if (!o)
                o = snprintf(line, sizeof line, "hwft %c", kn[k]);
            o += snprintf(line + o, sizeof line - o, " %d:%u", b, c);
            if (++n == 14)
                p4_log("%s\n", line), o = n = 0;
        }
        if (o)
            p4_log("%s\n", line);
    }
    memset(ft_hist, 0, 3 * FT_BUCKETS * sizeof *ft_hist);
    p4_log("hwfb window copies %u KB %u\n", fb_copies, fb_copy_bytes >> 10); /* b875: screen copies of the window */
    fb_copies = fb_copy_bytes = 0;
    p4_log("hwft heap min %u KB\n", ft_heap_min == ~0u ? 0 : ft_heap_min >> 10);
    ft_heap_min = ~0u;
}
#define FT_SHOWN() ft_shown()
#else
#define FT_SHOWN() ((void)0)
#endif
static int flip_main(SceSize size, void *arg)
{
    (void)size, (void)arg;
    for (;;) {
        unsigned seq = flip_seq;
        if (seq != shown_seq && (int)(ge_finished - seq) >= 0) {
            void *fb = flip_fb;
            sceDisplayWaitVblankStart();
            if (sceDisplaySetFrameBuf((void *)(0x04000000 + (unsigned)fb), STRIDE,
                                     PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE) >= 0)
                fps_presented(), shot_poll(fb), FT_SHOWN();
            FL_NOW(seq, shown);
            shown_seq = seq;
            if (p4_timeline)
                tl_frame[seq & 7].shown = tl_now();
            flip_signal(FLIP_SHOWN);
        } else {
            flip_wakeups++;
            flip_wait(FLIP_WORK, 20000);
        }
    }
    return 0;
}
static int gate_poll(void);
typedef struct { unsigned *start, *current; int parent_context; } GuList; /* libpspgu's display list record */
extern GuList *gu_list;
static int in_frame;
/* words of the frame list written so far; 0 before the frame's list is opened (begin_frame), when gu_list->current
   still points into the previous list */
static unsigned list_used(void)
{
    return in_frame ? (((unsigned)gu_list->current & ~0x40000000u) - ((unsigned)list & ~0x40000000u)) / 4 : 0;
}
/* b721: what the frame list's words went to, booked at each check to the kind that checked before (the words of
   writers that do not check go to the kind before them); the peak frame of every 256 is logged */
enum { LK_3D, LK_WORLD, LK_2D, LK_IM3D, LK_FX, LK_ENV, LK_SHADOW, LK_LATE, LK_OTHER, LK_N }; /* b722: shadow, late */
static unsigned lk_words[LK_N], lk_peak[LK_N], lk_refused[LK_N], lk_mark;
static int lk_kind = LK_OTHER;
static unsigned list_blocks, list_block_words, list_block_max, list_spills, list_spill_words, list_lost, list_overruns;
static unsigned lk_peak_blocks, list_given_back, list_unused_kept, list_frame_pool, list_frame_unused, list_frame_given;
/* b722 (issue #38, list_hunt.h): the operation a check opens (what it draws), the 8 largest operations of the frame
   from its start (always: one compare a check), and the detailed record of the rest of a frame past 3/4 of the list */
static const void *lk_key, *lk_geo;
static unsigned lk_n;
typedef struct { const void *key, *geo; unsigned words, before; unsigned char kind, pad[3]; } LkTop;
enum { LK_TOP = 8 };
static LkTop lk_top[LK_TOP], lk_peak_top[LK_TOP];
static unsigned lk_top_min;
static int lh_on;
static void lh_close(unsigned used);
static void lh_open(int kind, unsigned used);
static void lh_start(unsigned used);
static void lh_report(unsigned used, int frame);
static void lk_top_log(const char *head, const LkTop *t);
static void lk_top_add(unsigned words)
{
    int low = 0;
    for (int i = 1; i < LK_TOP; i++)
        if (lk_top[i].words < lk_top[low].words)
            low = i;
    lk_top[low] = (LkTop){ lk_key, lk_geo, words, lk_mark, { (unsigned char)lk_kind } };
    lk_top_min = lk_top[0].words;
    for (int i = 1; i < LK_TOP; i++)
        if (lk_top[i].words < lk_top_min)
            lk_top_min = lk_top[i].words;
}
static void list_book(int kind)
{
    unsigned used = list_used();
    if (used >= lk_mark) {
        unsigned words = used - lk_mark;
        lk_words[lk_kind] += words;
        if (words > lk_top_min)
            lk_top_add(words);
        if (lh_on)
            lh_close(used);
    }
    lk_mark = used, lk_kind = kind;
}
static void list_kinds_log(const char *head, const unsigned *w, unsigned blocks)
{
    p4_log("%swords 3d %u world %u 2d %u im3d %u fx %u env %u shadow %u late %u other %u; in blocks %u\n", head, w[LK_3D],
           w[LK_WORLD], w[LK_2D], w[LK_IM3D], w[LK_FX], w[LK_ENV], w[LK_SHADOW], w[LK_LATE], w[LK_OTHER], blocks);
}
/* 0: the draw must be left out: a 3D draw (any kind but LK_2D) once less than LIST_RESERVE words are left, a 2D draw
   once less than LIST_TAIL + 256 */
static void lh_refused(int kind, unsigned limit, unsigned asked, const char *why);
/* b722: 3/4 of the list, or 4 K words before the 3D limit if that comes first (only with p4_exp_list_cap) */
#define LH_TRIGGER (LIST_CAP / 4 * 3 < LIST_CAP - LIST_RESERVE - 4096 ? LIST_CAP / 4 * 3 : LIST_CAP - LIST_RESERVE - 4096)
/* key: the atomic, sector, raster or matrix the draw is for; geo: its geometry (0: none); n: its vertex count when
   there is no geometry */
/* b722: an operation that writes words without a check of its own (batched capsule shadows, the late translucent
   pass, clears) starts here, so its words are not booked to the draw before it */
static void list_mark(int kind, const void *key, const void *geo, unsigned n)
{
    list_book(kind);
    lk_key = key, lk_geo = geo, lk_n = n;
    if (!lh_on && in_frame && lk_mark >= LH_TRIGGER)
        lh_start(lk_mark);
    if (lh_on)
        lh_open(kind, lk_mark);
}
static int list_room_id(int kind, const void *key, const void *geo, unsigned n)
{
    list_mark(kind, key, geo, n);
    unsigned limit = kind == LK_2D ? LIST_CAP - LIST_TAIL - 256 : LIST_CAP - LIST_RESERVE;
    if (lk_mark < limit)
        return 1;
    list_refused_draws++, lk_refused[kind]++;
    if (lh_on)
        lh_refused(kind, limit, 0, kind == LK_2D ? "2d limit" : "3d limit");
    return 0;
}
#define list_room(kind) list_room_id(kind, 0, 0, 0)

/* The display list through the data cache. libpspgu's sceGuStart writes the list through the uncached alias
   (0x40000000): b125 Heaven, an uncached store cost 124 cycles while the GE ran (cached 18), so every GE word did,
   e.g. 1600 cycles a bone matrix. The list is now written cached; every stall move (ours, and libpspgu's own in
   sceGuFinish and sceGuGetMemory) goes through --wrap=sceGeListUpdateStallAddr, which writes the new words back first.
   The GE never reads past the stall, and a word below it never changes again. */
int p4_list_cached = 1; /* 0: uncached list as libpspgu writes it, as b125 */
static unsigned list_flushed, list_lo, list_hi;
static unsigned list_peak_words, list_full_logged; /* b325 */
static int list_cached_now; /* the list being written goes through the cache */
static unsigned list_writebacks;
int __real_sceGeListUpdateStallAddr(int qid, void *stall);
static unsigned sg_n; /* b845 p4_skin_group (skin.h): skinned lists whose bone words are not written yet */
static void sg_flush(void);
int __wrap_sceGeListUpdateStallAddr(int qid, void *stall)
{
    if (sg_n) /* the GE may pass their CALLs after this */
        sg_flush();
    unsigned to = (unsigned)stall & ~0x40000000u;
    if (to > list_flushed && to >= list_lo && to <= list_hi) {
        unsigned from = list_flushed & ~63u; /* whole lines */
        sceKernelDcacheWritebackRange((void *)from, ((to + 63) & ~63u) - from);
        list_flushed = to;
        list_writebacks++;
    }
    return __real_sceGeListUpdateStallAddr(qid, (void *)((unsigned)stall | 0x40000000u));
}
/* right after sceGuStart: what it wrote went to RAM uncached; the cache may hold clean stale copies of those lines
   (every cached write was written back at a stall move), so drop them before writing on through the cache */
static void list_to_cached(void)
{
    unsigned start = (unsigned)gu_list->start & ~0x40000000u, current = (unsigned)gu_list->current & ~0x40000000u;
    list_lo = start;
    list_hi = start + sizeof list_store[0];
    list_flushed = current;
    list_cached_now = p4_list_cached;
    if (!p4_list_cached)
        return;
    if (current > start)
        sceKernelDcacheInvalidateRange((void *)start, (current - start + 63) & ~63u);
    gu_list->start = (unsigned *)start;
    gu_list->current = (unsigned *)current;
}
#include "ge_dump.h"
#ifdef P4_HW_PROFILE
static unsigned prof_cycles(void) { return prof_regs ? prof_regs[1 + prof_index[0]] : sceKernelGetSystemTimeLow() * 333u; } /* b356: clock mode */
static void prof_store_test(void)
{
    if (!prof_store_scratch && !(prof_store_scratch = memalign(64, 4096))) return;
    volatile unsigned *cached = prof_store_scratch, *uncached = (volatile unsigned *)((unsigned)prof_store_scratch | 0x40000000u);
    unsigned t0 = prof_cycles();
    for (int i = 0; i < 4096; i++)
        cached[i & 1023] = i;
    unsigned t1 = prof_cycles();
    for (int i = 0; i < 4096; i++)
        uncached[i & 1023] = i;
    unsigned t2 = prof_cycles();
    p4_log("hwprof store 4096 words: cached %u uncached %u cycles; list %p current %p\n", t1 - t0, t2 - t1, (void *)list_store,
           gu_list ? (void *)gu_list->current : 0);
}
#endif
static void gate_close(unsigned need)
{
    gate_seq = need;
    gate_closed = 1;
    gu_object_stack_depth = 1;
}
/* A raster's texels or palette are about to change in place: the GE must be done with the previous frame. */
static void translucent_flush(void);
static int translucent_pending(void);
static void translucent_report(void);
static unsigned uiq_n; /* b845 p4_ui_defer (im2d.h): HUD quads waiting */
static void uiq_flush(void);
static void uiq_report(void);
static void sg_report(void);
static void pipe_texture_wait(void)
{
    translucent_flush();
    if ((int)(ge_queued - ge_finished) <= 0)
        return;
    texture_waits++;
    while ((int)(ge_queued - ge_finished) > 0)
        sceKernelDelayThread(100);
}
static void begin_frame(void);
static void sl_uv_frame(void); /* b848 static_list.h */
/* b414 p4_load_release: when a field pack starts loading, the next frame start waits for the GE and releases every
   cache (as before a movie): the old field's lists, skins and stand-ins no longer hold the heap the load needs.
   b413 PSP: f044 -> Heaven, 33.3 MB of 38 MB used, a 256 KB raster refused, the game stopped. */
int p4_load_release = 1;
static int load_release_pending;
static void load_release_check(void);
static void vram_pool_check(void); /* b601 vram_pool.h */
static void pressure_flush_check(void); /* b583 */ static void static_group_trim(void); /* b763 */ static void static_group_scene(void); /* b766 */
static int in_camera_clear; /* b379 */
extern int p4_cull_back; /* b381, bind_depth */
static int cull_atomic_flags = -1; /* b382: the flags of the geometry atomic_render_body is drawing (-1: none) */
/* b634 p4_cull_char: p4_cull_back 3/4 also culls textured lit geometry without prelight (flags 0x77: characters) when
   RenderWare asks for it. Their skin is double-sided by duplicated triangles with flipped normals: unlit both sides look
   the same, lit the inner one shows through as dark/grey spots on the faces (docs/lighting.md). -1: follow
   p4_light_char; 0 never; 1 always. */
int p4_cull_char = -1;
extern int p4_light_char;
/* b818: the 0x77 class is not culled when the atomic is field geometry (its static pack binding is in a group the game
   opened as a field pack part, sg[].field). Field strips do not keep one winding: PSP b817 GE dump, 4/16 evening, field
   7 room 2, the curtains (class 0x24, RenderWare cull back) lost every other triangle (dark sawtooth), as b505 (all
   meshes culled) and b635 (the tank floor) did. The PS2 never culls them. Field geometry without a binding (not in the
   pack) is still culled. (p4_cull_char_field 1, culling them as b777-b817, removed.) */
static int cull_atomic_field; /* set by static_pack_try / static_pack_fast_emit for the atomic being drawn */
static inline int cull_class(int flags)
{
    if (flags < 0)
        return 0;
    int cull_char = p4_cull_char < 0 ? p4_light_char : p4_cull_char;
    if (cull_atomic_field)
        cull_char = 0;
    return (flags & 0x2c) == 0x20 || (cull_char && (flags & 0x2c) == 0x24);
}
static unsigned cull_back_draws;
static void gu_dirty(void);
#ifdef P4_HW_PROFILE
extern int p4_probe_2d;
#else
#define p4_probe_2d 0
#endif
static int census2d_shown;
static int ge_time_begin(void);
static unsigned ge_time_end(int started, int category);
#ifdef P4_HW_PROFILE
extern int p4_exp_ge_time;
#else
#define p4_exp_ge_time 0
#endif
extern int p4_sphere_repair; /* b703 */
static unsigned sphere_repairs, sphere_atomic_marks, sphere_culled; /* b703-b706, defined again below */
static unsigned sphere_repairs_model, sphere_repairs_other; /* b711, defined again below */
unsigned p4_sphere_gen = 1; /* b847 */
static unsigned sphere_dbl_calls, sphere_dbl_done, sphere_dbl_kept, sphere_dbl_evicted, sphere_dbl_nomem;
extern int p4_sphere_double;
static void sphere_dbl_check(const char *when); /* b714 */
extern int p4_sphere_cull; /* b706 */
static unsigned ge_time_frames;
static unsigned kept_textures, kept_cameras, mesh_modes; /* the mesh state cache, logged */
static unsigned textures_bound, lights_bound; /* b174: binds that wrote GE state (tbind, lbind: their cost) */
static void cover_report(unsigned frames);
static void far_lod_report(void);
static void guard_big_report(void);
static void sl_report(void);
static void ds_report(void); /* b418 */
static void flat_report(void);
static void gu_census_report(void); /* b431 */
static void ptank_spill_collect(int all);
static void ptank_spill_report(void);
static void cloud_report(void);
static void fx_report(void);
static int fx_set_reg(void *atomic, int which, unsigned value);
static void sk_report(void);
static unsigned morph_drawn, morph_moving; /* atomic_render_body census, defined there */
static void other_report(unsigned frames);
static void hanim_report(void);
extern int p4_frameskip_bones;
#ifdef P4_HW_PROFILE
extern int p4_bone_check, p4_mem_audit;
#else
#define p4_bone_check 0
#define p4_mem_audit 0
#endif
static unsigned bone_bad_count;
static void look_report(void);
static unsigned hanim_nan_fixed;
static unsigned hanim_nan_after_update;
static unsigned skipped_bone_updates;
static void census2d_report(unsigned frames);
int p4_im3d = 1; /* 0: RwIm3D not drawn, as before b134 */
static unsigned im3d_draws, im3d_vertices;
static void frustum_report(unsigned frames);
static void tex_census_report(void); /* b394 */
static void replay_report(unsigned frames);
static void call_report(void);
extern int p4_fog;
static void probe_report(unsigned frames);
static void topology_report(unsigned frames);
/* Temporary A/B controls, all off at boot. Flags: 1 all ordinary atomics,
   2 all 2D, 4 particles, 8 dynamic lighting. Geometry is an exact live pointer;
   keep_every 0 hides all its instances, 2 keeps one in two, etc. */
unsigned p4_probe_flags, p4_probe_geometry;
unsigned p4_probe_geometry2, p4_probe_geometry3, p4_probe_geometry4;
int p4_probe_census;
int p4_probe_keep_every;
static unsigned probe_selected, probe_hidden, probe_select_frame, probe_instance;
static unsigned probe_last_geometry;
#ifdef P4_HW_PROFILE
extern int p4_exp_scissor, p4_probe_tlevel, p4_probe_tfilter, p4_probe_fill, p4_tex2d_census;
#else
#define p4_exp_scissor 0
#define p4_probe_tlevel 0
#define p4_probe_tfilter 0
#define p4_probe_fill 0
#define p4_tex2d_census 0
#endif
extern int p4_state_cache, p4_draw_batch;
typedef struct { float u, v; unsigned colour; float x, y, z; } Vertex3D;
/* GE-lit, in the GE's attribute order: s8 normals (the GE divides by |N|), a pad byte keeps the floats aligned. 28 bytes. */
typedef struct { float u, v; unsigned colour; signed char nx, ny, nz, pad; float x, y, z; } Vertex3DN;
_Static_assert(sizeof(Vertex3DN) == 28, "GE vertex layout");
enum { VT_3D = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_INDEX_16BIT | GU_TRANSFORM_3D };
static void churn_report(unsigned frames);
static void churn_top_report(unsigned frames);
static void shadow_report(unsigned frames);
#ifdef P4_HW_PROFILE
extern int p4_skin_diff;
#else
#define p4_skin_diff 0
#endif
static unsigned skin_diff_checked, skin_diff_count;
extern int p4_churn_top;
extern int p4_ge_skin;
int p4_clock_hold = 1; /* b780: hwperf windows set the CPU back to 333 MHz when something else changed it (0: log only) */
int p4_skin_alpha = 1; /* 0: skinned batches' alpha unknown, two TEST_1 passes, as b128 */
int p4_bone_direct = 1; /* 0: sceGuBoneMatrix for every slot of every batch, as b123 */
static unsigned bones_sent;
extern int p4_skin_sane_vfpu; /* b619 skin.h */
static unsigned skin_sane_fast, skin_sane_checks, skin_sane_diffs;
static unsigned skin_ge_draws, skin_ge_batches, skin_ge_fallbacks, skin_ge_builds, skin_ge_bytes, skin_cpu_batches, skin_nonfinite_bones, skin_nan_bones, bind_pose_hits;
static unsigned skin_build_us, skin_build_max_us, skin_build_max_v; /* b212: skin cache build time */
int p4_skin_disk = 1; /* b514: see skin_disk.h */
static unsigned skin_disk_hits, skin_disk_writes, skin_disk_misses, skin_disk_us;
static unsigned strip_batches, strip_failed, strip_list_idx, strip_idx; /* b209 */
static unsigned skin_far_builds, skin_far_bones_kept, skin_far_bones_in, skin_far_us, skin_far_fallbacks;
static unsigned skin_free_waits, skin_build_failed, skin_build_retries, skin_unskinned;
/* b213: p4_strip_why 1 runs b210's whole-mesh diagnosis (two strips over every mesh: on the PSP most of the 7 s of a
   party's strip build); p4_strip_check 1 also runs b209's linear start search and compares the strips */
#ifdef P4_HW_PROFILE
extern int p4_strip_why, p4_strip_check;
#else
#define p4_strip_why 0
#define p4_strip_check 0
#endif
/* b250: strips made on the PC (tools/psp_strips.py -> p4strips.bin), looked up by a batch's index list; see port/strippack.h */
static unsigned pack_hits, pack_misses, pack_refused, pack_us, pack_prims;
static int pack_fd = -1, pack_count;
static unsigned strip_checks, strip_check_diffs, strip_us;
/* b210: why the strips are short. Per mesh before batching: the game's own strip (PS2 data), one strip over the whole
   mesh, and one over the mesh with vertices of the same position welded (no UV seams): indices and triangles */
static unsigned sd_src_idx, sd_src_tri, sd_whole_idx, sd_weld_idx, sd_tri;
/* b171: the per-bone guard spheres test against planes built once per skin (p4_skin_guard_fast; check: the old test
   too, compared), and skin-to-bone x pose on the VFPU (p4_skin_vfpu; check: the FPU product too, compared). */
int p4_skin_guard_fast = 1, p4_skin_vfpu = 1; /* b172: vfpu on (b171 class: 440k checks, 0 diffs) */
#ifdef P4_HW_PROFILE
int p4_skin_guard_check = 0, p4_skin_vfpu_check = 0;
#else
#define p4_skin_guard_check 0
#define p4_skin_vfpu_check 0
#endif
/* b177: a character with a bone sphere beyond the guard band keeps its other batches on the GE; only the batches that
   use such a bone are skinned on the CPU and cut (b176 battle: the active member behind the camera went wholly to the
   CPU, ~15 meshes rebuilt a frame). 0: the whole character on the CPU, as b176; 2: every batch on the CPU (check). */
int p4_skin_split = 1;
static unsigned skin_guard_checks, skin_guard_diffs, skin_vfpu_unaligned, skin_vfpu_checks, skin_vfpu_diffs;
static float skin_vfpu_max_diff;
int p4_ge_light = 1; /* 1: lit meshes the GE draws whole are lit by the GE; 0: shaded on the CPU, as b75 */
static unsigned work_shaded, work_ge_emitted, work_cpu_emitted, work_ge_draws;
#ifdef P4_PGO_GEN /* b606: the training build's counters need .bss: half the pool (a normal scene uses a third of it) */
enum { POOL_VERTICES = 64 * 1024 };
#elif defined P4_HW_PROFILE /* b889: the profiling build's own code and tables take .bss (b888 did not link, 32 KB over): the peak below still fits */
enum { POOL_VERTICES = 121 * 1024 };
#else
enum { POOL_VERTICES = 124 * 1024 }; /* b819: 124 K (b818 125 K; s817 peak 59.9k of a 62k half, b772 battle) */
#endif /* b193, b202, b232: 1 K vertices of room for .bss each (peak seen ~9.3k of 64k a half) */
static Vertex3D vertex_store[POOL_VERTICES] __attribute__((aligned(64)));
static Vertex3D *vertex_pool = vertex_store;
static int vertex_cap = POOL_VERTICES;
#define MAX_VERTICES (vertex_cap - flat_taken)
static int flat_taken; /* b418 p4_flat_all: Vertex3D units taken from the pool's top this frame */
static void *current_camera;
static Raster display_raster = { .width = 640, .height = 448, .depth = 32, .cType = TYPE_CAMERA };
static unsigned *feedback_pixels;
static int feedback_captured;
static int feedback_dirty, fb_dx0, fb_dy0, fb_dx1, fb_dy1;
static int trace_atomics;
static int ptanks_drawn, particles_drawn;
enum { POOL_INDICES = 192 * 1024, MAX_GUARDED = 32 * 1024 }; /* b81 pipeline: 59990 of a 64 K half in Heaven */
static int index_cap = POOL_INDICES;
#define MAX_INDICES index_cap
static int guard_meshes, guard_clipped, guard_dropped, guard_spheres, guard_vertices;
static unsigned guard_cut_edge[16], guard_cut_near, guard_cut_side, guard_cut_both; /* b355: guard_cut_stats in guard.h */
static unsigned guard_pool_recovered, guard_pool_exhausted; /* b309 */
int p4_light_unprelit = 1; /* 0: lit unprelit untextured meshes at full material colour, as b57 */
/* b633 p4_light_char 1: textured lit geometry without prelight (flags 0x77: characters, held props) is lit on the GE as
   on the PS2: min(1, ka x ambient + kd x sum of directional x N.L) x material colour (docs/lighting.md, checked against
   a PS2 GS dump). 0: drawn at full brightness, as b632. b777: on by default (PSP b776, settled arms, ship pack: entrance
   standing 0 ms, Heaven/entrance moving +0.7..1.3 ms, Junes CPU +0.5..1.3 ms, tank battle frame 33.6 -> 34.0 ms with CPU
   23.5 -> 32.6 ms: the lit MatFX env pass is coloured on the CPU; docs/lighting.md). Changing it re-records every list. */
int p4_light_char = 1;
int p4_decal_bias = 8; /* depth units pulled toward near on overlay passes (RS_ZTEST && !RS_ZWRITE); issue #68 */
int p4_guard_fast = 2; /* 0: the b72 classify loop, 1: b73 FPU loop, 2: VFPU */
int p4_guard_memo = 1; /* 1: an array classified all-inside with the same matrices last time skips the classify */
#ifdef P4_HW_PROFILE
int p4_guard_check = 0; /* 1: every 64th VFPU classify is redone on the FPU and differences counted (0 diffs b85-b101) */
#else
#define p4_guard_check 0
#endif
int p4_guard_clip_fast = 1; /* 1 (b102): clip_triangle_guard_fast; 0: clip_triangle_guard, as b101 */
#ifdef P4_HW_PROFILE
int p4_guard_clip_check = 1; /* 1: every 64th clipped triangle is clipped both ways and differences counted */
#else
#define p4_guard_clip_check 0
#endif
static unsigned guard_clip_checks, guard_clip_diffs;
static const int *draw_fixed_alpha; /* known alpha bounds (lo, hi) of a superset of the vertices being drawn */
static const int *draw_skin_alpha; /* a GE-skinned batch: bounds of its lit alpha, material included (b129) */
int p4_guard_compact = 1; /* 1 (b99): a guarded mesh uses its cached compact arrays and only its own vertices are
                             classified; 0: the whole array rebuilt per guarded mesh, as b97 */
int p4_guard_gnear = 1; /* 1 (b103): the GE clips the near plane itself (PS2RC: "PPSSPP and the PSP agree"); the CPU
                          only cuts at the four band planes, which pass through the eye and so also cut everything
                          behind it. b101's near_ge sent corners behind the eye uncut: those leave the window. */
#define GUARD_MASK (p4_guard_gnear ? 0x1eu : 0x1fu)
static unsigned guard_offscreen;
int p4_guard_boxes = 1; /* b109 room with the hash fixed: 50.0 ms without, 45.0 ms with (off-screen chunks no longer reach
                          the GE); same picture. 1 (b104): guarded meshes drawn from the mesh cache are classified by the boxes of runs of
                          GUARD_CHUNK triangles (PS2RC's chunks): inside the band -> the GE, off screen -> dropped,
                          only the rest per vertex; the array-level per-vertex classify is skipped (sphere only) */
static unsigned guard_box_whole, guard_box_inside, guard_box_partial, guard_box_culled, guard_box_builds, guard_lazy_vertices;
static unsigned guard_batch_meshes, guard_batch_vertices; /* b754 p4_guard_batch (guard.h) */
extern int p4_guard_batch;
static unsigned guard_box_same; /* same: guard box rebuilds of an entry that held the mesh */
int p4_guard_box_vfpu = 1; /* b144: chunk boxes classified on the VFPU; check: also on the FPU, compared */
#ifdef P4_HW_PROFILE
int p4_guard_box_check = 0;
#else
#define p4_guard_box_check 0
#endif
static unsigned guard_box_checks, guard_box_diffs;
int p4_guard_full_cache = 1; /* 1: GE-lit arrays of guarded meshes kept between frames; 0: rebuilt per draw, as b90 */
static unsigned guard_full_hits, guard_full_builds;
static void guard_result_report(void);
static void guard_census_report(void); /* b387, guard.h */
static void guard_result_clear(void);
static unsigned guard_memo_hits, guard_check_runs, guard_check_diffs, guard_world_checks, guard_world_unsafe, guard_world_stricter;
int p4_guard_world = 1; /* 1: sphere test against the camera's world-space planes; 0: per-atomic model x view x projection, as b88 */
int p4_guard_sphere = 1; /* 0: classify every vertex, for A/B of the sphere shortcut */
int p4_light_prelit = 1; /* RenderWare adds the lights to a lit mesh's prelight; 0: prelight only, as b57 (the parking was darker than the PS2) */
int p4_uv_shift_step = 1; /* the UV rebase takes whole multiples of this many tiles (b105 A/B: 16 changes the shift, and so the
                             cache key, 16 times less often while scrolling) */
int p4_uv_rebase = 1; /* 0: UVs as the game gives them, as b58 */
int p4_uv_memo = 1; /* 0: scan every UV array every draw, as b136 */
static unsigned uv_memo_hits;
static int uv_rebased;
int p4_alpha_write_test = 1; /* 0: alpha-only writes cover the whole quad, as b70 */
int p4_dst_alpha_passes = 1; /* b253: feedback readers need their preceding alpha masks. */
/* b284: with p4_dst_alpha_passes 1, the small destination-alpha passes and their alpha-only writers are still
   skipped (as before b253) in a frame after one that had more than p4_dst_alpha_many of them: a menu has one or two
   (the System menu's selected label, b252), the dream fog's screen-copy puffs ~90 (~180 draws; f068 '???', b283).
   Issue #76: 8 was tripped by just 5 effBlurFilter billboards (Persona summons, fusions, SL events), dropping their
   display_raster blur passes. 96 allows up to 48 blur billboards (above effBlurFilter's 40-slot max) while still
   throttling f068's ~180 puff draws. 0: every pass drawn. */
int p4_dst_alpha_many = 96;
/* b343 / issue #80: in crowded frames (more than 8 small dst-alpha draws, e.g. Steamy Bathhouse
   Hall 11's ~23 heat-shimmer billboards) the 2D alpha masks keep only bits >= this: 16 is
   1 clear + 4 bit passes (16 smooth levels). 1: every bit (256 levels). */
int p4_alpha_mask_coarse = 16;
static unsigned dst_small_now, dst_small_last, dst_small_frame;
/* 2D alpha masks use fragment alpha; keep legacy screen-feedback filtering separate. */
int p4_2d_alpha_masks = 1;
/* Experimental late pass for wholly RGB_ONLY, unlit translucent meshes. */
int p4_translucent_late = 1;
#include "alpha_policy.h"
static int dst_alpha_skipped;
static unsigned tested_draws, tested_second, tested_opaque, tested_nodepth, tested_allfail, tested_scans; /* draw_tested */
extern int p4_gs_mesh_alpha;
static const void *draw_slot_v; static int *draw_slot_alpha; /* the cache entry being drawn: its vertices and alpha_lo, alpha_hi */
extern int p4_gs_test, p4_gs_test_skip;
int p4_guard_clip = 1; /* 0: every triangle goes to the GE as before, for A/B on the device (b98 had 0: holes in the
                           floor; b97 room: the guard cost 13.7 ms of CPU, so b99 made it cheap: p4_guard_compact) */
static int index_used;
static unsigned cache_bytes, cache_frame, cache_hits, cache_builds, cache_misses, cache_noslot, guard_mesh_draws;
static unsigned cache_trimmed, cache_trimmed_bytes; /* b572: mesh.h p4_mesh_cache_trim */
extern int p4_cache_trim;
int p4_mesh_cache = 1; /* 0: build every frame, as b68 */
int p4_lock_memo = 1; /* b167: unlocked geometry reuses its sampled key and UV shift (draw_meshes_body); 0: as b166 */
static unsigned lock_memo_hits;
#ifdef P4_HW_PROFILE
int p4_cache_audit = 0; /* see audit_inputs */
#else
#define p4_cache_audit 0
#endif
static unsigned audit_checks, audit_stale[3], audit_stale_vertices;
unsigned p4_cache_budget = 6144 * 1024; /* b72: 1.5 MB was full, 170 mesh draws a frame missed. b113 classroom: 4 MB full,
                                             18 misses a frame; 6 MB: CPU 91.8 -> 71.3 ms (it used 4.45 MB, 1.8 MB heap left) */
enum { CACHE_HEAP_RESERVE = 1024 * 1024, CACHE_BUDGET_MIN = 4096 * 1024, CACHE_BUDGET_MAX = 6144 * 1024 }; /* heap kept free; budget range */
/* On the heap: .bss must end below the retail image at P4_IMAGE. */
static unsigned short *index_pool, *index_store;
static float (*guard_clip)[4];
static unsigned char *guard_code;
static int vertex_used, atomics_drawn, atomics_skipped, sectors_drawn, skinned_drawn, pipeline_other, frustum_tests, frustum_out;

/* rwDEVICESYSTEMOPEN */
int func_003fe700(void)
{
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    extern int p4_quiet;
    if (!index_pool) {
        index_store = index_pool = memalign(64, POOL_INDICES * sizeof *index_pool);
        guard_clip = memalign(64, MAX_GUARDED * sizeof *guard_clip);
        guard_code = malloc(MAX_GUARDED);
        if (!index_pool || !guard_clip || !guard_code) {
            p4_log("guard band buffers failed, clipping off\n");
            p4_guard_clip = 0;
        }
        if (!index_pool)
            p4_pipeline = 0;
    }
    if (!list_store) { /* b325 */
        list_store = memalign(64, 2 * sizeof *list_store);
        if (!list_store) {
            p4_log("display list allocation failed\n");
            return 0;
        }
        list = list_store[0];
    }
    p4_quiet = 1;
    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    list_to_cached();
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, STRIDE);
    sceGuDispBuffer(SCREEN_W, SCREEN_H, (void *)(STRIDE * SCREEN_H * 4), STRIDE);
    sceGuDepthBuffer((void *)(2 * STRIDE * SCREEN_H * 4), STRIDE);
    sceGuOffset(2048 - SCREEN_W / 2, 2048 - SCREEN_H / 2);
    sceGuViewport(2048, 2048, SCREEN_W, SCREEN_H);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDepthRange(65535, 0);
    sceGuFrontFace(GU_CW);
    sceGuShadeModel(GU_SMOOTH);
    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    flip_event = sceKernelCreateEventFlag("p4flip", PSP_EVENT_WAITMULTIPLE, 0, 0);
    if (flip_event < 0)
        p4_log("flip event failed %x, polling\n", flip_event);
    sceGuSetCallback(GU_CALLBACK_FINISH, on_ge_finish);
    sceGuSetCallback(GU_CALLBACK_SIGNAL, on_ge_signal); /* b711 p4_ge_prof: no other SIGNAL is ever written */
    flip_thread = sceKernelCreateThread("p4flip", flip_main, 0x0f, 4096, PSP_THREAD_ATTR_USER, 0);
    if (flip_thread < 0 || sceKernelStartThread(flip_thread, 0, 0) < 0) {
        p4_log("flip thread failed %x, pipeline off\n", flip_thread);
        flip_thread = -1;
    }
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
    p4_log("GU up\n");
    { extern void p4_particle_selftest(void); p4_particle_selftest(); }
    return 1;
}

/* rwDEVICESYSTEMUSEMODE: bookkeeping of the retail mode table, 24 bytes per mode. */
void func_003fe470(int mode)
{
    if (G32(0xb958 - 0x10000) || mode >= 0x5a || mode < -1)
        return;
    if (mode != -1) {
        unsigned row = 0x70b840 + mode * 0x18;
        unsigned width = R32(row), height = R32(row + 4), depth = R32(row + 8), flags = R32(row + 12);
        R32(0x88c9bc) = flags;
        R32(0x88c9b0) = width;
        R32(0x88c9b4) = height;
        R32(0x88c9d8) = R32(row + 16);
        R32(0x88c9dc) = R32(row + 20);
        R32(0x88c9c0) = R32(row + 16);
        R32(0x88c9c4) = R32(row + 20);
        R32(0x88c9b8) = depth;
        if (!(flags & 0x100)) {
            R8(0x88c9e0) = 2;
            R8(0x88c9e1) = 2;
            R8(0x88c9e3) = 1;
            R32(0x88c9c8) = width;
            R32(0x88c9cc) = height;
        } else {
            R8(0x88c9e0) = 1;
            R8(0x88c9e1) = 1;
            R32(0x88c9cc) = (int)height >> 1;
            if (G32(0xb920 - 0x10000) == 0)
                G32(0xb920 - 0x10000) = width;
            R8(0x88c9e3) = 0;
            R32(0x88c9c8) = G32(0xb920 - 0x10000);
        }
        R8(0x88c9e2) = 0;
        R32(0x88c9d0) = depth;
        R32(0x88c9d4) = flags;
    }
    G32(0xb960 - 0x10000) = mode;
    G32(0xb95c - 0x10000) = R32(0x88c9b8) == 0x20 ? 0x500 : 0x100;
}

/* rwDEVICESYSTEMFINALIZESTART's GS half */
int func_00401aa0(void) { return 1; }

/* Native textures (read from files, never drawn into) go to the GE swizzled: one 16-byte by 8-row block is one texture
   cache line (PPSSPP docs, GE performance). RenderWare's raster keeps its fields; a 64-byte head in front of the
   pixels says the buffer is swizzled and how it is padded. A lock turns it back into rows. */
enum { SWIZZLE_HEAD = 64, SWIZZLE_MAGIC = 0x5a1e5a1e };
/* used: the palette entries the texels use (bit per entry); alpha_min: the smallest texel alpha, for draw_tested. */
typedef struct { unsigned magic, check, wbytes, rows; unsigned char used[32]; unsigned alpha_min, levels, alpha_max;
    unsigned vram; /* b618 vram_span.h: what is added to the texels' address for the GE (0: RAM), in the head every bind reads anyway */
} SwizzleHead;
_Static_assert(sizeof(SwizzleHead) <= 64, "swizzle head");
static unsigned swizzled_bytes, swizzled_textures, mip_bytes, mip_textures;

static const SwizzleHead *swizzle_head(const unsigned char *pixels)
{
    const SwizzleHead *h = (const SwizzleHead *)(pixels - SWIZZLE_HEAD);
    return pixels && h->magic == SWIZZLE_MAGIC && h->check == ((unsigned)pixels ^ SWIZZLE_MAGIC) ? h : 0;
}

/* Smallest alpha of the texels as the GE samples them (after the PS2 0x80 -> 0xff unlock): with a palette, of the
   entries the texels use. */
static unsigned raster_alpha_min(const Raster *r, const unsigned char *used, unsigned *max)
{
    unsigned m = 255, big = 0;
    *max = 255;
    if (r->depth <= 8) {
        if (!r->palette)
            return 0;
        const unsigned *entry = (const unsigned *)r->palette;
        for (int i = 0; i < 1 << r->depth; i++)
            if (used[i >> 3] >> (i & 7) & 1) {
                unsigned a = entry[i] >> 24;
                if (a < m) m = a;
                if (a > big) big = a;
            }
        *max = big;
        return m;
    }
    for (int y = 0; y < r->height; y++) {
        const unsigned char *row = r->originalPixels + y * r->stride;
        if (r->depth == 32) {
            for (int x = 0; x < r->width; x++) {
                unsigned a = row[x * 4 + 3];
                if (a < m) m = a;
                if (a > big) big = a;
            }
        } else if (r->depth == 16) {
            for (int x = 0; x < r->width; x++) {
                unsigned a = row[x * 2 + 1] & 0x80 ? 255 : 0;
                if (a < m) m = a;
                if (a > big) big = a;
            }
        } else {
            return 0;
        }
    }
    *max = big;
    return m;
}

static void raster_used_entries(const Raster *r, unsigned char used[32])
{
    memset(used, 0, 32);
    for (int y = 0; y < r->height && r->depth <= 8; y++) {
        const unsigned char *row = r->originalPixels + y * r->stride;
        for (int x = 0; x < r->width; x++) {
            unsigned i = r->depth == 8 ? row[x] : row[x >> 1] >> ((x & 1) * 4) & 15;
            used[i >> 3] |= 1 << (i & 7);
        }
    }
}

/* Mipmaps (PPSSPP GE performance; skill textures-uv): far surfaces read a smaller level, fewer texels per pixel.
   Levels come from level 0 by 2:1 point decimation, so palette indices stay as they are, and stop at one swizzle block
   (16 bytes) wide or 8 rows high. Only power-of-two rasters of at least p4_mip_min texels; levels sit after level 0 in
   the same block. */
int p4_mip_build = 1, p4_mip_min = 64;
enum { MAX_MIPS = 8 };
static int mip_level_size(const Raster *r, int level, int *wbytes, int *rows)
{
    int w = r->width >> level, h = r->height >> level;
    *wbytes = ((w * r->depth + 7) / 8 + 15) & ~15;
    *rows = (h + 7) & ~7;
    return *wbytes * *rows;
}
static int swizzle_mips_off; /* b489: swz copies (2D) keep level 0 only */
static int swizzle_mips_alpha; /* b490: indexed levels keep the most opaque texel of each block (thin 2D lines survive) */
static int mip_levels(const Raster *r)
{
    if (swizzle_mips_off || !p4_mip_build || r->width < p4_mip_min || r->height < p4_mip_min || (r->width & (r->width - 1)) || (r->height & (r->height - 1)))
        return 1;
    int levels = 1;
    while (levels < MAX_MIPS && (r->width >> levels) * r->depth / 8 >= 16 && (r->height >> levels) >= 8)
        levels++;
    return levels;
}
/* b805 p4_mip_filter 1: an indexed 3D level's texel is the palette entry nearest the average colour of its block
   (2^l x 2^l texels of level 0). Point decimation dropped every other row: thin dark lines (the corridor's floor planks)
   vanished from the levels and the floor read as a smear past a few metres.
   The search only takes entries that level 0 uses (the levels stay a subset of its entries, as raster_used_entries
   assumes) AND that have the block's alpha. b804 searched by colour alone: an opaque block could take a transparent
   entry of similar colour, the alpha test dropped it, and the classroom floor vanished wherever the GE chose a smaller
   level (the user saw it on camera turns). A block whose texels differ in alpha keeps its corner texel, as the point
   decimation did, so cutouts are unchanged.
   No allocation: the sorted entries (1.5 KB) live on swizzle_raster_body's stack (b804's 64 KB from the arena per
   raster is gone). b805's first search over all 256 entries took 10 s for one classroom entry (point decimation:
   0.23 s). Load time only; nothing per frame. 0: point decimation. */
int p4_mip_filter = 1;
/* the used entries sorted by green (the heaviest weight): a search walks out from the average's green both ways and
   stops a side once 4 dg^2 alone is no better than the best so far; a few entries a texel instead of 256 */
typedef struct { unsigned char g, r, b, a; unsigned short e; } MipEntry;
/* b808: plus the searched averages of this raster (direct-mapped by the average, e 0xFFFF empty): a texture's blocks
   repeat a few entry mixes, so most skip the search. On swizzle_raster_body's stack (3 KB); BSS has no room. */
typedef struct { MipEntry sorted[256]; unsigned key[256]; unsigned short e[256]; } MipWork;
static const unsigned char *mip_used;
static MipWork *mip_w;
static int mip_n;
static int mip_nearest(unsigned argb)
{
    int cr = argb & 255, cg = argb >> 8 & 255, cb = argb >> 16 & 255;
    unsigned alpha = argb >> 24;
    int lo = 0, hi = mip_n;
    while (lo < hi) { /* first entry with g >= cg */
        int mid = (lo + hi) >> 1;
        if (mip_w->sorted[mid].g < cg) lo = mid + 1; else hi = mid;
    }
    int best = -1, up = lo, down = lo - 1;
    unsigned best_d = ~0u;
    while (up < mip_n || down >= 0) {
        for (int side = 0; side < 2; side++) {
            int i = side ? down : up;
            if (i < 0 || i >= mip_n)
                continue;
            const MipEntry *m = &mip_w->sorted[i];
            int dg = (int)m->g - cg;
            if ((unsigned)(4 * dg * dg) >= best_d) { /* this side cannot do better */
                if (side) down = -1; else up = mip_n;
                continue;
            }
            if (side) down--; else up++;
            if (m->a != alpha)
                continue;
            int dr = (int)m->r - cr, db = (int)m->b - cb;
            unsigned d = (unsigned)(2 * dr * dr + 4 * dg * dg + 3 * db * db);
            if (d < best_d)
                best_d = d, best = m->e;
        }
    }
    return best;
}
/* one 2x2 block of the level above (rows src, src_stride bytes a row) -> the entry for its texel */
static int mip_block_entry(const Raster *r, const unsigned char *src, int src_stride, int sx, int sy)
{
    const unsigned *pal = (const unsigned *)r->palette;
    unsigned sum_r = 0, sum_g = 0, sum_b = 0, alpha = 0;
    int first = -1, same = 1;
    for (int by = 0; by < 2; by++) {
        const unsigned char *br = src + (sy + by) * src_stride;
        for (int bx = 0; bx < 2; bx++) {
            int px = sx + bx;
            int e = r->depth == 8 ? br[px] : br[px >> 1] >> ((px & 1) * 4) & 15;
            unsigned c = pal[e];
            if (first < 0)
                first = e, alpha = c >> 24;
            else if (c >> 24 != alpha)
                return first;
            same &= e == first;
            sum_r += c & 255, sum_g += c >> 8 & 255, sum_b += c >> 16 & 255;
        }
    }
    if (same)
        return first;
    unsigned key = (sum_r + 2) >> 2 | ((sum_g + 2) >> 2) << 8 | ((sum_b + 2) >> 2) << 16 | alpha << 24;
    unsigned slot = key * 2654435761u >> 24;
    if (mip_w->e[slot] != 0xFFFF && mip_w->key[slot] == key)
        return mip_w->e[slot];
    int e = mip_nearest(key);
    if (e < 0)
        return first; /* cannot happen (first has this alpha and is used); kept safe */
    mip_w->key[slot] = key, mip_w->e[slot] = (unsigned short)e;
    return e;
}
/* level l in rows (stride bytes a row). Filtered: from level l - 1, which the call before left in out (2 x stride bytes
   a row; level 1 reads level 0): each row is made in row[] and then written over the level above in place (output row
   y ends before input row 2y + 2 starts), so the levels need no buffer of their own. Point: texel (x << l, y << l). */
static void mip_decimate(const Raster *r, int level, unsigned char *out, int stride)
{
    if (p4_mip_filter && mip_used && mip_w && r->palette && r->depth <= 8 && !swizzle_mips_alpha) {
        int w = r->width >> level, h = r->height >> level;
        const unsigned char *src = level == 1 ? r->originalPixels : out;
        int src_stride = level == 1 ? r->stride : 2 * stride;
        unsigned char row[512];
        for (int y = 0; y < h; y++) {
            memset(row, 0, stride);
            for (int x = 0; x < w; x++) {
                int e = mip_block_entry(r, src, src_stride, 2 * x, 2 * y);
                if (r->depth == 8)
                    row[x] = (unsigned char)e;
                else
                    row[x >> 1] |= e << ((x & 1) * 4);
            }
            memcpy(out + y * stride, row, stride);
        }
        return;
    }
    int w = r->width >> level, h = r->height >> level;
    memset(out, 0, stride * h);
    for (int y = 0; y < h; y++) {
        const unsigned char *row = r->originalPixels + (y << level) * r->stride;
        unsigned char *o = out + y * stride;
        for (int x = 0; x < w; x++) {
            int sx = x << level;
            if (r->depth == 32)
                memcpy(o + x * 4, row + sx * 4, 4);
            else if (r->depth == 16)
                memcpy(o + x * 2, row + sx * 2, 2);
            else if (swizzle_mips_alpha && r->palette && r->depth <= 8) { /* b490: the block's most opaque entry */
                const unsigned *pal = (const unsigned *)r->palette;
                int n = 1 << level, best = -1;
                unsigned best_a = 0;
                for (int by = 0; by < n; by++) {
                    const unsigned char *br = r->originalPixels + ((y << level) + by) * r->stride;
                    for (int bx = 0; bx < n; bx++) {
                        int px = sx + bx;
                        int e = r->depth == 8 ? br[px] : br[px >> 1] >> ((px & 1) * 4) & 15;
                        unsigned a = pal[e] >> 24;
                        if (best < 0 || a > best_a)
                            best = e, best_a = a;
                    }
                }
                if (r->depth == 8)
                    o[x] = (unsigned char)best;
                else
                    o[x >> 1] |= best << ((x & 1) * 4);
            } else if (r->depth == 8)
                o[x] = row[sx];
            else
                o[x >> 1] |= (row[sx >> 1] >> ((sx & 1) * 4) & 15) << ((x & 1) * 4);
        }
    }
}

static int swizzle_to_arena; /* b376: clut32 copies are caches: their swizzled texels go to the arena */
static void *swizzle_alloc(unsigned align, unsigned n)
{
    return swizzle_to_arena ? p4a_memalign(align, n) : memalign(align, n);
}
/* temporary rows: the arena when it has room (no short-lived hole between the game's blocks), else the heap */
static void *scratch_alloc(unsigned n)
{
    void *p = p4a_memalign(64, n);
    return p ? p : memalign(64, n);
}
static unsigned swizzle_us, swizzle_n; /* b513: for hitch_check */
static void hitch_check(void);
static void swizzle_raster_body(Raster *r, int later);
static void swz_retry_note(Raster *r);
static void swizzle_raster(Raster *r)
{
    unsigned t0 = sceKernelGetSystemTimeLow();
    swizzle_raster_body(r, 0);
    swizzle_us += sceKernelGetSystemTimeLow() - t0, swizzle_n++;
}
/* later: the rows may be in a list the GE has not finished (b572 retry): freed once it has */
static void swizzle_raster_body(Raster *r, int later)
{
    if (!r->originalPixels || swizzle_head(r->originalPixels))
        return;
    int wbytes = (r->stride + 15) & ~15, rows = (r->height + 7) & ~7;
    int levels = mip_levels(r), total = wbytes * rows, w, h;
    for (int l = 1; l < levels; l++)
        total += mip_level_size(r, l, &w, &h);
    unsigned char *base = swizzle_alloc(64, SWIZZLE_HEAD + total), *linear = 0;
    if (base && levels > 1 && !(linear = scratch_alloc(r->stride * r->height / 4))) {
        p4a_free(base);
        base = 0;
    }
    if (!base) { /* no room for the levels: level 0 only */
        levels = 1;
        total = wbytes * rows;
        base = swizzle_alloc(64, SWIZZLE_HEAD + total);
    }
    if (!base)
        return;
    unsigned char *pixels = base + SWIZZLE_HEAD;
    ge_swizzle(pixels, r->originalPixels, r->stride, r->height, wbytes, rows, 1);
    unsigned char *level = pixels + wbytes * rows;
    unsigned char used[32];
    MipWork work;
    MipEntry *sorted = work.sorted;
    if (levels > 1 && p4_mip_filter && r->palette && r->depth <= 8 && !swizzle_mips_alpha) { /* b805 */
        raster_used_entries(r, used);
        const unsigned *pal = (const unsigned *)r->palette;
        int n = 0;
        for (int e = 0; e < (1 << r->depth); e++) {
            if (!(used[e >> 3] >> (e & 7) & 1))
                continue;
            MipEntry m = { pal[e] >> 8 & 255, pal[e] & 255, pal[e] >> 16 & 255, pal[e] >> 24, (unsigned short)e };
            int i = n++;
            while (i > 0 && sorted[i - 1].g > m.g)
                sorted[i] = sorted[i - 1], i--;
            sorted[i] = m;
        }
        mip_used = used, mip_w = &work, mip_n = n;
        memset(work.e, 0xFF, sizeof work.e);
    }
    for (int l = 1; l < levels; l++) {
        int size = mip_level_size(r, l, &w, &h), stride = ((r->width >> l) * r->depth + 7) / 8;
        mip_decimate(r, l, linear, stride);
        ge_swizzle(level, linear, stride, r->height >> l, w, h, 1);
        level += size;
    }
    mip_used = 0, mip_w = 0, mip_n = 0;
    p4a_free(linear);
    SwizzleHead *head = (SwizzleHead *)base;
    *head = (SwizzleHead){ SWIZZLE_MAGIC, (unsigned)pixels ^ SWIZZLE_MAGIC, wbytes, rows, {0}, 0, levels };
    raster_used_entries(r, head->used); /* the levels' texels are a subset of level 0's: same entries, alpha */
    head->alpha_min = raster_alpha_min(r, head->used, &head->alpha_max);
    sceKernelDcacheWritebackRange(base, SWIZZLE_HEAD + total);
    if (later)
        ge_free_later(r->originalPixels);
    else
        p4a_free(r->originalPixels);
    r->originalPixels = pixels;
    swizzled_textures++;
    swizzled_bytes += wbytes * rows;
    if (levels > 1)
        mip_textures++, mip_bytes += total - wbytes * rows;
}

/* b572 p4_swizzle_retry 1: a native texture whose swizzle found no memory (the arena or heap full while it loaded)
   stayed in rows for good. PSP b570, Junes loaded under p4_probe_bind_pose 6 then released: the GE sampled rows
   (GE wait 0.4 -> 3 ms) and the raster's alpha was unknown (bound_alpha_min 0), so the static pack refused its
   geometry (sp_why 15) and that geometry took RenderWare's body every frame ("world direct not kept: multi"
   768 -> 4864 a window, ~3.9 ms a frame): 52 ms frames against 36.5 fresh, and a reload of the field kept it. Such
   rasters are remembered and swizzled again at a frame's start, one a frame while that works, 64 frames after one
   fails; the rows are freed once the GE is past the lists that may name them. 0: as b571. */
int p4_swizzle_retry = 1;
enum { SWZ_RETRY = 512 };
static Raster **swz_retry; /* heap on first use (.bss is full) */
static unsigned swz_retry_n, swz_retry_at, swz_retry_noted, swz_retry_done, swz_retry_failed, swz_retry_lost;
static void swz_retry_frame(void);
static void swz_retry_note(Raster *r)
{
    if (!p4_swizzle_retry || !r->originalPixels || swizzle_head(r->originalPixels))
        return;
    if (!swz_retry && !(swz_retry = calloc(SWZ_RETRY, sizeof *swz_retry))) {
        swz_retry_lost++;
        return;
    }
    for (unsigned i = 0; i < swz_retry_n; i++)
        if (swz_retry[i] == r)
            return;
    if (swz_retry_n == SWZ_RETRY) {
        swz_retry_lost++;
        return;
    }
    swz_retry[swz_retry_n++] = r, swz_retry_noted++;
}
static void swz_retry_forget(Raster *r)
{
    for (unsigned i = 0; i < swz_retry_n; i++)
        if (swz_retry[i] == r) {
            swz_retry[i] = swz_retry[--swz_retry_n];
            return;
        }
}

/* 0 when there is no memory for the rows: the GE image and its head stay as they were */
static int unswizzle_raster(Raster *r)
{
    const SwizzleHead *h = swizzle_head(r->originalPixels);
    if (!h)
        return 1;
    unsigned char *linear = memalign(64, r->stride * r->height);
    if (!linear)
        return 0;
    ge_swizzle(r->originalPixels, linear, r->stride, r->height, h->wbytes, h->rows, 0);
    free(r->originalPixels - SWIZZLE_HEAD);
    r->originalPixels = linear;
    return 1;
}
#include "clut32.h"
static void tex2d_report(void); /* im2d.h, b374 */
static void mask_tiles_report(void); /* im2d.h, b901 */

/* rwSTANDARDRASTERCREATE: retail's validation, then plain memory the GE can read. */
int p4r_003f7a70(void *out, Raster *r, int flags);
/* Render to texture (b165). A camera whose frame buffer is a camera texture (RenderWare type 5) draws into its own
   VRAM rectangle, and binding that raster samples the rectangle directly. Seen: 512x256x16 in a battle skill (PS0C2,
   skill 08C), 128x128x32 in event f007_002. Before this every camera drew onto the screen. VRAM: two frame buffers,
   depth, then the screen copy for feedback effects up to RTT_TAIL; only the tail (~136 KB) is free. The camera texture
   shares the screen's depth buffer: its clear and draws overwrite the top-left of the main scene's depth. */
enum { TYPE_CAMERA_TEXTURE = 5, RTT_SLOTS = 4, VRAM_END = 0x200000,
       RTT_FULL_BASE = 2 * STRIDE * SCREEN_H * 4 + STRIDE * SCREEN_H * 2, /* = HALF_VRAM, the screen copy */
       RTT_TAIL = (RTT_FULL_BASE + STRIDE * (SCREEN_H + 1) * 4 + 0x1fff) & ~0x1fff };
int p4_rtt = 1;       /* 0: camera textures draw onto the screen, as before b165 */
int p4_rtt_scale = 0; /* 0: full size if the free VRAM tail holds it, else half; 1: full size, taking the screen
                         copy's VRAM (feedback effects then copy the screen to RAM, p4_feedback_half 0); 2: half */
/* b625 p4_vram_rtt (4 MB mode only, vram_span.h): 1: a camera texture that does not fit the free tail takes the last 256 KB
   of the upper eDRAM at full size, instead of half size or the screen copy's place. 2: every new one does (test). The spans
   keep out of that part while the switch is on. Off: as before. */
int p4_vram_rtt = 0;
enum { RTT_UPPER = 0x3C0000, RTT_UPPER_END = 0x400000 };
static int vp_have(void);
static int vs_rtt_room(void);
extern int p4_feedback_half;
/* b587: the RAM copy of the screen (1 MB) is read only while p4_feedback_half is 0; the default 1 keeps it in VRAM.
   Taken when that mode starts (a camera texture over the VRAM copy, or a poke), never in a default run, and kept: the
   GE may still read it a frame later. */
static int feedback_ram_ready(void)
{
    if (!feedback_pixels) {
        if (!(feedback_pixels = memalign(64, 512 * 512 * 4))) {
            p4_log("screen feedback copy: no 1 MB in RAM\n");
            return 0;
        }
        memset(feedback_pixels, 0, 512 * 512 * 4);
        sceKernelDcacheWritebackInvalidateRange(feedback_pixels, 512 * 512 * 4);
        p4_log("screen feedback copy: 1 MB in RAM at %x\n", (unsigned)feedback_pixels);
    }
    return 1;
}
typedef struct { Raster *raster; unsigned offset, bytes; int w, h, psm, scale, fade; } RttSlot; /* fade: b332 */
static RttSlot rtt[RTT_SLOTS];
static RttSlot *rtt_target; /* the camera texture being drawn into; 0: the screen */
/* b792 diagnostic p4_shot_rtt: a p4_shot also carries the 8888 camera textures up to 128x128 (the field shadow
   cameras), as they were at the shown frame, over the shot's top left: RGB in the top row, the alpha byte (the
   silhouette's stencil) as grey below it. */
#ifdef P4_HW_PROFILE
int p4_shot_rtt = 0;
#else
#define p4_shot_rtt 0
#endif
static void shot_rtt(unsigned short *out)
{
    int x0 = 0;
    for (int i = 0; p4_shot_rtt && i < RTT_SLOTS && x0 + 128 <= 480; i++) {
        const RttSlot *r = &rtt[i];
        if (!r->raster || r->psm != GU_PSM_8888 || r->w > 128 || r->h > 128)
            continue;
        const unsigned *in = (const unsigned *)(0x44000000 + r->offset);
        for (int y = 0; y < r->h; y++)
            for (int x = 0; x < r->w; x++) {
                unsigned c = in[y * r->w + x], a = c >> 24;
                out[y * 480 + x0 + x] = (unsigned short)(((c >> 3) & 0x1f) << 11 | ((c >> 10) & 0x3f) << 5 | ((c >> 19) & 0x1f));
                if (y + 130 < 272)
                    out[(y + 130) * 480 + x0 + x] = (unsigned short)((a >> 3) << 11 | (a >> 2) << 5 | (a >> 3));
            }
        x0 += r->w + 4;
    }
}
static int rtt_restore;     /* a target vanished outside a list: the next list starts by binding the screen */
static unsigned rtt_passes, rtt_clears, rtt_atomics, rtt_2d, rtt_sampled; /* per 256 frames, for the log */
#ifdef P4_HW_PROFILE
int p4_rtt_census = 0; /* b401: the geometries drawn into camera textures, logged with the rtt line */
#else
#define p4_rtt_census 0
#endif
enum { RTT_CENSUS = 32 };
static struct { const void *g; unsigned calls; int verts, skinned, w, h; } *rtt_census; /* heap since b625: .bss is full */
static int target_w = SCREEN_W, target_h = SCREEN_H;
static float target_sx = SCREEN_W / 640.0f, target_sy = SCREEN_H / 448.0f; /* game 2D coordinates to target pixels */

static RttSlot *rtt_find(const Raster *r)
{
    for (int i = 0; r && i < RTT_SLOTS; i++)
        if (rtt[i].raster == r)
            return &rtt[i];
    return 0;
}
static int rtt_place(unsigned base, unsigned bytes, unsigned *at, unsigned end)
{
    unsigned candidates[RTT_SLOTS + 1];
    int n = 0;
    candidates[n++] = base;
    for (int i = 0; i < RTT_SLOTS; i++)
        if (rtt[i].raster && rtt[i].offset + rtt[i].bytes >= base)
            candidates[n++] = (rtt[i].offset + rtt[i].bytes + 0x1fff) & ~0x1fffu;
    for (int c = 0; c < n; c++) {
        unsigned a = candidates[c];
        int ok = a >= base && a + bytes <= end;
        for (int i = 0; ok && i < RTT_SLOTS; i++)
            if (rtt[i].raster && a < rtt[i].offset + rtt[i].bytes && rtt[i].offset < a + bytes)
                ok = 0;
        if (ok) {
            *at = a;
            return 1;
        }
    }
    return 0;
}
static RttSlot *rtt_get(Raster *r)
{
    RttSlot *s = rtt_find(r), *free_slot = 0;
    if (s || !p4_rtt || !r || (r->cType & TYPE_MASK) != TYPE_CAMERA_TEXTURE)
        return s;
    for (int i = 0; i < RTT_SLOTS && !free_slot; i++)
        if (!rtt[i].raster)
            free_slot = &rtt[i];
    int bpp = r->depth == 16 ? 2 : 4, full_w = 8, full_h = 8;
    while (full_w < r->width && full_w < 512)
        full_w <<= 1;
    while (full_h < r->height && full_h < 512)
        full_h <<= 1;
    for (int scale = p4_rtt_scale == 2 ? 2 : 1; free_slot && scale <= 2; scale++) {
        int w = full_w / scale, h = full_h / scale;
        unsigned up;
        if (p4_vram_rtt && scale == 1 && (p4_vram_rtt == 2 || !rtt_place(RTT_TAIL, w * h * bpp, &up, VRAM_END)) && vp_have() && vs_rtt_room() &&
            rtt_place(RTT_UPPER, w * h * bpp, &up, RTT_UPPER_END)) {
            *free_slot = (RttSlot){ r, up, w * h * bpp, w, h, bpp == 2 ? GU_PSM_5551 : GU_PSM_8888, 1, 0 };
            p4_log("rtt raster %x %dx%dx%d -> %dx%d at vram %x (upper eDRAM)\n", (unsigned)r, r->width, r->height, r->depth, w, h, up);
            return free_slot;
        }
        unsigned bytes = w * h * bpp, base = scale == 1 && p4_rtt_scale == 1 ? RTT_FULL_BASE : RTT_TAIL, at;
        if (!rtt_place(base, bytes, &at, VRAM_END))
            continue;
        if (base == RTT_FULL_BASE && !feedback_ram_ready()) /* b587: nowhere to move the copy: the half-size slot instead */
            continue;
        if (base == RTT_FULL_BASE)
            p4_feedback_half = 0;
        *free_slot = (RttSlot){ r, at, bytes, w, h, bpp == 2 ? GU_PSM_5551 : GU_PSM_8888, scale, 0 };
        p4_log("rtt raster %x %dx%dx%d -> %dx%d at vram %x scale %d\n", (unsigned)r, r->width, r->height, r->depth, w, h, at, scale);
        return free_slot;
    }
    static int refused;
    if (refused++ < 4)
        p4_log("rtt raster %x %dx%dx%d: no VRAM, drawn on the screen\n", (unsigned)r, r->width, r->height, r->depth);
    return 0;
}
/* b785 p4_shadow_reuse (census FIXES in k_shadow.c): the field shadow camera (Junes, Living Room) redraws a caster's
   128x128 silhouette every other drawn frame. The camera is still placed on the caster every frame, so the shadow
   follows it; in between, the texture keeps the last silhouette (no clear, no model draws, no fade strips): the pose
   in the shadow lags by one frame. A caster drawn in full in the drawn frame before may reuse; a new or returning one
   draws first. s784 Junes standing (profiled): the shadow camera task 4.9 M cycles a frame of 14.6 M. Undrawn ticks
   are as before (frames are counted by drawn game ticks: the decision holds through a tick). 0: every frame, as the game. */
int p4_shadow_reuse = 0;
static unsigned shadow_reused, shadow_full, shadow_drawn_index, shadow_seen_frame;
static int shadow_keep_fade; /* the next camera texture bind keeps its fade flag (a reused pass draws no strips) */
enum { SHADOW_CAMS = 16 };
static struct { const void *camera; unsigned full, decided; int reuse; } shadow_cam[SHADOW_CAMS];
int p4_shadow_reuse_cam(void *camera)
{
    if (!p4_shadow_reuse || skip_frame || !camera)
        return 0;
    if (shadow_seen_frame != p4_anim_tick)
        shadow_seen_frame = p4_anim_tick, shadow_drawn_index++;
    unsigned d = shadow_drawn_index;
    int i, free_i = -1, old_i = 0;
    for (i = 0; i < SHADOW_CAMS && shadow_cam[i].camera != camera; i++) {
        if (!shadow_cam[i].camera && free_i < 0)
            free_i = i;
        if (d - shadow_cam[i].decided > d - shadow_cam[old_i].decided)
            old_i = i;
    }
    if (i == SHADOW_CAMS) {
        i = free_i >= 0 ? free_i : old_i;
        shadow_cam[i].camera = camera;
        shadow_cam[i].full = shadow_cam[i].decided = d - 100;
    }
    if (shadow_cam[i].decided != d) {
        shadow_cam[i].decided = d;
        shadow_cam[i].reuse = shadow_cam[i].full == d - 1;
        if (shadow_cam[i].reuse)
            shadow_reused++;
        else
            shadow_cam[i].full = d, shadow_full++;
    }
    return shadow_cam[i].reuse;
}
void p4_shadow_keep_fade(void) { shadow_keep_fade = 1; }
/* Point the GE at a camera texture (s) or back at the screen (0). Needs an open list. */
static void rtt_bind_target(RttSlot *s)
{
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    if (rtt_target && rtt_target != s)
        sceGuTexFlush(); /* the texture cache may hold the rectangle as it was before this pass */
    rtt_target = s;
    if (s && shadow_keep_fade)
        shadow_keep_fade = 0; /* b785: a reused shadow pass keeps the texture and its fade */
    else if (s)
        s->fade = 0; /* b332: set again if this pass draws a shadow fade */
    rtt_passes += s != 0;
    target_w = s ? s->w : SCREEN_W;
    target_h = s ? s->h : SCREEN_H;
    target_sx = s ? (float)s->w / s->raster->width : SCREEN_W / 640.0f;
    target_sy = s ? (float)s->h / s->raster->height : SCREEN_H / 448.0f;
    if (s)
        sceGuDrawBufferList(s->psm, (void *)s->offset, s->w);
    else
        sceGuDrawBufferList(GU_PSM_8888, draw_buffer, STRIDE);
    sceGuOffset(2048 - target_w / 2, 2048 - target_h / 2);
    sceGuViewport(2048, 2048, target_w, target_h);
    sceGuScissor(0, 0, target_w, target_h);
}

/* b586 memory audit: every raster with pixels (memstat builds only: MEMSTAT file), for the memaudit textures line */
enum { RA_MAX = 4096 };
static Raster **ra_list;
static int ra_n;
static void raster_audit_add(Raster *r)
{
    if (!p4_memstat || (!ra_list && !(ra_list = calloc(RA_MAX, sizeof *ra_list))) || ra_n >= RA_MAX)
        return;
    ra_list[ra_n++] = r;
}
static void raster_audit_remove(Raster *r)
{
    for (int i = 0; i < ra_n; i++)
        if (ra_list[i] == r) {
            ra_list[i] = ra_list[--ra_n];
            return;
        }
}
static int raster_rows_scratch; /* b519: func_003fd940 creates a native texture */
/* b519: rows the swizzle did not replace (switch off, no memory) are the raster's for good: off the arena */
static void raster_rows_home(Raster *r)
{
    if (!r->originalPixels || swizzle_head(r->originalPixels) || !p4_arena_owns(r->originalPixels))
        return;
    unsigned char *rows = memalign(64, r->stride * r->height);
    if (!rows)
        return; /* stays in the arena: still a valid block */
    memcpy(rows, r->originalPixels, r->stride * r->height);
    sceKernelDcacheWritebackRange(rows, r->stride * r->height);
    p4a_free(r->originalPixels);
    r->originalPixels = rows;
}

int func_003f98a0(void *out, Raster *r, int flags)
{
    if (!p4r_003f7a70(out, r, flags)) {
        p4_log("TRACE raster refused %dx%dx%d flags %x\n", r->width, r->height, r->depth, flags);
        p4_backtrace();
        return 0;
    }
    r->cpPixels = r->palette = r->originalPixels = 0;
    if ((r->cFlags & DONT_ALLOCATE) || (r->cType & TYPE_MASK) == TYPE_CAMERA || (r->cType & TYPE_MASK) == TYPE_ZBUFFER)
        return 1;
    r->stride = (r->width * r->depth + 7) / 8;
    /* b519: a native texture's rows only live until swizzle_raster replaces them (func_003fd940): the arena first, so
       the game's heap gets the swizzled block alone and no hole where the rows were */
    r->originalPixels = raster_rows_scratch ? scratch_alloc(r->stride * r->height) : memalign(64, r->stride * r->height);
    if (r->originalPixels && r->depth <= 8)
        r->palette = memalign(64, 4 << r->depth);
    if (r->originalPixels && (r->depth > 8 || r->palette)) {
        raster_audit_add(r); /* b586 */
        return 1;
    }
    /* RwRasterCreate frees only the raster header on failure: no pixels without their palette
       (from the persona4-portable fork, perf02) */
    p4_log("TRACE raster no memory %dx%dx%d stride %d flags %x type %x\n", r->width, r->height, r->depth, r->stride, flags, r->cType);
    free(r->originalPixels);
    r->originalPixels = 0;
    return 0;
}

/* rwSTANDARDRASTERDESTROY */
static unsigned texture_generation;
/* b439: which raster changed, not only that one did. Every lock, unlock, palette change and destroy bumped the one
   texture_generation, and every static list keyed on it was recorded again: in a dialogue each typed letter
   (the font raster) re-recorded the whole room, ~200 lists, up to 445 ms in one frame with b438's compiled lists.
   A static list now keeps the rasters it binds and their generations (sl_tex_key); texture_epoch covers the global
   changes (switches, the movie's end). A full table (RGEN_SLOTS distinct rasters changed) falls back to the old
   global key. */
enum { RGEN_SLOTS = 4096, SL_TEX = 16 };
static struct RasterGen { const void *r; unsigned gen; } *rgen;
static int rgen_full;
static unsigned texture_epoch;
static int sl_recording; /* b258 (static_list.h): a static list is being recorded */
static const void *sl_tex[SL_TEX];
static int sl_ntex; /* rasters bound while recording; > SL_TEX: too many, the list keeps the global key */
/* b454: the last rasters changed, for world_direct.h: an entry checks only these against its own rasters */
enum { RCHG = 32 };
static struct { const void *r; unsigned gen; } rchg[RCHG];
static unsigned rchg_n;
static void vt_forget(const Raster *r); /* b605 vram_span.h */
static void vt_choose(const Raster *const *hot, int n);
static void raster_remake(const void *r);
static void raster_changed(const void *r)
{
    vt_forget(r);
    raster_remake(r);
}
/* every prepared list that binds r is made again (raster_changed's part that is not about the texels) */
static void raster_remake(const void *r)
{
    texture_generation++;
    rchg[rchg_n++ & (RCHG - 1)].r = r, rchg[(rchg_n - 1) & (RCHG - 1)].gen = texture_generation;
    if (rgen_full)
        return;
    if (!rgen && !(rgen = calloc(RGEN_SLOTS, sizeof *rgen))) {
        rgen_full = 1;
        return;
    }
    unsigned h = ((unsigned)r >> 4) * 2654435761u >> 20;
    for (int n = 0; n < RGEN_SLOTS; n++, h = (h + 1) & (RGEN_SLOTS - 1))
        if (rgen[h].r == r || !rgen[h].r) {
            rgen[h].r = r, rgen[h].gen = texture_generation;
            return;
        }
    rgen_full = 1;
}
P4_HOT static unsigned raster_gen(const void *r)
{
    if (!rgen)
        return 0;
    unsigned h = ((unsigned)r >> 4) * 2654435761u >> 20;
    for (int n = 0; n < RGEN_SLOTS && rgen[h].r; n++, h = (h + 1) & (RGEN_SLOTS - 1))
        if (rgen[h].r == r)
            return rgen[h].gen;
    return 0;
}
static void sl_tex_note(const void *r)
{
    for (int i = 0; i < sl_ntex && i < SL_TEX; i++)
        if (sl_tex[i] == r)
            return;
    if (sl_ntex < SL_TEX)
        sl_tex[sl_ntex] = r;
    sl_ntex++;
}
static int render_state[64]; /* MAX_STATE */
int func_003fb830(void *out, Raster *r)
{
    translucent_flush();
    raster_changed(r); /* b258: prepared lists that bind it are made again */
    if (render_state[1] == (int)r)
        render_state[1] = 0; /* no Im2D draw binds a freed raster (persona4-portable VELOCITY01 STABILITY 01) */
    RttSlot *slot = rtt_find(r);
    if (slot) {
        if (rtt_target == slot && in_frame)
            rtt_bind_target(0);
        else if (rtt_target == slot)
            rtt_target = 0, rtt_restore = 1; /* begin_frame binds the screen in the next list */
        slot->raster = 0;
    }
    clut32_drop(r);
    swz_retry_forget(r);
    raster_audit_remove(r); /* b586 */
    if (!(r->cFlags & DONT_ALLOCATE)) {
        ge_free_later(swizzle_head(r->originalPixels) ? r->originalPixels - SWIZZLE_HEAD : r->originalPixels);
        ge_free_later(r->palette); /* b494: the list in flight may still read them */
    }
    return 1;
}

/* GE textures stay in RAM; the PS2's seven-slot VRAM residency cache does not own them. */
int RpSkyTexCacheRasterLock(Raster *raster, int locked) { return 1; }

/* rwSTANDARDCAMERABEGINUPDATE */
int func_003f6a10(void *out, void *camera)
{
    translucent_flush();
    if (SKIPPING) {
        current_camera = camera;
        return 1;
    }
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    current_camera = camera;
    begin_frame();
    if (p4_probe_2d == 3 && census2d_shown < 64)
        census2d_shown++, p4_log("census2d camera begin %x raster %x\n", (unsigned)camera, *(unsigned *)((char *)camera + 0x60));
    {
        static void *seen[16];
        static int seen_n;
        Raster *fb = *(Raster **)((char *)camera + 0x60);
        int known = 0;
        for (int i = 0; i < seen_n; i++)
            known |= seen[i] == (void *)fb;
        if (!known && seen_n < 16) {
            seen[seen_n++] = fb;
            if (fb)
                p4_log("camera %x raster %x %dx%dx%d type %x flags %x parent %x pixels %x\n", (unsigned)camera, (unsigned)fb, fb->width, fb->height,
                       fb->depth, fb->cType, fb->cFlags, (unsigned)fb->parent, (unsigned)fb->originalPixels);
            else
                p4_log("camera %x raster 0\n", (unsigned)camera);
        }
        RttSlot *slot = rtt_get(fb);
        if (slot != rtt_target)
            rtt_bind_target(slot);
    }
    return 1;
}

/* rwSTANDARDCAMERAENDUPDATE: a camera texture pass hands the GE back to the screen. */
int func_003f73d0(void *out, void *camera)
{
    translucent_flush();
    if (rtt_target && in_frame)
        rtt_bind_target(0);
    return 1;
}

/* A clear as 32-pixel-wide sprites: the GE fills one 8888 texture-cache-wide column at a time, a full-screen sprite
   walks across rows (PPSSPP docs, GE performance: "never clear using a single rectangle"). The colour carries the
   stencil in its alpha, as sceGuClear does for 8888. */
int p4_clear_stripes = 1;
static void fill_target(unsigned colour, unsigned short depth)
{
    typedef struct { unsigned colour; short x, y, z, pad; } ClearVertex;
    int width = !p4_clear_stripes ? target_w : rtt_target && rtt_target->psm == GU_PSM_5551 ? 64 : 32;
    const int count = (target_w + width - 1) / width * 2;
    ClearVertex *v = sceGuGetMemory(count * sizeof *v);
    for (int i = 0; i < count / 2; i++) {
        int x1 = (i + 1) * width < target_w ? (i + 1) * width : target_w;
        v[2 * i] = (ClearVertex){ colour, i * width, 0, depth, 0 };
        v[2 * i + 1] = (ClearVertex){ colour, x1, target_h, depth, 0 };
    }
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, count, 0, v);
}

static void clear_striped(int bits, unsigned colour, unsigned short depth)
{
    gu_dirty();
    sceGuSendCommandi(211, (bits & 7) << 8 | 1); /* CLEARMODE on, with the buffers to write */
    fill_target(colour, depth);
    sceGuSendCommandi(211, 0);
}

/* rwSTANDARDCAMERACLEAR: colour is RwRGBA, R first like the GE. */
int func_003f7490(void *camera, unsigned *colour, int mask)
{
    translucent_flush();
    if (SKIPPING)
        return 1;
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    if (p4_probe_2d == 3 && census2d_shown < 64)
        census2d_shown++, p4_log("census2d camera clear mask %d colour %08x\n", mask, *colour);
    int bits = (mask & 1 ? GU_COLOR_BUFFER_BIT | GU_STENCIL_BUFFER_BIT : 0) | (mask & 2 ? GU_DEPTH_BUFFER_BIT : 0);
    list_mark(LK_OTHER, camera, 0, 0); /* b722 */
    in_camera_clear = 1; /* b379: a clear is not a draw (no decal bias sync) */
    begin_frame();
    in_camera_clear = 0;
    /* b333: the game clears a camera before its begin update (Junes / Living Room shadow camera): clear the camera's
       own texture, not whatever is bound. Before, the texture was never cleared and the silhouettes piled up. */
    RttSlot *was = rtt_target, *own = rtt_get(*(Raster **)((char *)camera + 0x60));
    if (own != was)
        rtt_bind_target(own);
    rtt_clears += rtt_target != 0;
    int timed = ge_time_begin();
    sceGuClearColor(*colour);
    sceGuClearStencil(*colour >> 24);
    sceGuClearDepth(0);
    sceGuPixelMask(0);
    if (bits && p4_clear_stripes)
        clear_striped(bits, *colour, 0);
    else if (bits)
        sceGuClear(bits); /* The SDK uses a single sprite without GU_FAST_CLEAR_BIT. */
    ge_time_end(timed, 3);
    if (own != was)
        rtt_bind_target(was);
    return 1;
}

/* What the game is doing, for the log: sequence and running tasks. */
static void watch(void)
{
    unsigned task = G32(0xb1a8 - 0x10000);
    int *work = task ? *(int **)(task + 0x38) : 0;
    static int last = -2;
    if (work && work[1] != last) {
        last = work[1];
        p4_log("sequence %d previous %d\n", work[1], work[2]);
    }
}

/* Probe: who empties the device table. Slots 0x887300 up to 0x887314: render state set and get, Im2D. */
static void watch_device_table(int frame)
{
    static unsigned saved[6];
    static int reported;
    for (int i = 0; i < 6; i++) {
        unsigned now = R32(0x887300 + i * 4);
        if (now)
            saved[i] = now;
        else if (saved[i]) {
            if (!reported++)
                p4_log("TRACE device slot %d emptied by frame %d\n", i, frame);
            R32(0x887300 + i * 4) = saved[i];
        }
    }
}

static int pipe_last_list = -1; /* the GE list id and end of the frame handed to the flip thread, for the watchdog */
static void *pipe_last_end;
static unsigned pipe_watchdog_gave_up;
int p4_vsync_late = 1; /* 0: a frame slower than its vblank cap flips at once instead of waiting for the next vblank */
/* rwSTANDARDRASTERSHOWRASTER */
int p4_video_renderer_begin(void);
void p4_video_renderer_end(void);
static void cc_report(void); /* cov_census.h */
static void la_report_now(void); /* b889 list_audit.h */
#ifdef P4_HW_PROFILE
/* b844: hwperf's cpu_us holds the undrawn tick before a drawn one; here each kind by itself, present to present */
static unsigned tick_from, tick_us[2], tick_n[2];
#endif
int func_003f79b0(void *raster, void *device, int flags)
{
    translucent_flush();
    mb_present(); /* b840: no frame ends with bone matrices on the ME */
    if (skip_frame && !in_frame) { /* a skipped frame: logic ran, nothing was drawn */
        skipped_frames++;
        FL_ADD(undrawn, 1), fl_pad();
        skip_decide(skip_cap);
        lp_undrawn();
#ifdef P4_HW_PROFILE
        unsigned t = sceKernelGetSystemTimeLow();
        if (tick_from)
            ft_note(2, t - tick_from); /* b866 */
        tick_us[1] += tick_from ? t - tick_from : 0, tick_n[1]++, tick_from = t;
#endif
        return 1;
    }
    skip_cap = 2; /* the game clock is 1/30 s a frame everywhere (iGpffff8040); b148 took 60 Hz where the field noise pass was off and ran the game at ~37 frames a second */
    skip_frame = 0;
    skip_decide(skip_cap); /* for the next frame; nothing below draws */
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    static int frames;
    static unsigned last_vblank;
    if (p4_timeline)
        tl_frame[(ge_queued + 1) & 7].present = tl_now();
    static int cull_back_seen;
    int cull_now = p4_cull_back | (p4_cull_char < 0 ? p4_light_char : p4_cull_char) << 8; /* b634: and the class it culls */
    if (cull_now != cull_back_seen) /* b382: prepared lists hold the cull state */
        cull_back_seen = cull_now, texture_generation++, texture_epoch++;
    static int clut32_seen;
    if (p4_clut32 != clut32_seen) /* b370: prepared lists that bound a 32-bit texture are made again */
        clut32_seen = p4_clut32, texture_generation++, texture_epoch++;
    { static int tex_probe_seen; /* b1395: prepared lists rebind */
      extern int p4_mip_bias;
      int now = p4_probe_tlevel | p4_probe_tfilter << 8 | (p4_mip_bias & 0xff) << 16 | p4_probe_fill << 24;
      if (now != tex_probe_seen) tex_probe_seen = now, texture_generation++, texture_epoch++; }
#ifdef P4_HW_PROFILE
    static unsigned present_end, window_start, samples, cpu_us, ge_us, vblank_us;
    unsigned before_sync = sceKernelGetSystemTimeLow();
    if (present_end)
        cpu_us += before_sync - present_end, tick_us[0] += before_sync - tick_from, tick_n[0]++,
            ft_note(1, before_sync - tick_from); /* b866 */
    ft_heap();
#endif
    lp_drawn();
    FL_NOW(ge_queued + 1, present), fl_costs(), fl_pad();
    watch_device_table(frames);
    { /* b325: the frame's display list peak (LIST_WORDS words, list_room refuses draws near the end); b721: by kind */
        list_book(LK_OTHER);
        unsigned used = list_used();
        if (used > list_peak_words)
            list_peak_words = used, memcpy(lk_peak, lk_words, sizeof lk_peak), lk_peak_blocks = list_block_words,
            memcpy(lk_peak_top, lk_top, sizeof lk_peak_top);
        if (lh_on) /* b722: past 3/4 of the list: the report (list_hunt.h) */
            lh_report(used, frames);
        if (used > LIST_CAP - LIST_RESERVE && list_full_logged < 8) {
            list_full_logged++;
            p4_log("TRACE display list nearly full: %u of %u words, frame %d\n", used, (unsigned)LIST_WORDS, frames);
            list_kinds_log("TRACE  ", lk_words, list_block_words);
        }
        if (used > LIST_CAP && list_overruns++ < 8) /* past the end: a writer that no check bounds */
            p4_log("TRACE display list OVERRUN: %u of %u words, frame %d\n", used, (unsigned)LIST_WORDS, frames);
        memset(lk_words, 0, sizeof lk_words);
        memset(lk_top, 0, sizeof lk_top);
        lk_mark = 0, lk_kind = LK_OTHER, list_block_words = 0, lk_top_min = 0, lh_on = 0;
        list_frame_pool = list_frame_unused = list_frame_given = 0;
    }
    int present_new_frame = in_frame;
    if (present_new_frame && p4_fps_overlay && !rtt_target)
        fps_draw();
    if (p4_exp_ge_time)
        ge_time_frames++;
    prof_begin(PROF_SYNC);
    int pipe = p4_pipeline && flip_thread >= 0;
    unsigned ge_prof_wait_from = p4_ge_prof ? tl_now() : 0; /* b711: the CPU's work on this list ends here */
    if (vertex_used > pipe_peak_v) pipe_peak_v = vertex_used;
    if (vertex_used + flat_taken > pipe_peak_t) pipe_peak_t = vertex_used + flat_taken;
    if (flat_taken > pipe_peak_top) pipe_peak_top = flat_taken;
    if (index_used > pipe_peak_i) pipe_peak_i = index_used;
    if (pipe) {
        /* frame N-1 on screen: this list may run and be handed to the flip thread. b115 hung here entering a battle
           (queued 0x704, finished 0x703, shown 0x703, gate closed): the GE never finished the last list. After 250 ms
           log what the GE says about it and move its stall to its end; after 1 s stop waiting. */
        unsigned waited_from = sceKernelGetSystemTimeLow();
        int kicked = 0;
        while ((int)(shown_seq - ge_queued) < 0) {
            flip_wait(FLIP_SHOWN, 2000);
            unsigned waited = sceKernelGetSystemTimeLow() - waited_from;
            if (!kicked && waited > 250000) {
                kicked = 1;
                int state = pipe_last_list >= 0 ? sceGeListSync(pipe_last_list, 1) : -1;
                p4_log("TRACE pipeline watchdog: queued %u finished %u shown %u flip %u gate %d/%u depth %d list %x state %d end %p\n",
                       ge_queued, ge_finished, shown_seq, flip_seq, gate_closed, gate_seq, gu_object_stack_depth,
                       pipe_last_list, state, pipe_last_end);
                /* the last word of each kind the GE executed: which draw it is stuck in */
                p4_log("TRACE watchdog GE base %08x vaddr %08x iaddr %08x prim %08x vtype %08x\n",
                       sceGeGetCmd(0x10), sceGeGetCmd(0x01), sceGeGetCmd(0x02), sceGeGetCmd(0x04), sceGeGetCmd(0x12));
                p4_log("TRACE watchdog GE jump %08x call %08x signal %08x tbp0 %08x tbw0 %08x lists %p\n",
                       sceGeGetCmd(0x08), sceGeGetCmd(0x0A), sceGeGetCmd(0x0E), sceGeGetCmd(0xA0), sceGeGetCmd(0xA8), (void *)list_store);
                if (pipe_last_list >= 0 && pipe_last_end)
                    sceGeListUpdateStallAddr(pipe_last_list, pipe_last_end);
            } else if (kicked == 1 && waited > 1000000) {
                kicked = 2;
                p4_log("TRACE pipeline watchdog: still waiting after 1 s (finished %u shown %u state %d), going on\n",
                       ge_finished, shown_seq, pipe_last_list >= 0 ? sceGeListSync(pipe_last_list, 1) : -1);
                pipe_watchdog_gave_up++;
                break;
            }
        }
        if (p4_ge_prof || gp_pending) /* b711: the GE is idle; the list's last signal, then its release */
            ge_prof_present(ge_prof_wait_from, pipe);
        FL_NOW(ge_queued + 1, resumed);
        gate_at_present = 1; /* b364: with p4_list_double the only place the gate opens */
        gate_poll();
        gate_at_present = 0;
        if (p4_timeline)
            tl_frame[(ge_queued + 1) & 7].resumed = tl_now();
    } else {
        while (flip_seq != shown_seq) /* a frame the flip thread still has to show */
            sceKernelDelayThread(100);
        if (gate_closed) {
            gate_closed = 0;
            gu_object_stack_depth = 0;
        }
        int finished = in_frame;
        if (in_frame) {
            sceGuFinish();
            ge_queued++;
            in_frame = 0;
        }
        sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
        if (gd.stage == 1) { /* the GE is idle and the next list not started: its state starts the dump */
            gd_capture_init();
            gd.stage = 2;
        } else if (gd.stage == 2 && finished) {
            gd_record((unsigned)gu_list->start, (unsigned)gu_list->current, (unsigned)draw_buffer);
            p4_pipeline = gd.saved_pipeline;
            gd.stage = 0;
        }
    }
    prof_end(PROF_SYNC);
#ifdef P4_HW_PROFILE
    unsigned after_sync = sceKernelGetSystemTimeLow();
    ge_us += after_sync - before_sync;
#endif
    lp_synced();
    vertex_used = index_used = flat_taken = 0;
    hitch_check(); /* b513 */
    disk_jobs_reap(); /* b535 */
#ifdef P4_LIGHT_PROF
    { extern int p4_opentest; void open_test(void); if (p4_opentest) open_test(); } /* b880 */
#endif
    cache_frame++;
    swz_retry_frame(); /* b572 */
    pressure_flush_check(); /* b583 */
    static_group_trim(); /* b763 */
    { void p4_mesh_cache_trim(void); p4_mesh_cache_trim(); } /* b572 */
    { extern volatile int p4_cache_flush_pending; extern unsigned p4_mesh_cache_release(void);
      if (p4_cache_flush_pending) p4_cache_flush_pending = 0, p4_mesh_cache_release(), load_release_pending = p4_load_release; }
    ptank_spill_collect(0);
    feedback_captured = 0;
    feedback_dirty = 0, fb_dx0 = fb_dy0 = fb_dx1 = fb_dy1 = 0;
    /* The game advances a fixed 1/30 s a frame everywhere (PS2: 60 VPS, 30 FPS): never show more than one frame per two vblanks. */
    unsigned elapsed = (unsigned)sceDisplayGetVcount() - last_vblank;
    int wait = frames && elapsed < 2 ? 2 - elapsed : 1;
    if (pipe) /* the flip thread waits for the vblank; here only a frame faster than that waits */
        wait = 2 - (int)elapsed;
    else if (!p4_vsync_late && frames && elapsed >= 2u)
        wait = 0; /* already slower than the cap: show it now (may tear) rather than idle up to a vblank (b86: ~10 ms) */
    prof_begin(PROF_VBLANK);
    while (wait-- > 0)
        sceDisplayWaitVblankStart();
    prof_end(PROF_VBLANK);
    last_vblank = sceDisplayGetVcount();
    void *other = draw_buffer ? (void *)0 : (void *)(STRIDE * SCREEN_H * 4);
    if (pipe) {
        if (in_frame) {
            sceGuFinish();
            pipe_last_list = ge_list_executed[0];
            pipe_last_end = gu_list->current;
            ge_queued++;
            in_frame = 0;
            flip_fb = draw_buffer;
            flip_seq = ge_queued;
            flip_signal(FLIP_WORK);
            draw_buffer = other;
        }
        gate_close(ge_queued); /* the next list draws into the buffer on screen until this one is shown */
        if (p4_timeline) { /* the frame just queued is ge_queued; log the one three back, which is shown by now */
            const TlFrame *o = &tl_frame[(ge_queued - 3) & 7];
            if (o->start && o->shown) {
                p4_log("TL frame %u: first draw %d present %d resumed %d gate %d ge done %d shown %d us\n", ge_queued - 3,
                       o->first ? (int)(o->first - o->start) : -1, (int)(o->present - o->start), (int)(o->resumed - o->start),
                       o->gate ? (int)(o->gate - o->start) : -1, (int)(o->gedone - o->start), (int)(o->shown - o->start));
#ifdef P4_HW_PROFILE
                p4_timeline--;
#endif
            }
            TlFrame *n = &tl_frame[(ge_queued + 1) & 7];
            memset(n, 0, sizeof *n);
            n->start = tl_now();
        }
        pipe_set ^= 1;
        list = list_store[pipe_set];
        vertex_pool = vertex_store + pipe_set * (POOL_VERTICES / 2);
        index_pool = index_store + pipe_set * (POOL_INDICES / 2);
        vertex_cap = POOL_VERTICES / 2;
        index_cap = POOL_INDICES / 2;
    } else {
        /* no frame drawn: keep the shown buffer and keep drawing into the hidden one
           (from the persona4-portable fork, 0277244) */
        if (present_new_frame &&
            sceDisplaySetFrameBuf((void *)(0x04000000 + (unsigned)draw_buffer), STRIDE,
                                  PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE) >= 0) {
            fps_presented(), shot_poll(draw_buffer), FT_SHOWN();
            draw_buffer = other;
        }
        flip_seq = shown_seq = ge_queued;
        pipe_set = 0;
        list = list_store[0];
        vertex_pool = vertex_store;
        index_pool = index_store;
        vertex_cap = POOL_VERTICES;
        index_cap = POOL_INDICES;
    }
#ifdef P4_HW_PROFILE
    prof_end(PROF_FRAME);
    if (samples == 127)
        prof_report(128);
    if (samples == 127 && prof_state <= 0 && p4_clock_prof) { /* the system clock stands in for the profiler */
        p4_log("clock prof: hwtask/hwot in us x 333, inclusive (self = inclusive), per frame\n");
        task_report(128);
        ot_report(128);
    }
    prof_begin(PROF_FRAME);
#endif
    /* Debug freeze: hold L + R + SELECT and the frame just shown stays, its display list and vertices untouched, so a
       moment too short to catch can be read over PSPLink (screenshot, savemem of list/vertex_pool). */
    {
        SceCtrlData pad;
        const unsigned combo = PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT;
        int read = sceCtrlPeekBufferPositive(&pad, 1) > 0;
        if (read)
            gd_poll(pad.Buttons); /* L + R + SQUARE: GE dump (ge_dump.h) */
        if (read && (pad.Buttons & combo) == combo) {
            p4_log("FREEZE frame %d list %x\n", frames, (unsigned)list);
            do {
                sceDisplayWaitVblankStart();
            } while (sceCtrlPeekBufferPositive(&pad, 1) > 0 && (pad.Buttons & combo) == combo);
            p4_log("FREEZE end\n");
        }
    }
#ifdef P4_HW_PROFILE
    unsigned after_present = sceKernelGetSystemTimeLow();
    vblank_us += after_present - after_sync;
    if (present_end && ++samples == 128) {
#ifdef P4_HW_PROFILE
        if (p4_tex2d_census)
            p4_tex2d_census = 0, tex2d_report();
#endif
        if (sphere_repairs || sphere_atomic_marks || sphere_culled) /* b703-b706 */
            p4_log("sphere repair %d cull %d: geometries %u (game-doubled %u, other %u) atomics marked %u, atomics off the screen %u\n", p4_sphere_repair, p4_sphere_cull,
                   sphere_repairs, sphere_repairs_model, sphere_repairs_other, sphere_atomic_marks, sphere_culled),
                sphere_repairs = sphere_repairs_model = sphere_repairs_other = sphere_atomic_marks = sphere_culled = 0;
        sphere_dbl_check("window"); /* b714 */
        if (sphere_dbl_calls) /* b711 */
            p4_log("sphere double %d: atomics %u doubled %u kept %u evicted %u nomem %u\n", p4_sphere_double, sphere_dbl_calls, sphere_dbl_done,
                   sphere_dbl_kept, sphere_dbl_evicted, sphere_dbl_nomem), sphere_dbl_calls = sphere_dbl_done = sphere_dbl_kept = sphere_dbl_evicted = sphere_dbl_nomem = 0;
        if (p4_cull_back)
            p4_log("cull back %d: draws culled-mode %u\n", p4_cull_back, cull_back_draws), cull_back_draws = 0;
        if (p4_clut32 || clut32_made)
            p4_log("clut32 %d: binds %u made %u (%u ms in all) full %u stale %u\n", p4_clut32, clut32_binds, clut32_made, clut32_ms, clut32_full, clut32_stale), clut32_binds = 0;
        mask_tiles_report();
        if (p4_swz_copy || swz_made)
            p4_log("swz copy %d prescale %d: binds %u made %u prescaled %u (pack %u)\n", p4_swz_copy, p4_swz_prescale, swz_binds,
                   swz_made, swz_prescaled, sprite_pack_hits), swz_binds = swz_made = swz_prescaled = sprite_pack_hits = 0;
        p4_log("copy retry %d: refused %u retried %u\n", p4_copy_retry, copy_refused, copy_retried), copy_refused = copy_retried = 0; /* b572 */
        /* b780: the window's clock (2026-12-07: that day's PSP runs were at 423 MHz; the target is 333). Another clock
           (a plugin, the PSPLink shell) is set back to 333 and counted. */
        int mhz = scePowerGetCpuClockFrequencyInt();
        static unsigned clock_resets;
        if (mhz != 333 && p4_clock_hold)
            scePowerSetClockFrequency(333, 333, 166), clock_resets++;
        p4_log("hwperf n=%u ms=%u cpu_us=%u ge_wait_us=%u present_us=%u mhz=%d resets=%u\n",
               samples, (after_present - window_start) / 1000,
               cpu_us / samples, ge_us / samples, vblank_us / samples, mhz, clock_resets);
        p4_log("hwtick drawn %u us %u undrawn %u us %u\n", tick_n[0], tick_n[0] ? tick_us[0] / tick_n[0] : 0, tick_n[1],
               tick_n[1] ? tick_us[1] / tick_n[1] : 0), tick_n[0] = tick_n[1] = tick_us[0] = tick_us[1] = 0;
        ft_report(); /* b866 */
        samples = cpu_us = ge_us = vblank_us = 0;
        window_start = after_present;
    }
    if (!present_end) {
        window_start = after_present;
        ge_us = vblank_us = 0;
    }
    present_end = tick_from = after_present;
#endif
    lp_presented();
    fl_begin();
    watch();
    if (!(frames & 63)) { /* b520: take the heap reserve back once the heap has the run (main.c) */
        extern void p4_heap_reserve_tick(void);
        p4_heap_reserve_tick();
    }
    if (!(++frames & 255)) {
        extern void p4_memstat_report(void);
        p4_memstat_report();
        arena_report();
        { void p4_mem_audit_report(void); p4_mem_audit_report(); } /* b584 */
        { void p4_mem_audit_textures(void); if (p4_mem_audit) p4_mem_audit_textures(); } /* b586 */
        p4_log("frames %d atomics %d skipped %d ptanks %d/%d sectors %d skinned %d other %d tests %d out %d af48 %d\n", frames, atomics_drawn, atomics_skipped, ptanks_drawn, particles_drawn, sectors_drawn, skinned_drawn, pipeline_other, frustum_tests, frustum_out, G32(0xaf48 - 0x10000));
        p4_log("display list peak %u of %u words; draws refused for room %u (3d %u world %u 2d %u im3d %u fx %u env %u)\n",
               list_peak_words, (unsigned)LIST_WORDS, list_refused_draws, lk_refused[LK_3D], lk_refused[LK_WORLD],
               lk_refused[LK_2D], lk_refused[LK_IM3D], lk_refused[LK_FX], lk_refused[LK_ENV]);
        p4_log("display list blocks %u largest %u words; from the vertex pool %u (%u words), lost %u; given back %u words; "
               "overruns %u\n", list_blocks, list_block_max / 4, list_spills, list_spill_words, list_lost, list_given_back,
               list_overruns);
        if (list_peak_words) {
            list_kinds_log("display list peak frame: ", lk_peak, lk_peak_blocks);
            lk_top_log("display list peak frame top: ", lk_peak_top);
        }
        list_peak_words = list_refused_draws = 0;
        memset(lk_refused, 0, sizeof lk_refused);
        list_blocks = list_block_max = list_spills = list_spill_words = list_lost = list_given_back = list_unused_kept = 0;
        p4_log("guard on %d meshes %d clipped %d dropped %d spheres %d vertices %d uvrebase %d uvmemo %d hits %u dstalpha_skipped %d\n", p4_guard_clip, guard_meshes, guard_clipped, guard_dropped, guard_spheres, guard_vertices, uv_rebased, p4_uv_memo, uv_memo_hits, dst_alpha_skipped);
        guard_big_report();
        { void p4_guard_runs_report(void); p4_guard_runs_report(); } /* b750 guard.h */
        if (guard_pool_recovered || guard_pool_exhausted) {
            p4_log("guard pool recovered %u exhausted %u\n", guard_pool_recovered, guard_pool_exhausted);
            guard_pool_recovered = guard_pool_exhausted = 0;
        }
        uv_memo_hits = 0;
        if (rtt_passes)
            p4_log("rtt passes %u clears %u atomics %u 2d %u sampled %u; shadow reuse %d: reused %u full %u\n", rtt_passes, rtt_clears,
                   rtt_atomics, rtt_2d, rtt_sampled, p4_shadow_reuse, shadow_reused, shadow_full);
        shadow_reused = shadow_full = 0;
        for (int i = 0; p4_rtt_census && rtt_census && i < RTT_CENSUS && rtt_census[i].g; i++) /* b401 */
            p4_log("rtt census %d: geometry %p vertices %d %s into %dx%d, %u calls per 256 frames\n", i, rtt_census[i].g,
                   rtt_census[i].verts, rtt_census[i].skinned ? "skinned" : "static", rtt_census[i].w, rtt_census[i].h, rtt_census[i].calls);
        if (rtt_census)
            memset(rtt_census, 0, RTT_CENSUS * sizeof *rtt_census);
        rtt_passes = rtt_clears = rtt_atomics = rtt_2d = rtt_sampled = 0;
        { extern void p4_blend_report(void); p4_blend_report(); }
        { extern void p4_census3d_report(void); p4_census3d_report(); }
        { extern void p4_matfx_report(void); p4_matfx_report(); }
        { extern unsigned p4_gs_alpha_splits(void); unsigned n = p4_gs_alpha_splits(); if (n) p4_log("gs alpha fb_only splits %u\n", n); }
        p4_log("guard clip_fast %d checks %u diffs %u gnear %d offscreen %u\n", p4_guard_clip_fast, guard_clip_checks, guard_clip_diffs, p4_guard_gnear, guard_offscreen);
        p4_log("guard boxes %d meshes whole %u chunks inside %u partial %u culled %u builds %u lazy vertices %u vfpu %d checks %u diffs %u batch %d meshes %u vertices %u\n", p4_guard_boxes, guard_box_whole, guard_box_inside, guard_box_partial, guard_box_culled, guard_box_builds, guard_lazy_vertices, p4_guard_box_vfpu, guard_box_checks, guard_box_diffs, p4_guard_batch, guard_batch_meshes, guard_batch_vertices);
        guard_box_checks = guard_box_diffs = 0;
        guard_clip_checks = guard_clip_diffs = guard_offscreen = 0;
        p4_log("guard box rebuilds of the same mesh %u\n", guard_box_same);
        guard_result_report();
        guard_box_same = 0;
        guard_box_whole = guard_box_inside = guard_box_partial = guard_box_culled = guard_box_builds = guard_lazy_vertices = 0;
        guard_batch_meshes = guard_batch_vertices = 0;
        struct mallinfo heap = mallinfo();
        /* b114 set the budget to what the cache held when the heap was short; during a load that was 0 and the cache
           stayed off for the session (Heaven 38 KB free while loading, 1.3 MB a few seconds later). Now the budget only
           follows the heap between the b72 4 MB and 6 MB, both ways. */
        extern unsigned p4_heap_unclaimed(void);
        /* b376: with the caches' arena the budget follows the arena's free bytes (floor 1 MB), not the game's heap */
        unsigned heap_free = arena_ready ? arena_free_bytes() : heap.fordblks + p4_heap_unclaimed(); /* b166: the arena's free alone missed the untouched heap */
        unsigned room = cache_bytes + (heap_free > CACHE_HEAP_RESERVE ? heap_free - CACHE_HEAP_RESERVE : 0), floor = arena_ready ? 1024 * 1024 : CACHE_BUDGET_MIN;
        unsigned want = room < floor ? floor : room > CACHE_BUDGET_MAX ? CACHE_BUDGET_MAX : room;
        if (want != p4_cache_budget) {
            p4_log("mesh cache budget %u -> %u: heap free %u, cache %u\n", p4_cache_budget, want, heap_free, cache_bytes);
            p4_cache_budget = want;
        }
        p4_log("mesh cache on %d hits %u builds %u misses %u noslot %u bytes %u budget %u heap_free %u guarded_meshes %u\n", p4_mesh_cache, cache_hits, cache_builds, cache_misses, cache_noslot, cache_bytes, p4_cache_budget, heap_free, guard_mesh_draws);
        p4_log("mesh cache trim %d: freed %u entries %u bytes\n", p4_cache_trim, cache_trimmed, cache_trimmed_bytes); /* b572 */
        cache_trimmed = cache_trimmed_bytes = 0;
        p4_log("cache audit %d checks %u stale positions %u uvs %u prelight %u vertices %u\n", p4_cache_audit, audit_checks, audit_stale[0], audit_stale[1], audit_stale[2], audit_stale_vertices);
        audit_checks = audit_stale[0] = audit_stale[1] = audit_stale[2] = audit_stale_vertices = 0;
        p4_log("lock memo %d hits %u\n", p4_lock_memo, lock_memo_hits);
        lock_memo_hits = 0;
        guard_mesh_draws = 0;
        /* Work per frame, the same in PPSSPP and on the PSP (b69 on the PSP: shade_fast 238 cycles a vertex) */
        p4_log("work ge_light %d per frame: cpu_lit %u emitted_ge_lit %u emitted_cpu_lit %u ge_lit_draws %u\n", p4_ge_light, work_shaded / 256, work_ge_emitted / 256, work_cpu_emitted / 256, work_ge_draws / 256);
        work_shaded = work_ge_emitted = work_cpu_emitted = work_ge_draws = 0;
        void p4_vu0_report(unsigned frames);
        p4_vu0_report(256);
        p4_log("textures swizzled %u bytes %u mipmapped %u mip_bytes %u\n", swizzled_textures, swizzled_bytes, mip_textures, mip_bytes);
        p4_log("swizzle retry %d: waiting %u noted %u done %u failed %u lost %u\n", p4_swizzle_retry, swz_retry_n,
               swz_retry_noted, swz_retry_done, swz_retry_failed, swz_retry_lost); /* b572 */
        tex_census_report(); /* b394 */
        churn_report(256);
        if (p4_churn_top)
            churn_top_report(256);
        shadow_report(256);
        skip_visual_report(256);
        p4_log("skin ge %d draws %u batches %u bones sent %u direct %d fallbacks %u builds %u bytes %u split %d cpu_batches %u\n", p4_ge_skin, skin_ge_draws, skin_ge_batches, bones_sent, p4_bone_direct, skin_ge_fallbacks, skin_ge_builds, skin_ge_bytes, p4_skin_split, skin_cpu_batches);
        if (skin_ge_builds)
            p4_log("skin cache builds %u took %u us, longest %u us (%u vertices)\n", skin_ge_builds, skin_build_us, skin_build_max_us, skin_build_max_v);
        skin_build_us = skin_build_max_us = skin_build_max_v = 0;
        { void skin_fetch_report(void); skin_fetch_report(); void skin_pack_report(void); skin_pack_report(); } /* b880, b883 */
        if (skin_disk_hits || skin_disk_writes || skin_disk_misses) /* b514 */
            p4_log("skin disk %d: read %u written %u not there %u, %u us\n", p4_skin_disk, skin_disk_hits, skin_disk_writes,
                   skin_disk_misses, skin_disk_us), skin_disk_hits = skin_disk_writes = skin_disk_misses = skin_disk_us = 0;
        if (p4_skin_diff)
            p4_log("skin diff per 256 frames: checked %u differing %u\n", skin_diff_checked, skin_diff_count), skin_diff_checked = skin_diff_count = 0;
        /* b564: "out" is past 1e7 (the game parks bones there to hide parts) or NaN/Inf; bind pose: sampled draws with every bone one matrix */
        p4_log("skin non-finite bones out %u (nan/inf %u) per 256 frames; bind pose draws %u, unskinned %u; ge builds failed %u retried %u\n",
               skin_nonfinite_bones, skin_nan_bones, bind_pose_hits, skin_unskinned, skin_build_failed, skin_build_retries),
            p4_log("skin sane vfpu %d per window: fast %u checks %u diffs %u\n", p4_skin_sane_vfpu, skin_sane_fast, skin_sane_checks, skin_sane_diffs),
            skin_sane_fast = skin_sane_checks = skin_sane_diffs = 0,
            skin_nonfinite_bones = skin_nan_bones = bind_pose_hits = skin_unskinned = skin_build_failed = skin_build_retries = 0;
        if (strip_batches || strip_failed)
            p4_log("skin strip: batches built as strips %u (list indices %u -> %u), failed checks %u, took %u us; check %d: %u compared, %u differ\n",
                   strip_batches, strip_list_idx, strip_idx, strip_failed, strip_us, p4_strip_check, strip_checks, strip_check_diffs);
        strip_batches = strip_failed = strip_list_idx = strip_idx = strip_us = strip_checks = strip_check_diffs = 0;
        if (pack_hits || pack_misses || pack_refused)
            p4_log("strip pack: %d batches in the file, found %u not found %u refused %u, %u us, PRIMs of found batches %u\n",
                   pack_count, pack_hits, pack_misses, pack_refused, pack_us, pack_prims);
        if (pack_fd >= 0 && !pack_hits && !pack_misses && !pack_refused) /* not used since the last report: give the handle back */
            sceIoClose(pack_fd), pack_fd = -1;
        pack_hits = pack_misses = pack_refused = pack_us = pack_prims = 0;
        if (sd_tri)
            p4_log("skin strip why, indices a triangle x100: game's own strips %u (%u tri), whole mesh %u, whole mesh welded %u (%u tri)\n",
                   sd_src_tri ? sd_src_idx * 100 / sd_src_tri : 0, sd_src_tri, sd_whole_idx * 100 / sd_tri, sd_weld_idx * 100 / sd_tri, sd_tri);
        sd_src_idx = sd_src_tri = sd_whole_idx = sd_weld_idx = sd_tri = 0;
        call_report();
        { extern void p4_batch_stats_report(void); p4_batch_stats_report(); }
        skin_ge_draws =skin_ge_batches = skin_ge_fallbacks = skin_ge_builds = bones_sent = skin_cpu_batches = 0;
        p4_log("guard fast %d memo %d hits %u check runs %u diffs %u world %d checks %u unsafe %u stricter %u full_cache %d hits %u builds %u\n", p4_guard_fast, p4_guard_memo, guard_memo_hits, guard_check_runs, guard_check_diffs, p4_guard_world, guard_world_checks, guard_world_unsafe, guard_world_stricter, p4_guard_full_cache, guard_full_hits, guard_full_builds);
        guard_full_hits = guard_full_builds = 0;
        p4_log("gs test %d skip %d mesh_alpha %d: draws %u second %u opaque %u nodepth %u allfail %u scans %u\n", p4_gs_test, p4_gs_test_skip, p4_gs_mesh_alpha,
               tested_draws, tested_second, tested_opaque, tested_nodepth, tested_allfail, tested_scans);
        tested_draws = tested_second = tested_opaque = tested_nodepth = tested_allfail = tested_scans = 0;
        p4_log("state cache %d batch %d per frame: mesh modes %u kept textures %u cameras %u; bound textures %u lights %u\n", p4_state_cache, p4_draw_batch,
               mesh_modes / 256, kept_textures / 256, kept_cameras / 256, textures_bound / 256, lights_bound / 256);
        mesh_modes = kept_textures = kept_cameras = textures_bound = lights_bound = 0;
        cover_report(256);
        far_lod_report();
        sl_report();
        cc_report(); /* b761 */
        la_report_now(); /* b889 */
        { void p4_wd_report(void), p4_col_report(void); p4_wd_report(); p4_col_report(); }
        ds_report();
        flat_report();
        gu_census_report();
        ptank_spill_report();
        cloud_report();
        fx_report();
        sk_report();
        if (morph_drawn)
            p4_log("morph per 256 frames: %u atomics with several targets drawn (target 0 only), %u away from target 0\n", morph_drawn, morph_moving);
        morph_drawn = morph_moving = 0;
        other_report(256);
        hanim_report();
        mb_report();
        { void p4_prim_merge_report(void); p4_prim_merge_report(); } /* b827 */
        uiq_report(), sg_report(); /* b845 */
        census2d_report(256);
        translucent_report();
        {
            extern unsigned p4_mc_calls[6], p4_mc_bytes;
            if (p4_mc_calls[0] | p4_mc_calls[1] | p4_mc_calls[2] | p4_mc_calls[3] | p4_mc_calls[4] | p4_mc_calls[5])
                p4_log("memcard per 256 frames: info %u fileinfo %u read %u (%u bytes) write %u create %u mkdir %u\n", p4_mc_calls[0], p4_mc_calls[1],
                       p4_mc_calls[2], p4_mc_bytes, p4_mc_calls[3], p4_mc_calls[4], p4_mc_calls[5]);
            memset(p4_mc_calls, 0, sizeof p4_mc_calls);
            p4_mc_bytes = 0;
        }
        p4_log("im3d %d draws %u vertices %u per 256 frames\n", p4_im3d, im3d_draws, im3d_vertices);
        im3d_draws = im3d_vertices = 0;
        frustum_report(256);
        replay_report(256);
        probe_report(256);
        topology_report(256);
        { /* b587: since boot, next to the window's */
            static int boot_v, boot_i;
            if (pipe_peak_v > boot_v) boot_v = pipe_peak_v;
            if (pipe_peak_i > boot_i) boot_i = pipe_peak_i;
            if (p4_mem_audit)
                p4_log("memaudit pools since boot: vertices %d of %d indices %d of %d\n", boot_v, vertex_cap, boot_i, index_cap);
        }
        { /* b817: the pool's whole use a frame (the bottom's vertices and the top's flat copies and list spills) */
            static int boot_t;
            if (pipe_peak_t > boot_t) boot_t = pipe_peak_t;
            p4_log("pipeline %d peak vertices %d/%d indices %d/%d texture waits %u; pool with top %d (top %d), since boot %d\n", p4_pipeline,
                   pipe_peak_v, vertex_cap, pipe_peak_i, index_cap, texture_waits, pipe_peak_t, pipe_peak_top, boot_t);
        }
        p4_log("flip event %d: idle wakeups %u error %x; list cached %d writebacks %u\n", p4_flip_event, flip_wakeups, flip_event_error, p4_list_cached, list_writebacks);
        p4_log("frameskip %d max %d: ticks %u skipped %u debt_us %d cap %d\n", p4_frameskip, p4_frameskip_max, skip_ticks, skipped_frames, skip_debt_us, skip_cap);
        skip_ticks = skipped_frames = 0;
        p4_log("frameskip bones %d: bone updates skipped %u\n", p4_frameskip_bones, skipped_bone_updates);
        p4_log("hanim nan fix: frames fixed %u, nan right after update %u; bone check %d: bad bone matrices %u\n", hanim_nan_fixed, hanim_nan_after_update, p4_bone_check, bone_bad_count);
        { extern unsigned p4_hanim_equal_keys[2];
          p4_log("hanim key span: equal-time keys plain %u compressed %u\n", p4_hanim_equal_keys[0], p4_hanim_equal_keys[1]);
          p4_hanim_equal_keys[0] = p4_hanim_equal_keys[1] = 0; }
        hanim_nan_fixed = hanim_nan_after_update = 0;
        bone_bad_count = 0;
        look_report();
        { extern void p4_anim_report(void); p4_anim_report(); }
        { extern void p4_interp_report(void); p4_interp_report(); }
        { extern unsigned skin_box_saved_count(void); p4_log("skin guard box: bones kept on the GE by their box %u\n", skin_box_saved_count()); }
        p4_log("skin guard fast %d checks %u diffs %u; skin vfpu %d unaligned %u checks %u diffs %u max_diff %d/1e6\n", p4_skin_guard_fast, skin_guard_checks, skin_guard_diffs, p4_skin_vfpu, skin_vfpu_unaligned, skin_vfpu_checks, skin_vfpu_diffs, (int)(skin_vfpu_max_diff * 1e6f));
        skin_guard_checks = skin_guard_diffs = skin_vfpu_unaligned = skin_vfpu_checks = skin_vfpu_diffs = 0;
        skin_vfpu_max_diff = 0;
        skipped_bone_updates = 0;
        list_writebacks = 0;
        texture_waits = 0;
        flip_wakeups = 0;
        pipe_peak_v = pipe_peak_i = pipe_peak_t = pipe_peak_top = 0;
        guard_memo_hits = guard_check_diffs = 0;
        cache_hits = cache_builds = cache_misses = cache_noslot = 0;
        if (current_camera)
            p4_log("guard camera near %d/100 far %d (the camera drawing now)\n", (int)(*(float *)((char *)current_camera + 0x80) * 100), (int)*(float *)((char *)current_camera + 0x84)); /* CAMERA_NEAR, CAMERA_FAR */
        p4_log("guard cut per 256 frames: near %u side %u both %u; longest edge <2..<32768: %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
               guard_cut_near, guard_cut_side, guard_cut_both, guard_cut_edge[0], guard_cut_edge[1], guard_cut_edge[2], guard_cut_edge[3],
               guard_cut_edge[4], guard_cut_edge[5], guard_cut_edge[6], guard_cut_edge[7], guard_cut_edge[8], guard_cut_edge[9], guard_cut_edge[10],
               guard_cut_edge[11], guard_cut_edge[12], guard_cut_edge[13], guard_cut_edge[14], guard_cut_edge[15]);
        memset(guard_cut_edge, 0, sizeof guard_cut_edge), guard_cut_near = guard_cut_side = guard_cut_both = 0;
        guard_census_report();
        guard_meshes = guard_clipped = guard_dropped = guard_spheres = guard_vertices = uv_rebased = dst_alpha_skipped = 0;
        { /* probe: what a battle action waits on */
            extern int btlSoundIsPlaybackActive(void);
            extern unsigned btlCountUnitRecords(void);
            unsigned char *battle = (unsigned char *)G32(0xb3ac - 0x10000);
            /* b127 died here in a battle: a unit pointer 0x099b0001 passed the range test, lhu at +0xec faulted */
#define PROBE_OK(q) (!((unsigned)(q) & 3) && (unsigned)(q) - 0x08800000u < 0x03800000u)
            if (battle && !PROBE_OK(battle))
                battle = 0;
            for (int list = 0; battle && list < 4; list++)
                for (unsigned char *p = *(unsigned char **)(battle + 0x198 + list * 8 + 4); PROBE_OK(p); p = *(unsigned char **)(p + 0x7c))
                    p4_log("TRACE packet list %d type %x phase %d flags %x dep %d/%08x%08x uid %08x%08x action %08x%08x update %x frames %d\n", list,
                           *(int *)(p + 0x40), p[0x45], p[0x47], p[0], *(unsigned *)(p + 0xc), *(unsigned *)(p + 8), *(unsigned *)(p + 0x5c), *(unsigned *)(p + 0x58),
                           *(unsigned *)(p + 0x64), *(unsigned *)(p + 0x60), *(unsigned *)(p + 0x6c), *(unsigned *)(p + 0x50));
            for (int list = 0; battle && list < 4; list++)
                for (unsigned char *p = *(unsigned char **)(battle + 0x198 + list * 8 + 4); PROBE_OK(p); p = *(unsigned char **)(p + 0x7c)) {
                    unsigned char *work = *(unsigned char **)(p + 0x78), *unit = PROBE_OK(work) ? *(unsigned char **)work : 0;
                    if (!PROBE_OK(unit))
                        continue;
                    const float *f = (const float *)unit;
                    p4_log("TRACE unit %x state %d move %x stflags %x pos %d %d %d dest %d %d %d rot %d %d %d %d speed %d stop %d rtarget %d %d %d route %d\n", (unsigned)unit,
                           *(unsigned short *)(work + 0x14), *(unsigned short *)(unit + 0xc8), *(unsigned *)(unit + 0xc4),
                           (int)f[1], (int)f[2], (int)f[3], (int)f[0xdc / 4], (int)f[0xe0 / 4], (int)f[0xe4 / 4],
                           (int)(f[7] * 1000), (int)(f[8] * 1000), (int)(f[9] * 1000), (int)(f[10] * 1000), (int)f[0xcc / 4], (int)f[0xe8 / 4],
                           (int)f[0xd0 / 4], (int)f[0xd4 / 4], (int)f[0xd8 / 4], *(unsigned short *)(unit + 0xec));
                }
            if (battle)
                p4_log("TRACE battle flags %x playback %d a44 %x %x %x units %d\n", *(unsigned *)battle, btlSoundIsPlaybackActive(), *(unsigned *)(battle + 0xA44), *(unsigned *)(battle + 0xA48), *(unsigned *)(battle + 0xA4C), btlCountUnitRecords());
        }
        frustum_tests = frustum_out = 0;
        if (!(frames & 1023))
            trace_atomics = 24;
        atomics_drawn = atomics_skipped = sectors_drawn = skinned_drawn = ptanks_drawn = particles_drawn = 0;
    }
    return 1;
}

/* The game's raw GS words: 1 dither, 2 ALPHA_1, 3 ATEST_1, 4 fog far, 5 mip levels. */
static unsigned sky_state[8];
/* Issue #57: retail RwRenderStateSet(1, NULL) (SLUS_217.82 0x3f526c) clears TEST_1.ATE (bit 0) when
   unbinding a texture, and re-enables it when binding a texture. FldSkyApplyDefaultPreset sets
   TEST_1=0x717FB (GEQUAL 0x7F, FB_ONLY) then RwRenderStateSet(1, 0) before FldPanel2dUpdate draws
   its alpha=0 Z-mask quads; without clearing ATE, gs_alpha_fb_only() suppressed their depth writes. */
static int ate_cleared_by_untex;
/* Prepared-list state key: invalidate at every writer, including saved passes. */
static int sl_state_dirty = 1;
static unsigned sl_state_seq; /* b621: changes of the render / Sky state so far (world_direct.h, clump direct) */

/* b322 (from MeMeNT0xMoRii's fork, home19): the far fog plane (Sky state 4) comes as a pointer to a float in the
   retail setter; its value is kept, not the pointer. */
enum { SKY_FAR_FOG_PLANE = 4 };
void RpSkyRenderStateSet(int state, uintptr_t value)
{
    if (state == SKY_FAR_FOG_PLANE && value)
        memcpy(&value, (const void *)value, sizeof sky_state[state]);
    if (state == 3)
        ate_cleared_by_untex = 0;
    if (state >= 0 && state < 8 && sky_state[state] != value) {
        sky_state[state] = value;
        sl_state_dirty = 1, sl_state_seq++;
    }
}

unsigned RpSkyRenderStateGet(int state, void *value)
{
    if (state >= 0 && state < 8 && value)
        memcpy(value, &sky_state[state], sizeof sky_state[state]);
    return 1;
}

/* fpRenderStateSet / fpRenderStateGet: remembered until Im2D needs them. */
#define MAX_STATE 64
enum { RW_FILTER_NEAREST = 1, RW_FILTER_LINEAR = 2 };
enum { RS_ZTEST = 6, RS_ZWRITE = 8, RS_TEXTURE_FILTER = 9, RS_FOG_ENABLE = 14, RS_FOG_COLOR = 15, RS_FOG_TYPE = 16, RS_CULLMODE = 20 };
static int render_state[MAX_STATE];
static unsigned pixel_mask;

/* GE state cache for the 3D mesh path. b77 Heaven profile: 200 atomics a frame spent ~19 k cycles each in setup
   (projection, camera, depth, blend, alpha state sent again) and ~14.6 k in each cache hit (texture with its flush,
   CLUT load, GE light, draw with a stall-address syscall). While gu_mesh_mode is on, the setters below send a state
   only when it differs from what this mode last sent. Every other sceGu user (2D, clears, feedback captures,
   particles, present) calls gu_dirty() first, which ends the mode; mesh_state() starts it again with nothing known. */
int p4_state_cache = 1; /* 0: every state sent every time, as b77 */
int p4_draw_batch = 8;  /* mesh draws between stall-address updates; 1: every draw, as b77 */
static int gu_mesh_mode;
static int gu_fog_active; /* b322: GU_FOG is on for a 3D mesh draw */
/* b894: the fog (its enable and three words) is the frame's list's alone: gu_mesh_begin sends it when it changed, recorded
   lists hold none of it and their keys do not name it, so a fog flash neither refuses nor copies a list. A register is
   either in the recorded lists or in the compared shadow, never both. */
static struct { int known; float end, slope; unsigned colour; } fog_sent; /* bind_fog: what the GE holds */
static unsigned fog_sends, fog_stray; /* fog values sent; words sent into a list being recorded (must stay 0) */
static void bind_fog(void);
/* b895: the scene light and the materials' RGB are outside the recorded lists as the fog is. What of a lit draw depends on
   them is sent with the CALL: the lights when they changed (live_dirs), and five words a material (live_words: the material
   colour and alpha, the emissive, each light's colour x the material). A list with more than one lit material is cut before each
   further one. The values are the ones the lists held, bit for bit. b902: skins too (before, written into
   their lists each time, p4_light_patch). docs/list_audit.md */
static struct {
    unsigned enabled, known; /* one bit per GU state */
    int alpha_known, alpha_func, alpha_ref;
    int depth_func_known, depth_func, depth_mask_known, depth_mask;
    int blend_known; unsigned blend;
    int pixel_known; unsigned pixel;
    int stencil_known; unsigned stencil_ref;
    int tex_known, tex_wrap; const void *tex_raster, *tex_pixels, *tex_palette; unsigned tex_generation;
    int camera_known; unsigned camera_key[14], camera_far, camera_pos[3];
    int texscale_known;
    int lit_const; /* b895: the words every lit draw shares are sent */
    struct { int known; unsigned dirs, w[5]; } live; /* b895: 1 the lights (their hash), 2 the words live_words made; no list touches them */
} gs;
static unsigned texture_generation; /* bumped when texels or a palette change in place */
static unsigned draws_since_stall;
/* b364 p4_list_double 1 (experiment): double-buffered command lists, as native PSP games do. The gate opens only at
   the present, so the GE runs list N whole while the CPU writes list N + 1 (one frame later on screen), instead of
   catching up on list N while it is being written (b82). b360 PSP Margaret: CPU 47.8 ms, GE alone 26 ms, yet 67 ms
   a frame. 0: as before. */
P4_HOT static int gate_poll(void)
{
    if (p4_list_double && !gate_at_present)
        return !gate_closed;
    if (gate_closed && (int)(shown_seq - gate_seq) >= 0) {
        gate_closed = 0;
        gu_object_stack_depth = 0;
        FL_NOW(ge_queued + 1, gate);
        if (p4_timeline)
            tl_frame[(ge_queued + 1) & 7].gate = tl_now();
        if (in_frame)
            sceGeListUpdateStallAddr(ge_list_executed[0], gu_list->current);
    }
    return !gate_closed;
}
/* libpspgu's sceGuGetMemory moves the stall address past every block it hands out (2D vertices, sceGuClear's
   sprites): while the pipeline gate is closed that let the GE draw the next frame into the buffer on screen (b82:
   the screen flickered). Linked with --wrap: the same jump over the block, without the stall update. */
void *__real_sceGuGetMemory(int size);
static unsigned *gm_block, *gm_next; /* b721: the last block taken from the list, while nothing follows it */
static int sl_recording, sk_recording, flat_hold; /* defined with p4_flat_all below */
/* b721: a block from the top of this frame's vertex pool (as p4_flat_all's copies), written through the uncached
   alias: the callers fill it and draw from it without a writeback. Its first and last lines are its own (the pool top
   holds cached scratch: skin_tmp). Not while a list records: a recording keeps its words past the frame. */
static void *list_spill(int bytes)
{
    if (sl_recording || sk_recording || flat_hold)
        return 0;
    unsigned top = (unsigned)(vertex_pool + vertex_cap), end = (unsigned)(vertex_pool + vertex_cap - flat_taken) & ~63u;
    unsigned at = (end - bytes) & ~63u;
    int taken = (int)((top - at + sizeof(Vertex3D) - 1) / sizeof(Vertex3D));
    if (vertex_used + 4096 + taken > vertex_cap) /* the slack p4_flat_all leaves for writers that fill first */
        return 0;
    flat_taken = taken;
    sceKernelDcacheWritebackInvalidateRange((void *)at, end - at);
    list_spills++, list_spill_words += bytes / 4, list_frame_pool += bytes / 4;
    return (void *)(at | 0x40000000u);
}
/* b721: the unused end of the last block goes back to the list, while nothing was written after it and the GE has
   not been let past its JUMP (static_world.h asks for its worst case) */
static void list_give_back(void *block, void *end)
{
    if (!gm_block || block != gm_block)
        return;
    unsigned *at = gm_block - 2, *next = (unsigned *)(((unsigned)end + 3) & ~3u);
    if (next < gm_block || next > gm_next)
        return;
    if (gu_list->current != gm_next || !list_cached_now || list_flushed > ((unsigned)gm_block & ~0x40000000u) - 8) {
        list_unused_kept += gm_next - next, list_frame_unused += gm_next - next; /* b722: reserved, never written, still in the list */
        return;
    }
    list_given_back += gm_next - next, list_frame_given += gm_next - next;
    at[0] = 0x10u << 24 | ((unsigned)next >> 8 & 0xf0000);
    at[1] = 0x08u << 24 | ((unsigned)next & 0xffffff);
    gu_list->current = next;
    gm_block = 0;
}
void *__wrap_sceGuGetMemory(int size)
{
    size = (size + 3) & ~3;
    gm_block = 0;
    list_blocks++, list_block_words += size / 4;
    if ((unsigned)size > list_block_max)
        list_block_max = size;
    /* b721: past the 3D limit a block takes no more list words: the 2D still to come needs them */
    if (in_frame && list_used() + size / 4 + 2 > LIST_CAP - LIST_RESERVE) {
        void *p = list_spill(size);
        if (p)
            return p;
        if (lh_on)
            lh_refused(LK_OTHER, LIST_CAP - LIST_RESERVE, size / 4, "block: vertex pool full");
        /* ponytail: list reserve and pool both full (not seen): the block goes on into the tail; past the end it is
           an overrun, logged at present. A spare buffer would cost .bss, which has under 100 KB left. */
        list_lost += list_used() + size / 4 + 2 > LIST_CAP - LIST_TAIL;
    }
    /* cached list (b127): the real one moves the stall, so the wrapper writes back, before the caller fills the
       block; its vertices then stayed in the cache past list_flushed (b126: 2D glitches in the save menu). Without
       the stall move the next one writes the block back with the draw that reads it. */
    if (!gate_closed && !list_cached_now)
        return __real_sceGuGetMemory(size);
    unsigned *at = gu_list->current;
    unsigned *next = (unsigned *)((unsigned)at + size + 8);
    at[0] = 0x10u << 24 | ((unsigned)next >> 8 & 0xf0000);
    at[1] = 0x08u << 24 | ((unsigned)next & 0xffffff);
    gu_list->current = next;
    gm_block = at + 2, gm_next = next;
    return at + 2;
}
P4_HOT static void stall_flush(void)
{
    if (gate_closed && !gate_poll())
        return;
    if (draws_since_stall && !gu_object_stack_depth) {
        draws_since_stall = 0;
        if (p4_timeline && !tl_frame[(ge_queued + 1) & 7].first)
            tl_frame[(ge_queued + 1) & 7].first = tl_now();
        sceGeListUpdateStallAddr(ge_list_executed[0], gu_list->current);
    }
}
/* experiment: 1 = 3D meshes drawn into a 16x16 corner (vertex work stays, fill goes); b532: 2..99 = a centred box
   that keeps that percentage of the screen's width and height (25: 1/16 of the pixels), for GE time against fill */
#ifdef P4_HW_PROFILE
int p4_exp_scissor = 0;
#else
#define p4_exp_scissor 0
#endif
static int exp_scissor_on;
/* p4_2d_lean: a 2D draw's state setup leaves the stall address alone. gu_dirty moved it on every call, so each of the
   ~157 2D draws of a dialogue frame made a sceGeListUpdateStallAddr syscall; the draws themselves move it every
   p4_draw_batch (__wrap_sceGuDrawArray) and the frame's end moves it to the end. PSP, Margaret dialogue (b1399, profiled):
   2D state setup 1.17 -> 0.66 M cycles a frame, CPU -1.6 ms, picture unchanged. 0: as before. */
int p4_2d_lean = 1;
static unsigned ui_epoch; /* b1401: bumped by every GE state change outside the 2D path (p4_2d_cache) */
static void gu_dirty_body(int flush);
static void gu_dirty(void) { gu_dirty_body(1); }
static void gu_dirty_body(int flush)
{
    if (flush)
        stall_flush(), ui_epoch++;
    if (exp_scissor_on) {
        sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
        exp_scissor_on = 0;
    }
    if (gu_mesh_mode && gs.alpha_known && (gs.alpha_func != GU_GREATER || gs.alpha_ref != 8))
        sceGuAlphaFunc(GU_GREATER, 8, 0xff); /* what draw_tested leaves outside mesh mode */
    if (gu_fog_active) { /* fog is the 3D meshes' only (b322: also when the state cache did not know it) */
        sceGuDisable(GU_FOG);
        gu_fog_active = 0;
    }
    gu_mesh_mode = 0;
}
P4_HOT static void gu_mesh_begin(void)
{
    if (p4_exp_scissor && !exp_scissor_on) {
        if (p4_exp_scissor >= 2 && p4_exp_scissor < 100) {
            int w = SCREEN_W * p4_exp_scissor / 100, h = SCREEN_H * p4_exp_scissor / 100;
            sceGuScissor((SCREEN_W - w) / 2, (SCREEN_H - h) / 2, (SCREEN_W + w) / 2, (SCREEN_H + h) / 2);
        } else
            sceGuScissor(0, 0, 16, 16);
        exp_scissor_on = 1;
    }
    ui_epoch++; /* b1401: 3D state follows */
    if (feedback_captured && !rtt_target)
        feedback_dirty = 2;
    if (!gu_mesh_mode && p4_state_cache) {
        memset(&gs, 0, sizeof gs);
        gu_mesh_mode = 1;
        mesh_modes++;
    }
    const unsigned *from = gu_list->current;
    bind_fog();
    fog_stray += (sl_recording || sk_recording) && gu_list->current != from;
}
/* TEXSCALE/TEXOFFSET: uvs (u scale, v scale, u offset, v offset) for a packed skin batch's u16 UVs, or 0 for the
   (1, 1, 0, 0) every float-UV draw expects; gs.texscale_known means the default is what the GE holds */
static void bind_texscale(const float *uvs)
{
    if (uvs) {
        sceGuTexScale(uvs[0], uvs[1]);
        sceGuTexOffset(uvs[2], uvs[3]);
        gs.texscale_known = 0;
    } else if (!gu_mesh_mode || !gs.texscale_known) {
        sceGuTexScale(1, 1);
        sceGuTexOffset(0, 0);
        gs.texscale_known = gu_mesh_mode;
    }
}
/* b365: the state cache writes its GE words itself instead of calling libpspgu (one call, a switch and a
   store each in libpspgu), as native games do. libpspgu's own record of enabled states (gu_states, read by
   sceGuGetStatus in im2d.h and shadow_capsules.h) is kept the same. States whose enable sends more than one word or
   reads libpspgu's context (scissor, fragment 2x, face normal reverse, patch face) still go through it. */
extern unsigned int gu_states;
static const unsigned char ge_enable_cmd[22] = { 0x22, 0x23, 0, 0x24, 0x21, 0x1D, 0x20, 0x1F, 0x1C, 0x1E, 0x17, 0x18, 0x19,
                                                 0x1A, 0x1B, 0x25, 0x26, 0x27, 0x28, 0, 0, 0 };
static inline void ge_word(unsigned cmd, unsigned arg)
{
    *gu_list->current++ = cmd << 24 | (arg & 0xffffff);
}
/* b1396 diagnostic p4_probe_fill (3D meshes and skins only, gu_mesh_mode): 1 blending off, 2 depth test off,
   4 depth write off, 8 (b1397) textures off. The picture changes; for the A/B of the GE wait only: which part of the 3D fill costs. */
#ifdef P4_HW_PROFILE
int p4_probe_fill = 0;
#else
#define p4_probe_fill 0
#endif
static void st_enable(int state, int on)
{
    if (gu_mesh_mode && ((state == GU_BLEND && (p4_probe_fill & 1)) || (state == GU_DEPTH_TEST && (p4_probe_fill & 2)) ||
                         (state == GU_TEXTURE_2D && (p4_probe_fill & 8)))) /* b1397: 8 textures off */
        on = 0;
    if (gu_mesh_mode) {
        unsigned bit = 1u << state;
        if ((gs.known & bit) && !(gs.enabled & bit) == !on)
            return;
        gs.known |= bit;
        gs.enabled = on ? gs.enabled | bit : gs.enabled & ~bit;
    }
    unsigned cmd = state >= 0 && state < 22 ? ge_enable_cmd[state] : 0;
    if (cmd) {
        ge_word(cmd, on != 0);
        gu_states = on ? gu_states | 1u << state : gu_states & ~(1u << state);
    } else if (on)
        sceGuEnable(state);
    else
        sceGuDisable(state);
}
static void st_alpha_func(int func, int ref)
{
    if (gu_mesh_mode) {
        if (gs.alpha_known && gs.alpha_func == func && gs.alpha_ref == ref)
            return;
        gs.alpha_known = 1, gs.alpha_func = func, gs.alpha_ref = ref;
    }
    ge_word(0xDB, func | (ref & 0xff) << 8 | 0xff << 16);
}
static void st_depth_func(int func)
{
    if (gu_mesh_mode) {
        if (gs.depth_func_known && gs.depth_func == func)
            return;
        gs.depth_func_known = 1, gs.depth_func = func;
    }
    ge_word(0xDE, func);
}
static void st_depth_mask(int mask)
{
    if (gu_mesh_mode && (p4_probe_fill & 4))
        mask = GU_TRUE; /* b1396: no depth write */
    if (gu_mesh_mode) {
        if (gs.depth_mask_known && gs.depth_mask == mask)
            return;
        gs.depth_mask_known = 1, gs.depth_mask = mask;
    }
    ge_word(0xE7, mask);
}
static void st_pixel_mask(unsigned mask)
{
    if (gu_mesh_mode) {
        if (gs.pixel_known && gs.pixel == mask)
            return;
        gs.pixel_known = 1, gs.pixel = mask;
    }
    ge_word(0xE8, mask);
    ge_word(0xE9, mask >> 24);
}
/* sceGuDrawArray without its stall-address syscall; mesh mode updates the stall every p4_draw_batch draws */
static unsigned mesh_draw_calls, mesh_draw_vertices;
/* b206: what the GE is asked to transform, per atomic in the cover table, so a p4_exp_ge_time run on the PSP can tell
   what a draw's time follows. idx: vertices fetched (the index count); uniq: distinct vertices those indices name (if
   the GE keeps no transformed vertices between indices, idx is what it transforms: unproven); wslots: weights x idx
   (GU_WEIGHTS of the draw). CALL and instance replays are read from their words. On only with the cover table. */
static int ge_work_on, work_vtype;
static unsigned work_idx, work_uniq, work_wslots, work_batches, work_wreal, work_wslotv, work_rigid, work_tris; /* skin: batches, nonzero weights, bones x vertices */
static unsigned index_span(int vtype, int count, const void *indices)
{
    unsigned m = 0;
    if ((vtype & GU_INDEX_BITS) == GU_INDEX_16BIT)
        for (int i = 0; i < count; i++)
            m = ((const unsigned short *)indices)[i] > m ? ((const unsigned short *)indices)[i] : m;
    else if ((vtype & GU_INDEX_BITS) == GU_INDEX_8BIT)
        for (int i = 0; i < count; i++)
            m = ((const unsigned char *)indices)[i] > m ? ((const unsigned char *)indices)[i] : m;
    else
        return count;
    return count ? m + 1 : 0;
}
static void work_draw(int vtype, int count, const void *indices)
{
    int weights = vtype & GU_WEIGHT_BITS ? (vtype >> 14 & 7) + 1 : 0;
    work_idx += count;
    work_wslots += count * weights;
    work_uniq += indices && (vtype & GU_INDEX_BITS) ? index_span(vtype, count, indices) : (unsigned)count;
}
static void work_words(const unsigned *w, const unsigned *end)
{
    unsigned base = 0, iaddr = 0;
    int vtype = work_vtype;
    for (; w < end; w++) {
        unsigned cmd = *w >> 24, arg = *w & 0xffffff;
        if (cmd == 0x10)
            base = arg;
        else if (cmd == 0x12)
            vtype = arg;
        else if (cmd == 0x02)
            iaddr = (base & 0xf0000) << 8 | arg;
        else if (cmd == 0x04)
            work_draw(vtype, arg & 0xffff, iaddr ? (const void *)iaddr : 0);
    }
}
/* b418: indexed vs flat draws by the site that issued them, per 256 frames (the "draw sites" line) */
enum { DS_OTHER, DS_MESH, DS_IREC, DS_IPLAY, DS_SLREC, DS_SLPLAY, DS_SKIN, DS_ENV, DS_IM3D, DS_FX, DS_N };
static int draw_site;
static unsigned ds_draws[2][DS_N], ds_count[2][DS_N];
static void ds_report(void)
{
    static const char *name[DS_N] = { "other", "mesh", "irec", "iplay", "slrec", "slplay", "skin", "env", "im3d", "fx" };
    for (int i = 0; i < DS_N; i++)
        if (ds_draws[0][i] | ds_draws[1][i])
            p4_log("draw sites %-6s indexed %u draws %u verts, flat %u draws %u verts per 256 frames\n", name[i],
                   ds_draws[1][i], ds_count[1][i], ds_draws[0][i], ds_count[0][i]);
    memset(ds_draws, 0, sizeof ds_draws), memset(ds_count, 0, sizeof ds_count);
}
/* b418 p4_flat_all: every indexed draw that reaches gu_draw is gathered on the CPU into a flat copy taken from the
   top of this frame's vertex pool (MAX_VERTICES shrinks by it) and drawn without an index list. Not while a static
   or skin list records (they keep addresses past the frame). Instance replay copies words within the frame: safe.
   Morphing vertex types stay indexed. For the PSP A/B: does the GE's sequential read pay for the CPU's copy? */
int p4_flat_all = 0;
static unsigned flat_all_draws, flat_all_vertices, flat_all_full;
static int sl_recording, sk_recording;
static int flat_hold; /* a GeCall record (p4_mesh_call, p4_skin_call) is being made: its words are CALLed in later frames */
static int compact_room(unsigned bytes)
{
    unsigned used = list_used();
    return used < LIST_CAP - LIST_RESERVE && bytes / 4 <= LIST_CAP - LIST_RESERVE - used;
}

static int vt_stride(unsigned vt)
{
    static const unsigned char es[4] = { 0, 1, 2, 4 };
    int off = 0, al = 1, c = vt >> 2 & 7;
    int n[5] = { (vt >> 14 & 7) + 1, 2, 1, 3, 3 };
    int e[5] = { es[vt >> 9 & 3], es[vt & 3], c == 7 ? 4 : c >= 4 ? 2 : 0, es[vt >> 5 & 3], es[vt >> 7 & 3] };
    for (int i = 0; i < 5; i++)
        if (e[i]) {
            off = (off + e[i] - 1) & ~(e[i] - 1);
            off += n[i] * e[i];
            if (e[i] > al)
                al = e[i];
        }
    return (off + al - 1) & ~(al - 1);
}
static void flat_report(void)
{
    if (p4_flat_all)
        p4_log("flat all: draws %u vertices %u, kept indexed for room %u per 256 frames\n", flat_all_draws, flat_all_vertices, flat_all_full);
    flat_all_draws = flat_all_vertices = flat_all_full = 0;
}

/* b431 census: the state calls that still reach libpspgu (outside the raw GE words), per frame, to decide whether the 2D
   path's sceGuEnable/Disable and friends are worth moving onto st_enable. HW debug builds only: psp_hw_debug.py
   wraps these names, the normal and release links do not. Enable/Disable are also counted by state. */
#ifdef P4_HW_PROFILE
#define GU_CENSUS(X) X(StencilFunc, (int a, int b, int c), (a, b, c)) X(StencilOp, (int a, int b, int c), (a, b, c))     X(AlphaFunc, (int a, int b, int c), (a, b, c)) X(DepthMask, (int a), (a)) X(DepthFunc, (int a), (a))     X(PixelMask, (unsigned a), (a)) X(FrontFace, (int a), (a)) X(BlendFunc, (int a, int b, int c, unsigned d, unsigned e), (a, b, c, d, e))     X(TexFunc, (int a, int b), (a, b)) X(TexFilter, (int a, int b), (a, b)) X(TexWrap, (int a, int b), (a, b))     X(TexMode, (int a, int b, int c, int d), (a, b, c, d)) X(TexImage, (int a, int b, int c, int d, const void *e), (a, b, c, d, e))     X(TexFlush, (void), ()) X(TexSync, (void), ()) X(SetMatrix, (int a, const ScePspFMatrix4 *b), (a, b))     X(Scissor, (int a, int b, int c, int d), (a, b, c, d))
#define GU_CENSUS_ID(name, params, args) GUC_##name,
#define GU_CENSUS_NAME(name, params, args) #name,
#define GU_CENSUS_WRAP(name, params, args)     void __real_sceGu##name params;     void __wrap_sceGu##name params { gu_census[GUC_##name]++; __real_sceGu##name args; }
enum { GUC_Enable, GUC_Disable, GU_CENSUS(GU_CENSUS_ID) GUC_COUNT };
static unsigned gu_census[GUC_COUNT], gu_census_state[2][32];
GU_CENSUS(GU_CENSUS_WRAP)
void __real_sceGuEnable(int);
void __real_sceGuDisable(int);
void __wrap_sceGuEnable(int a) { gu_census[GUC_Enable]++, gu_census_state[1][a & 31]++; __real_sceGuEnable(a); }
void __wrap_sceGuDisable(int a) { gu_census[GUC_Disable]++, gu_census_state[0][a & 31]++; __real_sceGuDisable(a); }
static void gu_census_report(void)
{
    static const char *const names[GUC_COUNT] = { "Enable", "Disable", GU_CENSUS(GU_CENSUS_NAME) };
    char line[200]; /* p4_log cuts at ~256 with its build prefix */
    unsigned total = 0;
    for (int i = 0; i < GUC_COUNT; i++)
        total += gu_census[i];
    int at = snprintf(line, sizeof line, "gu census x10/frame: total %u", total * 10 / 256);
    for (int i = 0; i < GUC_COUNT && at < (int)sizeof line; i++)
        if (gu_census[i] * 10 / 256)
            at += snprintf(line + at, sizeof line - at, " %s %u", names[i], gu_census[i] * 10 / 256);
    p4_log("%s\n", line);
    at = snprintf(line, sizeof line, "gu census states x10/frame on/off:");
    for (int s = 0; s < 32 && at < (int)sizeof line; s++)
        if ((gu_census_state[1][s] + gu_census_state[0][s]) * 10 / 256)
            at += snprintf(line + at, sizeof line - at, " %d:%u/%u", s, gu_census_state[1][s] * 10 / 256, gu_census_state[0][s] * 10 / 256);
    p4_log("%s\n", line);
    memset(gu_census, 0, sizeof gu_census);
    memset(gu_census_state, 0, sizeof gu_census_state);
}
#else
static void gu_census_report(void) {}
#endif

static unsigned *draw_address(unsigned *at, int prim, unsigned type, int count, const void *indices, const void *vertices)
{
    unsigned address = (unsigned)vertices;
    if (type)
        *at++ = 0x12u << 24 | (type & 0xffffff);
    if (indices) {
        *at++ = 0x10u << 24 | ((unsigned)indices >> 8 & 0xf0000);
        *at++ = 0x02u << 24 | ((unsigned)indices & 0xffffff);
    }
    if (vertices) {
        *at++ = 0x10u << 24 | (address >> 8 & 0xf0000);
        *at++ = 0x01u << 24 | (address & 0xffffff);
    }
    *at++ = 0x04u << 24 | (((unsigned)prim << 16 | count) & 0xffffff);
    return at;
}

static const unsigned *draw_static_template;
static void gu_draw(int prim, int vtype, int count, const void *indices, const void *vertices)
{
    static unsigned caller_vtype; /* the format the callers set (a second pass sends 0), not the flat one sent for it */
    if (vtype)
        caller_vtype = vtype;
    if (p4_flat_all && indices && !draw_static_template && !sl_recording && !sk_recording && !flat_hold) {
        unsigned vt = caller_vtype;
        int total = count;
        if (!(vt & GU_VERTICES_BITS) && (vt & GU_INDEX_BITS)) {
            int stride = vt_stride(vt);
            int units = (total * stride + sizeof(Vertex3D) - 1) / sizeof(Vertex3D);
            /* ponytail: 4096 units of slack above vertex_used for writers that fill before they advance it (guard cuts) */
            if (vertex_used + 4096 + units <= MAX_VERTICES) {
                flat_taken += units;
                char *out = (char *)(vertex_pool + vertex_cap - flat_taken), *o = out;
                const char *src = vertices;
                if ((vt & GU_INDEX_BITS) == GU_INDEX_16BIT)
                    for (int i = 0; i < total; i++, o += stride)
                        memcpy(o, src + ((const unsigned short *)indices)[i] * stride, stride);
                else
                    for (int i = 0; i < total; i++, o += stride)
                        memcpy(o, src + ((const unsigned char *)indices)[i] * stride, stride);
                sceKernelDcacheWritebackRange(out, total * stride);
                vtype = vt & ~GU_INDEX_BITS, indices = 0, vertices = out;
                flat_all_draws++, flat_all_vertices += total;
            } else {
                flat_all_full++;
                vtype = vt; /* the GE may hold a flat VTYPE from the draw before */
            }
        } else
            vtype = vt;
    }
    ds_draws[indices != 0][draw_site]++, ds_count[indices != 0][draw_site] += count;
    mesh_draw_calls++;
    mesh_draw_vertices += count;
    if (vtype)
        work_vtype = vtype;
    if (ge_work_on)
        work_draw(work_vtype, count, indices);
    if (draw_static_template) {
        /* Both GS alpha passes execute the same validated, relocated geometry template. */
        unsigned at = (unsigned)draw_static_template;
        *gu_list->current++ = 0x10000000u | (at >> 8 & 0xf0000);
        *gu_list->current++ = 0x0a000000u | (at & 0xffffff);
        if (++draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
            stall_flush();
        return;
    }
    if (!gu_mesh_mode || p4_draw_batch <= 1) {
        sceGuDrawArray(prim, vtype, count, indices, vertices);
        if (feedback_captured && !rtt_target && pixel_mask != 0x00ffffff)
            feedback_dirty = 2;
        return;
    }
    gu_list->current = draw_address(gu_list->current, prim, vtype, count, indices, vertices);
    if (++draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
        stall_flush();
}

/* b365: every sceGuDrawArray (2D, particles, clouds, capsule shadows, libpspgu's own sceGuClear) linked through here
   (--wrap): the same words, but the stall address moves every p4_draw_batch draws through stall_flush (and the gate)
   instead of a sceGeListUpdateStallAddr syscall per draw. */
void __wrap_sceGuDrawArray(int prim, int vtype, int count, const void *indices, const void *vertices)
{
    gu_list->current = draw_address(gu_list->current, prim, vtype, count, indices, vertices);
    if (++draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
        stall_flush();
}

/* Experiment p4_exp_ge_time: the GE's own time for each piece of the frame. Before a piece the GE is run dry; while
   the CPU builds it no stall update lets the GE start (libpspgu skips them inside an object, gu_object_stack_depth);
   then the stall moves past it and the wait until the GE reaches it is that piece's GE time. Serial: slow frames. */
#ifdef P4_HW_PROFILE
int p4_exp_ge_time = 0;
#else
#define p4_exp_ge_time 0
#endif
extern int gu_object_stack_depth;
enum { GT_ATOMIC, GT_2D, GT_PTANK, GT_CLEAR, GT_RING, GT_TINT, GT_UIQ, GT_CLOUD, GT_COUNT }; /* b482: 2D split by path */
static unsigned ge_time_us[GT_COUNT];
/* b206: the timer's own cost: once a frame an empty piece (the marker alone) is timed, and the timed pieces counted,
   so a geometry's ge_us can be read net of pieces x empty (b201: 9f01a50, 32 vertices, ~80 pieces a frame, 2.5 ms) */
static unsigned ge_empty_us, ge_empty_n, ge_pieces, ge_cal_frame = ~0u;
/* Until the GE has executed everything up to here. A marker command (0xF9, a register nothing reads) with a
   fresh value goes last; sceGeGetCmd reads it back once the GE got there. Never spins for good: b80 hung the
   PSP polling sceGeListSync for a stalled state it never reported. 100 ms timeout stops the experiment. */
static unsigned ge_marker, ge_timeouts, ge_last_state;
static void ge_run_dry(void)
{
    unsigned value = ++ge_marker & 0xffffff;
    *gu_list->current++ = 0xF9u << 24 | value;
    sceGeListUpdateStallAddr(ge_list_executed[0], gu_list->current);
    draws_since_stall = 0;
    unsigned t0 = sceKernelGetSystemTimeLow();
    while ((sceGeGetCmd(0xF9) & 0xffffff) != value) {
        if (sceKernelGetSystemTimeLow() - t0 > 100000) {
            ge_timeouts++;
            ge_last_state = sceGeListSync(ge_list_executed[0], 1) << 24 | (sceGeGetCmd(0xF9) & 0xffffff);
#ifdef P4_HW_PROFILE
            p4_exp_ge_time = 0; /* the instrument does not work here: stop it */
#endif
            break;
        }
    }
}
static int ge_time_begin(void)
{
    /* b114: switched on in pipeline mode as a battle loaded, the game hung (main thread runnable, log silent): the
       experiment holds the stall the pipeline's gate and texture waits rely on. Serial timing needs the pipeline off. */
    if (!p4_exp_ge_time || p4_pipeline || !in_frame || gu_object_stack_depth)
        return 0;
    ge_run_dry();
    if (ge_cal_frame != ge_time_frames) {
        ge_cal_frame = ge_time_frames;
        unsigned t0 = sceKernelGetSystemTimeLow();
        ge_run_dry();
        ge_empty_us += sceKernelGetSystemTimeLow() - t0, ge_empty_n++;
    }
    gu_object_stack_depth = 1;
    return 1;
}
static unsigned ge_time_end(int started, int category)
{
    if (!started)
        return 0;
    gu_object_stack_depth = 0;
    if (!in_frame)
        return 0;
    unsigned t0 = sceKernelGetSystemTimeLow();
    ge_run_dry();
    unsigned t = sceKernelGetSystemTimeLow() - t0;
    ge_time_us[category] += t;
    ge_pieces++;
    return t;
}

/* b381 p4_cull_back: RenderWare's cull mode for 3D meshes (render state 20 == 2, rwCULLMODECULLBACK), as the Shuffle
   Time cards already do in Im3D (b?): 1 culls with CCW as the front face, 2 with CW, 0 never culls (as before). The
   limousine floor patch (Velvet Room, 4-vertex lit untextured quad, normals down) is coplanar with the carpet: a back
   face from the camera, drawn over the carpet with culling off. */
int p4_cull_back = 1; /* 1: honour RenderWare's rwCULLMODECULLBACK (CCW front) now that guard.h preserves odd-triangle winding in unpacked strips (#36, #27) */
/* Overlay passes (depth test on, no depth write) lie on the surface they shade, from other vertices. With 16 bits
   of depth instead of the PS2's 24 they fight it in streaks (issue #68: Shopping District baked shadows); pull them
   toward the camera by mapping far depth to [bias, 65535] so values near 65535 never wrap on the PSP GE. */
static int applied_bias;
static inline void sync_decal_bias(void)
{
    int bias = render_state[RS_ZTEST] && !render_state[RS_ZWRITE] ? p4_decal_bias : 0;
    if (bias < 0) bias = 0;
    if (bias > 1024) bias = 1024;
    if (bias != applied_bias) {
        sceGuDepthRange(65535, bias);
        applied_bias = bias;
    }
}

static void bind_depth(void)
{
    /* 3 and 4: only lit, untextured meshes without prelight (the f73 class of the limousine floor patch), CCW / CW */
    int cull = p4_cull_back && gu_mesh_mode && render_state[RS_CULLMODE] == 2;
    if (cull && p4_cull_back >= 3) {
        cull = cull_class(cull_atomic_flags);
    } else if (cull && cull_atomic_field && cull_atomic_flags >= 0 && (cull_atomic_flags & 0x2c) == 0x24) {
        cull = 0; /* b821: b818's field exemption holds in modes 1/2 too (4/16 hero's room curtains, class 0x24 in the pack) */
    }
    if (cull) {
        sceGuFrontFace(p4_cull_back == 2 || p4_cull_back == 4 ? GU_CW : GU_CCW);
        cull_back_draws++;
    }
    st_enable(GU_CULL_FACE, cull);
    if ((p4_probe_flags & 32) && rtt_target) { /* b328 diagnostic: no depth test into camera textures */
        st_enable(GU_DEPTH_TEST, 0);
    } else if (render_state[RS_ZTEST] || render_state[RS_ZWRITE]) {
        st_enable(GU_DEPTH_TEST, 1);
        st_depth_func(render_state[RS_ZTEST] ? GU_GEQUAL : GU_ALWAYS);
    } else {
        st_enable(GU_DEPTH_TEST, 0);
    }
    st_depth_mask(render_state[RS_ZWRITE] ? GU_FALSE : GU_TRUE);
    sync_decal_bias();
}

/* GS destination alpha test (DATE, ATEST_1 bits 14-15) inside camera-texture passes (b165). The PSP's alpha byte is
   the stencil: draws without DATE set it to 0xFF where they pass ("alpha bit 7 set"), DATE draws pass where bit 7
   equals DATM. Field shadows need it: the silhouette marks its pixels, the gradient bands (0x3C803) fill only those. */
int p4_rtt_date = 1;
/* b177: DATE on the screen too. Outside camera textures every draw with the stencil test off writes its fragment alpha
   into the alpha byte (= the stencil), and the PS2's 0x80 is our 0xff, so PS2 bit 7 set reads as 0xfe-0xff there.
   Only DATE draws test it; the others keep writing alpha as before. Battle arena: the rainbow (f244_001_bg_01, blend
   0x54, DATM 0) covered the floor and the hero's head; on the PS2 it shows only where the shadows lowered the alpha. */
int p4_screen_date = 1;
/* b331: draws without DATE in a camera texture write their own alpha (material, or the 2D draw's first vertex) where
   they pass (0: 0xFF, as b165). Junes hero shadow: the fan over the upper rows has alpha 0 and erases the shadow there;
   with 0xFF it was a dark square. The DATE fan's alpha gradient is still lost (per-pixel alpha cannot reach the
   stencil): an even shadow. */
int p4_rtt_alpha = 1;
static int date_emulated(unsigned alpha)
{
    unsigned t = sky_state[3];
    if (!rtt_target && p4_screen_date && (t & 1 << 14)) {
        st_pixel_mask(pixel_mask);
        st_enable(GU_STENCIL_TEST, 1);
        gs.stencil_known = 0;
        sceGuStencilFunc(t & 1 << 15 ? GU_EQUAL : GU_NOTEQUAL, 0xfe, 0xfe);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_KEEP);
        return 1;
    }
    if (!rtt_target || !p4_rtt_date)
        return 0;
    st_pixel_mask(pixel_mask);
    st_enable(GU_STENCIL_TEST, 1);
    gs.stencil_known = 0; /* the stencil function below is not the cached pixel-mask one */
    if (t & 1 << 14) {
        sceGuStencilFunc(GU_EQUAL, t & 1 << 15 ? 0x80 : 0, 0x80);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_KEEP);
    } else if (p4_rtt_alpha) {
        sceGuStencilFunc(GU_ALWAYS, alpha, 0xff); /* the draw's own alpha (stencil test off writes nothing, b331) */
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    } else {
        sceGuStencilFunc(GU_ALWAYS, 0xff, 0xff);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    }
    return 1;
}

static void bind_mask_mode(unsigned alpha, int fragment_alpha)
{
    /* GE alpha is stencil; textured 2D masks use draw_2d_alpha_mask below. */
    (void)fragment_alpha;
    if (date_emulated(alpha))
        return;
    st_pixel_mask(pixel_mask);
    if (pixel_mask) {
        st_enable(GU_STENCIL_TEST, 1);
        if (gu_mesh_mode && gs.stencil_known && gs.stencil_ref == alpha)
            return;
        if (gu_mesh_mode)
            gs.stencil_known = 1, gs.stencil_ref = alpha;
        ge_word(0xDC, GU_ALWAYS | (alpha & 0xff) << 8 | 0xff << 16); /* b366: STST, SOP as libpspgu writes them */
        ge_word(0xDD, GU_KEEP | GU_KEEP << 8 | GU_REPLACE << 16);
    } else {
        st_enable(GU_STENCIL_TEST, 0);
    }
}
static void bind_mask(unsigned alpha) { bind_mask_mode(alpha, 0); }

static inline void ui_set_state(int state, int value)
{
    if (state == 1) {
        if (!value) {
            if (sky_state[3] & 1u) {
                sky_state[3] &= ~1u;
                ate_cleared_by_untex = 1;
                sl_state_dirty = 1, sl_state_seq++;
            }
        } else if (ate_cleared_by_untex) {
            sky_state[3] |= 1u;
            ate_cleared_by_untex = 0;
            sl_state_dirty = 1, sl_state_seq++;
        }
    }
    if (render_state[state] != value) {
        render_state[state] = value;
        sl_state_dirty = 1, sl_state_seq++;
    }
}

/* Issue #78: retail RwRenderStateSet(SRCBLEND = 10 / DESTBLEND = 11) writes the ALPHA_1 word that
   RpSkyRenderStateSet(2) writes (SLUS_217.82 0x3f5734 and 0x3f5850, table 0x70c0b0). The shops' black cover sets
   only the factors: without this it kept the sky's additive 0x48, and additive black covers nothing.
   0xff: no such mode, the register keeps its value. ONE/ONE (0x68) needs FIX, which the 32-bit word has not. */
static void blend_factors_to_alpha(void)
{
    static const unsigned char row[9] = { 0, 1, 2, 0, 0, 3, 4, 5, 6 }; /* rwBLEND value -> table row + 1 */
    static const unsigned char alpha[6][6] = { /* [destination][source] */
        { 0x8a, 0x0a, 0x88, 0x02, 0x98, 0x12 }, { 0x4a, 0xff, 0x48, 0xff, 0x58, 0xff },
        { 0x89, 0x09, 0xff, 0x01, 0xff, 0xff }, { 0x46, 0xff, 0x44, 0xff, 0xff, 0xff },
        { 0x99, 0x19, 0xff, 0xff, 0xff, 0x11 }, { 0x56, 0xff, 0xff, 0xff, 0x54, 0xff },
    };
    unsigned src = render_state[10], dst = render_state[11];
    if (src < 9 && dst < 9 && row[src] && row[dst] && alpha[row[dst] - 1][row[src] - 1] != 0xff)
        RpSkyRenderStateSet(2, alpha[row[dst] - 1][row[src] - 1]);
}

int func_003f5070(int state, int value)
{
    if (state >= 0 && state < MAX_STATE)
        ui_set_state(state, value);
    if (state == 10 || state == 11)
        blend_factors_to_alpha();
    return 1;
}

/* Keep the game's readable state, without its RW device-table calls per sprite/glyph. */
void p4_ui_raster(void *raster) { ui_set_state(1, (int)raster); }
void p4_ui_sprite_state(void *raster, unsigned flags, int set_states)
{
    if (set_states) {
        ui_set_state(6, 1);
        ui_set_state(7, 2);
        ui_set_state(8, 1);
        ui_set_state(9, 2);
        ui_set_state(12, 1);
        ui_set_state(11, 6);
        ui_set_state(10, 5);
        ui_set_state(2, 4);
        ui_set_state(14, 0);
        unsigned blend = flags & 2 ? 0x42 : flags & 1 ? 0x48 : 0x44;
        unsigned test = flags & 3 ? 0x71801 : 0x717fb;
        ate_cleared_by_untex = 0;
        if (sky_state[2] != blend || sky_state[3] != test) {
            sky_state[2] = blend;
            sky_state[3] = test;
            sl_state_dirty = 1, sl_state_seq++;
        }
    }
    p4_ui_raster(raster);
}

int func_003f5d90(int state, int *value)
{
    *value = state >= 0 && state < MAX_STATE ? render_state[state] : 0;
    return 1;
}

/* Pixels stay in CPU memory until a draw needs them: the PS2 raster formats are byte-for-byte the GE's, RGBA and low nibble first. */

/* b323 (fix from MeMeNT0xMoRii's fork, home23): the lock mode is remembered in privateFlags. The unlocks convert PS2
   data (alpha 0x80 -> 0xff, the palette's CSM1 order) once per write; a read-only lock and unlock used to convert it
   again: alpha doubled, the palette's middle groups swapped back. Native uploads call the unlocks directly. */
enum {
    RASTER_LOCK_WRITE = 0x01, RASTER_LOCK_READ = 0x02,
    PIXELS_LOCKED_READ = 0x02, PIXELS_LOCKED_WRITE = 0x04,
    PALETTE_LOCKED_READ = 0x08, PALETTE_LOCKED_WRITE = 0x10,
};
/* rwSTANDARDRASTERLOCK: (&pixels, raster, level << 8 | mode) */
int func_003fc5f0(unsigned char **pixels, Raster *r, int how)
{
    pipe_texture_wait();
    if (!unswizzle_raster(r)) { /* never hand GE-order bytes out as rows; a later lock can retry */
        *pixels = 0;
        return 0;
    }
    raster_changed(r);
    clut32_locked(r); /* b486 */
    r->cpPixels = r->originalPixels;
    *pixels = r->cpPixels;
    if (!r->cpPixels)
        return 0;
    r->privateFlags |= (how & RASTER_LOCK_READ ? PIXELS_LOCKED_READ : 0) |
                       (how & RASTER_LOCK_WRITE ? PIXELS_LOCKED_WRITE : 0);
    return 1;
}

/* rwSTANDARDRASTERUNLOCK */
int func_003fd230(void *out, Raster *r)
{
    raster_changed(r);
    int lock = r->privateFlags & (PIXELS_LOCKED_READ | PIXELS_LOCKED_WRITE);
    r->privateFlags &= ~(PIXELS_LOCKED_READ | PIXELS_LOCKED_WRITE);
    if (r->depth == 32 && lock != PIXELS_LOCKED_READ) { /* PS2 alpha tops out at 0x80 */
        unsigned char *p = r->originalPixels + 3;
        for (int i = r->width * r->height; i > 0; i--, p += 4)
            *p = *p >= 0x80 ? 0xff : *p * 2;
    }
    sceKernelDcacheWritebackRange(r->originalPixels, r->stride * r->height);
    r->cpPixels = 0;
    return 1;
}

/* rwSTANDARDRASTERLOCKPALETTE, UNLOCKPALETTE */
int func_003fd460(unsigned char **palette, Raster *r, int how)
{
    pipe_texture_wait();
    raster_changed(r);
    *palette = r->palette;
    if (!r->palette)
        return 0;
    r->privateFlags |= (how & RASTER_LOCK_READ ? PALETTE_LOCKED_READ : 0) |
                       (how & RASTER_LOCK_WRITE ? PALETTE_LOCKED_WRITE : 0);
    return 1;
}

int func_003fd520(void *out, Raster *r)
{
    raster_changed(r);
    int lock = r->privateFlags & (PALETTE_LOCKED_READ | PALETTE_LOCKED_WRITE);
    r->privateFlags &= ~(PALETTE_LOCKED_READ | PALETTE_LOCKED_WRITE);
    if (lock == PALETTE_LOCKED_READ)
        return 1;
    unsigned *entry = (unsigned *)r->palette;
    int count = 1 << r->depth;
    if (count == 256) /* PS2 CSM1 order: the middle two groups of every 32 are swapped */
        for (int i = 8; i < 256; i += 32)
            for (int j = 0; j < 8; j++) {
                unsigned t = entry[i + j];
                entry[i + j] = entry[i + 8 + j];
                entry[i + 8 + j] = t;
            }
    for (int i = 0; i < count; i++) {
        unsigned a = entry[i] >> 24;
        entry[i] = (entry[i] & 0xffffff) | (a >= 0x80 ? 0xffu : a * 2) << 24;
    }
    sceKernelDcacheWritebackRange(r->palette, 4 << r->depth);
    SwizzleHead *head = (SwizzleHead *)swizzle_head(r->originalPixels);
    if (head)
        head->alpha_min = raster_alpha_min(r, head->used, &head->alpha_max);
    return 1;
}

/* b572: see p4_swizzle_retry */
static void swz_retry_frame(void)
{
    if (!p4_swizzle_retry || !swz_retry_n || (int)(cache_frame - swz_retry_at) < 0)
        return;
    Raster *r = swz_retry[swz_retry_n - 1];
    if (r->privateFlags & (PIXELS_LOCKED_READ | PIXELS_LOCKED_WRITE | PALETTE_LOCKED_READ | PALETTE_LOCKED_WRITE)) {
        swz_retry_at = cache_frame + 8; /* the game is writing it: later */
        return;
    }
    if (!r->originalPixels || swizzle_head(r->originalPixels)) { /* swizzled since, or its pixels gone */
        swz_retry_n--;
        return;
    }
    unsigned t0 = sceKernelGetSystemTimeLow();
    swizzle_raster_body(r, 1);
    swizzle_us += sceKernelGetSystemTimeLow() - t0, swizzle_n++;
    if (swizzle_head(r->originalPixels)) {
        swz_retry_n--, swz_retry_done++;
        raster_changed(r); /* lists, caches and the bound state that named the rows are made again */
    } else
        swz_retry_failed++, swz_retry_at = cache_frame + 64;
}

/* Native texture stream. Each level and the palette start with GIF packets; TRXREG says how wide the upload was. */
typedef struct {
    int width, height, depth;
    unsigned short format, version;
    unsigned tex0[2], tex1[2], miptbp1[2], miptbp2[2];
    unsigned pixelSize, paletteSize, totalSize, skyMipmapVal;
} RasterInfo;

enum { GIF_HEADER = 0x50, TRXREG_RRW = 0x20, CHUNK_STRUCT = 1, CHUNK_VERSION_MIN = 0x35000, CHUNK_VERSION_MAX = 0x37002 };

int p4r_003df050(void *stream, int type, unsigned *length, unsigned *version);
int p4r_003df360(void *stream, void *data, unsigned length);
unsigned p4r_003e2910(void *stream, void *data, unsigned length);
void *p4r_003ec590(int width, int height, int depth, int flags);
int p4r_003ec330(void *raster);

static int find_struct(void *stream, unsigned *length)
{
    unsigned version;
    return p4r_003df050(stream, CHUNK_STRUCT, length, &version) && version >= CHUNK_VERSION_MIN && version <= CHUNK_VERSION_MAX;
}

static void copy_level(Raster *r, const unsigned char *blob)
{
    const unsigned char *in = blob + GIF_HEADER;
    int rect_w = *(const int *)(blob + TRXREG_RRW);
    if (r->depth == 8) {
        for (int y = 0; y < r->height; y++)
            for (int x = 0; x < r->width; x++)
                r->originalPixels[y * r->stride + x] = in[swizzle8(x, y, rect_w)];
    } else if (r->depth == 4) {
        memset(r->originalPixels, 0, r->stride * r->height);
        for (int y = 0; y < r->height; y++)
            for (int x = 0; x < r->width; x++) {
                int from = swizzle4(x, y, rect_w);
                unsigned pixel = in[from >> 1] >> ((from & 1) * 4) & 15;
                r->originalPixels[y * r->stride + (x >> 1)] |= pixel << ((x & 1) * 4);
            }
    } else {
        memcpy(r->originalPixels, in, r->stride * r->height);
    }
}

/* _rwSkyNativeTextureReadData's raster half. ponytail: only the top mip level is kept, GE mipmaps can come from the same blob. */
void *func_003fd940(void *stream)
{
    RasterInfo info;
    unsigned length;
    if (!find_struct(stream, &length) || length != sizeof info)
        return 0;
    if (!p4r_003df360(stream, &info, length))
        return 0;
    /* b311 (fix from MeMeNT0xMoRii's fork): the one version-1 texture is the Town Map's 1024x1024 PSMT8 atlas, swizzled
       indices then the CLUT, no GIF packets. The GE binds at most 512 a side: decode it reduced. Until b310 it stayed
       blank. */
    int legacy = info.version < 2;
    if (legacy && (info.version != 1 || info.depth != 8 ||
                   info.width < 16 || info.width > 1024 || info.width % 16 ||
                   info.height < 16 || info.height > 1024 || info.height % 16 ||
                   info.pixelSize != (unsigned)(info.width * info.height) || info.paletteSize != 1024))
        return 0;
    int width = legacy && info.width > 512 ? 512 : info.width;
    int height = legacy && info.height > 512 ? 512 : info.height;
    int levels = G32(0xabf8 - 0x10000);
    G32(0xabf8 - 0x10000) = legacy ? 1 : (info.tex1[1] >> 2) + 1;
    G32(0xb8ac - 0x10000) = legacy;
    raster_rows_scratch = 1; /* b519: rows and blob in the arena, see func_003f98a0 */
    Raster *r = p4r_003ec590(width, height, info.depth, info.format);
    raster_rows_scratch = 0;
    G32(0xabf8 - 0x10000) = levels;
    G32(0xb8ac - 0x10000) = 0;
    if (!r)
        return 0;
    unsigned char *blob = 0;
    if (find_struct(stream, &length) &&
        (!legacy || (length == info.pixelSize + info.paletteSize && r->palette)) &&
        (blob = scratch_alloc(length)) && p4r_003e2910(stream, blob, length) == length) {
        if (legacy) {
            ps2_index8_reduce(r->originalPixels, r->stride, r->width, r->height, blob, info.width, info.height);
            memcpy(r->palette, blob + info.pixelSize, info.paletteSize);
        } else {
            copy_level(r, blob);
            if (r->palette)
                memcpy(r->palette, blob + info.pixelSize + GIF_HEADER, 4 << r->depth);
        }
        func_003fd230(0, r);
        if (r->palette)
            func_003fd520(0, r);
        swizzle_raster(r);
        swz_retry_note(r); /* b572: no memory for the swizzle: tried again later */
        raster_rows_home(r);
        free(blob);
        return r;
    }
    free(blob);
    p4r_003ec330(r);
    return 0;
}

unsigned p4_heap_usable(const void *mem); /* main.c b523 */
void tmxDmaCopy(unsigned destination, unsigned source, unsigned bytes)
{
    pipe_texture_wait();
    /* b523 heap guard: a TMX copy past its raster's block would break the next block's header (main.c __wrap_free) */
    unsigned room = p4_heap_usable((const void *)destination);
    if (room && bytes > room) {
        static unsigned told;
        if (told++ < 16)
            p4_log("HEAP GUARD tmx copy %u bytes into %x, its block holds %u: cut (from %x)\n", bytes, destination, room,
                   (unsigned)__builtin_return_address(0));
        bytes = room;
    }
    clut32_written((const unsigned char *)destination, bytes); /* b375 */
    memcpy((void *)destination, (void *)source, bytes);
}

/* b311 (fix from MeMeNT0xMoRii's fork, P4-001: the CRI logo at boot was blank): the GE takes at most 512 texels a
   side. TMX quads give their screen size and UVs separately, so a larger image is point-sampled down (sdkUttmx.c
   through census FIXES). Forward copying also works in place for unpacked images. */
unsigned p4_tmx_texture_size(unsigned size)
{
    return size > 512 ? 512 : size;
}
void p4_tmx_reduce(void *destination, unsigned dst_stride, const void *source, unsigned src_stride,
                   unsigned width, unsigned height, int bits)
{
    unsigned w = p4_tmx_texture_size(width), h = p4_tmx_texture_size(height);
    const unsigned char *pixels = source;
    unsigned char *out = destination;
    for (unsigned y = 0; y < h; y++) {
        const unsigned char *src = pixels + (y * height / h) * src_stride;
        unsigned char *dst = out + y * dst_stride;
        if (bits == 4) {
            memset(dst, 0, dst_stride);
            for (unsigned x = 0; x < w; x++) {
                unsigned sx = x * width / w;
                unsigned index = src[sx / 2] >> (4 * (sx & 1)) & 15;
                dst[x / 2] |= index << (4 * (x & 1));
            }
        } else {
            unsigned bytes = bits / 8;
            for (unsigned x = 0; x < w; x++)
                memmove(dst + x * bytes, src + (x * width / w) * bytes, bytes);
        }
    }
}
void p4_tmx_copy_limited(void *destination, const void *source, unsigned width, unsigned height, int depth)
{
    unsigned bits = depth == 24 ? 32 : depth;
    unsigned src_stride = (width * bits + 7) / 8;
    unsigned dst_stride = (p4_tmx_texture_size(width) * bits + 7) / 8;
    p4_tmx_reduce(destination, dst_stride, source, src_stride, width, height, bits);
}

/* b376: from here on (2D, guard, mesh, skin, particles, far stand-ins, static lists, fx) every allocation is a
   cache: it goes to the arena (arena.h); free takes both arena and heap pointers. Rasters and the texture read above
   stay on the game's heap. */
#define malloc(n) p4a_malloc(n)
#define calloc(a, b) p4a_calloc(a, b)
#define memalign(a, n) p4a_memalign(a, n)
#define realloc(p, n) p4a_realloc(p, n)
#define free(p) p4a_free(p)
/* b394 p4_tex_census 1: which textures a frame reads, for keeping the hottest in VRAM (b1395 PSP: p4_mipmaps 0 put
   the Margaret dialogue's GE tail +21 ms and the CPU +11.5 ms: texture reads from RAM, sharing the bus, are the
   frame's main cost). Per texture: screen pixels drawn with it per frame (3D: the atomic's sphere cover x its meshes'
   share of the indices, at the entry of atomic_render_body, before the prepared paths; 2D: the draw's box), times
   bits a texel = the read estimate. Logged every 256 frames, biggest first, with level-0 and mip bytes (what VRAM
   would hold) and why a texture has no mip levels: n not a power of two, s under p4_mip_min, m no memory, u not
   swizzled. A rough ranking (spheres overstate, overdraw counts each layer), not a measurement. */
int p4_tex_census = 0; /* release too: p4_vram_tex ranks by it (vram_span.h) */
enum { TC_SLOTS = 512 };
typedef struct { const Raster *r; float pixels; unsigned uses, bytes; short w, h; unsigned char depth, levels, why, where; } TexCensus;
static TexCensus *tex_census;
static unsigned tc_frames, tc_full;
static unsigned vc_count[2][4]; /* b395: vc_note */
static void tex_census_note(const Raster *r, float cover, int is2d)
{
    if (!r || r == &display_raster || !(cover > 0))
        return;
    if (p4_clut32 && r->depth == 32 && clut32_slots) /* the CLUT8 copy the GE reads instead (clut32_find, without making one) */
        for (int k = 0; k < CLUT32_PROBE; k++) {
            const Clut32 *s = &clut32_slots[((((unsigned)r >> 4) * 2654435761u >> 24) + k) & (CLUT32_SLOTS - 1)];
            if (s->of == r) {
                if (s->pixels == r->originalPixels && s->copy.originalPixels)
                    r = &s->copy;
                break;
            }
        }
    if (!tex_census && !(tex_census = calloc(TC_SLOTS, sizeof *tex_census)))
        return;
    static unsigned last;
    if (last != cache_frame)
        last = cache_frame, tc_frames++;
    unsigned at = ((unsigned)r >> 4) * 2654435761u >> 23;
    for (unsigned p = 0; p < TC_SLOTS; p++) {
        TexCensus *e = &tex_census[(at + p) & (TC_SLOTS - 1)];
        if (e->r && e->r != r)
            continue;
        if (!e->r) { /* the shape now: the raster may be gone by the report */
            const SwizzleHead *h = swizzle_head(r->originalPixels);
            int levels = h ? (int)h->levels : 1, wb, rows;
            unsigned bytes = h ? h->wbytes * h->rows : (unsigned)(r->stride * r->height);
            for (int l = 1; l < levels; l++)
                bytes += mip_level_size(r, l, &wb, &rows);
            if (r->depth <= 8)
                bytes += 4u << r->depth;
            int pow2 = !(r->width & (r->width - 1)) && !(r->height & (r->height - 1));
            *e = (TexCensus){ .r = r, .bytes = bytes, .w = r->width, .h = r->height, .depth = r->depth, .levels = levels,
                              .why = levels > 1 ? '-' : !h ? 'u' : !pow2 ? 'n' : (r->width < p4_mip_min || r->height < p4_mip_min) ? 's' : 'm' };
        }
        e->pixels += (cover > 1 ? 1 : cover) * (SCREEN_W * SCREEN_H);
        e->uses++;
        e->where |= is2d ? 1 : 2;
        return;
    }
    tc_full++;
}
static int tc_order(const void *a, const void *b)
{
    const TexCensus *x = *(TexCensus *const *)a, *y = *(TexCensus *const *)b;
    float rx = x->pixels * x->depth, ry = y->pixels * y->depth;
    return rx < ry ? 1 : rx > ry ? -1 : 0;
}
static void tex_census_report(void)
{
    if (!p4_tex_census || !tex_census || !tc_frames)
        return;
    static TexCensus **sorted; /* heap since b625: .bss is full */
    if (!sorted && !(sorted = malloc(TC_SLOTS * sizeof *sorted)))
        return;
    int n = 0;
    float all = 0;
    for (int i = 0; i < TC_SLOTS; i++)
        if (tex_census[i].r)
            sorted[n++] = &tex_census[i], all += tex_census[i].pixels * tex_census[i].depth;
    qsort(sorted, n, sizeof *sorted, tc_order);
    p4_log("tex census %u frames: textures %d full %u; read estimate %u KB a frame (pixels x bits / 8)\n", tc_frames, n, tc_full,
           (unsigned)(all / 8 / 1024 / tc_frames));
    { /* b605 p4_vram_tex: the ranking it waits for */
        const Raster *hot[64];
        int k = 0;
        for (; k < n && k < 64; k++)
            hot[k] = sorted[k]->r;
        vt_choose(hot, k);
    }
    float share = 0;
    unsigned bytes = 0;
    for (int i = 0; i < n && i < 32; i++) {
        const TexCensus *e = sorted[i];
        share += e->pixels * e->depth;
        bytes += e->bytes;
        p4_log("tex census %2d: %p %dx%d %db levels %d (%c) %u B, pixels %u uses %u a frame %s; cumulative %d%% of reads in %u KB\n", i,
               e->r, e->w, e->h, e->depth, e->levels, e->why, e->bytes, (unsigned)(e->pixels / tc_frames), e->uses / tc_frames,
               e->where == 1 ? "2D" : e->where == 2 ? "3D" : "2D+3D", all > 0 ? (int)(share * 100 / all) : 0, bytes / 1024);
    }
    for (int s = 0; s < 2; s++) /* b395 */
        p4_log("vertex colour census %s, vertices a frame: no prelit %u, prelit one colour %u, prelit varying %u (alpha below 255 %u)\n",
               s ? "skinned" : "static", vc_count[s][0] / tc_frames, vc_count[s][1] / tc_frames, vc_count[s][2] / tc_frames, vc_count[s][3] / tc_frames);
    memset(vc_count, 0, sizeof vc_count);
    memset(tex_census, 0, TC_SLOTS * sizeof *tex_census);
    tc_frames = tc_full = 0;
}
#include "im2d.h"
/* Atomics, without RenderWare's PS2 pipelines: the game's geometry is never native, its arrays are usable as they are. */
typedef struct { float x, y, z; } V3;
typedef struct { V3 right; unsigned flags; V3 up; unsigned pad1; V3 at; unsigned pad2; V3 pos; unsigned pad3; } Matrix;

/* The CRI splash (census FIX in code1_0012.c): the 640x448 picture of its 1024x512 atlas, squeezed to 4:3 and centred
   (from the persona4-portable fork, home25: it was stretched across the whole screen). */
void p4_draw_cri_logo(int texture)
{
    extern int sflDataDrawTexturedQuad(int x, int y, float z, int width, int height, int rgb, int alpha, int mode,
                                       short center_x, short center_y, Matrix *matrix, int texture, float (*uv)[2]);
    enum { ACTIVE_W = 640, ACTIVE_H = 448, ATLAS_W = 1024, ATLAS_H = 512 };
    const float width_scale = 4.0f * SCREEN_H / (3.0f * SCREEN_W);
    /* func_003e4320 transforms a vector (no translation): scale about the centre column, then move it back with x. */
    Matrix matrix = { .right = { width_scale, 0, 0 }, .up = { 0, 1, 0 }, .at = { 0, 0, 1 } };
    float uv[4][2] = {
        { 0, 0 }, { (float)ACTIVE_W / ATLAS_W, 0 },
        { 0, (float)ACTIVE_H / ATLAS_H }, { (float)ACTIVE_W / ATLAS_W, (float)ACTIVE_H / ATLAS_H },
    };
    sflDataDrawTexturedQuad(ACTIVE_W / 2, 0, 0, ACTIVE_W, ACTIVE_H, 0xffffff, 255, 1, ACTIVE_W / 2, 0, &matrix, texture, uv);
}
typedef struct { void *parentGeom; float sphere[4]; V3 *verts; V3 *normals; } MorphTarget;
typedef struct { void *texture; unsigned colour; void *pipeline; float ambient, specular, diffuse; } Material;
/* b633: two directional lights (the PS2 lights a battle's atomics with B and C) on GE lights 0 and 1; a zero colour is
   no light. Lights 2 and 3 stay free: env_list.h generates its texture coordinates from their positions. */
typedef struct { V3 ambient, diffuse, direction, diffuse2, direction2; } SceneLight;
enum { SCENE_DIRS = 2 };
static inline V3 *scene_dir(const SceneLight *l, int i) { return (V3 *)(i == 0 ? &l->direction : &l->direction2); }
static inline V3 *scene_dir_colour(const SceneLight *l, int i) { return (V3 *)(i == 0 ? &l->diffuse : &l->diffuse2); }
typedef struct { unsigned short *indices; int numIndices; Material *material; } Mesh;
typedef struct { unsigned flags; unsigned short numMeshes, serial; unsigned totalIndices, firstMeshOffset; } MeshHeader;
typedef struct {
    unsigned object[2], flags;
    unsigned short locked, refCount;
    int numTriangles, numVertices, numMorphTargets, numTexCoordSets;
    void *matList[3];
    void *triangles;
    unsigned *preLit;
    float (*texCoords[8])[2];
    MeshHeader *mesh;
    void *repEntry;
    MorphTarget *morphTarget;
} Geometry;

enum { CAMERA_PROJECTION = 0x14, CAMERA_VIEW = 0x20, CAMERA_NEAR = 0x80, CAMERA_FAR = 0x84, CAMERA_FOG = 0x88, ATOMIC_FRAME = 4, ATOMIC_GEOMETRY = 0x18 };
enum { GEOMETRY_NATIVE = 0x01000000, MESH_TRISTRIP = 1, MESH_PRIM_MASK = 0xf };

#include "clip.h"
#include "frustum.h"
#include "guard.h"
#include "cutin_fit.h" /* issue #67 */
#include "mesh.h"
#include "hanim.h"
#include "me_bones.h" /* b840 */
#include "disk_jobs.h" /* b535: pack group reads and skin cache writes off the drawing thread */
#ifdef P4_LIGHT_PROF
#include "skin_trace.h" /* b879 */
#include "skin.h"
#include "skin_trace_end.h"
#else
#include "skin.h"
#endif
/* Probe: RwCameraFrustumTestSphere, counted */
int func_003e8200(char *camera, const float *sphere)
{
    const float *plane = (const float *)(camera + 0x94);
    int inside = 2;
    frustum_tests++;
    for (int i = 0; i < 6; i++, plane += 5) {
        float distance = sphere[0] * plane[0] + sphere[1] * plane[1] + sphere[2] * plane[2] - plane[3];
        if (sphere[3] < distance) {
            frustum_out++;
            return 0;
        }
        if (-sphere[3] < distance)
            inside = 1;
    }
    return inside;
}

#include "ptank.h"
/* Experiment: which atomics cover the most screen. cover = the bounding sphere's projected disc as a fraction of
   the view (1 = all of it); weighted by the draws the atomic issued, it ranks fill. Top 8 logged every 256 frames. */
typedef struct { const void *g; float cover; unsigned calls, vertices, frames, flags, nverts, meshes, ge_us, blend, test, tex, work[8]; char texture_name[32]; } CoverEntry;
static CoverEntry *cover_table; /* heap on first use (b206: 30 KB of .bss for a diagnostic) */
#ifdef P4_HW_PROFILE
int p4_cover_stats = 0; /* 1: rank atomics by screen cover ("cover top"); p4_exp_ge_time and p4_probe_census turn it on too */
#else
#define p4_cover_stats 0
#endif
static float cover_total, cover_weighted;
static float atomic_cover(const Geometry *g, const Matrix *model)
{
    const float *s = g->morphTarget->sphere;
    const Matrix *v = (const Matrix *)((char *)current_camera + CAMERA_VIEW);
    float wx = s[0] * model->right.x + s[1] * model->up.x + s[2] * model->at.x + model->pos.x;
    float wy = s[0] * model->right.y + s[1] * model->up.y + s[2] * model->at.y + model->pos.y;
    float wz = s[0] * model->right.z + s[1] * model->up.z + s[2] * model->at.z + model->pos.z;
    float z = wx * v->right.z + wy * v->up.z + wz * v->at.z + v->pos.z;
    float scale = sqrtf(model->right.x * model->right.x + model->right.y * model->right.y + model->right.z * model->right.z);
    float sx = sqrtf(v->right.x * v->right.x + v->up.x * v->up.x + v->at.x * v->at.x);
    float r = s[3] * scale;
    if (z - r <= 1)
        return 1;
    float q = r * sx / z;
    float c = 3.14159f * q * q;
    return c > 1 ? 1 : c;
}
/* b395 with p4_tex_census: do drawn vertices need their colour? [0] static [1] skinned; vertices a frame without
   prelit (one colour by construction), prelit all one colour, prelit varying; and the varying ones' alpha not all 255 */

static void vc_note(const Geometry *g)
{
    int skinned = SKIN_OF_GEOMETRY(g) != 0, n = g->numVertices;
    if (!g->preLit) {
        vc_count[skinned][0] += n;
        return;
    }
    unsigned first = g->preLit[0], alpha = 0;
    int same = 1;
    for (int i = 0; i < n; i++)
        same &= g->preLit[i] == first, alpha |= ~g->preLit[i] & 0xff000000u;
    vc_count[skinned][same ? 1 : 2] += n;
    if (!same && alpha)
        vc_count[skinned][3] += n;
}
/* b394: the atomic's cover over its meshes' textures, by their share of the indices */
static void tex_census_atomic(const Geometry *g, const Matrix *model)
{
    vc_note(g);
    const MeshHeader *header = g->mesh;
    if (!header || !header->totalIndices)
        return;
    float cover = atomic_cover(g, model);
    const Mesh *mesh = (const Mesh *)((const char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    for (int i = 0; i < header->numMeshes; i++, mesh++)
        if (mesh->material && mesh->material->texture)
            tex_census_note(*(Raster **)mesh->material->texture, cover * mesh->numIndices / header->totalIndices, 0);
}
static void cover_note(const Geometry *g, float cover, unsigned calls, unsigned vertices, unsigned ge_us, const unsigned *work)
{
    if (!cover_table && !(cover_table = calloc(256, sizeof *cover_table)))
        return;
    cover_total += cover;
    cover_weighted += cover * calls;
    unsigned bucket = ((unsigned)g >> 4) * 2654435761u >> 24;
    CoverEntry *e = 0;
    for (unsigned probe = 0; probe < 256; probe++) {
        CoverEntry *candidate = &cover_table[(bucket + probe) & 255];
        if (!candidate->g || candidate->g == g) {
            e = candidate;
            break;
        }
    }
    if (!e)
        return;
    if (e->g != g) {
        memset(e, 0, sizeof *e);
        e->g = g;
        e->flags = g->flags, e->nverts = g->numVertices, e->meshes = g->mesh->numMeshes;
        Mesh *mesh = (Mesh *)((char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
        void **texture = mesh->material->texture;
        Raster *r = texture ? *texture : 0;
        e->tex = r ? r->width << 20 | r->height << 8 | r->depth : 0;
        if (texture) {
            memcpy(e->texture_name, (const char *)texture + 0x10, 31);
            e->texture_name[31] = 0;
        }
    }
    e->blend = sky_state[2], e->test = sky_state[3];
    e->cover += cover, e->calls += calls, e->vertices += vertices, e->frames++, e->ge_us += ge_us;
    for (int k = 0; k < 8; k++)
        e->work[k] += work[k];
}
static void cover_report(unsigned frames)
{
    static CoverEntry none[1];
    CoverEntry *table = cover_table ? cover_table : none;
    int entries = cover_table ? 256 : 1;
    if (p4_probe_census) {
        for (int i = 0; i < entries; i++) {
            const CoverEntry *e = &table[i];
            if (e->g && e->frames)
                p4_log("census geometry %x v%u flags %x meshes %u calls %u vertices %u tex %s %ux%ux%u\n",
                       (unsigned)e->g, e->nverts, e->flags, e->meshes, e->frames / frames, e->vertices / frames,
                       e->texture_name, e->tex >> 20, e->tex >> 8 & 0xfff, e->tex & 0xff);
        }
        p4_probe_census = 0;
    }
    p4_log("cover per frame: atomics' sphere cover %d%% draw-weighted %d%% mesh draws %u vertices %u exp_scissor %d\n",
           (int)(cover_total * 100 / frames), (int)(cover_weighted * 100 / frames), mesh_draw_calls / frames, mesh_draw_vertices / frames, p4_exp_scissor);
    for (int k = 0; k < 8; k++) {
        CoverEntry *best = 0;
        for (int i = 0; i < entries; i++)
            if (table[i].g && table[i].frames && (!best || (p4_exp_ge_time ? table[i].ge_us > best->ge_us :
                table[i].cover * table[i].calls / table[i].frames > best->cover * best->calls / best->frames)))
                best = &table[i];
        if (!best)
            break;
        p4_log("cover top %d: geometry %x v%u f%x m%u drawn %u/%u frames cover %d%% draws %u vertices %u ge_us %u per frame tex %ux%ux%u blend %x test %x\n", k, (unsigned)best->g, best->nverts, best->flags,
               best->meshes, best->frames, frames, (int)(best->cover * 100 / best->frames), best->calls / best->frames, best->vertices / best->frames,
               best->ge_us / (ge_time_frames ? ge_time_frames : frames), best->tex >> 20, best->tex >> 8 & 0xfff, best->tex & 0xff, best->blend, best->test);
        const unsigned *w = best->work, n = best->frames;
        p4_log("cover top %d work per draw of it: idx %u uniq %u wslots %u; skin batches %u weights used %u of %u blended, rigid triangles %u of %u\n", k,
               w[0] / n, w[1] / n, w[2] / n, w[3] / n, w[4] / n, w[5] / n, w[6] / n, w[7] / n);
        best->frames = 0;
    }
    if (ge_time_frames)
        p4_log("ge time per frame us: atomics %u 2d %u ptank %u clear %u ring %u tint %u uiquad %u cloud %u (%u frames)\n",
               ge_time_us[GT_ATOMIC] / ge_time_frames, ge_time_us[GT_2D] / ge_time_frames, ge_time_us[GT_PTANK] / ge_time_frames,
               ge_time_us[GT_CLEAR] / ge_time_frames, ge_time_us[GT_RING] / ge_time_frames, ge_time_us[GT_TINT] / ge_time_frames,
               ge_time_us[GT_UIQ] / ge_time_frames, ge_time_us[GT_CLOUD] / ge_time_frames, ge_time_frames);
    if (ge_time_frames && ge_empty_n)
        p4_log("ge time empty piece %u us, %u pieces per frame: ~%u us a frame is the timer\n", ge_empty_us / ge_empty_n,
               ge_pieces / ge_time_frames, ge_empty_us / ge_empty_n * (ge_pieces / ge_time_frames));
    ge_empty_us = ge_empty_n = ge_pieces = 0;
    if (ge_timeouts)
        p4_log("ge time TIMEOUTS %u last state %x marker %x\n", ge_timeouts, ge_last_state, ge_marker & 0xffffff);
    memset(ge_time_us, 0, sizeof ge_time_us);
    ge_time_frames = 0;
    if (cover_table)
        memset(cover_table, 0, 256 * sizeof *cover_table);
    cover_total = cover_weighted = 0;
    mesh_draw_calls = mesh_draw_vertices = 0;
}

/* Independent proxy pass, after the geometry/skin helpers it shares. */
#include "shadow_capsules.h"
#include "tv_crt.h" /* issue #71: native PSP TV-world CRT effect (FldNoiseUpdate) */
#include "list_audit.h" /* b889 p4_list_audit: what every list cache refuses, why and at what cost */
#include "light_audit.h" /* b892 p4_light_audit: what the lists hold of the scene light and the fog */
#include "far_lod.h"
static void ib_boundary(void) { ib_before(0); }
static int wd_watch; /* b453 world_direct.h: the body's list call is being learned */
static void wd_note(const void *e, const unsigned *list, unsigned draws, const Matrix *model, const void *normals, int memo);
#include "static_list.h"

/* AtomicDefaultRenderCallBack */
static void *atomic_render_body(void *atomic);
static void *atomic_draw(void *atomic, Geometry *g, char *frame, const Matrix *model, const V3 *normals, int env);
/* b425 (with p4_model_census): the tick each frame root last had an atomic drawn on the screen (not into a camera
   texture). The game's frustum test runs before this callback: a root that is not here was not on screen. */
enum { DRAWN_ROOTS = 1024 };
typedef struct { const void *root; unsigned tick; } VuDrawnRoot[DRAWN_ROOTS]; /* b760: in the image's VU block (vu_place.h) */
_Static_assert(sizeof(VuDrawnRoot) <= VU_DRAWN_ROOT_SIZE, "vu_place.h: drawn_root grew");
#define drawn_root VU_PLACE(VuDrawnRoot, VU_DRAWN_ROOT)
static int drawn_slot(const void *root) { return ((unsigned)root >> 4) * 2654435761u >> 22; } /* 10 bits */
static unsigned drawn_tick_of(const void *root)
{
    for (int k = 0, i = drawn_slot(root); k < 8; k++, i = (i + 1) & (DRAWN_ROOTS - 1))
        if (drawn_root[i].root == root)
            return drawn_root[i].tick;
    return 0;
}
static void drawn_note(void *atomic)
{
    const char *frame = *(const char **)((char *)atomic + ATOMIC_FRAME);
    const void *root = frame ? *(const void **)(frame + 160) : 0;
    if (!root || rtt_target)
        return;
    for (int k = 0, i = drawn_slot(root); k < 8; k++, i = (i + 1) & (DRAWN_ROOTS - 1))
        if (drawn_root[i].root == root || !drawn_root[i].root || k == 7) {
            drawn_root[i].root = root, drawn_root[i].tick = p4_anim_tick;
            return;
        }
}
#ifdef P4_HW_PROFILE
/* b633 p4_probe_light 1: each new lit or env-mapped geometry once (flags, prelit range, every material with its
   texture, colour, ka, kd and MatFX env coefficient), and the lights each time they change (docs/lighting.md). */
int p4_probe_light = 0;
static int matfx_geometry_env(const Geometry *g);
static const Matrix *matfx_uv_matrix(const Material *material);
static int matfx_geometry_uv(const Geometry *g);
static void probe_light(const Geometry *g, const V3 *normals)
{
    static const Geometry **seen; /* heap: .bss is full */
    static int count;
    static SceneLight last;
    if (p4_probe_light == 2 || p4_probe_light == 4) /* 2 (4): forget the geometries seen so far, then go on as 1 (3) */
        count = 0, p4_probe_light--;
    if (!seen && !(seen = calloc(512, sizeof *seen)))
        return;
    SceneLight l = scene_lights();
    if (memcmp(&l, &last, sizeof l)) {
        last = l;
        p4_log("light now world %08x amb %d %d %d d0 %d %d %d at %d %d %d d1 %d %d %d at %d %d %d (/1000)\n",
               R32(0x8872e4), (int)(l.ambient.x * 1000), (int)(l.ambient.y * 1000), (int)(l.ambient.z * 1000),
               (int)(l.diffuse.x * 1000), (int)(l.diffuse.y * 1000), (int)(l.diffuse.z * 1000),
               (int)(l.direction.x * 1000), (int)(l.direction.y * 1000), (int)(l.direction.z * 1000),
               (int)(l.diffuse2.x * 1000), (int)(l.diffuse2.y * 1000), (int)(l.diffuse2.z * 1000),
               (int)(l.direction2.x * 1000), (int)(l.direction2.y * 1000), (int)(l.direction2.z * 1000));
    }
    if (!(g->flags & 0x20) && !matfx_geometry_env(g))
        return;
    for (int i = 0; i < count; i++)
        if (seen[i] == g)
            return;
    if (count == 512)
        return;
    seen[count++] = g;
    unsigned lo = 0xffffffff, hi = 0;
    for (int j = 0; g->preLit && j < g->numVertices; j++)
        for (int s = 0; s < 32; s += 8) {
            unsigned c = g->preLit[j] >> s & 255;
            if (c < (lo >> s & 255)) lo = (lo & ~(255u << s)) | c << s;
            if (c > (hi >> s & 255)) hi = (hi & ~(255u << s)) | c << s;
        }
    p4_log("light geom %08x flags %02x v%d skin %d normals %d drawn lit %d prelit %d lo %08x hi %08x\n", (unsigned)g, g->flags & 0xff, g->numVertices,
           SKIN_OF_GEOMETRY(g) != 0, g->morphTarget->normals != 0, normals != 0, g->preLit != 0, g->preLit ? lo : 0, g->preLit ? hi : 0);
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    for (unsigned i = 0; i < g->mesh->numMeshes && i < 8; i++) {
        const Material *mt = m[i].material;
        const unsigned char *e = matfx_env_entry(mt);
        const void *tx = mt->texture;
        p4_log("light geom %08x mesh %u %-24.24s colour %08x ka %d kd %d env %d coef %d/1000 fbalpha %d\n", (unsigned)g, i,
               tx ? (const char *)tx + 0x10 : "-", mt->colour, (int)(mt->ambient * 1000), (int)(mt->diffuse * 1000), e != 0,
               e ? (int)(*(const float *)(e + 8) * 1000) : 0, e ? *(const int *)(e + 0xc) : 0);
        /* the mesh's normals: |N| range, short ones, their mean, and the mean position (face spots, docs/lighting.md) */
        const V3 *nv = g->morphTarget->normals, *pv = g->morphTarget->verts;
        if (!nv || !m[i].numIndices)
            continue;
        float lmin = 1e30f, lmax = 0, s[3] = { 0, 0, 0 }, p[3] = { 0, 0, 0 };
        int shorts = 0, n = m[i].numIndices;
        for (int k = 0; k < n; k++) {
            const V3 *a = &nv[m[i].indices[k]], *b = &pv[m[i].indices[k]];
            float len = sqrtf(a->x * a->x + a->y * a->y + a->z * a->z);
            lmin = len < lmin ? len : lmin, lmax = len > lmax ? len : lmax, shorts += len < 0.5f;
            s[0] += a->x, s[1] += a->y, s[2] += a->z, p[0] += b->x, p[1] += b->y, p[2] += b->z;
        }
        p4_log("light geom %08x mesh %u normals |n| %d-%d short %d/%d mean %d %d %d at %d %d %d (/1000)\n", (unsigned)g, i,
               (int)(lmin * 1000), (int)(lmax * 1000), shorts, n, (int)(s[0] / n * 1000), (int)(s[1] / n * 1000),
               (int)(s[2] / n * 1000), (int)(p[0] / n * 1000), (int)(p[1] / n * 1000), (int)(p[2] / n * 1000));
        const char *name = tx ? (const char *)tx + 0x10 : "";
        if (p4_probe_light < 3 || !(strstr(name, "face") || strstr(name, "eye") || strstr(name, "mauth") || strstr(name, "hair")))
            continue;
        extern int p4_log_sync;
        int sync = p4_log_sync;
        p4_log_sync = 1; /* thousands of lines: the ring would drop them */
        for (int k = 0; k < n; k++) { /* 3: every vertex of the face, eye, mouth and hair meshes, once per index run */
            int v = m[i].indices[k], dup = 0;
            for (int q = 0; q < k && !dup; q++)
                dup = m[i].indices[q] == v;
            if (!dup)
                p4_log("light vert %08x %u %d p %d %d %d n %d %d %d\n", (unsigned)g, i, v, (int)(pv[v].x * 1000),
                       (int)(pv[v].y * 1000), (int)(pv[v].z * 1000), (int)(nv[v].x * 1000), (int)(nv[v].y * 1000),
                       (int)(nv[v].z * 1000));
        }
        p4_log_sync = sync;
    }
}
#endif
P4_HOT void *func_003be9f0(void *atomic)
{
    if (SKIPPING)
        return atomic;
#ifdef P4_HW_PROFILE /* p4_model_census lives in prof.h's hwdbg part: release builds have none */
    if (p4_model_census)
        drawn_note(atomic);
#endif
    prof_begin(PROF_ATOMIC);
    unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x100 the whole atomic render */
    void *r = atomic_render_body(atomic);
    P4_SUB_END(p4sk, 0x100);
    prof_end(PROF_ATOMIC);
    return r;
}

/* b268 RpMatFX environment map. The material's MatFX data (material + the plugin offset at 0x7646d0) holds two
   0x40-byte effect entries and the effect flags at +0x80; an env-map entry (+0x20 == 2) keeps the frame at +0,
   texture at +4, coefficient at +8 and the frame-buffer-alpha flag at +0xc (the game's accessors 0039a090-0039a400).
   PS2 GS dump (04/12 school route, the hero's clear umbrella): each env material's draw is followed at once by a
   context-2 pass over the same vertices with the env texture, ALPHA 0x68 with FIX 0x80 (Cs + Cd), no alpha test,
   depth GEQUAL and depth WRITE, vertex colour = the base pass's colour times about 0.1. The canopy itself fails its
   alpha test (RGB_ONLY, no depth), so this pass is what keeps the trees drawn later from painting over it.
   UVs come from the normals in view space (the env frame's space when it has one). */
int p4_matfx_env = 1;      /* 0: no env pass, as b267 */
int p4_matfx_env_skin = 1; /* a skinned atomic with an env map takes the CPU skin path, so the pass has its pose */
static unsigned matfx_env_atomics, matfx_env_draws, matfx_env_vertices, matfx_env_no_normals, matfx_env_ge_skin;
static unsigned matfx_env_skinned, matfx_env_skinned_lit; /* b359: env atomics that are skinned, and of them lit */
static const unsigned char *matfx_env_entry(const Material *material)
{
    if (!p4_matfx_env || !material || fp_owns_material(material))
        return 0;
    extern int iGpffffb5e0; /* RpMatFX's plugin offset in a material (0x7646d0) */
    const unsigned char *p = *(const unsigned char *const *)((const char *)material + iGpffffb5e0);
    if (!p)
        return 0;
    unsigned effects = *(const unsigned *)(p + 0x80);
    if (effects != 2 && effects != 3) /* env map, bump + env map */
        return 0;
    for (int i = 0; i < 2; i++) {
        const unsigned char *e = p + i * 0x40;
        if (*(const int *)(e + 0x20) == 2)
            return *(void *const *)(e + 4) ? e : 0;
    }
    return 0;
}
P4_HOT static int matfx_geometry_env(const Geometry *g)
{
    if (!p4_matfx_env)
        return 0;
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    for (unsigned i = 0; i < g->mesh->numMeshes; i++)
        if (matfx_env_entry(m[i].material))
            return 1;
    return 0;
}
/* Issue #50: RpMatFX UV transform (effects 5/6) or RpUVAnim material extension (D_0072483C, slot 0).
   Returns the live RwMatrix * when the material has UV animation/transform, else 0. */
int p4_uv_anim = 1; /* b832: 0 ignores RpMatFX/RpUVAnim UV transforms (b829: static lists kept), for the battle A/B */
static const Matrix *matfx_uv_matrix(const Material *material)
{
    if (!p4_uv_anim || !material || fp_owns_material(material))
        return 0;
    extern int iGpffffb5e0; /* RpMatFX plugin offset in RpMaterial */
    const unsigned char *p = *(const unsigned char *const *)((const char *)material + iGpffffb5e0);
    if (p) {
        unsigned effects = *(const unsigned *)(p + 0x80);
        if (effects == 5 || effects == 6) { /* rpMATFXEFFECTUVTRANSFORM, rpMATFXEFFECTDUALUVTRANSFORM */
            for (int i = 0; i < 2; i++) {
                const unsigned char *e = p + i * 0x40;
                if (*(const int *)(e + 0x20) == 5) {
                    const Matrix *m = *(const Matrix *const *)(e + 0);
                    if (m)
                        return m;
                }
            }
        }
    }
    extern int D_0072483C; /* _rpUVAnimMaterialExtOffset */
    if (D_0072483C > 0) {
        const Matrix *m = *(const Matrix *const *)((const char *)material + D_0072483C);
        if (m)
            return m;
    }
    return 0;
}
P4_HOT static int matfx_geometry_uv(const Geometry *g)
{
    if (!g || !g->mesh)
        return 0;
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    for (unsigned i = 0; i < g->mesh->numMeshes; i++)
        if (matfx_uv_matrix(m[i].material))
            return 1;
    return 0;
}
/* b848 p4_uv_list: every UV transform of the geometry is scale and offset only (the GE's TEXSCALE/TEXOFFSET) */
static int matfx_geometry_uv_flat(const Geometry *g)
{
    const Mesh *m = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    for (unsigned i = 0; i < g->mesh->numMeshes; i++)
        if (matfx_uv_is_rot(matfx_uv_matrix(m[i].material)))
            return 0;
    return 1;
}
static void matfx_env_log(const Material *material, const unsigned char *e)
{
    static const void *seen[8];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i] == material)
            return;
    if (n == 8)
        return;
    seen[n++] = material;
    void **texture = *(void ***)(e + 4);
    p4_log("matfx env material %08x colour %08x texture %08x raster %08x frame %08x coef %d/1000 fbalpha %d\n", (unsigned)material,
           material->colour, (unsigned)texture, texture ? (unsigned)*texture : 0, *(const unsigned *)e,
           (int)(*(const float *)(e + 8) * 1000), *(const int *)(e + 0xc));
}
/* b593 p4_matfx_env_vfpu 1: the loop below on the VFPU (three dot products, a reciprocal square root) with the colour
   computed once per run of equal prelight. Same formula, same vertices. PSP b590, tank battle: 21 env draws, 2,788
   vertices a frame, inside the tank's OT 0x109 atomics. Not on the GE as skin_env_ge does: PSP b591 (tested and
   removed): the camera's view matrix carries the view window's scale, so the rotation never has one length and the
   GE, which normalizes before the matrix, gives other coordinates (all 5,376 draws of a window refused).
   0: the scalar loop. Check 1 (profiling builds): both, the largest UV difference and colour differences logged. */
int p4_matfx_env_vfpu = 1;
#ifdef P4_HW_PROFILE
int p4_matfx_env_vfpu_check = 0;
#else
enum { p4_matfx_env_vfpu_check = 0 };
#endif
/* b633: the env pass of a geometry p4_light_char lights (no prelight): the PS2 draws it with the lit vertex colour (GS dump:
   both passes carry the same RGBAQ), times the coefficient. Set by atomic_draw around the pass; 0: white, as b632. */
static const SceneLight *env_light;
static unsigned matfx_env_lit_vertices;
/* b756 p4_matfx_env_lit_vfpu 1: a lit env pass takes the coordinates from matfx_env_fill_vfpu (b593's loop, checked on the
   PSP) and computes only the lit colour per vertex in the scalar loop's formula; the square root and the division per
   vertex leave the scalar loop. Same coordinates as the unlit VFPU path, same colours as the scalar loop. 0: the scalar
   loop for lit passes, as b755. */
int p4_matfx_env_lit_vfpu = 1;
static unsigned matfx_env_lit_fast;
static unsigned matfx_env_checked, matfx_env_colour_diffs;
static float matfx_env_max_diff;
static unsigned matfx_env_colour(unsigned prelit, int has, unsigned material_colour, float coef)
{
    unsigned base = modulate_colour(has ? double_colour(prelit) : 0xffffffff, material_colour), c = 0xff000000;
    for (int s = 0; s < 24; s += 8)
        c |= (unsigned)((base >> s & 0xff) * coef + 0.5f) << s;
    return c;
}
P4_HOT static void matfx_env_fill_vfpu(Vertex3D *v, const V3 *positions, const V3 *normals, const unsigned *prelit, int count,
                                       const float r[3][3], unsigned material_colour, float coef)
{
    const float half = 0.5f, tiny = 1e-20f;
    /* C000 C010 C020: the columns of r (one per env axis); S030 1/2; S031 keeps a zero normal from dividing by zero */
    __asm__ volatile(
        "lv.s S000, 0(%0)\n lv.s S001, 12(%0)\n lv.s S002, 24(%0)\n"
        "lv.s S010, 4(%0)\n lv.s S011, 16(%0)\n lv.s S012, 28(%0)\n"
        "lv.s S020, 8(%0)\n lv.s S021, 20(%0)\n lv.s S022, 32(%0)\n"
        "lv.s S030, 0(%1)\n lv.s S031, 0(%2)\n"
        : : "r"(r), "r"(&half), "r"(&tiny), "m"(*(const float (*)[3][3])r), "m"(half), "m"(tiny));
    unsigned last = prelit ? prelit[0] : 0, colour = matfx_env_colour(last, prelit != 0, material_colour, coef);
    for (int j = 0; j < count; j++) {
        if (prelit && prelit[j] != last)
            last = prelit[j], colour = matfx_env_colour(last, 1, material_colour, coef);
        __asm__ volatile(
            "lv.s S100, 0(%1)\n lv.s S101, 4(%1)\n lv.s S102, 8(%1)\n"
            "vdot.t S110, C000, C100\n vdot.t S111, C010, C100\n vdot.t S112, C020, C100\n"
            "vdot.t S120, C110, C110\n"
            "vadd.s S120, S120, S031\n"
            "vrsq.s S120, S120\n"
            "vmul.s S120, S120, S030\n"
            "vscl.p C110, C110, S120\n"
            "vadd.s S110, S110, S030\n vadd.s S111, S111, S030\n"
            "sv.s S110, 0(%0)\n sv.s S111, 4(%0)\n"
            : : "r"(&v[j]), "r"(&normals[j]) : "memory");
        v[j].colour = colour;
        const unsigned *p = (const unsigned *)&positions[j];
        unsigned *o = (unsigned *)&v[j].x;
        o[0] = p[0], o[1] = p[1], o[2] = p[2];
    }
}
static void matfx_env_pass(const Geometry *g, const V3 *positions, const V3 *normals, const Matrix *model)
{
    if (!normals) {
        matfx_env_no_normals++;
        return;
    }
    int count = g->numVertices, modulate = g->flags & 0x40;
    const MeshHeader *header = g->mesh;
    const Mesh *mesh = (const Mesh *)((const char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    int prim = (header->flags & MESH_PRIM_MASK) == MESH_TRISTRIP ? GU_TRIANGLE_STRIP : GU_TRIANGLES;
    const Matrix identity = { .right = { 1, 0, 0 }, .up = { 0, 1, 0 }, .at = { 0, 0, 1 } };
    const Matrix *m = model ? model : &identity;
    const V3 *mrow[3] = { &m->right, &m->up, &m->at };
    int ready = 0;
    for (unsigned i = 0; i < header->numMeshes; i++, mesh++) {
        const unsigned char *e = matfx_env_entry(mesh->material);
        if (!e || mesh->numIndices <= 0)
            continue;
        if (p4_probe_3d)
            matfx_env_log(mesh->material, e);
        if (vertex_used + count > MAX_VERTICES) {
            p4_log("TRACE vertex pool full\n");
            return;
        }
        /* rotation rows from object space to the env space: the camera's view, or the inverse of the env frame */
        const void *frame = *(void *const *)e;
        const Matrix *space = frame ? p4r_003e9700((void *)frame) : (const Matrix *)((char *)current_camera + CAMERA_VIEW);
        float r[3][3];
        for (int a = 0; a < 3; a++) {
            const V3 *row = mrow[a];
            if (frame) { /* orthonormal LTM: its inverse rotation is the transpose */
                r[a][0] = row->x * space->right.x + row->y * space->right.y + row->z * space->right.z;
                r[a][1] = row->x * space->up.x + row->y * space->up.y + row->z * space->up.z;
                r[a][2] = row->x * space->at.x + row->y * space->at.y + row->z * space->at.z;
            } else {
                r[a][0] = row->x * space->right.x + row->y * space->up.x + row->z * space->at.x;
                r[a][1] = row->x * space->right.y + row->y * space->up.y + row->z * space->at.y;
                r[a][2] = row->x * space->right.z + row->y * space->up.z + row->z * space->at.z;
            }
        }
        float coef = *(const float *)(e + 8);
        if (!(coef > 0))
            continue;
        if (coef > 1)
            coef = 1;
        unsigned material_colour = modulate ? mesh->material->colour | 0xff000000 : 0xffffffff;
        Vertex3D *v = vertex_pool + vertex_used;
        vertex_used += count;
        ShadeSetup lk;
        if (env_light) /* lit: the scalar loop below, colour per vertex */
            shade_setup(&lk, model, mesh->material, env_light);
        int lit_fast = env_light && p4_matfx_env_vfpu && p4_matfx_env_lit_vfpu;
        if (p4_matfx_env_vfpu && (!env_light || lit_fast))
            matfx_env_fill_vfpu(v, positions, normals, env_light ? 0 : g->preLit, count, r, material_colour, coef);
        for (int j = 0; lit_fast && j < count; j++) { /* b756: the scalar loop's colour, the coordinates from the VFPU */
            unsigned base = modulate_colour(shade_fast(0xff000000, &normals[j], &lk), material_colour), c = 0xff000000;
            for (int s = 0; s < 24; s += 8)
                c |= (unsigned)((base >> s & 0xff) * coef + 0.5f) << s;
            v[j].colour = c;
        }
        matfx_env_lit_fast += lit_fast ? count : 0;
        for (int j = 0; p4_matfx_env_vfpu_check && p4_matfx_env_vfpu && (!env_light || lit_fast) && j < count; j++) {
            const V3 *n = &normals[j];
            float q[3], l = 0;
            for (int a = 0; a < 3; a++)
                q[a] = n->x * r[0][a] + n->y * r[1][a] + n->z * r[2][a], l += q[a] * q[a];
            float k = l > 1e-12f ? 0.5f / sqrtf(l) : 0, du = fabsf(0.5f + q[0] * k - v[j].u), dv = fabsf(0.5f + q[1] * k - v[j].v);
            if (!(du <= matfx_env_max_diff)) matfx_env_max_diff = du;
            if (!(dv <= matfx_env_max_diff)) matfx_env_max_diff = dv;
            matfx_env_colour_diffs += !env_light && v[j].colour != matfx_env_colour(g->preLit ? g->preLit[j] : 0, g->preLit != 0, material_colour, coef);
            matfx_env_checked++;
        }
        for (int j = 0; j < count && (!p4_matfx_env_vfpu || (env_light && !lit_fast)); j++) {
            const V3 *n = &normals[j];
            float x = n->x * r[0][0] + n->y * r[1][0] + n->z * r[2][0];
            float y = n->x * r[0][1] + n->y * r[1][1] + n->z * r[2][1];
            float z = n->x * r[0][2] + n->y * r[1][2] + n->z * r[2][2];
            float l = x * x + y * y + z * z;
            float k = l > 1e-12f ? 0.5f / sqrtf(l) : 0;
            v[j].u = 0.5f + x * k;
            v[j].v = 0.5f + y * k;
            unsigned base = modulate_colour(env_light ? shade_fast(0xff000000, n, &lk) : g->preLit ? double_colour(g->preLit[j]) : 0xffffffff,
                                            material_colour);
            unsigned c = 0xff000000;
            for (int s = 0; s < 24; s += 8)
                c |= (unsigned)((base >> s & 0xff) * coef + 0.5f) << s;
            v[j].colour = c;
            v[j].x = positions[j].x;
            v[j].y = positions[j].y;
            v[j].z = positions[j].z;
        }
        matfx_env_lit_vertices += env_light ? count : 0;
        sceKernelDcacheWritebackRange(v, count * sizeof *v);
        sceKernelDcacheWritebackRange(mesh->indices, mesh->numIndices * 2);
        if (!ready) {
            begin_frame();
            mesh_state(model, 0);
            ready = 1;
        }
        st_enable(GU_ALPHA_TEST, 0);
        st_enable(GU_DEPTH_TEST, 1);
        st_depth_func(GU_GEQUAL);
        st_depth_mask(GU_FALSE); /* depth write on, as the PS2's ZBUF_2 */
        st_enable(GU_STENCIL_TEST, 0);
        st_pixel_mask(pixel_mask | 0xff000000); /* our alpha byte is the stencil: leave it */
        sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, 0xffffff, 0xffffff);
        gs.blend_known = 0;
        void **texture = *(void ***)(e + 4);
        bind_raster(*texture, GU_REPEAT);
        draw_site = DS_ENV;
        gu_draw(prim, VT_3D, mesh->numIndices, mesh->indices, v);
        draw_site = DS_OTHER;
        matfx_env_draws++;
        matfx_env_vertices += count;
    }
}

#include "env_list.h" /* b616 */
void p4_matfx_report(void)
{
    el_report();
    if (p4_light_world || p4_light_char) /* b633 */
        p4_log("light world %d char %d: world reads %u, none (old globals) %u, directionals over %d dropped %u\n", p4_light_world, p4_light_char,
               light_world_calls, light_world_none, SCENE_DIRS, light_world_dirs_dropped);
    light_world_calls = light_world_none = light_world_dirs_dropped = 0;
    if (matfx_env_atomics || matfx_env_no_normals || matfx_env_ge_skin)
        p4_log("matfx env %d atomics %u draws %u vertices %u no normals %u ge skin %u; on the GE %d: batches %u\n", p4_matfx_env, matfx_env_atomics,
               matfx_env_draws, matfx_env_vertices, matfx_env_no_normals, matfx_env_ge_skin, p4_matfx_env_ge, matfx_env_ge_draws);
    if (p4_matfx_env_vfpu_check && matfx_env_checked)
        p4_log("matfx env vfpu check: vertices %u, largest uv difference %d/1e6, colours differing %u\n", matfx_env_checked,
               (int)(matfx_env_max_diff * 1e6f), matfx_env_colour_diffs);
    matfx_env_checked = matfx_env_colour_diffs = 0, matfx_env_max_diff = 0;
    if (matfx_env_atomics || matfx_env_skinned)
        p4_log("matfx env skinned atomics %u (lit %u), lit env vertices %u (VFPU coordinates %u, p4_matfx_env_lit_vfpu %d), lit GE env batches %u (p4_matfx_env_ge_lit %d), from groups %u (p4_matfx_env_grp %d)\n",
               matfx_env_skinned, matfx_env_skinned_lit, matfx_env_lit_vertices, matfx_env_lit_fast, p4_matfx_env_lit_vfpu, matfx_env_ge_lit_draws, p4_matfx_env_ge_lit,
               matfx_env_ge_grp_draws, p4_matfx_env_grp);
    matfx_env_lit_vertices = matfx_env_lit_fast = 0;
    matfx_env_ge_draws = matfx_env_ge_lit_draws = matfx_env_ge_grp_draws = matfx_env_skinned = matfx_env_skinned_lit = 0;
    matfx_env_atomics = matfx_env_draws = matfx_env_vertices = matfx_env_no_normals = matfx_env_ge_skin = 0;
}

#include "fx_direct.h"
#include "fx_keys.h" /* b823 */

/* b511 diagnostic: geometries whose RenderWare bounding sphere does not hold all their vertices. The PS2 sends an
   atomic whose sphere is wholly inside the view to its non-clipping VU code, which drops triangles crossing the near
   plane; one whose sphere crosses a plane goes to the clipping code (vu1MicroMem.bin, 0x478-0x50d). A sphere that
   lies would explain the 4/17 cupboard: inside by its sphere, crossing the near plane by its vertices. Logged: the
   geometry once, and each 256th frame such an atomic is drawn with its sphere beyond the near plane and a vertex
   in front of it. */
static struct { const Geometry *g; float over; } *sphere_lie_seen; /* 64, heap since b623: .bss is full */
static unsigned sphere_lie_n, sphere_lie_hits;
static void sphere_lie_check(const Geometry *g, char *frame)
{
    if (!g || SKIN_OF_GEOMETRY(g) || !g->morphTarget || !g->morphTarget->verts || g->numVertices <= 0)
        return;
    if (!sphere_lie_seen && !(sphere_lie_seen = calloc(64, sizeof *sphere_lie_seen)))
        return;
    const float *s = g->morphTarget->sphere;
    int k = 0;
    for (; k < (int)sphere_lie_n; k++)
        if (sphere_lie_seen[k].g == g)
            break;
    if (k == (int)sphere_lie_n) {
        if (sphere_lie_n >= 64)
            return;
        float worst = 0;
        const V3 *v = g->morphTarget->verts;
        for (int i = 0; i < g->numVertices; i++) {
            float dx = v[i].x - s[0], dy = v[i].y - s[1], dz = v[i].z - s[2], d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d > worst)
                worst = d;
        }
        sphere_lie_seen[k].g = g, sphere_lie_seen[k].over = s[3] > 0 ? worst / s[3] : 99;
        sphere_lie_n++;
        if (sphere_lie_seen[k].over > 1.02f)
            p4_log("sphere lie: geometry %p v%d sphere %d %d %d r %d, farthest vertex %d%% of r\n", (const void *)g, g->numVertices,
                   (int)s[0], (int)s[1], (int)s[2], (int)s[3], (int)(sphere_lie_seen[k].over * 100));
        else if (sphere_lie_seen[k].over < 0.5f) /* b701: a sphere far larger than its vertices (radius in the millions) */
            p4_log("sphere loose: geometry %p v%d meshes %d flags %x sphere %d %d %d r bits %08x, farthest vertex %d/1000 of r (%d units)\n",
                   (const void *)g, g->numVertices, g->mesh ? (int)g->mesh->numMeshes : -1, g->flags, (int)s[0], (int)s[1], (int)s[2],
                   *(const unsigned *)&s[3], (int)(sphere_lie_seen[k].over * 1000), (int)(sphere_lie_seen[k].over * s[3]));
    }
    if (sphere_lie_seen[k].over <= 1.02f || !current_camera)
        return;
    const Matrix *m = p4r_003e9700(frame), *vw = (const Matrix *)((char *)current_camera + CAMERA_VIEW);
    float near = *(float *)((char *)current_camera + CAMERA_NEAR);
#define SL_Z(px, py, pz) ({ float wx = (px) * m->right.x + (py) * m->up.x + (pz) * m->at.x + m->pos.x,                                   wy = (px) * m->right.y + (py) * m->up.y + (pz) * m->at.y + m->pos.y,                                   wz = (px) * m->right.z + (py) * m->up.z + (pz) * m->at.z + m->pos.z;                             wx * vw->right.z + wy * vw->up.z + wz * vw->at.z + vw->pos.z; })
    float scale = sqrtf(m->right.x * m->right.x + m->right.y * m->right.y + m->right.z * m->right.z);
    float zc = SL_Z(s[0], s[1], s[2]);
    if (zc - s[3] * scale <= near)
        return; /* the sphere itself reaches the near plane: clipped on the PS2 too */
    const V3 *v = g->morphTarget->verts;
    float zmin = 1e30f;
    for (int i = 0; i < g->numVertices; i++) {
        float z = SL_Z(v[i].x, v[i].y, v[i].z);
        if (z < zmin)
            zmin = z;
    }
#undef SL_Z
    if (zmin < near && !(sphere_lie_hits++ & 255))
        p4_log("sphere lie drawn: geometry %p sphere beyond near (centre %d, r %d), nearest vertex %d, near %d\n", (const void *)g,
               (int)zc, (int)(s[3] * scale), (int)zmin, (int)near);
}
/* b703 p4_sphere_repair: a geometry whose bounding sphere is absurd gets a true radius. PSP b702, the Junes food court
   event (e164): the chairs (v478, 27 a frame) carry a radius of 7.7e9 and a 16-vertex prop (25 a frame) 1.4e9, against
   57 and 41 units of vertices; every other geometry of Heaven, Junes and the event is within 2x. A sphere that large is
   never inside the guard band, so every copy went through the CPU guard path, its static list was refused while
   recording ("static guard lists ... not ready") and RenderWare's body drew it each frame: ~26 + 5 ms a frame. The
   centre is kept (RenderWare sorts by it). Only one-target, unskinned geometries, so the morph target's vertices are
   what is drawn. The PS2 sends such an atomic to its clipping VU code, which costs it nothing; the picture is the same.
   Where it comes from (b707): the game's mdlDoubleAtomicEntryW (FUN_00477900) doubles the morph target's radius once
   for every atomic made from a model, and the geometry is shared: on the disc the chair (FIELD/RMD/M009_012.RMD) has
   radius 57.57, and 57.57 x 2^27 = 7.73e9 for 27 copies; the prop 41.9 x 2^25 = 1.4e9. Every model with one copy has
   twice its radius (the "499/1000" geometries of the b702 census), which is what the game means.
   2 (b707): a geometry whose radius is more than twice that (two doublings or more) gets 2 x its farthest vertex, as
   one copy has; checked once per geometry and radius (a table keyed by both), so 3..20 copies are caught too.
   1 (b703): only radii of 1e6 and more, set to 1 x the farthest vertex. 0: as b702. */
int p4_sphere_repair = 2; /* b710: 2 measured on b709 (event, Heaven, Junes, tank: same frames and pictures, 3 battle geometries repaired) */
enum { SPHERE_ABSURD = 1000000, SPHERE_SLOTS = 1024 }; /* units; the largest true sphere seen (sky domes) is ~20000 */
static unsigned sphere_repairs, sphere_atomic_marks, sphere_culled, sphere_checks;
int p4_sphere_cull = 0; /* b706: see atomic_render_body */
typedef struct { const Geometry *g; unsigned bits; } SphereSeen;
static SphereSeen *sphere_seen; /* heap: .bss is full */
/* b711 p4_sphere_double: the cause at its source. mdlSetupPreparedModel (FUN_00477ca0) runs mdlDoubleAtomicEntryW
   (FUN_00477900) over every atomic of a model it sets up: each morph target's radius x 2, interpolator flag 2 (the
   atomic takes its sphere again). The decomp has no other caller and nothing that halves it again; the geometry is
   shared by every copy of the model (RpClumpClone), so N copies leave 2^N x the disc's radius. One copy, 2x, is
   what the game means (a margin for the PS2's culling; skinned models move their vertices beyond the bind pose).
   0: the game's, every atomic doubles (b710 and before). 1: an unskinned one-target geometry is doubled once: the
   radius after our doubling is kept per geometry (table below), a later copy finding that very radius leaves it.
   A geometry freed and another made at the same address with a different radius is doubled again (its bits differ).
   2: as 1 for every geometry (skinned, morphs). Either way the table counts the game's doublings per geometry, so a
   repair (p4_sphere_repair) can say whether its geometry came through here ("sphere repair ... game x N"). */
int p4_sphere_double = 0;
enum { SPHERE_DBL_SLOTS = 2048, SPHERE_DBL_PROBE = 8 };
typedef struct { const Geometry *g; unsigned bits, count; } SphereDouble;
static SphereDouble *sphere_dbl; /* heap (24 KB): .bss is full */
static unsigned sphere_dbl_calls, sphere_dbl_done, sphere_dbl_kept, sphere_dbl_evicted, sphere_dbl_nomem;
static SphereDouble *sphere_dbl_find(const Geometry *g, int make)
{
    if (!sphere_dbl && (!make || !(sphere_dbl = calloc(SPHERE_DBL_SLOTS, sizeof *sphere_dbl)))) {
        sphere_dbl_nomem += make;
        return 0;
    }
    unsigned h = ((unsigned)g >> 4) * 2654435761u >> 21;
    SphereDouble *empty = 0;
    for (int i = 0; i < SPHERE_DBL_PROBE; i++) {
        SphereDouble *e = &sphere_dbl[(h + i) & (SPHERE_DBL_SLOTS - 1)];
        if (e->g == g)
            return e;
        if (!e->g && !empty)
            empty = e;
    }
    if (!make)
        return 0;
    if (!empty) /* full run: the home slot goes; its geometry, if doubled again, is doubled once more (game behaviour) */
        empty = &sphere_dbl[h & (SPHERE_DBL_SLOTS - 1)], sphere_dbl_evicted++;
    empty->g = g, empty->bits = 0, empty->count = 0;
    return empty;
}
/* b714 diagnostic (b711 crashed under memory pressure, b712 without the table and b713 with an unused block of the
   same size did not): is the table freed or written by someone else? Logged once each. */
extern void *p4_arena_watch;
extern unsigned p4_arena_watch_ra, p4_arena_watch_hits;
static unsigned sphere_dbl_bad_logged, sphere_dbl_free_logged;
static void sphere_dbl_check(const char *when)
{
    if (!sphere_dbl)
        return;
    p4_arena_watch = sphere_dbl;
    if (p4_arena_watch_hits && !sphere_dbl_free_logged++)
        p4_log("TRACE sphere table %p FREED by someone (ra %08x, seen at %s)\n", (void *)sphere_dbl, p4_arena_watch_ra, when);
    const ArenaBlock *b = (const ArenaBlock *)((const char *)sphere_dbl - 16);
    unsigned bad = 0, first = 0, value = 0;
    for (int i = 0; i < SPHERE_DBL_SLOTS; i++) {
        unsigned v = (unsigned)sphere_dbl[i].g;
        if (v && ((v & 3) || v < 0x08800000u || v >= 0x0c000000u)) /* 64 MB mode: RAM up to 0x0c000000 */
            if (!bad++)
                first = i, value = v;
    }
    if ((bad || (b->size & AB_FREE)) && sphere_dbl_bad_logged < 4) {
        sphere_dbl_bad_logged++;
        p4_log("TRACE sphere table %p at %s: block size %x%s, %u foreign entries (first slot %u: %08x %08x %08x)\n", (void *)sphere_dbl, when,
               b->size, b->size & AB_FREE ? " FREE" : "", bad, first, value, sphere_dbl[first].bits, sphere_dbl[first].count);
    }
}
void *mdlDoubleAtomicEntryW(void *atomic, void *context)
{
    (void)context;
    Geometry *g = *(Geometry **)((char *)atomic + ATOMIC_GEOMETRY);
    if (g && g->numMorphTargets > 0) {
        sphere_dbl_calls++;
        float *r0 = &g->morphTarget[0].sphere[3];
        /* b715: the table only when this switch is on. b711 (table kept in mode 0 too, for the repair's "game xN")
           crashed under memory pressure (pressure.sh, field 63, main camera's endUpdate 0x0f000000) 3 times of 3;
           b712 (no table in mode 0), b713 (an unused block of the same size) and b714 (the table, watched: never
           freed, never written by another) did not: a layout-sensitive fault elsewhere, see docs/sphere_repair.md. */
        SphereDouble *e = p4_sphere_double ? sphere_dbl_find(g, 1) : 0;
        int same = e && e->bits == *(const unsigned *)r0; /* the radius we left after the last doubling */
        int once = p4_sphere_double >= 2 || (p4_sphere_double == 1 && g->numMorphTargets == 1 && !SKIN_OF_GEOMETRY(g));
        if (once && same && e->count)
            sphere_dbl_kept++;
        else {
            for (int k = 0; k < g->numMorphTargets; k++)
                g->morphTarget[k].sphere[3] *= 2.0f;
            sphere_dbl_done++;
            if (e)
                e->count = same ? e->count + 1 : 1;
        }
        if (e)
            e->bits = *(const unsigned *)r0;
    }
    *(unsigned *)((char *)atomic + 0x4c) |= 2; /* rpINTERPOLATORDIRTYSPHERE, as the game */
    return atomic;
}
static unsigned sphere_repairs_model, sphere_repairs_other; /* b711: repaired geometries the game doubled / did not */
static void sphere_repair(Geometry *g)
{
    float *s = g->morphTarget->sphere;
    if (g->numMorphTargets != 1 || SKIN_OF_GEOMETRY(g) || g->numVertices <= 0)
        return;
    unsigned bits = *(const unsigned *)&s[3];
    SphereSeen *seen = 0;
    if (p4_sphere_repair >= 2) {
        if (!sphere_seen && !(sphere_seen = calloc(SPHERE_SLOTS, sizeof *sphere_seen)))
            return;
        seen = &sphere_seen[((unsigned)g >> 4) * 2654435761u >> 22];
        if (seen->g == g && seen->bits == bits)
            return;
    }
    sphere_checks++;
    const V3 *v = g->morphTarget->verts;
    float worst = 0;
    for (int i = 0; i < g->numVertices; i++) {
        float dx = v[i].x - s[0], dy = v[i].y - s[1], dz = v[i].z - s[2], d = dx * dx + dy * dy + dz * dz;
        if (d > worst)
            worst = d;
    }
    float far = sqrtf(worst) * 1.001f + 1e-3f;
    float want = p4_sphere_repair >= 2 ? 2 * far : far;
    int repair = p4_sphere_repair >= 2 ? !(s[3] <= 2.02f * want) : !(s[3] < (float)SPHERE_ABSURD);
    if (repair && want < (float)SPHERE_ABSURD) {
        /* b711: was it the game's doubling? The count is of doublings since the radius was last set by someone else
           (a repair resets it). "not a model": no mdlDoubleAtomicEntryW for it, its radius was set by its owner
           (eff_after.c writes 1e9 to its trail geometry every update; rings and wind rewrite their vertices): the
           candidates for a wrong repair, logged every time (32 at most) */
        const SphereDouble *e = sphere_dbl_find(g, 0);
        unsigned doubled = e && e->bits == bits ? e->count : 0;
        static unsigned other_logged;
        if (doubled)
            sphere_repairs_model++;
        else
            sphere_repairs_other++;
        if (sphere_repairs++ < 16 || (!doubled && other_logged < 32))
            other_logged += !doubled,
            p4_log("sphere repair %d: geometry %p v%d centre %d %d %d radius bits %08x (%d) -> %d, %s x%u, ratio %d/10\n", p4_sphere_repair, (void *)g,
                   g->numVertices, (int)s[0], (int)s[1], (int)s[2], bits, s[3] < 2e9f ? (int)s[3] : -1, (int)want,
                   doubled ? "game" : !sphere_dbl ? "untracked (p4_sphere_double 0)" : e ? "not since set" : "not a model", doubled, s[3] < 2e9f ? (int)(s[3] * 10 / far) : -1);
        s[3] = want;
        p4_sphere_gen++; /* b847: world entries test their geometry's sphere again */
    }
    if (seen)
        seen->g = g, seen->bits = *(const unsigned *)&s[3];
}
#ifdef P4_HW_PROFILE
int p4_shadow_draw_off = 0; /* b545 diagnostic: sheared character shadows (mdlUpdateDrawState) not drawn at all */
#else
#define p4_shadow_draw_off 0
#endif
/* 2026-11-30 census (docs/dissidia_012_render.md, GE MORPHWEIGHT): every 3D path (atomic_draw, static lists) takes
   morph target 0 only. Atomics drawn here whose geometry has more targets, and how many of them RW's interpolator
   (RpAtomic +0x4c: flags, start and end target s16, time, recipTime, position) has away from target 0; the first few
   are logged. */
static unsigned morph_drawn, morph_moving, morph_logged;
static void morph_census(const void *atomic, const Geometry *g)
{
    const char *a = atomic;
    short start = *(const short *)(a + 0x50), end = *(const short *)(a + 0x52);
    float time = *(const float *)(a + 0x54);
    int moving = start != 0 || (end != 0 && time != 0);
    morph_drawn++, morph_moving += moving;
    if (moving && morph_logged < 16) {
        morph_logged++;
        p4_log("morph atomic %p geometry %p v%d targets %d start %d end %d time %d/1000\n", atomic, (const void *)g, g->numVertices,
               g->numMorphTargets, start, end, (int)(time * 1000));
    }
}
#include "cov_census.h" /* b761 p4_cov_census: what still takes this body, and where it goes */
/* 1: a prelight of zeroes: the PS2's light replaces it. A character's yes is kept for 32 frames (b904): it takes reading every
   vertex colour, and battle 578 did that each frame for one of 1,773 vertices */
static int prelit_black(const Geometry *g)
{
    static struct { const Geometry *g; const unsigned *pre; unsigned until; } seen[8];
    int k = ((unsigned)g >> 4) * 2654435761u >> 29, keep = !g->locked && SKIN_OF_GEOMETRY(g) != 0;
    if (keep && seen[k].g == g && seen[k].pre == g->preLit && (int)(seen[k].until - cache_frame) > 0)
        return 1;
    for (int i = 0; i < g->numVertices; i++)
        if (g->preLit[i] & 0xffffff)
            return 0;
    if (keep)
        seen[k].g = g, seen[k].pre = g->preLit, seen[k].until = cache_frame + 32;
    return 1;
}
/* b889 list_audit.h: the body as one timed unit; the skin lists' answer is read from their counters, so skin.h's
   text (the skin cache's key) stays as it is */
static void la_report_now(void) { la_report(); li_report(); }
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
/* b892: a prelight of zeroes, as the body tests it, and one alpha: then the material can stand for the vertex colour (a slim
   geometry's alphas are not known: only the first is asked) */
static int li_black(const Geometry *g)
{
    const GeoSlim *s = gs_slim(g);
    if (s)
        return (s->flags & GSF_BLACK) != 0;
    for (int i = 0; g->preLit && i < g->numVertices; i++)
        if (g->preLit[i] & 0xffffff || g->preLit[i] != g->preLit[0])
            return 0;
    return 1;
}
static void *atomic_render_timed(void *atomic);
static void *atomic_render_inner(void *atomic)
{
    if (!p4_list_audit && !p4_light_audit)
        return atomic_render_timed(atomic);
    Geometry *g = *(Geometry **)((char *)atomic + ATOMIC_GEOMETRY);
    char *frame = *(char **)((char *)atomic + ATOMIC_FRAME);
    int skinned = g && SKIN_OF_GEOMETRY(g) != 0;
    unsigned hits = sk_hits, recs = sk_records, key = sk_misses[0], twice = sk_misses[1], retry = sk_misses[2];
    unsigned refused = sk_refused[0] + sk_refused[1] + sk_refused[2] + sk_refused[3], cpu = skin_cpu_verts;
    sp_why = 97; /* ptanks, effects, capsule shadows: no list path asked */
    LA_OPEN(la, shadow_shear_m ? LU_SHADOW : rtt_target ? LU_RTT : LU_BODY, atomic, g, frame ? p4r_003e9700(frame) : 0, 0);
    void *r = atomic_render_timed(atomic);
    if (skinned && li && sk_hits != hits)
        LI(li_list(li->lit, g->mesh->numMeshes));
    if (skinned && la.on) {
        LA(LC_SKIN, sk_hits != hits ? LW_HIT : skin_cpu_verts != cpu ? LW_CPU : sk_misses[1] != twice ? LW_TWICE : sk_misses[2] != retry ? LW_P_CHURN :
                    sk_misses[0] != key ? LW_KEY : sk_records != recs ? LW_NEW : LW_REFUSED);
        LA_RES(sk_records != recs ? LR_RECORDED : sk_refused[0] + sk_refused[1] + sk_refused[2] + sk_refused[3] != refused ? LR_KEEP : LR_NONE);
    }
    LA_CLOSE(la);
    return r;
}
#else
#define atomic_render_timed atomic_render_inner
#endif
static void *atomic_render_timed(void *atomic)
{
    if (!list_room_id(LK_3D, atomic, *(void **)((char *)atomic + ATOMIC_GEOMETRY), 0)) /* b325: the frame list is nearly full */
        return atomic;
    if ((p4_probe_flags & 16) && rtt_target) /* b327 diagnostic: nothing 3D drawn into camera textures */
        return atomic;
    if ((p4_probe_flags & 64 || !p4_shadow_props) && rtt_target && !SKIN_OF_GEOMETRY(*(Geometry **)((char *)atomic + ATOMIC_GEOMETRY))) /* b333 diagnostic; b403 p4_shadow_props 0 */
        return atomic;
    Geometry *g = *(Geometry **)((char *)atomic + ATOMIC_GEOMETRY);
    char *frame = *(char **)((char *)atomic + ATOMIC_FRAME);
    char *tank = PTANK_OF_ATOMIC(atomic);
    cull_atomic_flags = g ? (int)(g->flags & 0xffff) : -1;
    cull_atomic_field = 0; /* b818: static_pack_try tells */
    ib_before(g); /* b254: a batch of other atomics is drawn first, so the order holds */
    rtt_atomics += rtt_target != 0;
    if (rtt_target && p4_rtt_census && g && (rtt_census || (rtt_census = calloc(RTT_CENSUS, sizeof *rtt_census)))) /* b401: what the game draws into camera textures (the field shadow camera) */
        for (int i = 0; i < RTT_CENSUS; i++)
            if (!rtt_census[i].g || rtt_census[i].g == g) {
                rtt_census[i].g = g, rtt_census[i].calls++, rtt_census[i].verts = g->numVertices;
                rtt_census[i].skinned = SKIN_OF_GEOMETRY(g) != 0, rtt_census[i].w = rtt_target->w, rtt_census[i].h = rtt_target->h;
                break;
            }
    if (tank && frame && current_camera) {
        draw_ptank(atomic, tank, g, frame);
        return atomic;
    }
    if (!g || !frame || !current_camera || (g->flags & GEOMETRY_NATIVE) || !g->mesh || !g->numVertices || !g->morphTarget || !g->morphTarget->verts) {
        atomics_skipped++;
        return atomic;
    }
    if (g->numMorphTargets > 1)
        morph_census(atomic, g);
    /* b816 p4_rw_slim (rw_slim.h): a slim geometry has no RenderWare arrays to draw from. Only the static pack (sl_try,
       below) draws it as it is; a camera texture, a shadow or an effect path gets the arrays back first. */
    GeoSlim *slim = gs_n ? gs_find(g) : 0;
    if (slim && slim->state == GS_LOST)
        return atomic;
    if (slim && slim->state != GS_SLIM)
        slim = 0;
    if (slim && (shadow_shear_m || rtt_target || tank || (p4_fx_direct && fx_marked(atomic))) && gs_restore(slim, 0))
        slim = 0;
    /* p4_fx_direct: effect geometry rebuilt every frame takes its own path (fx_direct.h) */
    if (p4_fx_direct && !shadow_shear_m && fx_marked(atomic)) {
        unsigned p4s2 = P4_SUB_BEGIN(); /* b829: 0x110 an effect atomic's own path */
        int p4fx = fx_draw(atomic, g, frame);
        P4_SUB_END(p4s2, 0x110);
        if (p4fx) {
            atomics_drawn++;
            return CC_PATH(CP_FX), atomic;
        }
        fx_fallback++;
    }
    if (shadow_shear_m && p4_shadow_draw_off) /* b545 diagnostic: no character shadows at all (the most they cost) */
        return atomic;
    if (p4_shadow_capsule && shadow_shear_m && capsule_shadow(atomic, g, frame))
        return CC_PATH(CP_OTHER), atomic;
    if ((p4_probe_flags & 1) || (unsigned)g == p4_probe_geometry || (unsigned)g == p4_probe_geometry2 ||
        (unsigned)g == p4_probe_geometry3 || (unsigned)g == p4_probe_geometry4) {
        if (probe_select_frame != cache_frame || probe_last_geometry != p4_probe_geometry) {
            probe_select_frame = cache_frame;
            probe_last_geometry = p4_probe_geometry;
            probe_instance = 0;
        }
        probe_selected++;
        unsigned instance = probe_instance++;
        if ((p4_probe_flags & 1) || p4_probe_keep_every <= 0 || instance % p4_probe_keep_every) {
            probe_hidden++;
            return atomic;
        }
    }
    if ((p4_probe_flags & 0x10) && p4_probe_keep_every > 1) { /* every atomic, not one geometry: 2 keeps half */
        static unsigned thin_frame, thin_count;
        if (thin_frame != cache_frame)
            thin_frame = cache_frame, thin_count = 0;
        if (thin_count++ % p4_probe_keep_every) {
            probe_hidden++;
            return atomic;
        }
    }
    /* b362 diagnostic: 128 hides the skinned atomics (characters), 256 the others (scenery, props); logic and
       animation go on, only the draw is left out: the GE share of each (b360 PSP: half of everything 67 -> 50 ms) */
    if ((p4_probe_flags & (128 | 256)) && (p4_probe_flags & (SKIN_OF_GEOMETRY(g) ? 128 : 256))) {
        probe_hidden++;
        return atomic;
    }
    atomics_drawn++;
    if (p4_sphere_repair >= 2 || (p4_sphere_repair && !(g->morphTarget->sphere[3] < (float)SPHERE_ABSURD))) /* b703, b707 */
        sphere_repair(g);
    /* b704: the atomic keeps its own copy of the sphere (RpAtomic +0x1c centre, +0x28 radius) and its world sphere
       (+0x2c), the ones RpAtomicGetWorldBoundingSphere (func_003bfae0) hands the visibility test; the copy is taken
       from the geometry again only when interpolator flag 2 (+0x4c, rpINTERPOLATORDIRTYSPHERE) is set. b703 PSP:
       with the geometry repaired the atomics still held 7.7e9, so the 11 chairs behind the camera's sides were drawn
       (2 x 845 vertices each through their static lists). Mark it dirty (and its world sphere, private flag 1). */
    if (p4_sphere_repair && g->numMorphTargets == 1 && !SKIN_OF_GEOMETRY(g) && /* b707: any copy larger than its geometry's */
        !(*(const float *)((const char *)atomic + 0x28) <= g->morphTarget->sphere[3] * 1.01f)) {
        *(unsigned *)((char *)atomic + 0x4c) |= 2;
        ((unsigned char *)atomic)[3] |= 1;
        sphere_atomic_marks++;
    }
    sphere_lie_check(g, frame); /* b511 diagnostic */
    if (rtt_target && (rtt_atomics & 255) <= 2) { /* b328: where a camera-texture atomic lands (clip x y w), its depth state */
        const Matrix *m = p4r_003e9700(frame);
        Mat4 vp;
        guard_matrix(vp, 0);
        float c[4];
        for (int k = 0; k < 4; k++)
            c[k] = m->pos.x * vp[0][k] + m->pos.y * vp[1][k] + m->pos.z * vp[2][k] + vp[3][k];
        p4_log("rtt atomic v%d skin%d clip %d %d w %d /1000 near %d far %d ztest %d zwrite %d test %x target %dx%d\n", g->numVertices,
               SKIN_OF_GEOMETRY(g) != 0, (int)(c[0] / c[3] * 1000), (int)(c[1] / c[3] * 1000), (int)(c[3] * 1000),
               (int)(*(float *)((char *)current_camera + CAMERA_NEAR) * 1000), (int)(*(float *)((char *)current_camera + CAMERA_FAR) * 1000),
               render_state[RS_ZTEST], render_state[RS_ZWRITE], sky_state[3], target_w, target_h);
    }
    if (trace_atomics > 0) {
        const Matrix *m = p4r_003e9700(frame);
        const Skin *sk = SKIN_OF_GEOMETRY(g);
        const Hierarchy *hi = HIERARCHY_OF_ATOMIC(atomic);
        p4_log("TRACE atom v%d f%x m%d morph%d skin%d/%d w%d hier%d/%x pos %d %d %d cb %x\n", g->numVertices, g->flags, g->mesh->numMeshes, g->numMorphTargets,
               sk ? sk->numBones : -1, sk ? sk->numBoneIds : -1, sk ? sk->maxWeights : -1, hi ? hi->numNodes : -1, hi ? hi->flags : 0, (int)m->pos.x, (int)m->pos.y, (int)m->pos.z, *(unsigned *)((char *)atomic + 0x48));
        trace_atomics--;
    }
    const V3 *normals = 0;
    /* shortcut: fill missing lighting on zero-prelit meshes; match other dynamic pipelines before changing their baked colours. */
    if ((g->flags & 0x20) && (g->preLit || (slim && slim->flags & GSF_PRELIT)) && g->morphTarget->normals) {
        prof_begin(PROF_ABLACK);
        int black = slim ? (slim->flags & GSF_BLACK) != 0 : prelit_black(g); /* b816: answered when it went slim */
        if (black || p4_light_prelit) normals = g->morphTarget->normals;
        prof_end(PROF_ABLACK);
    }
    /* Lit, untextured, no prelight (the limousine floor, f73): shown at full material colour it was a bright cyan
       panel. Textured unprelit meshes (characters, f77) stay as they are until their own pipeline is matched. */
    if (p4_light_unprelit && (g->flags & 0x2c) == 0x20 && g->morphTarget->normals)
        normals = g->morphTarget->normals;
    if (p4_light_char && (g->flags & 0x2c) == 0x24 && g->morphTarget->normals)
        normals = g->morphTarget->normals;
#ifdef P4_HW_PROFILE
    if (p4_probe_light)
        probe_light(g, normals);
#endif
    if (p4_probe_flags & 8)
        normals = 0;
    CC_LIT(normals != 0);
    if (!shadow_shear_m)
        LI_DRAW(g, normals != 0);
    prof_begin(PROF_ALTM);
    const Matrix *model = p4r_003e9700(frame); /* RwFrameGetLTM: the matrix in the frame is out of date after a move */
    static Matrix sheared __attribute__((aligned(16)));
    if (shadow_shear_m) { /* b186: a shadow drawn from the body's frame */
        multiply(&sheared, model, shadow_shear_m);
        model = &sheared;
    }
    prof_end(PROF_ALTM);
    /* b706 p4_sphere_cull: an unskinned one-target atomic whose (true) sphere is wholly off the screen is not drawn.
       Some callers hand atomics here without RenderWare's visibility test: b704 PSP, the food court event (e164),
       317 of 812 3D draws (33k of 119k triangles) wholly off the screen, 14 of them chairs. The PS2's clipping VU code
       drops such triangles one by one. Not for sheared shadows (the matrix is not the atomic's), parallel cameras or
       spheres still absurd. 0: off (default until measured). */
    if (p4_sphere_cull && !shadow_shear_m && !SKIN_OF_GEOMETRY(g) && g->numMorphTargets == 1 && g->morphTarget->sphere[3] > 0 &&
        g->morphTarget->sphere[3] < (float)SPHERE_ABSURD && *(const int *)((const char *)current_camera + CAMERA_PROJECTION) != 2 &&
        guard_sphere_offscreen(model, g->morphTarget->sphere, *(const float *)((const char *)current_camera + CAMERA_NEAR))) {
        sphere_culled++;
        return CC_PATH(CP_CULL), atomic;
    }
    if (p4_tex_census) /* b394 */
        tex_census_atomic(g, model);
    /* b268: an env-mapped atomic needs its second pass right after it, so it skips the batched and prepared paths */
    prof_begin(PROF_AENV); /* b280: sections for the static atomic's way to its list (aenv aib afp asl) */
    unsigned p4s3 = P4_SUB_BEGIN(); /* b829: 0x114 the env test and light */
    int env = !shadow_shear_m && matfx_geometry_env(g);
    cutin_fits = 0;
    if (p4_cutin_queue && !shadow_shear_m) /* issue #67: the cut-in panels take the material draw (cutin_fit.h) */
        cutin_prepare(g, model);
    int uv_anim = !shadow_shear_m && (matfx_geometry_uv(g) || cutin_fits);
    static SceneLight env_light_now;
    env_light = 0;
    if (env && normals && !g->preLit && p4_light_char) /* b633: its env pass takes the lit colour */
        env_light_now = scene_lights(), env_light = &env_light_now;
    P4_SUB_END(p4s3, 0x114);
    prof_end(PROF_AENV);
    sp_why = env ? 30 : 98; /* b554 p4_world_prof: where the body went (98: past the env test, no list path taken) */
    matfx_env_atomics += env;
    if (slim) { /* b816: the pack, or the arrays back */
        if (!env && !uv_anim) {
            if (ib.count)
                ib_flush();
            prof_begin(PROF_ASL);
            int taken = sl_try_census(atomic, g, model, normals);
            prof_end(PROF_ASL);
            if (taken)
                return CC_PATH(sp_why >= 40 && sp_why <= 63 ? CP_PACK : CP_LIST), atomic;
        }
        if (!gs_restore(slim, 0))
            return atomic;
    }
    if (!env && uv_anim && p4_uv_list && !cutin_fits && !SKIN_OF_GEOMETRY(g) && matfx_geometry_uv_flat(g)) {
        /* b848 p4_uv_list (mesh.h): a prepared list whose UV words are written each frame; no batch, memo or stand-in */
        if (ib.count)
            ib_flush();
        prof_begin(PROF_ASL);
        sl_uv_on = 1, sl_uv_n = 0;
        int taken = sl_try_census(atomic, g, model, normals);
        sl_uv_on = 0;
        prof_end(PROF_ASL);
        if (taken)
            return CC_PATH(CP_LIST), atomic;
    }
    if (!env && !uv_anim) { /* b254 far_lod.h: repeated small scenery in one draw; far static scenery as one untextured mesh */
        int skinned = SKIN_OF_GEOMETRY(g) != 0;
        prof_begin(PROF_AIB);
        p4s3 = P4_SUB_BEGIN(); /* b829: 0x112 instance batch, memo and far proxy tries */
        int taken = !p4_inst_call && ib_take(g, model, normals, skinned); /* b281: instances take the memo instead */
        if (!taken && ib.count)
            ib_flush();
        prof_end(PROF_AIB);
        if (taken) {
            P4_SUB_END(p4s3, 0x112);
            sp_why = 31;
            CC_PATH(CP_IB);
            return atomic;
        }
        if (!skinned && sl_memo_try(g, model, normals)) {
            P4_SUB_END(p4s3, 0x112);
            sp_why = 32;
            CC_PATH(CP_MEMO);
            return atomic;
        }
        prof_begin(PROF_AFP);
        taken = fp_try(atomic, g, model, normals, skinned);
        P4_SUB_END(p4s3, 0x112);
        prof_end(PROF_AFP);
        if (taken) {
            sp_why = 33;
            CC_PATH(CP_FP);
            return atomic;
        }
        prof_begin(PROF_ASL);
        p4s3 = P4_SUB_BEGIN(); /* b829: 0x111 the prepared list */
        taken = !skinned && sl_try_census(atomic, g, model, normals); /* b258: one CALL to a prepared list; b740 census */
        P4_SUB_END(p4s3, 0x111);
        prof_end(PROF_ASL);
        if (taken)
            return CC_PATH(sp_why >= 40 && sp_why <= 63 ? CP_PACK : CP_LIST), atomic;
    }
    if (env && !uv_anim && p4_env_list & 1 && !SKIN_OF_GEOMETRY(g)) { /* b616 env_list.h: the base draw from a list, the env pass right after it */
        if (ib.count)
            ib_flush();
        int locked = g->locked;
        sl_env_base = 1;
        prof_begin(PROF_ASL);
        p4s3 = P4_SUB_BEGIN(); /* b829: 0x113 the env base list and its env pass */
        int taken = sl_try_census(atomic, g, model, normals);
        prof_end(PROF_ASL);
        sl_env_base = 0;
        if (!taken)
            P4_SUB_END(p4s3, 0x113);
        if (taken) {
            CC_PATH(CP_ENVLIST);
            el_base++;
            prof_begin(PROF_ENVP);
            LA_OPEN(la, LU_ENV, atomic, g, model, normals != 0);
            if (!el_try(g, g->morphTarget->normals, model, locked))
                matfx_env_pass(g, g->morphTarget->verts, g->morphTarget->normals, model);
            LA_CLOSE(la);
            P4_SUB_END(p4s3, 0x113);
            prof_end(PROF_ENVP);
            return atomic;
        }
    }
    /* the cover ranking is a diagnostic (b121 Heaven: 0.42 Mcycles a frame): only for the experiments that print it */
    int cover_on = p4_cover_stats || p4_exp_ge_time || p4_probe_census;
    prof_begin(PROF_ACOVER);
    float cover = cover_on ? atomic_cover(g, model) : 0;
    prof_end(PROF_ACOVER);
    unsigned calls_before = mesh_draw_calls, verts_before = mesh_draw_vertices;
    unsigned work_before[8] = { work_idx, work_uniq, work_wslots, work_batches, work_wreal, work_wslotv, work_rigid, work_tris };
    ge_work_on = cover_on;
    int timed = ge_time_begin();
    unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x101 past the list paths (GE skin, CPU skin, plain mesh) */
    void *r = atomic_draw(atomic, g, frame, model, normals, env);
    P4_SUB_END(p4sk, 0x101);
    unsigned ge_us = ge_time_end(timed, GT_ATOMIC);
    ge_work_on = 0;
    prof_begin(PROF_ACOVER);
    unsigned work[8] = { work_idx - work_before[0], work_uniq - work_before[1], work_wslots - work_before[2], work_batches - work_before[3],
                         work_wreal - work_before[4], work_wslotv - work_before[5], work_rigid - work_before[6], work_tris - work_before[7] };
    if (cover_on)
        cover_note(g, cover, mesh_draw_calls - calls_before, mesh_draw_vertices - verts_before, ge_us, work);
    prof_end(PROF_ACOVER);
    return r;
}

static void *atomic_draw(void *atomic, Geometry *g, char *frame, const Matrix *model, const V3 *normals, int env)
{
    const V3 *positions = g->morphTarget->verts;
    const V3 *env_normals = g->morphTarget->normals;
    churn_atomic_g = g, churn_atomic_locked = g->locked, churn_atomic_skinned = 0;
    const Skin *skin = SKIN_OF_GEOMETRY(g);
    const Hierarchy *hierarchy = HIERARCHY_OF_ATOMIC(atomic);
    MB_NEED(hierarchy); /* b840 */
    if (skin && skin->skinToBone && hierarchy && hierarchy->matrices && !(hierarchy->flags & HIERARCHY_NO_MATRICES)) {
        /* b359: the env pass on the GE; b635: lit characters too (p4_matfx_env_ge_lit, the lit stream's normals serve both) */
        int env_ge = env && p4_matfx_env_ge && (!normals || p4_matfx_env_ge_lit) && g->morphTarget->normals;
        matfx_env_skinned += env != 0, matfx_env_skinned_lit += env && normals;
        skin_why_now = !p4_ge_skin ? CW_GE_OFF : CW_ENV; /* b565: why the CPU skins it, if it does */
        if (p4_ge_skin && (!normals || g->morphTarget->normals) && !(env && p4_matfx_env_skin && !env_ge) && p4_probe_bind_pose != 2) {
            prof_begin(PROF_GESKIN);
            draw_site = DS_SKIN;
            unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x102 GE skinning */
            int done = draw_skinned_ge(g, skin, hierarchy, model, normals != 0, g->flags & 0x40, env_ge);
            P4_SUB_END(p4sk, 0x102);
            draw_site = DS_OTHER;
            prof_end(PROF_GESKIN);
            if (done) {
                CC_PATH(CP_GESKIN);
                skinned_drawn++;
                matfx_env_ge_skin += env && !env_ge; /* the posed vertices stay on the GE: no env pass (b359: unless env_ge) */
                return atomic;
            }
        }
        const V3 *skinned = p4_probe_bind_pose == 2 ? 0 : skin_vertices(g, skin, hierarchy, 0);
        if (skinned) {
            skin_cpu_why[skin_why_now]++, skin_cpu_verts += g->numVertices;
            CC_PATH(CP_CPUSKIN);
            positions = skinned;
            churn_atomic_skinned = 1;
            if (normals) normals = skin_vertices(g, skin, hierarchy, 1);
            env_normals = normals ? normals : env && env_normals ? skin_vertices(g, skin, hierarchy, 1) : 0;
            skinned_drawn++;
            if (!(hierarchy->flags & HIERARCHY_LOCAL_SPACE))
                model = shadow_shear_m; /* the bones already stand in the world (b186: a shadow shears them) */
        } else { /* b564 (issue #28): neither skin path took it, the bind-pose vertices are drawn */
            static const void *seen[16];
            static unsigned next, lines;
            int known = 0;
            for (int i = 0; i < 16; i++)
                known |= seen[i] == g;
            skin_unskinned++;
            if (!known && (seen[next++ & 15] = g, lines++ < 32))
                p4_log("bind pose: skinned geometry %p (%d vertices, %d bones) drawn unskinned, hierarchy %p nodes %d\n", (void *)g, g->numVertices,
                       skin->numBones, (void *)hierarchy, hierarchy->numNodes);
        }
    } else if (skin) {
        static unsigned logged;
        skin_unskinned++;
        if (logged++ < 8)
            p4_log("bind pose: skinned geometry %p drawn without bone matrices, hierarchy %p flags %x\n", (void *)g, (void *)hierarchy,
                   hierarchy ? hierarchy->flags : 0);
    }
    /* the morph target's sphere is in the geometry's space; skinned vertices are not */
    draw_geometry = positions == g->morphTarget->verts ? g : 0; /* CPU-skinned arrays change without a lock */
    if (!churn_atomic_skinned)
        CC_PATH(CP_PLAIN);
    draw_meshes(g->mesh, positions, g->numTexCoordSets ? g->texCoords[0] : 0, g->preLit, g->numVertices, model, g->flags & 0x40, normals,
                positions == g->morphTarget->verts && p4_guard_sphere ? g->morphTarget->sphere : 0);
    draw_geometry = 0;
    if (env) {
        prof_begin(PROF_ENVP);
        LA_OPEN(la, LU_ENV, atomic, g, model, normals != 0);
        if (positions != g->morphTarget->verts || !el_try(g, env_normals, model, churn_atomic_locked))
            matfx_env_pass(g, positions, env_normals, model);
        LA_CLOSE(la);
        prof_end(PROF_ENVP);
    }
    if (churn_atomic_skinned)
        skin_tmp_release(); /* b565: the CPU-skinned arrays were read by the draw only */
    churn_atomic_g = 0, churn_atomic_skinned = 0;
    return atomic;
}

#include "world_direct.h" /* b453: the field passes without RenderWare's walk */
#include "ge_prof_body.h" /* b711 */
#include "collision.h" /* b466: the field's sphere sweeps skip atomics they cannot reach */
#include "list_hunt.h" /* b722: issue #38, what fills a frame list past 3/4 */

/* RxPipelineExecute: the game's own atomic callbacks, such as toon outlines, come here after setting up their state. */
enum { OBJECT_ATOMIC = 1 };
/* b133: what the pipelines other than atomics are (Shuffle Time: 0 atomics, ~810 others a frame, no cards) */
typedef struct { const void *pipeline, *caller; unsigned calls, word0, word1; } OtherEntry;
static OtherEntry other_table[16];
static void other_note(const void *pipeline, const void *object, const void *caller)
{
    for (int i = 0; i < 16; i++) {
        OtherEntry *e = &other_table[i];
        if (!e->pipeline || (e->pipeline == pipeline && e->caller == caller)) {
            if (!e->pipeline)
                e->pipeline = pipeline, e->caller = caller, e->word0 = ((const unsigned *)object)[0], e->word1 = ((const unsigned *)object)[1];
            e->calls++;
            return;
        }
    }
}
static void other_report(unsigned frames)
{
    for (int i = 0; i < 16 && other_table[i].pipeline; i++)
        p4_log("other pipeline %p from %p calls %u per frame object %08x %08x\n", other_table[i].pipeline, other_table[i].caller,
               other_table[i].calls / frames, other_table[i].word0, other_table[i].word1);
    memset(other_table, 0, sizeof other_table);
}
/* RwIm3D: p4r_00410420 and p4r_00410520 (RwIm3DRenderPrimitive / RwIm3DRenderIndexedPrimitive) execute the render
   pipeline on the pool's _rwIm3DPoolStash (rw/p2/baim3d.h): flags, ltm, numVerts, objVerts, camVerts, devVerts,
   meshState, renderState, pipeline, primType, indices, numIndices. The vertices are sky2 RxObjSpace3DVertex: position,
   RGBA, normal, u, v (36 bytes). b133 Shuffle Time: 36 draws a frame, nothing drawn, the cards missing. */
/* b323 (from MeMeNT0xMoRii's fork, P4-032: Shuffle Time showed only the blue backs): pscModelDraw and Shuffle Time's
   non-indexed draws are scoped by census hooks; inside them the cards keep the back-face culling the retail asks for. */
int p4_im3d_cull = 1;
static int shuffle_card;
int p4_field_shadow = 1; /* b330: 0: the field shadow quad (non-indexed Im3D) is not drawn, as before */
static int shuffle_nonindexed;
void p4_shuffle_card_begin(int active)
{
    shuffle_card = active;
}
int p4_shuffle_render_primitive(int primitive)
{
    extern int func_004106a0(int);
    int previous = shuffle_nonindexed;
    shuffle_nonindexed = 1;
    int result = func_004106a0(primitive);
    shuffle_nonindexed = previous;
    return result;
}
extern char p4r_00410420[], p4r_004104d0[], p4r_00410520[], p4r_004106a0[], p4r_00410800[];
static int im3d_caller(const char *ra, int atomic)
{
    /* Field shadow projection also calls the non-indexed entry: the direct draw stays scoped to Shuffle Time's calls. */
    if (ra >= p4r_004106a0 && ra < p4r_00410800) /* b330: and the field shadow, the quad textured with its camera texture */
        return shuffle_nonindexed || (p4_field_shadow && rtt_find((const Raster *)render_state[1]));
    return (!atomic || shuffle_card) &&
           ((ra >= p4r_00410420 && ra < p4r_004104d0) || (ra >= p4r_00410520 && ra < p4r_004106a0));
}
typedef struct { float x, y, z; unsigned colour; float nx, ny, nz, u, v; } Im3DVertex;
/* RwIm3DTransform executes the transform pipeline on the pool (rwIm3DPool: u16 numElements, u16 pad, elements, stride,
   then the stash). That pipeline would fill stash.objVerts/numVerts; the port has none, so b135 drew nothing: the render
   call's stash had numVerts 0 (Shuffle Time: 4 vertices, stride 36, 6 indices a card). Keep what the transform got. */
static const unsigned char *im3d_elements;
static unsigned im3d_count, im3d_stride;
static void im3d_transform(const unsigned *pool)
{
    im3d_count = pool[0] & 0xffff;
    im3d_elements = (const unsigned char *)pool[1];
    im3d_stride = pool[2];
}
/* Issue #73: overworld MC shadows (FldShadow_ProjectTriangle) draw raw world floor triangles through
   non-indexed Im3D (GU_TRIANGLES). In long corridors/streets those triangles stretch past the PSP GE's
   4096-pixel XY guard band or behind the near plane, so the GE drops them whole on real hardware.
   Clip crossing Im3D triangles against the near plane and GUARD band before sending to the GE. */
static void im3d_draw_guarded(const Matrix *ltm, const Vertex3D *out, const unsigned short *idx, int count, int n)
{
    if (!p4_guard_clip || !guard_clip || !guard_code || count <= 0 || count > MAX_GUARDED || n < 3) {
        int vtype = idx ? VT_3D : VT_3D & ~GU_INDEX_BITS;
        draw_tested(GU_TRIANGLES, vtype, n, idx, out);
        return;
    }
    Mat4 mvp;
    guard_matrix_cached(mvp, ltm);
    float near = *(float *)((char *)current_camera + CAMERA_NEAR) * 1.01f;
    unsigned any = 0;
    for (int i = 0; i < count; i++) {
        float x = out[i].x, y = out[i].y, z = out[i].z;
        float *c = guard_clip[i];
        c[0] = x * mvp[0][0] + y * mvp[1][0] + z * mvp[2][0] + mvp[3][0];
        c[1] = x * mvp[0][1] + y * mvp[1][1] + z * mvp[2][1] + mvp[3][1];
        c[2] = x * mvp[0][2] + y * mvp[1][2] + z * mvp[2][2] + mvp[3][2];
        c[3] = x * mvp[0][3] + y * mvp[1][3] + z * mvp[2][3] + mvp[3][3];
        unsigned code = guard_outcode(c, near);
        guard_code[i] = (unsigned char)code;
        any |= code;
    }
    if (!any) {
        int vtype = idx ? VT_3D : VT_3D & ~GU_INDEX_BITS;
        draw_tested(GU_TRIANGLES, vtype, n, idx, out);
        return;
    }
    static Vertex3D clip_buf[128];
    int used = 0;
    int vtype = VT_3D & ~GU_INDEX_BITS;
    for (int t = 0; t + 2 < n; t += 3) {
        int i0 = idx ? idx[t] : t;
        int i1 = idx ? idx[t + 1] : t + 1;
        int i2 = idx ? idx[t + 2] : t + 2;
        unsigned c0 = guard_code[i0], c1 = guard_code[i1], c2 = guard_code[i2];
        if (c0 & c1 & c2)
            continue;
        if (used + GUARD_OUT_MAX > (int)(sizeof clip_buf / sizeof *clip_buf)) {
            Vertex3D *dst = sceGuGetMemory(used * sizeof *dst);
            memcpy(dst, clip_buf, used * sizeof *dst);
            draw_tested(GU_TRIANGLES, vtype, used, 0, dst);
            used = 0;
        }
        if (!(c0 | c1 | c2)) {
            clip_buf[used++] = out[i0];
            clip_buf[used++] = out[i1];
            clip_buf[used++] = out[i2];
        } else {
            ClipVertex tri[3];
            int ix[3] = { i0, i1, i2 };
            for (int k = 0; k < 3; k++) {
                memcpy(tri[k].c, guard_clip[ix[k]], sizeof tri[k].c);
                tri[k].v = out[ix[k]];
                tri[k].n[0] = tri[k].n[1] = tri[k].n[2] = 0;
            }
            used += clip_triangle_guard(tri, near, clip_buf + used, 0, c0 | c1 | c2);
        }
    }
    if (used > 0) {
        Vertex3D *dst = sceGuGetMemory(used * sizeof *dst);
        memcpy(dst, clip_buf, used * sizeof *dst);
        draw_tested(GU_TRIANGLES, vtype, used, 0, dst);
    }
}

static void im3d_draw(const unsigned *stash)
{
    if (!list_room_id(LK_IM3D, (const void *)stash[1], 0, im3d_count)) /* b325 */
        return;
    static const int prims[7] = { -1, GU_LINES, GU_LINE_STRIP, GU_TRIANGLES, GU_TRIANGLE_STRIP, GU_TRIANGLE_FAN, GU_POINTS };
    unsigned flags = stash[0], type = stash[9], nidx = stash[11], count = im3d_count;
    const Matrix *ltm = (const Matrix *)stash[1];
    const unsigned short *indices = (const unsigned short *)stash[10];
    if (!im3d_elements || !count || im3d_stride < sizeof(Im3DVertex) || type >= 7 || prims[type] < 0 || !current_camera) {
        static unsigned logged;
        if (logged++ < 8)
            p4_log("TRACE im3d skip camera %p count %u stride %u stash %08x %08x %08x %08x %08x %08x\n", current_camera, count,
                   im3d_stride, stash[0], stash[1], stash[2], stash[9], stash[10], stash[11]);
        return;
    }
    int n = indices && nidx ? (int)nidx : (int)count;
    begin_frame();
    mesh_state(ltm, 0);
    Raster *r = (flags & 1) ? (Raster *)render_state[1] : 0;
    bind_mask(255);
    RttSlot *shadow = r ? rtt_find(r) : 0;
    bind_raster(r, shadow ? GU_CLAMP : GU_REPEAT); /* b331: the field shadow's UVs run past 0..1; the PS2 clamps */
    if (shadow && shadow->fade) { /* b332: the strength is in the texture's RGB (im2d.h shadow_fade): floor x (1 - s) */
        st_enable(GU_BLEND, 1);
        sceGuBlendFunc(GU_ADD, GU_FIX, GU_ONE_MINUS_SRC_COLOR, 0, 0);
        gs.blend_known = 0;
    }
    Vertex3D *out = sceGuGetMemory(count * sizeof *out);
    for (unsigned i = 0; i < count; i++) {
        const Im3DVertex *in = (const Im3DVertex *)(im3d_elements + i * im3d_stride);
        out[i].u = in->u, out[i].v = in->v;
        out[i].colour = in->colour;
        out[i].x = in->x, out[i].y = in->y, out[i].z = in->z;
    }
    unsigned short *idx = 0;
    if (indices && nidx) {
        idx = sceGuGetMemory((nidx * 2 + 3) & ~3u);
        memcpy(idx, indices, nidx * 2);
    }
    draw_prelit = 0, draw_alpha_known = 0, draw_material_alpha = 255;
    if (r && rtt_find(r) && !(im3d_draws & 255)) { /* b331: the field shadow quad */
        const Im3DVertex *v = (const Im3DVertex *)im3d_elements;
        p4_log("im3d rtt quad type %u n %d count %u ztest %d zwrite %d test %x ltm %d\n", type, n, count, render_state[RS_ZTEST],
               render_state[RS_ZWRITE], sky_state[3], ltm != 0);
        for (unsigned i = 0; i < count && i < 9; i++, v = (const Im3DVertex *)((const char *)v + im3d_stride))
            p4_log("  v %d %d %d c %08x uv %d %d /1000\n", (int)v->x, (int)v->y, (int)v->z, v->colour, (int)(v->u * 1000), (int)(v->v * 1000));
    }
    /* The blue back (PSC_BASIC entry 7) and the illustrated layers are coplanar with opposite winding: with culling off
       the back paints over the front. The GE state is left as the rest of the port expects it after the draw. */
    /* b386 p4_im3d_cull 1: every Im3D draw with cull mode 2, not only Shuffle Time's (Im3D keeps the game's winding:
       our strips never touch it). The Velvet Room's fusion cards (~15 Im3D quads a frame) showed no faces, as the
       Shuffle cards did before b?: back and face coplanar. 0: Shuffle cards only, as before. */
    int cull_cards = (p4_im3d_cull || shuffle_card || shuffle_nonindexed) && render_state[RS_CULLMODE] == 2;
    if (cull_cards) {
        sceGuFrontFace(GU_CCW);
        st_enable(GU_CULL_FACE, 1);
    }
    draw_site = DS_IM3D;
    if (prims[type] == GU_TRIANGLES) {
        im3d_draw_guarded(ltm, out, idx, (int)count, n);
    } else {
        int vtype = idx ? VT_3D : VT_3D & ~GU_INDEX_BITS;
        draw_tested(prims[type], vtype, n, idx, out);
    }
    draw_site = DS_OTHER;
    if (cull_cards)
        st_enable(GU_CULL_FACE, 0);
    im3d_draws++;
    im3d_vertices += count;
}

void *func_004114d0(void *pipeline, void *object, int force)
{
    const char *caller = __builtin_return_address(0);
    int atomic = *(unsigned char *)object == OBJECT_ATOMIC;
    if (p4_im3d && im3d_caller(caller, atomic)) {
        if (SKIPPING)
            return object;
        ib_before(0);
        if (caller < p4r_004104d0)
            im3d_transform(object);
        else
            im3d_draw(object);
        return object;
    }
    if (atomic)
        return func_003be9f0(object);
    pipeline_other++;
    other_note(pipeline, object, caller);
    return object;
}

typedef struct {
    int type;
    void *triangles;
    V3 *vertices;
    void *normals;
    float (*texCoords[8])[2];
    unsigned *preLit;
    void *repEntry;
    void *lists[4];
    float boxes[12];
    MeshHeader *mesh;
    void *pipeline;
    unsigned short windowBase, numVertices, numTriangles, pad;
} WorldSector;

/* _rpSectorDefaultRenderCallBack */
void *func_003c9640(WorldSector *sector)
{
    if (SKIPPING)
        return sector;
    if (!list_room_id(LK_WORLD, sector, 0, sector->numVertices)) /* b721: sectors (battle stages) were never checked */
        return sector;
    sectors_drawn++;
    ib_before(0);
    prof_begin(PROF_SECTOR);
    if (sector->numTriangles && sector->mesh && current_camera) {
        const unsigned char *world = (const unsigned char *)R32(0x8872e4);
        unsigned wflags = world ? *(const unsigned *)(world + 8) : 0;
        int modulate = (wflags & 0x40) != 0; /* rpWORLDMODULATEMATERIALCOLOR */
        const V3 *normals = (wflags & 0x20) && sector->normals ? (const V3 *)sector->normals : 0; /* rpWORLDLIGHT */
        cull_atomic_flags = -1; /* not an atomic: no class culling from the last atomic drawn */
        draw_world_sector = 1;
        LI(li_draw(LI_SECTOR, sector->mesh->numMeshes, !normals ? LI_UNLIT : sector->preLit ? LI_PRELIT : LI_PLAIN));
        draw_meshes(sector->mesh, sector->vertices, sector->texCoords[0], sector->preLit, sector->numVertices, 0, modulate, normals, 0);
        draw_world_sector = 0;
    }
    prof_end(PROF_SECTOR);
    return sector;
}

/* rwDEVICESYSTEMSTART */
int func_003ff5b0(void)
{
    G32(0xb8a0 - 0x10000) = 0x88c9b0 + P4_K; /* the current mode, read by raster validation */
    return 1;
}

/* The display as a raster: effects read its size. */
void *RpSkyGetDisplayBufferRaster(void) { return &display_raster; }

/* Same walk as RenderWare's, but a constructor that fails says who it was. */
typedef struct Entry { int offset, size; unsigned id; void *cb[5]; void *(*construct)(void *, int, int); void *(*destruct)(void *, int, int); void *cb2[2]; struct Entry *next, *prev; } Entry;
void *func_003e3b70(void **registry, void *object)
{
    for (Entry *e = (Entry *)registry[4]; e; e = e->next)
        if (!e->construct(object, e->offset, e->size)) {
            p4_log("plugin %x at %x failed from %x\n", e->id, e->offset, (unsigned)e->construct);
            for (e = e->prev; e; e = e->prev)
                e->destruct(object, e->offset, e->size);
            return 0;
        }
    return registry;
}

/* _rwDMAOpenVIFPkt: packets for the GS that nothing here sends. Their writers go on filling this and nothing reads it. */
/* b633: in the image's VU block (vu_place.h): RenderWare opens packets only after main has loaded the image */
typedef unsigned char DmaSink[16 * 1024];
_Static_assert(sizeof(DmaSink) <= VU_DMA_SINK_SIZE, "vu_place.h: dma_sink grew");
#define dma_sink VU_PLACE(DmaSink, VU_DMA_SINK)

int func_003f3eb0(unsigned mode, int quads)
{
    G32(0xb884 - 0x10000) = (int)dma_sink;
    return 1;
}

/* GS FRAME masks RGB for the title silhouettes; only their alpha and depth are written. */
void mdlEffectEmitMaskedTagPair(void) { pixel_mask = 0x00ffffff; }
void mdlEffectEmitTagPair(void) { pixel_mask = 0; }

/* Glyphs: the game writes them in PSMT4 swizzled order for the GS. The GE reads 4-bit rasters linearly, and the font
   bitmap already is: 32 rows of 16 bytes. */
enum { GLYPH_PALETTE = 8, GLYPH_TEXTURE = 0x14 }; /* offsets in the game's glyph cache entry */
unsigned char *func_003ec6a0(void *raster, int level, int mode);
void *func_003ec2a0(void *raster);
unsigned char *func_003ec3d0(void *raster, int mode);
void *func_003ec2e0(void *raster);

void frFontRasterUploadGlyph(unsigned char *entry, unsigned char *bitmap, int palette)
{
    void *raster = *(void **)(entry + GLYPH_TEXTURE);
    memcpy(func_003ec6a0(raster, 0, 9), bitmap, 16 * 32);
    func_003ec2a0(raster);
    memcpy(func_003ec3d0(raster, 1), (char *)(0x63B5F0 + P4_K) + palette * 0x40, 0x40);
    func_003ec2e0(raster);
    *(short *)(entry + GLYPH_PALETTE) = palette;
}

/* Full-screen movies own VRAM only after the last GE list has been presented.
 * Cache entries are disposable, but must not be freed while that list reads them. */
static unsigned caches_release_all(unsigned *lists, unsigned *proxies, unsigned *cluts);
int p4_video_renderer_begin(void)
{
    if (in_frame) func_003f79b0(NULL, NULL, 0);
    unsigned begin = sceKernelGetSystemTimeLow();
    while (flip_thread >= 0 && (int)(shown_seq - ge_queued) < 0) {
        flip_wait(FLIP_SHOWN, 2000);
        if (sceKernelGetSystemTimeLow() - begin > 2000000) return -1;
    }
    gate_at_present = 1; /* b364: the GE must reach the end before the sync below */
    gate_poll();
    gate_at_present = 0;
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    unsigned lists, proxies, cluts, released = caches_release_all(&lists, &proxies, &cluts);
    unsigned groups = static_group_release_all(); /* b530: not at a field load (they hold arena, not heap) */
    p4_log("video renderer idle, released %u bytes of caches (static lists %u, far stand-ins %u, clut8 %u, static pack groups %u)\n",
           released + groups, lists, proxies, cluts, groups);
    return 0;
}
/* every cache; the GE must have finished every list that reads them */
static unsigned caches_release_all(unsigned *lists, unsigned *proxies, unsigned *cluts)
{
    guard_result_clear();
    ptank_spill_collect(1);
    cloud_clear();
    unsigned released = cache_bytes + skin_ge_bytes;
    for (int i = 0; i < CACHE_SLOTS; i++) free(mesh_cache[i].v);
    memset(mesh_cache, 0, sizeof mesh_cache);
    cache_bytes = 0;
    if (skin_cache)
        for (int i = 0; i < SKIN_GEOMETRIES; i++) skin_free(&skin_cache[i]);
    /* b375: the prepared static lists, far stand-ins and CLUT8 copies too (b373: 13 MB of caches, 9.5 MB of them
       never released, while a battle load was refused 545 KB) */
    *lists = sl_release_all() + el_release(1), *proxies = fp_release_all(), *cluts = clut32_release_all();
    while (ge_free_tail != ge_free_head) /* b494: the GE is idle here, the deferred blocks go too (a movie needs them) */
        p4a_free(ge_free_q[ge_free_tail++ & (GE_FREE_N - 1)].p);
    return released + *lists + *proxies + *cluts;
}
/* b583 p4_pressure_flush N (frames, 0 off): once memory pressure is over (an arena block or a heap request refused,
   then N frames without one), every cache is released once, as at a field load, and rebuilt in the room the scene
   has now. What was built while memory was refused stays in its fallback shape for its life otherwise (static lists
   recorded with float UVs and uncompiled words, meshes split, entries on RenderWare's body), and the GE's extra reads
   slow every CPU cache miss through the shared bus. PSP b582, Junes loaded under p4_probe_bind_pose 6, released:
   56.8 ms CPU (profiled) against 44.6 after a reload; a poked flush took it to 49.3 and the GE wait 2.3 -> 0.06 ms;
   p4_exp_scissor 1 (no GE fill) left only 2.8 ms of the 11.7 ms gap. A flush is at most once per episode, and the
   next one waits pf_gap frames (doubling, 1 to 16 minutes at 30 FPS) so memory that stays short cannot make it a
   cycle. p4_pressure_flush_groups 1: the static pack groups go too (read again from the pack). p4_flush_now (poke):
   1 caches, 2 caches and groups, at the next frame. */
int p4_pressure_flush = 300;
int p4_pressure_flush_groups = 1;
#ifdef P4_HW_PROFILE
volatile int p4_flush_now = 0;
#else
#define p4_flush_now 0
#endif
unsigned p4_heap_short_total;
extern unsigned p4_arena_fail_total;
static unsigned pf_seen, pf_last, pf_next, pf_gap = 1800, pf_flushes;
static int pf_episode, pf_groups;
static void pressure_flush_check(void)
{
    extern volatile int p4_cache_flush_pending;
    if (p4_flush_now) {
        pf_groups = p4_flush_now >= 2;
#ifdef P4_HW_PROFILE
        p4_flush_now = 0;
#endif
        p4_cache_flush_pending = 1;
        p4_log("pressure flush: poked (groups %d)\n", pf_groups);
        return;
    }
    unsigned total = p4_arena_fail_total + p4_heap_short_total;
    if (total != pf_seen) {
        pf_seen = total, pf_last = cache_frame, pf_episode = 1;
        return;
    }
    if (!p4_pressure_flush || !pf_episode || cache_frame - pf_last < (unsigned)p4_pressure_flush || (int)(cache_frame - pf_next) < 0)
        return;
    pf_episode = 0, pf_flushes++;
    pf_next = cache_frame + pf_gap;
    pf_gap = pf_gap < 28800 ? pf_gap * 2 : 28800;
    pf_groups = p4_pressure_flush_groups;
    p4_cache_flush_pending = 1;
    p4_log("pressure flush %u: %u refusals, quiet %d frames: caches%s released once\n", pf_flushes, total, p4_pressure_flush,
           pf_groups ? " and static groups" : "");
}
static void load_release_check(void)
{
    if (!load_release_pending)
        return;
    load_release_pending = 0;
    unsigned t0 = sceKernelGetSystemTimeLow();
    while ((int)(ge_queued - ge_finished) > 0) /* every queued list done: nothing the GE reads is freed (no list is open) */
        sceKernelDelayThread(100);
    unsigned lists, proxies, cluts, released = caches_release_all(&lists, &proxies, &cluts);
    unsigned groups = pf_groups ? static_group_release_all() : 0; /* b583: the GE is idle here */
    pf_groups = 0;
    p4_log("load release: %u bytes of caches (static lists %u, far stand-ins %u, clut8 %u, static groups %u) in %u us\n", released, lists,
           proxies, cluts, groups, sceKernelGetSystemTimeLow() - t0);
}

/* b340 (issue #12): the last resort of main.c's malloc wrappers for a big block (F023_003.P01 wanted 1.89 MB with
   12 MB free in pieces): every mesh and skin cache entry freed with the GE idle, as before a movie. Only on the
   drawing thread. Returns the bytes freed. */
void p4_video_renderer_end(void);
unsigned p4_heap_release_all(void)
{
    if (cache_thread < 0 || sceKernelGetThreadId() != cache_thread)
        return 0;
    unsigned before = cache_bytes + skin_ge_bytes;
    if (p4_video_renderer_begin() < 0)
        return 0;
    p4_video_renderer_end();
    return before;
}

void p4_video_renderer_end(void)
{
    fps_window_valid = fps_frames = fps_tenths = 0;
    skip_frame = skip_run = 0;
    skip_debt_us = 0;
    skip_last_us = sceKernelGetSystemTimeLow();
    feedback_captured = 0;
    feedback_dirty = 0, fb_dx0 = fb_dy0 = fb_dx1 = fb_dy1 = 0;
    texture_generation++, texture_epoch++;
    gu_dirty();
}

/* b513 p4_hitch_ms: a frame longer than this (wall clock, cache_frame to cache_frame) is logged with the preparation
   it held: file reads (any thread), texture swizzles, mesh cache builds, skin builds, static list recording, CLUT8
   copies, 2D copies. "rest" is the frame minus those: the game's own work (parsing what it read, scripts) and the
   draw. What an offline pack could take off a load or a first appearance. 0: off. */
#ifdef P4_HW_PROFILE
int p4_hitch_ms = 0; /* 2026-11-30: off by default (PSP b560 tank battle: on 15.2 FPS, off 21.0; it logs over USB every slow frame); 50 to log */
#else
#define p4_hitch_ms 0
#endif
static void hitch_check(void)
{
    extern unsigned p4_io_us, p4_io_bytes;
    enum { IO_US, IO_B, TEX_US, TEX_N, MESH_N, SKIN_US, SKIN_N, SL_US, CLUT_MS, CLUT_N, SWZ_N, HN };
    unsigned cur[HN] = { p4_io_us, p4_io_bytes, swizzle_us, swizzle_n, cache_builds, skin_build_us, skin_ge_builds,
                         sl_record_us, clut32_ms, clut32_made, swz_made };
    static unsigned prev[HN], last, total_ms, hitches;
    unsigned d[HN], now = sceKernelGetSystemTimeLow(), ms = (now - last) / 1000;
    for (int i = 0; i < HN; i++) /* counters reset by their reports: then the whole value is this frame's */
        d[i] = cur[i] >= prev[i] ? cur[i] - prev[i] : cur[i], prev[i] = cur[i];
    if (last && p4_hitch_ms && ms >= (unsigned)p4_hitch_ms) {
        unsigned known = d[IO_US] / 1000 + d[TEX_US] / 1000 + d[SKIN_US] / 1000 + d[SL_US] / 1000 + d[CLUT_MS];
        total_ms += ms, hitches++;
        p4_log("hitch frame %u %u ms: io %u ms %u KB, tex %u ms x%u, mesh builds %u, skin %u ms x%u, slist %u ms, "
               "clut32 %u ms x%u, swz x%u, rest %d ms (hitches %u, %u ms in all)\n", cache_frame, ms, d[IO_US] / 1000,
               d[IO_B] / 1024, d[TEX_US] / 1000, d[TEX_N], d[MESH_N], d[SKIN_US] / 1000, d[SKIN_N], d[SL_US] / 1000,
               d[CLUT_MS], d[CLUT_N], d[SWZ_N], (int)ms - (int)known, hitches, total_ms);
    }
    last = now;
}

/* b584 memory audit: what each port cache holds now (bytes), next to memstat (heap by caller / game tag) and the
   arena census (p4_arena_sites). One line every 256 frames while p4_mem_audit is set. */
#ifdef P4_HW_PROFILE
int p4_mem_audit = 0;
#endif
/* b598 p4_rw_res_probe (poke, test): an entry in the RenderWare resource arena through the wrapped calls, as a path that
   instances would ask. 1: grow, two entries with a pattern, read back, freed; 2: the same with the growth refused (the
   wanted size far above the heap). The result line is logged; the poke resets itself. Run 2 first: 1 leaves 3.5 MB. */
#ifdef P4_HW_PROFILE
int p4_rw_res_probe = 0;
#else
#define p4_rw_res_probe 0
#endif
static void rw_res_probe(int mode);
#ifdef P4_PGO_GEN
volatile int p4_pgo_dump = 0; /* b606 (training build): a poke writes the counters so far to rwsky.gcda (main.c) */
void p4_pgo_write(void);
#endif
void p4_mem_audit_report(void)
{
#ifdef P4_PGO_GEN
    if (p4_pgo_dump)
        p4_pgo_dump = 0, p4_pgo_write();
#endif
    if (p4_rw_res_probe) {
        int mode = p4_rw_res_probe;
#ifdef P4_HW_PROFILE
        p4_rw_res_probe = 0;
#endif
        rw_res_probe(mode);
    }
    if (!p4_mem_audit)
        return;
    struct mallinfo m = mallinfo();
    extern unsigned p4_heap_unclaimed(void);
    p4_log("memaudit caches KB: mesh %u skin_ge %u static_lists %u pack_groups %u pack_local %u anim_tracks %u far %u guard %u\n",
           cache_bytes >> 10, skin_ge_bytes >> 10, sl_bytes >> 10, sg_live_bytes >> 10, sb_live_bytes >> 10, track_bytes >> 10,
           fp_bytes >> 10, gr_bytes >> 10);
    p4_log("memaudit more KB: shadow_mesh %u ptank_spill %u display_lists %u arena used %u of %u\n", sm_bytes >> 10,
           ptank_spill_bytes >> 10, (unsigned)(2 * sizeof *list_store) >> 10, arena_used >> 10, (unsigned)(arena_end - arena_base) >> 10);
    p4_log("memaudit heap KB: used %u free %u unclaimed %u | sys free %u max %u\n", m.uordblks >> 10, m.fordblks >> 10,
           p4_heap_unclaimed() >> 10, (unsigned)sceKernelTotalFreeMemSize() >> 10, (unsigned)sceKernelMaxFreeMemSize() >> 10);
    { /* b817: where free memory is and how it is cut: heap's largest block, arena's, groups by home, rw slim's freed */
        extern unsigned p4_heap_largest(void);
        extern int p4_heapmap;
        void p4_heap_map(const char *why);
        unsigned hb, hn = sg_heap_held(&hb);
        p4_log("memaudit room KB: heap largest %u | arena free %u largest %u peak %u refused %u | groups %u (heap %u in %u) | "
               "rw slim freed %u normals %u\n", p4_heap_largest() >> 10, arena_free_bytes() >> 10, arena_largest() >> 10,
               arena_peak >> 10, p4_arena_fail_total, sg_live_bytes >> 10, hb >> 10, hn, gs_freed_now >> 10, gs_normals_now >> 10);
        if (p4_heapmap) /* without memstat (a census build) the poke is answered here */
            p4_heapmap = 0, p4_heap_map("memaudit");
    }
}
/* b587 RenderWare's resource arena (PS2 instance data): 3.5 MB that the PSP paths do not fill. psp_hw_debug.py and
   psp_link.py wrap both calls: the engine start gets p4_rw_res_kb, and every entry request is counted. The first
   request grows the arena to the game's size before it is served (nothing is in it then), so a path that does
   instance behaves as before; without room for that the small arena answers.
   b599: "without room" is found out here, before the engine call: the game's allocator asserts and writes to address 0
   when it has no memory (chkmemAllocate, b598 probe on the PSP), so RwResourcesSetArenaSize must never be let fail. */
int p4_rw_res_kb = 16; /* read once, at the engine start; 0: the game's own 3584 KB */
static unsigned rw_res_game_size, rw_res_size, rw_res_calls, rw_res_failed, rw_res_max, rw_res_retry, rw_res_refused;
int __real_func_003e22c0(unsigned size);
int __wrap_func_003e22c0(unsigned size)
{
    rw_res_game_size = rw_res_size = size;
    if (p4_rw_res_kb > 0 && (unsigned)p4_rw_res_kb << 10 < size)
        rw_res_size = (unsigned)p4_rw_res_kb << 10;
    return __real_func_003e22c0(rw_res_size);
}
void *__real_func_003e1ff0(void *owner, void **ref, int size, void *notify);
void *__wrap_func_003e1ff0(void *owner, void **ref, int size, void *notify)
{
    rw_res_calls++;
    if ((unsigned)size > rw_res_max)
        rw_res_max = size;
    if (rw_res_size < rw_res_game_size && (int)(cache_frame - rw_res_retry) >= 0) {
        void *room = (malloc)(rw_res_game_size + 64 * 1024); /* the game heap, not the cache arena (the macros above): it releases caches first, returns 0 */
        if (room) {
            *(volatile char *)room = 0; /* the compiler may not drop the pair */
            (free)(room);
        } else {
            rw_res_retry = cache_frame + 1800; /* a minute: a low-memory scene must not ask at every request */
            rw_res_refused++;
            p4_log("rw resource arena: entry of %d bytes, caller %x: no room for %u KB, the %u KB arena answers\n", size,
                   (unsigned)__builtin_return_address(0), rw_res_game_size >> 10, rw_res_size >> 10);
            goto serve;
        }
        int grown = __real_func_003e22c0(rw_res_game_size);
        p4_log("rw resource arena: first entry (%d bytes, caller %x), %u -> %u KB: %s\n", size,
               (unsigned)__builtin_return_address(0), rw_res_size >> 10, rw_res_game_size >> 10, grown ? "done" : "no memory");
        if (grown)
            rw_res_size = rw_res_game_size;
        else if (!__real_func_003e22c0(rw_res_size)) { /* the old block is gone: no heap to allocate from */
            rw_res_failed++;
            if (ref)
                *ref = 0;
            return 0;
        }
    }
serve:;
    void *e = __real_func_003e1ff0(owner, ref, size, notify);
    rw_res_failed += !e;
    return e;
}
static void rw_res_probe(int mode)
{
    extern int func_003e1ea0(void *);
    static void *ref[2];
    enum { BYTES = 100 * 1024 };
    unsigned game = rw_res_game_size, size = rw_res_size;
    extern int func_003e23e0(void);
    int before = func_003e23e0();
    if (mode == 2) { /* a size no heap has: no growth, the small arena must still answer */
        rw_res_game_size = 0x7000000;
        rw_res_retry = cache_frame;
    }
    void *e[2] = { 0, 0 };
    int bad = 0;
    for (int i = 0; i < 2; i++) {
        e[i] = __wrap_func_003e1ff0(&ref[i], &ref[i], mode == 2 ? 1024 : BYTES, 0);
        if (e[i]) { /* the caller's data follows the 24-byte RwResEntry header */
            unsigned *d = (unsigned *)((char *)e[i] + 24), n = (mode == 2 ? 1024 : BYTES) / 4;
            for (unsigned k = 0; k < n; k++)
                d[k] = 0x5a5a0000u + i * 0x10000u + k;
        }
    }
    for (int i = 0; i < 2; i++)
        for (unsigned k = 0; e[i] && k < (mode == 2 ? 1024 : BYTES) / 4u; k++)
            bad += ((unsigned *)((char *)e[i] + 24))[k] != 0x5a5a0000u + i * 0x10000u + k;
    int used = func_003e23e0();
    for (int i = 0; i < 2; i++)
        if (e[i])
            func_003e1ea0(e[i]);
    p4_log("rw resource arena probe %d: entries %x %x refs %x %x, bad words %d, used %d -> %d -> %d bytes, arena %u -> %u KB, failed %u\n",
           mode, (unsigned)e[0], (unsigned)e[1], (unsigned)ref[0], (unsigned)ref[1], bad, before, used, func_003e23e0(), size >> 10, rw_res_size >> 10, rw_res_failed);
    if (mode == 2)
        rw_res_game_size = game, rw_res_retry = cache_frame;
}
static void rw_res_report(void)
{
    extern int func_003e23e0(void);
    p4_log("memaudit rw resource arena %u KB used %d bytes; entries asked since boot %u (largest %u) failed %u, growth refused %u\n",
           rw_res_size >> 10, func_003e23e0(), rw_res_calls, rw_res_max, rw_res_failed, rw_res_refused);
}

/* b586: rasters by the shape their texels are kept in (KB): swizzled (with mip levels), rows (never swizzled: 2D and
   locked textures, non-power-of-two), palettes; and the RenderWare resource arena's use (RwResourcesGetArenaUsage) */
void p4_mem_audit_textures(void)
{
    unsigned n_swz = 0, b_swz = 0, b_mip = 0, n_rows = 0, b_rows = 0, n_pal = 0, b_pal = 0, n_npot = 0, b_npot = 0, n_big = 0, b_big = 0;
    for (int i = 0; i < ra_n; i++) {
        const Raster *r = ra_list[i];
        if (!r->originalPixels)
            continue;
        const SwizzleHead *h = swizzle_head(r->originalPixels);
        unsigned level0 = (unsigned)r->stride * r->height;
        if (h) {
            unsigned total = h->wbytes * h->rows;
            int w, hh;
            for (unsigned l = 1; l < h->levels; l++)
                b_mip += mip_level_size(r, l, &w, &hh);
            n_swz++, b_swz += total;
        } else {
            n_rows++, b_rows += level0;
            if ((r->width & (r->width - 1)) || (r->height & (r->height - 1)))
                n_npot++, b_npot += level0;
            if (level0 >= 64 * 1024)
                n_big++, b_big += level0;
        }
        if (r->palette && r->depth <= 8)
            n_pal++, b_pal += 4u << r->depth;
    }
    p4_log("memaudit textures KB: swizzled %u in %u (+mips %u) | rows %u in %u (npot %u in %u, >=64K %u in %u) | palettes %u in %u\n",
           b_swz >> 10, n_swz, b_mip >> 10, b_rows >> 10, n_rows, b_npot >> 10, n_npot, b_big >> 10, n_big, b_pal >> 10, n_pal);
    rw_res_report();
}
