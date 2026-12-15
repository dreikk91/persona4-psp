#ifndef P4_PARTICLE_ANIMATED_H
#define P4_PARTICLE_ANIMATED_H

#include "vu0.h"

typedef struct { P4Reg color, product, scale, transfer; } AnimatedColorState;

static AnimatedColorState animated_color_state(void)
{
    AnimatedColorState state = { p4vu.vf[11], p4vu.vf[10], p4vu.vf[2], p4vu.r[2] };
    return state;
}

static void animated_color_restore(const AnimatedColorState *state)
{
    p4vu.vf[11] = state->color; p4vu.vf[10] = state->product;
    p4vu.vf[2] = state->scale; p4vu.r[2] = state->transfer;
}

static int animated_color_regular(float scale, float bytes)
{
    union { float f; unsigned u; } s, b;
    s.f = scale; b.f = bytes;
    /* Keep exceptional, negative and tiny scales on the original VU/MMI path. */
    return !(p4vu.r[0].w[0] | p4vu.r[0].w[1] | p4vu.r[0].w[2] | p4vu.r[0].w[3]) &&
        s.u <= 0x3f800000u && (!s.u || s.u >= 0x322bcc77u) &&
        b.u <= 0x437f0000u && (!b.u || b.u >= 0x322bcc77u);
}

/* P3P 002c89a8 kind 2: native per-channel multiply and byte packing, retaining P4's intermediate state. */
static unsigned animated_color_native(unsigned particle, unsigned animation, float scale, float bytes)
{
    unsigned packed = 0;
    int i;
    for (i = 0; i < 4; i++) {
        float p = (float)(particle >> (i * 8) & 255) * scale;
        float a = (float)(animation >> (i * 8) & 255) * scale;
        float product = a * p;
        int value = (int)(product * bytes);
        p4vu.vf[11].f[i] = p;
        p4vu.vf[10].s[i] = value;
        packed |= ((unsigned)value & 255) << (i * 8);
    }
    __builtin_memset(&p4vu.vf[2], 0, 16);
    __builtin_memcpy(&p4vu.vf[2].w[0], &bytes, 4);
    __builtin_memcpy(&p4vu.r[2].w[0], &scale, 4);
    p4vu.r[2].w[1] = 0;
    p4vu.r[2].w[2] = animation >> 16 & 255;
    p4vu.r[2].w[3] = animation >> 24;
    return packed;
}

/* Same unpack, normalize, multiply and truncate stages as the retained game blocks. */
static unsigned animated_color_reference(unsigned particle, unsigned animation, float scale, float bytes)
{
    P4Reg packed = { {0} };
    int pass;
    for (pass = 0; pass < 2; pass++) {
        unsigned word = pass ? animation : particle;
        P4Reg *out = &p4vu.vf[pass ? 10 : 11];
        p4_lw(&p4vu.r[2], (const char *)&word);
        p4_pextlb(&p4vu.r[2], &p4vu.r[0], &p4vu.r[2]);
        p4_pextlh(&p4vu.r[2], &p4vu.r[0], &p4vu.r[2]);
        *out = p4vu.r[2];
        p4_vitof(15, out, out);
        p4_float_to_reg(&p4vu.r[2], scale);
        p4vu.vf[2] = p4vu.r[2];
        p4_vop(2, 15, out, out, &p4vu.vf[2], 0);
    }
    p4_vop(2, 15, &p4vu.vf[10], &p4vu.vf[10], &p4vu.vf[11], -1);
    p4_float_to_reg(&packed, bytes);
    p4vu.vf[2] = packed;
    p4_vop(2, 15, &p4vu.vf[10], &p4vu.vf[10], &p4vu.vf[2], 0);
    p4_vftoi(15, &p4vu.vf[10], &p4vu.vf[10]);
    packed = p4vu.vf[10];
    p4_ppach(&packed, &p4vu.r[0], &packed);
    p4_ppacb(&packed, &p4vu.r[0], &packed);
    return packed.w[0];
}

#endif
