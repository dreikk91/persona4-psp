"""Replay a recorded battle camera (p4_camlog) over the world-packet rules of port/static_world.h, b593 against b594.

  python -I tools/guard_rules.py camlog.bin [--every 4] [--run 8]

Per frame: run boxes crossing the band, vertices the crossing runs classify, triangles cut on the CPU. Safety, on the
exact (float64) geometry, must be 0: a triangle skipped that could show, and a triangle given to the GE uncut with a
corner behind the eye or past the guard band that is not wholly outside the screen. Geometry is the ISO's (cached next
to camlog.bin by guard_offline.py); the PSP's s16 positions round it by 1/8 unit at most.
"""
import argparse
import sys
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
from psp_disc import ISO  # noqa: E402
from guard_offline import find_geometry, load_camlog, sequential, GUARD  # noqa: E402

F = np.float32
SIDES = np.array([[-1, 0], [1, 0], [0, -1], [0, 1]], F)  # k w - x, + x, - y, + y


def side_values(clip, k):
    return clip[..., 3:4] * F(k) + clip[..., :1] * SIDES[:, 0] + clip[..., 1:2] * SIDES[:, 1]


def old_boxes(corners, near):
    """p4_static_screen, near_clip 1, no clip_area: 0 out, 1 edge/inside, 3 clip; corners (n, 8, 4)"""
    x, y, w = corners[..., 0], corners[..., 1], corners[..., 3]
    eps = (abs(x) + abs(y) + abs(w) + 1) * F(1e-4)
    z = w + eps
    out = np.stack([x > z, x < -z, y > z, y < -z, z < near], -1).all(1).any(1)
    unsafe = ((w - eps < near) | ((w > 0) & ((abs(x) > w * GUARD - eps) | (abs(y) > w * GUARD - eps)))).any(1)
    return np.where(out, 0, np.where(unsafe, 3, 1))


def new_boxes(lo, hi, m, near, gnear):
    """sw_boxes_vfpu"""
    c, h = np.c_[lo + hi, np.full(len(lo), 2, F)], np.c_[hi - lo, np.zeros(len(lo), F)]

    def extremes(q):  # q (4, planes): the plane coefficients of model space
        a = abs(q)
        return c @ q + h @ a, c @ q - h @ a
    s = side_values(m, 1.001)
    b = side_values(m, GUARD - 0.01)
    n = m[:, 3:4].copy()
    n[3] -= near
    smax, bmin, (nmax, nmin) = extremes(s)[0], extremes(b)[1], extremes(n)
    out = (smax < 0).any(1) | (nmax[:, 0] < 0)
    clip = (bmin < 0).any(1) | ((nmin[:, 0] < 0) & (not gnear))
    return np.where(out, 0, np.where(clip, 3, 1))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('camlog')
    ap.add_argument('--every', type=int, default=4)
    ap.add_argument('--run', type=int, default=8)
    args = ap.parse_args()
    atoms, frames = load_camlog(args.camlog)
    geo = find_geometry({a['key'] for a in atoms}, ISO, Path(args.camlog).with_suffix('.geom.pickle'))
    prep = {}
    for k, g in geo.items():
        tris = [np.array(t) for t in g['meshes'] if len(t)]
        runs = [t[r] for t in tris for r in sequential(len(t), args.run)]
        pos = g['positions']
        prep[k] = dict(pos=pos, runs=runs, lo=np.array([pos[r.reshape(-1)].min(0) for r in runs], F),
                       hi=np.array([pos[r.reshape(-1)].max(0) for r in runs], F))
    rows = defaultdict(list)
    for a in atoms:
        rows[a['atomic']].append(a)
    for rs in rows.values():
        rs.sort(key=lambda r: r['first'])
        for r, nxt in zip(rs, rs[1:] + [None]):
            r['last'] = nxt['first'] - 1 if nxt else len(frames) - 1
    modes = ('b593', 'box', 'box+codes', 'box+codes+gnear')
    tot = {m: Counter() for m in modes}
    nfr = 0
    for fi in range(0, len(frames), args.every):
        f, nfr = frames[fi], nfr + 1
        near = F(f['near'])
        for a in atoms:
            g = prep.get(a['key'])
            if g is None or not a['first'] <= fi <= a['last']:
                continue
            m64 = a['model'] @ f['vp']
            m = m64.astype(F)
            clip64 = np.c_[g['pos'], np.ones(len(g['pos']))] @ m64
            clip = np.c_[g['pos'].astype(F), np.ones(len(g['pos']), F)] @ m
            # exact facts a triangle: can it show, may the GE have it
            w = clip64[:, 3]
            s64 = np.c_[w - clip64[:, 0], w + clip64[:, 0], w - clip64[:, 1], w + clip64[:, 1], w - f['near']] < 0
            b64 = np.c_[GUARD * w - abs(clip64[:, 0]), GUARD * w - abs(clip64[:, 1])] < 0
            n_code = clip[:, 3] < near * F(1.001)
            band = side_values(clip, GUARD) < 0
            scr = side_values(clip, 1.001) < 0
            lo, hi = g['lo'], g['hi']
            corner = np.stack([np.c_[np.where(i & 1, hi[:, 0], lo[:, 0]), np.where(i & 2, hi[:, 1], lo[:, 1]),
                                     np.where(i & 4, hi[:, 2], lo[:, 2]), np.ones(len(lo), F)] @ m for i in range(8)], 1)
            verdicts = {'b593': old_boxes(corner, near), 'box': new_boxes(lo, hi, m, near, False)}
            verdicts['box+codes'] = verdicts['box']
            verdicts['box+codes+gnear'] = new_boxes(lo, hi, m, near, True)
            for mode in modes:
                t, verdict, gnear = tot[mode], verdicts[mode], mode.endswith('gnear')
                t['runs'] += len(verdict)
                for ri in np.flatnonzero(verdict != 1):
                    tri = g['runs'][ri]
                    visible = ~s64[tri].all(1).any(1)
                    if verdict[ri] == 0:
                        t['runs_out'] += 1
                        t['BAD_skipped'] += int(visible.sum())
                        continue
                    t['runs_crossing'] += 1
                    t['vertices'] += len(np.unique(tri))
                    nc, bd, sc = n_code[tri], band[tri], scr[tri]
                    behind = nc.all(1)
                    off = bd.all(1).any(1) | sc.all(1).any(1)
                    if 'codes' in mode:
                        skip = behind | (off & nc.any(1))
                        cut = ~behind & ~off & (bd.any((1, 2)) | (nc.any(1) & (not gnear)))
                        every = np.r_[nc.reshape(-1, 1).all(0), bd.reshape(-1, 4).all(0), sc.reshape(-1, 4).all(0)].any()
                        if every:
                            skip[:], cut[:] = True, False
                            t['runs_wholly_out'] += 1
                    else:
                        skip = behind
                        cut = ~behind & (nc.any(1) | (~off & bd.any((1, 2))))
                    raw = ~skip & ~cut
                    t['cut'] += int(cut.sum())
                    t['raw'] += int(raw.sum())
                    t['runs_all_raw'] += bool(raw.all())
                    t['BAD_skipped'] += int((skip & visible).sum())
                    t['BAD_raw'] += int((raw & visible & (b64[tri].any((1, 2)) | (w[tri] <= 0).any(1))).sum())
                edge = np.flatnonzero(verdict == 1)
                if len(edge):
                    tri = np.concatenate([g['runs'][i] for i in edge])
                    bad = ~s64[tri].all(1).any(1) & (b64[tri].any((1, 2)) | (w[tri] <= 0).any(1))
                    t['BAD_raw'] += int(bad.sum())
    print(f'{nfr} frames, {len(geo)} geometries, runs of {args.run}; per frame (BAD_*: totals over all frames)')
    keys = ('runs', 'runs_out', 'runs_crossing', 'vertices', 'runs_all_raw', 'runs_wholly_out', 'raw', 'cut', 'BAD_skipped', 'BAD_raw')
    print(f"{'':16s}" + ''.join(f'{m:>17s}' for m in modes))
    for k in keys:
        print(f'{k:16s}' + ''.join(f'{tot[m][k] if k.startswith("BAD") else tot[m][k] / nfr:17.1f}' for m in modes))


if __name__ == '__main__':
    main()
