/* One joined triangle strip from a triangle list, offline (psp_skin_pack.py): greedy strips that start at the triangle with
   the fewest unused neighbours and may turn at the price of one repeated index (a swap), joined end to end by zero-area
   triangles; the shortest of `trials` runs, the first without random ties. Every triangle keeps its winding. */
#include <stdlib.h>
#include <string.h>
#ifdef _MSC_VER
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

typedef struct { unsigned key; int tri; } Edge;
static unsigned rng_state;
static unsigned rng(void)
{
    rng_state ^= rng_state << 13, rng_state ^= rng_state >> 17, rng_state ^= rng_state << 5;
    return rng_state;
}
static int edge_cmp(const void *a, const void *b)
{
    const Edge *x = a, *y = b;
    return x->key != y->key ? (x->key < y->key ? -1 : 1) : x->tri - y->tri;
}
static unsigned edge_key(int a, int b) { return a < b ? (unsigned)a << 16 | b : (unsigned)b << 16 | a; }
static int edge_find(const Edge *e, int n, unsigned key) /* the first edge not below key */
{
    int a = 0, b = n;
    while (a < b) {
        int m = (a + b) / 2;
        if (e[m].key < key) a = m + 1; else b = m;
    }
    return a;
}
static int wound(const int *c, int x, int y, int z)
{
    return (c[0] == x && c[1] == y && c[2] == z) || (c[1] == x && c[2] == y && c[0] == z) || (c[2] == x && c[0] == y && c[1] == z);
}

typedef struct { int n; const int *tri; Edge *edge; int *lo, *hi, *degree; char *used; } Mesh;
static void take(Mesh *m, int t)
{
    m->used[t] = 1;
    for (int k = t * 3; k < t * 3 + 3; k++)
        for (int e = m->lo[k]; e < m->hi[k]; e++)
            m->degree[m->edge[e].tri]--;
}
static int start_triangle(const Mesh *m, int random)
{
    int s = -1, fewest = 1 << 30, ties = 0;
    for (int t = 0; t < m->n; t++) {
        if (m->used[t]) continue;
        if (m->degree[t] < fewest) fewest = m->degree[t], s = t, ties = 1;
        else if (m->degree[t] == fewest && random && rng() % ++ties == 0) s = t;
    }
    return s;
}
/* one strip into s; returns its length */
static int strip_from(Mesh *m, int t, int *s, int random, int swap_cost)
{
    int corner = 0, least = 1 << 30, len = 0;
    for (int k = 0; k < 3; k++) /* the corner whose last edge leads on to the least connected triangle */
        for (int e = m->lo[t * 3 + (k + 1) % 3]; e < m->hi[t * 3 + (k + 1) % 3]; e++) {
            int u = m->edge[e].tri;
            if (m->used[u] || u == t) continue;
            int v = m->degree[u] * 2 + (random ? rng() & 1 : 0);
            if (v < least) least = v, corner = k;
        }
    take(m, t);
    for (int k = 0; k < 3; k++)
        s[len++] = m->tri[t * 3 + (corner + k) % 3];
    for (;;) {
        int next = -1, vertex = 0, turned = 0, best = 1 << 30;
        for (int swap = 0; swap < 2; swap++) { /* over the last edge or, with one more index, the one before it */
            int p = s[len - 2 - swap], q = s[len - 1], odd = (len + swap) & 1;
            if (p == q || (swap && p == s[len - 2])) continue;
            unsigned key = edge_key(p, q);
            for (int e = edge_find(m->edge, m->n * 3, key); e < m->n * 3 && m->edge[e].key == key; e++) {
                int u = m->edge[e].tri;
                if (m->used[u]) continue;
                const int *c = m->tri + u * 3;
                int x = c[0] != p && c[0] != q ? c[0] : c[1] != p && c[1] != q ? c[1] : c[2];
                if (!(odd ? wound(c, q, p, x) : wound(c, p, q, x))) continue;
                int v = m->degree[u] * 4 + swap * swap_cost + (random ? rng() & 3 : 0);
                if (v < best) best = v, next = u, vertex = x, turned = swap;
            }
        }
        if (next < 0) return len;
        if (turned) {
            int q = s[len - 1];
            s[len - 1] = s[len - 3], s[len++] = q;
        }
        s[len++] = vertex;
        take(m, next);
    }
}
/* the strips (strip i: s[at[i]] to s[at[i + 1]]) as one, each time the one, either way round, that costs least after the last
   index; given up at `limit`. Returns the length */
static int join(const int *s, const int *at, int strips, char *done, int random, int limit, int *out)
{
    int n = 0;
    memset(done, 0, strips);
    for (int d = 0; d < strips && n < limit; d++) {
        int pick = -1, turned = 0, best = 1 << 30, ties = 1;
        for (int i = 0; i < strips; i++)
            for (int back = 0; back < 2 && !done[i]; back++) {
                int first = back ? s[at[i + 1] - 1] : s[at[i]], odd = back && (at[i + 1] - at[i] & 1);
                int cost = (n && out[n - 1] != first ? 2 : 0) + ((n & 1) != odd);
                if (cost < best) best = cost, pick = i, turned = back, ties = 1;
                else if (cost == best && random && rng() % ++ties == 0) pick = i, turned = back;
            }
        int a = at[pick], len = at[pick + 1] - a, first = turned ? s[a + len - 1] : s[a], odd = turned && (len & 1);
        if (n && out[n - 1] != first)
            out[n] = out[n - 1], out[n + 1] = first, n += 2;
        if ((n & 1) != odd)
            out[n++] = first;
        for (int k = 0; k < len; k++)
            out[n++] = turned ? s[a + len - 1 - k] : s[a + k];
        done[pick] = 1;
    }
    return n;
}
/* tri: n * 3 indices below 65536, no triangle with two equal ones; out: room for 8n + 8. The strip's length; 0: no memory */
EXPORT int skin_strip(int n, const int *tri, int trials, unsigned seed, int *out)
{
    static const int swap_costs[3] = { 64, 6, 3 };
    int cap = 8 * n + 8, best = 1 << 30;
    Mesh m = { n, tri, malloc(n * 3 * sizeof(Edge)), malloc(n * 12), malloc(n * 12), malloc(n * 4), malloc(n) };
    int *degree = calloc(n, 4), *s = malloc(cap * 4), *at = malloc((n + 1) * 4), *joined = malloc(cap * 4);
    char *done = malloc(n);
    if (m.edge && m.lo && m.hi && m.degree && m.used && degree && s && at && joined && done) {
        rng_state = seed | 1;
        for (int k = 0; k < n * 3; k++)
            m.edge[k] = (Edge){ edge_key(tri[k], tri[k % 3 == 2 ? k - 2 : k + 1]), k / 3 };
        qsort(m.edge, n * 3, sizeof(Edge), edge_cmp);
        for (int k = 0; k < n * 3; k++) {
            unsigned key = edge_key(tri[k], tri[k % 3 == 2 ? k - 2 : k + 1]);
            int e = m.lo[k] = edge_find(m.edge, n * 3, key);
            for (; e < n * 3 && m.edge[e].key == key; e++)
                degree[k / 3] += m.edge[e].tri != k / 3;
            m.hi[k] = e;
        }
        for (int r = 0; r < trials; r++) {
            int strips = 0, len = 0;
            memset(m.used, 0, n), memcpy(m.degree, degree, n * 4);
            for (int t; (t = start_triangle(&m, r)) >= 0;)
                at[strips++] = len, len += strip_from(&m, t, s + len, r, swap_costs[r % 3]);
            at[strips] = len;
            len = join(s, at, strips, done, r, best, joined);
            if (len < best)
                best = len, memcpy(out, joined, len * 4);
        }
    }
    free(m.edge), free(m.lo), free(m.hi), free(m.degree), free(m.used), free(degree), free(s), free(at), free(joined), free(done);
    return best == 1 << 30 ? 0 : best;
}
