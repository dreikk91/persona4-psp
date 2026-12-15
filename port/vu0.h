/* VU0 and the EE's 128-bit registers as plain C, for the code tools/psp_vu0.py generates from inline assembly.
   The state is shared: the game loads a register in one asm statement and uses it in the next.
   ponytail: a function call per instruction, VFPU when effects show up in a device profile. */
#ifndef P4_VU0_H
#define P4_VU0_H

typedef union {
    unsigned w[4];
    int s[4];
    float f[4];
    unsigned short h[8];
    unsigned char b[16];
    unsigned long long d[2];
} __attribute__((aligned(16))) P4Reg;

extern struct P4Vu { P4Reg vf[32], acc, r[32]; float q; } p4vu;

/* Work counter: each translated block names its site once and adds its instruction count (rwmath.c reports).
   Only in hwdbg builds, or when the debugger sets p4_vu0_profile (from MeMeNT0xMoRii's fork). */
extern int p4_vu0_profile;
void p4_vu0_site(unsigned short *id, const char *file, int line, int ops);
#define P4_VU0_COUNT(n) do { if (p4_vu0_profile) { static unsigned short p4_vu0_id_; p4_vu0_site(&p4_vu0_id_, __FILE__, __LINE__, (n)); } } while (0)


static __inline__ void p4_load(P4Reg *r, const void *from, unsigned size)
{
    __builtin_memset(r, 0, 16);
    __builtin_memcpy(r, from, size > 16 ? 16 : size);
}

/* The VU has no Inf or NaN: overflow clamps to +-max float, and a NaN (Inf * 0, Inf - Inf) reads as 0. */
static __inline__ float p4_vu_finite(float f)
{
    unsigned u;
    __builtin_memcpy(&u, &f, 4);
    if ((u & 0x7F800000u) == 0x7F800000u) {
        u = (u & 0x007FFFFFu) ? 0 : (u & 0x80000000u) | 0x7F7FFFFFu;
        __builtin_memcpy(&f, &u, 4);
    }
    return f;
}

/* kind: 0 add, 1 sub, 2 mul, 3 ACC + s * t, 4 ACC - s * t. lane: -1 per lane, 0-3 broadcast, -2 the Q register. */
static __inline__ void p4_vop(int kind, int mask, P4Reg *d, const P4Reg *s, const P4Reg *t, int lane)
{
    float out[4];
    int i;
    for (i = 0; i < 4; i++) {
        if (!(mask >> i & 1))
            continue;
        float a = s->f[i], b = lane == -2 ? p4vu.q : t->f[lane < 0 ? i : lane];
        out[i] = kind == 0 ? a + b : kind == 1 ? a - b : kind == 2 ? a * b : kind == 3 ? p4vu.acc.f[i] + a * b : p4vu.acc.f[i] - a * b;
    }
    for (i = 0; i < 4; i++)
        if (mask >> i & 1)
            d->f[i] = p4_vu_finite(out[i]);
}

static __inline__ void p4_vmove(int mask, P4Reg *d, const P4Reg *s)
{
    int i;
    for (i = 0; i < 4; i++)
        if (mask >> i & 1)
            d->w[i] = s->w[i];
}

static __inline__ void p4_vabs(int mask, P4Reg *d, const P4Reg *s)
{
    int i;
    for (i = 0; i < 4; i++)
        if (mask >> i & 1)
            d->w[i] = s->w[i] & 0x7FFFFFFFu;
}

static __inline__ void p4_vitof(int mask, P4Reg *d, const P4Reg *s)
{
    int i;
    for (i = 0; i < 4; i++)
        if (mask >> i & 1)
            d->f[i] = (float)s->s[i];
}

static __inline__ void p4_vftoi(int mask, P4Reg *d, const P4Reg *s)
{
    int i;
    for (i = 0; i < 4; i++)
        if (mask >> i & 1) {
            float f = s->f[i];
            d->s[i] = f >= 2147483520.0f ? 0x7FFFFFFF : f <= -2147483648.0f ? (int)0x80000000 : (int)f;
        }
}

static __inline__ void p4_vopmula(const P4Reg *s, const P4Reg *t)
{
    p4vu.acc.f[0] = s->f[1] * t->f[2];
    p4vu.acc.f[1] = s->f[2] * t->f[0];
    p4vu.acc.f[2] = s->f[0] * t->f[1];
}

static __inline__ void p4_vopmsub(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    float x = p4vu.acc.f[0] - s->f[1] * t->f[2];
    float y = p4vu.acc.f[1] - s->f[2] * t->f[0];
    float z = p4vu.acc.f[2] - s->f[0] * t->f[1];
    d->f[0] = p4_vu_finite(x);
    d->f[1] = p4_vu_finite(y);
    d->f[2] = p4_vu_finite(z);
}

/* A VU divide by zero gives the largest float signed sign(a) ^ sign(b), never a NaN or a trap. */
static __inline__ float p4_divide(float a, float b)
{
    if (b != 0.0f)
        return a / b;
    return !__builtin_signbit(a) != !__builtin_signbit(b) ? -3.4028235e38f : 3.4028235e38f;
}

static __inline__ void p4_vdiv(float a, float b) { p4vu.q = p4_divide(a, b); }
static __inline__ void p4_vrsqrt(float a, float b) { p4vu.q = p4_divide(a, __builtin_sqrtf(b < 0 ? -b : b)); }
static __inline__ void p4_vsqrt(float b) { p4vu.q = __builtin_sqrtf(b < 0 ? -b : b); }

static __inline__ void p4_float_to_reg(P4Reg *d, float f)
{
    __builtin_memcpy(d, &f, 4);
    d->s[1] = d->s[0] >> 31;
}

static __inline__ void p4_lw(P4Reg *d, const char *from)
{
    __builtin_memcpy(d, from, 4);
    d->s[1] = d->s[0] >> 31;
}

static __inline__ void p4_lwu(P4Reg *d, const char *from)
{
    __builtin_memcpy(d, from, 4);
    d->w[1] = 0;
}

static __inline__ void p4_pextlb(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    P4Reg r;
    int i;
    for (i = 0; i < 8; i++) {
        r.b[2 * i] = t->b[i];
        r.b[2 * i + 1] = s->b[i];
    }
    *d = r;
}

static __inline__ void p4_pextlh(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    P4Reg r;
    int i;
    for (i = 0; i < 4; i++) {
        r.h[2 * i] = t->h[i];
        r.h[2 * i + 1] = s->h[i];
    }
    *d = r;
}

static __inline__ void p4_pextuw(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    P4Reg r;
    r.w[0] = t->w[2];
    r.w[1] = s->w[2];
    r.w[2] = t->w[3];
    r.w[3] = s->w[3];
    *d = r;
}

/* PEXEW rd, rt: words 0 and 2 change places (effectVuGetZ10 takes VF10.z this way). */
static __inline__ void p4_pexew(P4Reg *d, const P4Reg *t)
{
    P4Reg r = *t;
    r.w[0] = t->w[2];
    r.w[2] = t->w[0];
    *d = r;
}

static __inline__ void p4_ppach(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    P4Reg r;
    int i;
    for (i = 0; i < 4; i++) {
        r.h[i] = t->h[2 * i];
        r.h[4 + i] = s->h[2 * i];
    }
    *d = r;
}

static __inline__ void p4_ppacb(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    P4Reg r;
    int i;
    for (i = 0; i < 8; i++) {
        r.b[i] = t->b[2 * i];
        r.b[8 + i] = s->b[2 * i];
    }
    *d = r;
}

static __inline__ void p4_pcpyld(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    unsigned long long low = t->d[0], high = s->d[0];
    d->d[0] = low;
    d->d[1] = high;
}

static __inline__ void p4_pcpyud(P4Reg *d, const P4Reg *s, const P4Reg *t)
{
    unsigned long long low = s->d[1], high = t->d[1];
    d->d[0] = low;
    d->d[1] = high;
}

static __inline__ void p4_prot3w(P4Reg *d, const P4Reg *t)
{
    P4Reg r;
    r.w[0] = t->w[1];
    r.w[1] = t->w[2];
    r.w[2] = t->w[0];
    r.w[3] = t->w[3];
    *d = r;
}

static __inline__ void p4_or(P4Reg *d, const P4Reg *s, const P4Reg *t) { d->d[0] = s->d[0] | t->d[0]; }
static __inline__ void p4_and(P4Reg *d, const P4Reg *s, const P4Reg *t) { d->d[0] = s->d[0] & t->d[0]; }
static __inline__ void p4_daddu(P4Reg *d, const P4Reg *s, const P4Reg *t) { d->d[0] = s->d[0] + t->d[0]; }
static __inline__ void p4_dsll32(P4Reg *d, const P4Reg *t) { d->d[0] = t->d[0] << 32; }
static __inline__ void p4_dsrl32(P4Reg *d, const P4Reg *t) { d->d[0] = t->d[0] >> 32; }

/* Native fused helpers for the most frequent VU0 idioms in battle polygon effects (P3P sdfVu0Macro.h equivalents):
   3D normalize, RGBA byte unpack to float, and float RGBA scale+pack to bytes. Preserve exact VU0 register state. */
static __inline__ void p4_vu_norm3(P4Reg *v, P4Reg *tmp)
{
    float x = v->f[0], y = v->f[1], z = v->f[2];
    float x2 = p4_vu_finite(x * x), y2 = p4_vu_finite(y * y), z2 = p4_vu_finite(z * z);
    float w0 = p4vu.vf[0].f[3];
    float acc = p4_vu_finite(p4_vu_finite(w0 * x2) + w0 * y2);
    float len2 = p4_vu_finite(acc + w0 * z2);
    float q = p4_divide(w0, __builtin_sqrtf(len2 < 0 ? -len2 : len2));
    tmp->f[0] = x2; tmp->f[1] = y2; tmp->f[2] = z2; tmp->f[3] = len2;
    p4vu.acc.f[3] = acc;
    p4vu.q = q;
    v->f[0] = p4_vu_finite(x * q);
    v->f[1] = p4_vu_finite(y * q);
    v->f[2] = p4_vu_finite(z * q);
}

static __inline__ void p4_vu_unpack_rgba(P4Reg *dst, P4Reg *gpr)
{
    unsigned w = gpr->w[0];
    unsigned b0 = w & 0xffu, b1 = (w >> 8) & 0xffu, b2 = (w >> 16) & 0xffu, b3 = w >> 24;
    gpr->w[0] = b0; gpr->w[1] = b1; gpr->w[2] = b2; gpr->w[3] = b3;
    dst->f[0] = (float)(int)b0;
    dst->f[1] = (float)(int)b1;
    dst->f[2] = (float)(int)b2;
    dst->f[3] = (float)(int)b3;
}

static __inline__ void p4_vu_pack_rgba(P4Reg *src, const P4Reg *scale, P4Reg *gpr)
{
    float sc = scale->f[0];
    unsigned packed = 0;
    int i;
    for (i = 0; i < 4; i++) {
        float f = p4_vu_finite(src->f[i] * sc);
        int iv = f >= 2147483520.0f ? 0x7FFFFFFF : f <= -2147483648.0f ? (int)0x80000000 : (int)f;
        src->s[i] = iv;
        packed |= ((unsigned)iv & 0xffu) << (i * 8);
    }
    gpr->w[0] = packed;
    gpr->w[1] = 0;
    gpr->w[2] = 0;
    gpr->w[3] = 0;
}

static __inline__ void p4_vu_mul3(int mask, P4Reg *d, const P4Reg *m0, const P4Reg *m1, const P4Reg *m2, const P4Reg *v)
{
    float vx = v->f[0], vy = v->f[1], vz = v->f[2];
    int i;
    for (i = 0; i < 4; i++) {
        if (!(mask >> i & 1))
            continue;
        float acc = p4_vu_finite(p4_vu_finite(m0->f[i] * vx) + m1->f[i] * vy);
        p4vu.acc.f[i] = acc;
        d->f[i] = p4_vu_finite(acc + m2->f[i] * vz);
    }
}

static __inline__ void p4_vu_cross(P4Reg *d, const P4Reg *a, const P4Reg *b)
{
    float ax = a->f[0], ay = a->f[1], az = a->f[2];
    float bx = b->f[0], by = b->f[1], bz = b->f[2];
    float a0 = ay * bz, a1 = az * bx, a2 = ax * by;
    p4vu.acc.f[0] = a0;
    p4vu.acc.f[1] = a1;
    p4vu.acc.f[2] = a2;
    d->f[0] = p4_vu_finite(a0 - by * az);
    d->f[1] = p4_vu_finite(a1 - bz * ax);
    d->f[2] = p4_vu_finite(a2 - bx * ay);
}

static __inline__ void p4_vu_lerp(P4Reg *v10, const P4Reg *v11, const P4Reg *v2, P4Reg *v3)
{
    float t = v2->f[0];
    float omt = p4_vu_finite(p4vu.vf[0].f[3] - t);
    int i;
    v3->f[3] = omt;
    for (i = 0; i < 4; i++) {
        float acc = p4_vu_finite(v11->f[i] * t);
        p4vu.acc.f[i] = acc;
        v10->f[i] = p4_vu_finite(acc + v10->f[i] * omt);
    }
}

#endif
