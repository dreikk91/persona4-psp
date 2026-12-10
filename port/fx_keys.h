#ifndef P4_FX_KEYS_H
#define P4_FX_KEYS_H
/* b823 p4_fx_keys: particle key samples memoised per emitter (included by rwsky.c).

   mdlEffectSampleKeyState (FUN_0048B220, mdlEffect_inferred_0048a980.c) gives a particle its colour, size and angle from
   the emitter's key blocks (colour 0x2C, opacity 0x50, size 0x60, angle 0x8C) for its age. The result depends only on
   those blocks, the lifetime and the age: every particle of an emitter at the same age gets the same three words. The
   PS2 code samples them for every particle every tick through emulated VU0 and MMI work (packed colour blend, three
   segment interpolations). Heaven's orbit emitter (field model 102, ~65 particles) runs it ~65 times a tick, about a
   third of its 2 ms a tick (memory p4-flat-bones: 0.29 M cycles a frame).
   Here the first particle of an emitter at an age runs the original function (census FIXES) and its three words are
   kept; later particles at that age copy them. The key blocks are compared with the kept copy once a tick per emitter
   (they are parameters, rarely rewritten; a change drops the emitter's samples). Angle mode 2 (the angle follows the
   screen-space motion) is never memoised. Exact: the stored words are the original function's own output.
   0: the original function for every particle, as before b823. */
int p4_fx_keys = 1;
enum { FXK_SLOTS = 16, FXK_FIRST = 0x2C, FXK_END = 0xBC, FXK_MAX_LIFE = 1024 };
typedef struct { unsigned colour; float size, angle; } FxKeyValue;
typedef struct {
    const unsigned char *params;
    unsigned tick, life, used;
    unsigned char snap[FXK_END - FXK_FIRST];
    unsigned *have; /* one bit an age */
    FxKeyValue *value;
} FxKeySlot;
static FxKeySlot *fxk;
static unsigned fxk_hits, fxk_stores, fxk_drops, fxk_evicts, fxk_skipped;

static int fxk_life(const unsigned char *params, int frame)
{
    int life = *(const int *)(params + 0xB8);
    if (params[0x9C] == 2 || life <= 0 || life > FXK_MAX_LIFE || frame < 0 || frame >= life)
        return 0;
    return life;
}
/* the slot is good for this tick: its copy of the key blocks still matches (checked once a tick) */
static int fxk_fresh(FxKeySlot *s, const unsigned char *params, int life)
{
    if (s->tick == p4_anim_tick)
        return 1;
    s->tick = p4_anim_tick;
    if ((unsigned)life == s->life && !memcmp(s->snap, params + FXK_FIRST, sizeof s->snap))
        return 1;
    if ((unsigned)life > s->life) {
        free(s->have), free(s->value);
        s->have = calloc((life + 31) / 32, 4);
        s->value = malloc(life * sizeof *s->value);
        if (!s->have || !s->value) {
            free(s->have), free(s->value);
            s->have = 0, s->value = 0, s->life = 0, s->params = 0;
            return 0;
        }
    } else
        memset(s->have, 0, (life + 31) / 32 * 4);
    s->life = life;
    memcpy(s->snap, params + FXK_FIRST, sizeof s->snap);
    fxk_drops++;
    return 1;
}
/* b824 p4_fx_tilt: the orbit emitter's per-particle tilt (mdlEffect_inferred_0048d8c0.c, census FIXES). Every tick each
   live particle runs effMiscRotateXVU(tiltX), effMiscRotateYVU(tiltY) and effMiscCombineRotationVU: four cosf/sinf and
   sixteen emulated VU0 multiply-adds for a matrix that depends only on the particle's two tilt angles, set once at
   spawn. Here the registers those three calls leave (vf24..vf31 and ACC) are kept per pair of angle bits and copied
   back when the same pair comes again (b825: keyed by the particle state pointer only 27% were kept on the run). Exact: the kept
   words are the calls' own output. 0: the three calls every tick, as before b824. */
#include "vu0.h"
int p4_fx_tilt = 1;
enum { FXT_SLOTS = 256 };
typedef struct { const float *state; unsigned tx, ty; P4Reg r[9]; } FxTilt;
static FxTilt *fxt;
static unsigned fxt_hits, fxt_runs;
void effMiscRotateXVU(float);
void effMiscRotateYVU(float);
void effMiscCombineRotationVU(void);
void p4_fx_tilt_apply(const float *state, float tilt_x, float tilt_y)
{
    unsigned tx, ty;
    __builtin_memcpy(&tx, &tilt_x, 4), __builtin_memcpy(&ty, &tilt_y, 4);
    if (!p4_fx_tilt || (!fxt && !(fxt = calloc(FXT_SLOTS, sizeof *fxt)))) {
        effMiscRotateXVU(tilt_x), effMiscRotateYVU(tilt_y), effMiscCombineRotationVU();
        return;
    }
    FxTilt *e = &fxt[(tx * 2654435761u ^ ty * 40503u) >> 24];    if (e->state && e->tx == tx && e->ty == ty) {
        __builtin_memcpy(&p4vu.vf[24], e->r, 8 * sizeof(P4Reg));
        p4vu.acc = e->r[8];
        fxt_hits++;
        return;
    }
    effMiscRotateXVU(tilt_x), effMiscRotateYVU(tilt_y), effMiscCombineRotationVU();
    e->state = state, e->tx = tx, e->ty = ty;
    __builtin_memcpy(e->r, &p4vu.vf[24], 8 * sizeof(P4Reg));
    e->r[8] = p4vu.acc;
    fxt_runs++;
}
static void fxk_report(void);
int p4_fx_keys_take(unsigned char *particle, unsigned char *params, int frame)
{
#ifdef P4_HW_PROFILE
    fxk_report();
#endif
    if (!p4_fx_keys || !fxk) {
        fxk_skipped++;
        return 0;
    }
    int life = fxk_life(params, frame);
    if (!life)
        return 0;
    for (int i = 0; i < FXK_SLOTS; i++) {
        FxKeySlot *s = &fxk[i];
        if (s->params != params)
            continue;
        if (!fxk_fresh(s, params, life) || !(s->have[frame >> 5] & 1u << (frame & 31)))
            return 0;
        const FxKeyValue *v = &s->value[frame];
        *(unsigned *)(particle + 0x14) = v->colour;
        *(float *)(particle + 0x18) = v->size;
        *(float *)(particle + 0x1C) = v->angle;
        s->used = p4_anim_tick;
        fxk_hits++;
        return 1;
    }
    return 0;
}
void p4_fx_keys_put(unsigned char *particle, unsigned char *params, int frame)
{
    if (!p4_fx_keys)
        return;
    if (!fxk && !(fxk = calloc(FXK_SLOTS, sizeof *fxk)))
        return;
    int life = fxk_life(params, frame);
    if (!life)
        return;
    FxKeySlot *s = 0, *old = &fxk[0];
    for (int i = 0; i < FXK_SLOTS && !s; i++) {
        if (fxk[i].params == params)
            s = &fxk[i];
        else if ((int)(fxk[i].used - old->used) < 0 || !fxk[i].params)
            old = &fxk[i];
    }
    if (!s) { /* the slot used least recently takes the new emitter */
        s = old;
        if (s->params)
            fxk_evicts++;
        s->params = params, s->tick = p4_anim_tick - 1;
        s->snap[0] = ~params[FXK_FIRST]; /* never matches: fxk_fresh starts the slot over */
    }
    if (!fxk_fresh(s, params, life))
        return;
    FxKeyValue *v = &s->value[frame];
    v->colour = *(const unsigned *)(particle + 0x14);
    v->size = *(const float *)(particle + 0x18);
    v->angle = *(const float *)(particle + 0x1C);
    s->have[frame >> 5] |= 1u << (frame & 31);
    s->used = p4_anim_tick;
    fxk_stores++;
}
#ifdef P4_HW_PROFILE
static void fxk_report(void)
{
    static unsigned last;
    if (p4_anim_tick - last < 256)
        return;
    last = p4_anim_tick;
    p4_log("fx keys %d per 256 ticks: copied %u sampled %u, key changes %u, evicted %u, off %u; tilt %d kept %u run %u\n",
           p4_fx_keys, fxk_hits, fxk_stores, fxk_drops, fxk_evicts, fxk_skipped, p4_fx_tilt, fxt_hits, fxt_runs);
    fxt_hits = fxt_runs = 0;
    fxk_hits = fxk_stores = fxk_drops = fxk_evicts = fxk_skipped = 0;
}
#endif
/* b827 (census FIXES in mdlEffect_inferred_00484830.c): a particle child's commit / data / scale callbacks timed by
   kind for the clock profiler (hwot 0xa0fe03KK, 04KK, 05KK); each kind's commit callback logged once. */
unsigned p4_fx_child_begin(unsigned kind, const void *fn)
{
#ifdef P4_HW_PROFILE
    static unsigned seen;
    if (kind < 32 && !(seen >> kind & 1)) {
        seen |= 1u << kind;
        p4_log("fx child kind %u commit %08x\n", kind, (unsigned)fn);
    }
    return p4_ot_begin();
#else
    (void)kind, (void)fn;
    return 0;
#endif
}
void p4_fx_child_end(unsigned t, unsigned sub)
{
#ifdef P4_HW_PROFILE
    p4_ot_end(t, 0xa0fe0000u | sub);
#else
    (void)t, (void)sub;
#endif
}
#endif
