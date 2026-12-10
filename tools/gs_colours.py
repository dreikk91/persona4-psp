"""Vertex colour ranges per draw group of a decompressed PCSX2 GS dump (groups as tools/gs_frame.py makes them).

usage: gs_colours.py file.gs [frames]
One line per group: context, texture TBP, TEST, ALPHA, primitive, vertices, screen box, distinct RGBAQ colours, how
many of them are grey, and the min-max of R, G, B and A. A lit character shows its shadowed side as the minimum and
its lit side clamped at 0x80 (docs/lighting.md)."""
import contextlib
import io
import os
import runpy
import sys

path = sys.argv[1]
frames = sys.argv[2] if len(sys.argv) > 2 else '1'
sys.argv = ['gs_frame.py', path, frames]
with contextlib.redirect_stdout(io.StringIO()):
    groups = runpy.run_path(os.path.join(os.path.dirname(__file__), 'gs_frame.py'))['groups']
for i, g in enumerate(groups):
    k = g['key']
    cols = g.get('rgba', set())
    channels = [[(c >> s) & 255 for c in cols] for s in (0, 8, 16, 24)]
    ranges = ' '.join('%02x-%02x' % (min(x), max(x)) for x in channels) if cols else '-'
    grey = sum(1 for c in cols if abs((c & 255) - (c >> 8 & 255)) < 3 and abs((c & 255) - (c >> 16 & 255)) < 3)
    print('%3d ctx%d tex %6s test %05x alpha %x prim %d v %5d box %d,%d-%d,%d colours %4d grey %4d  rgba %s' % (
        i, k[0], k[6] if k[6] >= 0 else '-', k[4], k[5], k[7], g['v'], g['x0'], g['y0'], g['x1'], g['y1'], len(cols), grey,
        ranges))
