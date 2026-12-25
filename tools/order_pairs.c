/* The search of psp_order.py: which triangles of a mesh have to keep their drawing order (the rules are described there).
   Rides in p4meshopt.dll (psp_meshopt.py). */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef __cplusplus
#define API extern "C" __declspec(dllexport)
#else
#define API __declspec(dllexport)
#endif

/* A PS2 texture's alpha, 0-255 as the port makes it (GS alpha x 2). palette: its entries' alphas for depth 4 and 8.
   port/swizzle.h swizzle8, swizzle4 say where a pixel is in the file; a texture too small to be swizzled is read as it lies */
API void p4_alpha_image(const uint8_t *t, int bytes, int w, int h, int depth, const uint8_t *palette, uint8_t *out)
{
    int n = w * h, linear = 0;
    for (int pass = 0; pass < (depth <= 8 ? 2 : 1); pass++)
        for (int k = 0; k < n; k++) {
            int a, x = k % w, y = k / w;
            if (depth == 32)
                a = t[k * 4 + 3];
            else if (depth == 16)
                a = t[k * 2 + 1] & 0x80;
            else {
                int column = (depth == 8 ? (x & ~15) >> 1 : ((x & ~31) >> 1) + (x >> 1 & 8)) + ((x + ((y + 2) >> 2 & 1) * 4) & 7);
                int row = ((y & ~15) >> 1) + ((((y & 12) >> 1) + (y & 1)) & 7);
                int at = linear ? k : (row * (w / 2) + column) * 4 + (y >> 1 & 1) + (x >> 2 & 2);
                if (!pass) {
                    if (at >= bytes * 8 / depth) {
                        linear = 1;
                        break;
                    }
                    continue;
                }
                int i = depth == 8 ? t[at] : t[at >> 1] >> (at & 1) * 4 & 15;
                a = palette[depth == 8 ? (i & 0xe7) | (i & 8) << 1 | (i & 16) >> 1 : i];
            }
            out[k] = a * 2 > 255 ? 255 : a * 2;
        }
}

/* how many of an image's marked texels lie in [x0, x1) x [y0, y1), the image repeated. s: sums over (w + 1) x (h + 1) */
static int64_t upto(const int *s, int w, int h, int64_t x, int64_t y)
{
    int64_t qx = x / w, qy = y / h;
    int rx = x % w, ry = y % h, row = w + 1;
    return qx * qy * s[h * row + w] + qx * s[ry * row + w] + qy * s[h * row + rx] + s[ry * row + rx];
}
static int64_t within(const int *s, int w, int h, const int64_t *a, const int64_t *b)
{
    return upto(s, w, h, b[0], b[1]) - upto(s, w, h, b[0], a[1]) - upto(s, w, h, a[0], b[1]) + upto(s, w, h, a[0], a[1]);
}

/* over the texels each triangle's UV box reads, one more on each side for the filter: some under 254, some strictly between
   0 and 254, the largest */
static void texel_alpha(const float *uv, const int *tri, int n, const uint8_t *image, int w, int h, uint8_t *under, uint8_t *between, int *top)
{
    int row = w + 1, most = 0, *clear = (int *)calloc((size_t)2 * row * (h + 1), sizeof *clear), *full = clear + row * (h + 1);
    for (int y = 0; y < h; y++)
        for (int x = 0, c = 0, f = 0; x < w; x++) {
            int v = image[y * w + x];
            c += v == 0, f += v >= 254, most = v > most ? v : most;
            clear[(y + 1) * row + x + 1] = clear[y * row + x + 1] + c, full[(y + 1) * row + x + 1] = full[y * row + x + 1] + f;
        }
    for (int i = 0; i < n; i++) {
        int64_t a[2], b[2], area = 1;
        for (int k = 0; k < 2; k++) {
            int size = k ? h : w;
            double lo = 0, hi = 0;
            for (int c = 0; c < 3; c++) {
                double v = uv[tri[i * 3 + c] * 2 + k];
                v = v > -1e9 && v < 1e9 ? v * size : 0; /* not a number */
                lo = !c || v < lo ? v : lo, hi = !c || v > hi ? v : hi;
            }
            a[k] = (int64_t)floor(lo - 1);
            int64_t span = (int64_t)ceil(hi + 1) - a[k];
            span = span < size ? span : size;
            a[k] = span == size ? 0 : (a[k] % size + size) % size;
            b[k] = a[k] + span, area *= span;
        }
        int64_t c = within(clear, w, h, a, b), f = within(full, w, h, a, b);
        int t = f > 0 ? 255 : c == area ? 0 : most;
        under[i] |= f < area, between[i] |= c + f < area;
        top[i] = t > top[i] ? t : top[i];
    }
    free(clear);
}

typedef struct { double p[3][3], n[3], off, lo[3], hi[3]; } Face;
static double dot(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
/* t's corners from f's plane */
static void planes(const Face *f, const Face *t, double *lo, double *hi)
{
    for (int c = 0; c < 3; c++) {
        double d = dot(f->n, t->p[c]) - f->off;
        *lo = !c || d < *lo ? d : *lo, *hi = !c || d > *hi ? d : *hi;
    }
}
/* do two triangles of one plane overlap in it */
static int lie_on(const Face *a, const Face *b)
{
    double x = fabs(a->n[0]), y = fabs(a->n[1]), z = fabs(a->n[2]);
    int drop = x >= y && x >= z ? 0 : y >= z ? 1 : 2, u = drop == 0, v = drop == 2 ? 1 : 2;
    const Face *both[2] = { a, b };
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < 3; k++) {
            const double *p = both[t]->p[k], *q = both[t]->p[(k + 1) % 3];
            double su = q[u] - p[u], sv = q[v] - p[v], len = hypot(su, sv), lo[2], hi[2];
            len = len > 1e-9 ? len : 1e-9;
            for (int s = 0; s < 2; s++)
                for (int c = 0; c < 3; c++) {
                    double d = both[s]->p[c][u] * (-sv / len) + both[s]->p[c][v] * (su / len);
                    lo[s] = !c || d < lo[s] ? d : lo[s], hi[s] = !c || d > hi[s] ? d : hi[s];
                }
            if (hi[0] <= lo[1] + 0.01 || hi[1] <= lo[0] + 0.01)
                return 0;
        }
    return 1;
}

enum { VISIBLE = 1, SOFT = 2, RIM = 4 };
static const double PLANE = 0.5; /* units: nearer to a plane than this is in it (the pack's positions round by up to 1/8) */
/* tri: n x 3 vertex numbers. uv, prelit: 0 when the mesh has none. alpha: the material's, 0-1. images (w, h in size): the texture's;
   nimages -1: it is not in the file, nothing is known. blend: 0 when the sums are the same in any order. state (n): VISIBLE, SOFT
   (see-through), RIM (only the rim of a cut-out is). Returns how many (i, j), i < j, into *pairs (p4_order_free), -1 without memory */
API int p4_ordered_pairs(const float *verts, const float *uv, const uint8_t *prelit, const int *tri, int n, double alpha, const uint8_t *const *images,
                         const int *size, int nimages, int blend, int reference, int zwrite, int culled, uint8_t *state, int **pairs)
{
    int count = 0, room = 0, *top = (int *)calloc(n + 1, sizeof *top);
    uint8_t *flag = (uint8_t *)calloc(n + 1, 4), *under = flag, *between = flag + n, *low = flag + n * 2, *high = flag + n * 3;
    Face *face = (Face *)malloc((n + 1) * sizeof *face);
    *pairs = 0;
    if (!top || !flag || !face)
        count = -1;
    for (int k = 0; k < nimages && !count; k++)
        texel_alpha(uv, tri, n, images[k], size[k * 2], size[k * 2 + 1], under, between, top);
    for (int i = 0; i < n && !count; i++) {
        double least = 1e9, most = 0;
        for (int c = 0; c < 3; c++) {
            double a = (prelit ? prelit[tri[i * 3 + c] * 4 + 3] : 255) * alpha;
            least = a < least ? a : least, most = a > most ? a : most;
        }
        if (nimages <= 0)
            top[i] = 255, under[i] = between[i] = nimages < 0;
        most = top[i] * most / 255;
        int visible = most >= 1, soft = visible && (between[i] || least < 254 || top[i] < 254), rim = visible && !soft && under[i];
        state[i] = visible * VISIBLE | soft * SOFT | rim * RIM;
        low[i] = soft || (rim && reference < 254); /* pixels under the reference */
        high[i] = most >= reference;
        Face *f = face + i;
        double a[3], b[3];
        for (int k = 0; k < 3; k++) {
            for (int c = 0; c < 3; c++) {
                double v = f->p[c][k] = verts[tri[i * 3 + c] * 3 + k];
                f->lo[k] = !c || v < f->lo[k] ? v : f->lo[k], f->hi[k] = !c || v > f->hi[k] ? v : f->hi[k];
            }
            a[k] = f->p[1][k] - f->p[0][k], b[k] = f->p[2][k] - f->p[0][k];
        }
        f->n[0] = a[1] * b[2] - a[2] * b[1], f->n[1] = a[2] * b[0] - a[0] * b[2], f->n[2] = a[0] * b[1] - a[1] * b[0];
        double len = sqrt(dot(f->n, f->n));
        for (int k = 0; k < 3; k++)
            f->n[k] /= len > 0 ? len : 1;
        f->off = dot(f->n, f->p[0]);
    }
    for (int i = 0; i < n && blend && count >= 0; i++)
        for (int j = i + 1; j < n; j++) {
            int vi = state[i] & VISIBLE, vj = state[j] & VISIBLE, over, below; /* i over j matters, j over i */
            if (!zwrite)
                over = below = vi && vj;
            else if (reference < 254) /* one with see-through pixels over the reference against any other; two with pixels under it */
                over = (low[i] && high[j]) || (low[i] && low[j]), below = (high[i] && low[j]) || (low[i] && low[j]);
            else
                over = below = low[i] && low[j];
            const Face *f = face + i, *g = face + j;
            double il, ih, jl, jh;
            int need = 0;
            if (over || below) { /* seen one through the other */
                planes(f, g, &il, &ih), planes(g, f, &jl, &jh);
                if (culled)
                    need = (over && il < -PLANE && jh > PLANE) || (below && jl < -PLANE && ih > PLANE);
                else
                    need = !(il > -PLANE && ih < PLANE && jl > -PLANE && jh < PLANE);
            }
            if (!need && (zwrite ? (high[i] || low[i]) && (high[j] || low[j]) : vi && vj)) { /* on one another in a plane */
                double turn = dot(f->n, g->n);
                if ((culled ? turn : fabs(turn)) > 0.9 && fabs(dot(f->n, g->p[0]) - f->off) < PLANE) {
                    need = 1;
                    for (int k = 0; k < 3; k++)
                        need &= f->lo[k] < g->hi[k] + 1e-3 && f->hi[k] > g->lo[k] - 1e-3;
                    if (need)
                        planes(f, g, &il, &ih), planes(g, f, &jl, &jh);
                    need = need && il > -PLANE && ih < PLANE && jl > -PLANE && jh < PLANE && lie_on(f, g);
                }
            }
            if (!need)
                continue;
            if (count == room) {
                int *more = (int *)realloc(*pairs, (size_t)(room = room * 2 + 256) * 2 * sizeof **pairs);
                if (!more) {
                    count = -1;
                    break;
                }
                *pairs = more;
            }
            (*pairs)[count * 2] = i, (*pairs)[count * 2 + 1] = j, count++;
        }
    free(top), free(flag), free(face);
    if (count < 0)
        free(*pairs), *pairs = 0;
    return count;
}
API void p4_order_free(int *pairs) { free(pairs); }
