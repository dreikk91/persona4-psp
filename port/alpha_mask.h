/* PSP writes framebuffer alpha through stencil, never fragment output.
 * Reconstruct each bit of textured/interpolated alpha with the GE alpha test.
 * Handles main-screen alpha-only masks (pixel_mask == 0x00ffffff), including Z-writing
 * masks and GS ATEST (AFAIL=KEEP or FB_ONLY) used by the Save/Load menu (issue #39). */

/* Lowest alpha bit reconstructed: crowded frames keep only the high bits (fewer passes, coarser soft edges). */
static unsigned alpha_mask_low = 1;

static void alpha_mask_zpass(int prim, int type, int count, const GuVertex *v, int ate, unsigned atst, int ref, unsigned limit)
{
    /* b901: no fragment (alpha at most limit) passes the test, so no depth is written */
    if (ate && (atst == 0 || p4_alpha_all_fail(atst << 1, (unsigned)ref, limit))) {
        sceGuDepthMask(GU_FALSE); /* as after the pass */
        return;
    }
    static const unsigned char gu_atst[8] = { GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL };
    sceGuPixelMask(0xffffffff);
    sceGuDepthMask(GU_FALSE);
    if (ate) {
        sceGuEnable(GU_ALPHA_TEST);
        sceGuAlphaFunc(gu_atst[atst], ref, 0xff);
    } else {
        sceGuDisable(GU_ALPHA_TEST);
    }
    sceGuDrawArray(prim, type, count, 0, v);
}

/* Reconstruct alpha for AFAIL=KEEP (only pixels passing ATEST may touch framebuffer alpha). */
static void alpha_mask_keep(int prim, int type, int count, const GuVertex *v, unsigned atst, int ref)
{
    static const unsigned char gu_atst[8] = { GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL };
    sceGuPixelMask(0x00ffffff);
    sceGuEnable(GU_ALPHA_TEST);
    if (atst == 4) { /* GU_EQUAL: passing pixels have alpha == ref */
        sceGuAlphaFunc(GU_EQUAL, ref, 0xff);
        sceGuStencilFunc(GU_ALWAYS, ref, 0xff);
        sceGuDrawArray(prim, type, count, 0, v);
    } else if (atst == 2 || atst == 3) { /* GU_LESS / GU_LEQUAL: step down from ref so failing pixels stay untouched */
        int val = ref > 31 ? ((ref - (atst == 2)) & ~31) : 0;
        sceGuAlphaFunc(gu_atst[atst], ref, 0xff);
        sceGuStencilFunc(GU_ALWAYS, val, 0xff);
        sceGuDrawArray(prim, type, count, 0, v);
        for (int t = val; t > 0; t -= 32) {
            sceGuAlphaFunc(GU_LESS, t, 0xff);
            sceGuStencilFunc(GU_ALWAYS, t - 32, 0xff);
            sceGuDrawArray(prim, 0, count, 0, v);
        }
    } else if (atst == 5 || atst == 6) { /* GU_GEQUAL / GU_GREATER: step up from ref so failing pixels stay untouched */
        int val = ref < 224 ? ((ref + (atst == 6)) & ~31) : 224;
        sceGuAlphaFunc(gu_atst[atst], ref, 0xff);
        sceGuStencilFunc(GU_ALWAYS, val, 0xff);
        sceGuDrawArray(prim, type, count, 0, v);
        for (int t = val + 32; t <= 224; t += 32) {
            sceGuAlphaFunc(GU_GEQUAL, t, 0xff);
            sceGuStencilFunc(GU_ALWAYS, t == 224 ? 255 : t, 0xff);
            sceGuDrawArray(prim, 0, count, 0, v);
        }
    }
}

/* b901: the bit passes' sprites for a full-screen quad of a swizzled 8-bit copy (mask_tiles.h), -1: the whole quad */
static int alpha_mask_tiles(const GuVertex *v, GuVertex **out, unsigned *low);

/* Clear the covered pixels' alpha, then reconstruct each bit up to limit using native
 * GE alpha bit-masking (PMSKA). Reconstructs smooth 8-bit gradients (256 levels in 8 passes,
 * or 16-32 levels in 4-5 passes when coarse) without the concentric ring banding of a coarse
 * GU_GEQUAL ramp (issue #76). */
static void alpha_mask_bits(int prim, int type, int count, const GuVertex *v, unsigned limit)
{
    unsigned low = alpha_mask_low;
    GuVertex *tiles = 0;
    int runs = prim == GU_TRIANGLE_STRIP && count == 4 ? alpha_mask_tiles(v, &tiles, &low) : -1;
    sceGuPixelMask(0x00ffffff);
    sceGuAlphaFunc(GU_ALWAYS, 0, 0xff);
    sceGuStencilFunc(GU_ALWAYS, 0, 0xff);
    if (runs >= 0) /* the clear takes nothing from the texture */
        sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(prim, type, count, 0, v);
    if (runs >= 0)
        sceGuEnable(GU_TEXTURE_2D);
    if (!runs)
        return;
    if (runs > 0)
        prim = GU_SPRITES, count = runs * 2, v = tiles;
    for (unsigned bit = low; bit <= limit && bit <= 128; bit <<= 1) {
        sceGuPixelMask(0x00ffffff | ((~bit & 0xffu) << 24));
        sceGuAlphaFunc(GU_EQUAL, bit, bit);
        sceGuStencilFunc(GU_ALWAYS, bit, 0xff);
        sceGuDrawArray(prim, 0, count, 0, v);
    }
}

/* Sign of point against the line a-b, 0 when too close to call after GE subpixel rounding. */
static int alpha_mask_side(const GuVertex *a, const GuVertex *b, const GuVertex *p)
{
    float dx = b->x - a->x, dy = b->y - a->y, x = p->x - a->x, y = p->y - a->y;
    float area = dx * y - dy * x, margin = (fabsf(dx) + fabsf(dy) + fabsf(x) + fabsf(y) + 1.0f) / 8;
    return area > margin ? 1 : area < -margin ? -1 : 0;
}

/* Two triangles on opposite sides of a shared diagonal: a convex quad, each pixel covered once. */
static int alpha_mask_quad(int prim, int count, const GuVertex *v)
{
    if ((prim != GU_TRIANGLE_STRIP || count != 4) && (prim != GU_TRIANGLES || count != 6))
        return 0;
    for (int i = 0; i < count; i++)
        if (!(fabsf(v[i].x) < 1024 && fabsf(v[i].y) < 1024))
            return 0;
    if (count == 4)
        return alpha_mask_side(v + 1, v + 2, v) * alpha_mask_side(v + 1, v + 2, v + 3) == -1;
    if (v[0].x == v[3].x && v[0].y == v[3].y && v[2].x == v[4].x && v[2].y == v[4].y)
        return alpha_mask_side(v, v + 2, v + 1) * alpha_mask_side(v, v + 2, v + 5) == -1;
    return 0;
}

static int draw_2d_alpha_mask(int prim, int count, const GuVertex *v)
{
    if (count <= 0) return 0;
    unsigned test = sky_state[3], alpha = v[0].colour >> 24;
    if (!p4_2d_alpha_masks || pixel_mask != 0x00ffffff || rtt_target || (test & (1u << 14)) ||
        (prim != GU_TRIANGLES && prim != GU_TRIANGLE_STRIP && prim != GU_TRIANGLE_FAN))
        return 0;
    unsigned atst = (test >> 1) & 7, afail = (test >> 12) & 3;
    int ate = (test & 1) && atst != 1;
    if (ate && afail > 1)
        return 0;
    int keep_atest = ate && afail == 0;
    if (keep_atest && atst == 0) /* GU_NEVER + KEEP: no pixel passes */
        return 1;
    if (keep_atest && atst == 7) /* GU_NOTEQUAL + KEEP: not handled */
        return 0;
    int ref = (int)((test >> 4) & 0xff) * 2;
    if (ref > 255) ref = 255;
    int zwrite = render_state[RS_ZWRITE];
    int uniform = !render_state[1] || (bound_alpha_min == 255 && bound_alpha_max == 255) || !alpha;
    for (int i = 1; i < count && uniform; ++i)
        uniform = (v[i].colour >> 24) == alpha;
    const int type = GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D;
    static const unsigned char gu_atst[8] = { GU_NEVER, GU_ALWAYS, GU_LESS, GU_LEQUAL, GU_EQUAL, GU_GEQUAL, GU_GREATER, GU_NOTEQUAL };
    sceGuEnable(GU_STENCIL_TEST);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    if (uniform) {
        if (keep_atest) {
            sceGuEnable(GU_ALPHA_TEST);
            sceGuAlphaFunc(gu_atst[atst], ref, 0xff);
            sceGuStencilFunc(GU_ALWAYS, alpha, 0xff);
            sceGuDrawArray(prim, type, count, 0, v);
            sceGuDisable(GU_ALPHA_TEST);
        } else if (ate && zwrite) { /* FB_ONLY with ZWRITE: all pixels write stencil, passing pixels write Z */
            sceGuDisable(GU_ALPHA_TEST);
            sceGuDepthMask(GU_TRUE);
            sceGuStencilFunc(GU_ALWAYS, alpha, 0xff);
            sceGuDrawArray(prim, type, count, 0, v);
            alpha_mask_zpass(prim, type, count, v, 1, atst, ref, alpha); /* uniform: every fragment's alpha */
            sceGuDisable(GU_ALPHA_TEST);
            sceGuPixelMask(pixel_mask);
        } else {
            sceGuDisable(GU_ALPHA_TEST);
            sceGuStencilFunc(GU_ALWAYS, alpha, 0xff);
            sceGuDrawArray(prim, type, count, 0, v);
        }
    } else if (keep_atest) {
        if (zwrite && atst != 4)
            sceGuDepthMask(GU_TRUE);
        alpha_mask_keep(prim, type, count, v, atst, ref);
        if (zwrite && atst != 4)
            alpha_mask_zpass(prim, type, count, v, 1, atst, ref, 255);
        sceGuDisable(GU_ALPHA_TEST);
        sceGuPixelMask(pixel_mask);
        sceGuStencilFunc(GU_ALWAYS, alpha, 0xff);
    } else {
        /* MODULATE cannot raise alpha: bits above the product's ceiling stay 0 (cleared). */
        unsigned vmax = 0;
        for (int i = 0; i < count; ++i)
            if ((v[i].colour >> 24) > vmax) vmax = v[i].colour >> 24;
        unsigned limit = render_state[1] ? p4_alpha_product_ceiling(bound_alpha_max, vmax) : vmax;
        if (zwrite)
            sceGuDepthMask(GU_TRUE);
        sceGuEnable(GU_ALPHA_TEST);
        if (alpha_mask_quad(prim, count, v)) {
            /* One fragment per pixel: the whole quad at once (from the persona4-portable fork, home21-22). */
            alpha_mask_bits(prim, type, count, v, limit);
        } else {
            /* Finish each triangle before the next: overlapping triangles must
             * overwrite alpha, rather than OR their separate bit planes. */
            int triangles = prim == GU_TRIANGLES ? count / 3 : count - 2;
            for (int i = 0; i < triangles; ++i) {
                const GuVertex *tri = v + i * 3;
                if (prim != GU_TRIANGLES) {
                    GuVertex *copy = sceGuGetMemory(3 * sizeof *copy);
                    if (prim == GU_TRIANGLE_FAN) {
                        copy[0] = v[0]; copy[1] = v[i + 1]; copy[2] = v[i + 2];
                    } else {
                        copy[0] = v[i + (i & 1)]; copy[1] = v[i + !(i & 1)]; copy[2] = v[i + 2];
                    }
                    tri = copy;
                }
                alpha_mask_bits(GU_TRIANGLES, type, 3, tri, limit);
            }
        }
        if (zwrite)
            alpha_mask_zpass(prim, type, count, v, ate, atst, ref, limit);
        sceGuDisable(GU_ALPHA_TEST);
        sceGuPixelMask(pixel_mask);
        sceGuStencilFunc(GU_ALWAYS, alpha, 0xff);
    }
    return 1;
}
