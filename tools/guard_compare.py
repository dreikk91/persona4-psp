"""Compare ways to spare the CPU guard cut, over a recorded camera (port/camlog.h p4_camlog, profiling build).

  python -I tools/guard_compare.py camlog.bin... [--every 4] [--reuse] [--no-exact]

Each scheme is a grouping of a mesh's triangles into runs and a rule for a run whose box crosses the guard band:
  grouping  8/16/32: windows of so many triangles over the retail strip (psp_static_pack.py strip_windows);
            tight: windows of 8 whose box leaves out the vertices only the joins' zero-area triangles use (the pack since b896)
            clusterN: compact groups of N (psp_static_pack.py --regroup, but with no pair's order kept: its lower bound)
            floorN: cluster8 after every edge of a level triangle over N units is halved until none is left (no cracks)
  rule      cut: today's, every vertex classified (static_world_raw)
            near: uncut when the longest edge L * K <= 7 * near (p4_guard_safe's idea, a run instead of a geometry)
            depth: the same with the run's own nearest depth in place of near: L * K <= 7 * max(near, w_min)
            box: as depth, with the box's size in place of L (nothing new to store in the pack)
Why a run that passes needs no cut (K = max over the signs of |cx +- cw|, |cy +- cw|, cx, cy, cw the x, y, w columns of
model * view * projection without the translation; so K holds the FOV, the aspect and the model's scale):
  P a visible point of the triangle (|x_P| <= w_P), Q a point the GE keeps after its own near clip (w_Q >= wn), D = Q - P
  in model space, |D| <= L. x_Q - w_Q = (x_P - w_P) + D.(cx - cw) <= L K, the same for -x, y, -y. So
  |x_Q / w_Q| <= 1 + L K / wn <= 8: inside the GE's window (8.53 by 15.06), as today's band (GUARD 8). Two kept points
  on the two sides of the axis are at most L K / wn <= 7 (x 136 px) apart, on one side 15.06 (x 136): both under 2730 px.
  A triangle with no visible point may be dropped whole.
The tool also checks it on every triangle sent uncut (BAD, must be 0): the near-clipped polygon in float64.
'near crossed': runs passed with a corner behind the near plane: these alone rely on the GE's own near clip.
--reuse: how often a packet's run list could stand for the next frame, with the frustum widened by a factor.
"""
import argparse
import math
import pickle
import sys
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
from psp_disc import ISO  # noqa: E402
from psp_strips import iso_files, geometries  # noqa: E402
import psp_static_pack as pack  # noqa: E402
from guard_offline import load_camlog, sphere_class  # noqa: E402

GUARD, LIMIT = 8.0, 7.0
BOX, CROSS, VERTEX, CUT = 1.8, 4.0, 0.42, 30.0  # us on the PSP, from the phases of b597 (docs/guard_offline.md), timers included
WINDOW_X, WINDOW_Y, TALL = 2048 / 240, 2048 / 136, 2730 / 136


def find_geometry(keys, iso, cache):
    found = pickle.loads(cache.read_bytes()) if cache.is_file() else {}
    if keys <= set(found):
        return found
    for name, data in iso_files(iso):
        for g in geometries(data):
            if g['skin']:
                continue
            for lit in (0, 1) if g['normals'] else (0,):
                k = pack.key_for(pack.source_bytes(g, lit))
                if k in keys and k not in found:
                    found[k] = dict(path=name, pos=np.frombuffer(g['verts'], np.float32).reshape(-1, 3).astype(np.float64),
                                    meshes=[list(m) for m in g['meshes']], strip=g['strip'])
        if keys <= set(found):
            break
    for k in keys - set(found):
        found[k] = None
    cache.write_bytes(pickle.dumps(found))
    return found


def edges(pos, tri):
    p = pos[tri]
    return np.sqrt(((p - np.roll(p, 1, 1)) ** 2).sum(-1)).max(1) if len(tri) else np.zeros(0)


def real(tri):
    return (tri[:, 0] != tri[:, 1]) & (tri[:, 1] != tri[:, 2]) & (tri[:, 0] != tri[:, 2])


def windows(order, strip, size):
    """psp_static_pack.py strip_windows for any size"""
    if not strip:
        return [(i, min(size * 3, len(order) - i)) for i in range(0, len(order), size * 3)]
    n, out, s = len(order) - 2, [], 0
    while s < n:
        e, count = s, 0
        while e < n:
            a, b, c = order[e:e + 3]
            count += a != b and b != c and a != c
            if count == size or (size == 8 and e - s + 1 >= pack.WINDOW_POSITIONS - 1):
                break
            e += 1
        e = max(s, min(e, n - 1))
        if not e & 1 and e < n - 1:
            e += 1
        out.append((s, e - s + 3))
        s = e + 1
    return out


def level_split(pos, meshes, limit):
    """every edge over limit of a level triangle halved in all triangles that hold it, until none is left"""
    pos = [tuple(p) for p in pos]
    ident = {}
    place = [ident.setdefault(p, i) for i, p in enumerate(pos)]
    key = lambda a, b: (min(place[a], place[b]), max(place[a], place[b]))
    level = {}

    def flat(t):
        a, b, c = (np.array(pos[v]) for v in t)
        n = np.cross(b - a, c - a)
        return abs(n[1]) > 0.8 * (np.linalg.norm(n) or 1)
    meshes = [[(t, flat(t)) for t in m] for m in meshes]
    for _ in range(12):
        cut = {key(a, b) for m in meshes for t, f in m if f for a, b in zip(t, t[1:] + t[:1]) if math.dist(pos[a], pos[b]) > limit}
        if not cut:
            break
        mids = {}

        def mid(a, b):  # one per vertex pair (its UVs), the same place for all
            if (a, b) not in mids and (b, a) not in mids:
                mids[a, b] = len(pos)
                pos.append(tuple((x + y) / 2 for x, y in zip(pos[a], pos[b])))
                place.append(ident.setdefault(pos[-1], len(pos) - 1))
            return mids.get((a, b), mids.get((b, a)))
        new = []
        for m in meshes:
            out = []
            for t, f in m:
                e = [key(a, b) in cut for a, b in zip(t, t[1:] + t[:1])]
                if not any(e):
                    out.append((t, f))
                    continue
                while sum(e) in (1, 2) and not (e[0] and (sum(e) == 1 or e[1])):
                    t, e = t[1:] + t[:1], e[1:] + e[:1]
                a, b, c = t
                if sum(e) == 1:
                    d = mid(a, b)
                    part = [(a, d, c), (d, b, c)]
                elif sum(e) == 2:
                    d, k = mid(a, b), mid(b, c)
                    part = [(d, b, k), (a, d, k), (a, k, c)]
                else:
                    d, k, h = mid(a, b), mid(b, c), mid(c, a)
                    part = [(a, d, h), (d, b, k), (d, k, h), (h, k, c)]
                out += [(q, f) for q in part]
            new.append(out)
        meshes = new
    return np.array(pos), [[t for t, _ in m] for m in meshes]


def mesh_runs(g, how, pos, order, all_t):
    """[(vertices sent, is a strip, triangles, the vertices its box holds)] of one mesh"""
    out, strip = [], g['strip'] == 1
    if how.startswith(('cluster', 'floor')):
        t = [tuple(int(v) for v in x) for x in all_t[real(all_t)]]
        if not t:
            return out
        order, wins = pack.cluster_strip(*pack.compact_groups(t, [tuple(p) for p in pos], int(how[7:] or 8) if how[0] == 'c' else 8))
        order = np.array(order)
        all_t, strip = np.lib.stride_tricks.sliding_window_view(order, 3), True
    else:
        wins = windows(order.tolist(), strip, int(how) if how.isdigit() else 8)
    for s, n in wins:
        t = all_t[s:s + n - 2] if strip else all_t[s // 3:(s + n) // 3]
        v = order[s:s + n]
        if not how.isdigit() and real(t).any():
            v = t[real(t)].reshape(-1)
        out.append((n, strip, t, v))
    return out


def group(g, how):
    """runs of one geometry: arrays over runs and over their triangles"""
    pos, rows, tris, local, verts = g['pos'], [], [], [], []
    meshes = []
    for mi, order in enumerate(g['meshes']):
        order = np.array(order)
        if len(order) >= 3:
            t = np.lib.stride_tricks.sliding_window_view(order, 3).copy() if g['strip'] == 1 else order.reshape(-1, 3)
            if g['strip'] == 1:
                t[1::2] = t[1::2][:, [1, 0, 2]]  # the odd ones wound the other way
            meshes.append((mi, order, t))
    if how.startswith('floor'):
        pos, parts = level_split(pos, [[tuple(int(v) for v in x) for x in t[real(t)]] for _, _, t in meshes], float(how[5:]))
        meshes = [(m[0], None, np.array(p).reshape(-1, 3)) for m, p in zip(meshes, parts)]
    for at, (_, order, all_t) in enumerate(meshes):
        for i, (n, strip, t, v) in enumerate(mesh_runs(g, how, pos, order, all_t)):
            rows.append((at, n, strip, i))
            tris.append(t), local.append(np.arange(len(t))), verts.append(v)
    n = len(rows)
    if not n:
        return None
    owner = np.repeat(np.arange(n), [len(t) for t in tris])
    vowner = np.repeat(np.arange(n), [len(v) for v in verts])
    tri, verts = np.concatenate(tris), np.concatenate(verts)
    lo, hi = np.full((n, 3), np.inf), np.full((n, 3), -np.inf)
    np.minimum.at(lo, vowner, pos[verts]), np.maximum.at(hi, vowner, pos[verts])
    ok = real(tri)
    edge = np.zeros(n)
    length = np.where(ok, edges(pos, tri), 0)
    np.maximum.at(edge, owner, length)
    rows = np.array(rows)
    return dict(n=n, mesh=rows[:, 0], count=rows[:, 1], strip=rows[:, 2].astype(bool), lo=lo, hi=hi, edge=edge, tri=tri, owner=owner,
                local=np.concatenate(local), verts=verts, vowner=vowner, real=ok, length=length, pos=pos, merge=True,
                first=np.r_[True, rows[1:, 0] != rows[:-1, 0]], ntri=int(ok.sum()))


def extremes(r, q):
    c, h = np.c_[(r['lo'] + r['hi']) / 2, np.ones(r['n'])], np.c_[(r['hi'] - r['lo']) / 2, np.zeros(r['n'])]
    a = abs(q)
    return c @ q + h @ a, c @ q - h @ a


def planes(m, k, kw=None):
    """k w - x, k w + x, ... as columns"""
    w = m[:, 3] * k
    return np.stack([w - m[:, 0], w + m[:, 0], w - m[:, 1], w + m[:, 1]], 1)


def scale_k(m):
    c = m[:3]
    return max(np.linalg.norm(c[:, a] + s * c[:, 3]) for a in (0, 1) for s in (1, -1))


def bad_triangles(clip, tri, near):
    """visible triangles whose kept polygon leaves the GE's window or is too tall; clip (vertices, 4) float64"""
    p = clip[tri]
    w = p[..., 3]
    out = np.stack([p[..., 0] > w, p[..., 0] < -w, p[..., 1] > w, p[..., 1] < -w, w < near], -1).all(1)
    visible = ~out.any(1)
    pts = [p[:, k] for k in range(3)]
    keep = [w[:, k] >= near for k in range(3)]
    for k in range(3):
        a, b = p[:, k], p[:, (k + 1) % 3]
        d = b[:, 3] - a[:, 3]
        t = np.where(d != 0, (near - a[:, 3]) / np.where(d == 0, 1, d), 0)
        pts.append(a + (b - a) * t[:, None])
        keep.append((a[:, 3] >= near) != (b[:, 3] >= near))
    pts, keep = np.stack(pts, 1), np.stack(keep, 1)
    ww = np.where(keep, pts[..., 3], 1.0)
    x, y = np.where(keep, pts[..., 0] / ww, 0), np.where(keep, pts[..., 1] / ww, 0)
    ymax = np.where(keep, y, -np.inf).max(1)
    ymin = np.where(keep, y, np.inf).min(1)
    window = (abs(x) > WINDOW_X).any(1) | (abs(y) > WINDOW_Y).any(1)
    tall = (ymax - ymin > TALL) & ~window  # wholly in the window, still too tall: wrong even when unseen
    return int((visible & window).sum() + tall.sum()), float(np.maximum(abs(x), abs(y))[visible].max(initial=0))


def frame_scheme(t, r, rule, m, clip, near, exact, cut_seen, name):
    s, b = planes(m, 1.001), planes(m, GUARD - 0.01)
    nq = m[:, 3].copy()
    nq[3] -= near
    smax, bmin = extremes(r, s)[0], extremes(r, b)[1]
    nmax, nmin = extremes(r, nq)
    out = (smax < 0).any(1) | (nmax < 0)
    clipped = ~out & ((bmin < 0).any(1) | (nmin < 0))
    t['runs'] += r['n']
    t['crossing'] += int(clipped.sum())
    passed = np.zeros(r['n'], bool)
    if rule != 'cut':
        k = scale_k(m)
        wn = near if rule == 'near' else near + np.maximum(0, nmin)
        if rule == 'box':
            e = r['hi'] - r['lo']
            c = m[:3]
            reach = np.max([e @ abs(c[:, a] + sg * c[:, 3]) for a in (0, 1) for sg in (1, -1)], 0)
        else:
            reach = r['edge'] * k
        passed = clipped & (reach <= LIMIT * wn)
        t['passed'] += int(passed.sum())
        t['near crossed'] += int((passed & (nmin < 0)).sum())
        if exact and passed.any():
            sel = passed[r['owner']] & r['real']
            bad, far = bad_triangles(clip, r['tri'][sel], near)
            t['BAD'] += bad
            t['far'] = max(t['far'], far)
    todo = clipped & ~passed
    whole = ~out & ~todo
    raw_v = raw_r = 0
    if todo.any():
        t['checked'] += int(todo.sum())
        t['vertices'] += int(r['count'][todo].sum())
        vs = todo[r['vowner']]
        n1 = near * 1.001
        w = clip[:, 3]
        band = np.stack([GUARD * w - clip[:, 0], GUARD * w + clip[:, 0], GUARD * w - clip[:, 1], GUARD * w + clip[:, 1]], 1) < 0
        scr = np.stack([1.001 * w - clip[:, 0], 1.001 * w + clip[:, 0], 1.001 * w - clip[:, 1], 1.001 * w + clip[:, 1]], 1) < 0
        code = np.c_[w < n1, band, scr]
        every = np.ones((r['n'], 9), bool)
        np.logical_and.at(every, r['vowner'][vs], code[r['verts'][vs]])
        gone = todo & every.any(1)
        t['gone'] += int(gone.sum())
        by_near, by_side = todo & (nmin < 0), todo & (bmin < 0).any(1)
        t['near only'] += int((by_near & ~by_side).sum())
        t['side only'] += int((by_side & ~by_near).sum())
        ts = np.flatnonzero((todo & ~gone)[r['owner']])
        c = code[r['tri'][ts]]
        and_, or_ = c.all(1), c.any(1)
        skip = and_[:, 0] | (and_.any(1) & or_[:, 0])
        cut = ~skip & ~and_.any(1) & or_[:, :5].any(1)
        raw = ~skip & ~cut
        own, loc = r['owner'][ts], r['local'][ts]
        prev = np.r_[False, (own[1:] == own[:-1]) & ~raw[:-1]]
        wind = raw & prev & (loc & 1 == 1) & r['strip'][own]
        cut, raw = cut | wind, raw & ~wind
        notraw = np.zeros(r['n'], bool)
        notraw[own[~raw]] = True
        whole = whole | (todo & ~gone & ~notraw)
        t['uncut'] += int((todo & ~gone & ~notraw).sum())
        mixed = notraw[own]
        kind = np.where(raw, 1, np.where(cut, 2, 0))
        start = mixed & np.r_[True, (kind[1:] != kind[:-1]) | (own[1:] != own[:-1])]
        t['words'] += 4 * int((start & (kind == 1)).sum()) + 8 * int((start & (kind == 2)).sum())
        raw_v = int((mixed & raw).sum() + 2 * (start & (kind == 1)).sum())
        real_cut = cut & r['real'][ts]
        t['cut'] += int(real_cut.sum())
        t['cut runs'] += len(np.unique(own[real_cut]))
        if cut_seen is not None:
            ids = r['tri'][ts][real_cut]
            cut_seen.update(map(lambda x: (name, tuple(sorted(x))), ids.tolist()))
    joined = np.r_[False, whole[:-1]] & whole & ~r['first'] if r['merge'] else np.zeros(r['n'], bool)
    ranges = int((whole & ~joined).sum())
    t['ranges'] += ranges
    t['words'] += 4 * ranges + len(np.unique(r['mesh'][whole | todo]))
    t['GE vertices'] += int(r['count'][whole].sum() - 2 * joined.sum()) + raw_v + 6 * 0
    return whole, todo


def rows_of(atoms, nframes):
    rows = defaultdict(list)
    for a in atoms:
        rows[a['atomic']].append(a)
    for rs in rows.values():
        rs.sort(key=lambda r: r['first'])
        for r, nxt in zip(rs, rs[1:] + [None]):
            r['last'] = nxt['first'] - 1 if nxt else nframes - 1


SCHEMES = [('8', 'cut'), ('8', 'near'), ('8', 'depth'), ('8', 'box'), ('16', 'cut'), ('32', 'depth'), ('tight', 'cut'), ('tight', 'depth'),
           ('cluster8', 'cut'), ('cluster8', 'depth'), ('cluster12', 'depth'), ('cluster16', 'depth'), ('cluster24', 'depth')]


def reuse(atoms, frames, prep, wides):
    """a packet's list of run verdicts, made for a frustum wide times larger, used until the camera leaves it"""
    print('  reuse of a run list between frames (rule depth, 8 triangles a run): share of guarded packets a frame')
    for wide in wides:
        t, kept = Counter(), {}
        for fi, f in enumerate(frames):
            for a in atoms:
                r = prep[a['key']]['8'] if prep.get(a['key']) else None
                if r is None or not a['first'] <= fi <= a['last']:
                    continue
                if sphere_class(a['model'], a['sphere'], f['vp'], f['near']) != 1:
                    kept.pop(a['index'], None)
                    continue
                m, near = a['model'] @ f['vp'], f['near']
                t['packets'] += 1
                t['runs'] += r['n']
                lo, hi = r['lo'].min(0), r['hi'].max(0)
                c, h = np.r_[(lo + hi) / 2, 1], np.r_[(hi - lo) / 2, 0]
                old = kept.get(a['index'])
                s = planes(m, 1.001)
                if old:
                    d = np.c_[old['s'] - s, m[:, 3] - old['w']]  # widened old planes over the new ones; depth not less
                    if (c @ d - h @ abs(d) >= 0).all():
                        t['reused'] += 1
                        t['reused runs'] += r['n']
                        t['drawn'] += old['drawn']
                        t['exact'] += old['exact']
                        continue
                wp = planes(m, 1.001 * wide)
                room = (wide - 1) * near  # the same margin for the depth: a run must be safe that much nearer
                wq = m[:, 3].copy()
                wq[3] -= room
                nq = wq.copy()
                nq[3] -= near
                smax = extremes(r, wp)[0]
                nmax, nmin = extremes(r, nq)
                n0 = extremes(r, m[:, 3] - np.r_[0, 0, 0, near])[0]
                exact = ~((extremes(r, s)[0] < 0).any(1) | (n0 < 0))
                drawn = ~(smax < 0).any(1)
                bmin = extremes(r, planes(m, GUARD - 0.01))[1]
                risky = drawn & ((bmin < 0).any(1) | (nmin < 0)) & (r['edge'] * scale_k(m) > LIMIT * (near + np.maximum(0, nmin)))
                rec = dict(s=wp, w=wq, drawn=int(r['count'][drawn].sum()), exact=int(r['count'][exact].sum()))
                t['drawn'] += rec['drawn']
                t['exact'] += rec['exact']
                t['rebuilt'] += 1
                if risky.any():
                    t['has runs to cut'] += 1
                    kept.pop(a['index'], None)
                else:
                    kept[a['index']] = rec
        n = max(t['packets'], 1)
        print(f"    widened {wide:4.2f}: packets {t['packets'] / len(frames):6.1f} a frame, reused {100 * t['reused'] / n:5.1f}% "
              f"(runs {100 * t['reused runs'] / max(t['runs'], 1):5.1f}%), never reusable: runs to cut {100 * t['has runs to cut'] / n:5.1f}%, "
              f"vertices drawn {t['drawn'] / max(t['exact'], 1):5.2f} x")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('camlog', nargs='+')
    ap.add_argument('--every', type=int, default=4)
    ap.add_argument('--reuse', action='store_true')
    ap.add_argument('--no-exact', action='store_true')
    ap.add_argument('--floor', type=int, nargs='*', default=[], help='also split level triangles to these edges')
    args = ap.parse_args()
    schemes = SCHEMES + [(f'floor{n}', 'depth') for n in args.floor]
    for path in args.camlog:
        atoms, frames = load_camlog(path)
        geo = find_geometry({a['key'] for a in atoms}, ISO, Path(path).with_suffix('.cmp.pickle'))
        seen = Counter(k[0] for k in {(a['atomic'], a['model'].tobytes()) for a in atoms})
        moving = sum(n > 1 for n in seen.values())
        atoms = [a for a in atoms if seen[a['atomic']] == 1]  # a moving model's place is not known after its second row
        rows_of(atoms, len(frames))
        near = frames[0]['near']
        k_view = scale_k(np.vstack([frames[0]['vp'][:3], [0, 0, 0, 1]]))
        safe_edge = LIMIT * near / k_view
        prep = {k: {how: group(g, how) for how in dict(schemes)} if g else None for k, g in geo.items()}
        prep = {k: v for k, v in prep.items() if v and v['8']}
        tot = {s: Counter() for s in schemes}
        cut_seen = {s: set() for s in schemes}
        packets = nfr = 0
        for fi in range(0, len(frames), args.every):
            f, nfr = frames[fi], nfr + 1
            for a in atoms:
                g = prep.get(a['key'])
                if g is None or not a['first'] <= fi <= a['last'] or sphere_class(a['model'], a['sphere'], f['vp'], f['near']) != 1:
                    continue
                packets += 1
                m = a['model'] @ f['vp']
                for how, rule in schemes:
                    pos = g[how]['pos']
                    clip = np.c_[pos, np.ones(len(pos))] @ m
                    frame_scheme(tot[how, rule], g[how], rule, m, clip, f['near'], not args.no_exact, cut_seen[how, rule], a['key'])
        used = {a['key'] for a in atoms if a['key'] in prep}
        print(f'{path}: {nfr} frames of {len(frames)}, {len(used)} geometries of {len({a["key"] for a in atoms})}, near {near:.1f}, '
              f'an edge safe at any depth {safe_edge:.1f} (K {k_view:.3f}), guarded packets a frame {packets / nfr:.1f}, moving atomics left out {moving}')
        cols = ('runs', 'crossing', 'passed', 'near crossed', 'checked', 'side only', 'near only', 'gone', 'uncut', 'cut runs', 'cut', 'vertices', 'ranges', 'words', 'GE vertices')
        print(f"  {'a frame':14s}" + ''.join(f'{c:>13s}' for c in cols) + f"{'ever cut':>10s}{'BAD':>6s}{'far':>6s}{'disc tris':>11s}{'est us':>8s}")
        for s in schemes:
            t = tot[s]
            print(f"  {s[0] + ' ' + s[1]:14s}" + ''.join(f'{t[c] / nfr:13.1f}' for c in cols) +
                  f"{len(cut_seen[s]):10d}{t['BAD']:6d}{t['far']:6.2f}{sum(prep[k][s[0]]['ntri'] for k in used):11d}"
                  f"{(BOX * t['runs'] + CROSS * t['checked'] + VERTEX * t['vertices'] + CUT * t['cut']) / nfr:8.0f}")
        long = [max(math.dist(geo[k]['pos'][a], geo[k]['pos'][b]) for a, b in ((x, y), (y, z), (x, z))) for k, (x, y, z) in cut_seen['8', 'cut']]
        if long:
            print('  longest edge of the triangles ever cut, 0/10/50/90/100%:', *(f'{v:.0f}' for v in np.percentile(long, (0, 10, 50, 90, 100))))
        if args.reuse:
            reuse(atoms, frames, prep, (1.0, 1.1, 1.25, 1.5, 2.0))


if __name__ == '__main__':
    main()
