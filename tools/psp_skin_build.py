#!/usr/bin/env python
"""The PSP's own skin builder (port/skin.h skin_geometry) as a host library: the baseline of the offline skins.

The functions are cut out of port/skin.h and port/mesh.h and compiled as they stand, so the baseline follows the port.
Replaced: the cache, disk and clock calls, and qsort by newlib's (equal strip edges keep the order the PSP gives them).
build() returns the bytes port/skin_disk.h writes for the same model, with the pointer fields 0.
"""
import ctypes as C, hashlib, os, re, shutil, subprocess, struct, sys
from pathlib import Path

from psp_strips import weights_in_memory

ROOT = Path(__file__).resolve().parents[1]
OUT = Path(os.environ.get('P4_SKIN_HOST', ROOT / 'build/skin_host'))

SHIM = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _MSC_VER
#define EXPORT __declspec(dllexport)
#define __attribute__(x)
#define inline __inline
#else
#define EXPORT __attribute__((visibility("default")))
#endif
#define P4_HOT
enum { GU_TRIANGLES = 3, GU_TRIANGLE_STRIP = 4, GU_TEXTURE_16BIT = 2, GU_TEXTURE_32BITF = 3, GU_COLOR_5650 = 4 << 2, GU_COLOR_4444 = 6 << 2,
    GU_COLOR_8888 = 7 << 2, GU_COLOR_BITS = 7 << 2, GU_NORMAL_8BIT = 1 << 5, GU_VERTEX_16BIT = 2 << 7, GU_VERTEX_32BITF = 3 << 7,
    GU_WEIGHT_8BIT = 1 << 9, GU_INDEX_16BIT = 2 << 11, GU_INDEX_BITS = 3 << 11, GU_WEIGHTS_BITS = 7 << 14, GU_TRANSFORM_3D = 0 };
#define GU_WEIGHTS(n) ((((n) - 1) & 7) << 14)
enum { MESH_TRISTRIP = 1, MESH_PRIM_MASK = 0xf, MAX_GUARDED = 32 * 1024, SKIN_GEOMETRIES = 1, SKIN_PALETTE = 8, WS_MIN = 8, BL_MAX_BONES = 256 };
enum { CW_NO_SLOT, CW_TOO_BIG, CW_SCRATCH, CW_BUILD_FAILED };
typedef unsigned AliasWord;
typedef struct { int opaque; } Raster;
static int raster_opaque(const Raster *r) { return !r || r->opaque; }
#define memalign(a, n) malloc(n)
#define sceKernelDcacheWritebackRange(p, n) ((void)0)
#define sceKernelGetSystemTimeLow() 0u
#define p4_log(...) ((void)0)
#define qsort newlib_qsort
static void qs_swap(char *a, char *b, size_t n) { while (n--) { char t = *a; *a++ = *b; *b++ = t; } }
typedef int (*QsCmp)(const void *, const void *);
static char *qs_med3(char *a, char *b, char *c, QsCmp f)
{
    return f(a, b) < 0 ? (f(b, c) < 0 ? b : f(a, c) < 0 ? c : a) : (f(b, c) > 0 ? b : f(a, c) < 0 ? a : c);
}
static void newlib_qsort(void *base, size_t n, size_t es, QsCmp f)
{
    char *a = base, *pa, *pb, *pc, *pd, *pl, *pm, *pn;
    int r, swaps;
    size_t d, k;
loop:
    swaps = 0;
    if (n < 7) {
        for (pm = a + es; pm < a + n * es; pm += es)
            for (pl = pm; pl > a && f(pl - es, pl) > 0; pl -= es)
                qs_swap(pl, pl - es, es);
        return;
    }
    pm = a + n / 2 * es;
    if (n > 7) {
        pl = a, pn = a + (n - 1) * es;
        if (n > 40) {
            d = n / 8 * es;
            pl = qs_med3(pl, pl + d, pl + 2 * d, f), pm = qs_med3(pm - d, pm, pm + d, f), pn = qs_med3(pn - 2 * d, pn - d, pn, f);
        }
        pm = qs_med3(pl, pm, pn, f);
    }
    qs_swap(a, pm, es);
    pa = pb = a + es, pc = pd = a + (n - 1) * es;
    for (;;) {
        while (pb <= pc && (r = f(pb, a)) <= 0) {
            if (!r) swaps = 1, qs_swap(pa, pb, es), pa += es;
            pb += es;
        }
        while (pb <= pc && (r = f(pc, a)) >= 0) {
            if (!r) swaps = 1, qs_swap(pc, pd, es), pd -= es;
            pc -= es;
        }
        if (pb > pc) break;
        qs_swap(pb, pc, es), swaps = 1, pb += es, pc -= es;
    }
    if (!swaps) {
        for (pm = a + es; pm < a + n * es; pm += es)
            for (pl = pm; pl > a && f(pl - es, pl) > 0; pl -= es)
                qs_swap(pl, pl - es, es);
        return;
    }
    pn = a + n * es;
    k = pa - a < pb - pa ? pa - a : pb - pa;
    qs_swap(a, pb - k, k);
    k = (size_t)(pd - pc) < pn - pd - es ? (size_t)(pd - pc) : pn - pd - es;
    qs_swap(pb, pn - k, k);
    if ((k = pb - pa) > es) newlib_qsort(a, k / es, es, f);
    if ((k = pd - pc) > es) { a = pn - k, n = k / es; goto loop; }
}
@TYPES@
typedef struct { unsigned key; int tri; } StripEdge;
static SkinGeometry *skin_cache;
static unsigned *mesh_stamp, mesh_generation, cache_frame = 1, stripify_us, wsplit_us, strip_us, pack_us, strip_failed;
static unsigned short *mesh_remap;
static int mesh_scratch(int n) { (void)n; return 1; }
static const unsigned char *vertex_bone_map;
static int p4_alpha_x2, p4_skin_pack = 1, p4_skin_palette = 8, p4_skin_wsplit = 2, p4_skin_nocolour = 1, p4_skin_flat = 1, p4_skin_drop_original = 1,
    p4_skin_sticky = 1, p4_skin_nostrip, p4_skin_regroup = 1, skin_why_now, skin_bones_now, hierarchy_nodes_seen;
static unsigned skin_ge_bytes, skin_dropped_bytes, skin_regrouped, skin_free_waits, skin_ge_builds, skin_far_builds, skin_far_us, skin_build_us, skin_build_max_us,
    skin_build_max_v, skin_build_failed, skin_build_retries, ws_batches, ws_groups, ws_bytes, ws_before, ws_after, ws_nocol, ws_flat, pack_hits, pack_prims, pack_refused,
    pack_misses, strip_checks, strip_check_diffs, strip_batches, strip_list_idx, strip_idx, sd_src_idx, sd_src_tri, sd_whole_idx, sd_weld_idx, sd_tri;
#define p4_strip_why 0
#define p4_strip_check 0
#define p4_batch_stats 0
#define p4_skin_census 0
#define p4_wsplit3_census 0
#define wsplit3_census(...) ((void)0)
#define batch_regroup(...) ((void)0)
#define pipe_texture_wait() ((void)0)
#define skin_fetch_wait(g) 0
typedef void P4SkinHeader; /* b883 skin_pack.h: no pack here */
static int p4_skin_static;
#define skin_pack_header(g, nbones, lit, nrm, slot) 0
#define skin_pack_entry(e, h, slot) ((void)0)
#define skin_pack_touch(slot) ((void)0)
#define skin_disk_usable() 0
#define skin_disk_key(...) ((void)disk_key[0])
#define skin_disk_read(...) 0
#define skin_disk_write(...) ((void)0)
#define skin_far_map(...) ((unsigned char *)0) /* GCC 14 refuses an int here */
#define sk_free(p) ((void)0)
#define pack_entry(l, n) ((const unsigned short *)0)
#define sp_join(e, s, c) 0
#define sp_same(...) 0
@CODE@
#undef qsort
typedef struct { unsigned char *p; int n, cap; } Buf;
static void put(Buf *b, const void *p, int n)
{
    if (b->n + n > b->cap) b->p = realloc(b->p, b->cap = (b->n + n) * 2 + 4096);
    if (n) memcpy(b->p + b->n, p, n);
    b->n += n;
}
EXPORT void skin_host_set(int regroup, int nostrip, int sticky) { p4_skin_regroup = regroup, p4_skin_nostrip = nostrip, p4_skin_sticky = sticky; }
EXPORT void skin_host_free(void *p) { free(p); }
EXPORT unsigned char *skin_host_build(int nv, const float *verts, const float *normals, const float *uv, const unsigned *prelit, const unsigned char *bi,
    const float *weights, int maxw, int nbones, const float *s2b, int strip, int nmesh, const int *counts, const unsigned short *idx, const int *opaque, int *size)
{
    MorphTarget mt = { 0 };
    Geometry g = { 0 };
    Skin skin = { 0 };
    Material *mat = calloc(nmesh, sizeof *mat);
    MeshHeader *mh = calloc(1, sizeof *mh + nmesh * sizeof(Mesh));
    Mesh *mesh = (Mesh *)(mh + 1);
    mt.verts = (V3 *)verts, mt.normals = (V3 *)normals;
    g.numVertices = nv, g.numTexCoordSets = uv != 0, g.preLit = (unsigned *)prelit, g.texCoords[0] = (float (*)[2])uv, g.mesh = mh, g.morphTarget = &mt;
    mh->flags = strip, mh->numMeshes = (unsigned short)nmesh;
    for (int m = 0, at = 0; m < nmesh; at += counts[m++])
        mat[m].colour = opaque[m] ? 0xffffffffu : 0x7fffffffu, mesh[m].indices = (unsigned short *)idx + at, mesh[m].numIndices = counts[m], mesh[m].material = mat + m;
    skin.numBones = hierarchy_nodes_seen = nbones, skin.skinToBone = (Matrix *)s2b, skin.maxWeights = maxw;
    skin.indices = (unsigned char (*)[4])bi, skin.weights = (float (*)[4])weights;
    mesh_stamp = calloc(nv + 1, 4), mesh_remap = calloc(nv + 1, 2), mesh_generation = 0;
    skin_cache = calloc(1, sizeof *skin_cache), cache_frame += 4;
    SkinGeometry *e = skin_geometry(&g, &skin, nbones, normals != 0, normals != 0);
    Buf b = { 0 };
    if (e) {
        unsigned head[21] = { 0x4b533450, 2, 0, 0, e->batches, e->nradius, e->packed, e->bytes };
        memcpy(head + 8, e->used, 32), head[16] = e->box != 0, memcpy(head + 17, e->pack, 16);
        put(&b, head, sizeof head), put(&b, e->radius, e->nradius * 4);
        if (e->box) put(&b, e->box, e->nradius * 24);
        for (int i = 0; i < e->batches; i++) {
            const SkinBatch *k = e->batch + i;
            unsigned w[35] = { k->mesh, k->bones, k->vtype, k->indices, k->vertices, k->wreal, k->rigid, k->strip_count };
            memcpy(w + 8, k->palette, 8), w[14] = k->alpha[0], w[15] = k->alpha[1], memcpy(w + 28, k->uvs, 16), w[32] = k->ngroups, w[33] = k->wslotv;
            put(&b, w, sizeof w);
            for (int j = 0; j < k->ngroups; j++) {
                const SkinGroup *q = k->grp + j;
                unsigned x[7] = { q->vtype, q->count, q->prim, q->nocol, q->colour };
                int c = ((q->vtype & GU_WEIGHTS_BITS) >> 14) + 1, colour = q->nocol ? 0 : (q->vtype & GU_COLOR_BITS) == GU_COLOR_8888 ? 1 : 2;
                put(&b, x, sizeof x), put(&b, q->v, q->count * skin_layout_c(c, e->nrm, e->packed, colour).stride);
            }
        }
        unsigned end = 0x444e4553;
        put(&b, &end, 4);
        skin_free(e);
    }
    free(mat), free(mh), free(mesh_stamp), free(mesh_remap), free(skin_cache), skin_cache = 0;
    *size = b.n;
    return b.p;
}
'''
TYPES_RW = ['typedef struct { float x, y, z; } V3;', 'typedef struct { V3 right;', 'typedef struct { void *parentGeom;', 'typedef struct { void *texture; unsigned colour;',
            'typedef struct { unsigned short *indices; int numIndices;', 'typedef struct { unsigned flags; unsigned short numMeshes,']
FUNCS = ['transform', 'skin_layout_c', 'skin_layout', 'clamp_round', 'vertex_bones_raw', 'vertex_bones', 'skin_free', 'strip_edge_cmp', 'strip_key', 'strip_canon',
         'strip_ull_cmp', 'strip_heap_push', 'strip_heap_pop', 'strip_take', 'skin_stripify_body', 'skin_stripify', 'weld_cmp', 'skin_wsplit', 'skin_batch',
         'skin_mesh_regroup', 'skin_geometry']


def function(s, name):
    m = next(m for m in re.finditer(r'^(?:P4_HOT )?static [^\n;{]*\b%s\([^;{]*?\)\s*(?:/\*[^\n]*\*/)?\s*\{' % re.escape(name), s, re.M))
    at, depth = m.end(), 1
    for t in re.finditer(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', s[at:], re.S):
        depth += (t[0] == '{') - (t[0] == '}')
        if not depth:
            return s[m.start():at + t.end()] + '\n'
    raise ValueError(name)


def line(s, start):
    at = s.index(start)
    return s[at:s.index('\n', at)] + '\n'


def source():
    read = lambda n: (ROOT / 'port' / n).read_text(encoding='utf-8')
    skin, mesh, rw = read('skin.h'), read('mesh.h'), read('rwsky.c')
    at = rw.index('typedef struct {\n    unsigned object[2], flags;')
    types = ''.join(line(rw, t) for t in TYPES_RW) + rw[at:rw.index('} Geometry;', at)] + '} Geometry;\n'
    types += skin[skin.index('typedef struct {\n    int numBones, numBoneIds;'):skin.index('} Skin;') + 7] + '\n' + line(mesh, 'typedef struct { unsigned h[2], start, words')
    types += ''.join(line(skin, 'typedef struct { ' + t) for t in ('int vtype, count, prim', 'int mesh, bones, vtype', 'const Geometry *g; const V3 *verts', 'int uv, colour, normal', 'int *t, n, cap; } StripHeap'))
    code = 'static const V3 *weld_verts;\nstatic int vertex_bones(const Skin *skin, int nbones, int i, unsigned char bone[4], float weight[4]);\nstatic V3 rotate(const V3 *v, const Matrix *m);\n'
    code += ''.join(function(mesh, f) for f in ('double_colour', 'normal_s8', 'hash_words', 'hash_sample')) + function(skin, 'rotate') + ''.join(function(skin, f) for f in FUNCS[:-1])
    code += (function(skin, 'skin_sample') if ' skin_sample(' in skin else '') + function(skin, FUNCS[-1])
    return SHIM.replace('@TYPES@', types).replace('@CODE@', code)


def library():
    return compiled('skin', source())


def compiled(name, text):
    """C source as a host library; compiled again only when the source changes"""
    tag = hashlib.sha1(text.encode()).hexdigest()[:12]
    dll = OUT / f'{name}_{tag}.{"dll" if os.name == "nt" else "so"}'
    if dll.exists():
        return dll
    OUT.mkdir(parents=True, exist_ok=True)
    c = OUT / f'{name}_host.c'
    c.write_text(text, encoding='utf-8')
    gcc = shutil.which('gcc') or shutil.which('clang')
    if gcc:
        subprocess.run([gcc, '-std=gnu11', '-O2', '-w', '-ffp-contract=off', '-shared', '-static' if os.name == 'nt' else '-fPIC', str(c), '-o', str(dll), '-lm'], check=True)
        return dll
    where = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)')) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    vs = subprocess.run([str(where), '-products', '*', '-latest', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'],
                        capture_output=True, text=True).stdout.strip() if where.exists() else ''
    if not vs:
        raise RuntimeError('needs a host C compiler: gcc, clang or Visual Studio')
    bat = OUT / 'cl.bat'
    bat.write_text(f'@call "{vs}\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul\r\n@cd /d "{OUT}"\r\n@cl /nologo /std:c11 /O2 /w /fp:strict /LD {c.name} /Fe:{dll.name}\r\n')
    r = subprocess.run(['cmd', '/c', str(bat)], capture_output=True, text=True)
    if not dll.exists():
        raise RuntimeError(r.stdout[-6000:] + r.stderr[-2000:])
    return dll


class Builder:
    def __init__(self):
        self.lib = C.CDLL(str(library()))
        self.lib.skin_host_build.restype = C.c_void_p
        self.lib.skin_host_free.argtypes = [C.c_void_p]
        self.set()

    def set(self, regroup=1, nostrip=0, sticky=1):
        self.lib.skin_host_set(regroup, nostrip, sticky)

    def build(self, g, opaque, nbones=0, lit=True):
        """g: psp_strips.parse_geometry's; opaque: one flag a mesh (material and texture let its triangles be regrouped)"""
        s, m = g['skin'], [list(x) for x in g['meshes']]
        flat = [i for x in m for i in x]
        size, B = C.c_int(), C.c_char_p
        mats = b''.join(s['matrices'][k * 64:k * 64 + 64] for k in range(s['bones']))
        p = self.lib.skin_host_build(g['nverts'], B(g['verts']), B(g['normals']) if lit and g['normals'] else None, B(g['uv']) if g['uv'] else None,
                                     B(g['prelit']) if g['prelit'] else None, B(s['indices']), B(weights_in_memory(s, g['nverts'])), s['maxw'], nbones or s['bones'], B(mats), g['strip'], len(m),
                                     (C.c_int * len(m))(*map(len, m)), (C.c_ushort * max(len(flat), 1))(*flat), (C.c_int * len(m))(*map(int, opaque)), C.byref(size))
        if not p:
            return b''
        out = C.string_at(p, size.value)
        self.lib.skin_host_free(p)
        return out


BATCH = struct.Struct('<8I8s4I2I12I4f3I')
assert BATCH.size == 140


def decode(d):
    """a prepared skin (skin_disk.h's file) as header, radius/box bytes and batches with their groups"""
    h = struct.unpack_from('<8I8II4f', d)
    at = 84 + h[5] * (28 if h[16] else 4)
    out = dict(key=h[2:4], nbones=h[5], packed=h[6], bytes=h[7], used=h[8:16], pack=h[17:21], bounds=d[84:at], batches=[])
    for _ in range(h[4]):
        w = BATCH.unpack_from(d, at)
        at += 140
        b = dict(mesh=w[0], bones=w[1], vtype=w[2], indices=w[3], vertices=w[4], palette=w[8][:w[1]], alpha=w[13:15], uvs=w[27:31], wslotv=w[32], groups=[])
        for _ in range(w[31]):
            vt, n, prim, nocol, colour, _, _ = struct.unpack_from('<7I', d, at)
            at += 28
            c, k = (vt >> 14 & 7) + 1, vt >> 2 & 7
            nrm, packed = vt >> 5 & 3, (vt >> 7 & 3) == 2
            stride = (c + 1 & ~1) + 4 + (0 if nocol else 2 if k != 7 else 4) + (4 if nrm else 0) + 6 if packed else (c + 3 & ~3) + 8 + (0 if nocol else 4) + (4 if nrm else 0) + 12
            if packed:
                if not nocol and k == 7:
                    stride = (((c + 1 & ~1) + 4 + 3 & ~3) + 4 + (4 if nrm else 0) + 6 + 3) & ~3
                stride = stride + 1 & ~1
            b['groups'].append(dict(vtype=vt, count=n, prim=prim, nocol=nocol, colour=colour, weights=c, stride=stride, v=d[at:at + n * stride]))
            at += n * stride
        out['batches'].append(b)
    if d[at:] != b'SEND':
        raise ValueError(f'ends at {at} of {len(d)}')
    return out


if __name__ == '__main__':
    print(library())
