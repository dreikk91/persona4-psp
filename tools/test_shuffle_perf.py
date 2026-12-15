"""Host tests for Issue #49 (Arcana Chance / Shuffle Time slowdown) fast paths:
- port/particle_psp.h: whole-loop emitter-local particle projection vs VU0 reference + final VU0 state + fallback
- port/effect_math.h: quaternion ops, Catmull-Rom spline, and trail color step+pack vs VU0 reference
- tools/psp_census.py: all Issue #49 FIXES apply cleanly to the actual decompiled game sources
"""
import math
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DECOMP = ROOT / "ext" / "Persona4-Decompilation"


def run_c_test(source: str) -> None:
    with tempfile.TemporaryDirectory() as td:
        cfile = Path(td) / "test.c"
        exe = Path(td) / "test.exe"
        cfile.write_text(source, encoding="utf-8")
        res = subprocess.run(
            ["gcc", "-O2", "-Wall", "-Wextra", f"-I{ROOT / 'port'}", str(cfile), "-o", str(exe), "-lm"],
            capture_output=True, text=True,
        )
        if res.returncode != 0:
            raise AssertionError(f"gcc failed:\n{res.stderr}")
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError(f"test binary failed (rc={run.returncode}):\nstdout:\n{run.stdout}\nstderr:\n{run.stderr}")


class ShufflePerfTests(unittest.TestCase):
    def test_census_fixes_match_decomp_sources(self):
        import os, sys
        os.environ.setdefault("PSPDEV", str(ROOT))
        sys.path.insert(0, str(ROOT / "tools"))
        import psp_census

        targets = [
            "src/Graphics/Effect/effParticle.c",
            "src/Graphics/Effect/effMisc.c",
            "src/Graphics/Model/mdlEffect.c",
            "src/Graphics/Model/mdlEffect_inferred_0048a980.c",
        ]
        for rel in targets:
            path = DECOMP / rel
            self.assertTrue(path.exists(), f"missing {path}")
            text = path.read_text(encoding="utf-8", errors="replace")
            out = psp_census.shim(text, rel)
            self.assertGreater(len(out), 0)

    def test_particle_psp_matches_vu0_reference_and_final_state(self):
        run_c_test(r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "particle_psp.h"

struct P4Vu p4vu;
void p4_particle_matrix(const void *matrix, const void *point)
{
    particle_matrix_reference(matrix, point);
}

static int close_f(float a, float b) { return fabsf(a - b) <= 1e-4f * (1.0f + fabsf(b)); }

int main(void)
{
    memset(&p4vu, 0, sizeof p4vu);
    p4vu.vf[0].f[3] = 1.0f;

    float m[16] __attribute__((aligned(16))) = {
         0.8f, -0.3f,  0.5f, 0.0f,
         0.4f,  0.9f, -0.2f, 0.0f,
        -0.5f,  0.2f,  0.8f, 0.0f,
        12.5f, -7.25f, 33.0f, 1.0f
    };

    enum { N = 64 };
    P4SpawnParticle rec_fast[N], rec_ref[N];
    unsigned seed = 12345;
    for (int i = 0; i < N; i++) {
        for (int k = 0; k < 3; k++) {
            seed = seed * 1664525u + 1013904223u;
            rec_fast[i].pos[k] = ((int)(seed >> 16) - 32768) * 0.01f;
        }
        rec_fast[i].pos[3] = 1.0f;
        rec_fast[i].age = (i % 5 == 0) ? -1 : i;
        rec_fast[i].color = 0x80112233u + (unsigned)i;
        rec_fast[i].size = 0.5f + i * 0.1f;
        rec_fast[i].angle = -10.0f + i * 0.4f;
    }
    memcpy(rec_ref, rec_fast, sizeof rec_fast);

    float pos_f[N * 3], pos_r[N * 3];
    unsigned col_f[N], col_r[N];
    float siz_f[N * 2], siz_r[N * 2];
    float rot_f[N], rot_r[N];
    P4PTankLock lp = {(unsigned char *)pos_f, 12}, lc = {(unsigned char *)col_f, 4};
    P4PTankLock ls = {(unsigned char *)siz_f, 8},  lr = {(unsigned char *)rot_f, 4};

    int enabled = 1;
    unsigned particles = 0, checks = 0, diffs = 0;
    int fast_n = p4_particle_psp_streams_impl(rec_fast, N, m, &lp, &lc, &ls, &lr,
        2.0f, 3.0f, 3.14159265f, 6.2831853f, -3.14159265f,
        &enabled, 1, &particles, &checks, &diffs);
    struct P4Vu fast_vu = p4vu;

    memset(&p4vu, 0, sizeof p4vu);
    p4vu.vf[0].f[3] = 1.0f;
    int ref_n = 0;
    for (int i = 0; i < N; i++) {
        if (rec_ref[i].age < 0) continue;
        particle_matrix_reference(m, &rec_ref[i]);
        pos_r[ref_n * 3 + 0] = p4vu.vf[10].f[0];
        pos_r[ref_n * 3 + 1] = p4vu.vf[10].f[1];
        pos_r[ref_n * 3 + 2] = p4vu.vf[10].f[2];
        col_r[ref_n] = rec_ref[i].color;
        float a = rec_ref[i].angle;
        while (!(a <= 3.14159265f)) a -= 6.2831853f;
        while (a < -3.14159265f) a += 6.2831853f;
        rec_ref[i].angle = a;
        rot_r[ref_n] = a;
        siz_r[ref_n * 2 + 0] = 2.0f * rec_ref[i].size;
        siz_r[ref_n * 2 + 1] = 3.0f * rec_ref[i].size;
        ref_n++;
    }

    if (fast_n != ref_n || diffs != 0 || checks != (unsigned)ref_n || particles != (unsigned)ref_n) {
        fprintf(stderr, "count/check mismatch: fast=%d ref=%d diffs=%u\n", fast_n, ref_n, diffs);
        return 1;
    }
    for (int i = 0; i < ref_n; i++) {
        for (int k = 0; k < 3; k++)
            if (!close_f(pos_f[i * 3 + k], pos_r[i * 3 + k])) return 2;
        if (col_f[i] != col_r[i] || !close_f(rot_f[i], rot_r[i])) return 3;
        if (!close_f(siz_f[i * 2], siz_r[i * 2]) || !close_f(siz_f[i * 2 + 1], siz_r[i * 2 + 1])) return 4;
    }
    if (memcmp(&fast_vu.vf[10], &p4vu.vf[10], sizeof(P4Reg)) != 0 ||
        memcmp(&fast_vu.acc, &p4vu.acc, sizeof(P4Reg)) != 0 ||
        memcmp(&fast_vu.vf[28], &p4vu.vf[28], 4 * sizeof(P4Reg)) != 0) {
        fprintf(stderr, "final VU state mismatch\n");
        return 5;
    }

    /* Exceptional input must fall back cleanly (-1) without mutating angles. */
    rec_fast[1].pos[0] = NAN;
    float old_angle = rec_fast[1].angle;
    int fb = p4_particle_psp_streams_impl(rec_fast, N, m, &lp, &lc, &ls, &lr,
        2.0f, 3.0f, 3.14159265f, 6.2831853f, -3.14159265f,
        &enabled, 0, &particles, &checks, &diffs);
    if (fb != -1 || rec_fast[1].angle != old_angle) return 6;
    return 0;
}
''')

    def test_effect_math_catmull_rom_and_trail_color(self):
        run_c_test(r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "effect_math.h"

struct P4Vu p4vu;

static void ref_catmull_rom(float progress, const float pts[4][4], float out[3])
{
    float sq = progress * progress, cu = sq * progress;
    float c0 = cu * 2.0f - sq * 3.0f + 1.0f;
    float c1 = progress + (cu - sq * 2.0f);
    float c2 = cu - sq;
    float c3 = cu * -2.0f + sq * 3.0f;
    for (int k = 0; k < 3; k++) {
        float m1 = ((pts[1][k] - pts[0][k]) + (pts[2][k] - pts[1][k])) * 0.5f;
        float m2 = ((pts[2][k] - pts[1][k]) + (pts[3][k] - pts[2][k])) * 0.5f;
        out[k] = ((c0 * pts[1][k] + c1 * m1) + c2 * m2) + c3 * pts[2][k];
    }
}

int main(void)
{
    memset(&p4vu, 0, sizeof p4vu);
    p4vu.vf[0].f[3] = 1.0f;

    /* 1. Catmull-Rom spline */
    unsigned seed = 999;
    for (int iter = 0; iter < 512; iter++) {
        float pts[4][4];
        for (int i = 0; i < 4; i++)
            for (int k = 0; k < 4; k++) {
                seed = seed * 1664525u + 1013904223u;
                pts[i][k] = ((int)(seed >> 16) - 32768) * 0.05f;
            }
        float t = (float)(iter % 32) / 31.0f;
        if (!effect_catmull_rom_regular(t, &pts[0][0])) return 1;
        effect_catmull_rom(t, &pts[0][0]);
        float ref[3];
        ref_catmull_rom(t, pts, ref);
        for (int k = 0; k < 3; k++) {
            float d = fabsf(p4vu.vf[10].f[k] - ref[k]);
            if (!(d <= 1e-4f * (1.0f + fabsf(ref[k])))) {
                fprintf(stderr, "catmull mismatch iter=%d k=%d got=%f ref=%f\n", iter, k, p4vu.vf[10].f[k], ref[k]);
                return 2;
            }
        }
    }
    /* NaN rejects cleanly */
    float bad_pts[4][4] = {{0}};
    bad_pts[2][1] = NAN;
    if (effect_catmull_rom_regular(0.5f, &bad_pts[0][0]) != 0) return 3;

    /* 2. Trail color step + RGBA byte pack vs VU0 ppach/ppacb reference */
    float col_f[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    float step[4]  = {0.05f, 0.07f, 0.09f, 0.11f};
    float col_r[4];
    memcpy(col_r, col_f, sizeof col_f);
    for (int s = 0; s < 16; s++) {
        unsigned pf = 0;
        if (!effect_trail_color_step_pack(col_f, step, &pf)) return 4;
        /* Reference VU0 path */
        P4Reg v10, v11, v2, r;
        memcpy(&v10, col_r, 16);
        memcpy(&v11, step, 16);
        p4_vop(0, 15, &v10, &v10, &v11, -1);
        memcpy(col_r, &v10, 16);
        p4_float_to_reg(&v2, 255.0f);
        p4_vop(2, 15, &v10, &v10, &v2, 0);
        p4_vftoi(15, &v10, &v10);
        P4Reg zero; memset(&zero, 0, sizeof zero);
        p4_ppach(&r, &zero, &v10);
        p4_ppacb(&r, &zero, &r);
        if (pf != r.w[0]) {
            fprintf(stderr, "trail color mismatch step=%d got=%08x ref=%08x\n", s, pf, r.w[0]);
            return 5;
        }
    }

    /* 3. Quaternion ops + Euler-to-quat */
    p4vu.vf[10].f[0] = 0.2f; p4vu.vf[10].f[1] = -0.3f; p4vu.vf[10].f[2] = 0.4f; p4vu.vf[10].f[3] = 0.8f;
    if (!effect_math_regular(1, 0, 0, 0)) return 6;
    effect_quat_normalize();
    float len2 = p4vu.vf[10].f[0]*p4vu.vf[10].f[0] + p4vu.vf[10].f[1]*p4vu.vf[10].f[1] +
                 p4vu.vf[10].f[2]*p4vu.vf[10].f[2] + p4vu.vf[10].f[3]*p4vu.vf[10].f[3];
    if (fabsf(len2 - 1.0f) > 1e-5f) return 7;
    effect_quat_basis();
    if (p4vu.vf[31].f[3] != 1.0f || p4vu.vf[28].f[3] != 0.0f) return 8;

    /* 4. RotateX, RotateY, CombineRotation vs VU0 matrix multiply reference */
    if (!effect_math_regular(4, 0.7f, 0, 0) || !effect_math_regular(5, -0.4f, 0, 0)) return 9;
    effect_rotate_x(0.7f);
    effect_rotate_y(-0.4f);
    struct P4Vu saved = p4vu;
    if (!effect_math_regular(6, 0, 0, 0)) return 10;
    effect_combine_rotation();
    struct P4Vu fast = p4vu;
    p4vu = saved;
    for (int r = 0; r < 4; r++) {
        p4_vop(2, 15, &p4vu.acc, &p4vu.vf[24], &p4vu.vf[28 + r], 0);
        p4_vop(3, 15, &p4vu.acc, &p4vu.vf[25], &p4vu.vf[28 + r], 1);
        p4_vop(3, 15, &p4vu.acc, &p4vu.vf[26], &p4vu.vf[28 + r], 2);
        p4_vop(3, 15, &p4vu.vf[28 + r], &p4vu.vf[27], &p4vu.vf[28 + r], 3);
    }
    if (!effect_math_same(&fast, &p4vu)) return 11;

    /* 5. Axis-angle rotation matrix */
    float axis[4] = {1.0f, 2.0f, -3.0f, 0.0f};
    float mat[16];
    if (!effect_axis_angle_matrix(0.9f, axis, mat)) return 12;
    /* Check orthogonality: row0 . row0 == 1, row0 . row1 == 0, row3 == (0,0,0,1) */
    float r00 = mat[0]*mat[0] + mat[1]*mat[1] + mat[2]*mat[2];
    float r01 = mat[0]*mat[4] + mat[1]*mat[5] + mat[2]*mat[6];
    if (fabsf(r00 - 1.0f) > 1e-5f || fabsf(r01) > 1e-5f || mat[15] != 1.0f) return 13;
    float zero_axis[4] = {0, 0, 0, 0};
    if (effect_axis_angle_matrix(0.5f, zero_axis, mat) != 0) return 14;
    return 0;
}
''')

    def test_particle_animated_and_fused_vu0_helpers(self):
        run_c_test(r'''
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "particle_animated.h"

struct P4Vu p4vu;

int main(void)
{
    memset(&p4vu, 0, sizeof p4vu);
    p4vu.vf[0].f[3] = 1.0f;

    /* 1. Animated particle colour (kind 2) bit-for-bit vs reference */
    float scale = 1.0f / 255.0f;
    unsigned seed = 42;
    for (int i = 0; i < 2048; i++) {
        seed = seed * 1664525u + 1013904223u;
        unsigned p = seed;
        seed = seed * 1664525u + 1013904223u;
        unsigned a = seed;
        if (!animated_color_regular(scale, 255.0f)) return 1;
        AnimatedColorState saved = animated_color_state();
        unsigned fast = animated_color_native(p, a, scale, 255.0f);
        AnimatedColorState fstate = animated_color_state();
        animated_color_restore(&saved);
        unsigned ref = animated_color_reference(p, a, scale, 255.0f);
        AnimatedColorState rstate = animated_color_state();
        if (fast != ref || memcmp(&fstate, &rstate, sizeof fstate) != 0) {
            fprintf(stderr, "animated color mismatch i=%d fast=%08x ref=%08x\n", i, fast, ref);
            return 2;
        }
    }

    /* 2. Fused VU0 p4_vu_norm3 bit-for-bit vs p4_vop/p4_vrsqrt */
    for (int i = 0; i < 64; i++) {
        memset(&p4vu, 0, sizeof p4vu);
        p4vu.vf[0].f[3] = 1.0f;
        p4vu.vf[10].f[0] = (float)(i - 32) * 0.25f;
        p4vu.vf[10].f[1] = (float)((i * 7) % 19 - 9) * 0.3f;
        p4vu.vf[10].f[2] = (float)((i * 11) % 17 - 8) * 0.4f;
        p4vu.vf[10].f[3] = 1.0f;
        struct P4Vu saved = p4vu;
        p4_vu_norm3(&p4vu.vf[10], &p4vu.vf[2]);
        struct P4Vu fast = p4vu;
        p4vu = saved;
        p4_vop(2, 7, &p4vu.vf[2], &p4vu.vf[10], &p4vu.vf[10], -1);
        p4_vop(2, 8, &p4vu.acc, &p4vu.vf[0], &p4vu.vf[2], 0);
        p4_vop(3, 8, &p4vu.acc, &p4vu.vf[0], &p4vu.vf[2], 1);
        p4_vop(3, 8, &p4vu.vf[2], &p4vu.vf[0], &p4vu.vf[2], 2);
        p4_vrsqrt(p4vu.vf[0].f[3], p4vu.vf[2].f[3]);
        p4_vop(2, 7, &p4vu.vf[10], &p4vu.vf[10], &p4vu.vf[0], -2);
        if (memcmp(&fast, &p4vu, sizeof fast) != 0) {
            fprintf(stderr, "p4_vu_norm3 mismatch i=%d\n", i);
            return 3;
        }
    }

    /* 3. Fused VU0 p4_vu_unpack_rgba and p4_vu_pack_rgba bit-for-bit vs reference */
    memset(&p4vu, 0, sizeof p4vu);
    p4vu.r[2].w[0] = 0x80ff7f10u;
    struct P4Vu saved = p4vu;
    p4_vu_unpack_rgba(&p4vu.vf[10], &p4vu.r[2]);
    struct P4Vu fast = p4vu;
    p4vu = saved;
    p4_pextlb(&p4vu.r[2], &p4vu.r[0], &p4vu.r[2]);
    p4_pextlh(&p4vu.r[2], &p4vu.r[0], &p4vu.r[2]);
    p4vu.vf[10] = p4vu.r[2];
    p4_vitof(15, &p4vu.vf[10], &p4vu.vf[10]);
    if (memcmp(&fast, &p4vu, sizeof fast) != 0) return 4;

    p4vu.vf[10].f[0] = 0.25f; p4vu.vf[10].f[1] = 0.5f; p4vu.vf[10].f[2] = 0.75f; p4vu.vf[10].f[3] = 1.0f;
    p4vu.vf[2].f[0] = 255.0f;
    saved = p4vu;
    p4_vu_pack_rgba(&p4vu.vf[10], &p4vu.vf[2], &p4vu.r[2]);
    fast = p4vu;
    p4vu = saved;
    p4_vop(2, 15, &p4vu.vf[10], &p4vu.vf[10], &p4vu.vf[2], 0);
    p4_vftoi(15, &p4vu.vf[10], &p4vu.vf[10]);
    p4vu.r[2] = p4vu.vf[10];
    p4_ppach(&p4vu.r[2], &p4vu.r[0], &p4vu.r[2]);
    p4_ppacb(&p4vu.r[2], &p4vu.r[0], &p4vu.r[2]);
    if (memcmp(&fast, &p4vu, sizeof fast) != 0) return 5;

    /* 4. Fused VU0 p4_vu_mul3 (including d == v aliasing), p4_vu_cross, p4_vu_lerp bit-for-bit */
    memset(&p4vu, 0, sizeof p4vu);
    p4vu.vf[0].f[3] = 1.0f;
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 4; k++)
            p4vu.vf[28 + r].f[k] = (float)(r * 3 + k - 4) * 0.25f;
    p4vu.vf[10].f[0] = 1.5f; p4vu.vf[10].f[1] = -2.25f; p4vu.vf[10].f[2] = 0.75f; p4vu.vf[10].f[3] = 1.0f;
    saved = p4vu;
    p4_vu_mul3(15, &p4vu.vf[10], &p4vu.vf[28], &p4vu.vf[29], &p4vu.vf[30], &p4vu.vf[10]);
    fast = p4vu;
    p4vu = saved;
    p4_vop(2, 15, &p4vu.acc, &p4vu.vf[28], &p4vu.vf[10], 0);
    p4_vop(3, 15, &p4vu.acc, &p4vu.vf[29], &p4vu.vf[10], 1);
    p4_vop(3, 15, &p4vu.vf[10], &p4vu.vf[30], &p4vu.vf[10], 2);
    if (memcmp(&fast, &p4vu, sizeof fast) != 0) return 6;

    p4vu.vf[10].f[0] = 0.5f; p4vu.vf[10].f[1] = -1.25f; p4vu.vf[10].f[2] = 2.0f;
    p4vu.vf[11].f[0] = -0.75f; p4vu.vf[11].f[1] = 0.25f; p4vu.vf[11].f[2] = -1.5f;
    saved = p4vu;
    p4_vu_cross(&p4vu.vf[10], &p4vu.vf[10], &p4vu.vf[11]);
    fast = p4vu;
    p4vu = saved;
    p4_vopmula(&p4vu.vf[10], &p4vu.vf[11]);
    p4_vopmsub(&p4vu.vf[10], &p4vu.vf[11], &p4vu.vf[10]);
    if (memcmp(&fast, &p4vu, sizeof fast) != 0) return 7;

    p4vu.vf[2].f[0] = 0.375f;
    saved = p4vu;
    p4_vu_lerp(&p4vu.vf[10], &p4vu.vf[11], &p4vu.vf[2], &p4vu.vf[3]);
    fast = p4vu;
    p4vu = saved;
    p4_vop(1, 8, &p4vu.vf[3], &p4vu.vf[0], &p4vu.vf[2], 0);
    p4_vop(2, 15, &p4vu.acc, &p4vu.vf[11], &p4vu.vf[2], 0);
    p4_vop(3, 15, &p4vu.vf[10], &p4vu.vf[10], &p4vu.vf[3], 3);
    if (memcmp(&fast, &p4vu, sizeof fast) != 0) return 8;
    return 0;
}
''')

    def test_vu0_translator_fuses_battle_effect_idioms(self):
        import os, sys
        os.environ.setdefault("PSPDEV", str(ROOT))
        sys.path.insert(0, str(ROOT / "tools"))
        import psp_census
        thunder = (DECOMP / "src/Graphics/Effect/effPolygonThunder.c").read_text(encoding="utf-8", errors="replace")
        out_t = psp_census.shim(thunder, "src/Graphics/Effect/effPolygonThunder.c")
        self.assertIn("p4_vu_norm3(", out_t)
        self.assertIn("p4_vu_pack_rgba(", out_t)
        self.assertIn("p4_vu_cross(", out_t)
        wind = (DECOMP / "src/Graphics/Effect/effPolygonWind.c").read_text(encoding="utf-8", errors="replace")
        out_w = psp_census.shim(wind, "src/Graphics/Effect/effPolygonWind.c")
        self.assertIn("p4_vu_unpack_rgba(", out_w)
        self.assertIn("p4_vu_pack_rgba(", out_w)
        self.assertIn("p4_vu_norm3(", out_w)
        self.assertIn("p4_vu_mul3(", out_w)
        trail = (DECOMP / "src/Graphics/Model/mdlEffect_inferred_0048a980.c").read_text(encoding="utf-8", errors="replace")
        out_tr = psp_census.shim(trail, "src/Graphics/Model/mdlEffect_inferred_0048a980.c")
        self.assertIn("p4_vu_lerp(", out_tr)


if __name__ == "__main__":
    unittest.main()
