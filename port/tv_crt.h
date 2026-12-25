/* Issue #71: native PSP implementation of the TV-world CRT post-process (FldNoiseUpdate).
 * Retail PS2 builds three 66-vertex oval vignette masks into framebuffer alpha (pixel_mask 0x00ffffff)
 * and blends: (1) zoomed display_raster edge doubling, (2) 14 horizontal scanline bands (fldEff_tvB),
 * and (3) 70 animated 64x64 colored noise tiles (fldEff_tvA) with ALPHA_1 = 0x54 (destination alpha).
 *
 * Checked against five PCSX2 GS dumps (Margaret, Heaven, entrance, Rise; 2026-12-22), the same in all:
 * - the zoom samples the other frame buffer: the previous finished frame with its UI, so the ghosts repeat and fade;
 * - it takes 0.01 of the 1024x512 texture off each side: 10.24 of 640 pixels across, 5.12 of 448 down;
 * - the third oval is also drawn in colour: a black texel over the scanline mask, which darkens the edges.
 *
 * PSP-optimized path:
 * - Pass 1 (display_raster zoom): precomputed 32-px-wide vertical column tiles (skipping the interior
 *   alpha==0 cells) so linear 8888 VRAM reads stay inside the GE's 8 KB texture cache, drawn directly
 *   from a static writeback'd buffer (0 per-frame CPU math, 0 display-list vertex memory).
 * - Pass 2 (fldEff_tvB scanlines): precomputed 66-vertex perimeter-clamped GU_TRIANGLE_STRIP.
 * - Pass 3 (fldEff_tvA animated noise): precomputed 8x11 corner alpha table (0 per-frame sqrtf),
 *   skipping the ~25 interior alpha==0 tiles, emitted in one GU_TRIANGLES batch. */
#ifndef P4_TV_CRT_H
#define P4_TV_CRT_H

extern void *func_003ef6d0(void);
extern void *func_003ef650(void *dict, const char *name);
extern unsigned RpRandom(void);

int p4_tv_crt = 1; /* 1: TV-world CRT post-process (issue #71); 0: off for PSP A/B */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
int p4_tv_crt_layers = 7; /* b871 diagnostic: 1 edge zoom, 2 scanlines, 4 noise; 8: the zoom from a copy of this frame, as b870 */
#else
#define p4_tv_crt_layers 7
#endif

typedef struct {
    int state;
    int blocked;
    int phases[7][10];
    void *tex_noise;
    void *tex_scan;
    int phase_toggle;
} FldNoisePspWork;

static float fld_crt_oval_t(float px, float py, float rx_in, float ry_in)
{
    float dx = px - 320.0f, dy = py - 224.0f;
    float d_in = sqrtf((dx * dx) / (rx_in * rx_in) + (dy * dy) / (ry_in * ry_in));
    if (d_in <= 1.0f)
        return 0.0f;
    float d_out = sqrtf((dx * dx) / (425.0f * 425.0f) + (dy * dy) / (375.0f * 375.0f));
    float r_in = 1.0f / d_in;
    float r_out = d_out > 1e-6f ? 1.0f / d_out : 1e6f;
    float denom = r_out - r_in;
    if (denom <= 1e-6f)
        return 1.0f;
    float t = (1.0f - r_in) / denom;
    return t <= 0.0f ? 0.0f : t >= 1.0f ? 1.0f : t;
}

/* Precomputed static geometry for Pass 1 (32-px vertical columns for GE texture cache),
 * Pass 2 (66-vertex scanline strip), and Pass 3 (8x11 noise grid corner alphas). */
static GuVertex *crt_zoom_v; /* 15 x 9 x 6 vertices, on the heap: 19 KB of BSS pushed .bss into the PS2 image (0x759a00) */
static int crt_zoom_n;
static float crt_zoom_tw, crt_zoom_th;

static unsigned fld_crt_zoom_alpha(float px, float py)
{
    return (unsigned)(240.0f * fld_crt_oval_t(px, py, 225.0f, 125.0f) + 0.5f);
}

static GuVertex crt_scan_v[66] __attribute__((aligned(64)));
static float crt_scan_tw, crt_scan_th;

static unsigned char crt_noise_alpha[8][11];
static int crt_noise_alpha_ready;

static void fld_crt_build_zoom(float tw, float th)
{
    enum { COLS = 15, ROWS = 9 }; /* 480 / 32 = 15 columns, 272 / 32 = 8.5 -> 9 rows */
    int n = 0;
    if (!crt_zoom_v && !(crt_zoom_v = memalign(64, COLS * ROWS * 6 * sizeof *crt_zoom_v))) {
        crt_zoom_n = 0;
        return;
    }
    for (int col = 0; col < COLS; col++) {
        float sx0 = (float)(col * 32), sx1 = sx0 + 32.0f;
        float px0 = sx0 * (640.0f / SCREEN_W), px1 = sx1 * (640.0f / SCREEN_W);
        float u0 = (10.24f + px0 * (619.52f / 640.0f)) * (tw / 640.0f);
        float u1 = (10.24f + px1 * (619.52f / 640.0f)) * (tw / 640.0f);
        for (int row = 0; row < ROWS; row++) {
            float sy0 = (float)(row * 32), sy1 = sy0 + 32.0f;
            if (sy1 > SCREEN_H) sy1 = SCREEN_H;
            float py0 = sy0 * (448.0f / SCREEN_H), py1 = sy1 * (448.0f / SCREEN_H);
            unsigned a00 = fld_crt_zoom_alpha(px0, py0), a10 = fld_crt_zoom_alpha(px1, py0);
            unsigned a01 = fld_crt_zoom_alpha(px0, py1), a11 = fld_crt_zoom_alpha(px1, py1);
            if (!(a00 | a10 | a01 | a11))
                continue;
            float v0 = (5.12f + py0 * (437.76f / 448.0f)) * (th / 448.0f);
            float v1 = (5.12f + py1 * (437.76f / 448.0f)) * (th / 448.0f);
            GuVertex c00 = { u0, v0, (a00 << 24) | 0x00ffffffu, sx0, sy0, 0 };
            GuVertex c10 = { u1, v0, (a10 << 24) | 0x00ffffffu, sx1, sy0, 0 };
            GuVertex c01 = { u0, v1, (a01 << 24) | 0x00ffffffu, sx0, sy1, 0 };
            GuVertex c11 = { u1, v1, (a11 << 24) | 0x00ffffffu, sx1, sy1, 0 };
            crt_zoom_v[n++] = c00; crt_zoom_v[n++] = c10; crt_zoom_v[n++] = c01;
            crt_zoom_v[n++] = c10; crt_zoom_v[n++] = c11; crt_zoom_v[n++] = c01;
        }
    }
    crt_zoom_n = n;
    crt_zoom_tw = tw;
    crt_zoom_th = th;
    sceKernelDcacheWritebackRange(crt_zoom_v, n * sizeof(GuVertex));
}

static void fld_crt_build_scan(float tw, float th)
{
    enum { SEG = 8, PERIM = SEG * 4 };
    const float sx = SCREEN_W / 640.0f, sy = SCREEN_H / 448.0f;
    for (int i = 0; i <= PERIM; i++) {
        int s = i % PERIM;
        int edge = s / SEG, k = s % SEG;
        float frac = (float)k / (float)SEG;
        float ox, oy;
        if (edge == 0)      { ox = 640.0f * frac;          oy = 0.0f; }
        else if (edge == 1) { ox = 640.0f;                 oy = 448.0f * frac; }
        else if (edge == 2) { ox = 640.0f * (1.0f - frac); oy = 448.0f; }
        else                { ox = 0.0f;                   oy = 448.0f * (1.0f - frac); }

        float dx = ox - 320.0f, dy = oy - 224.0f;
        float d_in = sqrtf((dx * dx) / (250.0f * 250.0f) + (dy * dy) / (150.0f * 150.0f));
        float ix = 320.0f + dx / d_in;
        float iy = 224.0f + dy / d_in;
        float t = fld_crt_oval_t(ox, oy, 250.0f, 150.0f);
        /* the scanlines at alpha a, then black at the same a: one blend of alpha 2a - a^2 and colour (1 - a) / (2 - a) */
        float a = t * (64.0f / 255.0f);
        unsigned oa = (unsigned)(255.0f * a * (2.0f - a) + 0.5f), oc = (unsigned)(255.0f * (1.0f - a) / (2.0f - a) + 0.5f);

        crt_scan_v[i * 2]     = (GuVertex){ (ox / 640.0f) * tw, (oy / 32.0f) * th, (oa << 24) | oc * 0x010101u, ox * sx, oy * sy, 0 };
        crt_scan_v[i * 2 + 1] = (GuVertex){ (ix / 640.0f) * tw, (iy / 32.0f) * th, 0x00808080u,              ix * sx, iy * sy, 0 };
    }
    crt_scan_tw = tw;
    crt_scan_th = th;
    sceKernelDcacheWritebackRange(crt_scan_v, sizeof crt_scan_v);
}

static void fld_crt_build_noise_alpha(void)
{
    for (int row = 0; row <= 7; row++)
        for (int col = 0; col <= 10; col++)
            crt_noise_alpha[row][col] = (unsigned char)(128.0f * fld_crt_oval_t((float)(col * 64), (float)(row * 64), 225.0f, 125.0f) + 0.5f);
    crt_noise_alpha_ready = 1;
}

static void fld_noise_draw(void *node, void *work_ptr)
{
    (void)node;
    FldNoisePspWork *work = (FldNoisePspWork *)work_ptr;
    if (SKIPPING || !p4_tv_crt || !work || work->blocked || rtt_target)
        return;
    if (!list_room_id(LK_2D, work, 0, 512))
        return;

    begin_frame();
    translucent_flush();
    gu_dirty();

    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_STENCIL_TEST);
    sceGuDisable(GU_FOG);
    sceGuDisable(GU_CULL_FACE);
    sceGuDisable(GU_LIGHTING);
    sceGuDisable(GU_CLIP_PLANES);
    sceGuDepthMask(GU_TRUE);
    sceGuPixelMask(0);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);

    const int fmt = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D;

    /* Pass 1: CRT edge zoom/doubling distortion (32-px vertical columns for GE texture cache). */
    if (p4_tv_crt_layers & 1) {
        int front = display_front_mode;
        display_front_mode = !(p4_tv_crt_layers & 8);
        bind_raster(&display_raster, GU_CLAMP);
        display_front_mode = front;
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        if (crt_zoom_tw != texture_w || crt_zoom_th != texture_h)
            fld_crt_build_zoom(texture_w, texture_h);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
        if (crt_zoom_n > 0)
            sceGuDrawArray(GU_TRIANGLES, fmt, crt_zoom_n, 0, crt_zoom_v);
    }

    /* Pass 2: CRT horizontal scanlines (fldEff_tvB, precomputed 66-vertex strip). */
    if (work->tex_scan && (p4_tv_crt_layers & 2)) {
        Raster *r = *(Raster **)work->tex_scan;
        if (r && r->originalPixels) {
            bind_raster(r, GU_REPEAT);
            sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
            if (crt_scan_tw != texture_w || crt_scan_th != texture_h)
                fld_crt_build_scan(texture_w, texture_h);
            sceGuDrawArray(GU_TRIANGLE_STRIP, fmt, 66, 0, crt_scan_v);
        }
    }

    /* Pass 3: animated colored CRT noise tiles (fldEff_tvA, precomputed 8x11 alpha table). */
    work->phase_toggle ^= 1;
    if (work->tex_noise && (p4_tv_crt_layers & 4)) {
        Raster *r = *(Raster **)work->tex_noise;
        if (r && r->originalPixels) {
            static const float uvc[4][2] = { {0, 0}, {1, 0}, {0, 1}, {1, 1} };
            const float sx = SCREEN_W / 640.0f, sy = SCREEN_H / 448.0f;
            if (!crt_noise_alpha_ready)
                fld_crt_build_noise_alpha();
            bind_raster(r, GU_CLAMP);
            sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
            GuVertex *quads = sceGuGetMemory(70 * 6 * sizeof *quads);
            int n = 0;
            for (int row = 0; row < 7; row++) {
                float sy0 = (float)(row * 64) * sy, sy1 = (float)((row + 1) * 64) * sy;
                for (int col = 0; col < 10; col++) {
                    int phase = work->phases[row][col] & 3;
                    if (work->phase_toggle)
                        work->phases[row][col] = (phase + 1) & 3;
                    unsigned a00 = crt_noise_alpha[row][col];
                    unsigned a10 = crt_noise_alpha[row][col + 1];
                    unsigned a01 = crt_noise_alpha[row + 1][col];
                    unsigned a11 = crt_noise_alpha[row + 1][col + 1];
                    if (!(a00 | a10 | a01 | a11))
                        continue;
                    float sx0 = (float)(col * 64) * sx, sx1 = (float)((col + 1) * 64) * sx;
                    int p1 = (phase + 1) & 3, p2 = (phase + 2) & 3, p3 = (phase + 3) & 3;
                    GuVertex c00 = { uvc[phase][0] * texture_w, uvc[phase][1] * texture_h, (a00 << 24) | 0x00ffffffu, sx0, sy0, 0 };
                    GuVertex c10 = { uvc[p1][0] * texture_w,    uvc[p1][1] * texture_h,    (a10 << 24) | 0x00ffffffu, sx1, sy0, 0 };
                    GuVertex c01 = { uvc[p2][0] * texture_w,    uvc[p2][1] * texture_h,    (a01 << 24) | 0x00ffffffu, sx0, sy1, 0 };
                    GuVertex c11 = { uvc[p3][0] * texture_w,    uvc[p3][1] * texture_h,    (a11 << 24) | 0x00ffffffu, sx1, sy1, 0 };
                    quads[n++] = c00; quads[n++] = c10; quads[n++] = c01;
                    quads[n++] = c10; quads[n++] = c11; quads[n++] = c01;
                }
            }
            if (n > 0)
                sceGuDrawArray(GU_TRIANGLES, fmt, n, 0, quads);
        }
    }

    if (feedback_captured)
        feedback_dirty = 2;
    gu_dirty();
}

int FldNoiseUpdate(void *task)
{
    if (!task)
        return 0;
    FldNoisePspWork *work = *(FldNoisePspWork **)((char *)task + 0x38);
    if (!work || work->blocked)
        return 0;
    if (work->state == 0) {
        void *dict = func_003ef6d0();
        work->tex_noise = dict ? func_003ef650(dict, "field/fldEff_tvA") : 0;
        work->tex_scan = dict ? func_003ef650(dict, "field/fldEff_tvB") : 0;
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 10; col++)
                work->phases[row][col] = (int)(RpRandom() & 3u);
        work->phase_toggle = 0;
        work->state = 1;
        return 0;
    }
    if (work->state == 1) {
        unsigned char *node = PrimAllocQueueNode();
        if (node) {
            *(void **)(node + 8) = (void *)fld_noise_draw;
            *(void **)(node + 16) = work;
            PrimAppendNode((void *)(0x00794930 + P4_K), node);
        }
    }
    return 0;
}

#endif
