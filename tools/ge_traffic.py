"""What the GE reads from memory in one frame, by class, from a PPSSPP GE dump (.ppdmp, written on the PSP by ge_dump.h).

  python -I tools/ge_traffic.py DUMP.ppdmp [--top 12]

Bytes fetched, not bytes allocated: a PRIM reads its vertices (a vertex the GE reads twice counts twice: strips and
non-indexed lists have no vertex cache here), an indexed PRIM its 16-bit indices plus every indexed vertex, texture
binds and the registers are list words. Texture texels are a lower bound (one read a unique texture level-0 size per
bind is NOT counted: the GE's texture cache and the scissored pixels are unknown to a dump; see p4_tex_census for the
estimate). Classes come from the vertex type: the dump holds data, not addresses.
"""
import argparse
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from ge_dump_tris import INIT, INDICES, REGISTERS, VERTICES, layout, load  # noqa: E402


def classify(vtype):
    """(class, stride) of a vertex type word"""
    fields, stride, nw, wt = layout(vtype)
    through = vtype >> 23 & 1
    if wt:
        return 'skinned (weights %d)' % nw, stride
    pos = fields['pos'][1]
    if through:
        return '2D / screen space (%s)' % {1: 's8', 2: 's16', 4: 'float'}[pos], stride
    if pos == 2 and 'nrm' in fields and 'col' in fields and fields['tc'][1] == 2:
        return 'static packs lit (s16)', stride
    if pos == 2 and 'col' in fields and fields['tc'][1] == 2:
        return 'static packs unlit (s16)', stride
    if pos == 1:
        return 'static packs s8 position', stride
    return 'CPU-built / other 3D (%s)' % {2: 's16', 4: 'float'}[pos], stride


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dump')
    ap.add_argument('--top', type=int, default=12)
    args = ap.parse_args()
    version, commands, buf = load(args.dump)
    reg = [0] * 256
    verts, idx, draws, calls = defaultdict(lambda: [0, 0, 0]), 0, 0, Counter()
    prim_bytes, list_words = defaultdict(lambda: Counter()), 0
    bone_words = tex_binds = 0
    tex_bytes = {}
    for kind, size, ptr in commands:
        if kind == INIT:
            for i, w in enumerate(struct.unpack_from(f'<{size // 4}I', buf[ptr:ptr + size])):
                reg[i & 255] = w
            continue
        if kind != REGISTERS:
            continue
        for (w,) in struct.iter_unpack('<I', buf[ptr:ptr + size // 4 * 4]):
            list_words += 1
            op = w >> 24
            if op in (0x2A, 0x2B):
                bone_words += 1
            if op == 0x04:
                n, prim = w & 0xFFFF, w >> 16 & 7
                draws += 1
                vt = reg[0x12]
                name, stride = classify(vt)
                itype = vt >> 11 & 3
                row = verts[name]
                row[0] += 1
                row[1] += n
                row[2] += n * stride + (n * (itype * 2 if itype == 2 else itype) if itype else 0)
                prim_bytes[name][(vt & 0xFFFFFF, stride)] += n * stride
            elif op == 0xA0:  # TBP0: a texture is bound (low 24 bits); 0xB8 size, 0xC3 format
                tex_binds += 1
            reg[op] = w
            if op == 0xB8:
                size_w = w & 0xFF
                tw, th = 1 << (size_w & 0xF), 1 << (w >> 8 & 0xF)
                fmt = reg[0xC3] & 0xF
                bits = {0: 16, 1: 16, 2: 16, 3: 32, 4: 4, 5: 8, 6: 16, 7: 32}.get(fmt, 8)
                tex_bytes[(reg[0xA0] & 0xFFFFFF, tw, th, fmt)] = tw * th * bits // 8
    total = sum(r[2] for r in verts.values())
    print(f'version {version}: {draws} PRIMs, {list_words} GE words ({list_words * 4 >> 10} KB of list), of them {bone_words} bone '
          f'words ({bone_words * 4 >> 10} KB), {tex_binds} texture binds, {len(tex_bytes)} texture images')
    print(f"{'class':34s}{'PRIMs':>7s}{'vertices':>10s}{'KB':>9s}{'share':>7s}")
    for name, (n, nv, b) in sorted(verts.items(), key=lambda kv: -kv[1][2]):
        print(f'{name:34s}{n:7d}{nv:10d}{b / 1024:9.1f}{100 * b / total:6.1f}%')
    print(f"{'vertex + index bytes a frame':34s}{'':7s}{sum(r[1] for r in verts.values()):10d}{total / 1024:9.1f}")
    print(f'textures bound (level 0 bytes, once each): {sum(tex_bytes.values()) / 1024:.0f} KB in {len(tex_bytes)} images; by format '
          + ', '.join(f'{k}: {v}' for k, v in sorted(Counter(k[3] for k in tex_bytes).items())))
    for name, c in prim_bytes.items():
        print(f'\n{name}: heaviest vertex types')
        for (vt, stride), b in c.most_common(args.top):
            print(f'  vtype {vt:06x} stride {stride:2d}: {b / 1024:8.1f} KB')


if __name__ == '__main__':
    main()
