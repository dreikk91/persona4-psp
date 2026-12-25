/* The VU0 math of RenderWare and the game, in plain C. VFPU when a profile on the device says so. */
#include "vu0.h"

typedef struct { float x, y, z; unsigned flags; } Row;
typedef struct { Row right, up, at, pos; } Matrix; /* 64 bytes, rows like RwMatrix */

#define ROTATE(out, m, in) do { \
    (out).x = (m).x * (in)->right.x + (m).y * (in)->up.x + (m).z * (in)->at.x; \
    (out).y = (m).x * (in)->right.y + (m).y * (in)->up.y + (m).z * (in)->at.y; \
    (out).z = (m).x * (in)->right.z + (m).y * (in)->up.z + (m).z * (in)->at.z; \
} while (0)

/* out = a * b. RenderWare keeps two words of flags: the result has lost identity and may have lost orthonormality. */
#ifdef P4_HW_PROFILE
extern int p4_frame_census;
#else
#define p4_frame_census 0
#endif
void p4_fc_matrix_note(const void *out, const void *a, const void *b, unsigned ra); /* hanim.h, b358 census */
unsigned char *RwMatrixMultiply(unsigned char *out_, unsigned char *a_, unsigned char *b_)
{
    if (p4_frame_census)
        p4_fc_matrix_note(out_, a_, b_, (unsigned)__builtin_return_address(0));
    Matrix *out = (Matrix *)out_, *a = (Matrix *)a_, *b = (Matrix *)b_;
    /* The PS2 loads both inputs before it writes: out may be a or b (fix from MeMeNT0xMoRii's fork). */
    unsigned flags = a->right.flags & b->right.flags;
    Matrix r;
    ROTATE(r.right, a->right, b);
    ROTATE(r.up, a->up, b);
    ROTATE(r.at, a->at, b);
    ROTATE(r.pos, a->pos, b);
    r.pos.x += b->pos.x;
    r.pos.y += b->pos.y;
    r.pos.z += b->pos.z;
    out->right.x = r.right.x; out->right.y = r.right.y; out->right.z = r.right.z;
    out->up.x = r.up.x; out->up.y = r.up.y; out->up.z = r.up.z;
    out->at.x = r.at.x; out->at.y = r.at.y; out->at.z = r.at.z;
    out->pos.x = r.pos.x; out->pos.y = r.pos.y; out->pos.z = r.pos.z;
    out->right.flags = flags;
    return out_;
}

/* The three in-register forms the sky driver keeps in rw/baskytran.c. */
void matrixASMMult(unsigned char *out_, unsigned char *a_, unsigned char *b_)
{
    Matrix *out = (Matrix *)out_, *a = (Matrix *)a_, *b = (Matrix *)b_;
    unsigned flags = out->right.flags;
    Matrix r;
    ROTATE(r.right, a->right, b);
    ROTATE(r.up, a->up, b);
    ROTATE(r.at, a->at, b);
    ROTATE(r.pos, a->pos, b);
    r.pos.x += b->pos.x;
    r.pos.y += b->pos.y;
    r.pos.z += b->pos.z;
    out->right.x = r.right.x; out->right.y = r.right.y; out->right.z = r.right.z;
    out->up.x = r.up.x; out->up.y = r.up.y; out->up.z = r.up.z;
    out->at.x = r.at.x; out->at.y = r.at.y; out->at.z = r.at.z;
    out->pos.x = r.pos.x; out->pos.y = r.pos.y; out->pos.z = r.pos.z;
    out->right.flags = flags;
}

typedef struct { float x, y, z; } V3;

static V3 rotate(const V3 *v, const Matrix *m)
{
    V3 out;
    ROTATE(out, *v, m);
    return out;
}

unsigned char *vectorASMMultVectorSingle(unsigned char *out, unsigned char *in, unsigned char *m)
{
    *(V3 *)out = rotate((V3 *)in, (Matrix *)m);
    return out;
}

unsigned char *vectorASMMultPoints(unsigned char *out_, unsigned char *in_, int count, unsigned char *m_)
{
    V3 *out = (V3 *)out_, *in = (V3 *)in_;
    Matrix *m = (Matrix *)m_;
    for (int i = 0; i < count; i++) {
        V3 v = rotate(&in[i], m);
        out[i].x = v.x + m->pos.x;
        out[i].y = v.y + m->pos.y;
        out[i].z = v.z + m->pos.z;
    }
    return out_;
}

unsigned char *vectorASMMultPointSingle(unsigned char *out, unsigned char *in, unsigned char *m)
{
    return vectorASMMultPoints(out, in, 1, m);
}

/* VF0 always reads as (0, 0, 0, 1). */
struct P4Vu p4vu = { .vf = { { .f = { 0, 0, 0, 1 } } } };

/* The EE's soft-float doubles: game code only ever wraps a float, calls one of these and unwraps it, so "double" here
   is a float's bits in the one register the callers pass. */
#include <math.h>
/* Head-look controllers call the EE atan2f directly; a missing-call stub cannot return a float. */
/* y + 0.0f turns -0 into +0: a heading straight behind must read +180 both from a target and from a quaternion-rotated
   forward vector, or btlUnit's turn sees a 360-degree gap, wraps it to a zero step and the battle waits forever. */
/* The same at a hair off the axis: a quaternion turned 180 degrees by the PSP's cosf (w = -4.4e-8) rotates forward to
   x = -8.7e-8, atan2 says -180 against the target's +180 and the first battle's unit never finishes its turn. */
float func_004494b8(float y, float x)
{
    if (fabsf(y) <= fabsf(x) * 1e-6f)
        y = 0.0f;
    return atan2f(y + 0.0f, x);
}
/* b215 acosf (the EE libm's, func_00448d10, reached through func_0044b920). The EE's FPU rounds toward zero, so a
   normalised vector never has a component above 1; the PSP rounds to nearest and gives 1.0000001 now and then, and
   acosf answers NaN ((x - x) / (x - x); on the EE that is the largest float, and the look-at's angle loops would never
   end, so the EE never gets there). The head look-at (mdlUpdateHierarchyPose) took acos of such a component: the
   head's rotation went NaN and stayed, a headless party member in battle (b155-b214). Inputs are clamped to [-1, 1];
   inside the range the retail body runs as before. */
unsigned p4_acos_clamped;
float p4r_00448d10(float x);
float func_00448d10(float x)
{
    if (x > 1.0f)
        x = 1.0f, p4_acos_clamped++;
    else if (x < -1.0f)
        x = -1.0f, p4_acos_clamped++;
    return p4r_00448d10(x);
}
/* RwV3dTransformVectors' VU0 body: rotate count packed vectors by the matrix's right/up/at rows, no translation. */
float *func_00402570(float *out, const float *in, int count, const float *m)
{
    float *result = out;
    for (; count > 0; count--, in += 3, out += 3) {
        float x = in[0], y = in[1], z = in[2];
        out[0] = x * m[0] + y * m[4] + z * m[8];
        out[1] = x * m[1] + y * m[5] + z * m[9];
        out[2] = x * m[2] + y * m[6] + z * m[10];
    }
    return result;
}
typedef union { float f; int bits; } Soft;
static inline float unwrap(int bits) { Soft s; s.bits = bits; return s.f; }
static inline int wrap(float f) { Soft s; s.f = f; return s.bits; }

int fptodp(float f) { return wrap(f); }
float dptofp(int bits) { return unwrap(bits); }
int func_0044b310(int x) { return x & 0x7fffffff; }                        /* fabs */
int func_004470f0(int x) { return wrap(acosf(unwrap(x))); }                /* acos */
int func_00447b88(int x) { return wrap(log10f(unwrap(x))); }               /* log10 */
int func_00447d00(int x, int y) { return wrap(powf(unwrap(x), unwrap(y))); } /* pow */
int func_00448a00(int x) { return wrap(sqrtf(unwrap(x))); }                /* sqrt */
int func_0044e0a8(int x, int y) { return wrap(unwrap(x) + unwrap(y)); }    /* adddf3 */
int func_0044e100(int x, int y) { return wrap(unwrap(x) - unwrap(y)); }    /* subdf3 */
int func_0044e168(int x, int y) { return wrap(unwrap(x) * unwrap(y)); }    /* muldf3 */
int func_0044e3b8(int x, int y) { return wrap(unwrap(x) / unwrap(y)); }    /* divdf3 */

#include "particle_vfpu.h"
#include "particle_psp.h"
#include "particle_animated.h"
#include "effect_math.h"
int p4_particle_vfpu = 1;
#ifdef P4_HW_PROFILE
int p4_particle_vfpu_check = 0;
#else
#define p4_particle_vfpu_check 0
#endif
int p4_particle_psp = 1;
int p4_particle_animated = 1;
int p4_effect_math = 1;
#ifdef P4_HW_PROFILE
int p4_particle_psp_check = 0;
int p4_particle_animated_check = 0;
int p4_effect_math_check = 0;
static unsigned p4_particle_psp_particles, p4_particle_psp_checks, p4_particle_psp_diffs;
static unsigned animated_native, animated_fallback, animated_checks, animated_diffs;
static unsigned effect_math_native_n[9], effect_math_fallback_n[9], effect_math_checks[9], effect_math_diffs[9];
static struct P4Vu *effect_math_fast_vu; /* heap: .bss must end below .p4image */
#endif
static unsigned particle_native, particle_reference, particle_checks, particle_diffs;
void p4_log(const char *fmt, ...);

int p4_particle_psp_streams(void *records, int count, const void *matrix,
    void *positions, void *colors, void *sizes, void *rotations,
    float sx, float sy, float upper, float step, float lower)
{
#ifdef P4_HW_PROFILE
    return p4_particle_psp_streams_impl((P4SpawnParticle *)records, count, (const float *)matrix,
        (P4PTankLock *)positions, (P4PTankLock *)colors, (P4PTankLock *)sizes, (P4PTankLock *)rotations,
        sx, sy, upper, step, lower,
        &p4_particle_psp, p4_particle_psp_check,
        &p4_particle_psp_particles, &p4_particle_psp_checks, &p4_particle_psp_diffs);
#else
    return p4_particle_psp_streams_impl((P4SpawnParticle *)records, count, (const float *)matrix,
        (P4PTankLock *)positions, (P4PTankLock *)colors, (P4PTankLock *)sizes, (P4PTankLock *)rotations,
        sx, sy, upper, step, lower,
        &p4_particle_psp, 0, 0, 0, 0);
#endif
}

int p4_particle_animated_color(unsigned particle, unsigned animation, float scale, float bytes, unsigned *out)
{
    if (!p4_particle_animated || !animated_color_regular(scale, bytes)) {
#ifdef P4_HW_PROFILE
        animated_fallback++;
#endif
        return 0;
    }
#ifdef P4_HW_PROFILE
    if (p4_particle_animated_check) {
        AnimatedColorState saved = animated_color_state();
        unsigned fast = animated_color_native(particle, animation, scale, bytes);
        AnimatedColorState fast_state = animated_color_state();
        animated_color_restore(&saved);
        unsigned ref = animated_color_reference(particle, animation, scale, bytes);
        AnimatedColorState ref_state = animated_color_state();
        animated_checks++;
        if (fast != ref || __builtin_memcmp(&fast_state, &ref_state, sizeof fast_state) != 0) {
            if (animated_diffs++ < 8)
                p4_log("TRACE particle animated differs: p=%08x a=%08x fast=%08x ref=%08x\n", particle, animation, fast, ref);
            p4_particle_animated = 0;
            *out = ref;
            return 1;
        }
        animated_color_restore(&fast_state);
        *out = fast;
        animated_native++;
        return 1;
    }
    animated_native++;
#endif
    *out = animated_color_native(particle, animation, scale, bytes);
    return 1;
}

int p4_effect_math_begin(int kind, float x, float y, float z, int *check_out)
{
    *check_out = 0;
    if (!p4_effect_math || !effect_math_regular(kind, x, y, z)) {
#ifdef P4_HW_PROFILE
        effect_math_fallback_n[kind]++;
#endif
        return 0;
    }
#ifdef P4_HW_PROFILE
    if (p4_effect_math_check) {
        if (!effect_math_fast_vu) {
            void *calloc(unsigned long, unsigned long);
            effect_math_fast_vu = calloc(7, sizeof *effect_math_fast_vu);
        }
        if (effect_math_fast_vu) {
            struct P4Vu saved = p4vu;
            effect_math_native(kind, x, y, z);
            effect_math_fast_vu[kind] = p4vu;
            p4vu = saved;
            *check_out = 1;
            return 0;
        }
    }
    effect_math_native_n[kind]++;
#endif
    effect_math_native(kind, x, y, z);
    return 1;
}

void p4_effect_math_finish(int kind, int checked)
{
#ifdef P4_HW_PROFILE
    if (!checked) return;
    effect_math_checks[kind]++;
    if (effect_math_same(&effect_math_fast_vu[kind], &p4vu)) {
        p4vu = effect_math_fast_vu[kind];
        effect_math_native_n[kind]++;
    } else {
        if (effect_math_diffs[kind]++ < 8)
            p4_log("TRACE effect math differs: kind %d\n", kind);
        p4_effect_math = 0;
    }
#else
    (void)kind; (void)checked;
#endif
}

int p4_effect_catmull_rom(float progress, const void *points)
{
    if (!p4_effect_math || !effect_catmull_rom_regular(progress, (const float *)points)) {
#ifdef P4_HW_PROFILE
        effect_math_fallback_n[7]++;
#endif
        return 0;
    }
    effect_catmull_rom(progress, (const float *)points);
#ifdef P4_HW_PROFILE
    effect_math_native_n[7]++;
#endif
    return 1;
}

int p4_trail_color_step_pack(void *color, const void *step, unsigned *out_packed)
{
    if (!p4_effect_math || !effect_trail_color_step_pack((float *)color, (const float *)step, out_packed)) {
#ifdef P4_HW_PROFILE
        effect_math_fallback_n[8]++;
#endif
        return 0;
    }
#ifdef P4_HW_PROFILE
    effect_math_native_n[8]++;
#endif
    return 1;
}

int p4_effect_axis_angle_matrix(float angle, const void *axis, void *matrix)
{
    if (!p4_effect_math || !effect_axis_angle_matrix(angle, (const float *)axis, (float *)matrix))
        return 0;
    return 1;
}
void p4_particle_matrix(const void *matrix, const void *point)
{
    if (!p4_particle_vfpu || (((unsigned long)matrix | (unsigned long)point) & 15) || !particle_matrix_regular(matrix, point)) {
        particle_matrix_reference(matrix, point);
        particle_reference++;
        return;
    }
    particle_matrix_native(matrix, point);
    if (p4_particle_vfpu_check && !(particle_native & 63)) {
        P4Reg fast = p4vu.vf[10], acc = p4vu.acc;
        particle_matrix_reference(matrix, point);
        int same = 1;
        for (int i = 0; i < 4; i++) {
            float a = fast.f[i] - p4vu.vf[10].f[i], b = acc.f[i] - p4vu.acc.f[i];
            if (!(fabsf(a) <= 1e-4f * (1 + fabsf(p4vu.vf[10].f[i]))) || !(fabsf(b) <= 1e-4f * (1 + fabsf(p4vu.acc.f[i]))))
                same = 0;
        }
        particle_checks++;
        if (!same) {
            if (particle_diffs++ < 8) p4_log("TRACE particle VFPU differs: matrix %p point %p\n", matrix, point);
            p4_particle_vfpu = 0; /* retain reference registers and fall back until explicitly re-enabled */
        } else {
            p4vu.vf[10] = fast;
            p4vu.acc = acc;
        }
    }
    particle_native++;
}

void p4_particle_selftest(void)
{
    static int done;
    if (done++) return;
    extern unsigned sceKernelGetSystemTimeLow(void);
    struct P4Vu saved = p4vu;
    float m[16] __attribute__((aligned(16))), p[4] __attribute__((aligned(16)));
    unsigned seed=17, bad=0;
    for (int test=0;test<512;test++) {
        for (int j=0;j<16;j++) { seed=seed*1664525u+1013904223u; m[j]=((int)(seed>>16)-32768)*(j>=12 ? 0.125f : 0.0001f); }
        for (int j=0;j<4;j++) { seed=seed*1664525u+1013904223u; p[j]=((int)(seed>>16)-32768)*0.0625f; }
        particle_matrix_native(m,p);
        P4Reg native=p4vu.vf[10], acc=p4vu.acc;
        particle_matrix_reference(m,p);
        for (int j=0;j<4;j++)
            if (!(fabsf(native.f[j]-p4vu.vf[10].f[j])<=1e-4f*(1+fabsf(p4vu.vf[10].f[j]))) ||
                !(fabsf(acc.f[j]-p4vu.acc.f[j])<=1e-4f*(1+fabsf(p4vu.acc.f[j])))) bad++;
    }
    int on=p4_particle_vfpu, check=p4_particle_vfpu_check;
#ifdef P4_HW_PROFILE
    p4_particle_vfpu_check=0;
#endif
    unsigned us[2];
    for (int mode=0;mode<2;mode++) {
        p4_particle_vfpu=mode;
        unsigned start=sceKernelGetSystemTimeLow();
        for (int k=0;k<8192;k++) p4_particle_matrix(m,p);
        us[mode]=sceKernelGetSystemTimeLow()-start;
    }
    p4vu=saved;
    p4_particle_vfpu=bad ? 0 : on;
#ifdef P4_HW_PROFILE
    p4_particle_vfpu_check=check;
#else
    (void)check;
#endif
    particle_native=particle_reference=particle_checks=particle_diffs=0;
    p4_log("particle VFPU selftest: 512 vectors bad %u; 8192 transforms reference %u us native %u us; enabled %d\n",bad,us[0],us[1],p4_particle_vfpu);
}

/* VU0 work per call site (P4_VU0_COUNT in vu0.h): instructions the game runs through the C model of VU0. */
#ifdef P4_HW_PROFILE
int p4_vu0_profile = 1;
#else
int p4_vu0_profile;
#endif
enum { VU0_SITES = 2048 };
static struct Vu0Site { const char *file; int line; unsigned ops, hits; } *vu0_site; /* heap: .bss must end below the data image */
static int vu0_sites;
static unsigned vu0_ops, vu0_blocks;
void p4_log(const char *fmt, ...);
void *calloc(unsigned long count, unsigned long size);

void p4_vu0_site(unsigned short *id, const char *file, int line, int ops)
{
    if (!*id) {
        if (!vu0_site && !(vu0_site = calloc(VU0_SITES, sizeof *vu0_site)))
            return;
        if (vu0_sites + 1 >= VU0_SITES)
            return;
        *id = ++vu0_sites;
        vu0_site[*id].file = file;
        vu0_site[*id].line = line;
    }
    vu0_site[*id].ops += ops;
    vu0_site[*id].hits++;
    vu0_ops += ops;
    vu0_blocks++;
}

void p4_vu0_report(unsigned frames)
{
    p4_log("particle VFPU %d check %d: native %u reference %u checks %u diffs %u per %u frames\n",
           p4_particle_vfpu, p4_particle_vfpu_check, particle_native, particle_reference, particle_checks, particle_diffs, frames);
    particle_native = particle_reference = particle_checks = particle_diffs = 0;
#ifdef P4_HW_PROFILE
    p4_log("particle PSP %d check %d: particles %u checks %u diffs %u per %u frames\n",
           p4_particle_psp, p4_particle_psp_check, p4_particle_psp_particles, p4_particle_psp_checks, p4_particle_psp_diffs, frames);
    p4_particle_psp_particles = p4_particle_psp_checks = p4_particle_psp_diffs = 0;
    p4_log("particle animated %d check %d: native %u fallback %u checks %u diffs %u per %u frames\n",
           p4_particle_animated, p4_particle_animated_check, animated_native, animated_fallback, animated_checks, animated_diffs, frames);
    animated_native = animated_fallback = animated_checks = animated_diffs = 0;
    p4_log("effect math %d check %d: quat %u/%u norm %u/%u basis %u/%u euler %u/%u rotx %u/%u roty %u/%u comb %u/%u catmull %u/%u trailcol %u/%u diffs %u\n",
           p4_effect_math, p4_effect_math_check,
           effect_math_native_n[0], effect_math_fallback_n[0],
           effect_math_native_n[1], effect_math_fallback_n[1],
           effect_math_native_n[2], effect_math_fallback_n[2],
           effect_math_native_n[3], effect_math_fallback_n[3],
           effect_math_native_n[4], effect_math_fallback_n[4],
           effect_math_native_n[5], effect_math_fallback_n[5],
           effect_math_native_n[6], effect_math_fallback_n[6],
           effect_math_native_n[7], effect_math_fallback_n[7],
           effect_math_native_n[8], effect_math_fallback_n[8],
           effect_math_diffs[0] + effect_math_diffs[1] + effect_math_diffs[2] + effect_math_diffs[3] +
           effect_math_diffs[4] + effect_math_diffs[5] + effect_math_diffs[6]);
    for (int i = 0; i < 9; i++)
        effect_math_native_n[i] = effect_math_fallback_n[i] = effect_math_checks[i] = effect_math_diffs[i] = 0;
#endif
    if (!vu0_site)
        return;
    p4_log("vu0 per frame: instructions %u blocks %u sites %d\n", vu0_ops / frames, vu0_blocks / frames, vu0_sites);
    for (int rank = 0; rank < 8; rank++) {
        int best = 0;
        for (int i = 1; i <= vu0_sites; i++)
            if (vu0_site[i].ops > vu0_site[best].ops)
                best = i;
        if (!best || !vu0_site[best].ops)
            break;
        p4_log("vu0 top %d: %s:%d %u instructions %u blocks per frame\n", rank + 1, vu0_site[best].file, vu0_site[best].line, vu0_site[best].ops / frames, vu0_site[best].hits / frames);
        vu0_site[best].ops = 0; /* taken; the rest are cleared below */
    }
    for (int i = 1; i <= vu0_sites; i++)
        vu0_site[i].ops = vu0_site[i].hits = 0;
    vu0_ops = vu0_blocks = 0;
}

