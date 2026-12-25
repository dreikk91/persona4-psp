/* The palette match of psp_sprites.py: each pixel of a resized image gets the entry of the image's own palette nearest to it.
   Rides in p4meshopt.dll (psp_meshopt.py). out, pal: RGBA words; idx: the source's w x h indices; res: pw x ph indices. */
#include <stdint.h>
#include <string.h>

/* port/clut32.h swz_nearest: colour weighted by the brighter alpha, alpha counted double */
static int distance(uint32_t c, uint32_t d)
{
    int ca = c >> 24, a = d >> 24, da = ca - a;
    int dr = (int)(c & 255) - (int)(d & 255), dg = (int)(c >> 8 & 255) - (int)(d >> 8 & 255), db = (int)(c >> 16 & 255) - (int)(d >> 16 & 255);
    return ((2 * dr * dr + 4 * dg * dg + db * db) * ((ca > a ? ca : a) + 8) >> 8) + 6 * da * da;
}

static int nearest(const uint32_t *pal, uint32_t c)
{
    int best = 0, least = 0x7fffffff;
    for (int i = 0; i < 256; i++) {
        if (pal[i] == c)
            return i;
        int d = distance(pal[i], c);
        if (d < least)
            least = d, best = i;
    }
    return best;
}

#ifdef __cplusplus
extern "C"
#endif
__declspec(dllexport) void p4_sprite_match(const uint32_t *out, const uint8_t *idx, int w, int h, int pw, int ph, const uint32_t *pal, uint8_t *res)
{
    enum { MEMO = 4096 };
    uint32_t colour[MEMO];
    int16_t entry[MEMO];
    memset(entry, -1, sizeof entry);
    for (int y = 0; y < ph; y++) {
        const uint8_t *row = idx + (y * 2 + 1) * h / (2 * ph) * w;
        for (int x = 0; x < pw; x++) {
            int centre = row[(x * 2 + 1) * w / (2 * pw)];
            uint32_t c = *out++;
            if (pal[centre] == c || !(c >> 24 | pal[centre] >> 24)) { /* flat areas keep their own index */
                *res++ = centre;
                continue;
            }
            unsigned k = c * 2654435761u >> 20;
            if (entry[k] < 0 || colour[k] != c)
                colour[k] = c, entry[k] = nearest(pal, c);
            *res++ = entry[k];
        }
    }
}
