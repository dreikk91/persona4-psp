"""Offline guard-band analysis of a recorded camera (port/camlog.h, p4_camlog): how much CPU clipping each batching
scheme would leave, for the static atomics the PSP drew, without adding a triangle.

  python -I tools/guard_offline.py camlog.bin [--iso ISO] [--every 4] [--cell 8] [--batch 64] [--chunk 8] [--json OUT]

camlog.bin (b536) holds each frame's view-projection (row vectors, as guard_matrix) and near plane, and each static
atomic's static pack key, model matrix and sphere. The geometry comes from the player's ISO, matched by the pack key
(tools/psp_static_pack.py key_for(source_bytes)); the matches are cached next to camlog.bin (.geom.pickle).

The guard test is port/clip.h's: in clip space w >= near and |x|, |y| <= GUARD * w (GUARD 8); the visible frustum is
|x|, |y| <= w. Per frame and atomic:
  - the atomic's sphere inside the guard band: drawn from its prepared list (no CPU work in any scheme);
  - the sphere wholly outside the visible frustum: culled;
  - otherwise "guarded", and each scheme splits its triangles into groups with a model-space box:
      A  current: runs of --chunk consecutive triangles (port/guard.h p4_guard_chunk), RenderWare body every frame;
      B  spatial cells: the mesh's triangles by an --cell x --cell grid over the geometry's two widest axes (reVC
         buildChunks), original order kept inside a cell, RenderWare body every frame;
      C  world packets, original order: runs of --batch triangles with boxes (psp_static_pack.py --world), no body;
      D  world packets, spatial: the cells of B cut into runs of at most --batch triangles, no body.
    A group whose box is inside the guard band is drawn as it is (A/B: through the GE without cutting; C/D: its prepared
    commands), outside the visible frustum is skipped, else its triangles are classified one by one ("tested") and
    those crossing the band are cut ("cut").
Order: B and D change the drawing order between cells inside a mesh (never across meshes/materials); the report
counts the meshes whose order changes, the ones that matter when the material blends.
"""
import argparse
import json
import math
import pickle
import struct
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
from psp_disc import ISO  # noqa: E402
from psp_strips import iso_files, geometries, mesh_triangles  # noqa: E402
from psp_static_pack import key_for, source_bytes  # noqa: E402

GUARD = 8.0
ATOM = struct.Struct('<I2I4I16f4f')
FRAME = struct.Struct('<If16f')
STATE = struct.Struct('<2I2B2x')


def load_camlog(path):
    data = Path(path).read_bytes()
    magic, version, natoms, nframes = struct.unpack_from('<4I', data)
    assert magic == 0x4c433450 and version in (1, 2), 'not a camlog.bin'
    at = 16
    atoms = []
    for i in range(natoms):
        v = ATOM.unpack_from(data, at)
        at += ATOM.size
        atoms.append(dict(index=i, atomic=v[0], key=(v[1], v[2]), nv=v[3], nm=v[4], lit=v[5], first=v[6],
                          model=np.array(v[7:23], np.float64).reshape(4, 4), sphere=np.array(v[23:27])))
        if version == 2:  # b898: the draw's states (port/camlog.h)
            atoms[-1].update(zip(('state', 'test', 'alpha_lo', 'alpha_hi'), STATE.unpack_from(data, at)))
            at += STATE.size
    frames = []
    for i in range(nframes):
        v = FRAME.unpack_from(data, at)
        at += FRAME.size
        frames.append(dict(frame=v[0], near=v[1], vp=np.array(v[2:18], np.float64).reshape(4, 4)))
    return atoms, frames


def find_geometry(keys, iso, cache):
    if cache.is_file():
        found = pickle.loads(cache.read_bytes())
        if keys <= set(found):
            return found
    found = {}
    for name, data in iso_files(iso):
        for g in geometries(data):
            if g['skin']:
                continue
            for lit in (0, 1) if g['normals'] else (0,):
                k = key_for(source_bytes(g, lit))
                if k in keys and k not in found:
                    pos = np.frombuffer(g['verts'], np.float32).reshape(-1, 3).astype(np.float64)
                    found[k] = dict(path=name, positions=pos, meshes=[mesh_triangles(m, g['strip']) for m in g['meshes']])
        if keys <= set(found):
            break
    cache.write_bytes(pickle.dumps(found))
    return found


def boxes_of(pos, tris, groups):
    """model-space AABB corners (8 x 3) of each group (a list of triangle index lists)"""
    out = []
    for grp in groups:
        v = pos[np.array([tris[t] for t in grp]).reshape(-1)]
        lo, hi = v.min(0), v.max(0)
        out.append(np.array([[hi[0] if c & 1 else lo[0], hi[1] if c & 2 else lo[1], hi[2] if c & 4 else lo[2]] for c in range(8)]))
    return out


def sequential(n, size):
    return [list(range(i, min(i + size, n))) for i in range(0, n, size)]


def spatial(pos, tris, cells, cap=None):
    """reVC buildChunks over the two widest axes; inside a cell the original order; cap: cut cells into runs"""
    allv = pos[np.array(tris).reshape(-1)]
    lo, hi = allv.min(0), allv.max(0)
    ext = hi - lo
    ax = np.argsort(ext)[::-1][:2]
    size = max(ext[ax[0]], ext[ax[1]]) / cells or 1.0
    cell_of = defaultdict(list)
    for t, tri in enumerate(tris):
        c = pos[list(tri)].mean(0)
        gx = min(cells - 1, max(0, int((c[ax[0]] - lo[ax[0]]) / size)))
        gy = min(cells - 1, max(0, int((c[ax[1]] - lo[ax[1]]) / size)))
        cell_of[gy * cells + gx].append(t)
    groups = [cell_of[k] for k in sorted(cell_of)]
    if cap:
        groups = [g[i:i + cap] for g in groups for i in range(0, len(g), cap)]
    order_changed = [t for g in groups for t in g] != list(range(len(tris)))
    return groups, order_changed


def outcodes(clip, near):
    """bit 0 behind near, 1-4 outside the guard sides, 5-8 outside the visible sides"""
    x, y, w = clip[..., 0], clip[..., 1], clip[..., 3]
    code = (w < near).astype(np.int32)
    code |= (x > GUARD * w) << 1 | (x < -GUARD * w) << 2 | (y > GUARD * w) << 3 | (y < -GUARD * w) << 4
    code |= (x > w) << 5 | (x < -w) << 6 | (y > w) << 7 | (y < -w) << 8
    return code


def sphere_class(model, sphere, vp, near):
    """0 inside the guard band, 2 outside the visible frustum, 1 otherwise (port/guard.h guard_sphere_inside)"""
    m = model @ vp
    c = np.append(sphere[:3], 1.0) @ m
    r = sphere[3]
    planes = [((0, 0, 0, 1), -near)]
    gside = [((-1, 0, 0, GUARD), 0), ((1, 0, 0, GUARD), 0), ((0, -1, 0, GUARD), 0), ((0, 1, 0, GUARD), 0)]
    vside = [((-1, 0, 0, 1), 0), ((1, 0, 0, 1), 0), ((0, -1, 0, 1), 0), ((0, 1, 0, 1), 0)]
    def dist(coef, off):
        coef = np.array(coef, np.float64)
        d = c @ coef + off
        g = m[:3] @ coef
        return d, r * math.sqrt(float(g @ g))
    inside = all(d > rr for d, rr in (dist(*p) for p in planes + gside))
    if inside:
        return 0
    if any(d < -rr for d, rr in (dist(*p) for p in planes + vside)):
        return 2
    return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('camlog')
    ap.add_argument('--iso', type=Path, default=ISO)
    ap.add_argument('--every', type=int, default=4, help='analyse every Nth recorded frame')
    ap.add_argument('--cell', type=int, default=8)
    ap.add_argument('--batch', type=int, default=64)
    ap.add_argument('--chunk', type=int, default=8)
    ap.add_argument('--json')
    args = ap.parse_args()
    atoms, frames = load_camlog(args.camlog)
    keys = {a['key'] for a in atoms}
    geo = find_geometry(keys, args.iso, Path(args.camlog).with_suffix('.geom.pickle'))
    print(f'{len(atoms)} atomics ({len(keys)} geometries, {sum(k in geo for k in keys)} found in the ISO), '
          f'{len(frames)} frames, every {args.every}')
    prep = {}
    for k, g in geo.items():
        pos, meshes = g['positions'], g['meshes']
        mp = []
        for tris in meshes:
            if not tris:
                continue
            sB, chB = spatial(pos, tris, args.cell)
            sD, _ = spatial(pos, tris, args.cell, args.batch)
            schemes = {'A': sequential(len(tris), args.chunk), 'B': sB, 'C': sequential(len(tris), args.batch), 'D': sD}
            mp.append(dict(tris=np.array(tris), boxes={s: boxes_of(pos, tris, gr) for s, gr in schemes.items()},
                           groups=schemes, reorder=chB))
        prep[k] = dict(path=g['path'], pos=pos, meshes=mp, ntris=sum(len(m['tris']) for m in mp))
    # a row holds from the frame its atomic was first seen with that matrix until the same atomic shows another one
    by_atomic = defaultdict(list)
    for a in atoms:
        by_atomic[a['atomic']].append(a)
    for rows in by_atomic.values():
        rows.sort(key=lambda r: r['first'])
        for r, nxt in zip(rows, rows[1:] + [None]):
            r['last'] = nxt['first'] - 1 if nxt else len(frames) - 1
    names = 'ABCD'
    tot = {s: defaultdict(float) for s in names}
    per_geo = defaultdict(lambda: defaultdict(float))
    nfr = 0
    for fi in range(0, len(frames), args.every):
        f = frames[fi]
        nfr += 1
        vp, near = f['vp'], f['near']
        for a in atoms:
            g = prep.get(a['key'])
            if g is None or not a['first'] <= fi <= a['last']:
                continue
            cls = sphere_class(a['model'], a['sphere'], vp, near)
            if cls != 1:
                continue
            m = a['model'] @ vp
            clip = np.c_[g['pos'], np.ones(len(g['pos']))] @ m
            code = outcodes(clip, near)
            for s in names:
                t = tot[s]
                t['guarded_atoms'] += 1
                before = t['tris_tested']
                for mesh in g['meshes']:
                    tcode = code[mesh['tris']]  # (ntri, 3)
                    for grp, box in zip(mesh['groups'][s], mesh['boxes'][s]):
                        bc = outcodes(np.c_[box, np.ones(8)] @ m, near)
                        if not np.bitwise_or.reduce(bc) & 0x1F:
                            t['groups_inside'] += 1
                            t['tris_inside'] += len(grp)
                        elif np.bitwise_and.reduce(bc) & 0x1E1:
                            t['groups_culled'] += 1
                            t['tris_culled'] += len(grp)
                        else:
                            t['groups_tested'] += 1
                            t['tris_tested'] += len(grp)
                            gc = tcode[grp]
                            anyb = np.bitwise_or.reduce(gc, axis=1)
                            allb = np.bitwise_and.reduce(gc, axis=1)
                            dropped = (allb & 0x1E1) != 0
                            cut = ((anyb & 0x1F) != 0) & ~dropped
                            t['tris_cut'] += int(cut.sum())
                            t['tris_dropped'] += int(dropped.sum())
                            if s == 'A':
                                per_geo[a['key']]['cut'] += int(cut.sum())
                if s == 'A':
                    per_geo[a['key']]['calls'] += 1
                    per_geo[a['key']]['tested'] += t['tris_tested'] - before
    print(f'\nper analysed frame ({nfr} frames); A/B also take the RenderWare body for every guarded atomic, C/D do not')
    cols = ['guarded_atoms', 'groups_inside', 'groups_tested', 'groups_culled', 'tris_inside', 'tris_tested', 'tris_cut',
            'tris_dropped', 'tris_culled']
    print(f"{'':16s}" + ''.join(f'{s:>10s}' for s in names))
    for c in cols:
        print(f'{c:16s}' + ''.join(f'{tot[s][c] / max(nfr, 1):10.1f}' for s in names))
    reorder = sum(m['reorder'] for g in prep.values() for m in g['meshes'])
    meshes = sum(len(g['meshes']) for g in prep.values())
    print(f'\nmeshes whose triangle order B/D change: {reorder} of {meshes}')
    print('\nheaviest guarded geometries under A (per analysed frame):')
    rows = sorted(per_geo.items(), key=lambda kv: -kv[1]['tested'])[:12]
    for k, v in rows:
        g = prep[k]
        print(f"  {g['path']}: {len(g['pos'])} v {g['ntris']} tris, rows {sum(1 for a in atoms if a['key'] == k)}, guarded {v['calls'] / nfr:.2f}/frame, "
              f"tested {v['tested'] / nfr:.0f}, cut {v['cut'] / nfr:.0f}")
    if args.json:
        Path(args.json).write_text(json.dumps({s: {c: tot[s][c] / max(nfr, 1) for c in cols} for s in names}, indent=2))


if __name__ == '__main__':
    main()
