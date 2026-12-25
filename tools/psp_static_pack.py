"""Player ISO -> compact static geometry and relocatable GE templates (private game data).

All positions use one model-space quarter-unit lattice, regardless of s8/s16.
Metadata/matrices are floats; vertex streams contain only integers.

b532 P4ST v3: local entries without index buffers and with 5650 colour (the GE's scattered index reads cost Heaven
+10 ms of GE time a frame on a PSP, docs/static_pack_ge.md); world packets unchanged.
b530 P4ST v2: entries grouped by the disc file they come from, so the PSP reads a file's whole group in one go when
the game opens that file (port/files.c ADXF_Open) and keeps it while it is drawn (port/static_pack_runtime.h).
  header   magic, version 3, group count, group table size (u32)
  groups   sorted (path hash as port/files.c, file offset, bytes, entry count), 16 bytes each
  a group  sorted P4StaticIndex rows (key, check, offset in the group, bytes, hash), padded to 16, then the entries,
           each at a 16-byte offset in the group. A geometry several files hold is in each of their groups.
"""
import argparse
from collections import Counter, defaultdict
import functools
import hashlib
import itertools
import json
import math
import multiprocessing
import os
from pathlib import Path
import struct
import time

from psp_disc import ISO, DIST, path_hash
from psp_strips import chunks, iso_files, geometries, arrange, join, mesh_triangles, same_triangles, fnv1a, Stripper
from psp_meshopt import Meshopt
from psp_order import geometry_order, pair_list, pair_union, texture_alphas
from psp_skin_pack import SKIN_MAGIC, skin_sum

MAGIC = 0x31534750
WORLD_MAGIC = 0x32534750
HEADER = struct.Struct('<8I16f')  # 96 bytes; final two floats reserved
MESH = struct.Struct('<8I')
BATCH = struct.Struct('<6f2I')
STEP = 0.25
MAX_ENTRY = 1 << 20
MAX_ADDED_TRIANGLES = 1024


def source_bytes(g, lit):
    data = bytearray(struct.pack('<7I', g['nverts'], len(g['meshes']), g['strip'], lit,
                                 bool(g['uv']), bool(g['prelit']), bool(lit)))
    data += g['verts'] + g['uv'] + g['prelit']
    if lit:
        data += g['normals']
    for mesh in g['meshes']:
        data += struct.pack('<I', len(mesh)) + struct.pack(f'<{len(mesh)}H', *mesh)
    return bytes(data)


def key_for(data):
    check = 5381
    for b in data:
        check = ((check * 33) ^ b) & 0xffffffff
    return fnv1a(data), check


def align(blob):
    blob += bytes(-len(blob) % 16)
    return len(blob)


def world_batches(triangles, positions):
    """Partition runs at spatial discontinuities while keeping alpha/depth order."""
    centres = [tuple(sum(positions[i][k] for i in t) for k in range(3)) for t in triangles]
    first = 0
    while len(triangles) - first > 64:
        last = min(first + 64, len(triangles) - 32)
        split = max(range(first + 32, last + 1),
                    key=lambda i: math.dist(centres[i - 1], centres[i]))
        yield triangles[first:split]
        first = split
    yield triangles[first:]


def ordered_strip(triangles):
    runs = []
    start = 0
    while start < len(triangles):
        best = []
        first = triangles[start]
        for rotation in range(3):
            strip = list(first[rotation:] + first[:rotation])
            for i, t in enumerate(triangles[start + 1:], 1):
                a, b = strip[-2:]
                if i & 1:
                    a, b = b, a
                if a not in t or t[(t.index(a) + 1) % 3] != b:
                    break
                strip.append(t[(t.index(a) + 2) % 3])
            if len(strip) > len(best):
                best = strip
        runs.append(best)
        start += len(best) - 2
    strip = join(runs)
    if len(strip) < len(triangles) * 3:
        return 4, strip
    return 3, [v for t in triangles for v in t]


def split_surface(mesh, positions, uv, normals, colours, budget, shared_edges):
    """Bisect paired interior edges on a surface identified in the guard census."""
    edges = defaultdict(list)
    for ti, tri in enumerate(mesh):
        for k in range(3):
            a, b = tri[k], tri[(k + 1) % 3]
            key = tuple(sorted((positions[a], positions[b])))
            edges[key].append((ti, a, b, tri[(k + 2) % 3]))
    candidates = sorted(((math.dist(*edge), uses) for edge, uses in edges.items()
                         if len(uses) == 2 and edge not in shared_edges and
                         uses[0][1:3] == uses[1][1:3][::-1]), reverse=True)
    splits = {}
    for _, (left, right) in candidates:
        if len(splits) + 2 > min(len(mesh) // 5, budget) or len(positions) == 65535:
            break
        if any(t[0] in splits for t in (left, right)):
            continue
        mid = len(positions)
        a, b = left[1:3]
        for stream in (positions, uv, normals):
            stream.append(tuple((x + y) * 0.5 for x, y in zip(stream[a], stream[b])))
        colours.append(tuple((x + y + 1) // 2 for x, y in zip(colours[a], colours[b])))
        for ti, a, b, c in (left, right):
            splits[ti] = [(a, mid, c), (mid, b, c)]
    return [piece for ti, triangle in enumerate(mesh) for piece in splits.get(ti, (triangle,))]


def materials(data, geometry):
    start = geometry['offset']
    end = start + geometry['size']
    for kind, offset, length, _ in chunks(data, start, end):
        if kind != 8:
            continue
        children = iter(chunks(data, offset, offset + length))
        kind, offset, length, _ = next(children, (0, 0, 0, 0))
        if kind != 1 or length < 4 or length % 4:
            return []
        refs = struct.unpack_from(f'<{length // 4}i', data, offset)
        if refs[0] != len(refs) - 1:
            return []
        names = []
        for kind, offset, length, _ in children:
            if kind != 7:
                continue
            name = ''
            for kind, offset, length, _ in chunks(data, offset, offset + length):
                if kind == 6:
                    name = next((data[o:o+n].split(b'\0', 1)[0].decode('ascii', 'replace').lower()
                                 for t, o, n, _ in chunks(data, offset, offset + length) if t == 2), '')
                    break
            names.append(name)
        slots = []
        new = iter(names)
        for i in refs[1:]:
            slots.append(next(new, '') if i < 0 else slots[i] if i < len(slots) else '')
        return [slots[i] if i < len(slots) else '' for i in geometry['mesh_materials']]
    return []


# Built as world packets (P4ST_WORLD, runs of 8) by default: every field and battle arena. The arenas alone were the
# default from b557; the all-field pack was held back by b808's standing cost (Junes, Heaven 30 -> 20 FPS), which the b812
# windows and b813 alpha bounds removed (docs/world_packets_corridor_b808.md). --world-path replaces the list,
# --battle-world-only is the old default, --no-battle-world builds none.
FIELD_WORLD = ('FIELD/PACK/',)
BATTLE_WORLD = ('F222_', 'F240_', 'F241_', 'F242_', 'F243_', 'F244_', 'F245_', 'F246_', 'F247_')
WORLD_RUN = 8  # --run: triangles a world batch (b538: 8 best on the PSP, the default since b553)


def write_world(blob, meshes, packed, points, base_type, strips=None, regroup=()):
    """b538 P4ST_WORLD v3: each mesh's triangles in their own order, cut into runs of WORLD_RUN; a run is a strip or a
    list of plain vertices (no index buffer), the runs of a mesh back to back so the GE's VADDR runs on from one PRIM
    to the next. Per run a batch row (model-space box, the run's vertex offset, its PRIM). Per mesh one prepared list:
    VTYPE, BASE/VADDR at the mesh's first vertex, every run's PRIM, RET (drawn whole when the atomic is inside the guard
    band); otherwise the PSP walks the rows (port/static_world.h): runs inside go out as merged PRIM ranges, runs
    crossing are cut on the CPU in place, runs outside are skipped. Order is kept exactly."""
    stride = len(packed[0])
    table = len(blob)
    if WORLD_WINDOWS:
        return write_world_windows(blob, meshes, packed, points, base_type, stride, table, strips or [None] * len(meshes), regroup)
    runs = [[mesh[i:i + WORLD_RUN] for i in range(0, len(mesh), WORLD_RUN)] for mesh in meshes]
    blob += bytes(sum(map(len, runs)) * BATCH.size)
    first = vertices = words = 0
    for mi, group in enumerate(runs):
        vertex = align(blob)
        prims = []
        for triangles in group:
            prim, order = ordered_strip(triangles)
            bounds = list(zip(*(points[i] for i in order)))
            off = len(blob)
            blob += b''.join(packed[v] for v in order)
            command = prim << 16 | len(order)
            BATCH.pack_into(blob, table + first * BATCH.size, *map(min, bounds), *map(max, bounds), off, command)
            prims.append(0x04000000 | command)
            first += 1
        count = (len(blob) - vertex) // stride
        co = align(blob)
        commands = [0x12000000 | base_type, 0x10000000, 0x01000000 | vertex, *prims, 0x0b000000]
        blob += struct.pack(f'<{len(commands)}I', *commands)
        MESH.pack_into(blob, HEADER.size + mi * MESH.size, vertex, count, 0, count, co, len(commands), first - len(group), base_type)
        vertices += count
        words += len(commands)
    struct.pack_into('<2I', blob, 88, table, first)
    return dict(vertices=vertices, indices=0, batches=first, ge_words=words)


WORLD_WINDOWS = True  # b812: --no-windows writes the b538 layout (a strip a run, a PRIM a run in the mesh list)
WINDOW_POSITIONS = 120  # strip positions a window at most (P4ST_BATCH_TRIANGLES * 3 - 2 = 190 in port/static_world.h)


def strip_windows(order):
    """b812: (first position, vertex count) of each window of a mesh strip: WORLD_RUN real triangles (an index
    repeated: a join's zero-area triangle, not counted), ending on an odd position so the next starts even (its
    triangles keep their winding when it is drawn alone or cut on the CPU). Windows share their 2 edge vertices."""
    n = len(order) - 2
    out, s = [], 0
    while s < n:
        e, real = s, 0
        while e < n:
            a, b, c = order[e:e + 3]
            real += a != b and b != c and a != c
            if real == WORLD_RUN or e - s + 1 >= WINDOW_POSITIONS - 1:
                break
            e += 1
        e = min(e, n - 1)
        if not e & 1 and e < n - 1:
            e += 1
        out.append((s, e - s + 3))
        s = e + 1
    return out


def cluster_strip(groups, fixed=()):
    """b896: each group stripped, all joined in one strip: (order, windows as strip_windows), a window a group. fixed: the
    groups (their numbers) that are drawn in the order given"""
    order, windows, start = [], [], 0
    for number, group in enumerate(groups):
        prim, strip = ordered_strip(group) if number in fixed else (4, join(arrange(Stripper(group, None).run())))
        if prim != 4:
            strip = join([list(t) for t in group])
        if order:
            end = len(order) - 3 | 1  # the last triangle's position, or the join's first zero-area one after it: odd
            if order[-1] != strip[0]:
                order += [order[-1], strip[0]]
            if len(order) & 1:
                order.append(strip[0])
            windows.append((start, end - start + 3))
            start = end + 1
        order += strip
    windows.append((start, len(order) - start))
    return order, windows


def morton_order(centres):
    lo = [min(c[k] for c in centres) for k in range(3)]
    ext = max(max(c[k] for c in centres) - lo[k] for k in range(3)) or 1
    keys = []
    for c in centres:
        q = [min(1023, int((c[k] - lo[k]) / ext * 1023)) for k in range(3)]
        keys.append(sum((q[k] >> bit & 1) << (bit * 3 + k) for bit in range(10) for k in range(3)))
    return sorted(range(len(centres)), key=keys.__getitem__)


def compact_groups(triangles, positions, size, pairs=()):
    """b896: the triangles in groups of at most size with small boxes: from a seed in Morton order, the neighbour that grows
    the box least, one that shares the edge's vertices (the strip goes on) before one that only lies there. pairs (b898,
    psp_order.py mesh_order): [(i, j)], j waits until i is drawn; the seed is then the nearest one that waits for nothing.
    Returns the groups and the numbers of those that hold such a pair (in the order to draw)"""
    corners = [[positions[v] for v in t] for t in triangles]
    box = [tuple(tuple(f(p[k] for p in c) for k in range(3)) for f in (min, max)) for c in corners]
    order = morton_order([[sum(p[k] for p in c) / 3 for k in range(3)] for c in corners])
    rank = {t: i for i, t in enumerate(order)}
    shared, placed = defaultdict(list), defaultdict(list)
    sides = [[(t[k], t[(k + 1) % 3]) for k in range(3)] for t in triangles]
    for i, edges in enumerate(sides):
        for a, b in edges:
            shared[min(a, b), max(a, b)].append(i)
            placed[tuple(sorted((positions[a], positions[b])))].append(i)
    waits, later = [0] * len(triangles), defaultdict(list)
    for i, j in pairs:
        waits[j] += 1
        later[i].append(j)
    left, groups, fixed, at = set(range(len(triangles))), [], set(), 0

    def grow(t):
        return math.dist([min(p) for p in zip(lo, box[t][0])], [max(p) for p in zip(hi, box[t][1])])

    def take(t):
        left.discard(t)
        for j in later[t]:
            waits[j] -= 1
    while left:
        while order[at] not in left:
            at += 1
        seed = order[at]
        if len(pairs) and groups:
            seed = min((t for t in left if not waits[t]), key=lambda t: (grow(t), rank[t]))
        elif waits[seed]:
            seed = next(t for t in order if not waits[t])
        group, (lo, hi) = [seed], box[seed]
        take(seed)
        near, touch = set(), set()
        while len(group) < size and left:
            for a, b in sides[group[-1]]:
                near.update(shared[min(a, b), max(a, b)])
                touch.update(placed[tuple(sorted((positions[a], positions[b])))])
            near &= left
            touch &= left
            pick = [t for t in near if not waits[t]] or [t for t in touch if not waits[t]] or \
                [t for t in order[at:at + 64] if t in left and not waits[t]][:16]
            if not pick:
                break
            grown = {t: grow(t) for t in pick}
            t = min(grown, key=lambda k: (grown[k], rank[k]))
            if t not in touch and len(group) >= 4 and grown[t] > 1.5 * math.dist(lo, hi):
                break
            if any(t in later[k] for k in group):
                fixed.add(len(groups))
            group.append(t)
            take(t)
            lo, hi = tuple(map(min, lo, box[t][0])), tuple(map(max, hi, box[t][1]))
        groups.append([triangles[t] for t in group])
    return groups, fixed


def keeps_order(triangles, strip, pairs):
    """is every pair drawn in its order by the strip"""
    if not len(pairs):
        return True
    first, last = {}, {}
    for at, t in enumerate(mesh_triangles(strip, 1)):
        first.setdefault(tuple(sorted(t)), at)
        last[tuple(sorted(t))] = at
    name = [tuple(sorted(t)) for t in triangles]
    return all(last[name[i]] < first[name[j]] or name[i] == name[j] for i, j in pairs)


REGROUP = 1.1  # --regroup: a mesh takes its compact groups when their strip is at most so many times the retail one


def window_bounds(order, s, count, prim, points):
    """b896: (box, longest edge rounded up, 0: unknown) of a window's triangles that show. A join's zero-area triangles draw
    nothing, so the vertices only they use stay out: the retail strips hop between far pieces and those boxes were large"""
    used, edge = set(), 0.0
    for t in range(s, s + count - 2) if prim == 4 else range(s, s + count, 3):
        corner = [points[v] for v in order[t:t + 3]]
        if len(set(corner)) == 3:
            used.update(corner)
            edge = max(edge, *(math.dist(a, b) for a, b in zip(corner, corner[1:] + corner[:1])))
    axes = list(zip(*(used or [points[v] for v in order[s:s + count]])))
    edge = math.ceil(edge)
    return [min(a) for a in axes], [max(a) for a in axes], edge if edge < 1 << 13 else 0


def write_world_windows(blob, meshes, packed, points, base_type, stride, table, strips, regroup=()):
    """b812 P4ST_WORLD windows: a mesh is one strip (as RenderWare draws it: GE dump of Junes, s812: runs of 8 as
    their own strips sent 10,666 PRIMs and 212k vertices where the RW lists sent 952 and 179k for the same triangles;
    the packets' GE world time was +4.9 ms, mostly with texturing on). The boxes stay per WORLD_RUN triangles: a
    batch row is a window of the strip (its first vertex, its PRIM), the next window starting 2 vertices before the
    last one ends. The mesh list draws the whole strip in one PRIM; port/static_world.h merges consecutive drawn
    windows into one PRIM. A mesh the strip builder leaves as a list: runs of WORLD_RUN triangles back to back, one
    PRIM in the mesh list too. Mesh list: VTYPE, BASE, VADDR, PRIM, RET, zero words, RET (words = 4 + runs, as
    before). b896: a row's box holds what shows, and its command word's top 13 bits the longest edge (window_bounds)."""
    layouts = []
    for mesh, raw, pairs in zip(meshes, strips, regroup or [None] * len(meshes)):
        prim, order = (4, raw) if raw and len(raw) <= 65535 else ordered_strip(mesh)
        if prim == 4 and len(order) > 65535:
            prim, order = 3, [v for t in mesh for v in t]
        if prim == 4:
            wins = strip_windows(order)
        else:
            wins = [(i * 3, len(mesh[i:i + WORLD_RUN]) * 3) for i in range(0, len(mesh), WORLD_RUN)]
        if pairs is not None:
            other, cut = cluster_strip(*compact_groups(mesh, points, WORLD_RUN, pairs))
            if len(other) <= min(65535, REGROUP * len(order)) and same_triangles(mesh, [other]) and keeps_order(mesh, other, pairs):
                prim, order, wins = 4, other, cut
        layouts.append((prim, order, wins))
    blob += bytes(sum(len(w) for _, _, w in layouts) * BATCH.size)
    first = vertices = words = 0
    for mi, (prim, order, wins) in enumerate(layouts):
        vertex = align(blob)
        blob += b''.join(packed[v] for v in order)
        for s, count in wins:
            lo, hi, edge = window_bounds(order, s, count, prim, points)
            BATCH.pack_into(blob, table + first * BATCH.size, *lo, *hi, vertex + s * stride, edge << 19 | prim << 16 | count)
            first += 1
        count = len(order)
        co = align(blob)
        commands = [0x12000000 | base_type, 0x10000000, 0x01000000 | vertex, 0x04000000 | prim << 16 | count, 0x0b000000]
        if len(wins) > 1:
            commands += [0] * (len(wins) - 2) + [0x0b000000]
        blob += struct.pack(f'<{len(commands)}I', *commands)
        MESH.pack_into(blob, HEADER.size + mi * MESH.size, vertex, count, 0, count, co, len(commands), first - len(wins), base_type)
        vertices += count
        words += len(commands)
    struct.pack_into('<2I', blob, 88, table, first)
    return dict(vertices=vertices, indices=0, batches=first, ge_words=words)


def make_entry(g, lit, optimizer, error=0.125, *, world=False, split=(), budget=0, regroup=()):
    nv, nm = g['nverts'], len(g['meshes'])
    if g['skin'] or not 1 <= nv <= 65535 or not 1 <= nm <= 32 or g['strip'] not in (0, 1):
        raise ValueError('skin, unsupported topology or geometry size')
    if len(g['verts']) != nv * 12 or (lit and len(g['normals']) != nv * 12):
        raise ValueError('missing vertex stream')
    positions = list(struct.iter_unpack('<3f', g['verts']))
    uv = list(struct.iter_unpack('<2f', g['uv'])) if g['uv'] else [(0, 0)] * nv
    normals = list(struct.iter_unpack('<3f', g['normals'])) if lit else [(0, 0, 0)] * nv
    colours = list(struct.iter_unpack('<4B', g['prelit'])) if g['prelit'] else [(0, 0, 0, 255) if lit else (128, 128, 128, 255)] * nv
    if len(uv) != nv or len(colours) != nv or (not world and any(c[3] != 255 for c in colours)):
        raise ValueError('translucent prelight or truncated attributes')
    if not all(math.isfinite(v) for stream in (positions, uv, normals) for p in stream for v in p):
        raise ValueError('non-finite attribute')
    if any(not 0 <= i < nv for mesh in g['meshes'] for i in mesh):
        raise ValueError('index outside vertex array')
    meshes = [mesh_triangles(mesh, g['strip']) for mesh in g['meshes']]
    input_triangles = 0
    if world:
        meshes = [[t for t in mesh if len(set(t)) == 3] for mesh in meshes]
        if not all(meshes):
            raise ValueError('empty mesh')
        input_triangles = sum(map(len, meshes))
        budget = min(budget, input_triangles // 5)
        for mi in split:
            shared_edges = {tuple(sorted((positions[a], positions[b])))
                            for other, triangles in enumerate(meshes) if other != mi
                            for t in triangles for a, b in zip(t, t[1:] + t[:1])}
            original = len(meshes[mi])
            if regroup:
                regroup = [None if k == mi else pairs for k, pairs in enumerate(regroup)]  # the pairs number the whole triangles
            meshes[mi] = split_surface(meshes[mi], positions, uv, normals, colours, budget, shared_edges)
            budget -= len(meshes[mi]) - original
    lo = [min(p[k] for p in positions) for k in range(3)]
    hi = [max(p[k] for p in positions) for k in range(3)]
    # b762: a world entry tries other lattices before it is skipped: finer when the quarter unit flips or collapses a
    # triangle, coarser when the geometry is too large for s16 (sky and backdrop planes). The first step that fits and
    # keeps every face is the one used, so entries that packed before keep their lattice (max_position_error per entry).
    steps = [STEP] if not world else [STEP / 2 ** k for k in range(5)] + [STEP * 2 ** k for k in range(1, 7)]
    failure = None
    for step in steps:
        origin = [round((a + b) / (2 * step)) for a, b in zip(lo, hi)]
        centre = [v * step for v in origin]
        quantized = [tuple(round(p[k] / step) - origin[k] for k in range(3)) for p in positions]
        # Leave one signed unit for outward-rounded boxes.
        extent = max(abs(v) for p in quantized for v in p)
        bits = 8 if not world and extent <= 126 else 16 if extent <= 32766 else 0
        if not bits:
            failure = failure or 'outside integer grid; no float vertex fallback'
            continue
        if world:
            try:
                for mesh in meshes:
                    for a, b, c in mesh:
                        if not sliver(positions, a, b, c):
                            check_face(positions, quantized, a, b, c)
            except ValueError as e:
                failure = str(e)
                continue
        failure = None
        break
    if failure:
        raise ValueError(failure)
    scale = step * (128 if bits == 8 else 32768)
    ul = [min(p[k] for p in uv) for k in range(2)]
    uh = [max(p[k] for p in uv) for k in range(2)]
    if any(abs(v) > (256 if world else 16) for p in uv for v in p) or any(b - a > (64 if world else 8) for a, b in zip(ul, uh)):
        raise ValueError('UV range needs runtime rebasing')
    decode = [(b - a) * 32768 / 32767 if b > a else 1 for a, b in zip(ul, uh)] + ul
    packed, attributes = [], []
    c4444 = world and any(c[3] != 255 for c in colours)
    for p, tex, n, c in zip(quantized, uv, normals, colours):
        t = [max(0, min(32767, round((tex[k] - ul[k]) * 32768 / decode[k]))) for k in range(2)]
        colour = tuple(min(255, v * 2) for v in c[:3]) + (c[3],)
        length = math.sqrt(sum(x * x for x in n))
        normal = tuple(x / length for x in n) if length else (0, 0, 0)
        snormal = tuple(max(-127, min(127, round(x * 127))) for x in normal)
        # b532 v3 (b538: world packets too): u16 UV, 16-bit colour (5650, or 4444 for a world entry with
        # translucent prelight), s8 normal, s8/s16 position, GE alignment (port/static_pack.h)
        r, g5, b = colour[:3]
        if c4444:
            c16 = (r * 15 + 127) // 255 | ((g5 * 15 + 127) // 255) << 4 | ((b * 15 + 127) // 255) << 8 | ((colour[3] * 15 + 127) // 255) << 12
        else:
            c16 = (r * 31 + 127) // 255 | ((g5 * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255) << 11
        if True:
            v = struct.pack('<2HH', *t, c16)
            if lit:
                v += struct.pack('<3b', *snormal)
            v += bytes(-len(v) % (2 if bits == 16 else 1))
            v += struct.pack('<3b' if bits == 8 else '<3h', *p)
            v += bytes(-len(v) % 2)
        packed.append(v)
        attributes.append((*tex, *normal, *(v / 255 for v in colour)))
    stride = len(packed[0])
    base_type = 2 | ((6 if c4444 else 4) << 2) | ((1 << 5) if lit else 0) | ((1 if bits == 8 else 2) << 7)
    if True:
        assert stride == {(1, 8): 12, (1, 16): 16, (0, 8): 10, (0, 16): 12}[(lit, bits)], stride
    blob = bytearray(HEADER.size + nm * MESH.size)
    points = [tuple(centre[k] + q[k] * step for k in range(3)) for q in quantized]
    if world:
        lo, hi = [list(f(axis) for axis in zip(*points)) for f in (min, max)]
    HEADER.pack_into(blob, 0, WORLD_MAGIC if world else MAGIC, nv, nm, lit, bits, stride, base_type, HEADER.size,
                     *centre, scale, *decode, *lo, *hi, 0, 0)
    if world:
        # b812: a mesh RenderWare keeps as a strip is drawn from that strip (Junes: 1.85 vertices a triangle against
        # 2.28 for the runs' own strips) when it still holds the same triangles in the same order
        strips = [list(g['meshes'][mi]) if g['strip'] == 1 and mi not in split and
                  mesh_triangles(g['meshes'][mi], 1) == meshes[mi] else None for mi in range(nm)]
        stats = write_world(blob, meshes, packed, points, base_type, strips, regroup)
        if len(blob) > MAX_ENTRY:
            raise ValueError('entry exceeds runtime cache budget')
        triangles = sum(map(len, meshes))
        return bytes(blob), dict(stats, bits=bits, input_triangles=input_triangles, output_triangles=triangles,
                                 max_position_error=max(map(math.dist, positions, points)), simplification_error=0)
    # Locks span the whole geometry: coincident seams and material boundaries cannot collapse.
    uses, coincident = defaultdict(set), defaultdict(list)
    for mi, mesh in enumerate(g['meshes']):
        for i in mesh:
            uses[i].add(mi)
    for i, p in enumerate(positions):
        coincident[p].append(i)
    seam = {p for p, group in coincident.items()
            if len({attributes[i] for i in group}) > 1 or len(set().union(*(uses[i] for i in group))) > 1}
    locks = [int(p in seam) for p in positions]
    stats = Counter(bits=bits, input_triangles=0, output_triangles=0, vertices=0, indices=0, indexed_meshes=0)
    stats['max_position_error'] = max(math.dist(p, tuple(centre[k] + q[k] * STEP for k in range(3))) for p, q in zip(positions, quantized))
    stats['simplification_error'] = 0.0
    for mi, triangles in enumerate(meshes):
        if not triangles:
            raise ValueError('empty mesh')
        # Deduplicate only identical source attributes, before quantization changes their values.
        remap, ids = {}, {}
        for i in dict.fromkeys(v for t in triangles for v in t):
            key = (positions[i], attributes[i])
            ids[i] = remap.setdefault(key, i)
        triangles = [tuple(ids[i] for i in t) for t in triangles]
        triangles = [t for t in triangles if len(set(t)) == 3]
        if not triangles:
            raise ValueError('mesh contains only degenerate triangles')
        stats['input_triangles'] += len(triangles)
        triangles, strip, achieved = optimizer.optimize(triangles, positions, attributes, locks, error)
        if not same_triangles(triangles, [strip]):
            raise ValueError('stripifier changed triangles or winding')
        if achieved > error + 1e-5:
            raise ValueError('simplifier exceeded error bound')
        for a, b, c in triangles:
            check_face(positions, quantized, a, b, c)
        stats['simplification_error'] = max(stats['simplification_error'], achieved)
        stats['output_triangles'] += len(triangles)
        order = strip if len(strip) < len(triangles) * 3 else [v for t in triangles for v in t]
        prim = 4 if len(strip) < len(triangles) * 3 else 3
        if len(order) > 65535:
            raise ValueError('mesh exceeds one GE PRIM')
        compact = list(dict.fromkeys(order))
        mapping = {v: i for i, v in enumerate(compact)}
        flat = True  # b532 v3: never indexed (docs/static_pack_ge.md)
        vo = align(blob)
        blob += b''.join(packed[v] for v in (order if flat else compact))
        ni, out_nv = len(order), len(order) if flat else len(compact)
        io = 0
        if not flat:
            io = align(blob)
            blob += struct.pack(f'<{ni}H', *(mapping[v] for v in order))
        bo = align(blob)
        bounds = [tuple((math.ceil if high else math.floor)((v - centre[k]) / scale * 32768)
                       for k, v in enumerate(hi if high else lo)) for high in (False, True)]
        for corner in range(8):
            blob += struct.pack('<3h', *(bounds[corner >> k & 1][k] for k in range(3)))
        co = align(blob)
        vt = base_type | (0 if flat else 2 << 11)
        words = [0x12000100, 0x10000000, 0x01000000 | bo, 0x07000008, 0x10000000, 0,
                 0x12000000 | vt, 0x10000000, 0x01000000 | vo]
        if not flat:
            words += [0x10000000, 0x02000000 | io]
        words += [0x04000000 | prim << 16 | ni, 0x0b000000]
        words[5] = 0x09000000 | (co + (len(words) - 1) * 4)
        blob += struct.pack(f'<{len(words)}I', *words)
        MESH.pack_into(blob, HEADER.size + mi * MESH.size, vo, out_nv, io, ni, co, len(words), prim, vt)
        stats['vertices'] += out_nv
        stats['indices'] += 0 if flat else ni
        stats['indexed_meshes'] += not flat
    if len(blob) > MAX_ENTRY:
        raise ValueError('entry exceeds runtime cache budget')
    return bytes(blob), dict(stats)


def sliver(positions, a, b, c):
    """b767: under 1/64 unit high (STEP / 16, 8x under the lattice error every packed vertex has): no pixel either way, so a flip or collapse on the lattice is not checked.
    The triangle stays in the mesh, as it is in the game's own data (b762 dropped them with a looser test and emptied meshes)."""
    p, q, r = positions[a], positions[b], positions[c]
    u, v = [q[k] - p[k] for k in range(3)], [r[k] - p[k] for k in range(3)]
    area2 = math.sqrt(sum(x * x for x in (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])))
    return area2 < max(math.dist(p, q), math.dist(q, r), math.dist(r, p)) * STEP / 16


def check_face(positions, quantized, a, b, c):
    def face(stream):
        u = [stream[b][k] - stream[a][k] for k in range(3)]
        v = [stream[c][k] - stream[a][k] for k in range(3)]
        return (u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0])
    before, after = face(positions), face(quantized)
    if sum(v*v for v in before) > 0 and sum(x*y for x, y in zip(before, after)) <= 0:
        raise ValueError('integer quantization collapses or flips a triangle')


def group_blob(entries):
    """One file's entries: sorted index rows, then each entry 16-byte aligned (offsets relative to the group)."""
    rows = sorted(entries.items())
    offset = -(-len(rows) * 20 // 16) * 16
    index, data = bytearray(), bytearray()
    for key, blob in rows:
        index += struct.pack('<5I', *key, offset + len(data), len(blob), skin_sum(blob) if blob[:4] == SKIN_MAGIC.to_bytes(4, 'little') else fnv1a(blob))
        data += blob + bytes(-len(blob) % 16)
    return bytes(index + bytes(offset - len(index)) + data)


RESTORE_MAGIC = 0x53523450  # 'P4RS'
RESTORE_PAGE = 256


def restore_record(g):
    """b816 (port/rw_slim.h): what the PSP frees of a geometry drawn from its world packet and reads back if RenderWare
    needs it again: texture coordinates, prelight colours, each mesh's indices, as in source_bytes (the key proves it)."""
    return bytes(g['uv']) + bytes(g['prelit']) + b''.join(struct.pack(f'<{len(m)}H', *m) for m in g['meshes'])


def write_restore(path, rows, records, pack_path):
    """rows: {key: (offset, bytes)} into records. Header (8 u32: magic, version 1, rows, page rows, pack bytes, pack
    groups, rows offset, records offset), each page's first (key, check), sorted (key, check, offset, bytes) rows, records."""
    rows = sorted(rows.items())
    pages = [rows[i][0] for i in range(0, len(rows), RESTORE_PAGE)]
    with Path(pack_path).open('rb') as f:
        _, _, pack_groups, _ = struct.unpack('<4I', f.read(16))
    pack_bytes = Path(pack_path).stat().st_size
    rows_at = 32 + len(pages) * 8
    records_at = -(-(rows_at + len(rows) * 16) // 16) * 16
    temp = Path(path).with_suffix('.tmp')
    with temp.open('wb') as f:
        f.write(struct.pack('<8I', RESTORE_MAGIC, 1, len(rows), RESTORE_PAGE, pack_bytes & 0xffffffff, pack_groups, rows_at, records_at))
        for key in pages:
            f.write(struct.pack('<2I', *key))
        for key, (offset, size) in rows:
            f.write(struct.pack('<4I', *key, records_at + offset, size))
        f.write(bytes(records_at - f.tell()))
        f.write(records)
    temp.replace(path)


def write_pack(path, groups, run=map):
    """groups: {path hash: {key: entry blob}}; empty groups are left out. run: a pool's map"""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    groups = {h: e for h, e in groups.items() if e}
    blobs = sorted((h, blob, len(e)) for (h, e), blob in zip(groups.items(), run(group_blob, groups.values())))
    offset = 16 + len(blobs) * 16
    temp = path.with_suffix('.tmp')
    with temp.open('wb') as f:
        f.write(struct.pack('<4I', 0x54533450, 3, len(blobs), offset))
        for h, blob, count in blobs:
            f.write(struct.pack('<4I', h, offset, len(blob), count))
            offset += len(blob)
        for _, blob, _ in blobs:
            f.write(blob)
    temp.replace(path)


def worker(run, windows, library, error):
    global WORLD_RUN, WORLD_WINDOWS, job_optimizer, job_error
    WORLD_RUN, WORLD_WINDOWS, job_optimizer, job_error = run, windows, Meshopt(library), error


def entry_job(job):
    """one geometry's entry: (digest, path, key, lit, world, blob, report, RenderWare record), or without the last three why not"""
    digest, name, g, lit, world, split, budget, pairs = job
    key = key_for(source_bytes(g, lit))
    try:
        blob, stats = make_entry(g, lit, job_optimizer, job_error, world=world, split=split, budget=budget, regroup=[pair_list(p) for p in pairs])
        return digest, name, key, lit, world, blob, stats, restore_record(g) if world else None
    except (ValueError, struct.error) as e:
        return digest, name, key, lit, world, None, dict(reason=str(e), vertices=g['nverts'], meshes=len(g['meshes'])), None


def pairs_job(data):
    """--regroup, one file: the triangles of each static geometry's meshes that keep their order"""
    static = [g for g in geometries(data) if not g['skin']]
    textures = texture_alphas(data) if static else None
    return [[pairs for _, pairs in geometry_order(data, g, textures)] for g in static]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--iso', type=Path, default=ISO)
    ap.add_argument('--out', type=Path, default=DIST / 'p4static.bin')
    ap.add_argument('--library', type=Path)
    ap.add_argument('--error', type=float, default=0, help='absolute simplification error; 0 (b530 default): no simplification')
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--path', action='append', help='Restrict to matching ISO paths, repeatable')
    ap.add_argument('--no-battle-world', action='store_true', help='no world packets at all by default')
    ap.add_argument('--battle-world-only', action='store_true', help='world packets for the battle arenas only (BATTLE_WORLD)')
    ap.add_argument('--world-path', action='append', default=None,
                    help='b538: world packets for the matching ISO paths only, the rest of the pack as usual')
    ap.add_argument('--run', type=int, default=8, help='--world: triangles a batch (b538 PSP, battle 512: 8 48.6 ms, 16 53.8, 32 59.8)')
    ap.add_argument('--no-windows', action='store_true', help='b812: world meshes as the b538 runs (a strip a run, a PRIM a run)')
    ap.add_argument('--regroup', action=argparse.BooleanOptionalAction, default=True,
                    help='b898: compact groups for the runs; only triangles that can show through one another keep their order (psp_order.py)')
    ap.add_argument('--world', action='store_true', help='Build ordered world batches for the selected field/arena assets')
    ap.add_argument('--split-texture', action='append', default=[], help='Bisect interior edges only on a named problem surface')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 1)
    args = ap.parse_args()
    if not math.isfinite(args.error) or not 0 <= args.error <= 0.125 or args.limit < 0:
        ap.error('error must be between 0 and 0.125; limit must be nonnegative')
    if args.world and not args.path:
        ap.error('--world requires at least one --path selecting a field or arena')
    if args.split_texture and not args.world:
        ap.error('--split-texture requires --world')
    if args.world_path is None:
        args.world_path = [] if args.no_battle_world else list(BATTLE_WORLD if args.battle_world_only else FIELD_WORLD)
    split_names = {name.lower() for name in args.split_texture}
    remaining = MAX_ADDED_TRIANGLES
    restore_rows, restore_data, restore_at = {}, bytearray(), {}  # b816: world entries' RenderWare render arrays
    made, identities, groups, reports, skipped, skips = {}, {}, {}, [], Counter(), []  # skips: b762, which geometry and why  # made: source digest -> (key, blob) or None
    started = time.monotonic()

    def is_world(name):
        return args.world or any(path.upper() in name.upper() for path in args.world_path)

    def files():
        seen = set()
        for name, data in iso_files(args.iso):
            if args.path and not any(path.upper() in name.upper() for path in args.path):
                continue
            group = path_hash(name.split('/', 1)[1])  # the path inside the container, as port/files.c hashes it
            if group not in seen:  # the same path in a later container: port/files.c reads the first
                seen.add(group)
                yield group, name, data

    def jobs():
        """each geometry not met before, in the order of the disc; groups gets the digests of every file"""
        for (group, name, data), kept in zip(files(), found):
            entries = groups[group] = {}
            world = is_world(name)
            shared = {}  # the same geometry twice in a file has one entry: the pairs of every copy
            for at, g in enumerate(g for g in geometries(data) if not g['skin']):
                names = materials(data, g) if split_names else []
                split = [i for i, name in enumerate(names) if name in split_names]
                regroup = kept[at] if world and kept else []
                for lit in (0, 1) if g['normals'] else (0,):
                    source = source_bytes(g, lit)
                    pairs = shared[source] = list(map(pair_union, shared.get(source, regroup), regroup))
                    # b538: a world and a local entry apart
                    digest = hashlib.sha256(source).digest() + bytes([world]) + hashlib.sha256(b''.join(struct.pack('<I', len(p)) + p for p in pairs)).digest()
                    entries[digest] = None
                    if digest not in made:
                        made[digest] = None
                        yield digest, name, g, lit, world, split, remaining, pairs

    setup = args.run, not args.no_windows, args.library, args.error
    worker(*setup)  # here too: the library is built before the workers look for it
    # one by one where an entry depends on the ones before it (what splitting may still add, --limit)
    pool = multiprocessing.Pool(args.jobs, worker, setup) if args.jobs > 1 and not split_names and not args.limit else None
    run = functools.partial(pool.imap, chunksize=8) if pool else map
    # a pool of its own: jobs() runs in the other one's feeding thread and would wait for itself
    pairs_pool = multiprocessing.Pool(args.jobs) if pool and args.regroup else None
    found = (pairs_pool.imap if pairs_pool else map)(pairs_job, (data if is_world(name) else b'' for _, name, data in files())) if args.regroup else itertools.repeat(None)
    for digest, name, key, lit, world, blob, stats, record in run(entry_job, jobs()):
        if identities.setdefault(key, digest)[:32] != digest[:32]:
            raise RuntimeError('static pack identity collision')
        if blob is None:
            skipped[stats['reason']] += 1
            skips.append(dict(path=name, lit=lit, world=world, **stats))
            continue
        made[digest] = key, blob
        if world:
            where = hashlib.sha256(record).digest()
            if where not in restore_at:
                restore_at[where] = len(restore_data), len(record)
                restore_data += record + bytes(-len(record) % 16)
            restore_rows[key] = restore_at[where]
            remaining -= stats['output_triangles'] - stats['input_triangles']
        reports.append(dict(path=name, key=list(key), lit=lit, bytes=len(blob), world=world, **stats))
        if len(reports) % 1000 == 0:
            print(f'{len(reports)} entries, {time.monotonic() - started:.1f}s', flush=True)
        if args.limit and len(reports) >= args.limit:
            break
    groups = {h: dict(made[d] for d in digests if made[d]) for h, digests in groups.items()}
    if args.world and not any(groups.values()):
        ap.error('no world entries matched or passed validation')
    write_pack(args.out, groups, run)
    for p in filter(None, (pool, pairs_pool)):
        p.terminate()
    if restore_rows:
        write_restore(args.out.with_suffix('.rst'), restore_rows, restore_data, args.out)
    report = dict(version=3, world=args.world, meshoptimizer=None if args.world else 'v0.25',
                  position_step=STEP, simplification_error=0 if args.world else args.error,
                  split_textures=sorted(split_names), added_triangles=MAX_ADDED_TRIANGLES - remaining,
                  groups=sum(1 for e in groups.values() if e),
                  group_bytes_max=max((sum(map(len, e.values())) for e in groups.values()), default=0),
                  entries=reports, skipped=dict(skipped), skips=skips, bytes=args.out.stat().st_size)
    args.out.with_suffix('.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(f'{args.out}: {len(reports)} entries in {report["groups"]} file groups, {report["bytes"]} bytes, '
          f'largest group {report["group_bytes_max"]}, {time.monotonic() - started:.1f}s')


if __name__ == '__main__':
    multiprocessing.freeze_support()
    # By module name: a frozen Prepare P4.exe does not rebuild __main__ in its pool workers, so no function they get may
    # belong to it (psp_strips b389, psp_sprites b524, group_blob here b958)
    import psp_static_pack
    psp_static_pack.main()
