/* Immediate 2D (moved from rwsky.c, b322; included once, at the same place): Im2D draws in PS2 screen space,
   feedback captures, alpha masks, GS alpha-test modes, TV rings, silhouette tint, the FPS overlay digits. */
/* Immediate 2D. Vertices are the game's 64-byte RwSky2DVertex in PS2 screen space, 640 by 448. */
typedef struct { float x, y, z, camZ, u, v, recipZ, pad, r, g, b, a, nx, ny, nz, pad2; } Vertex2D;
typedef struct { float u, v; unsigned colour; float x, y, z; } GuVertex;
#include "feedback.h"
#include "ui_quad.h"

/* PSPLINK A/B control: keep the original pass available for image comparisons. */
int p4_feedback_sprites = 1;

static int pow2_at_least(int n)
{
    int size = 1;
    while (size < n)
        size <<= 1;
    return size;
}

static float texture_w, texture_h;

static void capture_feedback(void)
{
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    FB_COPY(1, 512 * 512 * 4);
    sceGuCopyImage(GU_PSM_8888, 0, 0, SCREEN_W, SCREEN_H, STRIDE,
                   (void *)((unsigned)draw_buffer | 0x04000000), 0, 0, 512, feedback_pixels);
    sceGuTexSync();
    /* GS region-clamp stops at 639/447; extend those edge pixels to the GE texture's power-of-two boundary. */
    for (int x = SCREEN_W; x < 512;) {
        int n = x == SCREEN_W ? 1 : x - SCREEN_W;
        if (n > 512 - x) n = 512 - x;
        sceGuCopyImage(GU_PSM_8888, x == SCREEN_W ? SCREEN_W - 1 : SCREEN_W, 0, n, SCREEN_H,
                       512, feedback_pixels, x, 0, 512, feedback_pixels);
        sceGuTexSync();
        x += n;
    }
    for (int y = SCREEN_H; y < 512;) {
        int n = y == SCREEN_H ? 1 : y - SCREEN_H;
        if (n > 512 - y) n = 512 - y;
        sceGuCopyImage(GU_PSM_8888, 0, y == SCREEN_H ? SCREEN_H - 1 : SCREEN_H, 512, n,
                       512, feedback_pixels, 0, y, 512, feedback_pixels);
        sceGuTexSync();
        y += n;
    }
    sceGuTexFlush();
}

/* Half-size screen copy in free VRAM past the depth buffer (0x154000..0x194000). The dream's ~90 fog puffs each sample
   the screen copy: from a 1 MB RAM texture that cost ~50 ms of GE per frame. The puffs are soft, a quarter of the texels
   from VRAM keeps the look. */
enum { HALF_W = SCREEN_W / 2, HALF_H = SCREEN_H / 2, HALF_VRAM = 2 * STRIDE * SCREEN_H * 4 + STRIDE * SCREEN_H * 2 };
/* 0: full-size copy in RAM, as b60; 1: full-size copy in VRAM (same pixels); 2: half size in VRAM */
int p4_feedback_half = 1;

static void capture_feedback_vram(void)
{
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    void *dst = (void *)(0x04000000 + HALF_VRAM), *src = (void *)((unsigned)draw_buffer | 0x04000000);
    FB_COPY(1, (SCREEN_W + 1) * (SCREEN_H + 1) * 4);
    sceGuCopyImage(GU_PSM_8888, 0, 0, SCREEN_W, SCREEN_H, STRIDE, src, 0, 0, STRIDE, dst);
    sceGuTexSync();
    /* one column and one row past the picture repeat its edge, for bilinear reads at the border */
    sceGuCopyImage(GU_PSM_8888, SCREEN_W - 1, 0, 1, SCREEN_H, STRIDE, dst, SCREEN_W, 0, STRIDE, dst);
    sceGuTexSync();
    sceGuCopyImage(GU_PSM_8888, 0, SCREEN_H - 1, SCREEN_W + 1, 1, STRIDE, dst, 0, SCREEN_H, STRIDE, dst);
    sceGuTexSync();
    sceGuTexFlush();
}

/* Issue #76: update only the dirty rectangle of HALF_VRAM when RGB was drawn to draw_buffer
   between consecutive display_raster binds (e.g. multi-pass effBlurFilter radial blur). */
static void capture_feedback_vram_rect(int x0, int y0, int x1, int y1)
{
    gu_dirty();
    x0 = x0 < 0 ? 0 : (x0 & ~3);
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > SCREEN_W ? SCREEN_W : ((x1 + 3) & ~3);
    if (x1 > SCREEN_W) x1 = SCREEN_W;
    y1 = y1 > SCREEN_H ? SCREEN_H : y1;
    if (x0 >= x1 || y0 >= y1)
        return;
    void *dst = (void *)(0x04000000 + HALF_VRAM), *src = (void *)((unsigned)draw_buffer | 0x04000000);
    int w = x1 - x0, h = y1 - y0;
    FB_COPY(0, w * h * 4);
    sceGuCopyImage(GU_PSM_8888, x0, y0, w, h, STRIDE, src, x0, y0, STRIDE, dst);
    sceGuTexSync();
    if (x1 == SCREEN_W) {
        sceGuCopyImage(GU_PSM_8888, SCREEN_W - 1, y0, 1, h, STRIDE, dst, SCREEN_W, y0, STRIDE, dst);
        sceGuTexSync();
    }
    if (y1 == SCREEN_H) {
        int bw = x1 == SCREEN_W ? w + 1 : w;
        sceGuCopyImage(GU_PSM_8888, x0, SCREEN_H - 1, bw, 1, STRIDE, dst, x0, SCREEN_H, STRIDE, dst);
        sceGuTexSync();
    }
    sceGuTexFlush();
}
static int feedback_half_now;
/* Issue #56: hFadeTaskUpdate (mdlEffectDrawScreenTexture) samples the previous frame's displayed image
   (front buffer) for both the radial zoom-blur feedback loop (case 2) and the expanding TV-shape reveal
   into battle (case 1). Bind the front buffer directly without touching draw_buffer or feedback_captured. */
static int display_front_mode;
void p4_display_front(int on) { display_front_mode = on; }

/* b875: effBlurFilter's additive pass in a battle (Persona summon, skills, the radial blur of the big light skill):
   ALPHA 0x58, the screen times the alpha the pass before wrote. 9 PCSX2 GS dumps (20261222203034..203118) read the
   previous finished frame, once a frame, no copy; the port copied this frame. Only in a battle (sequence 6), only quads
   over half the screen and only where the picture's own pixels are read: fusion (Velvet Room) and the Steamy Bathhouse
   haze have no dumps and stay on the copy. */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
int p4_blur_front = 1; /* 0: from a copy of this frame, as b873 */
#else
#define p4_blur_front 1
#endif
void p4_scene_where(int *sequence, int *field, int *room, int *encounter);
static int battle_blur(const Vertex2D *v, const unsigned short *indices, int count)
{
    if ((sky_state[2] & 0xff) != 0x58 || pixel_mask || rtt_target || count < 4 || count > 6)
        return 0;
    int sequence, field, room, encounter;
    p4_scene_where(&sequence, &field, &room, &encounter);
    if (sequence != 6)
        return 0;
    const Vertex2D *l = &v[indices ? indices[0] : 0], *r = l, *t = l, *b = l;
    for (int i = 1; i < count; i++) {
        const Vertex2D *p = &v[indices ? indices[i] : i];
        l = p->x < l->x ? p : l, r = p->x > r->x ? p : r;
        t = p->y < t->y ? p : t, b = p->y > b->y ? p : b;
    }
    float w = r->x - l->x, h = b->y - t->y;
    int ok = w > 0 && h > 0 && w * h >= 640 * 448 / 2;
    if (ok) { /* the texture coordinates at the screen's edges: past the picture the front buffer has no repeated edge */
        float du = (r->u - l->u) / w, dv = (b->v - t->v) / h;
        float u0 = l->x < 0 ? l->u - l->x * du : l->u, u1 = r->x > 640 ? r->u - (r->x - 640) * du : r->u;
        float v0 = t->y < 0 ? t->v - t->y * dv : t->v, v1 = b->y > 448 ? b->v - (b->y - 448) * dv : b->v;
        ok = u0 > -0.002f && v0 > -0.002f && u1 < 1.002f && v1 < 1.002f;
    }
    if (!ok)
        FL_ADD(left, 1);
    else if (p4_blur_front)
        FL_ADD(front, 1);
    else
        FL_ADD(copied, 1);
    return ok && p4_blur_front;
}
static void capture_feedback_half(void)
{
    gu_dirty(); /* raw sceGu below: the mesh state cache no longer holds */
    static const int states[] = { GU_DEPTH_TEST, GU_BLEND, GU_ALPHA_TEST, GU_STENCIL_TEST, GU_FOG, GU_CULL_FACE, GU_LIGHTING };
    int was[sizeof states / sizeof *states];
    for (unsigned i = 0; i < sizeof states / sizeof *states; i++) {
        was[i] = sceGuGetStatus(states[i]);
        sceGuDisable(states[i]);
    }
    sceGuDrawBufferList(GU_PSM_8888, (void *)HALF_VRAM, 256);
    sceGuScissor(0, 0, 256, 256);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexImage(0, 512, 512, STRIDE, (void *)((unsigned)draw_buffer | 0x04000000));
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    /* 32-pixel strips for the texture cache, plus one column and one row repeating the edge for bilinear reads */
    typedef struct { float u, v; float x, y, z; } V;
    int strips = HALF_W / 32 + 2;
    V *v = sceGuGetMemory(strips * 2 * sizeof(V));
    int n = 0;
    for (int x = 0; x < HALF_W; x += 32, n += 2) {
        v[n] = (V){ x * 2.0f, 0, x, 0, 0 };
        v[n + 1] = (V){ (x + 32) * 2.0f, SCREEN_H, x + 32, HALF_H, 0 };
    }
    v[n] = (V){ SCREEN_W - 1.0f, 0, HALF_W, 0, 0 };
    v[n + 1] = (V){ SCREEN_W - 1.0f, SCREEN_H, 256, HALF_H, 0 };
    v[n + 2] = (V){ 0, SCREEN_H - 1.0f, 0, HALF_H, 0 };
    v[n + 3] = (V){ SCREEN_W, SCREEN_H - 1.0f, 256, HALF_H + 8, 0 };
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_2D, n + 4, 0, v);
    sceGuDrawBufferList(GU_PSM_8888, draw_buffer, STRIDE);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    for (unsigned i = 0; i < sizeof states / sizeof *states; i++)
        if (was[i])
            sceGuEnable(states[i]);
    sceGuTexFlush();
}

/* The bound texture's smallest alpha for draw_tested: 255 without a texture, 0 when not known. */
static unsigned bound_alpha_min, bound_alpha_max = 255;
/* wrap: GU_REPEAT or GU_CLAMP for both axes, or TEX_WRAP_UV(u, v) for one each (PTank textures). */
#define TEX_WRAP_UV(u, v) (2 + (u) + 2 * (v))
static void tex_wrap(int wrap)
{
    if (wrap < 2)
        sceGuTexWrap(wrap, wrap);
    else
        sceGuTexWrap((wrap - 2) & 1, (wrap - 2) >> 1);
}
static void bind_raster_body(Raster *r, int wrap);
/* b374 p4_tex2d_census 1 (poke): the 2D draws' textures by depth and size over the next window (256 frames), to find
   32-bit images (portraits, UI) worth a CLUT8 copy: "tex2d" lines, the biggest 12 by texel bytes x binds. */
#ifdef P4_HW_PROFILE
int p4_tex2d_census = 0;
#else
#define p4_tex2d_census 0
#endif
static int tex2d_now;
enum { TEX2D_SLOTS = 128 };
static struct { const Raster *r; unsigned short w, h; unsigned char depth; unsigned binds; } *tex2d;
static void tex2d_note(const Raster *r)
{
    if (!r || !r->originalPixels || (!tex2d && !(tex2d = calloc(TEX2D_SLOTS, sizeof *tex2d))))
        return;
    for (int i = 0; i < TEX2D_SLOTS; i++)
        if (tex2d[i].r == r || !tex2d[i].r) {
            tex2d[i].r = r, tex2d[i].w = r->width, tex2d[i].h = r->height, tex2d[i].depth = r->depth, tex2d[i].binds++;
            return;
        }
}
static void tex2d_report(void)
{
    if (!tex2d)
        return;
    unsigned by_depth[4] = { 0 }, bytes_depth[4] = { 0 };
    for (int i = 0; i < TEX2D_SLOTS && tex2d[i].r; i++) {
        int d = tex2d[i].depth == 32 ? 3 : tex2d[i].depth == 16 ? 2 : tex2d[i].depth == 8 ? 1 : 0;
        by_depth[d]++, bytes_depth[d] += tex2d[i].w * tex2d[i].h * tex2d[i].depth / 8;
    }
    p4_log("tex2d textures by depth 4/8/16/32: %u %u %u %u, KB %u %u %u %u\n", by_depth[0], by_depth[1], by_depth[2], by_depth[3],
           bytes_depth[0] >> 10, bytes_depth[1] >> 10, bytes_depth[2] >> 10, bytes_depth[3] >> 10);
    for (int k = 0; k < 12; k++) {
        int best = -1;
        unsigned best_cost = 0;
        for (int i = 0; i < TEX2D_SLOTS && tex2d[i].r; i++) {
            unsigned cost = tex2d[i].w * tex2d[i].h * tex2d[i].depth / 8 * (tex2d[i].binds ? 1 : 0);
            if (tex2d[i].binds && cost >= best_cost)
                best = i, best_cost = cost;
        }
        if (best < 0)
            break;
        { /* b483: swizzled (levels) or rows, read now from the raster */
            const SwizzleHead *sh = swizzle_head(tex2d[best].r->originalPixels);
            p4_log("tex2d %dx%dx%d binds %u raster %x swizzled %d levels %u pixels %x\n", tex2d[best].w, tex2d[best].h, tex2d[best].depth,
                   tex2d[best].binds, (unsigned)tex2d[best].r, sh != 0, sh ? sh->levels : 0, (unsigned)tex2d[best].r->originalPixels);
        }
        tex2d[best].binds = 0;
    }
    free(tex2d), tex2d = 0;
}
/* b1395 fill diagnostics (GE texture fetch): p4_probe_tlevel N draws every mipmapped texture from mip level N,
   p4_probe_tfilter 1 samples nearest instead of bilinear. Pictures change; for A/B of GE wait only. */
#ifdef P4_HW_PROFILE
int p4_probe_tlevel = 0, p4_probe_tfilter = 0;
#else
#define p4_probe_tlevel 0
#define p4_probe_tfilter 0
#endif
/* b1395 p4_mip_bias: the GE's automatic mip level moved by this many sixteenths of a level (TLEVEL bias, signed 4.4):
   16 picks one level smaller, a quarter of the texels. b1394 dialogue: p4_mipmaps 0 took the GE wait 14 -> 36 ms and
   the CPU +11.5 ms (shared bus), so texel reads from RAM are the GE's cost. 0: as before. */
int p4_mip_bias = 0;
static void bind_raster(Raster *r, int wrap)
{
    if (tex2d_now && p4_tex2d_census)
        tex2d_note(r);
    if ((sl_recording || sk_recording) && r) /* b439: the rasters a static list binds key it; b861: a skin list's too */
        sl_tex_note(r);
    unsigned kept = kept_textures;
    rtt_sampled += r && r != &display_raster && rtt_find(r); /* b330 */
    if (p4_clut32 && r && r->depth == 32 && r != &display_raster && !rtt_find(r))
        r = clut32_find(r); /* b370 */
    else if (p4_swz_copy && tex2d_now && r && (r->depth == 8 || r->depth == 4) && r != &display_raster && !rtt_find(r))
        r = swz_find(r); /* b484 */
    prof_begin(PROF_TBIND);
    bind_raster_body(r, wrap);
    prof_end(PROF_TBIND);
    if (clut32_slots && r && (const char *)r >= (const char *)clut32_slots && (const char *)r < (const char *)(clut32_slots + CLUT32_SLOTS)) {
        const Clut32 *slot = (const Clut32 *)((const char *)r - offsetof(Clut32, copy));
        if (slot->pw) /* b491: the 2D UVs span the prescaled part of the buffer */
            texture_w = slot->pw, texture_h = slot->ph;
    }
    textures_bound += kept_textures == kept;
}
#include "vram_span.h" /* b605 */
static void bind_raster_body(Raster *r, int wrap)
{
    if (r != &display_raster && gu_mesh_mode) {
        const void *pixels = r ? r->originalPixels : 0, *palette = r ? r->palette : 0;
        if (gs.tex_known && gs.tex_raster == r && gs.tex_wrap == wrap && gs.tex_pixels == pixels && gs.tex_palette == palette &&
            gs.tex_generation == texture_generation) {
            kept_textures++;
            return;
        } /* bound_alpha_min, texture_w and texture_h are still this raster's */
        gs.tex_known = 1, gs.tex_raster = r, gs.tex_wrap = wrap, gs.tex_pixels = pixels, gs.tex_palette = palette;
        gs.tex_generation = texture_generation;
    }
    bound_alpha_min = 0, bound_alpha_max = 255;
    if (r == &display_raster) {
        gs.tex_known = 0;
        if (display_front_mode) {
            void *shown = (void *)(0x04000000 | (unsigned)(draw_buffer ? (void *)0 : (void *)(STRIDE * SCREEN_H * 4)));
            int filter = render_state[RS_TEXTURE_FILTER] == RW_FILTER_NEAREST ? GU_NEAREST : GU_LINEAR;
            sceGuEnable(GU_TEXTURE_2D);
            sceGuTexMode(GU_PSM_8888, 0, 0, 0);
            sceGuTexImage(0, 512, 512, STRIDE, shown);
            sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
            sceGuTexFilter(filter, filter);
            tex_wrap(wrap);
            texture_w = SCREEN_W;
            texture_h = SCREEN_H;
            sceGuTexFlush();
            return;
        }
        /* The effects that come here sample this frame's scene before filtering. The PS2 reads the previous finished frame
           instead wherever a GS dump exists: the CRT zoom (b873) and the battle blur (b875) no longer come here.
           Issue #76: recapture when draw_buffer received RGB draws since the last capture so effects drawn later in
           the frame (Persona summons, fusions, SL events) and multi-pass radial blurs see the current framebuffer. */
        if (!feedback_captured) {
            feedback_half_now = p4_feedback_half;
            if (!feedback_half_now && !feedback_ram_ready())
                feedback_half_now = 1; /* b587: a poke without room; rtt_get takes the VRAM copy only with this buffer */
            if (feedback_half_now == 2)
                capture_feedback_half();
            else if (feedback_half_now == 1)
                capture_feedback_vram();
            else
                capture_feedback();
            feedback_captured = 1;
            feedback_dirty = 0, fb_dx0 = fb_dy0 = fb_dx1 = fb_dy1 = 0;
        } else if (feedback_dirty) {
            if (feedback_half_now == 1) {
                if (feedback_dirty == 1 && fb_dx0 < fb_dx1 && fb_dy0 < fb_dy1)
                    capture_feedback_vram_rect(fb_dx0, fb_dy0, fb_dx1, fb_dy1);
                else
                    capture_feedback_vram();
                feedback_dirty = 0, fb_dx0 = fb_dy0 = fb_dx1 = fb_dy1 = 0;
            } else if (feedback_dirty == 2) {
                if (feedback_half_now == 2)
                    capture_feedback_half();
                else
                    capture_feedback();
                feedback_dirty = 0, fb_dx0 = fb_dy0 = fb_dx1 = fb_dy1 = 0;
            }
        }
        sceGuEnable(GU_TEXTURE_2D);
        sceGuTexMode(GU_PSM_8888, 0, 0, 0);
        /* b323 (from MeMeNT0xMoRii's fork, home23): mdlEffectDrawScreenTexture asks for point filtering on the
           unscaled copies and linear on the zoom layers; the reduced copy keeps its linear upscale. */
        int filter = render_state[RS_TEXTURE_FILTER] == RW_FILTER_NEAREST ? GU_NEAREST : GU_LINEAR;
        if (feedback_half_now == 1) {
            sceGuTexImage(0, 512, 512, STRIDE, (void *)(0x04000000 + HALF_VRAM));
            sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
            sceGuTexFilter(filter, filter);
            tex_wrap(wrap);
            texture_w = SCREEN_W;
            texture_h = SCREEN_H;
            return;
        }
        if (feedback_half_now == 2) {
            sceGuTexImage(0, 256, 256, 256, (void *)(0x04000000 + HALF_VRAM));
            sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
            sceGuTexFilter(GU_LINEAR, GU_LINEAR);
            tex_wrap(wrap);
            texture_w = HALF_W;
            texture_h = HALF_H;
            return;
        }
        sceGuTexImage(0, 512, 512, 512, feedback_pixels);
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGB);
        sceGuTexFilter(filter, filter);
        tex_wrap(wrap);
        texture_w = SCREEN_W;
        texture_h = SCREEN_H;
        return;
    }
    const RttSlot *drawn = rtt_find(r);
    if (drawn) { /* a camera texture: sample its VRAM rectangle, power-of-two sized so 0..1 UVs cover it */
        st_enable(GU_TEXTURE_2D, 1);
        sceGuTexMode(drawn->psm, 0, 0, 0);
        sceGuTexImage(0, drawn->w, drawn->h, drawn->w, (void *)(0x04000000 + drawn->offset));
        sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexLevelMode(GU_TEXTURE_AUTO, 0);
        tex_wrap(wrap);
        texture_w = drawn->w;
        texture_h = drawn->h;
        return;
    }
    if (!r || !r->originalPixels) {
        st_enable(GU_TEXTURE_2D, 0);
        texture_w = texture_h = 1;
        bound_alpha_min = bound_alpha_max = 255;
        return;
    }
    int psm = r->depth == 32 ? GU_PSM_8888 : r->depth == 16 ? GU_PSM_5551 : r->depth == 8 ? GU_PSM_T8 : GU_PSM_T4;
    st_enable(GU_TEXTURE_2D, 1);
    { /* b365: the same words libpspgu sends, one TEXFLUSH at the end instead of one per call */
        if (r->depth <= 8) {
            ge_word(0xC5, GU_PSM_8888 | 0xff << 8);                                   /* CMODE */
            ge_word(0xB0, (unsigned)r->palette & 0xffffff);                            /* CBP */
            ge_word(0xB1, (unsigned)r->palette >> 8 & 0xf0000);                       /* CBW */
            ge_word(0xC4, 1 << (r->depth - 1 ? r->depth - 3 : 0));                     /* CLOAD */
        }
        const SwizzleHead *sw = swizzle_head(r->originalPixels);
        bound_alpha_min = sw ? sw->alpha_min : 0;
        bound_alpha_max = sw ? sw->alpha_max : 255;
        int levels = sw ? sw->levels : 1;
        ge_word(0xC2, (levels - 1) << 16 | (sw != 0));                                 /* TMODE */
        ge_word(0xC3, psm);                                                             /* TPSM */
        const unsigned char *level = r->originalPixels + (sw ? sw->vram : 0); /* b605, b618: RAM, or the eDRAM copy */
        if (p4_vram_tex == 2 && sl_recording && sw && sw->vram)
            vt_compare(r, sw->vram);
        for (int l = 0; l < levels; l++) {
            int w = l ? r->width >> l : pow2_at_least(r->width), h = l ? r->height >> l : pow2_at_least(r->height), tbw;
            int size = 0;
            if (l) {
                int wbytes, rows;
                size = mip_level_size(r, l, &wbytes, &rows);
                tbw = wbytes * 8 / r->depth;
            } else
                tbw = sw ? sw->wbytes * 8 / r->depth : r->width;
            int ew = 9, eh = 9;
            while (ew > 0 && !(w >> ew & 1)) ew--;
            while (eh > 0 && !(h >> eh & 1)) eh--;
            ge_word(0xA0 + l, (unsigned)level & 0xffffff);                             /* TBPn */
            ge_word(0xA8 + l, ((unsigned)level >> 8 & 0x0f0000) | tbw);                /* TBWn */
            ge_word(0xB8 + l, eh << 8 | ew);                                            /* TSIZEn */
            level += l ? size : (sw ? sw->wbytes * sw->rows : 0);
        }
        ge_word(0xC9, GU_TCC_RGBA << 8 | GU_TFX_MODULATE);                             /* TFUNC */
        if (p4_probe_tfilter) /* b1395 diagnostic: point sampling */
            ge_word(0xC6, GU_NEAREST << 8 | (levels > 1 ? GU_NEAREST_MIPMAP_NEAREST : GU_NEAREST));
        else
            ge_word(0xC6, GU_LINEAR << 8 | (levels > 1 ? GU_LINEAR_MIPMAP_NEAREST : GU_LINEAR)); /* TFILTER */
        /* b1395 diagnostic p4_probe_tlevel N: every mipmapped texture drawn from level N (TLEVEL constant, bias N x 16) */
        ge_word(0xC8, p4_probe_tlevel && levels > 1 ? (GU_TEXTURE_CONST | (p4_probe_tlevel * 16 & 0xff) << 16) :
                      (GU_TEXTURE_AUTO | (unsigned)(p4_mip_bias & 0xff) << 16));            /* TLEVEL */
        ge_word(0xC7, wrap < 2 ? (wrap << 8 | wrap) : (((wrap - 2) >> 1) << 8 | ((wrap - 2) & 1))); /* TWRAP */
        ge_word(0xCB, 0);                                                               /* TFLUSH */
        texture_w = r->width;
        texture_h = r->height;
    }
}

static void bind_texture(void) { tex2d_now = 1; bind_raster((Raster *)render_state[1], GU_CLAMP); tex2d_now = 0; }

/* ALPHA_1 is (A - B) * C + D with 0 source, 1 destination, 2 zero. */
enum { BLEND_NORMAL = 0x44, BLEND_ADD = 0x48, BLEND_SUBTRACT = 0x42, BLEND_REVERSE = 0x06 };

/* Any ALPHA_1 (b165; before, seven known values and the rest drawn as normal alpha, so the field Shadow's dark
   "black hole" drew as an opaque yellow cylinder). A, B, D: 0 source colour, 1 destination, 2 zero; C: 0 source
   alpha, 1 destination alpha, 2 FIX (taken as 1.0: the word kept here has no FIX byte). The result is
   Cs * ks + Cd * kd, each k being (a - b) * F + d, mapped onto the GE's ADD / SUBTRACT / REVERSE_SUBTRACT with
   F, 1 - F, 0 or 1 as factors. Only 1 + F has no GE factor: drawn as 1. */
enum { K_ZERO, K_ONE, K_F, K_ONE_MINUS_F };
int p4_blend_fix = 0; /* ALPHA_1's FIX, GS scale (0x80 = 1.0); 0 as the game's 32-bit state words leave it */
static unsigned blend_unusual[8], blend_unusual_n; /* modes outside the old seven, for the log */
void p4_blend_report(void)
{
    static unsigned reported;
    if (blend_unusual_n > reported) {
        for (unsigned i = reported; i < blend_unusual_n; i++)
            p4_log("blend new ALPHA_1 mode %02x\n", blend_unusual[i]);
        reported = blend_unusual_n;
    }
}
static void blend_factor(int a, int b, int d, int *kind, int *negative)
{
    int f = a - b;
    *negative = 0;
    if (!f)
        *kind = d ? K_ONE : K_ZERO;
    else if (f > 0)
        *kind = d ? K_ONE : K_F; /* 1 + F: no GE factor */
    else if (d)
        *kind = K_ONE_MINUS_F;
    else
        *kind = K_F, *negative = 1;
}
static void set_blend(unsigned alpha)
{
    unsigned m = alpha & 0xff, A = m & 3, B = m >> 2 & 3, C = m >> 4 & 3, D = m >> 6 & 3;
    if (m != 0x44 && m != 0x48 && m != 0x42 && m != 0x06 && m != 0x52 && m != 0x54 && m != 0x58) {
        int seen = 0;
        for (unsigned i = 0; i < blend_unusual_n; i++)
            seen |= blend_unusual[i] == m;
        if (!seen && blend_unusual_n < 8)
            blend_unusual[blend_unusual_n++] = m;
    }
    int ks, kd, ns, nd;
    blend_factor(A == 0, B == 0, D == 0, &ks, &ns);
    blend_factor(A == 1, B == 1, D == 1, &kd, &nd);
    int f = C == 1 ? GU_DST_ALPHA : GU_SRC_ALPHA, omf = C == 1 ? GU_ONE_MINUS_DST_ALPHA : GU_ONE_MINUS_SRC_ALPHA;
    /* C = FIX: a constant, GE GU_FIX colours. The game passes ALPHA_1's low word only (0x64 in mdlDrawSkyPass), so
       FIX, bits 32-39 of the register, is 0 on the PS2: the arena floor's sky pass changes no colour. */
    unsigned fix = p4_blend_fix * 2 > 255 ? 255 : p4_blend_fix * 2, fix_rgb = fix * 0x010101u, omfix_rgb = (255 - fix) * 0x010101u;
    if (C == 2)
        f = omf = GU_FIX;
    int src = ks == K_F ? f : ks == K_ONE_MINUS_F ? omf : GU_FIX, dst = kd == K_F ? f : kd == K_ONE_MINUS_F ? omf : GU_FIX;
    unsigned src_fix = ks == K_ONE ? 0xffffff : C == 2 && ks == K_F ? fix_rgb : C == 2 && ks == K_ONE_MINUS_F ? omfix_rgb : 0;
    unsigned dst_fix = kd == K_ONE ? 0xffffff : C == 2 && kd == K_F ? fix_rgb : C == 2 && kd == K_ONE_MINUS_F ? omfix_rgb : 0;
    int op = ns && !nd ? GU_REVERSE_SUBTRACT : nd && !ns ? GU_SUBTRACT : GU_ADD;
    if (ns && nd) /* both negative: the GS clamps to 0 */
        src = dst = GU_FIX, src_fix = dst_fix = 0;
    ge_word(0xDF, op << 8 | dst << 4 | src); /* b366: ALPHA (op, src, dst), SFIX, DFIX as libpspgu writes them */
    ge_word(0xE0, src_fix);
    ge_word(0xE1, dst_fix);
}

static void bind_blend(void)
{
    if (!render_state[12] && !sky_state[2]) {
        st_enable(GU_BLEND, 0);
        return;
    }
    st_enable(GU_BLEND, 1);
    set_blend(sky_state[2] ? sky_state[2] : BLEND_NORMAL);
}

P4_HOT static void begin_frame(void)
{
    if (uiq_n) /* b845: HUD quads queued before this draw */
        uiq_flush();
    if (!in_frame) {
        load_release_check(); /* b414 */
        static_group_scene(); /* b766 p4_group_scene: after the load release, same frame start */
        vram_pool_check(); /* b601 */
        ge_free_poll(); /* b494 */
        mb_frame_begin(); /* b840: the queued bone matrices go to the ME (and are waited for unless p4_me_bones_wait) */
        sl_uv_frame(); /* b848 p4_uv_list: this frame's UV words into the prepared lists */
        gu_dirty(); /* a new list */
        in_frame = 1;
        fog_sent.known = 0; /* b894: the last frame's list may have been dropped */
        sceGuStart(GU_DIRECT, list);
        list_to_cached();
        sceGuDrawBufferList(GU_PSM_8888, draw_buffer, STRIDE); /* buffers alternate here, not through sceGuSwapBuffers */
        if (rtt_restore) {
            rtt_restore = 0;
            sceGuTexFlush(); /* rtt_bind_target flushes only when leaving a live target; this one was cleared at destroy */
            rtt_bind_target(0);
        }
    }
    if (!in_camera_clear)
        sync_decal_bias();
}

static unsigned byte_colour(float c)
{
    return c <= 0 ? 0 : c >= 255 ? 255 : (unsigned)c;
}

static void fps_draw(void)
{
    static const unsigned short glyphs[] = {
        0x7b6f, 0x2492, 0x73e7, 0x73cf, 0x5bc9, 0x79cf, 0x79ef, 0x7249, 0x7bef, 0x7bcf,
        0x0002, 0x79e4,
    };
    enum { FIRST_X = 4, FIRST_Y = SCREEN_H - 14 };
    unsigned value = fps_tenths;
    if (value > 999) value = 999;
    unsigned glyph[5] = {11, value / 100, value / 10 % 10, 10, value % 10};
    typedef struct { unsigned colour; short x, y, z, pad; } FpsVertex;
    const int format = GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D;
    FpsVertex *vertices = sceGuGetMemory((1 + 5 * 15) * 2 * sizeof *vertices);
    vertices[0] = (FpsVertex){0xff202020, FIRST_X, FIRST_Y, 0, 0};
    vertices[1] = (FpsVertex){0xff202020, FIRST_X + 44, FIRST_Y + 12, 0, 0};
    unsigned count = 2;
    for (unsigned i = 0; i < 5; i++) {
        if (i == 1 && !glyph[i]) continue;
        unsigned bits = glyphs[glyph[i]];
        for (int row = 0; row < 5; row++)
            for (int col = 0; col < 3; col++) {
                if (!(bits & (1u << (14 - row * 3 - col)))) continue;
                int x = FIRST_X + 2 + i * 8 + col * 2;
                int y = FIRST_Y + 1 + row * 2;
                vertices[count++] = (FpsVertex){0xffffffff, x, y, 0, 0};
                vertices[count++] = (FpsVertex){0xffffffff, x + 2, y + 2, 0, 0};
            }
    }
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_STENCIL_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_BLEND);
    sceGuDisable(GU_FOG);
    sceGuDisable(GU_CLIP_PLANES);
    sceGuDepthMask(GU_TRUE);
    sceGuPixelMask(0xff000000);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuDrawArray(GU_SPRITES, format, count, 0, vertices);
}

#include "ui_layout.h"

static void put_vertex(GuVertex *out, const Vertex2D *in)
{
    out->u = in->u * texture_w;
    out->v = in->v * texture_h;
    out->colour = byte_colour(in->r) | byte_colour(in->g) << 8 | byte_colour(in->b) << 16 | byte_colour(in->a) << 24;
    out->x = (in->x * ui_x_scale + ui_x_bias) * target_sx;
    out->y = in->y * target_sy;
    out->z = in->z <= 0 ? 0 : in->z >= 65535 ? 65535 : in->z;
}

/* b332: a field shadow's fade. In a camera texture the GS draws the silhouette black, then an untextured fan with DATE
   writes an alpha gradient over it (Junes: 0 -> 0x80, rows 48-128). The GE writes no per-pixel alpha here (the alpha
   byte is the stencil that carries DATE), so the fan writes its alpha into RGB instead, unblended; the floor quad that
   samples the texture then darkens by RGB (rwsky.c im3d_draw). 0: an even black shadow, as b331. */
int p4_shadow_fade = 1;
static void shadow_fade(GuVertex *out, int count)
{
    if (!p4_shadow_fade || !rtt_target || !(sky_state[3] & 1 << 14) || render_state[1])
        return;
    for (int i = 0; i < count; i++)
        if (out[i].colour & 0xffffff)
            return;
    for (int i = 0; i < count; i++) {
        unsigned a = out[i].colour >> 24;
        out[i].colour = a << 24 | a << 16 | a << 8 | a;
    }
    sceGuDisable(GU_BLEND);
    rtt_target->fade = 1;
}

static const int gu_prim[7] = { GU_POINTS, GU_LINES, GU_LINE_STRIP, GU_TRIANGLES, GU_TRIANGLE_STRIP, GU_TRIANGLE_FAN, GU_POINTS };
#include "mask_tiles.h"
#include "alpha_mask.h"
void p4_scene_where(int *sequence, int *field, int *room, int *encounter);
static int at_title(void) /* asked once a frame */
{
    static unsigned frame = ~0u;
    static int title;
    if (frame != cache_frame) {
        int sequence, field, room, encounter;
        p4_scene_where(&sequence, &field, &room, &encounter);
        frame = cache_frame, title = sequence == 27;
    }
    return title;
}
static unsigned mask_tile_draws, mask_tile_runs_drawn, mask_cover_builds;
static int alpha_mask_tiles(const GuVertex *v, GuVertex **out, unsigned *low)
{
    static MaskCover *covers;
    const Raster *r = (const Raster *)render_state[1];
    if (!p4_mask_tiles || !p4_swz_copy || !clut32_slots || !r || r == &display_raster || rtt_target || r->depth != 8)
        return -1;
    const Clut32 *s = 0; /* the copy swz_find bound for r */
    unsigned home = ((unsigned)r >> 4) * 2654435761u >> 24;
    for (int k = 0; k < CLUT32_PROBE && !s; k++)
        if (clut32_slots[(home + k) & (CLUT32_SLOTS - 1)].of == r)
            s = &clut32_slots[(home + k) & (CLUT32_SLOTS - 1)];
    const SwizzleHead *h = s && s->pixels == r->originalPixels && s->copy.originalPixels && s->copy.depth == 8 && s->copy.palette
                               ? swizzle_head(s->copy.originalPixels) : 0;
    int wblocks = h ? h->wbytes / 16 : 0, hblocks = h ? h->rows / 8 : 0;
    if (!h || h->levels != 1 || wblocks < 1 || wblocks > 32 || hblocks < 1 || hblocks > MASK_COVER_ROWS ||
        (wblocks & (wblocks - 1)) || (hblocks & (hblocks - 1)) || (!covers && !(covers = calloc(MASK_COVERS, sizeof *covers))))
        return -1;
    const unsigned *pal = (const unsigned *)s->copy.palette;
    unsigned palette = 2166136261u; /* which entries are transparent */
    for (int i = 0; i < 256; i++)
        palette = (palette ^ (pal[i] >> 24 != 0)) * 16777619u;
    MaskCover *c = 0, *oldest = covers;
    for (int i = 0; i < MASK_COVERS; i++) {
        if (covers[i].pixels == s->copy.originalPixels)
            c = &covers[i];
        if (covers[i].built < oldest->built)
            oldest = &covers[i];
    }
    if (!c || c->made != swz_epoch || c->palette != palette) { /* any copy made since: this address may hold another image */
        if (c && cache_frame - c->built < 16) /* changing every frame: not worth reading 256 KB each time */
            return -1;
        if (!c)
            c = oldest;
        mask_cover_build(c, s->copy.originalPixels, wblocks, hblocks, pal);
        c->pixels = s->copy.originalPixels, c->made = swz_epoch, c->palette = palette, c->built = cache_frame;
        mask_cover_builds++;
    }
    static GuVertex *runs; /* heap: .bss is full */
    if (!runs && !(runs = malloc(MASK_RUNS * 2 * sizeof *runs)))
        return -1;
    int n = mask_tile_runs(c, wblocks, hblocks, v, SCREEN_W, SCREEN_H, p4_mask_tile == 8 ? 8 : 16, runs);
    if (n < 0)
        return -1;
    if (n)
        memcpy(*out = sceGuGetMemory(n * 2 * sizeof *runs), runs, n * 2 * sizeof *runs);
    if (at_title() && p4_mask_title_low > (int)*low)
        *low = (unsigned)p4_mask_title_low;
    mask_tile_draws++, mask_tile_runs_drawn += n;
    return n;
}
static void mask_tiles_report(void)
{
    if (mask_tile_draws)
        p4_log("mask tiles %d: masks %u runs %u covers read %u, title low bit %d\n", p4_mask_tiles, mask_tile_draws, mask_tile_runs_drawn,
               mask_cover_builds, p4_mask_title_low);
    mask_tile_draws = mask_tile_runs_drawn = mask_cover_builds = 0;
}

static void census2d_book(unsigned ge_us);
extern int p4_2d_cache;
static unsigned ui_cache_hits, ui_cache_misses; /* b1401, defined with the 2D state cache */
int p4_2d_texonly = 1; /* b448, see ui_draw_state */
/* b826 p4_sprite_stack: sdkSpriteDrawOnceScaled (the party panel's portraits and gauge frames, other HUD sprites) takes
   its 0x2C-byte temporary node from the stack, zeroed and filled as sdkSpriteNewNode does, instead of chkmem's
   allocate/free (lock, heap, class totals) per sprite. s825 (PSP, clock prof, Heaven run): the panel's 12 sprites
   1.0 ms a frame, its 8 gauge quads 0.4 ms, HP/SP reads 0.1 ms; the flushes a 2D draw starts with 0.16 ms in all.
   Not yet measured on the PSP: 0, the heap node as before. */
int p4_sprite_stack = 0;
static unsigned ui_cache_texonly, ui_why[8], ui_why_rs[16];
static int draw_body(int prim, const Vertex2D *vertices, const unsigned short *indices, int count);
static int draw(int prim, const Vertex2D *vertices, const unsigned short *indices, int count)
{
    if (SKIPPING)
        return 1;
    if (p4_probe_flags & 2)
        return 1;
    prof_begin(PROF_2D);
    if (gate_closed)
        gate_poll();
    prof_begin(PROF_2FLUSH);
    unsigned p4tf = p4_ot_begin(); /* b824: hwot key 0xa00f0000, what the 2D draw flushes first (instance batch, late pass) */
    translucent_flush(); /* b1394: before the timed piece, so its GE time is the late pass's, not this draw's */
    p4_ot_end(p4tf, 0xa00f0000u);
    prof_end(PROF_2FLUSH);
    int timed = ge_time_begin();
    rtt_2d += rtt_target != 0;
    census2d_book(0);
    unsigned p4sk = P4_SUB_BEGIN(); /* b829: 0x20f one immediate 2D draw, whole */
    int r = draw_body(prim, vertices, indices, count);
    P4_SUB_END(p4sk, 0x20f);
    census2d_book(ge_time_end(timed, GT_2D));
    prof_end(PROF_2D);
    return r;
}

/* b146 census of 2D draws (p4_probe_2d): per texture x blend x pixel mask, draws and the screen area of their bounding
   boxes (a proxy for fill). The title's logo phase: ~36 ms of GE in 2D a frame. */
#ifdef P4_HW_PROFILE
int p4_probe_2d = 0;
#else
#define p4_probe_2d 0
#endif
float p4_panel_scale = 0.0f; /* b225: the battle panel frame's scale where retail leaves it unset (census FIXES); 0: nothing, as on the PS2 */
static unsigned nan_2d_dropped;
unsigned p4_2d_nan_report(void) { unsigned n = nan_2d_dropped; nan_2d_dropped = 0; return n; }
typedef struct { const void *raster; unsigned blend, mask, prim, calls, w, h, ge_us; float area; } Census2D;
extern int p4_2d_null_add;
static Census2D *census2d_last; /* b1393: the entry the draw in progress was booked to; draw() adds its GE time */
static Census2D *census2d; /* b260: heap on first use (.bss is full); census2d_shown (declared above): single draws logged in this window */
static void census2d_note(int prim, const Vertex2D *vertices, const unsigned short *indices, int count)
{
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < count; i++) {
        const Vertex2D *v = &vertices[indices ? indices[i] : i];
        if (v->x < x0) x0 = v->x;
        if (v->x > x1) x1 = v->x;
        if (v->y < y0) y0 = v->y;
        if (v->y > y1) y1 = v->y;
    }
    const void *raster = (const void *)render_state[1];
    unsigned blend = sky_state[2] & 0xff, mask = pixel_mask;
    /* b165: single draws for the empty minimap. 2: draws smaller than 1/16 of the screen; 3: every draw. */
    /* b220: 4 = textured draws only, with their first vertices (the battle's attack cursor: stripes on the PSP) */
    if (p4_probe_2d == 4 && census2d_shown < 48 && raster != (const void *)&display_raster &&
        (x1 - x0) * (y1 - y0) >= (float)p4_probe_keep_every) { /* p4_probe_keep_every: the smallest box area (PS2 pixels) logged */
        census2d_shown++;
        const Raster *tr = raster;
        p4_log("census2d tex prim %d n %d box %d,%d-%d,%d raster %p %dx%d blend %02x mask %08x test %08x z %d ztest %d\n", prim, count,
               (int)x0, (int)y0, (int)x1, (int)y1, raster, tr ? tr->width : 0, tr ? tr->height : 0, blend, mask, sky_state[3], (int)vertices[0].z,
               render_state[RS_ZTEST]);
        for (int i = 0; i < count && i < 16; i++) {
            const Vertex2D *v = &vertices[indices ? indices[i] : i];
            p4_log("census2d   v%d xy %d %d (x10) uv %d %d (x1000) rgba %d %d %d %d\n", indices ? indices[i] : i, (int)(v->x * 10),
                   (int)(v->y * 10), (int)(v->u * 1000), (int)(v->v * 1000), (int)v->r, (int)v->g, (int)v->b, (int)v->a);
        }
    }
    if (p4_probe_2d >= 2 && p4_probe_2d <= 3 && census2d_shown < 64 && (p4_probe_2d == 3 || (x1 - x0) * (y1 - y0) < 640 * 448 / 16)) {
        const Vertex2D *v = &vertices[indices ? indices[0] : 0];
        const Raster *tr = raster && raster != (const void *)&display_raster ? raster : 0;
        census2d_shown++;
        p4_log("census2d draw prim %d n %d box %d,%d-%d,%d raster %p %dx%d uv %d,%d blend %02x mask %08x rgba %d %d %d %d z %d ztest %d zwrite %d at %08x\n",
               prim, count, (int)x0, (int)y0, (int)x1, (int)y1, raster, tr ? tr->width : 0, tr ? tr->height : 0,
               (int)(v->u * 1000), (int)(v->v * 1000), blend, mask, (int)v->r, (int)v->g, (int)v->b, (int)v->a, (int)v->z,
               render_state[RS_ZTEST], render_state[RS_ZWRITE], sky_state[3]);
    }
    if (!census2d && !(census2d = calloc(64, sizeof *census2d)))
        return;
    for (int i = 0; i < 64; i++) {
        Census2D *e = &census2d[i];
        if (e->calls && (e->raster != raster || e->blend != blend || e->mask != mask))
            continue;
        if (!e->calls) {
            e->raster = raster, e->blend = blend, e->mask = mask, e->prim = prim;
            const Raster *r = raster && raster != (const void *)&display_raster ? raster : 0;
            e->w = r ? r->width : raster ? 1 : 0, e->h = r ? r->height : 0;
        }
        e->calls++;
        e->area += (x1 - x0) * (y1 - y0) / (640.0f * 448.0f);
        census2d_last = e;
        return;
    }
}
static void census2d_book(unsigned ge_us) /* b1393: 0 before a draw; after it, its GE time to its class */
{
    if (census2d_last)
        census2d_last->ge_us += ge_us;
    census2d_last = 0;
}
static unsigned null_add_skipped;
static void census2d_report(unsigned census2d_frames)
{
    if (p4_2d_null_add || null_add_skipped)
        p4_log("2d null add %d: draws left out %u per %u frames\n", p4_2d_null_add, null_add_skipped, census2d_frames);
    null_add_skipped = 0;
    if (p4_2d_cache || ui_cache_hits)
        p4_log("2d cache %d: state kept %u texture only %u set %u per %u frames; set because: not plain %u epoch %u target %u alpha %u mask %u texgen %u sky %u render %u (rs 0..15: %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u)\n", p4_2d_cache, ui_cache_hits, ui_cache_texonly, ui_cache_misses, census2d_frames,
               ui_why[0], ui_why[1], ui_why[2], ui_why[3], ui_why[4], ui_why[5], ui_why[6], ui_why[7], ui_why_rs[0], ui_why_rs[1], ui_why_rs[2], ui_why_rs[3], ui_why_rs[4], ui_why_rs[5], ui_why_rs[6], ui_why_rs[7], ui_why_rs[8], ui_why_rs[9], ui_why_rs[10], ui_why_rs[11], ui_why_rs[12], ui_why_rs[13], ui_why_rs[14], ui_why_rs[15]);
    memset(ui_why, 0, sizeof ui_why), memset(ui_why_rs, 0, sizeof ui_why_rs);
    ui_cache_hits = ui_cache_misses = ui_cache_texonly = 0;
    if (!p4_probe_2d || !census2d_frames || !census2d)
        return;
    /* b1393: with p4_exp_ge_time (pipeline off) each class carries the GE's own time and the rows go by it */
    for (int k = 0; k < 16; k++) {
        Census2D *best = 0;
        for (int i = 0; i < 64; i++)
            if (census2d[i].calls && (!best || (p4_exp_ge_time ? census2d[i].ge_us > best->ge_us : census2d[i].area > best->area)))
                best = &census2d[i];
        if (!best)
            break;
        p4_log("census2d %2d raster %p %s %ux%u blend %02x mask %08x prim %u: draws %u screens %d.%02d ge_us %u per frame\n", k, best->raster,
               best->raster == (const void *)&display_raster ? "SCREEN" : "", best->w, best->h, best->blend, best->mask, best->prim,
               best->calls / census2d_frames, (int)(best->area / census2d_frames), (int)(best->area * 100 / census2d_frames) % 100,
               best->ge_us / census2d_frames);
        best->calls = 0;
    }
    memset(census2d, 0, 64 * sizeof *census2d);
    census2d_shown = 0;
}

/* GS alpha test with AFAIL = FB_ONLY on a draw that writes depth: the only case where ignoring ATEST changes depth. */
int p4_gs_alpha_test = 1; /* 0: ATEST ignored in 2D, as before b165 */
static unsigned gs_alpha_splits;
unsigned p4_gs_alpha_splits(void) { unsigned n = gs_alpha_splits; gs_alpha_splits = 0; return n; }
static int gs_alpha_fb_only(void)
{
    unsigned at = sky_state[3];
    return p4_gs_alpha_test && (at & 1) && (at >> 1 & 7) != 1 && (at >> 12 & 3) == 1 && render_state[RS_ZWRITE] &&
           !(p4_alpha_write_test && pixel_mask == 0x00ffffff);
}
static int gs_alpha_zb_only(void)
{
    unsigned at = sky_state[3];
    return p4_gs_alpha_test && (at & 1) && (at >> 1 & 7) != 1 && (at >> 12 & 3) == 2 &&
           !(p4_alpha_write_test && pixel_mask == 0x00ffffff);
}

/* b312 (from MeMeNT0xMoRii's fork): the TV-world entry rings drawn as the retail's two fans through the stencil
   (p4_tv_ring), and a silhouette tinted by its texture alpha (p4_texture_tint, shdMisc.c via census FIXES).
   0: the game's own paths, as b311. */
int p4_tv_ring = 1;
int p4_texture_tint = 1;
static float contour_clip_distance(const GuVertex *vertex, int plane)
{
    switch (plane) {
    case 0: return vertex->x;
    case 1: return target_w - vertex->x;
    case 2: return vertex->y;
    default: return target_h - vertex->y;
    }
}

enum { TV_RING_POINTS = 64, GU_2D_FORMAT = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D };

static void submit_tv_fan(int count, const GuVertex *vertices)
{
    /* Oversized final TV fans can extend past the GE's 2D coordinate range.
       Clip each triangle before it becomes a mask or is drawn through it. */
    int inside = 1;
    for (int i = 0; i < count; i++)
        inside &= vertices[i].x >= 0 && vertices[i].x <= target_w &&
                  vertices[i].y >= 0 && vertices[i].y <= target_h;
    if (inside) {
        GuVertex *out = sceGuGetMemory(count * sizeof *out);
        memcpy(out, vertices, count * sizeof *out);
        sceGuDrawArray(GU_TRIANGLE_FAN, GU_2D_FORMAT, count, 0, out);
        return;
    }

    GuVertex clipped[(TV_RING_POINTS - 2) * 15];
    int total = 0;
    for (int i = 1; i + 1 < count; i++) {
        GuVertex polygon[2][8] = { { vertices[0], vertices[i], vertices[i + 1] } };
        int length = 3;
        for (int plane = 0; plane < 4 && length >= 3; plane++) {
            const GuVertex *source = polygon[plane & 1];
            GuVertex *target = polygon[(plane + 1) & 1];
            int next = 0;
            for (int j = 0; j < length; j++) {
                const GuVertex *a = &source[j], *b = &source[j + 1 == length ? 0 : j + 1];
                float d = contour_clip_distance(a, plane), e = contour_clip_distance(b, plane);
                if (d >= 0)
                    target[next++] = *a;
                if ((d < 0 && e > 0) || (d > 0 && e < 0)) {
                    float t = d / (d - e);
                    target[next++] = (GuVertex){0, 0, a->colour, a->x + (b->x - a->x) * t,
                                                a->y + (b->y - a->y) * t, a->z};
                }
            }
            length = next;
        }
        for (int j = 1; j + 1 < length; j++) {
            clipped[total++] = polygon[0][0];
            clipped[total++] = polygon[0][j];
            clipped[total++] = polygon[0][j + 1];
        }
    }
    if (total) {
        size_t bytes = total * sizeof *clipped;
        GuVertex *out = sceGuGetMemory(bytes);
        memcpy(out, clipped, bytes);
        sceGuDrawArray(GU_TRIANGLES, GU_2D_FORMAT, total, 0, out);
    }
}

static void tv_ring_points(GuVertex *out, const float (*points)[2], int count, float x, float y,
                           float rotation, float sx, float sy, unsigned colour)
{
    float sine = sinf(rotation), cosine = cosf(rotation);
    for (int i = 0; i < count; i++) {
        float px = (points[i][0] - points[0][0]) * sx;
        float py = (points[i][1] - points[0][1]) * sy;
        out[i] = (GuVertex){0, 0, colour, (x + px * cosine + py * sine) * target_sx,
                            (y - px * sine + py * cosine) * target_sy, 0};
    }
}

/* Render the ring with the retail's two fans. The four colour layers share
   one opening, while the outer edges keep their original colour offsets. */
int p4_draw_tv_ring(const float (*outer)[2], int outer_count, const float (*inner)[2], int inner_count,
                    float x, float y, int ox, int oy, float rotation, float sx, float sy, unsigned rgb, unsigned alpha)
{
    if (!p4_tv_ring || outer_count < 3 || inner_count < 3 || outer_count > TV_RING_POINTS || inner_count > TV_RING_POINTS)
        return 0;
    if (!alpha || SKIPPING || (p4_probe_flags & 2))
        return 1;

    prof_begin(PROF_2D);
    if (gate_closed)
        gate_poll();
    int timed = ge_time_begin();
    gu_dirty();
    begin_frame();
    sceGuDisable(GU_CLIP_PLANES);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_BLEND);
    sceGuDepthMask(GU_TRUE);
    sceGuEnable(GU_STENCIL_TEST);
    sceGuPixelMask(0x7fffffff);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    sceGuStencilFunc(GU_ALWAYS, 0, 0x80);
    fill_target(0, 0);

    const float degrees = 0.0174532925199433f;
    float fringe = rgb == 0x76bf48 ? 4.0f : rgb == 0x4883bf ? 2.0f : rgb == 0xbf4848 ? -2.0f : 0.0f;
    GuVertex fan[TV_RING_POINTS];
    tv_ring_points(fan, inner, inner_count, x + ox, y + oy, (rotation - fringe) * degrees, sx, sy, 0);
    sceGuStencilFunc(GU_ALWAYS, 0x80, 0x80);
    submit_tv_fan(inner_count, fan);

    unsigned colour = (rgb & 255) << 16 | (rgb & 0xff00) | (rgb >> 16 & 255) | alpha << 24;
    tv_ring_points(fan, outer, outer_count, x + ox, y + oy, rotation * degrees, sx, sy, colour);
    sceGuPixelMask(0);
    sceGuStencilFunc(GU_EQUAL, 0, 0x80);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_KEEP);
    sceGuEnable(GU_BLEND);
    set_blend(BLEND_NORMAL);
    submit_tv_fan(outer_count, fan);
    sceGuDisable(GU_STENCIL_TEST);
    ge_time_end(timed, GT_RING);
    prof_end(PROF_2D);
    return 1;
}


static void tint_sprite(GuVertex *out, float x, float y, float w, float h, unsigned colour)
{
    out[0] = (GuVertex){0, 0, colour, x * target_sx, y * target_sy, 0};
    out[1] = (GuVertex){texture_w, texture_h, colour, (x + w) * target_sx, (y + h) * target_sy, 0};
}

/* The GS stores the silhouette's texture alpha in the framebuffer before applying a flat tint.
   Use that texture alpha directly on the GE, where framebuffer alpha is the stencil. */
void p4_draw_texture_tint(unsigned rgba, float x, float y, float mask_x, float mask_y,
                          float w, float h, Raster *raster, int cutout, int additive)
{
    render_state[7] = 2;
    render_state[RS_ZTEST] = 0;
    render_state[RS_ZWRITE] = 0;
    render_state[14] = 0;
    render_state[9] = 2;
    render_state[12] = 1;
    render_state[1] = 0;
    pixel_mask = 0;
    sky_state[2] = additive ? 0x58 : 0x54;
    sky_state[3] = cutout ? 0x35801 : 0x31801;
    unsigned a = rgba & 255;
    if (!a || !raster || w <= 0 || h <= 0 || SKIPPING || (p4_probe_flags & 2))
        return;

    prof_begin(PROF_2D);
    if (gate_closed)
        gate_poll();
    int timed = ge_time_begin();
    gu_dirty();
    begin_frame();
    cull_atomic_flags = -1; /* b636: not an atomic: no class culling from the last atomic drawn */
    bind_depth();
    sceGuDisable(GU_CLIP_PLANES);
    sceGuDisable(GU_ALPHA_TEST);
    sceGuDisable(GU_STENCIL_TEST);
    sceGuPixelMask(0);

    int format = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D;
    if (cutout) {
        /* DATE selects pixels outside the opaque part of the displaced silhouette. */
        sceGuDisable(GU_TEXTURE_2D);
        sceGuDisable(GU_BLEND);
        sceGuEnable(GU_STENCIL_TEST);
        sceGuPixelMask(0x7fffffff);
        sceGuStencilFunc(GU_ALWAYS, 0, 0x80);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
        GuVertex *mask = sceGuGetMemory(4 * sizeof *mask);
        tint_sprite(mask, x, y, w, h, 0);
        sceGuDrawArray(GU_SPRITES, format, 2, 0, mask);

        tex2d_now = 1, bind_raster(raster, GU_CLAMP), tex2d_now = 0;
        tint_sprite(mask + 2, mask_x, mask_y, w, h, 0xffffffff);
        sceGuEnable(GU_ALPHA_TEST);
        sceGuAlphaFunc(GU_EQUAL, 255, 0xff);
        sceGuStencilFunc(GU_ALWAYS, 0x80, 0x80);
        sceGuDrawArray(GU_SPRITES, format, 2, 0, mask + 2);

        sceGuDisable(GU_ALPHA_TEST);
        sceGuPixelMask(0);
        sceGuStencilFunc(GU_EQUAL, 0, 0x80);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_KEEP);
    } else {
        tex2d_now = 1, bind_raster(raster, GU_CLAMP), tex2d_now = 0;
    }

    unsigned colour = rgba >> 24 | (rgba >> 8 & 0xff00) | (rgba << 8 & 0xff0000) | a << 24;
    /* Equal vertex and environment RGB make the combiner constant across all texels. */
    sceGuTexEnvColor(colour);
    sceGuTexFunc(GU_TFX_BLEND, GU_TCC_RGBA);
    sceGuEnable(GU_BLEND);
    set_blend(additive ? BLEND_ADD : BLEND_NORMAL);
    GuVertex *out = sceGuGetMemory(2 * sizeof *out);
    tint_sprite(out, x, y, w, h, colour);
    sceGuDrawArray(GU_SPRITES, format, 2, 0, out);
    sceGuDisable(GU_STENCIL_TEST);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    ge_time_end(timed, GT_TINT);
    prof_end(PROF_2D);
}


/* b1401 p4_2d_cache: a 2D draw whose inputs (render and GS state, pixel mask, alpha, texture, its pixels and palette,
   texture generation) equal the previous 2D draw's, with no other GE state written since (ui_epoch: gu_dirty, the 3D
   state cache, a new list) and that draw drawn plainly, sends no state again. Not in camera textures and not for
   screen copies. 0: every 2D draw sets its state, as b1399. */
int p4_2d_cache = 1; /* b448: on (PSP Margaret dialogue b447: CPU -0.7..0.8 ms, 2D 5.33 -> 4.72 ms, frame imiss -2.4k; picture checked) */
static void ui_draw_state_body(unsigned alpha);
static int ui_cache_ok;
static unsigned ui_cache_epoch, ui_cache_alpha, ui_cache_mask, ui_cache_texgen, ui_cache_sky[8], ui_cache_hits, ui_cache_misses;
static int ui_cache_rs[MAX_STATE];
static const void *ui_cache_pixels, *ui_cache_palette;
static void ui_draw_state(unsigned alpha)
{
    const Raster *r = (const Raster *)render_state[1];
    const void *pixels = r && r != &display_raster ? r->originalPixels : 0, *palette = r && r != &display_raster ? r->palette : 0;
    if (p4_2d_cache && p4_2d_lean && ui_cache_ok && ui_cache_epoch == ui_epoch && in_frame && !rtt_target && alpha == ui_cache_alpha &&
        pixel_mask == ui_cache_mask && texture_generation == ui_cache_texgen && pixels == ui_cache_pixels && palette == ui_cache_palette &&
        !memcmp(sky_state, ui_cache_sky, sizeof ui_cache_sky) && !memcmp(render_state, ui_cache_rs, sizeof ui_cache_rs)) {
        ui_cache_hits++;
        return;
    }
    /* b448 p4_2d_texonly: the same state as the previous plain 2D draw except its texture (the next glyph page,
       the next sprite sheet): bind only the texture. Blend (render_state[12], sky_state[2]), depth, mask and the
       alpha-write test do not read the texture; both rasters ordinary (not none, not the screen). 0: as b447. */
    const Raster *was = (const Raster *)ui_cache_rs[1];
    if (p4_2d_texonly && p4_2d_cache && p4_2d_lean && ui_cache_ok && ui_cache_epoch == ui_epoch && in_frame && !rtt_target &&
        alpha == ui_cache_alpha && pixel_mask == ui_cache_mask && texture_generation == ui_cache_texgen &&
        r && r != &display_raster && was && was != &display_raster &&
        !memcmp(sky_state, ui_cache_sky, sizeof ui_cache_sky) && ui_cache_rs[0] == render_state[0] &&
        !memcmp(render_state + 2, ui_cache_rs + 2, sizeof ui_cache_rs - 2 * sizeof *ui_cache_rs)) {
        unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x205 texture-only rebind */
        bind_texture();
        P4_SUB_END(p4sk, 0x205);
        ui_cache_texonly++;
        ui_cache_rs[1] = render_state[1], ui_cache_pixels = pixels, ui_cache_palette = palette;
        return;
    }
    ui_cache_misses += p4_2d_cache != 0;
    if (p4_2d_cache) { /* b449: why the state was set again (first differing input) */
        int why = !ui_cache_ok ? 0 : ui_cache_epoch != ui_epoch ? 1 : !in_frame || rtt_target ? 2 : alpha != ui_cache_alpha ? 3 :
                  pixel_mask != ui_cache_mask ? 4 : texture_generation != ui_cache_texgen ? 5 :
                  memcmp(sky_state, ui_cache_sky, sizeof ui_cache_sky) ? 6 : 7;
        if (why == 7) { /* which render state */
            int i = 0;
            while (i < MAX_STATE && render_state[i] == ui_cache_rs[i])
                i++;
            ui_why_rs[i < 15 ? i : 15]++;
        }
        ui_why[why]++;
    }
    ui_cache_ok = 0;
    ui_draw_state_body(alpha);
    ui_cache_epoch = ui_epoch, ui_cache_alpha = alpha, ui_cache_mask = pixel_mask, ui_cache_texgen = texture_generation;
    ui_cache_pixels = pixels, ui_cache_palette = palette;
    memcpy(ui_cache_sky, sky_state, sizeof ui_cache_sky);
    memcpy(ui_cache_rs, render_state, sizeof ui_cache_rs);
}
static void ui_draw_state_body(unsigned alpha)
{
    gu_dirty_body(!p4_2d_lean); /* raw sceGu below: the mesh state cache no longer holds; p4_2d_lean: no stall move */
    begin_frame();
    cull_atomic_flags = -1; /* b636: not an atomic: no class culling from the last atomic drawn */
    bind_depth();
    bind_mask_mode(alpha, p4_2d_alpha_masks);
    sceGuDisable(GU_CLIP_PLANES);
    sceGuDisable(GU_ALPHA_TEST);
    unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x204 texture bind of a full state set */
    bind_texture();
    P4_SUB_END(p4sk, 0x204);
    bind_blend();
    /* An alpha-only write (RGB masked) of a texture: the PS2 stores each pixel's alpha, the PSP's stencil takes one
       value per draw. Keep that value off the pixels the texture leaves transparent, so the title's light blobs
       (added by destination alpha) stay off the letterbox bars instead of covering the whole quad. */
    if (p4_alpha_write_test && !p4_2d_alpha_masks && pixel_mask == 0x00ffffff && render_state[1] && (Raster *)render_state[1] != &display_raster) {
        sceGuEnable(GU_ALPHA_TEST);
        sceGuAlphaFunc(GU_GREATER, 0x40, 0xff);
    }
}

static int ui_run = 1; /* b845: quads (4-vertex strips) behind `out`, one after another: the GE's vertex address moves on by itself */
static void ui_run_more(void)
{
    for (int i = 1; i < ui_run; i++)
        ge_word(4, GU_TRIANGLE_STRIP << 16 | 4);
}
int p4_2d_fb_keep = 1; /* b827, see the GS alpha-test split below; b829 on (s828 PSP with p4_prim_merge: -0.7 ms CPU, picture same) */
static int ui_draw_finish(int prim, int count, GuVertex *out)
{
    ui_cache_ok = 0; /* b1401: set again only after a plain draw below */
    if (draw_2d_alpha_mask(prim, count, out))
        return 1;
    shadow_fade(out, count);
    P4FeedbackRect rect;
    if (p4_clear_stripes && !render_state[1] && prim == GU_TRIANGLES && !gs_alpha_fb_only() && !gs_alpha_zb_only() &&
        !sceGuGetStatus(GU_CULL_FACE) && p4_feedback_rect(out, count, &rect) &&
        rect.corner[0].x == 0 && rect.corner[0].y == 0 && rect.corner[3].x == target_w && rect.corner[3].y == target_h &&
        out[0].z == (unsigned short)out[0].z) {
        fill_target(out[0].colour, out[0].z);
    } else if (p4_feedback_sprites && (Raster *)render_state[1] == &display_raster &&
        prim == GU_TRIANGLES && p4_feedback_rect(out, count, &rect)) {
        /* Small vertical sprites keep the linear framebuffer texture in the
           GE cache; retain the existing capture, filter, blend and mask. */
        GuVertex *strips = sceGuGetMemory(P4_FEEDBACK_MAX_VERTICES * sizeof *strips);
        int n = p4_feedback_emit(strips, &rect);
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, n, 0, strips);
    } else if (gs_alpha_fb_only()) {
        /* GS ATEST with AFAIL = FB_ONLY (b165): pixels that fail write colour but no depth. The minimap's frame
           (ATEST_1 0x717FB: alpha >= 0x7F) left its see-through middle free of depth, so the map tiles behind it
           (z 65535 - 60000) drew; written whole it hid them. Pass 1: passing pixels, depth as set; pass 2: the rest,
           colour only. */
        unsigned at = sky_state[3];
        static const unsigned char gu_atst[8] = { GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL };
        static const unsigned char gu_fail[8] = { GU_ALWAYS, GU_NEVER, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL, GU_LESS, GU_LEQUAL, GU_EQUAL };
        int ref = (at >> 4 & 0xff) * 2; /* the GS's alpha 0x80 is 1.0, the GE's 0xff */
        if (ref > 255)
            ref = 255;
        sceGuEnable(GU_ALPHA_TEST);
        sceGuAlphaFunc(gu_atst[at >> 1 & 7], ref, 0xff);
        sceGuDrawArray(prim, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, count, 0, out);
        ui_run_more();
        sceGuAlphaFunc(gu_fail[at >> 1 & 7], ref, 0xff);
        sceGuDepthMask(GU_TRUE);
        sceGuDrawArray(prim, 0, count, 0, out); /* format set by pass 1 */
        ui_run_more();
        sceGuDisable(GU_ALPHA_TEST);
        gs_alpha_splits++;
        /* b827 p4_2d_fb_keep: put the depth mask back as ui_draw_state_body set it and keep the state cache: the next
           plain 2D draw with the same state skips its state set. s827 Heaven run: 51 full 2D state sets a frame, 33 of
           them after a draw that was not plain; a set costs ~5k cycles (hwot 0x201). Not when the body enabled the
           alpha-write test (this split leaves it off). 0: the mask left writing and the next draw sets everything, as
           b826. */
        if (p4_2d_fb_keep && !(p4_alpha_write_test && !p4_2d_alpha_masks && pixel_mask == 0x00ffffff)) {
            sceGuDepthMask(render_state[RS_ZWRITE] ? GU_FALSE : GU_TRUE);
            ui_cache_ok = !rtt_target && (Raster *)render_state[1] != &display_raster;
        } else
            sceGuDepthMask(GU_FALSE);
    } else if (gs_alpha_zb_only()) {
        /* GS ATEST with AFAIL = ZB_ONLY (issue #59): pixels that fail write depth only, never colour.
           btlPanelDrawBackdrop (TEST_1 0x32801: ATST=NEVER, AFAIL=ZB_ONLY) draws a green full-screen quad
           and a white TV-shaped circle as a Z-mask for the TV static noise; without colour masking, that
           green quad tinted the entire battle scene on the player's turn. */
        unsigned at = sky_state[3], atst = at >> 1 & 7;
        static const unsigned char gu_atst[8] = { GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL };
        static const unsigned char gu_fail[8] = { GU_ALWAYS, GU_NEVER, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL, GU_LESS, GU_LEQUAL, GU_EQUAL };
        int ref = (at >> 4 & 0xff) * 2;
        if (ref > 255)
            ref = 255;
        if (atst != 0) {
            sceGuEnable(GU_ALPHA_TEST);
            sceGuAlphaFunc(gu_atst[atst], ref, 0xff);
            sceGuDrawArray(prim, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, count, 0, out);
        }
        if (render_state[RS_ZWRITE]) {
            int was_blend = sceGuGetStatus(GU_BLEND);
            sceGuDisable(GU_BLEND);
            sceGuPixelMask(0xffffffff);
            if (atst != 0) {
                sceGuAlphaFunc(gu_fail[atst], ref, 0xff);
                sceGuDrawArray(prim, 0, count, 0, out);
            } else {
                sceGuDisable(GU_ALPHA_TEST);
                if (p4_clear_stripes && !render_state[1] && prim == GU_TRIANGLES && !sceGuGetStatus(GU_CULL_FACE) &&
                    p4_feedback_rect(out, count, &rect) && rect.corner[0].x == 0 && rect.corner[0].y == 0 &&
                    rect.corner[3].x == target_w && rect.corner[3].y == target_h && out[0].z == (unsigned short)out[0].z)
                    fill_target(out[0].colour, out[0].z);
                else
                    sceGuDrawArray(prim, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, count, 0, out);
            }
            sceGuPixelMask(pixel_mask);
            if (was_blend)
                sceGuEnable(GU_BLEND);
        }
        if (atst != 0)
            sceGuDisable(GU_ALPHA_TEST);
        gs_alpha_splits++;
    } else {
        sceGuDrawArray(prim, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, count, 0, out);
        ui_run_more();
        ui_cache_ok = !rtt_target && (Raster *)render_state[1] != &display_raster;
    }
    return 1;
}

/* b1393 p4_2d_null_add: an untextured 2D draw whose blend adds nothing to the frame buffer's colour. The GS blend
   (A - B) * C + D with D = Cd (sky_state[2]: A bits 0-1, B 2-3, C 4-5, D 6-7; 0 Cs/As, 1 Cd/Ad, 2 zero/FIX) is Cd when
   A == B, when C = As and every vertex alpha is 0, or when A = Cs, B = 0 and every vertex colour is black. Margaret
   dialogue: 56 such tiles (blend 0x48, rgba 0) cover the whole screen every frame. The PS2 still writes their alpha
   (FBA), the PSP's stencil test is off for them: 1 leaves them out, to measure; whether the alpha they write is read
   later is the open question. 0: drawn, as b392. */
int p4_2d_null_add = 0;
static int null_add(const Vertex2D *vertices, const unsigned short *indices, int count)
{
    unsigned b = sky_state[2] & 0xff;
    if (render_state[1] || !b || (b >> 6 & 3) != 1)
        return 0;
    unsigned A = b & 3, B = b >> 2 & 3, C = b >> 4 & 3;
    if (A == B)
        return 1;
    int alpha_zero = C == 0, black = A == 0 && B == 2;
    for (int i = 0; i < count && (alpha_zero || black); i++) {
        const Vertex2D *v = &vertices[indices ? indices[i] : i];
        alpha_zero &= byte_colour(v->a) == 0;
        black &= byte_colour(v->r) == 0 && byte_colour(v->g) == 0 && byte_colour(v->b) == 0;
    }
    return alpha_zero || black;
}

static int draw_body(int prim, const Vertex2D *vertices, const unsigned short *indices, int count)
{
    unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x200 list room, 0x201 state, 0x203 vertices and draw */
    int p4room = list_room_id(LK_2D, (const void *)render_state[1], 0, count);
    P4_SUB_END(p4sk, 0x200);
    if (!p4room) /* b325: the list is nearly full; b721: 2D has the reserve 3D leaves */
        return 1;
    translucent_flush();
    if (p4_probe_2d && count > 0)
        census2d_note(prim, vertices, indices, count);
    if (p4_tex_census && count > 0 && render_state[1]) { /* b394: the box's share of the PS2 screen (640 x 448) */
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int i = 0; i < count; i++) {
            const Vertex2D *v = &vertices[indices ? indices[i] : i];
            x0 = v->x < x0 ? v->x : x0, x1 = v->x > x1 ? v->x : x1;
            y0 = v->y < y0 ? v->y : y0, y1 = v->y > y1 ? v->y : y1;
        }
        tex_census_note((const Raster *)render_state[1], (x1 - x0) * (y1 - y0) / (640.0f * 448), 1);
    }
    /* b223: 2D primitives with a non-finite position. The battle command panel (btlPanelDrawBackdropGrid, FUN_0020B3A0)
       passes a scale it never set once the panel has finished growing (retail: whatever $f20 held); here that is NaN,
       and the backdrop disc and its arcs went to the GE with NaN corners: the stripes across the attack cursor, PSP
       only (PPSSPP drops such triangles). A draw with any corner not finite is left out. */
    {
        for (int i = 0; i < count; i++) {
            const Vertex2D *v = &vertices[indices ? indices[i] : i];
            if (!(v->x == v->x && v->y == v->y && v->x < 1e6f && v->x > -1e6f && v->y < 1e6f && v->y > -1e6f)) {
                static unsigned nan_logged;
                if (p4_probe_2d == 5 && nan_logged < 24) { /* b224: what these draws are, their corners as float bits */
                    nan_logged++;
                    const Vertex2D *f = &vertices[indices ? indices[0] : 0];
                    p4_log("nan2d prim %d n %d raster %p blend %02x test %08x rgba %d %d %d %d z %d\n", prim, count, (void *)render_state[1],
                           sky_state[2] & 0xff, sky_state[3], (int)f->r, (int)f->g, (int)f->b, (int)f->a, (int)f->z);
                    for (int k = 0; k < count && k < 48; k += 4) {
                        char line[160];
                        int at = 0;
                        for (int j = k; j < count && j < k + 4; j++) {
                            const Vertex2D *w = &vertices[indices ? indices[j] : j];
                            at += snprintf(line + at, sizeof line - at, " %08x,%08x", *(const unsigned *)&w->x, *(const unsigned *)&w->y);
                        }
                        p4_log("nan2d   %d:%s\n", k, line);
                    }
                }
                nan_2d_dropped++;
                return 1;
            }
        }
    }
    if (count <= 0 || prim < 1 || prim > 6) {
        gu_dirty();
        return 1;
    }
    if (p4_2d_null_add && null_add(vertices, indices, count)) {
        null_add_skipped++;
        return 1;
    }
    prof_begin(PROF_2STATE);
    p4sk = P4_SUB_BEGIN();
    int front_was = display_front_mode;
    if ((Raster *)render_state[1] == &display_raster && battle_blur(vertices, indices, count))
        display_front_mode = 1;
    ui_draw_state(byte_colour(vertices[indices ? indices[0] : 0].a));
    display_front_mode = front_was;
    P4_SUB_END(p4sk, 0x201);
    prof_end(PROF_2STATE);
    /* The PS2 blends these by the alpha the pass before wrote into the frame buffer. On the PSP that byte is the
       stencil, which ordinary draws leave alone, so the dream's screen-copy puffs showed as hard squares. Passes under
       half the screen are skipped; full-screen filters still draw. */
    unsigned blend = sky_state[2] & 0xff;
    int dst_alpha_pass = (blend == 0x52 || blend == 0x54 || blend == 0x58) && (Raster *)render_state[1] == &display_raster;
    /* the alpha-only writes that feed them (RGB masked, a textured puff): the stencil takes one value per draw, which
       is the square; without the pass that reads it they only cost fill */
    int alpha_writer = pixel_mask == 0x00ffffff && render_state[1] && (Raster *)render_state[1] != &display_raster;
    if (dst_small_frame != cache_frame)
        dst_small_last = dst_small_now, dst_small_now = 0, dst_small_frame = cache_frame;
    int many = p4_dst_alpha_many > 0 && dst_small_last > (unsigned)p4_dst_alpha_many;
    int crowded = dst_small_last > 8;
    alpha_mask_low = (crowded && p4_alpha_mask_coarse > 1) ? (unsigned)p4_alpha_mask_coarse : 1;
    int small_dst = 0;
    if (dst_alpha_pass || alpha_writer) {
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int i = 0; i < count; i++) {
            const Vertex2D *v = &vertices[indices ? indices[i] : i];
            if (v->x < x0) x0 = v->x;
            if (v->x > x1) x1 = v->x;
            if (v->y < y0) y0 = v->y;
            if (v->y > y1) y1 = v->y;
        }
        small_dst = (x1 - x0) * (y1 - y0) < 640 * 448 / 2; /* the battle's puffs cover 0.27 of the screen, filters all of it */
        if (small_dst) {
            dst_small_now++; /* b284: counted always; skipped when passes are off or the last frame had many */
            /* Noise textures also read these masks: keep them even when screen-feedback passes are skipped. */
            if (!p4_dst_alpha_passes ? (dst_alpha_pass || (alpha_writer && !p4_2d_alpha_masks)) :
                (many && (!alpha_writer || !p4_2d_alpha_masks))) {
                dst_alpha_skipped++;
                return 1;
            }
        }
    }
    prof_begin(PROF_2VERT);
    GuVertex *out = sceGuGetMemory(count * sizeof *out);
    /* Izanagi rule: a solid quad spanning 0..640 inside a 4:3-proportioned UI scope (e.g.
       effMiscDrawScreenColor in btlEffectDrawSkyPulse) is a full-screen fade/overlay and
       always fills 480x272; radial fans (prim == 5) keep the 4:3 aspect so circles stay round. */
    float saved_uxs = ui_x_scale, saved_uxb = ui_x_bias;
    if (ui_layout_mode != P4_UI_FILL && !render_state[1] && !rtt_target && prim != 5 && count >= 4 && count <= 6) {
        float sx0 = 1e9f, sx1 = -1e9f;
        for (int i = 0; i < count; i++) {
            float vx = vertices[indices ? indices[i] : i].x;
            if (vx < sx0) sx0 = vx;
            if (vx > sx1) sx1 = vx;
        }
        if (sx0 <= 1.0f && sx1 >= 639.0f)
            ui_x_scale = 1.0f, ui_x_bias = 0.0f;
    }
    for (int i = 0; i < count; i++)
        put_vertex(&out[i], &vertices[indices ? indices[i] : i]);
    ui_x_scale = saved_uxs, ui_x_bias = saved_uxb;
    prof_end(PROF_2VERT);
    prof_begin(PROF_2FIN);
    p4sk = P4_SUB_BEGIN();
    int finished = ui_draw_finish(gu_prim[prim], count, out);
    P4_SUB_END(p4sk, 0x203);
    prof_end(PROF_2FIN);
    /* Issue #80: skip dirtying HALF_VRAM between crowded small dst-alpha puffs (e.g. Steamy Bathhouse
       Hall 11's ~23 heat-shimmer billboards/frame), avoiding ~22 sceGuCopyImage + sceGuTexSync +
       sceGuTexFlush stalls per frame. Full-screen radial blurs (not small_dst) and any regular RGB
       draws between passes still mark feedback_dirty so they recapture as needed (#76). */
    if (finished && feedback_captured && !rtt_target && pixel_mask != 0x00ffffff && feedback_dirty < 2 &&
        !(crowded && dst_alpha_pass && small_dst)) {
        float x0 = out[0].x, y0 = out[0].y, x1 = x0, y1 = y0;
        for (int i = 1; i < count; i++) {
            if (out[i].x < x0) x0 = out[i].x;
            if (out[i].x > x1) x1 = out[i].x;
            if (out[i].y < y0) y0 = out[i].y;
            if (out[i].y > y1) y1 = out[i].y;
        }
        int ix0 = (int)x0, iy0 = (int)y0, ix1 = (int)x1 + 1, iy1 = (int)y1 + 1;
        if (ix0 < 0) ix0 = 0;
        if (iy0 < 0) iy0 = 0;
        if (ix1 > SCREEN_W) ix1 = SCREEN_W;
        if (iy1 > SCREEN_H) iy1 = SCREEN_H;
        if (ix0 < ix1 && iy0 < iy1) {
            if (!feedback_dirty)
                fb_dx0 = ix0, fb_dy0 = iy0, fb_dx1 = ix1, fb_dy1 = iy1, feedback_dirty = 1;
            else {
                if (ix0 < fb_dx0) fb_dx0 = ix0;
                if (iy0 < fb_dy0) fb_dy0 = iy0;
                if (ix1 > fb_dx1) fb_dx1 = ix1;
                if (iy1 > fb_dy1) fb_dy1 = iy1;
            }
        }
    }
    return finished;
}

int p4_ui_font = 1, p4_ui_sprite = 1; /* b339: on by default (PSP b1332: +0.6..1.2 fps, about -2 ms CPU in the Margaret dialogue) */
/* Native sprite/glyph state and direct GE strips; enable for PSP image/time A/B before changing the default. */
int p4_ui_native = 0;
/* b845 p4_ui_defer (2 since b957; independent of p4_ui_native): sprite and glyph quads (p4_ui_quad_draw) are copied with
   the state they were asked with and drawn together later, so the 2D state and draw code runs once over all of them.
   The queue is drawn before anything else reaches the GE or a texture changes: begin_frame (every 3D draw),
   translucent_flush (other 2D draws, cameras, clears, raster destroy / texel writes, the present). Order is kept.
   1: one draw a quad, as the immediate path; 2: neighbours with one state and first alpha share a state set and a vertex
   block (a PRIM a quad); with the GS alpha-test split (two passes) only quads whose boxes do not overlap.
   0: every quad drawn at once, as b844.
   PSP (b955_light, 333 MHz, mean drawn tick, 0 -> 2): RUSH in battle 578 37.75 -> 37.21 ms, its command menu 33.21 -> 32.23,
   Heaven standing 31.29 -> 30.94, running no change (b957: 32.41 / 32.51); battle HUD, camp menu, Status and a dialogue look the same. Prepared lists of the queue
   (p4_hud_list, branch exp/hud-list-fix) took another 0.10 / 0.30 / 0.69 ms and were left out: 500 lines, and RUSH, the
   scene below 30 FPS, does not feel them. */
int p4_ui_defer = 2;
enum { UIQ_QUADS = 64, UIQ_STATES = 16 };
typedef struct { int rs[MAX_STATE]; unsigned sky[8], mask; } UiqState;
typedef struct { GuVertex v[4]; unsigned char state, alpha; } UiqQuad;
static UiqState *uiq_state;
static UiqQuad *uiq_quad; /* heap: .bss is full */
static unsigned uiq_states, uiq_seq, uiq_flushes, uiq_quads, uiq_runs, uiq_sets;
static int uiq_put(const P4UiVertex *vertices)
{
    if (!uiq_quad) {
        uiq_state = malloc(UIQ_STATES * sizeof *uiq_state);
        uiq_quad = malloc(UIQ_QUADS * sizeof *uiq_quad);
        if (!uiq_state || !uiq_quad) {
            free(uiq_state), free(uiq_quad), uiq_state = 0, uiq_quad = 0;
            p4_ui_defer = 0;
            return 0;
        }
    }
    for (int i = 0; i < 4; i++) {
        float x = vertices[i].u.els.screen.x, y = vertices[i].u.els.screen.y;
        if (!(x == x && y == y && x < 1e6f && x > -1e6f && y < 1e6f && y > -1e6f)) {
            nan_2d_dropped++;
            return 1;
        }
    }
    if (translucent_pending())
        translucent_flush();
    if (uiq_n == UIQ_QUADS)
        uiq_flush();
    UiqState *s = uiq_n ? &uiq_state[uiq_states - 1] : 0;
    if (!s || s->mask != pixel_mask || (uiq_seq != sl_state_seq && (memcmp(s->rs, render_state, sizeof s->rs) || memcmp(s->sky, sky_state, sizeof s->sky)))) {
        if (uiq_n && uiq_states == UIQ_STATES)
            uiq_flush();
        if (!uiq_n)
            uiq_states = 0;
        s = &uiq_state[uiq_states++];
        memcpy(s->rs, render_state, sizeof s->rs), memcpy(s->sky, sky_state, sizeof s->sky);
        s->mask = pixel_mask;
    }
    uiq_seq = sl_state_seq;
    UiqQuad *q = &uiq_quad[uiq_n++];
    q->state = uiq_states - 1, q->alpha = vertices[0].u.els.colour >> 24;
    for (int i = 0; i < 4; i++) {
        const P4UiVertex *v = &vertices[i];
        GuVertex *o = &q->v[i];
        o->u = v->u.els.u, o->v = v->u.els.v; /* x the texture's size once it is bound */
        o->colour = v->u.els.colour;
        o->x = (v->u.els.screen.x * ui_x_scale + ui_x_bias) * target_sx;
        o->y = v->u.els.screen.y * target_sy;
        float z = v->u.els.screen.z;
        o->z = z <= 0 ? 0 : z >= 65535 ? 65535 : z;
    }
    return 1;
}
static void uiq_box(const GuVertex *v, float *b)
{
    b[0] = b[2] = v[0].x, b[1] = b[3] = v[0].y;
    for (int i = 1; i < 4; i++) {
        if (v[i].x < b[0]) b[0] = v[i].x;
        if (v[i].x > b[2]) b[2] = v[i].x;
        if (v[i].y < b[1]) b[1] = v[i].y;
        if (v[i].y > b[3]) b[3] = v[i].y;
    }
}
static void uiq_flush(void)
{
    unsigned n = uiq_n;
    uiq_n = 0; /* begin_frame and the state setup come back here */
    prof_begin(PROF_2D);
    unsigned p4sk = P4_SUB_BEGIN(); /* b845: 0x211 the queued quads */
    if (gate_closed)
        gate_poll();
    int saved_rs[MAX_STATE];
    unsigned saved_sky[8], saved_mask = pixel_mask;
    memcpy(saved_rs, render_state, sizeof saved_rs), memcpy(saved_sky, sky_state, sizeof saved_sky);
    int loaded = -1;
    uiq_flushes++, uiq_quads += n, uiq_sets += uiq_states;
    for (unsigned i = 0, k; i < n; i += k) {
        const UiqQuad *q = &uiq_quad[i];
        k = 1;
        if (loaded != q->state) {
            const UiqState *s = &uiq_state[loaded = q->state];
            memcpy(render_state, s->rs, sizeof s->rs), memcpy(sky_state, s->sky, sizeof s->sky);
            pixel_mask = s->mask;
            sl_state_dirty = 1;
        }
        if (p4_ui_defer >= 2 && !gs_alpha_zb_only()) {
            int split = gs_alpha_fb_only();
            float box[16][4];
            if (split)
                uiq_box(q->v, box[0]);
            while (i + k < n && (!split || k < 16) && q[k].state == q->state && q[k].alpha == q->alpha) {
                if (split) {
                    float *b = box[k];
                    unsigned j = 0;
                    uiq_box(q[k].v, b);
                    while (j < k && (b[0] >= box[j][2] || b[2] <= box[j][0] || b[1] >= box[j][3] || b[3] <= box[j][1]))
                        j++;
                    if (j < k)
                        break;
                }
                k++;
            }
        }
        if (!list_room_id(LK_2D, (const void *)render_state[1], 0, 4 * k))
            continue;
        ui_draw_state(q->alpha);
        GuVertex *out = sceGuGetMemory(4 * k * sizeof *out), *o = out;
        float tw = texture_w, th = texture_h;
        for (unsigned j = 0; j < k; j++)
            for (int c = 0; c < 4; c++, o++)
                *o = q[j].v[c], o->u *= tw, o->v *= th;
        ui_run = k;
        ui_draw_finish(GU_TRIANGLE_STRIP, 4, out);
        ui_run = 1;
        uiq_runs++;
    }
    memcpy(render_state, saved_rs, sizeof saved_rs), memcpy(sky_state, saved_sky, sizeof saved_sky);
    pixel_mask = saved_mask;
    sl_state_dirty = 1;
    if (feedback_captured)
        feedback_dirty = 2;
    P4_SUB_END(p4sk, 0x211);
    prof_end(PROF_2D);
}
static void uiq_report(void)
{
    if (p4_ui_defer || uiq_flushes)
        p4_log("ui defer %d: flushes %u quads %u states %u draws %u per window\n", p4_ui_defer, uiq_flushes, uiq_quads, uiq_sets, uiq_runs);
    uiq_flushes = uiq_quads = uiq_sets = uiq_runs = 0;
}
static int p4_ui_quad_body(const P4UiVertex *vertices);
int p4_ui_quad_draw(const P4UiVertex *vertices)
{
    unsigned p4sk = P4_SUB_BEGIN(); /* b829: 0x210 one sprite or glyph quad, whole */
    int r = p4_ui_quad_body(vertices);
    P4_SUB_END(p4sk, 0x210);
    return r;
}
static int p4_ui_quad_body(const P4UiVertex *vertices)
{
    if (SKIPPING || (p4_probe_flags & 2))
        return 1;
    /* Special passes and diagnostics retain all original bounds/probe behaviour. */
    if (p4_probe_2d || (Raster *)render_state[1] == &display_raster || pixel_mask == 0x00ffffff) {
        Vertex2D fallback[4] = {0};
        for (int i = 0; i < 4; i++) {
            const P4UiVertex *v = &vertices[i];
            fallback[i].x = v->u.els.screen.x;
            fallback[i].y = v->u.els.screen.y;
            fallback[i].z = v->u.els.screen.z;
            fallback[i].u = v->u.els.u;
            fallback[i].v = v->u.els.v;
            unsigned c = v->u.els.colour;
            fallback[i].r = c & 255;
            fallback[i].g = c >> 8 & 255;
            fallback[i].b = c >> 16 & 255;
            fallback[i].a = c >> 24;
        }
        return draw(4, fallback, 0, 4);
    }
    if (p4_ui_defer && !rtt_target && !p4_exp_ge_time && uiq_put(vertices))
        return 1;
    prof_begin(PROF_2D);
    if (gate_closed)
        gate_poll();
    prof_begin(PROF_2FLUSH);
    translucent_flush(); /* b1394: outside the timed piece */
    prof_end(PROF_2FLUSH);
    int timed = ge_time_begin();
    rtt_2d += rtt_target != 0;
    unsigned p4sk = P4_SUB_BEGIN();
    int p4room = list_room_id(LK_2D, (const void *)render_state[1], 0, 4);
    P4_SUB_END(p4sk, 0x200);
    if (!p4room) {
        ge_time_end(timed, GT_UIQ);
        prof_end(PROF_2D);
        return 1;
    }
    {
        for (int i = 0; i < 4; i++) {
            float x = vertices[i].u.els.screen.x, y = vertices[i].u.els.screen.y;
            if (!(x == x && y == y && x < 1e6f && x > -1e6f && y < 1e6f && y > -1e6f)) {
                nan_2d_dropped++;
                ge_time_end(timed, GT_UIQ);
                prof_end(PROF_2D);
                return 1;
            }
        }
    }
    prof_begin(PROF_2STATE);
    p4sk = P4_SUB_BEGIN();
    ui_draw_state(vertices[0].u.els.colour >> 24);
    P4_SUB_END(p4sk, 0x201);
    prof_end(PROF_2STATE);
    prof_begin(PROF_2VERT);
    GuVertex *out = sceGuGetMemory(4 * sizeof *out);
    for (int i = 0; i < 4; i++) {
        const P4UiVertex *v = &vertices[i];
        out[i].u = v->u.els.u * texture_w;
        out[i].v = v->u.els.v * texture_h;
        out[i].colour = v->u.els.colour;
        out[i].x = (v->u.els.screen.x * ui_x_scale + ui_x_bias) * target_sx;
        out[i].y = v->u.els.screen.y * target_sy;
        float z = v->u.els.screen.z;
        out[i].z = z <= 0 ? 0 : z >= 65535 ? 65535 : z;
    }
    prof_end(PROF_2VERT);
    prof_begin(PROF_2FIN);
    int result;
    if (p4_ui_native && !rtt_target && pixel_mask != 0x00ffffff && !gs_alpha_fb_only() && !gs_alpha_zb_only()) {
        sceGuDrawArray(GU_TRIANGLE_STRIP, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 4, 0, out);
        ui_cache_ok = 1;
        result = 1;
    } else {
        result = ui_draw_finish(GU_TRIANGLE_STRIP, 4, out);
    }
    prof_end(PROF_2FIN);
    if (feedback_captured && !rtt_target && pixel_mask != 0x00ffffff)
        feedback_dirty = 2;
    ge_time_end(timed, GT_UIQ);
    prof_end(PROF_2D);
    return result;
}

#include "cloud.h"

static int im2d_line(Vertex2D *v, int n, int a, int b)
{
    unsigned short pair[2] = { a, b };
    return draw(1, v, pair, 2);
}

static int im2d_triangle(Vertex2D *v, int n, int a, int b, int c)
{
    unsigned short three[3] = { a, b, c };
    return draw(3, v, three, 3);
}

static int im2d_primitive(int prim, Vertex2D *v, int n) { return draw(prim, v, 0, n); }

static int im2d_indexed(int prim, Vertex2D *v, int n, unsigned short *indices, int count)
{
    return draw(prim, v, indices, count);
}

/* The retail device table points at these names. */
int SkyIm2DRenderLine(Vertex2D *v, int n, int a, int b) { return im2d_line(v, n, a, b); }
int SkyIm2DRenderTriangle(Vertex2D *v, int n, int a, int b, int c) { return im2d_triangle(v, n, a, b, c); }
int SkyIm2DRenderPrimitive(int prim, Vertex2D *v, int n) { return im2d_primitive(prim, v, n); }
int SkyIm2DRenderIndexedPrimitive(int prim, Vertex2D *v, int n, unsigned short *indices, int count) { return im2d_indexed(prim, v, n, indices, count); }

/* b827 p4_prim_merge (census FIXES in sdkOtFlushBuckets, OT node 11): a run of queued 2D quads (4-vertex strips) that
   follow each other in the ordering table with no callback between them (no end callback on one, no start callback
   on the next: nothing changes the render state) is drawn as one indexed triangle list: one state set and one GE
   draw instead of one per quad. Triangles keep their order, so blending and depth are as before. Not for the screen
   texture (feedback passes), RGB-masked alpha writes or the 2D census; a quad with a corner not finite ends the run
   (draw_body drops such a draw whole). s827 Heaven run: ~71 queued quads a frame, all strips, 69 of them next to
   another; the node costs 1.9 ms a frame, its state sets 1.4 ms. s828 PSP Heaven (with p4_2d_fb_keep): CPU 36.1 -> 35.4 ms,
   OT node 11 1.9 -> 0.7 ms, HUD shot the same: on since b829. 0: one draw per node, as b826. */
int p4_prim_merge = 1;
enum { PM_MAX = 64 };
static Vertex2D *pm_vertices;
static unsigned short *pm_indices;
static unsigned pm_runs, pm_quads, pm_single, pm_in_place;
static int pm_finite(const Vertex2D *v)
{
    for (int i = 0; i < 4; i++)
        if (!(v[i].x == v[i].x && v[i].y == v[i].y && v[i].x < 1e6f && v[i].x > -1e6f && v[i].y < 1e6f && v[i].y > -1e6f))
            return 0;
    return 1;
}
void *p4_ot_prim_draw(void *node)
{
    unsigned *n = node;
    if (p4_skip_2d_now(1)) { /* b846: nothing is drawn this tick; the run ends where the drawn one would */
        unsigned *end = n;
        for (unsigned *next = (unsigned *)n[0]; next; next = (unsigned *)next[0]) {
            if (((unsigned short *)next)[12] != 11 || end[3] || next[2])
                break;
            end = next;
        }
        return end;
    }
    if (!p4_prim_merge || n[7] != 4 || n[9] != 4 || p4_probe_2d || (Raster *)render_state[1] == &display_raster ||
        pixel_mask == 0x00ffffff || !pm_finite((const Vertex2D *)n[8]))
        return 0;
    unsigned *last = n;
    int k = 1;
    for (unsigned *next = (unsigned *)n[0]; next && k < PM_MAX; next = (unsigned *)next[0]) {
        if (((unsigned short *)next)[12] != 11 || last[3] || next[2] || next[7] != 4 || next[9] != 4 || !pm_finite((const Vertex2D *)next[8]))
            break;
        last = next, k++;
    }
    if (k == 1) {
        pm_single++;
        return 0;
    }
    /* b846: quads that already lie one after another (the field filter's grid) are drawn from where they are */
    const Vertex2D *run = (const Vertex2D *)n[8];
    int in_place = p4_prim_merge > 1;
    unsigned *c = n;
    for (int j = 0; in_place && j < k; j++, c = (unsigned *)c[0])
        in_place = (const Vertex2D *)c[8] == run + j * 4;
    pm_in_place += in_place != 0;
    if (!in_place && !pm_vertices && !(pm_vertices = memalign(16, PM_MAX * 4 * sizeof *pm_vertices)))
        return 0;
    if (!pm_indices && !(pm_indices = malloc(PM_MAX * 6 * sizeof *pm_indices)))
        return 0;
    unsigned *q = n;
    for (int j = 0; j < k; j++, q = (unsigned *)q[0]) {
        if (!in_place)
            memcpy(&pm_vertices[j * 4], (const Vertex2D *)q[8], 4 * sizeof *pm_vertices);
        unsigned short b = (unsigned short)(j * 4), *x = &pm_indices[j * 6];
        x[0] = b, x[1] = b + 1, x[2] = b + 2, x[3] = b + 2, x[4] = b + 1, x[5] = b + 3; /* the strip's two triangles */
    }
    draw(3, in_place ? run : pm_vertices, pm_indices, k * 6);
    pm_runs++, pm_quads += k;
    return last;
}
void p4_prim_merge_report(void)
{
    p4_log("prim merge %d: runs %u quads %u single %u in place %u per 256 frames\n", p4_prim_merge, pm_runs, pm_quads, pm_single, pm_in_place);
    pm_in_place = pm_runs = pm_quads = pm_single = 0;
}

