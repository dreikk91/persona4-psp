#ifndef P4_EFFECT_MATH_H
#define P4_EFFECT_MATH_H

#include "vu0.h"

/* P3P 002bd138/002bd204/002bd48c/002bda08/002be450/002be5b4/002be718, with P4's intermediate registers retained. */
static int effect_math_regular(int kind, float x, float y, float z)
{
    /* Unusual inputs keep VU0 sanitization; ordinary quaternions/rotations cannot overflow or produce tiny products. */
    int i, n = kind == 0 ? 8 : 4;
    if (p4vu.vf[0].w[0] || p4vu.vf[0].w[1] || p4vu.vf[0].w[2] || p4vu.vf[0].w[3] != 0x3f800000u)
        return 0;
    if (kind == 3)
        return x >= -12.5f && x <= 12.5f && y >= -12.5f && y <= 12.5f && z >= -12.5f && z <= 12.5f;
    if (kind == 4 || kind == 5)
        return x >= -12.5f && x <= 12.5f;
    if (kind == 6) {
        for (i = 0; i < 32; i++) {
            unsigned bits = p4vu.vf[24 + i / 4].w[i % 4] & 0x7fffffffu;
            if (bits > 0x4b000000u || (bits && bits < 0x322bcc77u)) return 0;
        }
        return 1;
    }
    for (i = 0; i < n; i++) {
        unsigned bits = p4vu.vf[10 + i / 4].w[i % 4] & 0x7fffffffu;
        if (bits > 0x43000000u || (bits && bits < 0x322bcc77u)) return 0;
    }
    if (kind == 1 && !(p4vu.vf[10].w[0] & 0x7fffffffu) && !(p4vu.vf[10].w[1] & 0x7fffffffu) &&
        !(p4vu.vf[10].w[2] & 0x7fffffffu) && !(p4vu.vf[10].w[3] & 0x7fffffffu)) return 0;
    return 1;
}

static void effect_quat_multiply(void)
{
    P4Reg a = p4vu.vf[10], b = p4vu.vf[11];
    int i;
    for (i = 0; i < 4; i++) p4vu.vf[2].f[i] = a.f[i] * b.f[i];
    for (i = 0; i < 3; i++) {
        float acc = a.f[(i + 1) % 3] * b.f[(i + 2) % 3];
        acc = acc + b.f[i] * a.f[3];
        acc = acc + a.f[i] * b.f[3];
        p4vu.acc.f[i] = acc;
        p4vu.vf[10].f[i] = acc - b.f[(i + 1) % 3] * a.f[(i + 2) % 3];
    }
    p4vu.acc.f[3] = a.f[3] * b.f[3];
    p4vu.acc.f[3] = p4vu.acc.f[3] - p4vu.vf[2].f[0];
    p4vu.acc.f[3] = p4vu.acc.f[3] - p4vu.vf[2].f[1];
    p4vu.vf[10].f[3] = p4vu.acc.f[3] - p4vu.vf[2].f[2];
}

static void effect_quat_normalize(void)
{
    int i;
    for (i = 0; i < 4; i++) p4vu.vf[2].f[i] = p4vu.vf[10].f[i] * p4vu.vf[10].f[i];
    p4vu.acc.f[3] = p4vu.vf[2].f[3] + p4vu.vf[2].f[0];
    p4vu.acc.f[3] = p4vu.acc.f[3] + p4vu.vf[2].f[1];
    p4vu.vf[3].f[3] = p4vu.acc.f[3] + p4vu.vf[2].f[2];
    p4vu.q = 1.0f / __builtin_sqrtf(p4vu.vf[3].f[3]);
    for (i = 0; i < 4; i++) p4vu.vf[10].f[i] *= p4vu.q;
}

static void effect_quat_basis(void)
{
    P4Reg q = p4vu.vf[10];
    int i;
    for (i = 0; i < 3; i++) p4vu.vf[1].f[i] = 1;
    for (i = 0; i < 4; i++) p4vu.vf[2].f[i] = q.f[i] + q.f[i];
    for (i = 0; i < 4; i++) {
        p4vu.vf[3].f[i] = q.f[i] * p4vu.vf[2].f[i];
        p4vu.vf[4].f[i] = q.f[i] * p4vu.vf[2].f[1];
        p4vu.vf[5].f[i] = q.f[i] * p4vu.vf[2].f[2];
        p4vu.vf[6].f[i] = q.f[i] * p4vu.vf[2].f[0];
    }
    p4vu.acc.f[0] = 1 - p4vu.vf[3].f[1];
    p4vu.vf[28].f[0] = p4vu.acc.f[0] - p4vu.vf[3].f[2];
    p4vu.acc.f[1] = 1 - p4vu.vf[3].f[0];
    p4vu.vf[29].f[1] = p4vu.acc.f[1] - p4vu.vf[3].f[2];
    p4vu.acc.f[2] = 1 - p4vu.vf[3].f[0];
    p4vu.vf[30].f[2] = p4vu.acc.f[2] - p4vu.vf[3].f[1];
    p4vu.acc.f[1] = p4vu.vf[4].f[0];
    p4vu.vf[28].f[1] = p4vu.acc.f[1] - p4vu.vf[5].f[3];
    p4vu.vf[29].f[0] = p4vu.vf[4].f[0] + p4vu.vf[5].f[3];
    p4vu.vf[30].f[0] = p4vu.vf[5].f[0] - p4vu.vf[4].f[3];
    p4vu.acc.f[2] = p4vu.vf[5].f[0];
    p4vu.vf[28].f[2] = p4vu.acc.f[2] + p4vu.vf[4].f[3];
    p4vu.acc.f[2] = p4vu.vf[5].f[1];
    p4vu.vf[29].f[2] = p4vu.acc.f[2] - p4vu.vf[6].f[3];
    p4vu.vf[30].f[1] = p4vu.vf[5].f[1] + p4vu.vf[6].f[3];
    p4vu.vf[28].f[3] = p4vu.vf[29].f[3] = p4vu.vf[30].f[3] = 0;
    p4vu.vf[31] = p4vu.vf[0];
}

static void effect_sincos(float angle, float *c, float *s)
{
#ifdef __mips__
    union { unsigned u; float f; } a, co, si;
    a.f = angle;
    __asm__ volatile("mtv %2, S700\n vcst.s S701, VFPU_2_PI\n vmul.s S700, S700, S701\n"
                     "vcos.s S702, S700\n vsin.s S703, S700\n mfv %0, S702\n mfv %1, S703\n"
                     : "=r"(co.u), "=r"(si.u) : "r"(a.u));
    *c = co.f; *s = si.f;
#else
    extern float cosf(float), sinf(float);
    *c = cosf(angle); *s = sinf(angle);
#endif
}

/* P3P 002bda08, retaining P4's expression order and changing only VF10. */
static void effect_euler_quat(float x, float y, float z)
{
    float cx, sx, cy, sy, cz, sz;
    effect_sincos(-x * 0.5f, &cx, &sx);
    effect_sincos(-y * 0.5f, &cy, &sy);
    effect_sincos(-z * 0.5f, &cz, &sz);
    p4vu.vf[10].f[0] = cx * (sz * sy) + sx * (cz * cy);
    p4vu.vf[10].f[1] = cx * (cz * sy) - sx * (sz * cy);
    p4vu.vf[10].f[2] = cx * (sz * cy) + sx * (cz * sy);
    p4vu.vf[10].f[3] = cx * (cz * cy) - sx * (sz * sy);
}

static void effect_rotate_x(float angle)
{
    float c, s;
    effect_sincos(angle, &c, &s);
    p4vu.vf[28].f[0] = 1.0f; p4vu.vf[28].f[1] = 0.0f; p4vu.vf[28].f[2] = 0.0f; p4vu.vf[28].f[3] = 0.0f;
    p4vu.vf[29].f[0] = 0.0f; p4vu.vf[29].f[1] = c;    p4vu.vf[29].f[2] = s;    p4vu.vf[29].f[3] = 0.0f;
    p4vu.vf[30].f[0] = 0.0f; p4vu.vf[30].f[1] = -s;   p4vu.vf[30].f[2] = c;    p4vu.vf[30].f[3] = 0.0f;
    p4vu.vf[31].f[0] = 0.0f; p4vu.vf[31].f[1] = 0.0f; p4vu.vf[31].f[2] = 0.0f; p4vu.vf[31].f[3] = 1.0f;
}

static void effect_rotate_y(float angle)
{
    float c, s;
    effect_sincos(angle, &c, &s);
    p4vu.vf[24].f[0] = c;    p4vu.vf[24].f[1] = 0.0f; p4vu.vf[24].f[2] = -s;   p4vu.vf[24].f[3] = 0.0f;
    p4vu.vf[25].f[0] = 0.0f; p4vu.vf[25].f[1] = 1.0f; p4vu.vf[25].f[2] = 0.0f; p4vu.vf[25].f[3] = 0.0f;
    p4vu.vf[26].f[0] = s;    p4vu.vf[26].f[1] = 0.0f; p4vu.vf[26].f[2] = c;    p4vu.vf[26].f[3] = 0.0f;
    p4vu.vf[27].f[0] = 0.0f; p4vu.vf[27].f[1] = 0.0f; p4vu.vf[27].f[2] = 0.0f; p4vu.vf[27].f[3] = 1.0f;
}

static void effect_combine_rotation(void)
{
    P4Reg a0 = p4vu.vf[24], a1 = p4vu.vf[25], a2 = p4vu.vf[26], a3 = p4vu.vf[27];
    int r, k;
    for (r = 0; r < 4; r++) {
        P4Reg b = p4vu.vf[28 + r];
        for (k = 0; k < 4; k++) {
            float acc = a0.f[k] * b.f[0];
            acc = acc + a1.f[k] * b.f[1];
            acc = acc + a2.f[k] * b.f[2];
            p4vu.acc.f[k] = acc;
            p4vu.vf[28 + r].f[k] = acc + a3.f[k] * b.f[3];
        }
    }
}

/* P3P FUN_002bfb98: axis-angle rotation matrix with VFPU sin/cos and native normalization. */
static int effect_axis_angle_matrix(float angle, const float *axis, float *matrix)
{
    unsigned bits;
    float ax = axis[0], ay = axis[1], az = axis[2];
    if (p4vu.vf[0].w[0] || p4vu.vf[0].w[1] || p4vu.vf[0].w[2] || p4vu.vf[0].w[3] != 0x3f800000u)
        return 0;
    if (!(angle >= -12.5f && angle <= 12.5f))
        return 0;
    for (int i = 0; i < 3; i++) {
        __builtin_memcpy(&bits, &axis[i], 4);
        bits &= 0x7fffffffu;
        if (bits > 0x4b000000u || (bits && bits < 0x322bcc77u))
            return 0;
    }
    float len2 = ax * ax + ay * ay + az * az;
    if (!(len2 > 0.0f))
        return 0;
    float inv = 1.0f / __builtin_sqrtf(len2);
    float x = ax * inv, y = ay * inv, z = az * inv;
    float c, s;
    effect_sincos(angle, &c, &s);
    float omc = 1.0f - c;
    float xx = x * x, yy = y * y, zz = z * z;
    float xy = x * y * omc, xz = x * z * omc, yz = y * z * omc;
    float xs = x * s, ys = y * s, zs = z * s;
    matrix[0]  = xx + (1.0f - xx) * c; matrix[1]  = zs + xy;            matrix[2]  = xz - ys;            matrix[3]  = 0.0f;
    matrix[4]  = xy - zs;              matrix[5]  = yy + (1.0f - yy) * c; matrix[6]  = xs + yz;            matrix[7]  = 0.0f;
    matrix[8]  = ys + xz;              matrix[9]  = yz - xs;            matrix[10] = zz + (1.0f - zz) * c; matrix[11] = 0.0f;
    matrix[12] = 0.0f;                 matrix[13] = 0.0f;               matrix[14] = 0.0f;                 matrix[15] = 1.0f;
    p4vu.vf[10].f[0] = x; p4vu.vf[10].f[1] = y; p4vu.vf[10].f[2] = z; p4vu.vf[10].f[3] = axis[3];
    p4vu.vf[2].f[0] = ax * ax; p4vu.vf[2].f[1] = ay * ay; p4vu.vf[2].f[2] = az * az; p4vu.vf[2].f[3] = len2;
    p4vu.acc.f[3] = ax * ax + ay * ay;
    p4vu.q = inv;
    return 1;
}

static void effect_math_native(int kind, float x, float y, float z)
{
    if (kind == 0) effect_quat_multiply();
    else if (kind == 1) effect_quat_normalize();
    else if (kind == 2) effect_quat_basis();
    else if (kind == 3) effect_euler_quat(x, y, z);
    else if (kind == 4) effect_rotate_x(x);
    else if (kind == 5) effect_rotate_y(x);
    else effect_combine_rotation();
}

/* Native Catmull-Rom / Hermite spline for mdlEffectCatmullRomVU (mdlEffect.c:1356).
   Replaces 45 interpreted VU0 ops per call (2,471 calls/frame in Shuffle Time). */
static int effect_catmull_rom_regular(float progress, const float *pts)
{
    unsigned bits;
    int i, k;
    __builtin_memcpy(&bits, &progress, 4);
    bits &= 0x7fffffffu;
    if (bits > 0x42000000u || (bits && bits < 0x00800000u)) return 0;
    for (i = 0; i < 4; i++) {
        for (k = 0; k < 3; k++) {
            __builtin_memcpy(&bits, &pts[i * 4 + k], 4);
            bits &= 0x7fffffffu;
            if (bits > 0x58000000u || (bits && bits < 0x00800000u)) return 0;
        }
    }
    return 1;
}

static void effect_catmull_rom(float progress, const float *pts)
{
    float sq = progress * progress;
    float cu = sq * progress;
    float c0 = cu * 2.0f - sq * 3.0f + 1.0f;
    float c1 = progress + (cu - sq * 2.0f);
    float c2 = cu - sq;
    float c3 = cu * -2.0f + sq * 3.0f;
    const float *p0 = pts, *p1 = pts + 4, *p2 = pts + 8, *p3 = pts + 12;
    int k;
    for (k = 0; k < 3; k++) {
        float d10 = p1[k] - p0[k];
        float d21 = p2[k] - p1[k];
        float d32 = p3[k] - p2[k];
        float m1 = (d21 + d10) * 0.5f;
        float m2 = (d32 + d21) * 0.5f;
        float acc = c0 * p1[k];
        acc = acc + c1 * m1;
        acc = acc + c2 * m2;
        p4vu.vf[12].f[k] = acc;
        p4vu.vf[11].f[k] = p2[k];
        p4vu.vf[10].f[k] = c3 * p2[k] + acc;
    }
    p4vu.vf[10].f[3] = 0.0f;
    p4vu.vf[11].f[3] = p2[3];
    p4vu.vf[12].f[3] = 0.0f;
}

/* Native trail color step + RGBA byte pack for mdlEffect_inferred_0048a980.c:616-631 & :694-709. */
static int effect_trail_color_step_pack(float color[4], const float step[4], unsigned *out_packed)
{
    float next[4];
    unsigned packed = 0;
    int i;
    for (i = 0; i < 4; i++) {
        float v = color[i] + step[i];
        if (!(v >= -1000.0f && v <= 1000.0f)) return 0;
        next[i] = v;
        packed |= ((unsigned)(int)(v * 255.0f) & 0xffu) << (i * 8);
    }
    for (i = 0; i < 4; i++) color[i] = next[i];
    *out_packed = packed;
    return 1;
}

static int effect_math_same(const struct P4Vu *fast, const struct P4Vu *reference)
{
    unsigned i;
    for (i = 0; i < (sizeof fast->vf + sizeof fast->acc + sizeof fast->r + sizeof fast->q) / 4; i++) {
        union { unsigned u; float f; } a, b;
        float diff, magnitude;
        __builtin_memcpy(&a, (const char *)fast + i * 4, 4);
        __builtin_memcpy(&b, (const char *)reference + i * 4, 4);
        if (a.u == b.u) continue;
        if ((a.u & 0x7f800000u) == 0x7f800000u || (b.u & 0x7f800000u) == 0x7f800000u) return 0;
        diff = a.f - b.f;
        magnitude = b.f < 0 ? -b.f : b.f;
        if (!(diff >= -1e-4f * (1 + magnitude) && diff <= 1e-4f * (1 + magnitude))) return 0;
    }
    return 1;
}

#endif
