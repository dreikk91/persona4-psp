/* b901 p4_mask_tiles: a full-screen alpha mask (alpha_mask.h: a clear and up to 8 passes, one per alpha bit) runs its
   bit passes only over the parts of the screen whose texels have alpha. The title draws two such 512x512 layers a frame
   (the light through the corridor's windows), 70-80% of each transparent: 20 full-screen passes since issue #39, GE
   wait 8 -> 44 ms, 27 -> 12 FPS. Pixels outside the runs keep the clear's 0, which every bit pass would have left, so
   the alpha written is the same. 0: the whole quad every pass, as b900. */
int p4_mask_tiles = 1;
/* at the title only (sequence 27), the lowest alpha bit those two masks keep: 8 = 32 levels, 5 bit passes instead of 8.
   1: every bit. */
int p4_mask_title_low = 8;
int p4_mask_tile = 16; /* pixels a side: 8 or 16 */
enum { MASK_COVER_ROWS = 64, MASK_COVERS = 4, MASK_RUNS = 17 * 15 };
/* one bit per swizzled block (16 texels by 8 rows of an 8-bit image up to 512x512): some texel of it has alpha */
typedef struct { const unsigned char *pixels; unsigned made, palette, built; unsigned rows[MASK_COVER_ROWS]; } MaskCover;

static void mask_cover_build(MaskCover *c, const unsigned char *blocks, int wblocks, int hblocks, const unsigned *pal)
{
    unsigned char solid[256];
    for (int i = 0; i < 256; i++)
        solid[i] = pal[i] >> 24 != 0;
    memset(c->rows, 0, sizeof c->rows);
    for (int y = 0; y < hblocks; y++)
        for (int x = 0; x < wblocks; x++, blocks += 128)
            for (int i = 0; i < 128; i++)
                if (solid[blocks[i]]) {
                    c->rows[y] |= 1u << x;
                    break;
                }
}

/* some texel with alpha inside [u0,u1) x [v0,v1), one texel more on each side for the linear filter; past an edge the
   buffer (a power of two each way) repeats, and a clamped texel is in the range already: mask_tile_runs keeps the UVs
   within a texel of the image */
static int mask_cover_any(const MaskCover *c, int wblocks, int hblocks, float u0, float v0, float u1, float v1)
{
    int x0 = ((int)floorf(u0) - 1) >> 4, x1 = ((int)ceilf(u1) + 1) >> 4;
    int y0 = ((int)floorf(v0) - 1) >> 3, y1 = ((int)ceilf(v1) + 1) >> 3;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            if (c->rows[y & (hblocks - 1)] >> (x & (wblocks - 1)) & 1)
                return 1;
    return 0;
}

/* Sprites (vertex pairs) covering the tiles of a w x h screen that the quad v (4-vertex strip) can give alpha.
   -1: not an axis-aligned quad of one colour and depth over the whole screen; draw it whole. */
static int mask_tile_runs(const MaskCover *c, int wblocks, int hblocks, const GuVertex *v, int w, int h, int tile, GuVertex *out)
{
    const GuVertex *a = &v[0], *b = &v[3]; /* opposite corners of a strip */
    for (int i = 1; i < 4; i++)
        if (v[i].colour != a->colour || v[i].z != a->z)
            return -1;
    int across = v[1].y == a->y; /* the strip's first edge runs across or down */
    const GuVertex *side = &v[across ? 1 : 2], *down = &v[across ? 2 : 1];
    if (side->y != a->y || side->v != a->v || side->x != b->x || side->u != b->u ||
        down->x != a->x || down->u != a->u || down->y != b->y || down->v != b->v ||
        !(a->x <= 0 && b->x >= w && a->y <= 0 && b->y >= h && b->x < 1024 && b->y < 1024 && a->x > -1024 && a->y > -1024))
        return -1;
    float du = (b->u - a->u) / (b->x - a->x), dv = (b->v - a->v) / (b->y - a->y);
    if (!(du >= 0 && dv >= 0 && a->u >= -1 && a->v >= -1 && b->u <= wblocks * 16 + 1 && b->v <= hblocks * 8 + 1)) /* past the image the
        clamped edge texel shows, which a tile there would not look at */
        return -1;
    int runs = 0;
    for (int y = 0; y < h; y += tile) {
        int bottom = y + tile < h ? y + tile : h, open = 0;
        float v0 = a->v + (y - a->y) * dv, v1 = a->v + (bottom - a->y) * dv;
        for (int x = 0; x < w; x += tile) {
            int right = x + tile < w ? x + tile : w;
            float u0 = a->u + (x - a->x) * du, u1 = a->u + (right - a->x) * du;
            if (!mask_cover_any(c, wblocks, hblocks, u0, v0, u1, v1)) {
                open = 0;
                continue;
            }
            if (!open && runs == MASK_RUNS)
                return -1;
            if (!open)
                out[runs * 2] = (GuVertex){ u0, v0, a->colour, x, y, a->z }, runs++, open = 1;
            out[runs * 2 - 1] = (GuVertex){ u1, v1, a->colour, right, bottom, a->z };
        }
    }
    return runs;
}
