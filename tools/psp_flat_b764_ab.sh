#!/bin/sh
# b764-b770 PSP session for experiment/flat-render (docs/flat_render_device.md). One boot, one pack:
#   sh tools/psp_flat_b764_ab.sh all  [rounds]    # build/psplink_b770_all: every field as world packets
#   sh tools/psp_flat_b764_ab.sh ship [rounds]    # build/psplink_b770_ship: the shipped pack (battle arenas only)
# Needs the PSPLink session of docs/perf_status.md ("How to work") running that folder's PRX and data, a loaded save
# standing in any field, profiler and hitch log off, 333 MHz, tools/routes/side_lr.txt copied to
# ms0:/PSP/GAME/P4/route_mid.txt. Default 2 rounds, about 40 minutes for `all`, 15 for `ship`.
# The scene is loaded again before every arm, so caches start cold for each. Arms only change switches that are off
# by default; psp_probe_ab.py restores its DEFAULTS after each one.
set -e
PACK=${1:?all or ship}
R=${2:-2}
BASE=0x08804000
SESSION=${P4_SESSION:-build/psplink_session}
DIR=build/psplink_b${P4_FLAT_BUILD:-770}_$PACK  # b770 by default; P4_FLAT_BUILD=764 for the earlier folders
GO=$(printf '0x%08x' $((0x$("$PSPDEV/bin/psp-nm" "$DIR/p4.elf" | awk '$3 == "p4_route_go" {print $1}') + BASE)))
mkdir -p "$DIR/experiments"
# b771: the running boot must have accepted a pack (b764-b769 ship runs had a rejected v2 pack and no one saw it)
NB=b${P4_FLAT_BUILD:-770}
PACKLINE=$(grep -a -e "$NB static pack: [0-9]* file groups" -e "$NB static pack: no p4static" -e "$NB static pack: p4static.bin is not" "$SESSION/console.log" | tail -1)
case "$PACKLINE" in *"file groups"*) echo "pack: $PACKLINE";; *) echo "no accepted pack in this boot: ${PACKLINE:-no static pack line}"; exit 1;; esac
# b771: own variable name (sh has no locals: `label` here renamed the caller's run arms), an arm already recorded is
# skipped (a rerun resumes), and a failed arm is tried once more (a share read can fail now and then)
have() { [ -f "$DIR/experiments/${PACK}_$1.json" ]; }
ab() { ab_label=$1; shift; have "$ab_label" && { echo "have $ab_label"; return 0; }
       set -- $(for s in "$@"; do printf -- '--set %s ' "$s"; done)
       python tools/psp_probe_ab.py "${PACK}_$ab_label" --base $BASE --build-dir "$DIR" --samples 4 "$@" ||
       python tools/psp_probe_ab.py "${PACK}_$ab_label" --base $BASE --build-dir "$DIR" --samples 4 "$@"; }
# b771: a refused request means the arm would measure the previous scene (on the PSP every request after `battle 512`
# was refused: the launcher keeps a battle request running until the battle ends), so stop instead of measuring it
load() { out=$(python tools/psp_scene.py --base $BASE --elf "$DIR/p4.elf" "$@" 2>&1); echo "$out"
         case "$out" in *refused*) echo "SCENE REFUSED ($*): stopping, the arm would measure the wrong scene"; exit 1;; esac; sleep 8; }
# end the battle by mashing cross until the launcher brings the party back to the field (up to ~3 minutes)
endbattle() { from=$(wc -c < "$SESSION/console.log")
    for i in $(seq 1 60); do
        python tools/psp_press.py --base $BASE --elf "$DIR/p4.elf" cross:1 cross:1 right:0.3 cross:1 > /dev/null 2>&1
        tail -c +$from "$SESSION/console.log" | grep -a -q "SCENE battle .*returned\|SCENE battle .*done\|SCENE battle .*ended" && { echo "battle over"; return 0; }
    done; echo "battle did not end: stopping"; exit 1; }
run() { printf 'pokew %s 0x00000001\ndcache w\n' "$GO" >> "$SESSION/commands.txt"; sleep 2; }
# name, scene words (quoted), then arms as label=switch,switch (label alone: the defaults)
scene() {
    name=$1; where=$2; moving=$3; shift 3
    for arm in "$@"; do
        label=${arm%%=*}; sw=; [ "$label" != "$arm" ] && sw=$(echo "${arm#*=}" | tr ',' ' ')
        have "${name}_${label}_stand_$r" || { load $where; ab "${name}_${label}_stand_$r" $sw; }
        if [ "$moving" = run ] && ! have "${name}_${label}_run_$r"; then load $where; run; ab "${name}_${label}_run_$r" $sw; fi
    done
}
SKIN="base inst=p4_skin_instances=8 rtt=p4_skin_instances=8,p4_skin_rtt_list=1"
for r in $(seq 1 "$R"); do
    if [ "$PACK" = all ]; then
        scene junes "field 9 4" run base noworld=p4_exp_no_world=1 inst=p4_skin_instances=8 rtt=p4_skin_instances=8,p4_skin_rtt_list=1
        [ -n "$P4_F63" ] && scene f63 "field 63 1" stand $SKIN  # b771: off unless P4_F63=1: the launcher warp to field 63 room 1 leaves a white screen at ~230 ms CPU a frame on the PSP (b531 too)
        scene f20 "field 20 1" run base noworld=p4_exp_no_world=1
        scene f28 "field 28 2" run base noworld=p4_exp_no_world=1
        have b512_base_stand_$r && have b512_learn_stand_$r || { scene b512 "battle 512" stand base; ab b512_learn_stand_$r p4_world_learn_out=1; endbattle; }  # one battle: the second load would be refused
    else
        scene junes "field 9 4" run base
        [ -n "$P4_F63" ] && scene f63 "field 63 1" stand base
        scene f20 "field 20 1" run base
        scene f28 "field 28 2" run base
    fi
done
python - "$DIR" <<'PY'
import json, glob, os, re, statistics, sys
arms = {}
for path in glob.glob(os.path.join(sys.argv[1], 'experiments', '*.json')):
    m = re.search(r'(all|ship)_(\w+?)_(\w+?)_(stand|run)_\d+\.json$', path.replace('\\', '/'))
    avg = json.load(open(path)).get('average')
    if m and avg:
        arms.setdefault(m.groups(), []).append(avg)
for key in sorted(arms):
    a = arms[key]
    print('%-4s %-6s %-8s %-5s cpu %6.2f ms  ge_wait %6.2f ms  fps %5.1f  (n=%d)' % (*key,
          statistics.mean(x['cpu_ms'] for x in a), statistics.mean(x['ge_wait_ms'] for x in a),
          statistics.mean(x['fps'] for x in a), len(a)))
PY
