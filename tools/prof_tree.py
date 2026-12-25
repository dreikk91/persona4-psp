"""Reads the "ptree" dump of port/prof_tree.h (b844) out of a console log and sums it.

  python tools/prof_tree.py LOG P4.elf [--depth N] [--min KCYC] [--tick drawn|skipped] [--flat] [--systems]

Per tick of its kind: kcycles, memory stall kcycles, i-cache and d-cache misses, all exclusive (children and the
profiler's own work taken out), and inclusive ones summed over the node's subtree. --flat: by section, wherever called
from. --systems: one row a subsystem (SYSTEMS below; a node without a rule belongs to its parent's). Default: the tree.
"""
import argparse, bisect, collections, re
from pathlib import Path
from pc_sample import symbols, ROOT

ap = argparse.ArgumentParser()
ap.add_argument('log'); ap.add_argument('elf'); ap.add_argument('--depth', type=int, default=6); ap.add_argument('--min', type=float, default=60)
ap.add_argument('--tick', default='drawn'); ap.add_argument('--flat', action='store_true'); ap.add_argument('--under'); ap.add_argument('--systems', action='store_true')
a = ap.parse_args()
t = Path(a.log).read_text(errors='replace')
t = t[t.rindex('ptree begin'):]
head = {k: int(v) for k, v in re.findall(r'(\w+) (\d+)', t.split('\n', 1)[0].split('prof cyc_k')[0])}
over = list(map(int, re.search(r'prof cyc_k (\d+) mem_k (\d+) imiss (\d+) dmiss (\d+)', t).groups()))
src = (ROOT / 'port/prof.h').read_text()
names = re.findall(r'"(\w+)"', re.search(r'prof_names\[PROF_SECTIONS\] = \{(.*?)\};', src, re.S)[1])
at, fn = symbols(a.elf)
def sym(x):
    x += 0x08800000; i = bisect.bisect_right(at, x) - 1
    return fn[i]
node = {}
for m in re.finditer(r'ptree (\d+) (\d+) (\d+):([0-9a-f]+) ([0-9a-f]+) (\d+) (-?\d+) (-?\d+) (-?\d+) (-?\d+) (-?\d+) (\d+)', t):
    i, p, kind, key, label, calls = int(m[1]), int(m[2]), int(m[3]), int(m[4], 16), int(m[5], 16), int(m[6])
    if kind == 1: n = names[key]
    elif kind == 2: n = 'task:' + sym(key)
    elif kind == 3: n = 'part:%x' % label if label >> 28 == 10 or label < 0x10000 else 'part:' + fn[max(0, bisect.bisect_right(at, label & ~3) - 1)]
    elif kind == 4: n = 'ot:%x' % key + (':' + fn[bisect.bisect_right(at, label & ~3) - 1] if label >= 0x08804000 and label < 0x09000000 else '')
    else: n = ('drawn', 'skipped')[key]
    node[i] = dict(p=p, n=n, c=calls, v=[int(m[7]), int(m[9]), int(m[10]), int(m[11])], kids=[])
for i, x in node.items():
    if x['p'] in node: node[x['p']]['kids'].append(i)
def total(i):
    x = node[i]
    if 't' not in x:
        x['t'] = list(x['v'])
        for k in x['kids']: x['t'] = [p + q for p, q in zip(x['t'], total(k))]
    return x['t']
roots = [i for i, x in node.items() if x['p'] == 0 and x['n'] == a.tick]
n = max(1, head['drawn' if a.tick == 'drawn' else 'skipped'])
print(head, 'profiler itself per tick: %.0f kcyc' % (over[0] / (head['drawn'] + head['skipped'])), f'| {a.tick} ticks {n}')
fmt = lambda v: f'{v[0] / n:8.0f} {v[1] / n:7.0f} {v[2] / n:7.0f} {v[3] / n:7.0f}'
if not roots: raise SystemExit('no such tick')
# first match names a node's subsystem; codes are the P4_SUB numbers (0x1xx atomic, 0x2xx 2D, 0x5xx world pass)
SYSTEMS = [(re.compile(x), n) for x, n in (
    (r'^(kmat|kframe)$', 'animation: bone matrices'), (r'^(kadd|kset|kblend|kanim|kinterp|ablend|arebase|alayer|apose)$', 'animation: layers, keys'),
    (r'Emitter|^(qfx|qeffect|afx|p(emit|upd|commit|data|key|trail))$|ParticleRelease|mdlEffect', 'effects: update'),
    (r'task:resrcMngRenderTask', 'animation: model walk, control'),
    (r'task:FldFrameTask_Update|^(cwall|cfloor|catom)$', 'collision, player'),
    (r'^(g(clip|loop|class|draw|guard|sub)|mgdraw|ddraw|guard|rguard|afp)$|:a00.0112$|^mesh$|^msetup$', 'draw: guard band, plain meshes'),
    (r'^(geskin|skin|s(bones|guard|draw|mat|bind|test))$|:a00.010[2-9a-e]$', 'draw: skinned bodies'),
    (r'^(aenv|envp)$|:a00.0113$', 'draw: env passes'), (r'^ptank$', 'draw: particles'),
    (r'FldShadow_CmdRender', 'draw: field shadow'),
    (r'^(asl|l[a-z]+|pkey|tbind)$|:a00.0111$', 'draw: prepared lists, binds'),
    (r'^atomic$|:a00.0100$|:a00.0101$|^a(ltm|black|cover|ib|fp)$', 'draw: RW atomic path'),
    (r'^w(pass|dir|ltm|key|vis|emit|flush)$|:a00.05..$', 'draw: world packets'),
    (r'cmpPartyPanel|frFont|calendarDraw|^2|^ot:b|^qprim$|:a00.02..$|:a0(0[0-3]|fd)000[0-9]$', 'draw: HUD, text, 2D'),
    (r'^ot:|task:mainDraw|mdlApplyDrawState|^part:(?!a0)', 'draw: ordering table, callbacks'),
    (r'^task', 'other tasks'), (r'^tasks$|^drawn$|^skipped$', 'task walk'))]
if a.systems:
    tot = collections.defaultdict(lambda: [0, 0, 0, 0])
    def walk(i, g):
        x = node[i]
        g = next((n for rx, n in SYSTEMS if rx.search(x['n'])), g)
        for k in range(4): tot[g][k] += x['v'][k]
        for k in x['kids']: walk(k, g)
    for r in roots: walk(r, '?')
    s = [sum(v[k] for v in tot.values()) for k in range(4)]
    print('    kcyc   mem_k   imiss   dmiss   ms@333 (exclusive, per tick)')
    for g, v in [('ALL', s)] + sorted(tot.items(), key=lambda t: -t[1][0]): print(f'{fmt(v)}  {v[0] / n / 333:6.2f}  {g}')
elif a.flat:
    flat = collections.defaultdict(lambda: [0, 0, 0, 0, 0])
    def walk(i):
        x = node[i]; f = flat[x['n']]; f[4] += x['c']
        for k in range(4): f[k] += x['v'][k]
        for k in x['kids']: walk(k)
    def find(i):
        if not a.under or a.under in node[i]['n']: walk(i)
        else:
            for k in node[i]['kids']: find(k)
    for r in roots: find(r)
    s = [sum(f[k] for f in flat.values()) for k in range(4)]
    print('   calls |  kcyc  mem_k   imiss   dmiss (exclusive)\n' + ' ' * 10 + fmt(s) + '  ALL')
    for k, f in sorted(flat.items(), key=lambda x: -x[1][0]):
        if f[0] / n >= a.min: print(f'{f[4] / n:9.1f} {fmt(f)}  {k}')
else:
    print('   calls | inclusive kcyc mem_k imiss dmiss | exclusive kcyc mem_k imiss dmiss')
    def show(i, d):
        x = node[i]; v = total(i)
        if v[0] / n < a.min or d > a.depth: return
        print(f"{x['c'] / n:8.1f} {fmt(v)} | {fmt(x['v'])}  {'  ' * d}{x['n']}")
        for k in sorted(x['kids'], key=lambda k: -total(k)[0]): show(k, d + 1)
    for r in roots: show(r, 0)
