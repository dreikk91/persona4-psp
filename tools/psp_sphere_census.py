"""Player ISO -> which RenderWare geometries carry a bounding sphere far larger than their vertices.

  python -I tools/psp_sphere_census.py [--iso ISO] [--ratio 64] [--absurd 1e6] [--out build/sphere_census.txt]

b706: the Junes food court event (e164) drew its chairs (478 vertices, 27 copies a frame) and a 16-vertex prop through
the CPU guard path because their spheres had radii of 7.7e9 and 1.4e9 against 57 and 41 units of vertices
(port/rwsky.c sphere_repair). This walks every geometry chunk of every file on the disc (psp_strips.geometries) and
reads its one morph target's sphere (the 16 bytes before the has-vertices flags) next to the farthest vertex from
the sphere's centre. A row is printed for each geometry whose radius is at least --absurd units, or at least --ratio
times the farthest vertex; a summary per file and in all. Private game data: the output goes to build/.
"""
import argparse
import math
import struct
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from psp_disc import ISO  # noqa: E402
from psp_strips import iso_files  # noqa: E402


def geometry_spheres(d):
    """(offset, vertices, flags, sphere, farthest vertex distance) of each one-target geometry with vertices."""
    o = 0
    while True:
        o = d.find(b'\x0f\x00\x00\x00', o)
        if o < 0 or o + 24 > len(d):
            return
        kind, size, stamp, kind2, size2, stamp2 = struct.unpack_from('<IIIIII', d, o)
        row = None
        if kind2 == 1 and stamp == stamp2 and stamp and o + 12 + size <= len(d) and 16 <= size2 <= size - 12:
            try:
                row = parse(d, o + 24, size2, stamp)
            except (struct.error, IndexError):
                row = None
        if row:
            yield (o,) + row
            o += 12 + size
        else:
            o += 1


def parse(d, p, ss, stamp):
    end = p + ss
    fmt, ntri, nv, nmorph = struct.unpack_from('<IIII', d, p)
    p += 16
    if nv == 0 or nv > 65535 or nmorph != 1 or ntri > 200000 or fmt & 0x01000000:
        return None
    version = ((stamp >> 14) & 0x3ff00) + 0x30000 | ((stamp >> 16) & 0x3f) if stamp & 0xffff0000 else stamp << 8
    if version < 0x34000:
        p += 12
    if fmt & 8:
        p += nv * 4
    sets = (fmt >> 16) & 0xff or (2 if fmt & 0x80 else 1 if fmt & 4 else 0)
    p += sets * nv * 8 + ntri * 8
    sphere = struct.unpack_from('<4f', d, p)
    p += 16
    has_verts, has_normals = struct.unpack_from('<II', d, p)
    p += 8
    if has_verts != 1 or has_normals > 1 or p + nv * 12 * (1 + has_normals) != end:
        return None
    cx, cy, cz, _ = sphere
    far = 0.0
    for i in range(nv):
        x, y, z = struct.unpack_from('<3f', d, p + 12 * i)
        far = max(far, (x - cx) ** 2 + (y - cy) ** 2 + (z - cz) ** 2)
    return nv, fmt, sphere, math.sqrt(far)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--iso', default=str(ISO))
    ap.add_argument('--ratio', type=float, default=64.0)
    ap.add_argument('--absurd', type=float, default=1e6)
    ap.add_argument('--out', default='build/sphere_census.txt')
    args = ap.parse_args()
    lines, per_file = [], defaultdict(lambda: [0, 0, 0])
    total = flagged = absurd = files = 0
    for path, data in iso_files(args.iso):
        files += 1
        for off, nv, fmt, sphere, far in geometry_spheres(data):
            total += 1
            r = sphere[3]
            bad_abs = not (r < args.absurd)
            bad_ratio = far > 0 and r >= args.ratio * far
            per_file[path][0] += 1
            if bad_abs or bad_ratio:
                flagged += 1
                absurd += bad_abs
                per_file[path][1] += 1
                per_file[path][2] += bad_abs
                lines.append(f'{path} +0x{off:x} v{nv} flags {fmt & 0xff:02x} sphere {sphere[0]:.1f} {sphere[1]:.1f} {sphere[2]:.1f} '
                             f'r {r:.4g} farthest {far:.1f}{" ABSURD" if bad_abs else ""}')
    summary = [f'{files} files, {total} one-target geometries, {flagged} with r >= {args.ratio:g} x farthest vertex or '
               f'>= {args.absurd:g} ({absurd} of them >= {args.absurd:g})', 'per file (geometries, flagged, absurd):']
    summary += [f'  {p}: {n} {f} {a}' for p, (n, f, a) in sorted(per_file.items()) if f]
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_text('\n'.join(summary + [''] + lines) + '\n')
    print('\n'.join(summary[:1]))
    print('written', args.out)


if __name__ == '__main__':
    main()
