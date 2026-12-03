"""Compare what two PSP GE dumps (.ppdmp, port/ge_dump.h) ask of the GE: geometry, state, textures and fill.

  python -I tools/ge_dump_compare.py A.ppdmp B.ppdmp [--labels on,off] [--top 25] [--json OUT.json]

For each dump: draws (PRIM), vertices, triangles, BBOX/BJUMP tests; per draw the state the GE holds at the PRIM
(vertex type, texture format/size/levels/swizzle/filter/level mode, alpha test, blending, depth test/write, back-face
culling, fog, lighting, through mode) and a coverage estimate from a software walk of its triangles: fragments the
rasteriser produces inside the scissor (no culling applied, alpha test not evaluated), fragments that pass the depth
test against a w-buffer in draw order, and texels a pixel spans at level 0 (the texture area its UVs cover over its
screen area). Totals are then split by state group and by texture (address + size), A against B, so a change of
material state, mip use, culling, overdraw or plain geometry shows as a row. Estimates, not GE timing: the GE's own
time comes from the PSP (p4_exp_scissor sweep, hwperf).

Uses tools/ge_dump_tris.py for the command walk and vertex transform.
"""
import argparse
import json
import math
import struct
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
import ge_dump_tris as g  # noqa: E402

W, H = 480, 272
TPSM = {0: '565', 1: '5551', 2: '4444', 3: '8888', 4: 'T4', 5: 'T8', 6: 'T16', 7: 'T32', 8: 'DXT1', 9: 'DXT3', 10: 'DXT5'}
TBYTES = {0: 2, 1: 2, 2: 2, 3: 4, 4: 0.5, 5: 1, 6: 2, 7: 4, 8: 0.5, 9: 1, 10: 1}
PRIMS = {0: 'points', 1: 'lines', 2: 'linestrip', 3: 'tris', 4: 'strip', 5: 'fan', 6: 'sprites'}


def state_of(st):
    r = st.reg
    vt = r[0x12] & 0xFFFFFF
    tex = bool(r[0x1E] & 1)
    tsize = r[0xB8] & 0xFFFF
    tmode = r[0xC2] & 0xFFFFFF
    s = dict(vtype=vt, through=bool(vt >> 23 & 1), tex=tex,
             abe=bool(r[0x21] & 1), ate=bool(r[0x22] & 1), atst=r[0xDB] & 0xFFFF,
             zte=bool(r[0x23] & 1), ztst=r[0xDE] & 7, zwrite=not (r[0xE7] & 1),
             bce=bool(r[0x1D] & 1), face=r[0x9B] & 1, fog=bool(r[0x1F] & 1), lte=bool(r[0x17] & 1),
             blend=r[0xDF] & 0xFFFFFF)
    if tex:
        s.update(tpsm=r[0xC3] & 0xF, tw=1 << (tsize & 0xF), th=1 << (tsize >> 8 & 0xF),
                 levels=(tmode >> 16 & 7) + 1, swz=bool(tmode & 1), tflt=r[0xC6] & 0xFFFF, tlevel=r[0xC8] & 0xFFFFFF,
                 taddr=(r[0xA0] & 0xFFFFFF) | (r[0xA8] >> 16 & 0xF) << 24)
    return s


def group_key(s):
    if not s['tex']:
        t = 'untextured'
    else:
        t = (f"{TPSM.get(s['tpsm'], s['tpsm'])} L{s['levels']}{' swz' if s['swz'] else ' LIN'} flt{s['tflt']:x}"
             f" lvl{s['tlevel'] & 3}")
    pos = (s['vtype'] >> 7) & 3
    return (f"{'2D ' if s['through'] else ''}pos{['-', 's8', 's16', 'f32'][pos]} {t}"
            f"{' blend' if s['abe'] else ''}{' atest' if s['ate'] else ''}"
            f"{'' if s['zte'] else ' noZ'}{'' if s['zwrite'] else ' noZW'}{' cull' if s['bce'] else ''}"
            f"{' fog' if s['fog'] else ''}{' lit' if s['lte'] else ''}")


def uvs_of(st, vbuf, vpos, idxs, fields, stride, through):
    if 'tc' not in fields:
        return None
    o, size = fields['tc']
    sc = None if through or size == 4 else {1: 128.0, 2: 32768.0}
    su, sv = (g.f24(st.reg[0x48]) or 1.0, g.f24(st.reg[0x49]) or 1.0) if not through else (1.0, 1.0)
    ou, ov = (g.f24(st.reg[0x4A]), g.f24(st.reg[0x4B])) if not through else (0.0, 0.0)
    out = []
    for i in idxs:
        b0 = vpos + i * stride
        if b0 + stride > len(vbuf):
            out.append((0.0, 0.0))
            continue
        u, v = (g.read_num(vbuf, b0 + o + j * size, size, False, sc) for j in range(2))
        out.append((u * su + ou, v * sv + ov))
    return out


def strip_tris(prim, items):
    """triangles with GE winding (a strip's odd triangles flipped)"""
    if prim == 4:
        return [[items[i], items[i + 1], items[i + 2]] if i % 2 == 0 else [items[i + 1], items[i], items[i + 2]]
                for i in range(len(items) - 2)]
    if prim == 6:
        out = []
        for k in range(0, len(items) - 1, 2):
            (p0, a0), (p1, a1) = items[k], items[k + 1]
            if not p0 or not p1 or isinstance(p0[0], str) or isinstance(p1[0], str):
                continue
            (u0, v0), (u1, v1) = a0, a1
            q = [((p0[0], p0[1], p0[2]), (u0, v0)), ((p1[0], p0[1], p0[2]), (u1, v0)),
                 ((p1[0], p1[1], p0[2]), (u1, v1)), ((p0[0], p1[1], p0[2]), (u0, v1))]
            out += [[q[0], q[1], q[2]], [q[0], q[2], q[3]]]
        return out
    return g.triangles(prim, items)


def analyse(path, raster=True):
    version, cmds, buf = g.load(path)
    st = g.State()
    vbuf = ibuf = b''
    vpos = ipos = 0
    zb = np.full((H, W), np.inf, np.float32)
    cover = np.zeros((H, W), np.uint16)
    ys, xs = np.mgrid[0:H, 0:W].astype(np.float32) + 0.5
    draws, counts = [], defaultdict(int)
    for kind, size, ptr in cmds:
        data = buf[ptr:ptr + size]
        if kind == g.INIT:
            st.init(list(struct.unpack_from(f'<{size // 4}I', data)))
        elif kind == g.VERTICES:
            vbuf, vpos = data, 0
        elif kind == g.INDICES:
            ibuf, ipos = data, 0
        elif kind == g.REGISTERS:
            for (word,) in struct.iter_unpack('<I', data[:size // 4 * 4]):
                op = word >> 24
                if op != 0x04:
                    if op in (0x05, 0x09, 0x0A, 0x0B, 0x08):
                        counts[{5: 'bbox', 9: 'bjump', 0xA: 'call', 0xB: 'ret', 8: 'jump'}[op]] += 1
                    if op == 0x05:
                        counts['bbox_vertices'] += word & 0xFFFF
                    st.command(word)
                    continue
                n, prim = word & 0xFFFF, (word >> 16) & 7
                s = state_of(st)
                vt = st.reg[0x12]
                fields, stride, nw, wt = g.layout(vt)
                itype = (vt >> 11) & 3
                verts, _, ib = g.vertices(st, vbuf, vpos, n, ibuf, ipos)
                idxs = [ibuf[ipos + k] if itype == 1 else struct.unpack_from('<H', ibuf, ipos + 2 * k)[0] if itype == 2
                        else k for k in range(n)] if (itype == 0 or ipos + n * itype <= len(ibuf)) else list(range(n))
                uvs = uvs_of(st, vbuf, vpos, idxs, fields, stride, s['through']) if s['tex'] else None
                if itype:
                    ipos += ib
                else:
                    vpos += stride * n
                sx0, sy0 = st.reg[0xD4] & 0x3FF, st.reg[0xD4] >> 10 & 0x3FF
                sx1, sy1 = (st.reg[0xD5] & 0x3FF) + 1, (st.reg[0xD5] >> 10 & 0x3FF) + 1
                sx0, sy0, sx1, sy1 = max(sx0, 0), max(sy0, 0), min(sx1, W), min(sy1, H)
                items = list(zip(verts, uvs or [(0.0, 0.0)] * len(verts)))
                tris = strip_tris(prim, items)
                d = dict(index=len(draws), prim=prim, n=n, tris=len(tris), state=s, frags=0, passed=0, pos_area=0.0,
                         neg_area=0.0, texel_area=0.0, screen_area=0.0, behind=0, offscreen=0)
                for t in tris:
                    ps = [p for p, a in t]
                    if not all(p and not isinstance(p[0], str) for p in ps):
                        d['behind'] += 1
                        continue
                    (x0, y0, w0), (x1, y1, w1), (x2, y2, w2) = ps
                    area = ((x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)) / 2
                    if area > 0:
                        d['pos_area'] += area
                    else:
                        d['neg_area'] -= area
                    if uvs is not None and s['tex'] and area:
                        (u0, v0), (u1, v1), (u2, v2) = [a for p, a in t]
                        ta = abs((u1 - u0) * (v2 - v0) - (u2 - u0) * (v1 - v0)) / 2
                        if not s['through']:
                            ta *= s['tw'] * s['th']
                        d['texel_area'] += ta
                        d['screen_area'] += abs(area)
                    if not raster:
                        continue
                    minx, maxx = max(int(min(x0, x1, x2)), sx0), min(int(max(x0, x1, x2)) + 1, sx1)
                    miny, maxy = max(int(min(y0, y1, y2)), sy0), min(int(max(y0, y1, y2)) + 1, sy1)
                    if minx >= maxx or miny >= maxy:
                        d['offscreen'] += 1
                        continue
                    den = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2)
                    if abs(den) < 1e-9:
                        continue
                    X, Y = xs[miny:maxy, minx:maxx], ys[miny:maxy, minx:maxx]
                    l0 = ((y1 - y2) * (X - x2) + (x2 - x1) * (Y - y2)) / den
                    l1 = ((y2 - y0) * (X - x2) + (x0 - x2) * (Y - y2)) / den
                    l2 = 1 - l0 - l1
                    m = (l0 >= 0) & (l1 >= 0) & (l2 >= 0)
                    nfr = int(m.sum())
                    if not nfr:
                        continue
                    d['frags'] += nfr
                    if s['through'] or not s['zte']:
                        d['passed'] += nfr
                        cover[miny:maxy, minx:maxx][m] += 1
                        continue
                    q = l0 / w0 + l1 / w1 + l2 / w2
                    depth = 1 / np.maximum(q, 1e-12)
                    zz = zb[miny:maxy, minx:maxx]
                    ok = m & (depth <= zz * 1.0005)
                    d['passed'] += int(ok.sum())
                    cover[miny:maxy, minx:maxx][ok] += 1
                    if s['zwrite']:
                        zz[ok] = depth[ok]
                draws.append(d)
    counts['draws'] = len(draws)
    counts['vertices'] = sum(d['n'] for d in draws)
    counts['triangles'] = sum(d['tris'] for d in draws)
    return dict(path=str(path), version=version, counts=dict(counts), draws=draws, cover=cover)


def totals(rows):
    t = dict(draws=0, verts=0, tris=0, frags=0, passed=0, texbytes=0.0, texel_area=0.0, screen_area=0.0)
    for d in rows:
        s = d['state']
        t['draws'] += 1
        t['verts'] += d['n']
        t['tris'] += d['tris']
        t['frags'] += d['frags']
        t['passed'] += d['passed']
        t['texel_area'] += d['texel_area']
        t['screen_area'] += d['screen_area']
        if s['tex']:
            t['texbytes'] += d['frags'] * TBYTES.get(s['tpsm'], 2)
    return t


def fmt_row(name, a, b):
    def cell(t):
        if not t:
            return f"{'-':>5} {'-':>6} {'-':>6} {'-':>7} {'-':>7} {'-':>5}"
        dens = t['texel_area'] / t['screen_area'] if t['screen_area'] else 0
        return f"{t['draws']:5d} {t['verts']:6d} {t['tris']:6d} {t['frags']:7d} {t['passed']:7d} {dens:5.1f}"
    return f"{cell(a)} | {cell(b)} | {name}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('a')
    ap.add_argument('b')
    ap.add_argument('--labels', default='A,B')
    ap.add_argument('--top', type=int, default=25)
    ap.add_argument('--json')
    ap.add_argument('--cover', help='write A and B overdraw maps as PNG (OUT_a.png, OUT_b.png)')
    args = ap.parse_args()
    la, lb = args.labels.split(',')
    A, B = analyse(args.a), analyse(args.b)
    print(f"{la}: {A['path']}\n{lb}: {B['path']}\n")
    keys = sorted(set(A['counts']) | set(B['counts']))
    print(f"{'':16s} {la:>10s} {lb:>10s}")
    for k in keys:
        print(f"{k:16s} {A['counts'].get(k, 0):10d} {B['counts'].get(k, 0):10d}")
    for X, lab in ((A, la), (B, lb)):
        t = totals(X['draws'])
        three = [d for d in X['draws'] if not d['state']['through']]
        t3 = totals(three)
        blend = totals([d for d in three if d['state']['abe']])
        print(f"\n{lab}: fragments {t['frags']} (overdraw {t['frags'] / (W * H):.2f}x), depth-passed {t['passed']}"
              f" ({t['passed'] / (W * H):.2f}x); 3D {t3['frags']} frags / {t3['tris']} tris / {t3['verts']} verts;"
              f" blended 3D {blend['frags']} frags; texel bytes at level 0 {t['texbytes'] / 1e6:.2f} MB")
        cull = [d for d in three if d['state']['bce']]
        nocull = [d for d in three if not d['state']['bce']]
        print(f"   3D draws with culling {len(cull)} ({sum(d['frags'] for d in cull)} frags), without {len(nocull)}"
              f" ({sum(d['frags'] for d in nocull)} frags); triangles behind the camera {sum(d['behind'] for d in three)},"
              f" wholly off screen {sum(d['offscreen'] for d in three)}")
        lv = defaultdict(int)
        for d in three:
            if d['state']['tex']:
                lv[(d['state']['levels'], d['state']['swz'], d['state']['tflt'], d['state']['tlevel'] & 3)] += d['frags']
        print('   3D textured frags by (levels, swizzled, filter, level mode):',
              ', '.join(f"L{k[0]} {'swz' if k[1] else 'lin'} flt{k[2]:x} m{k[3]}: {v}" for k, v in sorted(lv.items(), key=lambda x: -x[1])))
    head = f"{'draws':>5} {'verts':>6} {'tris':>6} {'frags':>7} {'passed':>7} {'tx/px':>5}"
    for title, keyf in (('state group', lambda d: group_key(d['state'])),
                        ('texture (address size format levels)', lambda d: (
                            f"{d['state']['taddr']:08x} {d['state']['tw']}x{d['state']['th']} {TPSM.get(d['state']['tpsm'])}"
                            f" L{d['state']['levels']}{' swz' if d['state']['swz'] else ' LIN'}"
                            if d['state']['tex'] else 'untextured') + (' 2D' if d['state']['through'] else ''))):
        ga, gb = defaultdict(list), defaultdict(list)
        for d in A['draws']:
            ga[keyf(d)].append(d)
        for d in B['draws']:
            gb[keyf(d)].append(d)
        names = set(ga) | set(gb)
        ta = {k: totals(v) for k, v in ga.items()}
        tb = {k: totals(v) for k, v in gb.items()}
        order = sorted(names, key=lambda k: -abs((ta.get(k) or {}).get('frags', 0) - (tb.get(k) or {}).get('frags', 0)))
        print(f"\nBy {title}, largest fragment differences first ({la} | {lb}):\n{head} | {head} | group")
        for k in order[:args.top]:
            print(fmt_row(k, ta.get(k), tb.get(k)))
    if args.cover:
        from PIL import Image
        for X, suffix in ((A, 'a'), (B, 'b')):
            c = X['cover'].astype(np.float32)
            img = np.clip(c * 32, 0, 255).astype(np.uint8)
            Image.fromarray(img).resize((W * 2, H * 2), Image.NEAREST).save(f"{args.cover}_{suffix}.png")
        print(f"\ncoverage maps (32 levels a layer): {args.cover}_a.png {args.cover}_b.png")
    if args.json:
        out = {lab: dict(counts=X['counts'], draws=[{k: v for k, v in d.items()} for d in X['draws']])
               for X, lab in ((A, la), (B, lb))}
        Path(args.json).write_text(json.dumps(out))


if __name__ == '__main__':
    main()
