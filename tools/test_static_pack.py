"""Integer geometry, shared-grid seams, simplification and the production GE packet validator."""
import ctypes as C
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

from psp_meshopt import Meshopt
from psp_static_pack import BATCH, HEADER, MESH, STEP, make_entry, source_bytes, key_for, write_pack
from psp_order import mesh_order, pair_list
from psp_strips import canon, mesh_triangles
import psp_skin_pack as skins
import psp_static_pack as pack

ROOT = Path(__file__).resolve().parents[1]


def geometry(points, meshes=None, lit=False):
    return dict(nverts=len(points), verts=b''.join(struct.pack('<3f', *p) for p in points),
                uv=b'', prelit=b'', normals=struct.pack('<3f', 0, 1, 0) * len(points) if lit else b'',
                meshes=meshes or [(0, 1, 2, 0, 2, 3)], strip=0, skin=None)


def decoded(blob, mi=0):
    h = HEADER.unpack_from(blob)
    vo, nv, io, count, co, nw, prim, vt = MESH.unpack_from(blob, HEADER.size + mi * MESH.size)
    offset = 8 + h[3] * 4 if h[0] == 0x32534750 else (9 if h[4] == 8 else 10) if h[3] else 6  # b532 v3 local layout
    fmt = '<3b' if h[4] == 8 else '<3h'
    q = [struct.unpack_from(fmt, blob, vo + i * h[5] + offset) for i in range(nv)]
    points = [tuple(h[8 + k] + p[k] * STEP for k in range(3)) for p in q]
    ix = list(struct.unpack_from(f'<{count}H', blob, io)) if io else list(range(count))
    return h, points, ix, prim


class StaticPackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.optimizer = Meshopt()
        cls.temp = tempfile.TemporaryDirectory()
        path = Path(cls.temp.name)
        code = path / 'check.c'
        code.write_text('''#include "static_pack.h"
__declspec(dllexport) int validate(const void *p,unsigned n){return p4_static_validate(p,n);}
__declspec(dllexport) void relocate(void *p,uint32_t a){p4_static_relocate(p,a);}
__declspec(dllexport) int accept(void *p,unsigned n,uint32_t h){return p4_static_accept(p,n,h);}
__declspec(dllexport) int skin_ok(const void *p,unsigned n){return p4_skin_validate(p,n);}
__declspec(dllexport) unsigned skin_stride(unsigned v){return p4_skin_stride(v);}
__declspec(dllexport) uint32_t skin_sum(const void *p,unsigned n){return p4_skin_sum(p,n);}
__declspec(dllexport) void hash(uint32_t *h,const void *p,unsigned n){p4_static_hash(h,p,n);}
__declspec(dllexport) int list_words(const void *h,const uint32_t *w,int n){return p4_static_list_words(h,w,n);}
__declspec(dllexport) int screen(const float *lo,const float *hi,const float m[4][4],float near,float area,int near_clip){
    return p4_static_screen(lo,hi,m,near,8,area,near_clip);
}
''')
        compiler = shutil.which('gcc')
        dll = path / 'check.dll'
        vcvars = Path(r'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat')
        if compiler:
            subprocess.run([compiler, '-std=c11', '-O2', '-shared', '-I' + str(ROOT / 'port'), str(code), '-o', str(dll)], check=True)
        elif vcvars.is_file():  # MSVC (cmd refuses a UNC working directory: run it from the temp folder)
            script = path / 'build.cmd'
            script.write_text(f'@echo off\ncall "{vcvars}" >nul\n'
                              f'cl /nologo /std:c11 /O2 /LD /I "{ROOT / "port"}" "{code}" '
                              f'/Fe:"{dll}" /Fo:"{path / "check.obj"}" >"{path / "cl.log"}"\n')
            if subprocess.run(['cmd', '/c', str(script)], cwd=path).returncode:
                raise RuntimeError((path / 'cl.log').read_text(errors='replace'))
        else:
            raise RuntimeError('Static packet checks require a host C compiler')
        cls.native = C.CDLL(str(dll))
        cls.native.validate.argtypes = [C.c_void_p, C.c_uint]
        cls.native.skin_ok.argtypes = [C.c_void_p, C.c_uint]
        cls.native.accept.argtypes = [C.c_void_p, C.c_uint, C.c_uint32]
        cls.native.skin_sum.argtypes = [C.c_void_p, C.c_uint]
        cls.native.skin_sum.restype = C.c_uint32
        cls.native.relocate.argtypes = [C.c_void_p, C.c_uint32]
        cls.native.hash.argtypes = [C.POINTER(C.c_uint32), C.c_void_p, C.c_uint]
        cls.native.list_words.argtypes = [C.c_void_p, C.POINTER(C.c_uint32), C.c_int]
        cls.native.screen.argtypes = [C.POINTER(C.c_float)] * 3 + [C.c_float] * 2 + [C.c_int]

    @classmethod
    def tearDownClass(cls):
        # Windows retains the loaded test DLL until process exit.
        import _ctypes
        _ctypes.FreeLibrary(cls.native._handle)
        cls.temp.cleanup()

    def entry(self, g, lit=0, error=0.125):
        blob, stats = make_entry(g, lit, self.optimizer, error)
        self.assertEqual(self.native.validate(blob, len(blob)), 1)
        return blob, stats

    def test_s8_s16_integer_formats_bounds_and_relocation(self):
        for size, bits in ((10, 8), (1000, 16)):
            for lit in (0, 1):
                g = geometry([(0,0,0), (size,0,0), (size,0,size), (0,0,size)], lit=bool(lit))
                blob, stats = self.entry(g, lit)
                h, points, _, _ = decoded(blob)
                self.assertEqual(h[4], bits)
                self.assertEqual((h[6] >> 7) & 3, 1 if bits == 8 else 2)
                self.assertEqual(h[6] & 3, 2)  # UV16, never float
                self.assertEqual((h[6] >> 5) & 3, lit)
                self.assertEqual((h[6] >> 2) & 7, 4)  # b532: 5650 colour
                self.assertEqual(h[5], {(1, 8): 12, (1, 16): 16, (0, 8): 10, (0, 16): 12}[(lit, bits)])
                for mi in range(h[2]):
                    vo, nv, io, count, co, nw, prim, vt = MESH.unpack_from(blob, HEADER.size + mi * MESH.size)
                    self.assertEqual((io, nv, nw, vt >> 11 & 3), (0, count, 11, 0))  # b532: never indexed
                self.assertEqual(set(points), set(struct.iter_unpack('<3f', g['verts'])))
                mutable = C.create_string_buffer(blob)
                self.native.relocate(mutable, 0x09fff000)
                vo,nv,io,count,co,nw,prim,vt = MESH.unpack_from(blob, HEADER.size)
                words = struct.unpack_from(f'<{nw}I', mutable.raw, co)
                address = lambda a,b: ((a & 0xf0000) << 8) | (b & 0xffffff)
                self.assertEqual(address(words[7], words[8]), 0x09fff000 + vo)
                self.assertEqual(address(words[4], words[5]), 0x09fff000 + co + (nw - 1) * 4)

    def test_shared_vertices_use_absolute_grid_across_different_centres_and_formats(self):
        shared = (0.125, 0, 0.125)  # ties previously rounded differently around odd/even origins
        points = [shared, (4.25,0,0.125), (4.25,0,4.125), (0.125,0,4.125)]
        a, _ = self.entry(geometry(points), error=0)
        b, _ = self.entry(geometry(points + [(1000,0,1000)], meshes=[(0,1,2,0,2,3)]), error=0)
        self.assertEqual(decoded(a)[0][4], 8)
        self.assertEqual(decoded(b)[0][4], 16)
        self.assertEqual(set(decoded(a)[1]), set(decoded(b)[1]))

    def test_simplification_preserves_borders_and_winding(self):
        n = 12
        points = [(x, 0, z) for z in range(n + 1) for x in range(n + 1)]
        triangles = []
        for z in range(n):
            for x in range(n):
                a = z * (n + 1) + x
                triangles += [a,a+1,a+n+2,a,a+n+2,a+n+1]
        g = geometry(points, [triangles], lit=True)
        g['uv'] = b''.join(struct.pack('<2f', x/n, z/n) for x,_,z in points)
        blob, stats = self.entry(g, 1)
        self.assertLess(stats['output_triangles'], stats['input_triangles'])
        self.assertLessEqual(stats['simplification_error'], 0.125)
        _, out, _, _ = decoded(blob)
        boundary = {p for p in points if p[0] in (0,n) or p[2] in (0,n)}
        self.assertTrue(boundary <= set(out))

    def test_wrong_commands_indices_and_truncation_are_rejected(self):
        blob, _ = self.entry(geometry([(0,0,0),(10,0,0),(10,0,10),(0,0,10)]))
        self.assertEqual(self.native.validate(blob, len(blob) - 1), 0)
        mesh = MESH.unpack_from(blob, HEADER.size)
        for offset, value in ((16,32), (mesh[4],0x0c000000), (mesh[4]+20,0x09000000), (HEADER.size,0xfffffff0)):
            bad = bytearray(blob)
            struct.pack_into('<I', bad, offset, value)
            self.assertEqual(self.native.validate(bytes(bad), len(bad)), 0)
        for i in range(0, len(blob), 4):
            self.assertEqual(self.native.validate(blob, i), 0)

    def test_recorded_list_words_only_state_and_own_template_calls(self):
        blob, _ = self.entry(geometry([(0,0,0),(10,0,0),(10,0,10),(0,0,10)]))
        buf = C.create_string_buffer(blob, len(blob))
        at = (C.addressof(buf) + MESH.unpack_from(blob, HEADER.size)[4]) & 0x0fffffff
        base, call = 0x10000000 | (at >> 8 & 0xf0000), 0x0a000000 | (at & 0xffffff)

        def ok(*words, data=buf):
            return self.native.list_words(data, (C.c_uint32 * len(words))(*words), len(words))

        self.assertEqual(ok(0xd4000001, base, call), 1)
        self.assertEqual(ok(), 0)
        self.assertEqual(ok(base, call, 0x01000000), -3)
        for bad in (0x01000000, 0x02000000, 0x08000000, 0x09000000, 0x0b000000, 0x0c000000, 0x0e000000, 0x0f000000,
                    0x3a000000, 0x3b000000, 0x3c000000, 0x3f000000):
            self.assertLess(ok(base, call, bad), 0, hex(bad))
        self.assertLess(ok(base, call + 4), 0)  # not a template start
        self.assertLess(ok(base ^ 0x10000, call), 0)  # another 16 MB page
        nested = bytearray(blob)  # a template that CALLs again would be a third GE return level
        struct.pack_into('<I', nested, MESH.unpack_from(blob, HEADER.size)[4], 0x0a000000)
        nbuf = C.create_string_buffer(bytes(nested), len(nested))
        nat = (C.addressof(nbuf) + MESH.unpack_from(blob, HEADER.size)[4]) & 0x0fffffff
        self.assertEqual(ok(0x10000000 | (nat >> 8 & 0xf0000), 0x0a000000 | (nat & 0xffffff), data=nbuf), -2)

    def test_hash_matches_runtime_and_writer_offsets(self):
        g = geometry([(0,0,0),(10,0,0),(10,0,10),(0,0,10)])
        source = source_bytes(g, 0)
        key = (C.c_uint32 * 2)(2166136261,5381)
        self.native.hash(key, source, len(source))
        self.assertEqual(tuple(key), key_for(source))
        blob, _ = self.entry(g)
        p = Path(self.temp.name) / 'pack.bin'
        write_pack(p, {7: {tuple(key): blob}, 3: {tuple(key): blob}, 5: {}})  # b530 v2: groups by file, empty left out
        data = p.read_bytes()
        self.assertEqual(struct.unpack_from('<4I', data), (0x54533450, 3, 2, 48))
        groups = [struct.unpack_from('<4I', data, 16 + i * 16) for i in range(2)]
        self.assertEqual([g[0] for g in groups], [3, 7])
        for h, offset, size, count in groups:
            self.assertEqual(count, 1)
            row = struct.unpack_from('<5I', data, offset)
            self.assertEqual(row[:2], tuple(key))
            self.assertEqual((row[2] % 16, row[3]), (0, len(blob)))
            self.assertEqual(data[offset + row[2]:offset + row[2] + row[3]], blob)
            self.assertLessEqual(row[2] + row[3], size)
        self.assertEqual(groups[1][1], groups[0][1] + groups[0][2])
        self.assertEqual(len(data), groups[1][1] + groups[1][2])

    def test_world_packets_preserve_order_and_validate_bounds(self):
        points = [(x, y, 10) for x in range(80) for y in (0, 1)]
        strip = tuple(range(len(points)))
        g = geometry(points, [strip], lit=True)
        g['strip'] = 1
        g['prelit'] = bytes((0, 0, 0, 127)) * len(points)
        blob, stats = make_entry(g, 1, None, world=True)
        self.assertEqual(self.native.validate(blob, len(blob)), 1)
        self.assertGreater(stats['batches'], 1)
        self.assertEqual(stats['input_triangles'], stats['output_triangles'])
        table, batches = struct.unpack_from('<2I', blob, 88)
        h = HEADER.unpack_from(blob)
        self.assertEqual((h[6] >> 2) & 7, 6)  # b538: translucent prelight -> 4444
        self.assertEqual(h[5], 16)  # lit s16: u16 UV, 16-bit colour, s8 normal, s16 position
        ids = {tuple(round(v / STEP) for v in p): i for i, p in enumerate(points)}
        draw, at = [], None
        for i in range(batches):
            *_, index, command = BATCH.unpack_from(blob, table + i * BATCH.size)
            if at is not None:  # b812: strip windows share 2 vertices; list runs back to back
                self.assertEqual(index, at - (2 * h[5] if command >> 16 & 7 == 4 else 0))
            count = command & 65535
            at = index + count * h[5]
            q = [struct.unpack_from('<3h', blob, index + k * h[5] + 10) for k in range(count)]
            pos = [ids[tuple(round(h[8 + a] / STEP) + c[a] for a in range(3))] for c in q]
            draw += mesh_triangles(pos, command >> 16 & 7 == 4)
            self.assertEqual(command >> 19, 2)  # b896: the longest edge, sqrt 2 rounded up
        self.assertEqual([canon(*t) for t in draw], [canon(*t) for t in mesh_triangles(strip, 1)])
        bad = bytearray(blob)
        struct.pack_into('<f', bad, table, 10000)
        self.assertEqual(self.native.validate(bytes(bad), len(bad)), 0)
        self.assertEqual(self.native.validate(blob, len(blob) - 1), 0)
        mutable = C.create_string_buffer(blob)
        self.native.relocate(mutable, 0x09ffff80)
        mesh = MESH.unpack_from(blob, HEADER.size)
        word = struct.unpack_from('<3I', mutable.raw, mesh[4])
        self.assertEqual(((word[1] & 0xf0000) << 8) | (word[2] & 0xffffff), 0x09ffff80 + mesh[0])
        self.assertEqual(mesh[7] >> 11 & 3, 0)  # never indexed
        words = struct.unpack_from(f'<{mesh[5]}I', blob, mesh[4])
        self.assertEqual(words[3], 0x04000000 | 4 << 16 | mesh[1])  # b812: the whole mesh one PRIM
        self.assertEqual(words[4], 0x0b000000)
        bad = bytearray(blob)  # a window starting on an odd vertex
        struct.pack_into('<I', bad, table + BATCH.size + 24, struct.unpack_from('<I', blob, table + BATCH.size + 24)[0] + h[5])
        self.assertEqual(self.native.validate(bytes(bad), len(bad)), 0)
        import psp_static_pack
        psp_static_pack.WORLD_WINDOWS = False
        try:
            old, _ = make_entry(g, 1, None, world=True)
        finally:
            psp_static_pack.WORLD_WINDOWS = True
        self.assertEqual(self.native.validate(old, len(old)), 1)  # the b538 layout still validates

    def test_world_runs_have_boxes_of_what_shows_and_compact_groups(self):
        """b896: two far rows of tiles, the strip hopping between them: boxes without the joins, the longest edge, --regroup"""
        points, strips = [], []
        for i in range(24):
            x, z = i // 2, 4000 * (i & 1)
            points += [(x, 0, z), (x, 0, z + 1), (x + 1, 0, z), (x + 1, 0, z + 1)]
            strips.append([4 * i, 4 * i + 1, 4 * i + 2, 4 * i + 3])
        order = tuple(pack.join(strips))
        g = geometry(points, [order])
        g['strip'] = 1
        want = sorted(canon(*(points[v] for v in t)) for t in mesh_triangles(order, 1))
        crossing = {}
        for regroup in (False, True):
            blob, _ = make_entry(g, 0, None, world=True, regroup=[set() if regroup else None])
            self.assertEqual(self.native.validate(blob, len(blob)), 1)
            h = HEADER.unpack_from(blob)
            table, batches = struct.unpack_from('<2I', blob, 88)
            got, wide = [], 0
            for i in range(batches):
                *box, index, command = BATCH.unpack_from(blob, table + i * BATCH.size)
                n = command & 65535
                q = [struct.unpack_from('<3h', blob, index + k * h[5] + h[5] - 6) for k in range(n)]
                p = [tuple(round(h[8 + a] + c[a] * h[11] / 32768) for a in range(3)) for c in q]
                t = [x for x in mesh_triangles(list(range(n)), 1) if len({p[v] for v in x}) == 3]
                got += [canon(*(p[v] for v in x)) for x in t]
                used = [p[v] for x in t for v in x]
                self.assertEqual([round(v) for v in box], [min(a) for a in zip(*used)] + [max(a) for a in zip(*used)])
                self.assertEqual(command >> 19, 2)
                wide += box[5] - box[2] > 100
            self.assertEqual(sorted(got), want)
            crossing[regroup] = wide
            bad = bytearray(blob)  # a triangle that shows, outside its box
            struct.pack_into('<f', bad, table, struct.unpack_from('<f', blob, table)[0] + 0.75)
            self.assertEqual(self.native.validate(bytes(bad), len(bad)), 0)
        self.assertGreater(crossing[False], 0)
        self.assertEqual(crossing[True], 0)

    def test_sprite_match_is_the_nearest_palette_entry(self):
        """tools/sprite_match.c against the plain search (port/clut32.h swz_nearest's distance)"""
        import ctypes, random
        from psp_meshopt import load
        rnd = random.Random(1)
        w, h, pw, ph = 64, 28, 48, 17
        colour = lambda: rnd.choice((0, 0, 90, 128, 255)) << 24 | rnd.getrandbits(24)
        pal = [colour() for _ in range(256)]
        pal[200] = pal[7]  # the first of two equal entries is taken
        idx = bytes(rnd.randrange(256) for _ in range(w * h))
        out = [rnd.choice((pal[rnd.randrange(256)], pal[7], colour(), rnd.getrandbits(24))) for _ in range(pw * ph)]

        def distance(p, c):
            (r, g, b, a), (r2, g2, b2, a2) = ((v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24) for v in (p, c))
            return ((2 * (r - r2) ** 2 + 4 * (g - g2) ** 2 + (b - b2) ** 2) * (max(a, a2) + 8) >> 8) + 6 * (a - a2) ** 2
        want = []
        for at, c in enumerate(out):
            x, y = at % pw, at // pw
            centre = idx[(y * 2 + 1) * h // (2 * ph) * w + (x * 2 + 1) * w // (2 * pw)]
            keep = pal[centre] == c or not (c >> 24 or pal[centre] >> 24)
            want.append(centre if keep else pal.index(c) if c in pal else min(range(256), key=lambda i: distance(pal[i], c)))
        got = ctypes.create_string_buffer(pw * ph)
        load().p4_sprite_match(struct.pack(f'<{pw * ph}I', *out), idx, w, h, pw, ph, struct.pack('<256I', *pal), got)
        self.assertEqual(list(got.raw), want)

    def test_only_what_shows_through_keeps_its_order(self):
        """b898, psp_order.py: which triangles need their order by the states of the mesh's bucket, and --regroup keeps it"""
        def pairs(kind, second, alpha, flags=0):
            points = [(0, 0, 0), (0, 0, 9), (9, 0, 0)] + second  # faces up, y 0
            g = dict(geometry(points, [(0, 1, 2, 3, 4, 5)]), prelit=bytes((9, 9, 9, alpha)) * 6, flags=flags, mesh_materials=[0])
            return pair_list(mesh_order(g, 0, [(None, None, kind)], {})[1])
        above, beside = [(0, 5, 0), (0, 5, 9), (9, 5, 0)], [(9, 0, 9), (9, 0, 0), (0, 0, 9)]
        on, back = [(1, 0, 1), (1, 0, 3), (3, 0, 1)], [(0, -5, 0), (9, -5, 0), (0, -5, 9)]
        need = [(0, 1)]
        for kind in (0, 1, 5, 6, 8):  # depth write: only what is seen through; 2, 7, 9: none, so always; 3, 4: add, subtract
            self.assertEqual((pairs(kind, above, 100), pairs(kind, above, 255)), (need, []))
        for kind in (2, 7, 9):
            self.assertEqual((pairs(kind, above, 100), pairs(kind, above, 255)), (need, need))
        for kind in (3, 4):
            self.assertEqual((pairs(kind, above, 100), pairs(kind, on, 100)), ([], []))
        self.assertEqual(pairs(0, beside, 100), [])  # neighbours in a plane
        self.assertEqual(pairs(0, on, 255), need)  # one on the other: the depth test cannot tell
        self.assertEqual(pairs(0, back, 100), [])  # back to back: no eye sees both faces
        self.assertEqual(pairs(0, back, 100, 0x24), need)  # drawn with both faces

        # a texture: left half clear, a strip of 128 in it, right half solid; repeated past its edge
        image = C.create_string_buffer(bytes(255 if x > 31 else 128 if x < 8 else 0 for _ in range(64) for x in range(64)), 64 * 64)
        for u0, u1, state in ((.6, .9, 1), (.3, .4, 0), (.4, .6, 5), (.02, .08, 3), (1.6, 1.9, 1), (-.4, -.1, 1), (-9, 9, 3)):
            g = dict(geometry([(0, 0, 0), (0, 0, 9), (9, 0, 0)], [(0, 1, 2)]), uv=struct.pack('<6f', u0, .2, u1, .2, u0, .8), prelit=b'', flags=0, mesh_materials=[0])
            self.assertEqual(mesh_order(g, 0, [(None, 'T', 0)], {'t': [(image, 64, 64)]})[0], bytes([state]), (u0, u1))
            self.assertEqual(mesh_order(g, 0, [(None, 'T', 0)], {})[0], bytes([3]))  # not in the file: nothing is known

        rows = [(x, y, 0) for x in range(40) for y in (0, 1)]
        faces = [(2 * a, 2 * a + 1, 2 * a + 2) for a in (7 * i % 39 for i in range(39))]
        chain = {(i, j) for j in range(39) for i in range(j)}
        for want in (set(), {(3, 1 + 7 * k) for k in range(1, 5)}, chain):
            groups, fixed = pack.compact_groups(faces, rows, 8, want)
            self.assertEqual(sorted(t for g in groups for t in g), sorted(faces))
            strip, _ = pack.cluster_strip(groups, fixed)
            self.assertTrue(pack.keeps_order(faces, strip, want))
        self.assertFalse(pack.keeps_order(faces, pack.cluster_strip(*pack.compact_groups(faces, rows, 8))[0], chain))

    def test_short_edges_stay_inside_the_band(self):
        """b897 (port/static_world.h sw_reach): any camera, FOV and skewed model scale; triangles right at the limit L K = 7 W"""
        import numpy as np
        from guard_compare import LIMIT, scale_k
        rng = np.random.default_rng(1)
        worst = 0
        for _ in range(300):
            turn, model = (np.linalg.qr(rng.normal(size=(3, 3)))[0] for _ in range(2))
            sx = rng.uniform(0.5, 6)
            m = np.zeros((4, 4))
            m[:3, :3] = model * rng.uniform(0.1, 10, 3) @ turn
            m[3, :3] = rng.uniform(-500, 500, 3)
            m = m @ np.array([[sx, 0, 0, 0], [0, sx * rng.uniform(1, 2), 0, 0], [0, 0, 1, 1], [0, 0, 0, 0]])
            depth = rng.uniform(5, 500)
            clip = np.c_[rng.uniform(-1, 1, (400, 2)), np.zeros((400, 1)), np.ones((400, 1))] * depth * rng.uniform(1, 3, (400, 1))
            seen = np.linalg.solve(m[:3, [0, 1, 3]].T, (clip[:, [0, 1, 3]] - m[3, [0, 1, 3]]).T).T  # a visible point each
            step = rng.normal(size=(400, 3))
            step *= LIMIT * depth / scale_k(m) / np.linalg.norm(step, axis=1)[:, None]
            q = np.c_[seen + step, np.ones(400)] @ m
            q = q[q[:, 3] >= depth]  # the whole run lies at least this deep
            worst = max(worst, (abs(q[:, :2]) / q[:, 3:]).max(initial=0))
        self.assertLessEqual(worst, 8 + 1e-6)
        self.assertGreater(worst, 7)  # the limit is no larger than it has to be

    def test_world_screen_distinguishes_edge_and_guard_crossings(self):
        p = (C.c_float * 16)(1,0,0,0, 0,1,0,0, 0,0,1,1, 0,0,0,0)
        v = C.c_float * 3
        for lo, hi, verdict in (
            ((-1, -1, 10), (1, 1, 20), 1),
            ((-1, -1, 10), (20, 1, 20), 2),
            ((-1, -1, 10), (100, 1, 11), 3),
            ((-1, -1, -2), (1, 1, 20), 3),
            ((-1, -1, -3), (1, 1, -2), 0),
            ((50, -1, 10), (100, 1, 20), 0),
        ):
            self.assertEqual(self.native.screen(v(*lo), v(*hi), p, 1, 0, 1), verdict)
        self.assertEqual(self.native.screen(v(-1, -1, 10), v(100, 1, 11), p, 1, 64, 1), 2)
        self.assertEqual(self.native.screen(v(-1, -1, 10), v(100, 100, 11), p, 1, 64, 1), 3)
        self.assertEqual(self.native.screen(v(-1, -1, -2), v(100, 100, 11), p, 1, 64, 1), 2)
        # ICO near rule: a box reaching behind the near plane stays a whole call unless it passes the guard window
        self.assertEqual(self.native.screen(v(-1, -1, -2), v(1, 1, 20), p, 1, 0, 0), 1)
        self.assertEqual(self.native.screen(v(-1, -1, -3), v(1, 1, -2), p, 1, 0, 0), 0)
        self.assertEqual(self.native.screen(v(-1, -1, -2), v(100, 1, 11), p, 1, 0, 0), 3)

    def test_world_tessellates_only_selected_interior_edges_within_budget(self):
        points = [(x * 10, y * 10, 0) for x in range(8) for y in (0, 1)]
        g = geometry(points, [tuple(range(len(points)))])
        g['strip'] = 1
        blob, stats = make_entry(g, 0, None, world=True, split=(0,), budget=2)
        self.assertEqual(self.native.validate(blob, len(blob)), 1)
        self.assertEqual(stats['output_triangles'] - stats['input_triangles'], 2)
        self.assertEqual(HEADER.unpack_from(blob)[1], len(points))

    def skin(self):
        """two batches of a packed, lit skin as psp_skin_build writes it: a list with two weights and a strip with one"""
        def batch(mesh, palette, groups):
            head = bytearray(140)
            struct.pack_into('<8I', head, 0, mesh, len(palette), groups[0][0], 6, 6, 0, 0, 0)
            head[32:32 + len(palette)] = bytes(palette)
            head[40:56], head[64:112] = b'\xcc' * 16, b'\xcc' * 48  # pointers of the machine that built it
            struct.pack_into('<I', head, 128, len(groups))
            return bytes(head[:140]) + b''.join(struct.pack('<7I', vt, n, prim, 1, 0xffffffff, 0xcccccccc, 0xcccccccc) +
                                                bytes(i * 7 & 255 for i in range(n * skins.stride(vt))) for vt, n, prim in groups)
        base = 2 | 1 << 5 | 2 << 7 | 1 << 9
        body = batch(0, [0, 2], [(base | 1 << 14, 6, 3), (base, 5, 4)]) + batch(1, [1], [(base, 4, 4)])
        raw = struct.pack('<8I8II4f', 0, 0, 0, 0, 2, 3, 1, 0, *[7] + [0] * 7, 1, 0, 0, 0, 1) + struct.pack('<21f', *range(21)) + body + b'SEND'
        return raw, skins.skin_packet(raw, 11, 2, True)

    def test_skin_packets_keep_the_built_bytes_and_are_validated(self):
        from psp_skin_build import decode
        raw, blob = self.skin()
        self.assertTrue(self.native.skin_ok(blob, len(blob)))
        self.assertEqual(self.native.skin_sum(blob, len(blob)), skins.skin_sum(blob))
        built = decode(raw)
        h = skins.SKIN_HEADER.unpack_from(blob)
        self.assertEqual(blob[h[10]:h[10] + 84], built['bounds'])
        base = 0x09000000
        buf = C.create_string_buffer(blob, len(blob) + 16)
        self.assertTrue(self.native.accept(buf, len(blob), skins.skin_sum(blob)))
        for bad in range(0, len(blob), 4):  # any changed word is seen, also where the validator cannot know better
            broken = bytearray(blob)
            broken[bad] ^= 1
            self.assertFalse(self.native.accept(C.create_string_buffer(bytes(broken), len(blob)), len(blob), skins.skin_sum(blob)), bad)
        at = h[13]
        for b, batch in enumerate(built['batches']):
            grp, = struct.unpack_from('<I', blob, h[12] + b * 140 + 136)
            for group in batch['groups']:
                vt, n, prim, _, _, v, idx = struct.unpack_from('<7I', blob, at)
                self.assertEqual((vt, n, prim, idx, v & 15), (group['vtype'], group['count'], group['prim'], 0, 0))
                self.assertEqual(blob[v:v + len(group['v'])], group['v'])
                at += 28
        self.assertEqual(at, h[13] + h[9] * 28)

    def test_skin_packets_out_of_range_are_rejected(self):
        _, blob = self.skin()
        h = skins.SKIN_HEADER.unpack_from(blob)
        def refused(at, value, fmt='<I'):
            broken = bytearray(blob)
            struct.pack_into(fmt, broken, at, value)
            self.assertFalse(self.native.skin_ok(bytes(broken), len(blob)), (at, value))
        for field, value in ((1, 2), (2, 16), (3, 0), (4, 0), (4, 1), (5, 0), (5, 2), (6, 0), (7, 0), (8, 3), (9, 2), (9, 4), (11, len(blob)), (13, 2)):
            refused(field * 4, value)
        for at, value in ((4, 9), (4, 1), (40, 16), (64, 1), (128, 0), (128, 64), (136, h[13] + 28)):
            refused(h[12] + at, value)
        refused(h[12] + 32, 3, 'B')  # a bone that is not there
        for at, value in ((0, 0), (4, 7), (4, 60000), (8, 5), (20, 8), (20, len(blob)), (24, 4)):
            refused(h[13] + at, value)
        self.assertFalse(self.native.skin_ok(blob, len(blob) - 16))

    def test_skin_vertex_sizes(self):
        for vt in range(1 << 17):
            size = self.native.skin_stride(vt)
            if size:
                self.assertEqual(size, skins.stride(vt))

    def test_skins_are_added_to_a_pack(self):
        _, blob = self.skin()
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            square = geometry([(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)])
            key, (entry, _) = key_for(source_bytes(square, 0)), self.entry(square)
            write_pack(d / 'a.bin', {5: {key: entry}})
            groups = skins.read_pack(d / 'a.bin')
            self.assertEqual(groups, {5: {key: entry}})
            groups[5][1234, skins.SKIN_ROW] = blob
            groups[9] = {(8, skins.SKIN_ROW): blob}
            write_pack(d / 'b.bin', groups)
            self.assertEqual(skins.read_pack(d / 'b.bin'), {5: {key: entry}, 9: {}})  # added again: the old ones are left out
            data = (d / 'b.bin').read_bytes()
            for i in range(2):
                _, at, _, rows = struct.unpack_from('<4I', data, 16 + i * 16)
                for k in range(rows):
                    _, _, offset, size, total = struct.unpack_from('<5I', data, at + k * 20)
                    packet = C.create_string_buffer(data[at + offset:at + offset + size], size)
                    self.assertTrue(self.native.accept(packet, size, total))

    def test_cut_strips_draw_the_same_triangles(self):
        import random
        rng, cut = random.Random(5), skins.Restrip()
        def drawn(d, size, prim):
            vertices, tris = skins.group_triangles(d, size, prim)
            return sorted(canon(*(vertices[i] for i in t)) for t in tris)
        shorter = 0
        for case in range(200):
            w, h = rng.randint(1, 9), rng.randint(1, 9)
            tris = [t for y in range(h) for x in range(w) for a in [y * (w + 1) + x] for t in ((a, a + 1, a + w + 1), (a + 1, a + w + 2, a + w + 1))]
            tris = [rng.choice((t, t[::-1])) if case & 1 else t for t in tris if rng.random() < .8] or [(0, 1, 2)]
            tris += rng.sample(tris, len(tris) // 8) + [(3, 3, 4)]  # drawn twice; draws nothing
            d = b''.join(struct.pack('<IH', i * 77, i) for t in tris for i in t)
            out, prim = cut(d, 6, 3)
            self.assertLessEqual(len(out), len(d))
            self.assertEqual(drawn(out, 6, prim), drawn(d, 6, 3))
            again, prim2 = cut(out, 6, prim)  # a strip as input
            self.assertEqual(drawn(again, 6, prim2), drawn(d, 6, 3))
            shorter += len(out) < len(d)
        self.assertGreater(shorter, 150)

    def test_only_free_meshes_are_cut_again(self):
        raw, blob = self.skin()
        h = skins.SKIN_HEADER.unpack_from(blob)
        def half(d, size, prim):
            return d[:3 * size], 3
        for free in ([True, False], [False, True], [False, False]):
            new = skins.skin_packet(raw, 11, 2, True, half, free)
            self.assertTrue(self.native.skin_ok(new, len(new)))
            groups = [struct.unpack_from('<3I', new, skins.SKIN_HEADER.unpack_from(new)[13] + i * 28)[1:] for i in range(3)]
            self.assertEqual(groups, [(3, 3), (3, 3)] * free[0] + [(6, 3), (5, 4)] * (not free[0]) + [(3, 3) if free[1] else (4, 4)])
            self.assertEqual(new[h[10]:h[13]], blob[h[10]:h[13]])
        tag = lambda n: (0xff000000, None, n)
        g = dict(offset=0, size=0, prelit=bytes([0, 0, 0, 255] * 3 + [0, 0, 0, 90]), mesh_materials=[0, 1, 0, 2, 0], meshes=[[0, 1, 2], [0, 1, 2], [1, 2, 3], [0, 1, 2], [0, 1, 2]])
        keep, skins.material_list = skins.material_list, lambda *_: [tag(0), tag(3), tag(1)]
        try:
            self.assertEqual(skins.restrip_meshes(b'', g, [True, True, True, True, False]), [True, False, False, True, False])
        finally:
            skins.material_list = keep

    def test_unsafe_inputs_have_no_float_fallback(self):
        for points in ([(0,0,0),(.01,0,0),(.01,0,.01),(0,0,.01)],
                       [(0,0,0),(100000,0,0),(100000,0,100000),(0,0,100000)]):
            with self.assertRaises(ValueError):
                make_entry(geometry(points), 0, self.optimizer)


if __name__ == '__main__':
    unittest.main()
