#!/bin/sh
# b569 PSP session (docs/dissidia_012_render.md, "Follow-up" and "b569 experiments"). Needs the PSPLink session of
# docs/perf_status.md ("How to work") running build b569 (P4_SESSION set), standing in a battle with several
# characters (capsule shadows on screen: the tank battle or a Heaven battle from save 3), profiler and hitch log off.
#   sh tools/psp_b569_ab.sh [rounds]      (default 3 rounds, interleaved; ~15 minutes)
# Every new switch is 0 by default, so the base arm runs b568's paths (b568 = b567 + census counters). Change no
# default before this has run.
# 1. Timeline first: p4_timeline 64 for the base and for the all-in arm, summarised below (where the GE idles,
#    where the CPU is the frame).
# 2. Arms, interleaved per round: base; atest (b568 alpha-tested shadow quad); bones (p4_bone_blocks: one bone block per
#    distinct bone, CALLed per slot); ell (p4_capsule_ellipse: prebuilt s16 disc placed by the GE); max7/max12/max16
#    (p4_capsule_max with fans); ell12 (ellipse + 12); all (bones + ell + max 12 + atest).
# 3. p4_capsule_stats 1 for fans vs ellipse vs ellipse 12 (pass / work / render / fill: grep "capsule" in console.log).
# 4. Mask screenshots (p4_capsule_show_mask 1: the last mask at the top left) for fans, ell, max7, max12, max16: the
#    look of the reduced shadows is the user's call.
set -e
R=${1:-3}
BASE=0x08804000
SESSION=${P4_SESSION:-build/psplink_session}
ab() { label=$1; shift; set -- $(for s in "$@"; do printf -- '--set %s ' "$s"; done); python tools/psp_probe_ab.py "$label" --base $BASE --samples 4 "$@"; }
timeline() { # label switches...: run with p4_timeline 64, keep the TL lines of that arm
    label=$1; shift
    before=$(wc -c < "$SESSION/console.log")
    ab "$label" p4_timeline=64 "$@"
    tail -c +$((before + 1)) "$SESSION/console.log" | grep "TL frame" > "build/psplink_b569/experiments/$label.tl" || true
}
mkdir -p build/psplink_b569/experiments
timeline b569_tl_base
timeline b569_tl_all p4_bone_blocks=1 p4_capsule_ellipse=1 p4_capsule_max=12 p4_capsule_atest=1
for r in $(seq 1 "$R"); do
    ab "b569_base_$r"
    ab "b569_atest_$r" p4_capsule_atest=1
    ab "b569_bones_$r" p4_bone_blocks=1
    ab "b569_ell_$r" p4_capsule_ellipse=1
    ab "b569_max7_$r" p4_capsule_max=7
    ab "b569_max12_$r" p4_capsule_max=12
    ab "b569_max16_$r" p4_capsule_max=16
    ab "b569_ell12_$r" p4_capsule_ellipse=1 p4_capsule_max=12
    ab "b569_all_$r" p4_bone_blocks=1 p4_capsule_ellipse=1 p4_capsule_max=12 p4_capsule_atest=1
done
ab b569_stats_fans p4_capsule_stats=1
ab b569_stats_ell p4_capsule_stats=1 p4_capsule_ellipse=1
ab b569_stats_ell12 p4_capsule_stats=1 p4_capsule_ellipse=1 p4_capsule_max=12
python tools/psp_probe_ab.py b569_mask_fans --base $BASE --shot --preview --set p4_capsule_show_mask=1
python tools/psp_probe_ab.py b569_mask_ell --base $BASE --shot --preview --set p4_capsule_show_mask=1 --set p4_capsule_ellipse=1
for n in 7 12 16; do
    python tools/psp_probe_ab.py "b569_mask_max$n" --base $BASE --shot --preview --set p4_capsule_show_mask=1 --set p4_capsule_max=$n
done
python - <<'EOF'
import json, glob, re, statistics
def arms(build, prefix):
    out = {}
    for path in glob.glob(f'build/psplink_{build}/experiments/{prefix}_*_[0-9]*.json'):
        m = re.search(prefix + r'_(\w+?)_(\d+)\.json$', path.replace('\\', '/'))
        avg = json.load(open(path)).get('average')
        if m and avg:
            out.setdefault(m.group(1), []).append((avg['cpu_ms'], avg['fps']))
    return out
a = arms('b569', 'b569')
base = statistics.mean(c for c, _ in a.get('base', [(0, 0)]))
for arm, v in sorted(a.items()):
    cpu = [c for c, _ in v]
    print(f"{arm:6s} cpu {statistics.mean(cpu):6.2f} ms ({' '.join(f'{x:.2f}' for x in cpu)}) vs base {statistics.mean(cpu) - base:+.2f}"
          f"  fps {statistics.mean(f for _, f in v):5.1f}")
for build, prefix in (('b567', 'shadow'),):  # the b567 session's base, if it ran (other scene/day: context only)
    old = arms(build, prefix).get('base')
    if old:
        print(f"{build} base (psp_shadow_ab.sh): cpu {statistics.mean(c for c, _ in old):6.2f} ms")
fields = ('first draw', 'present', 'resumed', 'gate', 'ge done', 'shown')
for label in ('b569_tl_base', 'b569_tl_all'):
    rows = []
    for line in open(f'build/psplink_b569/experiments/{label}.tl', errors='replace'):
        v = [int(x) for x in re.findall(r'(-?\d+)', line.split(':', 1)[1])]
        if len(v) == 6:
            rows.append(dict(zip(fields, v)))
    if not rows:
        print(label, 'no TL lines'); continue
    med = {f: statistics.median(r[f] for r in rows) for f in fields}
    tail = statistics.median(r['ge done'] - max(r['present'], r['gate']) for r in rows)  # GE still busy after the CPU let it run
    idle = statistics.median(max(0, r['gate'] - r['present']) for r in rows)  # list complete, GE not yet allowed (gate)
    print(f"{label}: {len(rows)} frames, median us: " + ' '.join(f"{f} {med[f]:.0f}" for f in fields) +
          f"; GE after present/gate {tail:.0f}; gate after present {idle:.0f}")
EOF
