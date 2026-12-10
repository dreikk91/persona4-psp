#!/bin/sh
# b760 PSP session (docs/flat_render.md): world packs for Heaven fields on/off in one boot. Needs the PSPLink session
# of docs/perf_status.md ("How to work") running build b760 with build/flat_world as its asset pack (the pack holds
# F020_/F028_/F044_ as world packets), a loaded save standing in Heaven, profiler and hitch log off, 333 MHz,
# tools/routes/side_lr.txt copied to ms0:/PSP/GAME/P4/route_mid.txt.
#   sh tools/psp_flat_ab.sh [rounds]      (default 2 rounds; ~25 minutes)
# Arms per scene, interleaved: on (world packets), off (p4_exp_no_world 1: the guard / static list path), each
# standing and running sideways (side_lr), lighting off then on (p4_light_world 1, p4_light_char 1).
# The floor is reloaded before every arm so caches start cold for both.
set -e
R=${1:-2}
BASE=0x08804000
SESSION=${P4_SESSION:-build/psplink_session}
ELF=build/psplink_b760/p4.elf
GO=$(printf '0x%08x' $((0x$("$PSPDEV/bin/psp-nm" "$ELF" | awk '$3 == "p4_route_go" {print $1}') + BASE)))
mkdir -p build/psplink_b760/experiments
ab() { label=$1; shift; set -- $(for s in "$@"; do printf -- '--set %s ' "$s"; done); python tools/psp_probe_ab.py "$label" --base $BASE --samples 4 "$@"; }
load() { python tools/psp_scene.py --base $BASE floor "$1"; sleep 8; }
run() { printf 'pokew %s 0x00000001\ndcache w\n' "$GO" >> "$SESSION/commands.txt"; sleep 2; }
scene() { # name floor lighting-switches...
    name=$1; floor=$2; shift 2
    for arm in on off; do
        w=; [ $arm = off ] && w=p4_exp_no_world=1
        load "$floor"; ab "flat_${name}_${arm}_stand_$r" $w "$@"
        load "$floor"; run; ab "flat_${name}_${arm}_run_$r" $w "$@"
    done
}
for r in $(seq 1 "$R"); do
    scene f28 110
    scene f20 1
    scene f44 109
    scene f28lit 110 p4_light_world=1 p4_light_char=1
    scene f20lit 1 p4_light_world=1 p4_light_char=1
done
python - <<'PY'
import json, glob, re, statistics
arms = {}
for path in glob.glob('build/psplink_b760/experiments/flat_*.json'):
    m = re.search(r'flat_(\w+?)_(on|off)_(stand|run)_\d+\.json$', path.replace('\', '/'))
    avg = json.load(open(path)).get('average')
    if m and avg:
        arms.setdefault(m.groups(), []).append(avg)
for key in sorted(arms):
    a = arms[key]
    print('%-8s %-3s %-5s cpu %6.2f ms  ge_wait %6.2f ms  fps %5.1f  (n=%d)' % (*key,
          statistics.mean(x['cpu_ms'] for x in a), statistics.mean(x['ge_wait_ms'] for x in a),
          statistics.mean(x['fps'] for x in a), len(a)))
PY
