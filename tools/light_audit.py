#!/usr/bin/env python
"""Offline audit for moving the scene lights out of the GE lists: may the GE multiply light by material itself?

Today port/mesh.h ge_light_words multiplies on the CPU (light diffuse = colour x kd x L, material diffuse white), so every
mesh of a list carries the scene's light. The other form sends the lights once (L x 255) and leaves colour x kd in the
list as the material's diffuse. That is the same picture only while the factors and the lights stay within 0..1, and up
to the GE's rounding. This tool reads the player's own ISO and says how far that holds. Nothing is written to the repository.

  python tools/light_audit.py                          # everything; lights from build/light/*/hwdbg.log
  python tools/light_audit.py --logs a.log b.log       # the lights of these logs ("light now world" and "light audit set" lines)
  python tools/light_audit.py --json build/materials.json   # also every geometry with its materials (game data: never commit it)

The GE's integer rules are PPSSPP's (GPU/Software/GEMath.h, marked there as measured on the hardware): a product is
((2a+1)(2b+1))>>10, a scale by N.L is ((2x+1)(2s+1))>>10 with s = floor(256 N.L), sums clamp at the end.
Not checked here: the same on a real GE, and lights the logs never saw.
"""
import argparse
import collections
import glob
import hashlib
import json
import re
import struct

import numpy as np

from psp_disc import ISO, ROOT
from psp_strips import chunks, geometries, iso_files

Counter = collections.Counter


def geo_materials(d, g):
    """[(colour, ambient, diffuse)] by mesh, or None"""
    for kind, o, n, _ in chunks(d, g['offset'], g['offset'] + g['size']):
        if kind != 8:
            continue
        it = iter(chunks(d, o, o + n))
        kind, so, sn, _ = next(it, (0, 0, 0, 0))
        if kind != 1 or sn < 4:
            return None
        refs = struct.unpack_from('<%di' % (sn // 4), d, so)
        if refs[0] != len(refs) - 1:
            return None
        new = []
        for kind, mo, mn, _ in it:
            if kind == 7:
                k2, s2, n2, _ = next(chunks(d, mo, mo + mn))
                if k2 != 1 or n2 < 28:
                    return None
                _, colour, _, _, ka, _, kd = struct.unpack_from('<IIIIfff', d, s2)
                new.append((colour, ka, kd))
        slots, j = [], 0
        for r in refs[1:]:
            slots.append(new[j] if r < 0 else slots[r])
            j += r < 0
        return [slots[i] for i in g['mesh_materials']]
    return None


def scan(iso):
    """(distinct geometries, every material chunk's (ambient, diffuse), user data factors, what could not be read)"""
    rows, seen, factors, user, bad = [], set(), Counter(), Counter(), Counter()
    for name, d in iso_files(iso):
        bad['files'] += 1
        for g in geometries(d):
            h = hashlib.sha1(d[g['offset']:g['offset'] + g['size']]).digest()
            if h in seen:
                continue
            seen.add(h)
            m = geo_materials(d, g)
            if m is None:
                bad['geometries unreadable'] += 1
                continue
            rows.append(dict(path=name, flags=g['flags'] & 0xff, skin=bool(g['skin']), normals=bool(g['normals']), mats=m))
        o = -1  # every RpMaterial, whoever owns it (worlds too)
        while (o := d.find(b'\x07\0\0\0', o + 1)) >= 0 and o + 52 <= len(d):
            _, size, st, k2, s2, st2 = struct.unpack_from('<IIIIII', d, o)
            if k2 == 1 and s2 == 28 and st == st2 and st and o + 12 + size <= len(d):
                ka, _, kd = struct.unpack_from('<fff', d, o + 40)
                factors[round(ka, 3), round(kd, 3)] += 1
        # mdlSetAtomicMaterialVector overwrites the factors with these: name\0, type 2 (real), count 1, value
        for m in re.finditer(rb'per3MatSP(ambient|diffuse)(\x00{0,5}\x02\x00\x00\x00\x01\x00\x00\x00(....))?', d, re.S):
            if m[2]:
                user[m[1].decode(), round(struct.unpack('<f', m[3])[0], 3)] += 1
            else:  # two on the USA disc: 3ds Max's own memory in the tail of an .FBN placement table, no model there
                bad['user data names without a value'] += 1
                print('no value:', name, hex(m.start()))
    return rows, factors, user, bad


def light_sets(paths):
    """distinct (ambient, d0, d1) of one channel, 0..1"""
    out = set()
    pat = re.compile(r'light (?:now world \w+|audit set) amb (-?\d+) (-?\d+) (-?\d+) d0 (-?\d+) (-?\d+) (-?\d+)(?: at [-\d ]+?)? d1 (-?\d+) (-?\d+) (-?\d+)')
    for p in paths:
        with open(p, errors='replace') as f:
            for m in pat.finditer(f.read()):
                v = [int(x) / 1000 for x in m.groups()]
                out |= {(v[i], v[3 + i], v[6 + i]) for i in range(3)}
    return sorted(out)


def byte(x):  # port/mesh.h byte_colour of x + .5
    return np.clip(np.floor(x + .5), 0, 255).astype(int)


def prod(a, b):
    return ((2 * a + 1) * (2 * b + 1)) >> 10


NL = np.arange(257)


def compare(channels, lights, prelit):
    """levels of difference (new - old) over every N.L of one light, and the bound with both"""
    hist, worst = Counter(), 0
    for c, ka, kd in channels:
        amc, dmc = byte(c * ka), byte(c * kd)
        for a, d0, d1 in lights:
            base = byte(c * ka * a)
            nbase = base if prelit else prod(byte(a * 255), amc)  # no prelight: the scene ambient times the ambient material
            pair = [(prod(prod(byte(c * kd * d), 255), NL), prod(prod(byte(d * 255), dmc), NL)) for d in (d0, d1)]
            for old, new in pair:
                diff = np.minimum(nbase + new, 255) - np.minimum(base + old, 255)
                for v, k in zip(*np.unique(diff, return_counts=True)):
                    hist[int(v)] += int(k)
            for end in (np.min, np.max):
                worst = max(worst, abs(int(nbase - base) + sum(int(end(new - old)) for old, new in pair)))
    total = sum(hist.values())
    return {k: f'{100 * v / total:.2f}%' for k, v in sorted(hist.items())}, worst


def channels(rows):
    return {((c if r['flags'] & 0x40 else 0xffffff) >> s & 255, round(ka, 4), round(kd, 4)) for r in rows for c, ka, kd in r['mats'] for s in (0, 8, 16)}


def self_check():
    x = np.arange(256)
    assert (prod(x, 255) == x).all() and prod(255, 256) == 255  # white material and a full N.L change nothing
    # a white material: both forms are the same command values, so no difference may show
    assert compare([(255, 1.0, 1.0)], [(.3, .7, .2)], True) == ({0: '100.00%'}, 0)
    assert compare([(255, 1.0, 1.0)], [(0, 1.5, 0)], True)[1] == 0 and compare([(128, 1.0, 1.0)], [(0, 1.5, 0)], True)[1] > 50


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--iso', default=ISO)
    ap.add_argument('--logs', nargs='*', default=glob.glob(str(ROOT / 'build/light/*/hwdbg.log')))
    ap.add_argument('--json', help='write every distinct geometry with its materials (game data)')
    a = ap.parse_args()
    self_check()
    rows, factors, user, bad = scan(a.iso)
    if a.json:
        with open(a.json, 'w') as f:
            json.dump(rows, f)
    print(dict(bad), len(rows), 'distinct geometries')
    out = {k: v for k, v in factors.items() if not (0 <= k[0] <= 1 and 0 <= k[1] <= 1)}
    print('material chunks', sum(factors.values()), 'with a factor outside 0..1:', sum(out.values()), out or '')
    print('(ambient, diffuse):', factors.most_common(8))
    print('user data factors:', sorted(user.items()))
    lit = [r for r in rows if r['normals']]
    n = Counter()
    for r in lit:
        n['skin' if r['skin'] else 'rigid', 'prelit' if r['flags'] & 8 else 'no prelight'] += len(r['mats'])
    print('meshes with normals on the disc (not what a scene draws: p4_light_audit counts that):', dict(n))
    lights = light_sets(a.logs)
    if not lights:
        print('no light lines in the logs: formula not compared')
        return
    print(len(lights), 'light channels, highest', max(map(max, lights)))
    for prelit, name in ((True, 'prelit (one word a mesh keeps the light)'), (False, 'no prelight (no word does)')):
        h, w = compare(channels([r for r in lit if bool(r['flags'] & 8) == prelit]), lights, prelit)
        print(f'{name}: levels of 255, one light: {h}; bound with two: {w}')
    print('were a light over 1, largest error:', {d: compare([(c, 1.0, k) for c in range(256) for k in (.5, .7, .8, 1.0)], [(0, d, 0)], True)[1] for d in (1.1, 1.25, 1.5)})


if __name__ == '__main__':
    main()
