# Flat render: PSP test plan (b770)

For the agent that holds the PSP (the world-still / perf-direct-render line). Everything below was prepared and
checked in PPSSPP for counts, memory and pictures only. No timing from PPSSPP is used as evidence. Background:
`docs/flat_render.md` (audit, memory, proposal).

## What to test

| | |
|---|---|
| Repository | the repository, branch `fix/issue38-list-overflow` (the active development line, b721-b722 issue #38 fixes included). `experiment/flat-render` was fast-forwarded into it; the `the repository-flat` worktree is no longer needed. Not merged into `main` |
| Build | b770. Source identical to `345de82`; the integrated commit is named in "Integration" below |
| Your work in it | `perf-direct-render` **through b757** (`c1ab30c`): b752-b754 merged at b764, b755-b757 at b765. Merged without changes to your switches |
| New on this branch, all off by default | b761 `p4_cov_census`, `p4_skin_instances`, `p4_skin_rtt_list`; b763 `p4_static_group_trim`; b766-b769 `p4_group_scene`, `p4_group_scene_all`, `p4_group_scene_check`; b770 `p4_group_quarantine` (debug). b762/b767: pack tool changes (more world entries, offline only) |
| Not touched | `p4_world_still*`, `p4_guard_*`, `p4_world_inplace`: your experiments, left at your defaults |

### Ready builds (on this machine)

| folder | kind | pack | `p4static.bin` sha256 (first 16) |
|---|---|---|---|
| `build\psplink_b770_all` | debug (PSPLink, profiling) | every field as world packets (`build/flat_allfields3`, 156.4 MB, 23,854 entries, largest group 1.92 MB) | `876eb280d3683ecd` |
| `build\psplink_b770_ship` | debug (PSPLink, profiling) | shipped-type pack: the current tool's defaults, battle arenas as world packets only (`build/ship_pack_b770`, 104.7 MB, 18,806 entries, largest group 1.18 MB) | `d4524a5d20ab4442` |
| `build\release_b770_all` | release (XMB) | as `psplink_b770_all` | `876eb280d3683ecd` |
| `build\release_b770_ship` | release (XMB) | as `psplink_b770_ship` | `d4524a5d20ab4442` |

`p4.prx`: debug `d2e0d252e1f211ae`, release `f3d754c2af9430d4` (first 16 of sha256). The two folders of a kind
differ only in `p4static.bin` and its line in `manifest.json`. The other packs (`p4clut.bin` `424480fe03a146ee`,
`p4sprite.bin` `5cc91805b0571ca3`, `p4strips.bin` `1819864efa90e5fe`) are the same in all four.
`build\release_b770` is a link check only (no `p4clut.bin`, stale pack): do not deploy it.

**Correction (b770 integration):** the b764-b769 `_ship` folders, and `build/psp_dist`, held a version-2
`p4static.bin` (`55756d1dc3d2cf2a`, 93.7 MB). The runtime reads version 3 since b533 and rejected it ("is not a
version 3 pack"), so those `ship` runs had no pack: the PSP built its own entries at runtime. The PPSSPP `ship`
numbers below are marked as such. `ship_pack_b770` is the version-3 baseline. It differs from the all-field pack
only by `--world-path`, and its size is close to the b632 public release pack (104.3 MB).

### Rebuilding them

```sh
cd <repository>
export PSPDEV=<pspdev>
ISO="Shin Megami Tensei - Persona 4 (USA).iso"
# side packs: the same three files in both pack folders (hashes above)
mkdir -p build/flat_allfields3 build/ship_pack_b770
for d in flat_allfields3 ship_pack_b770; do cp build/flat_allfields/p4{clut,sprite,strips}.bin build/$d/; done
# all-field pack, ~170 s; FIELD/PACK/ without a leading slash (Git Bash turns /FIELD/... into a Windows path)
python tools/psp_static_pack.py --iso "$ISO" --world-path FIELD/PACK/ --out build/flat_allfields3/p4static.bin
# shipped-type pack (tool defaults), ~150 s
python tools/psp_static_pack.py --iso "$ISO" --out build/ship_pack_b770/p4static.bin
for p in all:flat_allfields3 ship:ship_pack_b770; do
    python tools/psp_hw_debug.py --asset-packs build/${p#*:} --out build/psplink_b770_${p%%:*}
    python tools/psp_hw_debug.py --release --asset-packs build/${p#*:} --out build/release_b770_${p%%:*}
done
```

Check a pack's version before deploying it:
`python -c "import struct,sys;print(struct.unpack('<4I',open(sys.argv[1],'rb').read(16))[1])" PATH` must print 3.
The debug build's `.bss` ends 740 B below `.p4image` at b770 (b765 moved a 4 KB check buffer of
`p4_guard_box_check` to the heap after merging b757; the b770 tables are on the heap). Put any new table on the heap.

## Integration (2026-12-06)

- `experiment/flat-render` (b760-b770) was fast-forwarded into `fix/issue38-list-overflow` in the repository at
  `e451427`. That branch had no commits since flat-render's base (`5bbbb36`, which merged b721-b722 into
  perf-direct-render), so no conflicts occurred and nothing was rewritten. The commits after `e451427` change docs only. All four
  folders above were built from that source in the repository.
- perf-direct-render through b757 (`c1ab30c`) is contained exactly once: b752-b754 came in through the b764 merge
  and b755-b757 through the b765 merge. The debug `p4.prx` built in the repository is byte-identical to the one built
  in the old worktree.
- Not on this line, and not merged (other agents' branches, never merged into it): `perf-collision` (b735,
  `p4_col_grid 2` default), `perf/shuffle-time` (18 commits, own numbering b1329-b1332), `experiment/retail-c-audit`
  (Izanagi import audit). Merging any of them is a separate decision.
- Checked here: debug and release builds compile and link (debug `.bss` ends 740 B below `.p4image`, release 67 KB below). PPSSPP
  smoke tests: the debug all-field build and the release shipped-type build boot, load the save, accept their pack
  (2793 groups) and reach field 28 room 2. The only PPSSPP error is the known "Jump to invalid address" after the log ends.
- Every switch added on flat-render is off by default. The defaults are b722's plus perf-direct-render's
  own (b754 `p4_world_still 2`). The all-field pack is not the default: the default asset
  path (`build/psp_dist`) is untouched.
- `build/psp_dist/PSP/GAME/P4/p4static.bin` is a version-2 pack (Nov 30). Any build made without `--asset-packs`
  copies it, and the runtime rejects it: such a build runs with no pack. Pass `--asset-packs` explicitly, or
  replace that file with `build/ship_pack_b770/p4static.bin` after checking with whoever owns `psp_dist`.

## Device rules

- The repo has no PSP lock file. Run only inside your own PSPLink session (`docs/perf_status.md`, "How to work"),
  never in parallel with other PSPLink work. I have not touched the device.
- 333 MHz, profiler and hitch log off, a save loaded and standing in any field. Copy `tools/routes/side_lr.txt`
  to `ms0:/PSP/GAME/P4/route_mid.txt` for the running arms. It is in the integrated repo; the perf-direct-render
  worktree had it deleted, uncommitted.
- Run every command from the repository on `fix/issue38-list-overflow`: the script, the routes and the folders are there.
  No separate flat-render or perf-direct-render worktree is needed.
- Each boot runs one pack: deploy `psplink_b770_all`, run its arms, then deploy `psplink_b770_ship`.

## Session 1: arms (script)

```sh
sh tools/psp_flat_b764_ab.sh all  2    # ~40 min (P4_FLAT_BUILD=770 is the default)
sh tools/psp_flat_b764_ab.sh ship 2    # ~15 min, after redeploying the shipped pack
```

The script loads the scene again before every arm (cold caches for each) and calls `psp_probe_ab.py` with
`--build-dir`. Results go to `build/psplink_b770_<pack>/experiments/*.json`, and a table prints at the end.

| scene | how loaded | arms in the `all` boot | `ship` boot |
|---|---|---|---|
| Junes West Entrance | `field 9 4`, stand and run | base; `p4_exp_no_world=1`; `p4_skin_instances=8`; `p4_skin_instances=8` + `p4_skin_rtt_list=1` | base |
| Field 63 room 1 (crowd) | `field 63 1`, stand | base; skin instances 8; + rtt list | base |
| Heaven entrance | `field 20 1`, stand and run | base; `p4_exp_no_world=1` | base |
| F28 | `field 28 2`, stand and run | base; `p4_exp_no_world=1` | base |
| Battle 512 | `battle 512`, at the command menu | base; `p4_world_learn_out=1` | |

What each comparison answers:

- **all base vs ship base**, per scene: does the all-field pack pay on the device (fewer CPU-clipped guard draws,
  more world packets)? This is across boots, so 2 rounds at least.
- **all base vs `p4_exp_no_world=1`**: the same answer inside one boot. World packets off sends the same geometry
  through the guard and static list paths.
- **skin instances / rtt list**: CPU time for crowds (Junes and field 63 hold several characters of one model).
- **learn_out** in battle 512: 14 box-culled packets a frame still take the RenderWare body there.

### Counters to record per arm

From the probe JSON: `cpu_ms`, `ge_wait_ms`, `fps` (3 or more `hwperf` windows). From `p4_hwdbg.log` over the same
window:

- `static pack groups: N KB held; loaded / freed (trimmed) / refused`
- `arena 8192 KB: used / peak / largest free; refused`
- `display list peak N of 131072 words; draws refused`: world lists in place must keep refused at 0
- `skin list 1 per 256 frames: hits / records`, `skin instances N: hits records; lists hold KB` (skin arms)
- `world direct top` and `world keep` lines (learn_out arm)

## Session 2: group lifetime over a long trip

Memory counts as in PPSSPP, plus what only the device can give: GE drain time and frame spikes at a release, and
what a revisited room pays to load its groups again.

### Two policies, both kept for comparison

- **Pressure-based**, `p4_static_group_trim` KB (b763): while the arena's largest free block is under that size,
  the least recently drawn group idle for `p4_static_group_trim_idle` frames (300) goes, one a frame, at frame end.
  Room eviction inside `static_group_room` (b535, always on) is pressure-based too: a new group pushes out idle ones.
- **Scene-aware**, `p4_group_scene` W (b766-b769), below.

### The scene-aware policy: `p4_group_scene` (b766-b769)

World-packet groups are released at scene boundaries instead of when memory runs out:

- **Boundaries**: the start of every field load (`.p00` request, `port/platform.c`; later parts only extend).
  Field rooms and battle arenas are all field loads, and the game asks for the field's `.p00` again after a battle
  or an event. b809 dropped the sequence-change boundary (`observe()` in `port/scene_menu.c`): it also fired on
  events and menus, released the field's groups, and the return read them again. The rendering layer's only
  input is `p4_render_scene_boundary(starts)`, which needs no knowledge of the retail game's state, so the
  Izanagi core can call it.
- **What goes**: W frames (`p4_group_scene`, 30 in the runs) after the last boundary of a chain, every field-pack
  group whose file the game has not opened since the chain began and that has not been drawn for W frames. With
  `p4_group_scene_all` 1, every group qualifies, model files included. Battle stages are field packs (`f240_*`),
  so they are covered.
- **Safety**: the release runs at `begin_frame`, after `load_release_check`. No list is open there, and it waits until
  the GE has finished every queued list. W is at least `SG_IDLE` (8 frames), so the buried world-keep and world-still
  copies are past the GE. `static_group_free` drops every binding, copy and VRAM copy, as room eviction does.
- `p4_group_scene_check=1` fills each block with 0x7f before freeing it, so a late reader would draw spikes.
- `p4_group_quarantine` N (b770, debug): a group released by either policy is filled with 0x7f and held N frames,
  then checked word by word before it is freed (dcache invalidated first, so GE writes show too). A changed word
  logs `group quarantine: LATE WRITE into file XXXXXXXX: N words changed, first at +0x... = value`. A freed block
  cannot be checked: the arena writes its free-list links into it and reuses it within frames. The quarantine holds
  arena memory (`KB in quarantine` in the logs), so its refusal counts are not comparable with other runs. Room
  eviction frees at once (it needs the memory now) and is not covered.

### Runs

Load these scenes in turn with `psp_scene.py`, waiting about 30 s in each (70 s in a battle, mashing ✕; if the
battle ends in Shuffle Time, pick a card by hand):
`field 20 1`, `field 9 4`, `battle 578`, `field 6 1`, `field 63 1`, `field 20 1`, `field 9 4`, `battle 578`,
`field 28 2`, `field 63 1`, `field 6 1`, `field 20 1`, `field 9 4`. The route revisits fields 20, 9/4, 63 and 6 and
battle 578, so released groups load again. Poke the switches after boot, and set `p4_hitch_ms=50` in every run (it
logs only slow frames; this session measures no FPS):

| run | build | switches | answers |
|---|---|---|---|
| 1 | `psplink_b770_all` | defaults | the baseline: no policy release |
| 2 | `psplink_b770_all` | `p4_group_scene=30` | scene-aware alone |
| 3 | `psplink_b770_all` | `p4_group_scene=30`, `p4_static_group_trim=1536` | both together (the candidate) |
| 4 | `psplink_b770_all` | `p4_static_group_trim=1536` | pressure-based alone, for comparison with 2 |
| 5 | `psplink_b770_ship` | defaults | the shipped-type pack |
| 7 | `psplink_b770_ship` | `p4_group_scene=30`, `p4_static_group_trim=1536` | the policy with the pack players have now (see the PPSSPP rows below) |
| 6 | `psplink_b770_all` | as run 3, plus `p4_group_scene_check=1`, `p4_group_quarantine=60` | late reads (pictures) and late writes (log); correctness only |

Record per scene: the minimum largest free block, arena refusals, group loads/frees/refusals, and every
`pressure flush` line. Then the device-only numbers:

- **GE synchronisation at a release**: every `group scene:` line gives `GE drain N us` (the wait for the GE to finish
  every queued list) and `release N us` (unbinding and freeing). Report worst and median of each per run.
- **Frame spikes at a release**: the `hitch frame F N ms` lines whose frame F is within 2 of a `group scene:` line's
  frame (boundary frame + frames on). Compare with the hitch lines at the same scenes in run 1, where nothing is
  released: a spike that run 1 also has belongs to the load, not to the release. For trim (run 4) there is no line
  per release; count `trimmed N` in the 256-frame report and look for hitch lines in those windows.
- **Reload cost on revisits**: every `group reload: file X N KB read and checked in N us, N frames after the
  request; released by scene|trim N frames before` line, and the session totals in each
  `group totals:` line (`N reloads after a policy release (KB, ms, worst us)`), printed after each release and
  each 256-frame report (`group quarantine N:` follows it in run 6). The read runs on the disk
  thread during the game's own load; also note whether the room's first frames show world geometry missing (the
  load finished after the room appeared: `frames after the request` larger than the load screen).
- Run 6: any `LATE WRITE` line is a bug to report with the file id; any spike in its screenshots is a late reader.

PPSSPP gave, same route:

| run (build) | groups held | largest free, worst | arena refusals | group refusals | pressure flushes |
|---|---|---|---|---|---|
| all, defaults (b768) | up to 2.6 MB | 864 KB after battle 1, stuck below 1.13 MB after | 3-31 a scene from the first field after battle 1 | 6-12 a scene | 0 |
| all, trim 1536 only (b764) | up to 2.4 MB | 711 KB | 4, once | 0 | 1 |
| all, group scene 30 (b769) | 0.3-2.2 MB | 687 KB, mostly 1.7 MB or more | 26 at one scene, 3 at another | 0 | 2 |
| all, group scene 30 + trim 1536 (b769)\* | 0.3-1.9 MB | 829 KB; 2.3 MB or more in 6 of its 11 scenes | 0 | 0 | 0 |
| no pack, runtime-built entries (b764, labelled "ship" before b770) | up to 1.25 MB | 1.2 MB | 0 | 0 | 0 |
| ship, real v3 pack, defaults (b770) | up to 2.6 MB | 21 KB; under 560 KB in 10 of the 12 scenes after battle 1 | at 4 scenes: 30, 604 (battle 2), 3, 2 | 5, at one scene | 3 |
| ship, real v3 pack, group scene 30 + trim 1536 (b770) | 0.25-1.3 MB | 1.16 MB | 0 | 0 | 0 |

\* That run stopped in Shuffle Time after battle 2 (✕ does not pick a card). The numbers cover its first 11 scenes.

- The group scene policy released 13 groups (107 KB to 1.9 MB each) in the long run, in 0.2-1.8 ms each at a
  boundary.
- Check mode was on in both group-scene runs. All 13 field screenshots match the policy-off run apart from
  animation, including scenes after a release and rooms revisited after their groups went. Battle screenshots
  are not comparable (battle timing varies with the mashing).
- b766 (sequence changes only, "not drawn since the boundary") released almost nothing: held grew to 3.3 MB. The old
  scene draws on through its fade-out, and field-to-field changes keep the game's sequence. Kept for the record in
  `docs/flat_render.md`.
- b770, run 6's switches (scene 30, trim 1536, check, quarantine 60), same route, 13 scenes completed:
  - 0 late writes in 63 checked blocks: 11 scene releases (107 KB to 1.9 MB) and the trimmed groups, each held
    60 frames, then checked.
  - 41 groups were loaded again after a policy release, 6.8 MB in all: 6 after a scene release (491-862 KB), 35
    after trim (mostly 1-70 KB model groups). Every reload was published 0-1 frames after its request, inside the
    game's load. PPSSPP read times are host times, so they are not quoted. The device numbers are what counts.
  - Quarantine holds up to 1.9 MB for 60 frames. That caused arena refusals at three scenes (6, 8 and 2) and group
    refusals at two (1 each) that runs 2 and 3 did not have. That is the expected cost of the debug mode, which is
    why run 6 is for correctness only.
  - Run twice (the second on the final b770 binary, whose only change was splitting log lines): same results, 0
    late writes both times. Logs `g770_q.log`, `g770_q2.log`.
  - The GE drain read 0-1 µs in PPSSPP, which models no GE latency. Only the device can give that number.

The device needs a check because its heap and the PPSSPP heap differ (issue #42, `p3f-f7`). Issue #42's corrupted
block is in the game heap, outside our arena. The group release touches only arena blocks and runs outside the
game's field teardown (`p3f-f7` sees no overlap).

- Add Yukiko's castle (f023) after a battle there. The issue #42 reporter filled the arena there with the shipped
  b632 pack. Do not warp into dungeon floors from a town save: `floor 109` from Junes and `field 44 0` both crash
  in the game's own loader with either pack (my route bugs, not renderer bugs). Load floors from a save standing
  in the dungeon.

## Pass criteria before anything becomes a default

- The all-field pack becomes the default only together with a group lifetime switch, and only if on the device:
  (a) CPU or frame time is no worse than ship in every scene of session 1; (b) run 3 (or run 2) of session 2 shows no
  group refusals and arena refusals no worse than ship; (c) the f023 trip does not fill the arena. Without a lifetime
  switch the all-field pack fails (b) in PPSSPP already. Also (d) no release adds a hitch that run 1 does not have
  at the same scene, (e) a revisited room's group reloads finish within its load (no missing world geometry on its
  first frames), and (f) run 6 logs no `LATE WRITE` and its pictures show no spikes.
- Scene-aware against pressure-based (run 2 against run 4): keep both switches whatever the result. The one with
  fewer refusals and no worse spikes is proposed as the default to pair with the all-field pack.
- `p4_group_scene` + trim with the shipped-type pack: in PPSSPP they take the long route from 2-604 arena refusals a
  scene and 3 pressure flushes to none (rows above; the pre-b770 "neutral" note came from runs without a pack). This
  is the configuration players run today, so run 7 against run 5 is the first candidate for a default change, after
  the device shows no added hitches (d), reloads within the load (e) and no late writes (run 6 on the ship folder if
  time allows). Issue #42 (`p3f-f7`) reports running out of memory with the b632 pack, so they should see this.
- `p4_skin_instances` / `p4_skin_rtt_list` become defaults only if Junes and field 63 show lower CPU and the shadow
  pictures match.
- `p4_world_learn_out` stays off unless battle 512 shows a gain. The tank battle showed none (b555).

## Checked in PPSSPP already (counts and pictures)

Coverage census (`p4_cov_census`, b764, route F28 → F20 → Junes → battle 512), draws per frame through the general
RenderWare body:

| scene | ship: CPU-clipped guard | ship: list / plain | all: guard | all: list / plain | all: packets via the body |
|---|---|---|---|---|---|
| F28 | 13.3 | 12.0 / 0.7 | 0 | 5.0 / 1.0 | 5.0 |
| F20 | 1.0 | 11.1 / 3.5 | 0 | 11.1 / 1.9 | 2.8 |
| Junes 9/4 | 0 | 7.1 / 16.9 | 0 | 5.1 / 17.9 | 11.0 |
| battle 512 | 16.1 | 12.1 / 2.0 | 0 | 0.9 / 7.5 | 15.0 |

Every class except skinned characters is counted, the shadow camera texture pass included. Script:
`covtab.py`. Counts move by up to 3 a frame between two runs of the same
route (F20 guard was 4.3 in a first pass).

- With the all-field pack the guard path, CPU clipping at the guard band, is gone from all four scenes.
- What still takes the body is mostly reason 4, geometry with no packet. F28's 5 translucent draws a frame come from
  model files (`MODEL/FIELD/*.RMD`), not from `FIELD/PACK`, so `--world-path` cannot reach them.

Skipped world geometries (b767 pack, 17 left of 34 in the b762 pack; each still draws, correctly, through the body):

| reason | count | decision |
|---|---|---|
| UV range needs runtime rebasing | 13 (F007, F008, F011, F013, F017) | left: packing them needs UV rebasing at draw time |
| integer quantization flips a triangle | 2 (F012_002, F015_001) | left: too large for s16 below a 1/16-unit lattice, and their failing triangles are 0.019-0.024 units high, above the sliver bound |
| non-finite attribute (NaN normals) | 2 (F011_001, F024_002; lit form only) | left: the data is broken |

- b767 fixed a b762 regression: b762 dropped triangles under 1/256 of their longest edge and emptied 7 meshes, whose
  entries were then refused.
- b767 keeps every triangle. It only exempts triangles under 1/64 unit high from the flip test. That is 8x under
  the 0.125-unit position error every packed vertex already has, so they cover no pixel either way. 9 entries came
  back.
- The bound was not raised to take the last two. These draw correctly as they are.

Pictures, same frames with each pack (b764): F28, F20 and Junes differ in about 1% of pixels, battle 512 in 14%.
All of it is animation phase (idle characters, the boss pose, a sparkle) and the s16 edge pixels of F28's gate bars.
Nothing is missing or misplaced. Judge those edges on the device screen.

Every PPSSPP run printed "Jump to invalid address: 00000000" after its log had ended normally. This happens with both
packs and with every switch set, most likely at shutdown, but that is unconfirmed.

## Results

(to be filled in by the session)

### Junes 9/4: world packets on/off, skin switches (2026-12-06, all-field pack, b770)

Method: each round is a fresh boot with the packet-on arms first. A `p4_exp_no_world=1` arm leaves its atomics learned
as WD_CALL, so a later "base" arm in the same boot draws 0 world packets (`world packets direct 0`); the earlier mixed
rounds were discarded. Logs: build/psplink_b770_all/experiments/j770_pk_*.

CPU ms (unprofiled, two boots):

| arm | stand | run |
|---|---|---|
| base (packets on) | 47.4 / 47.9 | 50.6 / 50.9 |
| + p4_skin_instances=8 | 47.0 / 46.6 | 50.8 / 50.0 |
| + instances + p4_skin_rtt_list=1 | 46.1 / 46.4 | 49.8 / 49.9 |
| p4_exp_no_world=1 | 43.6 / 44.7 | 46.6 |
| no_world + instances | 42.7 | 45.9 |
| no_world + instances + rtt list | 43.5 (one outlier window) | 45.4 |

- Packets cost +3.7 ms CPU standing, +4 ms running, +5.6 ms frame (period 52.6 vs 46.3 ms).
- The skin switches save 1-1.5 ms together, with packets on or off: independent of packets and cumulative
  (instances 0.3-1.3 ms, the RTT list another 0.5-0.9 ms).
- GE busy 33.9 vs 33.0 ms (+0.9 ms with packets). The frame is CPU-bound either way, but GE busy alone is already at
  the 33.3 ms budget, so 30 FPS in Junes also needs GE work cut, not only CPU.
- Vertices: the same per class (same meshes). Lit packets: 3 draws, 444 vertices a frame, 0.58 ms. Alpha packets:
  3 draws, 89 vertices, 0.47 ms, vs 0.23 ms as lists without packets.
- `static world`: runs 0, CPU clip runs 0, cut triangles 0. Every packet in Junes is wholly inside the guard band,
  so the packet's crossing-run machinery buys nothing here.
- `world prof` per frame: cache 0.54, classify 0.61, runs 0.21, meshes 1.47 ms = 2.8 ms of packet setup. Without
  packets the same atomics replay learned static-list CALLs (cost near zero, not in the census).
- Cycles and cache misses (profiled boot, kilocycles and misses per frame, packets on vs off; console slices in
  build/psplink_b770_all/experiments/prof_manual/):

  | section | cpu_k stand | cpu_k run | imiss stand | dmiss stand |
  |---|---|---|---|---|
  | frame | 16503 vs 15649 (+854) | 17461 vs 16237 (+1224) | 48032 vs 43008 | 46650 vs 44314 |
  | wdir (world direct) | 1950 vs 897 | 1878 vs 763 | 6191 vs 1557 | 5971 vs 2636 |
  | wemit (packet emit) | 1035 vs 461 | 997 vs 391 | 4339 vs 1255 | 3291 vs 2031 |
  | wpass | 6490 vs 5730 | 6357 vs 5423 | 19478 vs 14824 | 20660 vs 18467 |

  The same ~207 entries a frame go through world direct in both arms; with packets they cost twice the cycles, with
  4x the instruction misses and 2.3x the data misses. About 7000 extra misses a frame explain most of the +850k cycles:
  the packet path is cold code plus packet headers and mesh tables read from main memory, where a list CALL is a
  few words.

Per-entry format, built: `p4_world_inside_list` (b771 source, b772 fixed; off by default). A world packet whose atomic
is wholly inside the guard band (`sl_inside`) is refused per call; the atomic takes the static list and world direct
learns it as a recorded CALL. Packets stay for atomics crossing the band. The world-packet switches are part of the
world direct key (`wd_bits`, learn and compare), so toggling them relearns. (b771 had them only on the compare side:
with the switch on no entry matched and every atomic took the body, Junes 64 ms; those arms are void.)

b772, one fresh boot, all-field pack, off / on / off / on per place (CPU ms, frame ms, packets per 256 frames):

| place | off | on | off again | on again |
|---|---|---|---|---|
| Junes 9/4 stand | 46.4 / 51.9 (9472) | 40.3 / 42.6 (0) | 46.6 / 52.1 (9472) | 42.5 / 44.4 (0) |
| Junes 9/4 run | 51.4 / 55.1 (9472) | 41.1 / 42.5 (0) | 47.4 / 52.4 (9472) | 40.9 / 42.4 (0) |
| Heaven 28/2 stand | 33.6 / 34.2 (6656) | 33.1 / 34.8 (4352) | 33.4 / 34.1 (6656) | 32.8 / 34.4 (4352) |
| field 28 2 run | 56.3* / 57.9 (6474) | 44.2 / 51.9 (4352) | 44.9 / 52.1 (6912) | 45.5 / 53.0 (4352) |
| field 20 1 run | 21.4 / 33.6 (0) | 21.2 / 33.7 (0) | 19.8 / 33.6 (0) | 21.5 / 33.7 (0) |
| tank battle 578 | 35.1 / 35.6 (3840) | 35.6 / 36.1 (3840) | 35.2 / 35.6 (3840) | 35.4 / 35.9 (3825) |

(* first arm after the load.) Junes: frame 52-55 -> 42.5 ms; elsewhere neutral within noise (Heaven keeps the
crossing packets, the tank battle's packets all cross). Toggling relearns both ways (packet counts above).
Logs: build/psplink_b772_all/experiments/w772_*.
Picture check (b772, game screenshot path, off / on / off, Junes 9/4 and Heaven 28/2; shots and side-by-side sheets in
build/psplink_b772_all/experiments/shots/): same picture. Differences are the idling characters, the FPS overlay and
single-pixel edge lines on the Junes window frames (list vs packet vertex quantization); no missing or moved geometry.
Not a default yet: needs the long route (s770g.sh, crash/arena check) and a dungeon with it on.

### Default candidates on the ship v3 pack (b772, 2026-12-06)

"on" = `p4_world_inside_list=1 p4_skin_instances=8 p4_skin_rtt_list=1`, "off" = all 0; one fresh boot, ship pack
d4524a5d, off / on / off / on per place, CPU ms (logs build/psplink_b772_ship/experiments/s772_*):

| place | off | on | packets |
|---|---|---|---|
| Heaven 28/2 stand | 32.2 / 32.3 | 31.9 / 32.2 | 0 |
| floor 110 run | (52.0 first) / 29.1 | 30.7 / 29.2 | 0 |
| floor 109 stand | 19.0 / 19.7 | 19.2 / 19.3 | 0 |
| entrance (floor 1) run | (80.4 first) / 42.3 | 42.0 / 42.2 | 0 |
| Junes 9/4 stand | 40.0 / 40.3 | 38.7 / 38.9 | 0 |
| Junes 9/4 run | 43.2 / 40.9 | 41.3 / 40.4 | 0 |
| field 20 1 run | 76.2 / 71.8 | 71.6 / 71.5 | 0 |
| tank battle 578 | 35.1 / 35.0 | 35.4 / 35.6 | ~3840 |

- The ship pack has no field world packets, so `p4_world_inside_list` changes nothing in fields; its Junes gain
  belongs to the all-field pack. With the ship pack Junes is already ~40-42 ms.
- Skin switches: Junes stand -1.3 ms, run ~-0.5, elsewhere noise; tank battle +0.3..0.6 ms in both on arms.
- No crash in the dungeon floors (110, 109, 1) or town.
- field 20 1 (launcher route) is ~72 ms with the ship pack against ~21 ms with the all-field pack (b772 w772_f20):
  guard result misses 30735 vs 768 and arena allocs 11218 vs 384 per window: f20 geometry goes through the guard/CPU
  clip path without its group. Not a switch effect.
- Arena largest free block fell across the session (3088 -> 2409 -> 1542 -> 935 -> 569 KB) in both arms.

Long route (s772g.sh, ship pack, defaults = "off", g772_off.log): finished, no crash, but the arena ran out:
`refused 22` (largest free 30 KB) at the field 20 visit after the first field 63, `refused 262` / `300` in the second
tank battle, `refused 52` after the second field 63; static pack groups held grew 739 -> 2607 KB and were never
freed (no group lifetime switch on). The same run with the switches on did not start: PSPLink hung on the reset.

Session 2 on the PSP (b772, `session/s772q.sh`, logs `g772_r*.log` there, summaries `gsum.py`), one row
per run, the 15-scene route above (run 5 = `g772_off.log`):

| run | pack, switches | groups held, max | largest free, worst | arena / group refusals | flushes | GE drain worst / median | release worst | reloads (KB, worst us) | late writes |
|---|---|---|---|---|---|---|---|---|---|
| 1 | all, defaults | 2631 KB | 1038 KB | 107 / 40 | 1 | - | - | - | - |
| 2 | all, scene 30 | 2188 KB | 693 KB | 29 / 0 | 2 | 33.5 / 9.5 ms | 1.7 ms | 10 (7373 KB, 351 ms) | - |
| 3 | all, scene 30 + trim 1536 | 1920 KB | 651 KB | 6 / 0 | 2 | 30.4 / 24.0 ms | 1.8 ms | 44 (6744 KB, 291 ms) | - |
| 4 | all, trim 1536 | 2408 KB | 875 KB | 18 / 4 | 3 | - | - | 44 (4028 KB, 1066 ms) | - |
| 5 | ship, defaults | 2607 KB | 30 KB | 662 / 0 | 3 | - | - | - | - |
| 6 | all, as 3 + check + quarantine 60 | 2861 KB | 506 KB | 2 / 0 | 1 | 34.4 / 28.8 ms | 11.7 ms | 44 (6850 KB, 292 ms) | 0 of 65 blocks |
| 7 | ship, scene 30 + trim 1536 | 1071 KB | 1060 KB | 0 / 0 | 0 | 30.0 / 25.4 ms | 1.8 ms | 46 (3352 KB, 875 ms) | - |

- **Run 1 hung** at the second field 6 load (scene 13): `mesh cache emergency 40: freed 0 bytes, 0 left`, then
  `disc read incomplete: DATA sector 131138 got 0 of 317440 bytes`; the game never arrived. The all-field pack without a
  lifetime switch runs the memory out on the device, as in PPSSPP.
- **Run 5** (what players run): 662 arena refusals, 562 of them in the second tank battle, largest free block 30 KB.
- **Run 7** (ship + both switches): 0 refusals at every scene, largest free block >= 1.06 MB, no crash. Criteria (b)
  and (f) hold (run 6: 0 late writes in 65 checked blocks on the device). **b773 makes `p4_group_scene=30` +
  `p4_static_group_trim=1536` the default.**
- **The GE drain** before each release took 10-34 ms (median ~25 ms): one long frame per scene change. b773 frees
  released groups through `ge_free_later` (after the list being written is done) instead; the drain stays only for the
  check and quarantine fills.
- **Hitches:** the frames near a release are 50-110 ms, but so are most frames there (field 20 runs at 70 ms on the
  shipped pack; `p4_hitch_ms` 50 logs ~400 frames a scene in every run, run 5 included): no release-only spike shows
  beyond the drain itself.
- **Reloads** (criterion e): every reload finished 0-3 frames after its request, inside the game's load. Reads run
  ~6 MB/s; the slowest, 107 KB in 875 ms (run 7), and 1 s in run 4, overlapped the game's own reads of the load:
  Memory Stick contention, but inside the load screen.
- All-field pack + both switches (run 3) still had 6 arena refusals (field 6 and the following field 20): pass
  criterion (b) "no worse than ship" is not met yet for making the all-field pack the default.

Run 3on (run 3 + `p4_world_inside_list=1`, `g772_r3on.log`, all-field pack, scene 30 + trim 1536): no crash, 0 late
writes, but **1613 arena / 64 group refusals** against 6 / 0 in run 3. The field 63 visits went to 4 KB largest free
(718 and 775 refusals), where run 3 held no field 63 groups at all; field 6, field 20 and the battles refuse too.
Inside lists cost arena memory the all-field pack does not have. **`p4_world_inside_list` stays 0** (its Junes
gain, 52 -> 42.5 ms, needs a memory budget first). The skin switches stay 0 (tank battle +0.3..0.6 ms).

Which switch filled field 63 in run 3on (it had the skin switches on too): b774 on the PSP, all-field pack, scene 30 +
trim 1536, `p4_arena_sites=1 p4_mem_audit=1`, route field 6 -> field 63 (40 s) -> field 20, one boot per arm
(`session/s774f.sh`, `s774fq.sh`, logs `f774_*.log` there), 2026-12-07:

| arm | field 63 largest free | refusals | `sl_try` arena site (static list records) |
|---|---|---|---|
| neither | 2657 KB | 0 | 623 KB |
| skin (`p4_skin_instances=8 p4_skin_rtt_list=1`) | 2375 KB | 0 | 642 KB |
| inside (`p4_world_inside_list=1`) | 4 KB, then 33 KB | 231 + 197 | 3713 KB |

The inside list alone fills it: the records made from world packets ("own vertices, world packet exists: 698 lists
1158 KB, copies 567 845 KB") plus what `sl_bytes` does not count (graves, parts, mesh sets; static lists report
1304 KB while the site holds 3.7 MB). The skin switches cost no arena there. b775's `p4_world_inside_list=2` (no
vertex copy) and `p4_list_reserve_kb` are the fixes to measure next on the same route.

b774 short A/B on the PSP (`session/s774.sh`, ship pack, b773/b774 defaults, 2026-12-07, ~21 min of
device time; results `build/psplink_b774/experiments/s774_*`). "rec" = `p4_sl_guard_still=3 p4_sl_record_budget=2000`,
"base" = both 0; arms in the order run:

| place | base | rec | base2 | rec2 |
|---|---|---|---|---|
| Heaven floor 110 run, frame ms | 51.9 | 33.9 | 34.1 | 34.0 |
| field 20 1 run, frame ms | 72.4 | 43.0 | 43.3 | 43.1 |

- The first arm in each place is the entry: static list recording took 835 ms (floor 110, worst frame 60 ms) and
  1191 ms (field 20, worst frame 190 ms) over its windows. After that, recording is ~0.3-1 ms a window in every
  arm, and base2 = rec = rec2 within 0.3 ms. **The earlier "field 20 runs at 72 ms on the ship pack" was this entry
  recording, not the steady state: field 20 runs at 43 ms.**
- guard_still + budget changes nothing at the steady state. Their possible gain is the entry spike, which this order
  did not measure (rec never ran first). **Both stay 0**; next A/B: rec first on a fresh entry.
- b773 release without the drain, confirmed: `group scene:` GE drain 2-8 us (was 10-34 ms), release 12-622 us,
  no crash, no late write.
- The floor 1 goto failed once (`party_end_gather` dialog); the game kept running and field 20 was reached afterwards.

### b775-b776: arena budget, inside list mode 2, entry recording (PSP, 2026-12-07)

Two device sessions, 26.7 min in all (`session/s775.sh`, `s775w.sh`; results
`build/psplink_b775/experiments/s775_*`, console slices `session/s775_*.log`).

**Why mode 1 fills the arena.** `p4_world_inside_list=1` refuses an INSIDE world packet, so `sl_draw` records a body
copy of the atomic's compiled vertices next to the group's packet that already holds them: the geometry is in memory
twice. f774 census, field 63: static lists 515 -> 1304 KB, mesh cache 359 -> 495 KB, `sl_try` site 623 KB -> 3.7 MB,
largest free 2375 -> 4 KB, 0 -> 428 refusals.

**b775 fixes (all off by default):**
- `p4_world_inside_list=2` (f77101c): no body copy. An INSIDE packet is drawn whole from its group's templates (CALLs
  into the packet, learned by world direct); EDGE/CLIP packets whose per-part spheres pass the guard are upgraded to
  INSIDE. World direct keys the mode, so modes relearn separately.
- `p4_list_reserve_kb` (e1fd4ee): one check, `sl_room()`, for every list record (static lists, world-still notes,
  pack keeps, world keeps): a record is refused (counted, drawn the slow way) when it would leave less than N KB of
  arena free. Graceful fallback instead of starving groups.
- Field 20 reload bus error (94f14ae): retail `Cmd_PlaceFieldResource` case 10 read `placementRecord->...` with a NULL
  record (placement id missing from list 14; the PS2 reads address 332, the PSP faults). The census fix logs
  `TRACE place field resource` and leaves the model in place. Not hit on the b775 routes (0 TRACE lines).

**Mode 2 on the all-field pack** (Junes 9/4 stand, off / 2 / off / 2, CPU ms; frame ms all 52.1-52.3):

| arm | CPU | GE wait | static lists | arena used |
|---|---|---|---|---|
| off | 46.8 | 5.1 | 149 KB | 3081 KB |
| 2 | 45.8 | 6.5 | 160 KB | 3269 KB |
| off2 | 47.2 | 4.9 | | |
| 2 | 45.4 | 6.6 | | |

- Mode 2 is active (world keep replays 9728 -> 3791, whole calls 512 -> 714 per window) and memory-safe: after it,
  field 6 1, field 63 1 and field 20 1 had **0 refusals** (largest free 1355 / 2633 / 1737 KB; mode 1: 428 at field 63).
- No frame gain: CPU -1.2 ms moves to GE wait +1.5 ms (whole packets draw every triangle of the group; per-run lists
  skipped the culled runs). Mode 1 (b772: 42.4 ms frame, GE wait 1.3 ms) most likely gains by drawing only its culled-in copies (not measured per triangle). **Stays 0.**
- Not built: mode 1 + `p4_list_reserve_kb` (mode 1's speed while the arena has room); a GE-cheaper whole draw.

**Entry recording** (ship pack, field 20 1 entered from field 6 1, one boot, base / rec / base2; rec =
`p4_sl_guard_still=3 p4_sl_record_budget=2000`). Windows after arrival, "static record time" and its worst frame:

| arm | window 1 | window 2 (entry) | window 3 | steady CPU |
|---|---|---|---|---|
| base | 47 ms, 6.7 ms | 490 ms, **274 ms** | 47 ms, 1.8 ms | 39.5 ms |
| rec | 35 ms, 2.7 ms | 362 ms, **46 ms** | 45 ms, 1.1 ms | 39.0 ms |
| base2 | 46 ms, 7.5 ms | 489 ms, **273 ms** | 46 ms, 1.2 ms | 38.8 ms |

The entry hitch (a 274 ms frame) goes to 46 ms; steady state the same (s774 too). **b776 (efc4694) makes
`p4_sl_guard_still=3` + `p4_sl_record_budget=2000` the default.**

**Field 63, 4-5 FPS after a launcher warp:** CPU-bound (223-279 ms CPU a frame, GE wait 0.05 ms, 0 refusals with mode 0,
2.3 MB free). ~1,100 small atomics a frame go through the RW body (~23k cycles each; top cost VU0 code in effMisc.c)
and 904 render-to-texture passes per 256 frames. The launcher keeps the save's date (3/20 PM), so the scene runs the
effects of that story state; it is not a memory or pool problem. A normal-walk comparison into field 63 at its own
story date has not been made.

### b776: mode 1 + `p4_list_reserve_kb 1024` on the all-field pack (PSP, 2026-12-07, s778m)

Junes 9/4 standing, off / on / off2: frame 35.8 / 34.8 / 35.7 ms, CPU 33.8 / 29.4 / 33.7, GE wait 1.9 / 5.3 / 1.9.
Static lists 149 -> 333 KB, arena used 3.1 -> 3.9 MB. With "on", field 6 1 / 63 1 / 20 1 (12 s each): 0 arena
refusals, reserve refused 0, largest free 1433 / 1433 / 1838 KB. The CPU gain (-4.3 ms) mostly becomes GE wait; the
reserve never had to act on this short route (f774 filled field 63 only after 40 s there). Off by default.

Motion re-check (s777n, s778l): earlier "run" arms after the first in a place were standing (route over; collision
queries 0). b776 moving on the ship pack: Heaven field 28 35.1-35.4 ms, entrance 41.7-42.7 ms (b754 world-still on
the same route: 38.5 / 47.1 ms with hf_w8).
