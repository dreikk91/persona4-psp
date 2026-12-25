"""frame_costs.py FRAMES.BIN ELF [--from SEQ --to SEQ] [--top N] [--slow N]: the light build's per-frame record (port/frame_log.h,
p4_flog 3; rows only with p4_lsec 1 or more, port/light_sec.h). Averages over the frames; --slow lists the longest ones."""
import argparse, bisect, re, struct, subprocess, os
F = "seq start present resumed gate gedone shown bytes".split()
def load(path):
    d = open(path, "rb").read()
    magic, n, size, keys, row, sel, lost, now = struct.unpack_from("<8I", d)
    assert magic == 0x314C4650, "not a frame record"
    at = 32; rec = {}
    for i in range(n):
        v = struct.unpack_from("<8I6BH11I", d, at + i * size)
        if v[0] and v[0] & (n - 1) == i:
            r = dict(zip(F, v[:8])); r["und"], r["copies"], r["rects"], r["front"], r["copied"], r["left"], r["pad"] = v[8:15]
            r["cyc"], r["int"], r["mem"], r["im"], r["dm"], r["io_us"], r["io_b"], r["rd_us"], r["rd_b"], r["main_us"], r["idle_us"] = v[15:26]
            r["i"] = i; rec[v[0]] = r
    at += n * size; name = ()
    if row:
        name = struct.unpack_from(f"<{keys}I", d, at); at += keys * 4
    out = []
    for s in sorted(rec):
        r = rec[s]
        if s > now - 3: continue
        r["row"] = {name[k]: struct.unpack_from("<3H", d, at + r["i"] * row + k * 6) for k in range(keys) if name[k]} if row else {}
        p = rec.get(s - 1); r["gap"] = (r["start"] + r["shown"] - p["start"] - p["shown"]) / 1000 if p else 0
        for f in ("present", "resumed", "gate", "gedone", "shown"):  # stored as times; "start" is one too
            r[f + "_ms"] = ((r[f] - r["start"] + 2**31) % 2**32 - 2**31) / 1000
        r["gap"] = 0 if not p else ((r["shown"] - p["shown"] + 2**31) % 2**32 - 2**31) / 1000
        out.append(r)
    return out, sel, lost
def symbols(elf):
    nm = os.path.join(os.environ["PSPDEV"], "bin", "psp-nm.exe" if os.name == "nt" else "psp-nm")
    s = sorted((int(p[0], 16), p[2]) for p in (l.split() for l in subprocess.run([nm, elf], capture_output=True, text=True, check=True).stdout.splitlines()) if len(p) == 3 and p[1] in "tT")
    return [a for a, _ in s], [b for _, b in s]
def namer(elf):
    A, B = symbols(elf)
    secs = re.search(r"enum \{ (PROF_FRAME.*?)PROF_SECTIONS", open(os.path.join(os.path.dirname(__file__), "../port/prof.h"), encoding="utf-8").read(), re.S)[1]
    secs = [x.strip()[5:] for x in secs.split(",") if x.strip()]
    def f(k):
        if k & 0x40000000 and k >> 28 in (4, 0xE): return "SKIP " + f(k ^ 0x40000000)
        if k >> 28 == 0xB: return "SKIP " + f(k ^ 0x40000000)
        if k >> 28 == 0xF: return "section " + secs[k & 0xFFFFFFF]
        if k >> 24 == 0xA0: return "part %x" % k
        if k < 0x1000: return "node type %x" % k
        a = (k & ~3) - 0x08804000; i = bisect.bisect_right(A, a) - 1
        return ("task " if k & 1 else "emitter " if k & 2 else "draw ") + (B[i] if i >= 0 else hex(k)) + ("" if i >= 0 and A[i] == a else "+?")
    return f
def table(R, name, top=16, label=""):
    n = len(R)
    if not n: print(label, "no frames"); return
    av = lambda k: sum(r[k] for r in R) / n
    g = sorted(r["gap"] for r in R if r["gap"] > 0) or [0]
    print(f"{label} frames {n}: FPS {1000 * len(g) / max(sum(g), 1e-9):.1f} max gap {g[-1]:.0f} ms | CPU {av('present_ms'):.1f} ms wall, {av('cyc') / 333e3:.1f} ms run, mem stall {100 * av('mem') / max(av('cyc'), 1):.0f}% ({av('mem') / 333e3:.1f} ms), internal {av('int') / 333e3:.1f} ms, i/d miss {av('im') / 1000:.0f}k/{av('dm') / 1000:.0f}k | undrawn {av('und'):.2f}/frame | idle {av('idle_us') / 1000:.1f} ms | reads files.c {av('io_us') / 1000:.1f} ms {av('io_b') / 1024:.0f} KB, all threads {av('rd_us') / 1000:.1f} ms {av('rd_b') / 1024:.0f} KB (main {av('main_us') / 1000:.1f} ms)")
    T = {}
    for r in R:
        for k, v in r["row"].items():
            t = T.setdefault(k, [0, 0, 0])
            for i in range(3): t[i] += v[i]
    tot = sum(t[0] for t in T.values()) * 1024 / 333e3 / n
    for k, t in sorted(T.items(), key=lambda x: -x[1][0])[:top]:
        if t[0]: print(f"   {t[0] * 1024 / 333e3 / n:6.2f} ms  mem {100 * t[1] / t[0]:3.0f}%  calls {t[2] / n:6.1f}  {name(k)}")
    if T: print(f"   {tot:6.2f} ms in all rows")
if __name__ == "__main__":
    a = argparse.ArgumentParser(description=__doc__); a.add_argument("file"); a.add_argument("elf"); a.add_argument("--from", dest="lo", type=int, default=0)
    a.add_argument("--to", type=int, default=2**32); a.add_argument("--top", type=int, default=16); a.add_argument("--slow", type=int, default=0); a = a.parse_args()
    R, sel, lost = load(a.file); name = namer(a.elf); R = [r for r in R if a.lo <= r["seq"] <= a.to]
    print(f"p4_lsec {sel}, rows lost {lost}"); table(R, name, a.top, "all")
    for r in sorted(R, key=lambda r: -r["gap"])[:a.slow]: table([r], name, a.top, f"seq {r['seq']} start {r['start']} present {r['present_ms']:.1f} resumed {r['resumed_ms']:.1f} gedone {r['gedone_ms']:.1f} shown {r['shown_ms']:.1f} |")
