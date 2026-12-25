"""Skinned models prepared for the GE, as packets of p4static.bin (private game data).

  python tools/psp_skin_pack.py PACK --out NEW [--iso ISO]     # adds them to a copy of an existing pack (and its .rst)

A packet (port/static_pack.h P4SkinHeader) is what port/skin.h skin_geometry builds, made by the same code compiled for
the PC (psp_skin_build.py), with offsets for pointers. The strips are cut again with more time than the PSP has
(skin_strips.c; --psp-strips keeps its own): the same triangles in the same batches, weight groups and bone slots. Meshes that
show something through them, or are drawn by a blend mode of their own, keep the PSP's order of triangles. Its row in the group of its file: the offset of the geometry's
chunk in the file, and SKIN_ROW. The port draws from it in place (port/skin_pack.h).
"""
import argparse
from collections import Counter
import ctypes as C
from functools import lru_cache
from multiprocessing import Pool
from pathlib import Path
import struct
import time

from psp_disc import ISO, path_hash
from psp_strips import chunks, geometries, iso_files, same_triangles

SKIN_MAGIC = 0x33534750
SKIN_ROW = 0x4e494b53
SKIN_VERSION = 1
SKIN_HEADER = struct.Struct('<16I8I4f')
PS2_TEXTURE = 0x00325350
USER_DATA = 0x11f
BLEND_TAGS = 3, 6  # per3MatAlpha: the game draws the material from another list
STRIP_TRIALS = 160


@lru_cache(maxsize=4096)
def skin_sum(blob):
    """port/static_pack.h p4_skin_sum"""
    return (len(blob) + sum(w * k for (w,), k in zip(struct.iter_unpack('<I', blob), range(1, len(blob), 2)))) & 0xffffffff


def native_textures(data):
    """(name, width, height, depth, texels, the palette's alphas or None) of every PS2 native texture"""
    o = 0
    while (o := data.find(b'\x15\x00\x00\x00', o)) >= 0:
        q, o = o, o + 1
        try:
            _, size, stamp, kind, first, stamp2, platform = struct.unpack_from('<7I', data, q)
            if kind != 1 or stamp2 != stamp or first < 8 or platform != PS2_TEXTURE or q + 12 + size > len(data):
                continue
            q += 24 + first
            name = None
            for _ in range(2):  # the name, the mask's name
                _, n, _ = struct.unpack_from('<3I', data, q)
                name = name if name is not None else data[q + 12:q + 12 + n].split(b'\0')[0].decode('latin-1')
                q += 12 + n
            q += 12
            _, n, _ = struct.unpack_from('<3I', data, q)
            w, h, depth = struct.unpack_from('<3i', data, q + 12)
            pixels, _ = struct.unpack_from('<II', data, q + 60)
            q += 24 + n
            texels = data[q + 0x50:q + 0x50 + w * h * depth // 8]
            if len(texels) != w * h * depth // 8 or not texels:
                continue
            yield name, w, h, depth, texels, [data[q + pixels + 0x50 + t * 4 + 3] for t in range(1 << depth)] if depth in (4, 8) else None
        except (struct.error, ValueError, IndexError):
            continue


def texture_alpha(data):
    """texture name -> the least alpha of the texels it uses, as port/rwsky.c raster_alpha_min sees them"""
    out = {}
    for name, w, h, depth, texels, palette in native_textures(data):
        if depth in (4, 8):
            used = set(texels)
            if depth == 4:
                used = {t & 15 for t in used} | {t >> 4 for t in used}
            else:
                used = {t & 0xe7 | (t & 8) << 1 | (t & 16) >> 1 for t in used}
            alpha = min(palette[t] for t in used)
        elif depth == 32:
            alpha = min(texels[3::4])
        else:
            alpha = 128 if all(t & 0x80 for t in texels[1::2]) else 0
        out[name] = 255 if alpha >= 128 else alpha * 2
    return out


def user_data(data, o):
    """RpUserData arrays: {name: values}"""
    def string(o):
        n, = struct.unpack_from('<I', data, o)
        return data[o + 4:o + 4 + n].split(b'\0')[0].decode('latin-1'), o + 4 + n
    out = {}
    arrays, = struct.unpack_from('<I', data, o)
    o += 4
    for _ in range(arrays):
        name, o = string(o)
        kind, count = struct.unpack_from('<2I', data, o)
        o += 8
        values = out[name] = []
        for _ in range(count):
            if kind == 3:
                value, o = string(o)
            else:
                value, = struct.unpack_from('<I' if kind == 1 else '<f', data, o)
                o += 4
            values.append(value)
    return out


def material_list(data, start, end):
    """the geometry chunk's materials: (colour, texture name or None, per3MatAlpha or 0)"""
    out = []
    for kind, at, size, _ in chunks(data, start, end):
        if kind != 8:
            continue
        for kind, at2, size2, _ in chunks(data, at, at + size):
            if kind != 7:
                continue
            colour, texture, tag = None, None, 0
            for kind, at3, size3, _ in chunks(data, at2, at2 + size2):
                if kind == 1:
                    colour = struct.unpack_from('<I', data, at3 + 4)[0]
                elif kind == 6:
                    texture = next((data[a:a + n].split(b'\0')[0].decode('latin-1') for k, a, n, _ in chunks(data, at3, at3 + size3) if k == 2), None)
                elif kind == 3:
                    for k, a, _, _ in chunks(data, at3, at3 + size3):
                        if k == USER_DATA:
                            tag = user_data(data, a).get('per3MatAlpha', [0])[0]
            out.append((colour, texture, tag))
    return out


def opaque_meshes(data, g, alpha):
    """port/skin.h skin_mesh_regroup's rule: the triangles of a mesh may be drawn in another order (nothing shows through)"""
    materials = material_list(data, g['offset'], g['offset'] + g['size'])
    flags = []
    for m in g['mesh_materials']:
        colour, texture, _ = materials[m] if m < len(materials) else (None, None, 0)
        flags.append((colour is None or colour >> 24 == 255) and (texture is None or alpha.get(texture, 0) >= 255))
    return flags


def restrip_meshes(data, g, opaque):
    """the meshes whose triangles may leave the PSP's order: opaque ones, their vertex colours too, without a blend mode of their own"""
    materials = material_list(data, g['offset'], g['offset'] + g['size'])
    alpha = g['prelit'][3::4] if g['prelit'] else b''
    return [ok and (m >= len(materials) or materials[m][2] not in BLEND_TAGS) and (not alpha or min((alpha[i] for i in set(mesh)), default=255) == 255)
            for ok, m, mesh in zip(opaque, g['mesh_materials'], g['meshes'])]


def group_triangles(d, size, prim):
    """a weight group's vertices as (distinct vertices, triangles that draw something)"""
    ids = {}
    ix = [ids.setdefault(d[o:o + size], len(ids)) for o in range(0, len(d), size)]
    if prim == 4:
        tris = [(ix[i + 1], ix[i], ix[i + 2]) if i & 1 else (ix[i], ix[i + 1], ix[i + 2]) for i in range(len(ix) - 2)]
    else:
        tris = [tuple(ix[i:i + 3]) for i in range(0, len(ix), 3)]
    return list(ids), [t for t in tris if len(set(t)) == 3]


class Restrip:
    """a weight group's vertices as a shorter strip of the same triangles, or as they were"""
    def __init__(self):
        from psp_skin_build import ROOT, compiled
        self.lib = C.CDLL(str(compiled('strips', (ROOT / 'tools/skin_strips.c').read_text(encoding='utf-8'))))
        self.known = lru_cache(maxsize=65536)(self.cut)

    def __call__(self, d, size, prim):
        return self.known(d, size, prim)

    def cut(self, d, size, prim):
        vertices, tris = group_triangles(d, size, prim)
        if not tris:
            return d, prim
        out = (C.c_int * (8 * len(tris) + 8))()
        n = self.lib.skin_strip(len(tris), (C.c_int * (3 * len(tris)))(*[v for t in tris for v in t]), STRIP_TRIALS, 7, out)
        if not n or n * size >= len(d):
            return d, prim
        strip = out[:n]
        if not same_triangles(tris, [strip]):
            raise ValueError('a strip that draws other triangles')
        return b''.join(vertices[i] for i in strip), 4


def skin_packet(raw, vertices, meshes, lit, restrip=None, free=()):
    """psp_skin_build.Builder.build's bytes as a packet; the groups of the meshes in free through restrip"""
    h = struct.unpack_from('<8I8II4f', raw)
    batches, nbones, packed = h[4], h[5], h[6]
    if not h[16]:
        raise ValueError('no bone boxes')
    at = 84 + nbones * 28
    heads, groups, data = [], [], []
    for _ in range(batches):
        batch = bytearray(raw[at:at + 140])
        at += 140
        count, = struct.unpack_from('<I', batch, 128)
        batch[40:56] = bytes(16)  # v, idx, src, strip
        batch[64:112] = bytes(48)  # GeCall
        heads.append((batch, len(groups)))
        for _ in range(count):
            group = bytearray(raw[at:at + 28])
            at += 28
            vtype, n = struct.unpack_from('<2I', group)
            size = n * stride(vtype)
            groups.append(group)
            d = raw[at:at + size]
            at += size
            if restrip and free[struct.unpack_from('<I', batch)[0]]:
                d, prim = restrip(d, stride(vtype), struct.unpack_from('<I', group, 8)[0])
                struct.pack_into('<2I', group, 4, len(d) // stride(vtype), prim)
            data.append(d)
    if raw[at:] != b'SEND':
        raise ValueError(f'the built skin ends at {at} of {len(raw)}')
    radius = SKIN_HEADER.size
    box = radius + nbones * 4
    batch_at = box + nbones * 24
    group_at = batch_at + batches * 140
    v = -(-(group_at + len(groups) * 28) // 16) * 16
    body = bytearray(raw[84:84 + nbones * 28])
    for batch, first in heads:
        struct.pack_into('<I', batch, 136, group_at + first * 28)
        body += batch
    for group, d in zip(groups, data):
        struct.pack_into('<2I', group, 20, v, 0)
        body += group
        v += -(-len(d) // 16) * 16
    body += bytes(-(SKIN_HEADER.size + len(body)) % 16)
    for d in data:
        body += d + bytes(-len(d) % 16)
    return SKIN_HEADER.pack(SKIN_MAGIC, SKIN_VERSION, SKIN_HEADER.size + len(body), vertices, meshes, nbones, lit, packed, batches, len(groups),
                            radius, box, batch_at, group_at, 140, 28, *h[8:16], *h[17:21]) + bytes(body)


def stride(vtype):
    """port/static_pack.h p4_skin_stride"""
    u, colour, normal, p = 4 if vtype & 3 == 3 else 2, vtype >> 2 & 7, vtype >> 5 & 3, 4 if vtype >> 7 & 3 == 3 else 2
    c = 1 if not colour else 4 if colour == 7 else 2
    at = -(-((vtype >> 14 & 7) + 1) // u) * u + 2 * u
    if colour:
        at = -(-at // c) * c + c
    at = -(-(at + 3 * normal) // p) * p + 3 * p
    most = max(u, c, p)
    return -(-at // most) * most


def file_skins(data, builder, restrip=None):
    """{(chunk offset, SKIN_ROW): packet} of a disc file's skinned geometries"""
    out, alpha = {}, None
    for g in geometries(data):
        if not g['skin'] or not g['nverts']:
            continue
        if alpha is None:
            alpha = texture_alpha(data)
        lit = bool(g['normals'])
        raw = builder.build(g, opaque_flags := opaque_meshes(data, g, alpha), 0, lit)
        if not raw:
            raise ValueError(f'the builder refused the geometry at {g["offset"] - 12} ({g["nverts"]} vertices, opaque {opaque_flags})')
        out[g['offset'] - 12, SKIN_ROW] = skin_packet(raw, g['nverts'], len(g['meshes']), lit, restrip, restrip and restrip_meshes(data, g, opaque_flags))
    return out


_builder = _restrip = None


def _worker(psp_strips):
    global _builder, _restrip
    from psp_skin_build import Builder
    _builder, _restrip = Builder(), None if psp_strips else Restrip()


def _file(item):
    name, data = item
    try:
        return name, file_skins(data, _builder, _restrip)
    except ValueError as e:
        raise ValueError(f'{name}: {e}') from e


def skins_by_group(files, psp_strips=False, jobs=8):
    """{path hash: {row: packet}} of (container/path, bytes) pairs; a path in two containers: the first, as port/files.c"""
    from psp_skin_build import library
    library(), psp_strips or Restrip()  # compiled once, before the workers look for them
    def once():
        seen = set()
        for name, data in files:
            group = path_hash(name.split('/', 1)[1])
            if group not in seen:
                seen.add(group)
                yield name, data
    out = {}
    with Pool(jobs, _worker, (psp_strips,)) as pool:
        for name, skins in pool.imap_unordered(_file, once(), chunksize=4):
            if skins:
                out[path_hash(name.split('/', 1)[1])] = skins
    return out


def read_pack(path):
    """{path hash: {(key, check): packet}} of a pack, its skins left out"""
    data = Path(path).read_bytes()
    magic, version, count, _ = struct.unpack_from('<4I', data)
    if (magic, version) != (0x54533450, 3):
        raise ValueError(f'{path} is not a version 3 pack')
    groups = {}
    for i in range(count):
        h, at, _, rows = struct.unpack_from('<4I', data, 16 + i * 16)
        entries = groups[h] = {}
        for k in range(rows):
            key, check, offset, size, _ = struct.unpack_from('<5I', data, at + k * 20)
            if data[at + offset:at + offset + 4] != struct.pack('<I', SKIN_MAGIC):
                entries[key, check] = data[at + offset:at + offset + size]
    return groups


def add_skins(pack, out, files, psp_strips=False):
    from psp_static_pack import write_pack
    groups = read_pack(pack)
    if Path(pack).resolve() == Path(out).resolve():
        raise ValueError('the new pack is written to another file')
    skins = skins_by_group(files, psp_strips)
    for h, entries in skins.items():
        groups.setdefault(h, {}).update(entries)
    write_pack(out, groups)
    restore = Path(pack).with_suffix('.rst')
    if restore.exists():  # names its pack by length and groups (port/rw_slim.h gs_rst_open)
        data = bytearray(restore.read_bytes())
        struct.pack_into('<2I', data, 16, Path(out).stat().st_size & 0xffffffff, sum(1 for e in groups.values() if e))
        Path(out).with_suffix('.rst').write_bytes(data)
    return skins


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('pack', type=Path)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--iso', type=Path, default=ISO)
    ap.add_argument('--psp-strips', action='store_true', help="the strips the PSP's builder cuts, as the baseline")
    args = ap.parse_args()
    started = time.monotonic()
    report(add_skins(args.pack, args.out, iso_files(args.iso), args.psp_strips), args.out, started)


def packet_counts(p):
    """what the GE is given for one packet"""
    h, out = SKIN_HEADER.unpack_from(p), Counter(models=1, bytes=len(p), batches=0)
    out['batches'], out['groups'] = h[8], h[9]
    for i in range(h[9]):
        vtype, n, prim, _, _, v, _ = struct.unpack_from('<7I', p, h[13] + i * 28)
        size, weights = stride(vtype), (vtype >> 14 & 7) + 1
        drawn = len(group_triangles(p[v:v + n * size], size, prim)[1])
        out.update(vertices=n, weights=n * weights, vertex_bytes=n * size, triangles=drawn, degenerate=(n - 2 if prim == 4 else n // 3) - drawn, lists=prim == 3)
    return out


def report(skins, out, started):
    packets = [p for e in skins.values() for p in e.values()]
    print(f'{out}: {len(packets)} skinned models in {len(skins)} file groups, {sum(map(len, packets))} bytes, largest {max(map(len, packets), default=0)}; '
          f'pack {out.stat().st_size} bytes, {time.monotonic() - started:.0f} s')


if __name__ == '__main__':
    main()
