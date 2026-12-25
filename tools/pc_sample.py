"""Program-counter samples of the running game over PSPLink, and what they say about the hot code (b844).

  python tools/pc_sample.py build OUTDIR                 # p4samp.prx (kernel module, tools/pc_sample/p4samp.c)
  python tools/pc_sample.py order P4.elf OUT SAMPLES.bin...       # function weights for P4_LAYOUT=OUT (psp_hw_debug.py)
  python tools/pc_sample.py report SAMPLES.bin P4.elf [--lines]   # functions, 64-byte lines, i-cache sets

On the PSP: copy p4samp.prx into the game folder, poke p4_pc_sample N (port/pc_sample.h); pcs.bin appears there. Never
ldstart the module from pspsh while the game runs: that blocked PSPLink's shell for good (2026-12-20).
Samples are time, not misses: a line seen often is hot, a line never seen may still have run. The i-cache is 16 KB,
2 ways, 64-byte lines, 128 sets: "lines for 90%" over 256 means the hot code cannot stay in it.
"""
import bisect, collections, os, struct, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = 0x08804000


def build(out):
    from psp_link import run
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    dev = Path(os.environ['PSPDEV']); b, sdk = dev / 'bin', dev / 'psp' / 'sdk'
    f = ['-O2', '-G0', '-Wall', '-fno-builtin', '-D_PSP_FW_VERSION=600', f"-I{sdk / 'include'}"]
    run(b / 'psp-gcc.exe', *f, '-c', ROOT / 'tools/pc_sample/p4samp.c', '-o', out / 'p4samp.o')
    (out / 'p4samp.exp').write_text('PSP_BEGIN_EXPORTS\nPSP_EXPORT_START(syslib, 0, 0x8000)\nPSP_EXPORT_FUNC_HASH(module_start)\n'
        'PSP_EXPORT_FUNC_HASH(module_stop)\nPSP_EXPORT_VAR_HASH(module_info)\nPSP_EXPORT_END\nPSP_END_EXPORTS\n')
    (out / 'p4samp_exports.c').write_text(run(b / 'psp-build-exports.exe', '-b', out / 'p4samp.exp'))
    run(b / 'psp-gcc.exe', *f, '-c', out / 'p4samp_exports.c', '-o', out / 'p4samp_exports.o')
    elf = out / 'p4samp.elf'
    run(b / 'psp-gcc.exe', '-G0', '-nostartfiles', f"-L{sdk / 'lib'}", f"-specs={sdk / 'lib' / 'prxspecs'}",
        f"-Wl,-q,-T{(sdk / 'lib' / 'linkfile.prx').as_posix()}", out / 'p4samp.o', out / 'p4samp_exports.o', '-lpspkernel', '-o', elf)
    run(b / 'psp-fixup-imports.exe', elf)
    run(b / 'psp-prxgen.exe', elf, out / 'p4samp.prx')
    print(out / 'p4samp.prx')


def symbols(elf):
    nm = subprocess.check_output([str(Path(os.environ['PSPDEV']) / 'bin' / 'psp-nm.exe'), '-n', str(elf)], text=True)
    t = [(int(p[0], 16) + BASE, p[2]) for p in (l.split() for l in nm.splitlines()) if len(p) == 3 and p[1] in 'tTwW']
    return [a for a, _ in t], [n for _, n in t]


def report(path, elf, lines):
    raw = Path(path).read_bytes()
    pcs = struct.unpack(f'<{len(raw) // 4}I', raw)
    user = [p for p in pcs if 0x08804000 <= p < 0x08F5DA00]
    print(f'samples {len(pcs)}: game text {len(user)}, kernel {sum(p >= 1 << 31 for p in pcs)}, other {sum(p < 1 << 31 for p in pcs) - len(user)}')
    at, names = symbols(elf)
    fn, ln, sets = collections.Counter(), collections.Counter(), collections.defaultdict(collections.Counter)
    for p in user:
        fn[names[bisect.bisect_right(at, p) - 1]] += 1
        ln[p >> 6] += 1
    for share in (50, 75, 90, 95):
        for what, c in (('functions', fn), ('lines', ln)):
            n = total = 0
            for _, k in c.most_common():
                n += 1; total += k
                if total * 100 >= share * len(user): break
            print(f'{share}% of samples in {n} {what}' + (f' ({n * 64 / 1024:.1f} KB)' if what == 'lines' else ''))
    for l, k in ln.items(): sets[l & 127][l] = k
    over = sum(sum(sorted(c.values())[:-2]) for c in sets.values())
    print(f'lines seen {len(ln)}; samples in lines beyond the two hottest of their set: {100 * over / len(user):.1f}%')
    for n, k in fn.most_common(45): print(f'{100 * k / len(user):5.1f}%  {n}')
    if lines:
        for l, k in ln.most_common(40): print(f'{100 * k / len(user):5.2f}%  {l << 6:08x} set {l & 127:3d} {names[bisect.bisect_right(at, l << 6) - 1]}')


def order(elf, out, *files):
    """weight per function, each sample file counting the same: the input of P4_LAYOUT (tools/psp_hw_debug.py)"""
    at, names = symbols(elf)
    w = collections.Counter()
    for f in files:
        d = Path(f).read_bytes()
        user = [p for p in struct.unpack(f'<{len(d) // 4}I', d) if at[0] <= p < at[-1]]
        for p in user: w[names[bisect.bisect_right(at, p) - 1]] += 1000 / len(user)
    Path(out).write_text(''.join(f'{v:.3f} {n}\n' for n, v in w.most_common()))


if __name__ == '__main__':
    if sys.argv[1] == 'build': build(sys.argv[2])
    elif sys.argv[1] == 'order': order(*sys.argv[2:])
    else: report(sys.argv[2], sys.argv[3], '--lines' in sys.argv)
