/* World packets (P4ST_WORLD) when the atomic is not wholly inside the guard band: the batch rows walked in their
   order. b538 (v3 packets, tools/psp_static_pack.py --world --run N): runs inside go out as merged PRIM ranges
   (one VTYPE/BASE/VADDR a range, then the runs' PRIMs: the GE's VADDR runs on), runs outside are skipped, runs
   crossing the band are cut on the CPU right where they stand, so the order of every triangle stays. The cut output
   is float (Vertex3D/Vertex3DN, as the other clippers) under the same model, position decode and UV scale. */
static unsigned static_world_delta; /* b601: the GE address of the packet being walked minus its RAM address (vram_pool.h) */
static unsigned static_world_runs, static_world_ranges, static_world_cut_tris, static_world_inplace_bad;
/* b543 p4_world_clip_stats (diagnostic): where the CPU path of crossing runs spends its time, per 256 frames.
   1: timed phases (system clock, us): the batch walk without the cut runs (box classification and range commands),
   the cut runs' vertex decode (s16/u16/16-bit colour to float), transform and outcodes, safe triangles copied out,
   triangles cut (clip_triangle_guard_fast), the cut runs' writeback and draw words. Each timestamp is a syscall
   (~1 us): the phases carry that overhead, the counts do not. 2: as 1, and every run's box is classified twice (the
   walk's growth over 1 is the classification's own cost). */
#ifdef P4_HW_PROFILE
int p4_world_clip_stats = 0;
#else
#define p4_world_clip_stats 0
#endif
/* b553 p4_world_prof (diagnostic): a world packet's per-frame cost on the field's direct path (world_direct.h WD_PACK),
   system clock, us per 256 frames: cache (group service, index, bind, material checks), classify (matrix and the
   whole-model box), runs (static_world_lists: run boxes, GE words, crossing runs), state (mesh_state, model,
   texscale), meshes (mask, raster bind, draw_mesh_vertices with the run lists), tail (keep, touch, counters).
   Also the reason codes (sp_why) of the geometries that take RenderWare's body (world direct top ... pack N). */
#ifdef P4_HW_PROFILE
int p4_world_prof = 0;
#else
#define p4_world_prof 0
#endif
enum { WP_CACHE, WP_CLASSIFY, WP_RUNS, WP_STATE, WP_MESHES, WP_TAIL, WP_N };
static unsigned wp_us[WP_N], wp_calls, wp_last, wp_runs, wp_meshes;
static int wp_on; /* timing this static_pack_try (set by world_direct.h around WD_PACK calls) */
static int sp_why; /* b553: why sl_try / static_pack_try said no (0: drawn or not asked) */
static void wp_mark(int phase)
{
    if (!wp_on)
        return;
    unsigned now = sceKernelGetSystemTimeLow();
    if (phase >= 0)
        wp_us[phase] += now - wp_last;
    wp_last = now;
}
static unsigned sw_us[6], sw_tris, sw_degen, sw_culled, sw_safe, sw_cut, sw_out, sw_runs_cut, sw_runs_safe_only, sw_vertices;
static unsigned sw_now(void) { return p4_world_clip_stats ? sceKernelGetSystemTimeLow() : 0; }

/* a run's vertex k as the clipper's float vertex; 16-bit colour widened as the GE does */
static void static_world_vertex(const P4StaticHeader *h, const char *src, ClipVertex *out, const Mat4 projection)
{
    const uint16_t *uv = (const void *)src;
    unsigned c16 = *(const uint16_t *)(src + 4), colour;
    if ((h->vtype >> 2 & 7) == 6) { /* 4444 */
        unsigned r = c16 & 15, g = c16 >> 4 & 15, b = c16 >> 8 & 15, a = c16 >> 12;
        colour = r * 17 | g * 17 << 8 | b * 17 << 16 | a * 17 << 24;
    } else { /* 5650 */
        unsigned r = c16 & 31, g = c16 >> 5 & 63, b = c16 >> 11;
        colour = (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2) << 16 | 0xffu << 24;
    }
    const int16_t *p = (const void *)(src + p4_static_local_position(h->lit, 16));
    const int8_t *n = (const void *)(src + 6);
    float x = p[0] / 32768.0f, y = p[1] / 32768.0f, z = p[2] / 32768.0f;
    out->v = (Vertex3D){uv[0] / 32768.0f, uv[1] / 32768.0f, colour, x, y, z};
    for (int a = 0; a < 3; a++)
        out->n[a] = h->lit ? n[a] : 0;
    for (int a = 0; a < 4; a++)
        out->c[a] = x * projection[0][a] + y * projection[1][a] + z * projection[2][a] + projection[3][a];
}

/* b755: the bytes between a cut draw's last vertex and the next whole Vertex3D are zeroed (they held an older
   frame's vertices), so a run's pool bytes depend only on what was cut (p4_world_still_check compares them) */
static inline void sw_pad(void *output, unsigned bytes)
{
    unsigned pad = (bytes + sizeof(Vertex3D) - 1) / sizeof(Vertex3D) * sizeof(Vertex3D) - bytes;
    if (pad) {
        memset((char *)output + bytes, 0, pad);
        sceKernelDcacheWritebackRange((char *)output + bytes, pad);
    }
}
/* one crossing run, cut and drawn at *words; 0: the vertex pool is full */
static int static_world_clip(const P4StaticHeader *h, const P4StaticBatch *b, const Mat4 projection, float near, unsigned **words)
{
    const char *src = (const char *)h + b->index;
    int strip = p4_static_prim(b) == GU_TRIANGLE_STRIP, count = b->command & 0xffff;
    int triangles = strip ? count - 2 : count / 3;
    int stride = h->lit ? sizeof(Vertex3DN) : sizeof(Vertex3D);
    int space = (MAX_VERTICES - vertex_used) * (int)sizeof(Vertex3D) / stride, emitted = 0;
    void *output = vertex_pool + vertex_used;
    static ClipVertex *cv; static unsigned char *code, *off; /* b613: 10 KB out of .bss, with this path's first run; 0: as a full pool */
    if (!cv) { char *p = memalign(16, P4ST_BATCH_TRIANGLES * 3 * (sizeof *cv + 2)); if (!p) return 0; cv = (void *)p, code = (unsigned char *)(cv + P4ST_BATCH_TRIANGLES * 3), off = code + P4ST_BATCH_TRIANGLES * 3; }
    unsigned t0 = sw_now();
    for (int k = 0; k < count; k++) /* b543: each vertex once (a strip shares them), not three times a triangle */
        static_world_vertex(h, src + k * h->stride, &cv[k], projection);
    unsigned t1 = sw_now();
    for (int k = 0; k < count; k++) {
        float cx = cv[k].c[0], cy = cv[k].c[1], w = cv[k].c[3];
        float limit = w + (fabsf(cx) + fabsf(cy) + fabsf(w) + 1) * 0.0001f;
        off[k] = (cx > limit) | (cx < -limit) << 1 | (cy > limit) << 2 | (cy < -limit) << 3;
        unsigned c = 0;
        for (int a = 0; a < 5; a++)
            c |= (unsigned)(guard_distance(cv[k].c, a, near) < 0) << a;
        code[k] = c;
    }
    unsigned t2 = sw_now(), cut_us = 0, safe = 0, cut = 0;
    sw_vertices += count;
    for (int t = 0; t < triangles; t++) {
        int first = strip ? t : t * 3, swap = strip && (t & 1);
        int ids[3] = { first + swap, first + 1 - swap, first + 2 };
        sw_tris++;
        unsigned planes = code[ids[0]] | code[ids[1]] | code[ids[2]], outside = code[ids[0]] & code[ids[1]] & code[ids[2]];
        if (outside || (off[ids[0]] & off[ids[1]] & off[ids[2]])) {
            sw_culled++;
            continue;
        }
        int same = 0; /* a strip's joins repeat a vertex: nothing to draw */
        for (int k = 0; k < 3; k++) {
            const Vertex3D *u = &cv[ids[k]].v, *w = &cv[ids[(k + 1) % 3]].v;
            same |= u->x == w->x && u->y == w->y && u->z == w->z;
        }
        if (same) {
            sw_degen++;
            continue;
        }
        ClipVertex tri[3] = { cv[ids[0]], cv[ids[1]], cv[ids[2]] };
        Vertex3D v[GUARD_OUT_MAX];
        float n[GUARD_OUT_MAX][3];
        unsigned c0 = planes ? sw_now() : 0;
        int nv = clip_triangle_guard_fast(tri, near, v, h->lit ? n : 0, planes);
        if (planes)
            cut_us += sw_now() - c0, cut++;
        else
            safe++;
        if (nv > space - emitted)
            return 0;
        static_world_cut_tris += nv / 3;
        for (int k = 0; k < nv; k++, emitted++) {
            if (h->lit)
                ((Vertex3DN *)output)[emitted] = (Vertex3DN){v[k].u, v[k].v, v[k].colour,
                    normal_s8(n[k][0] / 127), normal_s8(n[k][1] / 127), normal_s8(n[k][2] / 127), 0, v[k].x, v[k].y, v[k].z};
            else
                ((Vertex3D *)output)[emitted] = v[k];
        }
    }
    unsigned t3 = sw_now();
    if (emitted) {
        sceKernelDcacheWritebackRange(output, emitted * stride);
        sw_pad(output, emitted * stride); /* b755 */
        vertex_used += (emitted * stride + sizeof(Vertex3D) - 1) / sizeof(Vertex3D);
        unsigned type = (VT_3D & ~GU_INDEX_BITS) | (h->lit ? GU_NORMAL_8BIT : 0);
        *words = draw_address(*words, GU_TRIANGLES, type, emitted, 0, output);
    }
    unsigned t4 = sw_now();
    sw_safe += safe, sw_cut += cut, sw_out += emitted;
    sw_runs_cut += cut != 0, sw_runs_safe_only += cut == 0 && safe;
    if (p4_world_clip_stats) {
        sw_us[1] += t1 - t0, sw_us[2] += t2 - t1, sw_us[3] += cut_us, sw_us[4] += t3 - t2 - cut_us, sw_us[5] += t4 - t3;
    }
    return 1;
}

/* b544 p4_world_raw: a crossing run classified by its positions only, then drawn in place, in order:
   - RAW triangles (no corner behind the near plane, and either wholly inside the guard band or wholly outside one of
     its sides or of the screen): the packed vertices as they are, a PRIM over the run's own stretch (the GE draws
     the visible ones; one wholly outside it does not show, whether it rasterises off screen or the GE drops it for a
     corner past its 4096-pixel window). Culling is off for these draws, so a strip may start at any triangle.
   - CUT triangles (a corner behind near while not all are, or crossing a guard side while not wholly outside):
     decoded in full and cut on the CPU (static_world_clip's work, for those only), drawn as float in place.
   - SKIP: wholly behind the near plane.
   A run that is all RAW continues the open PRIM range like a run inside (no new VTYPE/VADDR). 0: b543 (every
   crossing run decoded and copied). */
int p4_world_raw = 1;
static unsigned sw_raw_runs, sw_raw_stretches, sw_raw_tris, sw_cpu_tris, sw_behind;

enum { SW_RAW, SW_CUT, SW_SKIP };
/* b560 p4_world_raw_vfpu: a crossing run's position loop (s16 decode, packed projection, outcodes) on the VFPU, as
   guard_vfpu: lh + mtv + vi2f (x / 32768, exact), vtfm4 by the packed projection and by the four band planes, bit 0
   w < near (integer compare: near > 0), bits 1-4 the band planes' signs; off[] from the stored clip coordinates as
   the scalar loop. 0: scalar (b544). 2 (check): the scalar results are used, the VFPU ones counted where they differ.
   With p4_world_clip_stats 1 the crossing runs' time splits into the position loop, the triangle classification and
   raw words, and the CPU cut (world raw us line). */
int p4_world_raw_vfpu = 1; /* b561: on (PSP b560 tank battle: 47.84 -> 47.15 ms, check mode 0 diffs in 336,812 vertices) */
static unsigned sw_raw_us[4], sw_vf_checked, sw_vf_code_diffs, sw_vf_off_diffs;
static void sw_codes_vfpu(const char *pos, int stride, int count, const float m[4][4], float near, float (*c)[4],
                          unsigned char *code)
{
    float mm[16] __attribute__((aligned(16))), dd[16] __attribute__((aligned(16)));
    static const float coef[4][4] = { { -1, 0, 0, GUARD }, { 1, 0, 0, GUARD }, { 0, -1, 0, GUARD }, { 0, 1, 0, GUARD } };
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) {
            mm[i * 4 + k] = m[i][k];
            dd[i * 4 + k] = m[i][0] * coef[k][0] + m[i][1] * coef[k][1] + m[i][2] * coef[k][2] + m[i][3] * coef[k][3];
        }
    union { float f; int i; } nb = { near };
    if (count <= 0)
        return;
    int n = count, t0, t1, t2;
    __asm__ volatile(
        ".set push\n"
        ".set noreorder\n"
        "lv.q    C400, 0(%[mm])\n"
        "lv.q    C410, 16(%[mm])\n"
        "lv.q    C420, 32(%[mm])\n"
        "lv.q    C430, 48(%[mm])\n"
        "lv.q    C500, 0(%[dd])\n"
        "lv.q    C510, 16(%[dd])\n"
        "lv.q    C520, 32(%[dd])\n"
        "lv.q    C530, 48(%[dd])\n"
        "1:\n"
        "lh      %[t0], 0(%[pos])\n"
        "lh      %[t1], 2(%[pos])\n"
        "lh      %[t2], 4(%[pos])\n"
        "mtv     %[t0], S610\n"
        "mtv     %[t1], S611\n"
        "mtv     %[t2], S612\n"
        "vi2f.t  C610, C610, 15\n"
        "vone.s  S613\n"
        "vtfm4.q C700, E400, C610\n"
        "vtfm4.q C710, E500, C610\n"
        "sv.q    C700, 0(%[c])\n"
        "mfv     %[t0], S703\n"
        "slt     %[t0], %[t0], %[nb]\n"
        "mfv     %[t1], S710\n"
        "srl     %[t1], %[t1], 31\n"
        "sll     %[t1], %[t1], 1\n"
        "or      %[t0], %[t0], %[t1]\n"
        "mfv     %[t1], S711\n"
        "srl     %[t1], %[t1], 31\n"
        "sll     %[t1], %[t1], 2\n"
        "or      %[t0], %[t0], %[t1]\n"
        "mfv     %[t1], S712\n"
        "srl     %[t1], %[t1], 31\n"
        "sll     %[t1], %[t1], 3\n"
        "or      %[t0], %[t0], %[t1]\n"
        "mfv     %[t2], S713\n"
        "srl     %[t2], %[t2], 31\n"
        "sll     %[t2], %[t2], 4\n"
        "or      %[t0], %[t0], %[t2]\n"
        "sb      %[t0], 0(%[code])\n"
        "addu    %[pos], %[pos], %[st]\n"
        "addiu   %[c], %[c], 16\n"
        "addiu   %[n], %[n], -1\n"
        "bnez    %[n], 1b\n"
        "addiu   %[code], %[code], 1\n"
        ".set pop\n"
        : [pos] "+r"(pos), [c] "+r"(c), [code] "+r"(code), [n] "+r"(n), [t0] "=&r"(t0), [t1] "=&r"(t1), [t2] "=&r"(t2)
        : [mm] "r"(mm), [dd] "r"(dd), [nb] "r"(nb.i), [st] "r"(stride)
        : "memory");
}
/* b594 (experiments, each with its own switch; 0: b593's path):
   - p4_world_box_vfpu: a packet's run boxes classified on the VFPU against planes taken to model space (centre and half
     size, as guard_boxes_vfpu), instead of p4_static_screen's eight corners. A linear function's extremes over a box are
     at its corners, so the verdicts are the corner test's, with fixed margins: screen planes at 1.001 w, near at 0.999,
     band planes at 7.99 w (wider than p4_static_screen's eps for anything on screen). 2 (check): the scalar verdicts are
     used, the VFPU ones counted against them.
   - p4_world_codes: a crossing run's vertices as one word each: band plane signs in bits 7/15/23/31 (guard_distance's
     planes 1-4), screen plane signs (1.001 w) in bits 6/14/22/30, w < near in bit 0; vi2c packs four signs at once. A run
     with no band bit is drawn whole without a look at its triangles, one wholly outside a plane is skipped. A triangle
     outside one plane is skipped also with a corner behind near (homogeneous half spaces: it cannot show). 2 (check):
     every word also computed by the FPU, differences counted.
   (p4_world_gnear, b596 no effect, and p4_world_wb, b596 -0.1 ms, were removed.) */
int p4_world_box_vfpu = 1; /* b597: on (PSP b596 tank battle -2.0 ms, with codes -3.05; 120,576 boxes, 0 differences) */
int p4_world_codes = 1; /* b597: on (PSP b596 -1.9 ms; 535,552 codes, 0 differences; picture 0 px) */
static unsigned sw_wb_calls, sw_wb_bytes;
static unsigned sw_box_n, sw_box_diff[4][4], sw_codes_checked, sw_codes_diffs, sw_fast_whole, sw_fast_out;

enum { SW_BOX_CHUNK = 32 }; /* b607: 64 before; .bss is full */
/* planes[k] = the clip-space row coef[k] through m, as a column layout for vtfm4 (E = transposed) */
static void sw_planes(const float m[4][4], float kx, float ky, float q[16])
{
    for (int i = 0; i < 4; i++) {
        float wx = m[i][3] * kx, wy = m[i][3] * ky;
        q[i * 4] = wx - m[i][0];
        q[i * 4 + 1] = wx + m[i][0];
        q[i * 4 + 2] = wy - m[i][1];
        q[i * 4 + 3] = wy + m[i][1];
    }
}
/* b896: a run whose box crosses the guard band but whose triangles are short needs no look at its vertices. Take a triangle
   with a visible point P (|x| <= w) and any point Q of it, D = Q - P in model space, |D| <= L, the run's longest edge.
   x and w are linear, so x_Q - w_Q = (x_P - w_P) + D . (cx - cw) <= L K, and the same for -x, y and -y, with K the longest of
   |cx +- cw|, |cy +- cw| (the x, y, w columns of model * view * projection, no translation: it holds the FOV, the aspect
   and the model's scale). So |x_Q / w_Q|, |y_Q / w_Q| <= 1 + L K / w_Q: with L K <= 7 w over the whole box they are <= 8,
   today's band. A triangle with no visible point may leave the window: the GE drops it, nothing of it shows. Only runs
   wholly in front of the near plane, so nothing rests on the GE's near clip.
   Offline over three recorded cameras (tools/guard_compare.py): no triangle passed 5.4. */
static float sw_reach(const float m[4][4])
{
    float most = 0;
    for (int k = 0; k < 4; k++) {
        float sum = 0;
        for (int i = 0; i < 3; i++) {
            float d = m[i][k >> 1] + (k & 1 ? m[i][3] : -m[i][3]);
            sum += d * d;
        }
        most = sum > most ? sum : most;
    }
    return sqrtf(most);
}
static unsigned sw_short;
static void sw_boxes_vfpu(const P4StaticBatch *b, int n, const float m[4][4], float near, float reach, unsigned char *verdict)
{
    static float q[4][16] __attribute__((aligned(16)));
    static float nq[8] __attribute__((aligned(16)));
    static unsigned out[SW_BOX_CHUNK][4] __attribute__((aligned(16)));
    if (n <= 0)
        return;
    sw_planes(m, sw_sx, sw_sy, q[0]);
    sw_planes(m, GUARD - 0.01f, GUARD - 0.01f, q[2]);
    for (int i = 0; i < 16; i++)
        q[1][i] = i < 12 ? fabsf(q[0][i]) : 0, q[3][i] = i < 12 ? fabsf(q[2][i]) : 0;
    for (int i = 0; i < 4; i++)
        nq[i] = m[i][3], nq[4 + i] = i < 3 ? fabsf(m[i][3]) : 0;
    nq[3] -= near;
    const P4StaticBatch *p = b;
    unsigned *o = out[0];
    int left = n;
    __asm__ volatile(
        ".set push\n"
        ".set noreorder\n"
        "lv.q    C400, 0(%[q])\n"
        "lv.q    C410, 16(%[q])\n"
        "lv.q    C420, 32(%[q])\n"
        "lv.q    C430, 48(%[q])\n"
        "lv.q    C500, 64(%[q])\n"
        "lv.q    C510, 80(%[q])\n"
        "lv.q    C520, 96(%[q])\n"
        "lv.q    C530, 112(%[q])\n"
        "lv.q    C600, 128(%[q])\n"
        "lv.q    C610, 144(%[q])\n"
        "lv.q    C620, 160(%[q])\n"
        "lv.q    C630, 176(%[q])\n"
        "lv.q    C700, 192(%[q])\n"
        "lv.q    C710, 208(%[q])\n"
        "lv.q    C720, 224(%[q])\n"
        "lv.q    C730, 240(%[q])\n"
        "lv.q    C300, 0(%[nq])\n"
        "lv.q    C310, 16(%[nq])\n"
        "vone.s  S223\n"
        "vadd.s  S223, S223, S223\n" /* centre doubled: w = 2 */
        "vzero.s S233\n"
        "1:\n"
        "lv.s    S200, 0(%[b])\n"
        "lv.s    S201, 4(%[b])\n"
        "lv.s    S202, 8(%[b])\n"
        "lv.s    S210, 12(%[b])\n"
        "lv.s    S211, 16(%[b])\n"
        "lv.s    S212, 20(%[b])\n"
        "vadd.t  C220, C200, C210\n"
        "vsub.t  C230, C210, C200\n"
        "vtfm4.q C000, E400, C220\n"
        "vtfm4.q C010, E500, C230\n"
        "vtfm4.q C020, E600, C220\n"
        "vtfm4.q C030, E700, C230\n"
        "vdot.q  S110, C300, C220\n"
        "vdot.q  S111, C310, C230\n"
        "vadd.q  C000, C000, C010\n" /* screen planes: the largest value over the box */
        "vsub.q  C020, C020, C030\n" /* band planes: the smallest */
        "vadd.s  S102, S110, S111\n" /* w - near: largest, smallest */
        "vsub.s  S103, S110, S111\n"
        "vi2c.q  S100, C000\n"
        "vi2c.q  S101, C020\n"
        "addiu   %[b], %[b], 32\n"
        "addiu   %[n], %[n], -1\n"
        "sv.q    C100, 0(%[o])\n"
        "bnez    %[n], 1b\n"
        "addiu   %[o], %[o], 16\n"
        ".set pop\n"
        : [b] "+r"(p), [n] "+r"(left), [o] "+r"(o)
        : [q] "r"(q), [nq] "r"(nq)
        : "memory");
    for (int i = 0; i < n; i++) {
        const unsigned *c = out[i];
        verdict[i] = (c[0] & 0x80808080u) || c[2] >> 31 ? P4ST_OUT :
                     (c[1] & 0x80808080u) || c[3] >> 31 ? P4ST_CLIP : P4ST_EDGE;
        unsigned edge = p4_static_edge(b + i);
        if (verdict[i] == P4ST_CLIP && edge && !(c[3] >> 31)) { /* c[3]: 2 (the box's least w - near) */
            float ahead;
            memcpy(&ahead, c + 3, sizeof ahead);
            if (edge * reach <= 7 * (near + ahead * 0.5f))
                verdict[i] = P4ST_EDGE, sw_short++;
        }
    }
}

/* one word a vertex (see above); *all_or, *all_and over the run */
static void sw_codes_packed(const char *pos, int stride, int count, const float m[4][4], float near, unsigned *code,
                            unsigned *all_or, unsigned *all_and)
{
    static float q[2][16] __attribute__((aligned(16)));
    static float nq[4] __attribute__((aligned(16)));
    static const float (*made)[4];
    static float made_near, made_m[4][4], made_sx;
    if (made != m || made_near != near || made_sx != sw_sx || memcmp(made_m, m, sizeof made_m)) { /* once a packet, not once a run */
        sw_planes(m, GUARD, GUARD, q[0]);
        sw_planes(m, sw_sx, sw_sy, q[1]);
        for (int i = 0; i < 4; i++)
            nq[i] = m[i][3];
        nq[3] -= near;
        made = m, made_near = near, made_sx = sw_sx; /* sw_sy moves with sw_sx */
        memcpy(made_m, m, sizeof made_m);
    }
    unsigned o = 0, a = ~0u, t0, t1, t2, hi = 0x80808080u;
    int n = count;
    __asm__ volatile(
        ".set push\n"
        ".set noreorder\n"
        "lv.q    C400, 0(%[q])\n"
        "lv.q    C410, 16(%[q])\n"
        "lv.q    C420, 32(%[q])\n"
        "lv.q    C430, 48(%[q])\n"
        "lv.q    C500, 64(%[q])\n"
        "lv.q    C510, 80(%[q])\n"
        "lv.q    C520, 96(%[q])\n"
        "lv.q    C530, 112(%[q])\n"
        "lv.q    C600, 0(%[nq])\n"
        "1:\n"
        "lh      %[t0], 0(%[pos])\n"
        "lh      %[t1], 2(%[pos])\n"
        "lh      %[t2], 4(%[pos])\n"
        "mtv     %[t0], S610\n"
        "mtv     %[t1], S611\n"
        "mtv     %[t2], S612\n"
        "vi2f.t  C610, C610, 15\n"
        "vone.s  S613\n"
        "vtfm4.q C700, E400, C610\n"
        "vtfm4.q C710, E500, C610\n"
        "vdot.q  S720, C600, C610\n"
        "vi2c.q  S721, C700\n"
        "vi2c.q  S722, C710\n"
        "addu    %[pos], %[pos], %[st]\n"
        "mfv     %[t0], S721\n"
        "mfv     %[t1], S722\n"
        "mfv     %[t2], S720\n"
        "and     %[t0], %[t0], %[hi]\n"
        "and     %[t1], %[t1], %[hi]\n"
        "srl     %[t1], %[t1], 1\n"
        "srl     %[t2], %[t2], 31\n"
        "or      %[t0], %[t0], %[t1]\n"
        "or      %[t0], %[t0], %[t2]\n"
        "or      %[o], %[o], %[t0]\n"
        "and     %[a], %[a], %[t0]\n"
        "sw      %[t0], 0(%[code])\n"
        "addiu   %[n], %[n], -1\n"
        "bnez    %[n], 1b\n"
        "addiu   %[code], %[code], 4\n"
        ".set pop\n"
        : [pos] "+r"(pos), [code] "+r"(code), [n] "+r"(n), [o] "+r"(o), [a] "+r"(a), [t0] "=&r"(t0), [t1] "=&r"(t1), [t2] "=&r"(t2)
        : [q] "r"(q), [nq] "r"(nq), [st] "r"(stride), [hi] "r"(hi)
        : "memory");
    *all_or = o, *all_and = a;
}
static void sw_codes_check(const char *pos, int stride, int count, const float m[4][4], float near, const unsigned *code)
{
    for (int k = 0; k < count; k++) {
        const int16_t *p = (const void *)(pos + k * stride);
        float x = p[0] / 32768.0f, y = p[1] / 32768.0f, z = p[2] / 32768.0f, c[4];
        for (int a = 0; a < 4; a++)
            c[a] = x * m[0][a] + y * m[1][a] + z * m[2][a] + m[3][a];
        unsigned g = c[3] < near;
        for (int a = 0; a < 4; a++) {
            float v = a & 2 ? c[1] : c[0];
            v = a & 1 ? v : -v;
            g |= (unsigned)(GUARD * c[3] + v < 0) << (a * 8 + 7) | (unsigned)(1.001f * c[3] + v < 0) << (a * 8 + 6);
        }
        sw_codes_checked++, sw_codes_diffs += g != code[k];
    }
}
/* guard_outcode's bits (0 near, 1-4 band) of a packed word */
static inline unsigned sw_code_planes(unsigned w)
{
    return (w & 1) | (w >> 7 & 1) << 1 | (w >> 15 & 1) << 2 | (w >> 23 & 1) << 3 | (w >> 31) << 4;
}
/* b598: b561's classification (p4_world_codes 0: scalar or sw_codes_vfpu) in a cold function of its own: the active path
   no longer carries it. Outcodes go out in sw_codes_packed's word format (the cut reads the planes from it). */
static __attribute__((noinline, cold)) unsigned sw_classify_b561(const char *src, unsigned at_pos, const P4StaticHeader *h,
                                                                 const Mat4 projection, float near, int strip, int count, int triangles,
                                                                 unsigned char *kind, unsigned *word, int *raw_all_out, int *any_out)
{
    enum { SW_N = P4ST_BATCH_TRIANGLES * 3 };
    static struct SwOld { float vc[SW_N][4]; unsigned char code[SW_N], off[SW_N], vcode[SW_N]; } *w; /* b605: 3.6 KB out of .bss, taken when this path first runs */
    if (!w && !(w = memalign(16, sizeof *w))) { /* no room: every triangle through the CPU clipper, all planes: right, slow */
        for (int t = 0; t < triangles; t++)
            kind[t] = SW_CUT;
        for (int k = 0; k < count; k++)
            word[k] = 0x80808081u;
        *raw_all_out = 0, *any_out = 1;
        return sw_now();
    }
    float (*vc)[4] = w->vc;
    unsigned char *code = w->code, *off = w->off, *vcode = w->vcode;
    int raw_all = 1, any = 0, vf = p4_world_raw_vfpu;
    if (vf)
        sw_codes_vfpu(src + at_pos, h->stride, count, projection, near, vc, vf == 1 ? code : vcode);
    for (int k = 0; k < count && vf == 1; k++) { /* off[] from the VFPU's clip coordinates, as below */
        const float *c = vc[k];
        float limit = c[3] + (fabsf(c[0]) + fabsf(c[1]) + fabsf(c[3]) + 1) * 0.0001f;
        off[k] = (c[0] > limit) | (c[0] < -limit) << 1 | (c[1] > limit) << 2 | (c[1] < -limit) << 3;
    }
    for (int k = 0; k < count && vf != 1; k++) { /* positions only */
        const int16_t *q = (const void *)(src + k * h->stride + at_pos);
        float x = q[0] / 32768.0f, y = q[1] / 32768.0f, z = q[2] / 32768.0f, c[4];
        for (int a = 0; a < 4; a++)
            c[a] = x * projection[0][a] + y * projection[1][a] + z * projection[2][a] + projection[3][a];
        float limit = c[3] + (fabsf(c[0]) + fabsf(c[1]) + fabsf(c[3]) + 1) * 0.0001f;
        off[k] = (c[0] > limit) | (c[0] < -limit) << 1 | (c[1] > limit) << 2 | (c[1] < -limit) << 3;
        unsigned g = 0;
        for (int a = 0; a < 5; a++)
            g |= (unsigned)(guard_distance(c, a, near) < 0) << a;
        code[k] = g;
        if (vf == 2) { /* check: the VFPU's answer for the same vertex */
            const float *v = vc[k];
            float vl = v[3] + (fabsf(v[0]) + fabsf(v[1]) + fabsf(v[3]) + 1) * 0.0001f;
            unsigned voff = (v[0] > vl) | (v[0] < -vl) << 1 | (v[1] > vl) << 2 | (v[1] < -vl) << 3;
            sw_vf_checked++, sw_vf_code_diffs += vcode[k] != g, sw_vf_off_diffs += voff != off[k];
        }
    }
    unsigned r1 = sw_now();
    for (int t = 0; t < triangles; t++) {
        int first = strip ? t : t * 3;
        unsigned a = code[first], b1 = code[first + 1], c = code[first + 2];
        unsigned or_ = a | b1 | c, and_ = a & b1 & c;
        if (and_ & 1)
            kind[t] = SW_SKIP, sw_behind++;
        else if (or_ & 1)
            kind[t] = SW_CUT;
        else if (!(or_ & 30) || (and_ & 30) || (off[first] & off[first + 1] & off[first + 2]))
            kind[t] = SW_RAW;
        else
            kind[t] = SW_CUT;
        raw_all &= kind[t] == SW_RAW;
        any |= kind[t] != SW_SKIP;
    }
    for (int k = 0; k < count; k++) {
        unsigned c = code[k];
        word[k] = (c & 1) | (c >> 1 & 1) << 7 | (c >> 2 & 1) << 15 | (c >> 3 & 1) << 23 | (c >> 4 & 1) << 31;
    }
    *raw_all_out = raw_all, *any_out = any;
    return r1;
}
/* b812: a drawn run into the open PRIM range. A run that goes on from the range's last PRIM joins it (one PRIM, a longer
   count): list runs back to back, and strip windows (b812 packets: the next window starts 2 vertices before the last
   one ends, on an even vertex). Old strip runs (each its own strip, back to back) add their PRIM after it (the GE's
   VADDR runs on). Junes GE dump s812: 10,666 PRIMs against RenderWare's 952 for the same triangles. */
static unsigned *sw_prim, sw_from, sw_end, static_world_merged;
static unsigned *sw_emit_run(unsigned *out, const P4StaticHeader *h, const P4StaticMesh *m, const P4StaticBatch *b, int *open)
{
    unsigned prim = p4_static_prim(b), count = b->command & 0xffff;
    if (*open && (*sw_prim >> 16 & 7) == prim &&
        (prim == GU_TRIANGLES ? b->index == sw_end : b->index + 2 * h->stride == sw_end)) {
        *sw_prim = 0x04000000 | prim << 16 | ((b->index - sw_from) / h->stride + count);
        sw_end = b->index + count * h->stride;
        static_world_merged++;
        return out;
    }
    if (!*open || b->index != sw_end) {
        unsigned at = (unsigned)((const char *)h + b->index) + static_world_delta;
        *out++ = 0x12000000 | m->vtype;
        *out++ = 0x10000000 | (at >> 8 & 0xf0000);
        *out++ = 0x01000000 | (at & 0xffffff);
        static_world_ranges++;
        *open = 1;
    }
    sw_prim = out, sw_from = b->index, sw_end = b->index + count * h->stride;
    *out++ = 0x04000000 | prim << 16 | count;
    return out;
}

static int static_world_raw(const P4StaticHeader *h, const P4StaticMesh *m, const P4StaticBatch *b, const Mat4 projection, float near,
                            unsigned **words, int *open)
{
    const char *src = (const char *)h + b->index;
    int strip = p4_static_prim(b) == GU_TRIANGLE_STRIP, count = b->command & 0xffff;
    int triangles = strip ? count - 2 : count / 3;
    unsigned at_pos = p4_static_local_position(h->lit, 16);
    /* a strip of up to P4ST_BATCH_TRIANGLES * 3 vertices has 3 N - 2 triangles (persona4-portable fork, b651) */
    static unsigned char kind[P4ST_BATCH_TRIANGLES * 3 - 2];
    static unsigned word[P4ST_BATCH_TRIANGLES * 3];
    unsigned r0 = sw_now(), r1;
    int raw_all = 1, any = 0, packed = p4_world_codes;
    if (__builtin_expect(packed, 1)) { /* b594 */
        unsigned all_or, all_and;
        sw_codes_packed(src + at_pos, h->stride, count, projection, near, word, &all_or, &all_and);
        if (packed == 2)
            sw_codes_check(src + at_pos, h->stride, count, projection, near, word);
        r1 = sw_now();
        unsigned cut_bits = 0x80808081u;
        if (all_and) { /* wholly behind near or outside one plane */
            sw_fast_out++;
            *open = 0;
            if (p4_world_clip_stats)
                sw_raw_us[0] += r1 - r0;
            return 1;
        }
        if (!(all_or & cut_bits)) {
            sw_fast_whole++;
            goto classified;
        }
        for (int t = 0; t < triangles; t++) {
            int first = strip ? t : t * 3;
            unsigned a = word[first], b1 = word[first + 1], c = word[first + 2], or_ = a | b1 | c, and_ = a & b1 & c;
            if (and_ & 1)
                kind[t] = SW_SKIP, sw_behind++;
            else if (and_)
                kind[t] = or_ & 1 ? SW_SKIP : SW_RAW; /* RAW: the range stays whole, the GE shows nothing of it */
            else
                kind[t] = or_ & cut_bits ? SW_CUT : SW_RAW;
            raw_all &= kind[t] == SW_RAW;
            any |= kind[t] != SW_SKIP;
        }
        goto classified;
    }
    r1 = sw_classify_b561(src, at_pos, h, projection, near, strip, count, triangles, kind, word, &raw_all, &any);
classified:
    if (p4_world_clip_stats)
        sw_raw_us[0] += r1 - r0;
    unsigned *out = *words;
    if (raw_all) { /* the whole run as the packet has it */
        out = sw_emit_run(out, h, m, b, open);
        *words = out;
        sw_raw_runs++, sw_raw_tris += triangles;
        if (p4_world_clip_stats)
            sw_raw_us[1] += sw_now() - r1;
        return 1;
    }
    unsigned cut_us = 0, wb_us = 0;
    *open = 0;
    if (!any)
        return 1;
    if (strip) /* a raw stretch restarts the strip even: an odd first triangle goes through the clipper with its winding (fork, b651) */
        for (int t = 1; t < triangles; t += 2)
            if (kind[t] == SW_RAW && kind[t - 1] != SW_RAW)
                kind[t] = SW_CUT;
    int stride = h->lit ? sizeof(Vertex3DN) : sizeof(Vertex3D);
    for (int t = 0; t < triangles;) {
        int k0 = kind[t], u = t;
        while (u < triangles && kind[u] == k0)
            u++;
        if (k0 == SW_RAW) { /* triangles t..u-1 */
            int first = strip ? t : t * 3, n = strip ? u - t + 2 : (u - t) * 3;
            unsigned at = (unsigned)(src + first * h->stride) + static_world_delta;
            *out++ = 0x12000000 | m->vtype;
            *out++ = 0x10000000 | (at >> 8 & 0xf0000);
            *out++ = 0x01000000 | (at & 0xffffff);
            *out++ = 0x04000000 | (strip ? GU_TRIANGLE_STRIP : GU_TRIANGLES) << 16 | n;
            sw_raw_stretches++, sw_raw_tris += u - t;
        } else if (k0 == SW_CUT) {
            unsigned q0 = sw_now();
            int space = (MAX_VERTICES - vertex_used) * (int)sizeof(Vertex3D) / stride, emitted = 0;
            void *output = vertex_pool + vertex_used;
            for (int v = t; v < u; v++) {
                int first = strip ? v : v * 3, swap = strip && (v & 1);
                int ids[3] = { first + swap, first + 1 - swap, first + 2 };
                ClipVertex tri[3];
                for (int k = 0; k < 3; k++)
                    static_world_vertex(h, src + ids[k] * h->stride, &tri[k], projection);
                int same = 0;
                for (int k = 0; k < 3; k++) {
                    const Vertex3D *p = &tri[k].v, *q = &tri[(k + 1) % 3].v;
                    same |= p->x == q->x && p->y == q->y && p->z == q->z;
                }
                if (same)
                    continue;
                unsigned planes = sw_code_planes(word[ids[0]] | word[ids[1]] | word[ids[2]]);
                Vertex3D vv[GUARD_OUT_MAX];
                float nn[GUARD_OUT_MAX][3];
                int nv = clip_triangle_guard_fast(tri, near, vv, h->lit ? nn : 0, planes);
                if (nv > space - emitted)
                    return 0;
                sw_cpu_tris++;
                static_world_cut_tris += nv / 3;
                for (int k = 0; k < nv; k++, emitted++) {
                    if (h->lit)
                        ((Vertex3DN *)output)[emitted] = (Vertex3DN){vv[k].u, vv[k].v, vv[k].colour,
                            normal_s8(nn[k][0] / 127), normal_s8(nn[k][1] / 127), normal_s8(nn[k][2] / 127), 0, vv[k].x, vv[k].y, vv[k].z};
                    else
                        ((Vertex3D *)output)[emitted] = vv[k];
                }
            }
            if (emitted) {
                {
                    unsigned w0 = sw_now();
                    sceKernelDcacheWritebackRange(output, emitted * stride);
                    unsigned w1 = sw_now() - w0;
                    sw_raw_us[3] += w1, wb_us += w1, cut_us -= w1; /* b595: its own column */
                    sw_wb_calls++, sw_wb_bytes += emitted * stride;
                }
                sw_pad(output, emitted * stride); /* b755 */
                vertex_used += (emitted * stride + sizeof(Vertex3D) - 1) / sizeof(Vertex3D);
                unsigned type = (VT_3D & ~GU_INDEX_BITS) | (h->lit ? GU_NORMAL_8BIT : 0);
                out = draw_address(out, GU_TRIANGLES, type, emitted, 0, output);
            }
            cut_us += sw_now() - q0;
        }
        t = u;
    }
    *words = out;
    if (p4_world_clip_stats)
        sw_raw_us[2] += cut_us, sw_raw_us[1] += sw_now() - r1 - cut_us - wb_us;
    return 1;
}

/* b753 p4_world_inplace 1: the meshes' lists are written in place after one 2-word head at the frame list's current
   word and only the words used are taken (one sceGuGetMemory at the end, which writes the head's BASE+JUMP over them;
   the GE stalls at the head until then). 0: as b752, sceGuGetMemory of the worst case (8 words a triangle) per mesh.
   PSP b751 + Heaven-as-world-packets pack (s752, entrance field 20): the worst-case reservations filled the 128k-word
   frame list (peak 127.5k words, 26k-45k draws refused per 256 frames): characters and models blinked out step by
   step. */
int p4_world_inplace = 1;
/* each mesh's list for this frame into lists[i] (0: nothing of it to draw); 0: no room, the caller draws otherwise */
static int static_world_lists(const P4StaticHeader *h, const P4StaticMesh *m, Mat4 projection, float near,
                              const unsigned **lists)
{
    const char *base = (const void *)h;
    const P4StaticBatch *batches = (const void *)(base + h->batch_offset);
    /* worst case a run: a new range (VTYPE, BASE, VADDR, PRIM) or a cut draw (draw_address: up to 8 words); b544: a
       run may also alternate raw stretches and cut draws, at most 8 words a triangle */
    unsigned need = h->meshes * 2;
    for (unsigned k = 0; k < h->batches; k++) {
        unsigned c = batches[k].command & 0xffff;
        need += 8 + 8 * (p4_static_prim(batches + k) == GU_TRIANGLE_STRIP ? c - 2 : c / 3);
    }
    if (!compact_room(need * 4)) return 0;
    Mat4 packed;
    memcpy(packed, projection, sizeof packed);
    for (int j = 0; j < 4; j++) {
        for (int k = 0; k < 3; k++) {
            packed[3][j] += h->centre[k] * projection[k][j];
            packed[k][j] *= h->scale;
        }
    }
    int saved = vertex_used;
    unsigned clips = 0, words = 0, walk0 = sw_now(), clip_us = 0;
    int inplace = p4_world_inplace;
    unsigned *head = gu_list->current, *at = head + 2; /* inplace: head[0..1] become sceGuGetMemory's BASE+JUMP */
    float area = p4_static_pack == 2 ? 16 * 4 : 0, reach = sw_reach(projection);
    for (unsigned i = 0; i < h->meshes; i++, m++) {
        const P4StaticBatch *b = batches + m->prim;
        unsigned runs = m->words - 4, room = 2;
        for (unsigned k = 0; !inplace && k < runs; k++) {
            unsigned c = b[k].command & 0xffff;
            room += 8 + 8 * (p4_static_prim(b + k) == GU_TRIANGLE_STRIP ? c - 2 : c / 3);
        }
        unsigned *list = inplace ? at : sceGuGetMemory(room * 4), *out = list;
        int open = 0; /* a PRIM range is open: the next inside run only adds its PRIM */
        static unsigned char boxes[SW_BOX_CHUNK];
        int box_vfpu = !area && p4_static_near ? p4_world_box_vfpu : 0;
        for (unsigned j = 0; j < runs; j++, b++) {
            if (box_vfpu && !(j % SW_BOX_CHUNK)) /* b594 */
                sw_boxes_vfpu(b, runs - j < SW_BOX_CHUNK ? (int)(runs - j) : SW_BOX_CHUNK, projection, near,
                              reach, boxes);
            int verdict = box_vfpu == 1 ? boxes[j % SW_BOX_CHUNK]
                                        : p4_static_screen(b->lo, b->hi, projection, near, GUARD, area, p4_static_near);
            if (box_vfpu == 2)
                sw_box_n++, sw_box_diff[verdict == P4ST_INSIDE ? P4ST_EDGE : verdict][boxes[j % SW_BOX_CHUNK]]++;
            if (p4_world_clip_stats == 2)
                verdict = p4_static_screen(b->lo, b->hi, projection, near, GUARD, area, p4_static_near);
            static_world_runs++;
            if (verdict == P4ST_OUT) {
                open = 0;
                continue;
            }
            if (verdict == P4ST_CLIP) {
                prof_begin(PROF_GCLIP);
                unsigned c0 = sw_now();
                int ok;
                if (p4_world_raw)
                    ok = static_world_raw(h, m, b, packed, near * 1.001f, &out, &open);
                else
                    open = 0, ok = static_world_clip(h, b, packed, near * 1.001f, &out);
                clip_us += sw_now() - c0;
                prof_end(PROF_GCLIP);
                if (!ok) {
                    vertex_used = saved;
                    guard_pool_exhausted++;
                    return 0; /* inplace: nothing taken, the words after the head are overwritten later */
                }
                clips++;
                continue;
            }
            out = sw_emit_run(out, h, m, b, &open);
        }
        lists[i] = out == list ? 0 : list;
        if (inplace && out == list)
            continue; /* nothing drawn: no RET either */
        *out++ = 0x0b000000;
        if (!inplace) {
            sceKernelDcacheWritebackRange(list, (out - list) * 4);
            list_give_back(list, out); /* b721: room is the worst case (every run cut) */
        }
        words += out - list;
        at = out;
    }
    if (inplace && at > head + 2) {
        sceKernelDcacheWritebackRange(head + 2, (at - head - 2) * 4);
        unsigned *got = sceGuGetMemory((at - head - 2) * 4); /* head = BASE+JUMP past the lists; the stall moves after */
        if (got != head + 2)
            static_world_inplace_bad++;
    }
    static_world_clips += clips;
    static_world_words += words;
    if (wp_on)
        wp_runs += h->batches, wp_meshes += h->meshes;
    if (p4_world_clip_stats)
        sw_us[0] += sw_now() - walk0 - clip_us;
    return 1;
}

static void static_world_clip_report(void)
{
    if (p4_world_clip_stats || sw_tris) { /* two lines: p4_log cuts long ones */
        p4_log("world clip stats %d per 256 frames: us walk %u decode %u transform %u cut %u safe-out %u submit %u\n", p4_world_clip_stats,
               sw_us[0], sw_us[1], sw_us[2], sw_us[3], sw_us[4], sw_us[5]);
        p4_log("world clip counts per 256 frames: runs cut %u safe-only %u; vertices %u tris %u culled %u degenerate %u safe %u cut %u out %u\n",
               sw_runs_cut, sw_runs_safe_only, sw_vertices, sw_tris, sw_culled, sw_degen, sw_safe, sw_cut, sw_out);
    }
    if (p4_world_prof) {
        p4_log("world prof %d per 256 frames: calls %u runs %u meshes %u; us cache %u classify %u runs %u state %u meshes %u tail %u\n",
               p4_world_prof, wp_calls, wp_runs, wp_meshes, wp_us[WP_CACHE], wp_us[WP_CLASSIFY], wp_us[WP_RUNS], wp_us[WP_STATE],
               wp_us[WP_MESHES], wp_us[WP_TAIL]);
    }
    memset(wp_us, 0, sizeof wp_us);
    wp_calls = wp_runs = wp_meshes = 0;
    if (p4_world_clip_stats)
        p4_log("world raw us per 256 frames: positions %u classify+words %u cut %u writeback %u (calls %u bytes %u); walk %u\n", sw_raw_us[0], sw_raw_us[1], sw_raw_us[2], sw_raw_us[3], sw_wb_calls, sw_wb_bytes, sw_us[0]);
    sw_wb_calls = sw_wb_bytes = 0;
    if (p4_world_raw_vfpu == 2)
        p4_log("world raw vfpu check: vertices %u code diffs %u off diffs %u\n", sw_vf_checked, sw_vf_code_diffs, sw_vf_off_diffs);
    if (p4_world_codes || p4_world_box_vfpu)
        p4_log("world fast box %d codes %d per 256 frames: runs whole %u out %u; codes checked %u diffs %u\n",
               p4_world_box_vfpu, p4_world_codes, sw_fast_whole, sw_fast_out, sw_codes_checked, sw_codes_diffs);
    if (p4_world_box_vfpu == 2)
        p4_log("world box check %u: out/edge/clip by FPU (rows) and VFPU: %u %u %u / %u %u %u / %u %u %u\n", sw_box_n,
               sw_box_diff[P4ST_OUT][P4ST_OUT], sw_box_diff[P4ST_OUT][P4ST_EDGE], sw_box_diff[P4ST_OUT][P4ST_CLIP],
               sw_box_diff[P4ST_EDGE][P4ST_OUT], sw_box_diff[P4ST_EDGE][P4ST_EDGE], sw_box_diff[P4ST_EDGE][P4ST_CLIP],
               sw_box_diff[P4ST_CLIP][P4ST_OUT], sw_box_diff[P4ST_CLIP][P4ST_EDGE], sw_box_diff[P4ST_CLIP][P4ST_CLIP]);
    memset(sw_box_diff, 0, sizeof sw_box_diff);
    sw_box_n = sw_codes_checked = sw_codes_diffs = sw_fast_whole = sw_fast_out = 0;
    memset(sw_raw_us, 0, sizeof sw_raw_us);
    sw_vf_checked = sw_vf_code_diffs = sw_vf_off_diffs = 0;
    if (p4_world_raw && (sw_raw_runs || sw_raw_stretches || sw_cpu_tris))
        p4_log("world raw %d per 256 frames: whole runs %u stretches %u raw tris %u CPU tris %u behind near %u\n", p4_world_raw, sw_raw_runs,
               sw_raw_stretches, sw_raw_tris, sw_cpu_tris, sw_behind);
    sw_raw_runs = sw_raw_stretches = sw_raw_tris = sw_cpu_tris = sw_behind = 0;
    memset(sw_us, 0, sizeof sw_us);
    sw_tris = sw_degen = sw_culled = sw_safe = sw_cut = sw_out = sw_runs_cut = sw_runs_safe_only = sw_vertices = 0;
}
