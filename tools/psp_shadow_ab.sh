#!/bin/sh
# b567 character-shadow A/B on the PSP (docs/draw_state.md). Needs the PSPLink session of docs/perf_status.md
# ("How to work") running build b567 (P4_SESSION set), standing in a battle with several characters (a Heaven
# battle from save 3, or the tank battle), profiler and hitch log off. Every arm is one psp_probe_ab.py call: it pokes
# its switches, takes hwperf windows (the first, spanning the switch, is dropped) and restores the defaults.
#   sh tools/psp_shadow_ab.sh [rounds]      (default 3 rounds, interleaved; ~6 minutes)
# Arms: base (arc 1, vfpu 1, capsules), arc0 (b548 fan loop), vfpu0 (scalar pieces), scalar (both off),
# sil1 (b562 full-body GE silhouettes), sil3 (b567 shadow mesh: one weight, <=24 bones). Then one arm with
# p4_capsule_stats 1 (pass / work / fans and the walk's world spheres and frustum tests: grep "capsule" in
# console.log after it) and mask screenshots of modes 0, 1, 3 (p4_capsule_show_mask: the mask at the top left).
set -e
R=${1:-3}
BASE=0x08804000
ab() { label=$1; shift; set -- $(for s in "$@"; do printf -- '--set %s ' "$s"; done); python tools/psp_probe_ab.py "$label" --base $BASE --samples 4 "$@"; }
for r in $(seq 1 "$R"); do
    ab "shadow_base_$r"
    ab "shadow_arc0_$r" p4_capsule_arc=0
    ab "shadow_vfpu0_$r" p4_capsule_vfpu=0
    ab "shadow_scalar_$r" p4_capsule_arc=0 p4_capsule_vfpu=0
    ab "shadow_sil1_$r" p4_shadow_silhouette=1
    ab "shadow_sil3_$r" p4_shadow_silhouette=3
done
ab shadow_stats p4_capsule_stats=1
for m in 0 1 3; do
    python tools/psp_probe_ab.py "shadow_mask$m" --base $BASE --shot --preview --set p4_shadow_silhouette=$m --set p4_capsule_show_mask=1
done
python - <<'EOF'
import json, glob, re, statistics
arms = {}
for path in glob.glob('build/psplink_b567/experiments/shadow_*_[0-9]*.json'):
    m = re.search(r'shadow_(\w+?)_(\d+)\.json$', path.replace('\\', '/'))
    avg = json.load(open(path)).get('average')
    if m and avg:
        arms.setdefault(m.group(1), []).append((avg['cpu_ms'], avg['fps']))
base = statistics.mean(c for c, _ in arms.get('base', [(0, 0)]))
for arm, v in sorted(arms.items()):
    cpu = [c for c, _ in v]
    print(f"{arm:7s} cpu {statistics.mean(cpu):6.2f} ms ({' '.join(f'{x:.2f}' for x in cpu)}) vs base {statistics.mean(cpu) - base:+.2f}"
          f"  fps {statistics.mean(f for _, f in v):5.1f}")
EOF
