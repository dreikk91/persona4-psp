# Changelog

## b632 pre-release (2026-12-03)

Everything since the b529 pre-release (b530-b632, sections below). Host validation: [docs/build_validation_b632.md](docs/build_validation_b632.md).

- Speed, real PSP at 333 MHz, profiling builds: tank battle (arena F240) 49.0 ms a frame at b554 -> 34.4 ms at b632 (separate sessions); Junes 38.1 -> 36.8 ms (b586 -> b590) and CPU -0.8 ms (b621). Main steps: world packets kept and checked on the VFPU (b558-b597), the MatFX environment pass on the VFPU and then as a recorded GE list (b593, b616), whole clumps through learned entries (b617-b632), bone blocks (b570).
- Memory: RenderWare's resource arena 3,584 -> 16 KB until first used (b587), memory given back after a pressure load (b572-b583), CPU skinning without its own 192 KB reserve (b565).
- Fixes: issue #28, NPCs left in the A-pose after a long session (b564: skin builds refused with the arena full, lazy bone frames copied by clones); issue #26, downloads failing on certificate checks retry with Windows `curl.exe`; the RenderWare arena's "no memory" fallback (b599); the clump path thrashing when a frame has more atomics than its table (b632).
- Resource packs: `p4static.bin` is now required beside the EBOOT (b530), and the strip, CLUT, static and sprite pack formats changed since b529. **Prepare P4**: in **Build EBOOT only** mode a new box, **Also prepare strips and other resource packs** (on by default), installs those packs without touching audio and video, so a b529 installation can be updated by copying the new `P4` files over it. Off (CLI `--no-packs`): only `EBOOT.PBP`, `p4data.bin` and `p4str.bin`.
- Not yet established: a complete playthrough; the b632 XMB EBOOT made by the utility was not run on a PSP in the release session (profiling builds of b632 were).

## b605-b632 (2026-12-03)

CPU frame work on the PSP, an eDRAM follow-up and a profile-guided build; an independent audit of the code before commit.
Details: [docs/cpu_frame_b616.md](docs/cpu_frame_b616.md), [docs/pgo.md](docs/pgo.md),
[docs/vram_edram.md](docs/vram_edram.md#b605-b627-spans-textures-skin-streams-camera-textures-vram_spanh-all-off).

- **Tank battle 41.4 -> 34.1 ms** (24 -> 29 FPS; b621, same boot, the new switches off against on), on by default:
  `p4_env_list` 3 (b616: MatFX env-mapped rigid atomics from a static list, the env pass as a recorded list with the GE's
  environment mapping: -4.1 ms), `p4_clump_direct` 1 (b617-b621: whole clumps through world_direct's learned entries:
  -1.3 ms), `p4_skin_sane_vfpu` 1 (b619: the bone sanity test on the VFPU: -0.5 ms), `p4_static_slotless` 1 (b619: a list
  refused for uncached meshes is not split at once). Heaven CPU -1.7 ms (held at 30 FPS), Junes CPU -0.8 ms (GE-bound).
  Pictures compared with the animation frozen and the grain phase matched: no difference outside the noise.
- Fix (b621): b617-b619's clump path wrote GE words on skipped ticks.
- Fix (b632): with more clump atomics a frame than its 256 slots (warp-entered field 63: ~970) the clump path evicted every entry and cost 29 ms; it now steps aside for 128 frames when a frame evicts more than 32. Field 63 198.6 / 197.6 ms on / off, tank battle 34.4 / 37.3.
- b593 -> b600 (switches off) +1.3 ms reproduced in fresh boots; most likely code layout ([docs/pgo.md](docs/pgo.md#code-layout-as-a-source-of-build-to-build-differences)).
- `P4_PGO=gen / use` (b606-b628, off unless asked for): rwsky.c built from a PSP execution profile, the hot code grouped by
  the linker script (b627). Tank battle 35.04 -> 33.85 ms, Junes CPU 33.7 -> 32.3 ms. HI16/LO16 pairs kept together and
  checked (`tools/psp_reloc_pairs.py`; b614 hung at boot without it). A release needs its own profile (b629 `--release`).
- eDRAM (all off): `p4_vram_tex` with the copy's address in the texels' head (b618: textures no longer cost 1.4 ms),
  `p4_vram_skin`, `p4_vram_lists`, `p4_vram_rtt` (b625), copies dropped after sleep (b623). PSP b626, Junes: up to -1.1 ms
  frame, -2.7 ms CPU; the GE does not get faster. Kept off.
- `p4_world_learn_out` stays off (tank -0.2 / +0.2 ms).
- Audit fixes (b627): dangling CALLs into a freed eDRAM copy, skin copies kept after their switch, a double group upload,
  env list keys and its biased depth write, list-room checks, the PGO profile copied into the source folder.
- `tools/psp_scene.py` reads the request's arguments back before it pokes the trigger (b613 loaded room 0 for room 4).
- .bss: 512 + 768 + 2048 bytes of diagnostics moved to the heap (b623, b625); 10 + 3.6 KB of world clip scratch (b605, b613).

## b598-b604 (2026-12-02)

eDRAM investigation, guard follow-up, arena and feedback checks on the PSP. Details: [docs/vram_edram.md](docs/vram_edram.md),
[docs/guard_offline.md](docs/guard_offline.md#b598-b600-moving-camera-and-the-b593-difference).

- The console's eDRAM is 4 MB and the upper 2 MB works for vertices, indices, textures and CALLed lists (standalone test). Standalone bus test: 468 ns a CPU cache line with the GE drawing from RAM, 172 ns from eDRAM or GE idle.
- b601 `p4_vram_pool` (experiment, off): static pack groups in the upper eDRAM. Tank battle: no gain outside noise (the GE reads only ~104 KB of static packs a frame there); stall a miss 86 -> 84.5 cycles. Needs `tools/edram/edk.prx` first; standard 2 MB layout otherwise.
- b604 `p4_ge_dump_now` (poke) and `tools/ge_traffic.py`: vertex, index and list bytes a frame by class from a GE dump.
- Fix (b599-b600): the RenderWare arena's "no memory" fallback could never run, because the game's allocator asserts and writes to address 0 when it has no memory. The wrapper checks for room first. PSP (`p4_rw_res_probe`): refused growth, growth 16 -> 3,584 KB and a repeated request all work.
- b598: b561's run classification moved to a cold function; the world packet checks (codes, boxes, written-back vertices) run with a moving camera without a dangerous difference.
- The on-demand feedback copy and full-size camera textures (`p4_feedback_half` 0, `p4_rtt_scale` 1) work in Junes and the tank battle.

## b595-b597 (2026-12-02)

PSP validation of b594's world packet switches ([docs/guard_offline.md](docs/guard_offline.md#b595-b597-psp-validation)).

- b597: `p4_world_codes` and `p4_world_box_vfpu` on by default. Tank battle, b593 against b597 in the same kind of boot, 3 arms each: 44.32 -> 41.98 ms. Within b596: codes -1.87, boxes -1.99, both -3.05 ms. Device checks: 0 differences in codes, boxes and written-back vertices (tank battle and battle 512).
- Kept off, switches kept: `p4_world_gnear` (no effect), `p4_world_wb` (-0.1 ms, within noise).
- b595: `p4_world_clip_stats` shows the cache writeback apart; `p4_world_wb` 2 compares RAM with the cache before the draw words are written, 3 is that check's own negative test.
- Release b597 boots on the PSP and reaches Heaven. The `psp_link.py` build is linked and free of self-calls, not booted: PSPLink's `ldstart` refuses a fixed-address ELF (0x80020148).

## b594 (2026-12-02)

World packet guard work, all switches off until measured on the PSP (the PSPLink link was down); link fix.

- **Fix, `tools/psp_link.py`**: since the b587 wraps it resolved `func_003e22c0` and `func_003e1ff0` to their own `__wrap_` functions (matched by address), so the engine start jumped to itself. It also wrote those aliases into `build/psp/symbols.ld`, which the release build links: a release made after a psp_link run hung too. No such build was shipped or run (b593's builds are right). Wrappers no longer count as the function; debug, release and psp_link ELFs checked by disassembly.
- `p4_world_codes`: a crossing run's outcodes packed by the VFPU into one word a vertex; a triangle outside one plane is skipped also with a corner behind near. Replay of the recorded battle 512 camera (`tools/guard_rules.py`, 600 frames): triangles cut on the CPU 88.2 -> 6.4 a frame, 0 visible triangles skipped, 0 unsafe ones sent to the GE.
- `p4_world_box_vfpu` (run boxes on the VFPU), `p4_world_gnear` (the GE clips near: no effect in that replay), `p4_world_wb` (one cache writeback a packet). Modes 2 of the first two check against the FPU. [docs/guard_offline.md](docs/guard_offline.md#b594-packed-outcodes-vfpu-boxes-near-rule-replay-only-psp-ab-pending)

## b584-b593 (2026-12-01 - 2026-12-02)

Memory audit and its first results ([docs/memory_audit_b585.md](docs/memory_audit_b585.md)); real PSP.

- b587: RenderWare's resource arena 3,584 -> 16 KB (0 entry requests since boot in movie, fields, battle, menu; grows on the first one). The 1 MB RAM copy of the screen is allocated only when `p4_feedback_half` is 0. Heap used at Junes 29.3 -> 24.7 MB.
- b588-b590: `slaudit` census; a newly recorded static list serves the next instances in the same frame, no list per copy. Junes static lists 1,190 -> 301 KB, worst recording frame 276 -> 156 ms. b586 against b590 in one session: Junes 38.1 -> 36.8 ms, tank battle 46.8 -> 46.3 ms.
- b593 `p4_matfx_env_vfpu` 1: the environment-map pass of rigid models on the VFPU. Tank battle 46.3 -> 44.1 ms, picture the same.
- Tested and removed: that pass on the GE (b591): the camera matrix is not a pure rotation, all draws refused, +0.7 ms.
- Corrected: the 1.4-1.8 MB "`_rwSList`" rows of the audit are RtAnim animation keys.

## b572-b583 (2026-11-30 - 2026-12-01)

Memory recovery after a pressure load ([docs/psp_ab_b566_b571.md](docs/psp_ab_b566_b571.md), "Memory recovery").

- b572-b576: mesh-cache trim (`p4_cache_trim`), swizzle / clut32 copy / static-group / far stand-in retries after refusals; per-OT-command profiler rows (`hwotsec`).
- b577-b581: `p4_arena_sites` census; `p4_wd_trim` frees idle world-direct lists (arena flat over battle trips); a world packet wins the pack lookup; `p4_static_split_retry`.
- b582 `p4_anim_tracks_retry`: a refused animation-track build is tried again (it never was while the animation played).
- b583 `p4_pressure_flush`: once memory pressure is over, every cache and the static groups are released once and rebuilt. PSP, Junes released after a pressure load: 51-54 ms -> 40.6-42.2 ms a frame (reload 38.9). The leftover slowdown was GE memory traffic from caches built in their fallback shape (`p4_exp_scissor` 1 removed 9 of its 11.7 ms).

## b570-b571 (2026-11-30)

PSP A/B of b566-b569 (3 interleaved rounds, overlay FPS read during each arm): [docs/psp_ab_b566_b571.md](docs/psp_ab_b566_b571.md).

- `p4_bone_blocks` on (b570): tank battle 44.03 -> 43.64 ms a frame, Heaven field CPU -0.28 ms, profiled F240 battle -0.45 ms, Junes 0; picture the same, ~25 KB less heap.
- Confirmed on the device, kept on: `p4_capsule_arc` (off: +0.22 ms), `p4_capsule_vfpu` (off: +0.31 ms).
- Kept off, switches kept: `p4_capsule_atest` (no gain, +0.03 ms); `p4_capsule_ellipse` (-0.66 ms), `p4_capsule_max` 7/12/16 (-1.77/-1.73/-1.59 ms, 23 -> 24 FPS), `p4_shadow_silhouette` 3 (-0.32 ms, +280 KB): shadow look changes, waiting for the user's review of the mask screenshots.
- b564/b565 on the device: a scene loaded with the arena refusing blocks over 9 KB draws every character posed on the CPU (0 bind-pose, 0 unskinned draws); no lazy frame lost over ~50 scene changes. Open: after the pressure ends, memory is not given back (arena +2 MB, heap -2 MB, mesh cache 1.56 MB) and an unlearned world packet stays on RenderWare's body: 52 ms against 36.5 ms fresh at Junes, a reload does not recover it.
- b571: `hwtask` and `hwot` rows add memory stall, i-cache and d-cache misses (profiling builds). Tank battle: stall 48% of the frame; OT 0x05 (arena buckets) 12.0 ms, 0x109 (party and enemy clumps) 8.6 ms with 11,500 i-misses, 0x1c (draw-state update, shadows) 6.6 ms, linkOt 3.1 ms.

## b569 (2026-11-30)

Experiments, all off by default; PSP A/B in `tools/psp_b569_ab.sh` (timeline first, then interleaved arms against the b568 paths). PPSSPP: pictures and counts only. Details: [docs/dissidia_012_render.md](docs/dissidia_012_render.md), "b569 experiments".

- `p4_bone_blocks`: a skin list keeps one CALLable block per distinct bone; each slot is BONE_MATRIX_NUMBER + BASE + CALL. PPSSPP: bone blocks written per 256 frames 96,512 -> 53,248 (battle), 165,632 -> 68,608 (Heaven); characters unchanged.
- `p4_capsule_ellipse`: capsule-shadow pieces as a prebuilt s16 disc placed by the GE (model matrix per piece) instead of CPU-built fans; ellipses, not capsules.
- `p4_capsule_max` N: a skinned rig's N most important pieces only (footprint, feet favoured); rigs are now stored most important first (the mask is a union: same picture).
- `tools/psp_probe_ab.py` knows the b568-b569 controls (b568's script would have stopped at `p4_capsule_atest`); `tools/psp_b568_ab.sh` replaced by `tools/psp_b569_ab.sh`.

## b568 (2026-11-30)

- Dissidia 012 follow-up ([docs/dissidia_012_render.md](docs/dissidia_012_render.md), "Follow-up"): state categories, bone blocks, world culling, morphing, scheduling, depth-as-CLUT and Dissidia's shadow caster (7 ellipsoid stencil volumes a character) compared with the port. PPSSPP counts only; no PSP this session.
- `p4_capsule_atest` (experiment, off): alpha test on the projected capsule-shadow quad, so empty mask texels are not blended. Same picture in PPSSPP; PSP A/B in `tools/psp_b568_ab.sh` (with a `p4_timeline` arm).
- Census lines: `skin list bone blocks` (bone blocks rewritten by skin-list replays vs distinct bones: about 2:1 in battle and Heaven) and `morph per 256 frames` (atomics whose geometry has several morph targets; every path draws target 0).

## b567 (2026-11-30)

- `p4_capsule_vfpu 1`: a capsule piece's arithmetic in one VFPU block (pose x shear, both endpoints, the scale); rigid pieces too; the sanity test by the bits. PPSSPP: endpoints within 0.00018 world units of the scalar path, every matrix aligned. `p4_shadow_silhouette 3` (experiment, off): a shadow mesh built once per skinned geometry, one weight a vertex, at most 24 bones, drawn rigidly per bone group. Walk timing (world spheres, frustum tests) with `p4_capsule_stats` in profiling builds. PSP A/B of every arm: `tools/psp_shadow_ab.sh`. [docs/draw_state.md](docs/draw_state.md#b566-b567-capsule-arithmetic-the-walk-a-shadow-mesh-ppsspp-checks-psp-ab-pending)

## b566 (2026-11-30)

- Capsule shadows, which parts use the VFPU: none. The compiled capsule code (`capsule_shadow_body`, `capsule_shadow_rigid`, `capsule_render`, `capsule_scale`) has 0 VFPU and ~1,000 scalar FPU instructions: every endpoint transform (pose, model, shear), the scale's square root, the bounds and the fan fill. By b552's PSP breakdown (7 shadows, 356 capsules: pass 2.44 ms = capsule work 0.65, render 1.27 of which fans 0.68, RenderWare walk ~0.52), the fill is the largest part the CPU computes, and its compiled loop runs a dependent `mul/add/c.le.s/bc1t` chain per vertex (the arc test b550 named as its cost).
- `p4_capsule_arc 1`: the fan's arc is found once per capsule (the nearest of the 16 directions by 4 compares, the two boundary directions by the original test) and the rim written without a branch: 19 instructions a vertex, no FPU compare. Every decision is the original's: host test over 10^6 directions and the boundary angles 0 differing; in game (`p4_capsule_arc_check 1`, profiling builds), 5.1 M decisions, 0 differing. PPSSPP shows no time difference either way (its JIT); **PSP A/B pending**, `p4_capsule_arc 0` is the b548 loop. The `capsule counts` line shows `arc`.

## b565 (2026-11-30)

- CPU skinning census (`skin cpu:` line): whole atomics skinned on the CPU, by why the GE path did not take them (GE off, env, more than 256 bones, no cache slot, more than 32 K vertices, no scratch, failed build, radius, guard), and batches of GE-skinned atomics sent to the CPU (guard band, parked bone, all parked). PPSSPP, Margaret dialogue, Margaret battle and the 12-warp field stress run (field 63: 181 models): 0 everywhere. CPU skinning is left only for what the GE cannot do or for failures: a batch crossing the guard band (the CPU cuts it), a batch with some parked or NaN bones (the CPU drops those triangles), a lit skinned atomic with a MatFX env map (the GE env pass needs an unlit stream, b359), and refused cache memory.
- A batch whose every palette bone is parked is skipped instead of skinned on the CPU only to drop every triangle (b529: whole hidden party members, 73-161 bones, every frame). `p4_probe_bind_pose 7` parks every bone: 3,061 and 2,778 batches a window skipped, the characters gone as before. Batches whose original was freed (`p4_skin_drop_original`) were already skipped.
- The CPU path keeps no memory of its own: b564's 192 KB reserve is gone; positions and normals are borrowed from the top of the frame's vertex pool half and given back after the atomic is drawn (arena after the Margaret route: 5,639 KB used, against 5,847 KB in b564). Probe 6 (every GE build refused): every character skinned on the CPU, posed, 0 unskinned draws, pool peak 36,974 of 64,000.
- Not done: a GE fallback built each frame in temporary buffers. A GE skin build costs ~25 ms on average in PPSSPP (31 ms for a 1,200-vertex character, `SKINC`), a CPU skin of a character ~1.8 ms on the PSP (b541): rebuilding it each frame would cost more than the CPU path it replaces.

## b564 (2026-11-30)

- Issue #28 (b529, PSP: an NPC stuck in its A-pose after a long session). A mechanism that draws exactly that, reproduced in PPSSPP: with the cache arena full (b529's log: largest free 9 KB), a new model's GE skin build is refused and its failure cached for as long as the model is drawn; the CPU fallback's 768 KB buffer came from the same arena, was refused too, and the bind-pose vertices were drawn. `p4_probe_bind_pose 6` (arena refuses blocks over 9 KB) put every model loaded after it in an A-pose. Fix: the CPU skin buffer is reserved at boot (8192 vertices, 192 KB of the arena, grown for larger geometry) and a failed GE build is retried every 256 frames. Same probe after the fix: no unskinned draw, the models posed on the CPU, back on the GE once the arena had room. Not yet confirmed as the reporter's cause.
- Lazy bone frames and clones (b473's `p4_frame_lazy`): RenderWare's frame clone (`_rwFrameCloneAndLinkClones`, 0x3E90F0, under `RpClumpClone` and `RwFrameCloneHierarchy`) copies each frame's private flags and modelling matrix, so a clone of an animated model got stale bone frames (for a model nobody had read, its pose at load: the bind pose) and a lazy flag no hierarchy would ever clear. Found by `tools/psp_stress.py` (poisoned frees, 12 field warps): 18 lazy frames lost a window, all of clones ("unknown"), and whole skeletons NaN right after a warp. The clone now writes the source tree's lazy frames first: same stress run, lost 0, cloned frames written 234-324 a window on the fields that clone, no NaN skeleton, no crash.
- Diagnostics, rate-limited: `bind pose:` lines for a drawn skeleton whose bones are all one matrix and for a skinned atomic drawn unskinned; `bones out:` names the model, hierarchy, animation and source (pose, skinToBone or product) of bones past 1e7 (parked by the game) or NaN/Inf, counted apart (`nan/inf`); `lazy frame lost:` names the reader, the root, the frame's flags and the case (root moved, destroyed, unknown; and a recently updated hierarchy holding it). The skin report adds bind-pose draws, unskinned draws and failed / retried GE builds. b529's ~795,000 bones out came in two bursts, both in `dng_afterBattle` / `party_end_gather` (the party hidden into the leader): parked bones, by the context; the next log will tell.
- An empty `NOLAZY` file next to the EBOOT turns off the lazy bone frames (`p4_frame_lazy` 0, as before b473) for a device A/B; checked in PPSSPP: 0 frames deferred. With every lazy read lost on purpose (probe 5) the characters still pose normally: lost lazy frames do not make an A-pose. The hierarchy destroy hook also forgets its `hanim_age` entry. `p4_probe_bind_pose` (profiling builds) 1-6 breaks one thing at a time to check each log; all six checked in PPSSPP.

## b560-b561 (2026-11-30)

- `p4_world_raw_vfpu` on: a crossing world run's position loop on the VFPU (as `guard_vfpu`); check mode: 0 differences in 336,812 vertices. PSP, tank battle: 47.84 -> 47.15 ms a tick. `p4_world_clip_stats` splits the crossing runs (positions 1.65 ms, classification 0.41, CPU cut 1.13 a frame).
- The hitch log is off by default (`p4_hitch_ms` 0; 50 to log): over PSPLink it cost 21.0 -> 15.2 FPS on screen in a battle. Note: `hwperf` counts undrawn frameskip ticks too; compare builds by the FPS overlay. [docs/guard_offline.md](docs/guard_offline.md#b560-b561-crossing-runs-split-vfpu-positions-psp)

## b554-b559 (2026-11-29)

- `p4_world_keep` on (b558): a world packet crossing the guard band records its state and material words once and patches only its per-frame run-list CALLs (three copies). PSP, tank battle (arena F240): 49.00 -> 48.17 ms a frame, picture the same.
- Diagnostics: `sp_why` reason codes in `world direct top` (b554); the four large "fallback" pieces of b553 are the party's skinned bodies. `p4_world_learn_out` (b555, off: no measured case). Measured and removed: group boxes over runs (`p4_world_groups`, b558: no gain). The capsule shadows are the only character shadows in battle and are visible (b557 screenshots). [docs/guard_offline.md](docs/guard_offline.md#b554-b559-renderware-fallbacks-recorded-crossing-packets-group-boxes-psp), [docs/draw_state.md](docs/draw_state.md#b557-is-the-capsule-shadow-pass-the-only-character-shadow-in-battle)

## Pack pipeline (2026-11-29)

- `tools/psp_static_pack.py` builds the battle arenas F222 and F240-F247 as world packets (runs of 8) by default (`BATTLE_WORLD`; `--world-path` replaces the list, `--no-battle-world` drops it). The default build is byte-identical to the `f2w8.bin` test pack the PSP ran from b538 to b557 (104,343,568 bytes, 18,772 entries).

## b553 (2026-11-29)

- `p4_world_prof` (diagnostic, default 0): a world packet's per-frame phases on the direct path, and why geometry takes RenderWare's body (`world direct top ... pack N`). PSP, tank battle with runs of 8: run lists 4.1-5.8 ms a frame (crossing runs ~65%), state and per-mesh words ~1.3 ms rebuilt every frame, RenderWare body 3.5 ms for arena pieces the direct path never learns. [docs/guard_offline.md](docs/guard_offline.md#b553-what-a-world-packet-costs-per-frame-psp-before-changing-it)
- `tools/psp_static_pack.py --run` defaults to 8 triangles a world batch (b538's best: 48.6 ms against 53.8 for 16 and 59.8 for 32).

## b547-b552 (2026-11-29)

- Capsule shadows (PSP, Heaven battles): rigid-piece bounds in a 256-entry hashed table (`p4_capsule_rigid_cache`, b551). The old 32-entry cache thrashed with more rigid pieces than that (tank Shadow: 73 a frame) and rebuilt every bound over all its vertices every frame: 51.0 -> 49.4 ms a frame. Mask fans without vertex colour, 12-byte float vertices (`p4_capsule_vfmt 1`, b548): -0.55 ms with 7 shadows. One vertex block and a PRIM a capsule (`p4_capsule_batch`, b547): within noise, kept. Same masks (frozen-animation screenshots). Measured and removed: premultiplied model x shear, s16 3D-mode vertices, prepared fans by GE morphing (no gain). [docs/draw_state.md](docs/draw_state.md#b547-b552-capsule-shadow-pass-made-cheaper-psp-measurements)
- `p4_capsule_stats` prints its counts on a second line (the first was cut off), with rigid bounds rebuilt and the fan fill time.

## b539-b542 (2026-11-28)

- `p4_matfx_env_ge` on by default (b542): env-mapped skinned characters stay GE-skinned with the env pass on the GE instead of being skinned on the CPU. PSP, a Heaven battle with three angel Shadows: 94-99 -> 66 ms a frame (CPU skinning 12 calls / 5.5 ms -> 0); picture judged the same. Skin cache files are rebuilt once (skin.h changed).
- Field collision: the b467/b472 grid subset is off by default (`p4_col_grid 0`, b541). On Heaven's 9th floor it missed floor and wall triangles RW found (the party rose into the air and walked out of the map); the atomic box skip stays (check mode: 0 diffs). b540: morphing geometry goes to RW whole. b539: check mode logs subset mismatches.

## b538 (2026-11-27)

- Prepared world packets v3 for guarded static geometry (P4ST_WORLD: flat 16-bit vertices, original order in runs of N triangles, inside runs as merged PRIM ranges, crossing runs cut in place) and `WD_PACK` in the field passes (no RenderWare body; `p4_world_pack`). `tools/psp_static_pack.py --world-path PATH --run N`. Test packs with only `F222_001.P01` in world form; the default pack is unchanged. PSP, encounter 512: 73.2 -> 48.6 ms a frame with runs of 8 (16: 53.8, 32: 59.8). [docs/guard_offline.md](docs/guard_offline.md#b538-prepared-world-packets-for-encounter-512-psp-results)

## b536-b537 (2026-11-27)

- `p4_camlog N` (diagnostic, port/camlog.h): N frames of the camera and the static atomics seen into camlog.bin; `tools/guard_offline.py` replays it against the ISO's geometry and compares batching schemes for CPU clipping. Battle 512 (Shadow Yosuke): ~35.6 ms a frame is RenderWare's body for ~70-80 guarded atomics (~220 us fixed each); only ~6 triangles a frame need cutting; the reVC-style grid cuts tested triangles 575 -> 414. [docs/guard_offline.md](docs/guard_offline.md), [docs/revc_reference.md](docs/revc_reference.md).
- Disk thread priority 0x28 -> 0x1a (b537): in a CPU-bound battle the b535 thread never ran (two jobs waited for minutes).

## b535 (2026-11-27)

- Crash fix: pressing R in a battle (b534 on a PSP: exception 5 in `btlUiSetOrigin` from `btlSelectionDrawTargetFrame`, badvaddr 0x4229dd83). `btlUnitGetAttachedSphereCenter` writes three floats into a two-float stack array; the third overwrote the saved UI work pointer. Census fix: the array holds four floats (tools/psp_census.py FIXES).
- Disk thread (`port/disk_jobs.h`, `p4_disk_jobs`): static pack group reads and skin cache writes run on a low-priority thread instead of the drawing thread. b534 on a PSP: one 8 KB group read took 861 ms in a cutscene, 10 skin cache writes 1.09 s in a battle's first frame. b535: group reads 20-200 ms on the disk thread, none in the frame (the geometry draws the plain way until its group is in).
- Skin weight groups that keep vertex colours store them as 16-bit (5650, or 4444 with alpha) instead of 8888; the other groups already had none. Skin cache files version 2 (the old ones are rebuilt once).

## b533-b534 (2026-11-27)

- Static pack P4ST v3: local entries without index buffers and with 5650 colour (the static lists' b393/b411 form). On a PSP the v2 entries' index buffers cost Heaven ~10 ms of GE time a frame (50 ms frames); v3: GE 24.5 ms a frame as with the pack off, 33.6 ms frames, picture the same. `p4_static_pack` on by default again (b534, PSP boot: 33.8 ms frames, GE 24.3 ms). A v2 `p4static.bin` is refused (run Prepare P4 again); without a v3 pack the PSP makes v3 entries itself. [docs/static_pack_ge.md](docs/static_pack_ge.md)
- `tools/test_static_pack.py` builds its native checks with MSVC when there is no gcc.

## b532 (2026-11-27)

- `p4_static_pack` off by default again. Real PSP, Heaven (hitch log off): pack on 50 ms frames (GE 36.7 ms a frame), off 33.6 ms = 30 FPS (GE 24.4 ms); b481-b529 were at 30 FPS. Not vertex work (16x16 scissor: GE +0.3 ms) and not a change of geometry, material state, mip levels, culling or overdraw (GE dumps of the same view compared); the pack's draws keep index buffers and 8888 colours, which the static lists drop (b393 `p4_static_flat`, b411 `p4_static_colour16`). The implementation and b531's recorded pack lists stay. [docs/static_pack_ge.md](docs/static_pack_ge.md)
- `p4_exp_scissor` 2..99: a centred box of that percentage of the width and height (1 stays the 16x16 corner), for GE time against fill.
- `tools/ge_dump_compare.py`: two GE dumps side by side (draws, vertices, triangles, state per draw, texture formats and levels, coverage and depth estimate, by state group and by texture). `tools/psp_static_pack.py --flat`: no index buffers. `psp_probe_ab.py`: `p4_hitch_ms` as a control (the hitch log costs ~10 ms of CPU a frame over PSPLink; benchmarks run with 0).

## b531 (2026-11-27)

- Pack geometry drawn as recorded lists: since b530 every atomic drawn from `p4static.bin` took RenderWare's body and the per-mesh path every frame (the field's direct path never learned it; PPSSPP margaret route: ~52 bodies a frame at the end of Heaven). A whole pack draw is now recorded once (state + the packet's template CALLs, no matrices or addresses) and replayed as one CALL; the field passes keep it as a direct entry and defer its emission. PPSSPP: Heaven end 768/768 pack hits as one CALL, bodies 7686 -> 2048 per 256 frames; battle 1280/1280. A second draw of the same atomic in a state the pack refuses (battle, every frame) no longer drops the pack binding. Not yet run on a PSP. Plan and audit: [docs/render_pipeline.md](docs/render_pipeline.md).

## b530 (2026-11-27)

- `p4_clut_pack` on by default: the 32-bit texture copies come from `p4clut.bin` (built by the preparation utility from the player's ISO; it covers all 34 32-bit textures of the game) instead of a median cut at the first bind (Heaven cloud plane: 162 ms each field load, PPSSPP). No pack: built on the PSP as before. Margaret route (PPSSPP): `clut pack hit 256x256`, `clut32 made 0`, picture correct.
- The skin disk key hashes only whether a material's alpha is 255 (all the build reads), not the whole colour: a model being faded in got a new build and a new file in `skin/` at every field load. Stress run (PPSSPP, 9 warps): after the first pass every skin read from disk, none built.
- `p4_static_pack` on by default with `p4static.bin` v2: static geometry grouped by disc file and read in one go when the game opens that file (ADXF_Open), instead of one stick read per geometry at its first draw (PPSSPP stress run, field 63: a 6.6 s first frame). Groups live in the arena while drawn, go before a movie and, least recently drawn first, when the arena is short. Pack drawn geometry drops its recorded static list. No mesh simplification any more (`--error 0`). Stress run: arena peak 8121 -> 7113 KB, 164 -> 0 refusals, hitches 71 -> 61. p4static.bin is a required build artifact. Without it (only the EBOOT copied, or a b451 pack) the PSP makes the same entries itself on the first visit of each place, at most 3 ms of CPU a frame (`p4_static_build_us`), and saves them in `static/` at the next loading point for later visits (PPSSPP stress run without the pack: hitches 60, 7.8 s, as with it). [offline_caches.md](docs/offline_caches.md#static-geometry-pack-b530)

## b529 pre-release (2026-11-27)

The issue #24 crash fix, a stale-pointer audit and fewer runtime paths (b525-b528: no new optimisation). Checked in PPSSPP only (battle_b177 and margaret routes against b524, the field-reload stress run); not yet run on a PSP. Host validation: [docs/build_validation_b529.md](docs/build_validation_b529.md).

- b525: failed experiments removed with their code: `p4_ge_split*`, `p4_static_chunk`, `p4_static_gate`, `p4_guard_snap`, `p4_strip_prims`, `p4_state_call`, `p4_chain_strips`, `p4_compact_immediate`, `p4_eff_rotate`, the distance skin LOD `p4_skin_lod_*`/`p4_skin_far_*`.
- b526: correctness fixes always on: `p4_hanim_nan_fix`, `p4_hanim_key_span`, `p4_look_fix`, `p4_skin_finite`, `p4_skin_free_wait`, `p4_2d_nan_drop`.
- b527: proven paths without their off switch: `p4_ge_raw`, `p4_ge_compile`, `p4_skin_strip`, `p4_strip_pack`, `p4_world_direct`, `p4_col_cull`, `p4_frame_lazy`, `p4_skin_guard_box`, `p4_swizzle_textures`, `p4_mipmaps`; the unreachable s16 static-list position packing removed.
- b528: `p4_ge_static_clip`, `p4_sl_trust`, `p4_mesh_strip_pack`, `p4_video_keep` removed.
- b529 (issue #24): a destroyed bone hierarchy is dropped from the lazy-frame table; a new model at a freed root address matched the dead entry and read freed memory (bus error in `flz_find` after a dungeon floor reload, PSP-3000).
- b529 audit of port tables that keep game pointers: a destroyed hierarchy's anim state and a destroyed interpolator no longer match a new object at the same address; a world-direct entry is used only while its bucket node still holds the same atomic, frame and geometry (`stale` in the world direct log line). Mesh, skin, static-list, key-map, render-target and cloud caches were checked: they compare pointers or own their copies.
- b529 profiling build: `p4_poison_check 1` fills every freed heap block with `0xFFEEFEEF`; `tools/psp_stress.py` turns it on and warps between three fields in PPSSPP. With the #24 fix taken out it faulted in `p4_hanim_update` at the first warp; with it, 9 warps clean.
- [docs/runtime_controls.md](docs/runtime_controls.md) is generated from the source by `tools/p4_controls.py`; the b366 list and older validation records moved to [docs/archive](docs/archive/README.md). [AGENTS.md](AGENTS.md) holds the working rules.

## b495 pre-release (2026-11-25)

Fixes on top of b494. Not yet run on a PSP in this release session.

- When the game archives are missing (an "EBOOT only" preparation), the EBOOT now says which files are missing and how to prepare them, then exits, instead of failing later (issue #20).
- From the persona4-portable fork: the disc archive parts are opened on first read, a truncated or malformed `p4files.idx` is refused, and a frame with nothing drawn no longer shows a stale buffer, and a log line cut at the buffer size still ends with a newline.
- The EBOOT has its own XMB icon and background (ICON0, PIC1).
- Utility: the preparation uses up to 16 workers (the CPU count) instead of 4.

- Crash catcher (issue #21: hard power-offs with nothing in the log). On a CFW with KUBridge (ARK, PRO, ME) the EBOOT writes a small kernel module, `p4crash.prx`, next to itself and loads it; it registers the default exception handler. A crash in the game then writes `p4crash.txt` in the game folder (thread, exception, EPC and `ra` as `p4+offset`, BadVAddr, all registers, the code addresses on the stack, and the last 16 KB of the log including the lines the writer had not saved yet) and returns to the XMB instead of hanging and powering off. The log says `crash catcher: ... handler 00000000 (on)` when it is active. An empty `CRASHTEST` file next to the EBOOT crashes on purpose at boot to check it. PPSSPP: the module loads, the handler is not available there (`(off)`), the game runs as before. Not yet run on a PSP.
- Dialogue portraits no longer hitch when they appear (issue #22). Since b491 every big 8-bit 2D image is resampled once to the PSP's size, and that ran all at once at the first draw: ~0.13-0.3 s of CPU per portrait (PPSSPP clock). It now runs ~2 ms a frame (`p4_swz_step_us`), the original image drawn until the copy is done (~50 frames); one-index windows are copied without filtering (68% of a portrait), and the nearest-colour search looks only at the 4x4 source texels around each output texel instead of all 256 palette entries. PPSSPP, Margaret route: portrait picture unchanged, 126 ms over ~53 frames instead of one stall. Not yet run on a PSP.

## b494 pre-release (2026-11-24)

Fixes on top of b493. Not yet run on a PSP in this release session.

- FPU traps are now off on every game thread, not only the PSP main thread (FCR31 is per thread). With traps on, a NaN compare on a game thread powered the PSP off with no error: the likely cause of issue #19 (hard crash during Chie's dialogue at the Junes food court, PSP-3000). PPSSPP does not emulate FPU traps, so this needs a PSP to confirm.

- Texels and palettes of destroyed rasters, and dropped 2D/CLUT8 copies, are freed only after the GE finishes the list that may still read them. With double-buffered lists, freeing at once let the memory be reused under the GE (possible one-frame texture garbage). Found by the persona4-portable fork's QA (raster/CLUT lifetime). PPSSPP: title, load screen and a field load run clean; battle and PSP not checked yet.
- Utility: the VAG audio encoder now lives in `helpers/p4meshopt.dll`; the separate `audio_vag_encoder.exe` (flagged by some antivirus software) is gone. Its output is byte-identical, so converted audio caches stay valid.

## b493 pre-release (2026-11-23)

Port and utility changes since b450. "PSP" figures come from profiling builds at 333 MHz on the named scene; the b493 XMB executable produced by the utility has not itself been run on a PSP in this release session.

### Changes retained (on by default unless noted)

| Builds | Change | Evidence / result |
|---|---|---|
| b451 | Offline static geometry pack (`p4static.bin`): integer s8/s16 vertices, meshoptimizer simplification and strips, conservative bounds, relocatable GE templates | The utility generates and installs the pack (about 54 MB on the memory card). Runtime consumer **off** (`p4_static_pack=0`) pending PSP validation. Details: [offline static geometry](docs/offline_static_b451.md). |
| b453-b461 | Field passes draw prepared-list atomics from flat arrays instead of walking RenderWare (`p4_world_direct`) | PSP: Heaven 41.0 -> 37.9 ms CPU, Junes West Entrance 52.8 -> 44.4 ms; RW callbacks 210 -> 47 a frame; pictures unchanged, check mode 0 list diffs. |
| b462-b463 | Gated lists in the direct path (`p4_static_gate`, **off**); mid-game route replay for testing | Clouds gain little: their chunks all cross the guard band. |
| b464-b472 | Field collision skips atomics a query cannot reach and limits big geometries to the triangles a world grid allows (`p4_col_cull`) | Heaven bridge run: collision 4.0 -> 0.7 M cycles a frame, CPU 62 -> 53 ms; check mode 0 diffs. |
| b473 | Bone frames written only when read (`p4_frame_lazy`) | Heaven standing: -0.6 ms CPU; dialogue -1.5..1.7 ms; no lost frames. |
| b481 | Direct field entries queued and emitted together in retail order (`p4_world_defer`) | Heaven: instruction misses 38.2k -> 36.6k a frame, about -0.4 ms CPU; picture unchanged. |
| b482-b493 | Title screen and 2D: swizzled copies of indexed 2D textures the game writes itself (`p4_swz_copy`); layers of 256x256 and larger prescaled to the PSP size with Lanczos-2, smaller images kept at level 0 | Title (PRESS ANY BUTTON): 10 FPS -> ~30 FPS (GE wait 55-60 -> ~6 ms, b490 measurement). Battle HP gauges and text kept sharp. |
| b485 | Movie and audio restart run in watched threads; 4 s without progress skips the movie instead of freezing | Mitigates Media Engine RPC hangs ([notes](docs/audio_video_hang.md)); title attract loop of 7 movies without a stall. Not proof that every hang is gone. |

### Fixes

- b486, b489: battle HP gauges read empty: textures the game locks keep their original, and small 2D copies have no mip levels.
- b488: freeze after a battle or a field change (bus error in the world-direct report reading freed geometries).
- b491-b492: blurred menu and save-screen text from prescaling small 8-bit images.

### Experiments left off

- b480 native effect rotation helpers (`p4_eff_rotate`): exact over ~38k calls, no gain.
- b474-b479 profiling found Heaven's orbit particle emitter costs ~0.65 M cycles a frame; not yet optimised.

### Validation and limitations

See [b493 validation](docs/build_validation_b493.md). Title-screen and battle-gauge pictures with the final b493 copies, movie hangs, heap fragmentation after scene changes and slower heavy scenes still need PSP checks. No complete playthrough or stable whole-game 30 FPS is claimed.

## b450 pre-release (2026-11-21)

Source-build utility and port changes since b388. Hardware results below come from the named diagnostic builds at 333 MHz; the b450 XMB executable needs its own gameplay validation. A smaller buffer or faster CPU section does not imply an FPS gain.

### Changes retained

| Builds | Change | Evidence / result |
|---|---|---|
| b389 | Whole-block texture swizzling, one flush per mip chain, allocation rollback | Adapted from MeMeNT0xMoRii/persona4-portable; avoids partial raster allocation on failure. |
| b390-b411 | Weight-group skin batches, flat vertex streams, compact vertex colours; static lists in render targets | Current rendering paths; scene coverage and benefit vary. No release-wide FPS claim. |
| b405 | PSP Go launch/storage handling; Rush/Stop bar placement | Fork adaptations retain attribution in source. |
| b424-b427 | MPEG firmware library allocated below 0x0A000000; source release linker fixed | Address-placement mitigation; movie hangs recurred in b433, so this is not a confirmed general fix. |
| b436-b445 | GE-native static lists: compact s16/s8 positions, strips, bounding boxes and uniform-colour handling | Heaven PSP: list data 2.65 -> 1.62 MB, picture unchanged; CPU unchanged. Enabled. |
| b439 | Static list keys use only the generations of rasters actually bound | Stops unrelated font texture updates from rebuilding room lists; prior dialogue rebuild spikes reached 445 ms. |
| b446 | Atomic rendering hot code grouped together | PSP: atomic instruction misses 17.6k -> 15.6k, about 0.4 ms saved in that section; total frame misses unchanged. |
| b448-b449 | 2D state cache enabled, texture-only path and miss diagnostics | Heaven result within noise; dialogue coverage still needs measurement. |
| b450 | Optional direct sprite/glyph state and GE strip path | Default off (`p4_ui_native=0`); requires PSP image/time A/B. |

### Short PSP FPS results

Recorded hardware comparison from the b390-b400 optimization session (333 MHz, profiler off); this is historical evidence, not a fresh b388-to-b450 A/B.

| Scene | Before | After (b400) |
|---|---:|---:|
| Entrance | ~15 FPS | ~23 FPS |
| Junes West Entrance | ~15 FPS | ~23 FPS |
| Heaven, 10th Paradise | ~15 FPS | Not confirmed |

The earlier Paradise 30 FPS report was withdrawn after the test scene was identified as Junes.

### Experiments that did not justify enabling

- Guard disabled: about 42 versus 51 ms CPU while running in Heaven, but cloud smearing and battle floor holes. Kept enabled.
- Long-edge subdivision: clouds improved in one route, but battle geometry grew from 8.4k to 164k triangles, reached 7.5 FPS and exhausted the list/heap budget. Experimental splitting remains off.
- Static chunks, gate lists and guard snapping: no useful measured gain on the tested route; off.
- Constant-pose animation shortcut: no gain in field 63, slower; removed.
- Offline static strips and CLUT packs: very little coverage in Heaven (22 static hits, one texture), no measured frame gain. Their consumers remain off.

### Preparation utility

- Accept the original USA ELF and the tested USA UNDUB ELF by full SHA-1. Unknown executable modifications remain rejected. The selected disc supplies its own voice/movie/container data; installations from different ISOs must use separate output folders.
- Generate both skin and static mesh strips (`p4strips.bin`) and offline texture palettes/indices (`p4clut.bin`) from that ISO. Include the converter sources, frozen Pillow runtime and license, verify both pack hashes, and install them alongside EBOOT in both build-only and full preparation.
- Compact static GE command lists still compile at runtime. The standalone LOD producer has no runtime consumer in b450 and is not part of automatic preparation.
- Source snapshot and utility omit external checkouts, other-game decompilation sources/research notes, game assets and generated executables. Retain fork credits in README, notices and source.

### Validation and limitations

See [b450 validation](docs/archive/build_validation_b450.md) for the actual frozen-package checks. Selected older hardware measurements are in [the b366 audit](docs/hardware_b366.md). Movie hangs, heap fragmentation after scene changes, fusion glow flicker and slower heavy scenes remain open. No complete playthrough or stable whole-game 30 FPS is claimed.

## Earlier b354-b388 release

Builds b354-b388 (branch `perf/offline-mesh`, merged into `main` on 2026-11-18), published as the b388 pre-release.
Each entry lists what was tried and what it gave. "PSP" means a real PSP at 333 MHz
with the profiler off. "PPSSPP" figures are emulated cycles: they show where the work is,
not how long it takes on a device. The test scene is the Margaret dialogue
(b360-b366 PSP: CPU about 48 ms, about 67 ms a frame, 14.8 FPS) unless another scene is named.

## Kept on

| Build | What was tried | Result |
|---|---|---|
| b365-b366 | GE words (state, texture binds, matrices, light, blend, stencil, fog, draws) written directly instead of through libpspgu (`p4_ge_raw`) | PSP: off costs about 4 ms CPU and 75.7-77.7 ms a frame. **On.** |
| b383 | RenderWare cull mode for lit untextured meshes without prelight (`p4_cull_back 3`) | The limousine's blue floor patch is gone on the PSP. Culling every 3D mesh (1/2) cut holes in curtains and walls. **3 on.** |
| b385 | Skin guard: a bone whose sphere leaves the guard band is tested again with the box around its vertices (`p4_skin_guard_box`) | Velvet Room, Satan after a fusion, PSP: 41.6 ms CPU / 24.0 FPS -> 30.8 ms / 29.7 FPS, 0 fallbacks. **On.** |
| b386 | Back-face culling for every Im3D draw with cull mode 2 (`p4_im3d_cull`) | Fusion cards show their faces on the PSP. **On.** |
| b377, b388 | CLUT8 copies of 32-bit textures (`p4_clut32`) | Cloud plane as CLUT8: GE after the CPU 26.1 -> 21.1 ms, same picture (b371). b388 extends it to every 32-bit texture (min size 0) with a hashed slot table (256 slots, 8 probes). The copy costs about 0.34 s per 256x256 at first bind: to move offline. **On.** |
| b388 | Guard cut skipped for geometry whose triangles are short relative to their depth (`p4_guard_big 1.0`) | PSP b366: 256 uncut, 0 cut, no frame change in the dialogue. Default on since b388; check near the camera in other scenes. |
| b388 | Characters skip the bone-sphere guard test (`p4_skin_guard 0`) | PPSSPP: sguard 241k -> 185k cycles a frame. Default 0 since b388; may leave small holes when the camera is inside a character. |
| b366 audit | Triangle strips for skin batches and strips packed on the PC (`p4_skin_strip`, `p4_strip_pack`) | PSP: strips off 83.4 ms a frame (12.0 FPS), pack off 78.4 ms (12.75 FPS), against about 67.6 ms. **Both stay on.** |
| b366 audit | Model preparation skipped in skipped ticks (`p4_skip_model_lite`), bone skipping in skipped ticks (`p4_frameskip_bones`) | Off costs about 3.7 ms and about 4 ms CPU. All animation shortcuts off together: 61.6 ms CPU / 78.1 ms a frame. **On.** |

## Measured and left off

| Build | What was tried | Result |
|---|---|---|
| b364 | Double-buffered command lists: the GE runs list N whole while the CPU writes N+1 (`p4_list_double`) | PSP: 47.9 ms CPU / 67.3 ms a frame, inside the baseline range. **Off.** |
| b358 | RenderWare frame sync keeps the bone LTMs the pose just wrote (`p4_sync_skip_fresh`) | PPSSPP check: 0 differences, about 430-670 multiplies a frame saved. PSP: -0.6 ms CPU, no frame gain. **Off.** |
| b360-b361 | Bone frames written only when read (`p4_frame_lazy`) | PPSSPP: kmat 217k -> 148k cycles, same picture. PSP: -1.5 to -1.7 ms CPU, no frame gain. **Off.** |
| b359 | MatFX env pass on the GE for GE-skinned characters (`p4_matfx_env_ge`) | Not exercised: the tested scenes have no skinned env-mapped atomics. **Off.** |
| b377-b378 | The port's caches in their own 12 MB arena (`p4_arena_kb`) | PSP, field 20: the arena filled up (largest free block 4 KB, about 7400 refused allocations a window), static lists re-recorded every frame, 106 ms a frame. **Off** until every cache has a budget that fits. |
| b379-b384 | A frame the game does not clear starts from the frame shown before it (`p4_keep_previous`) | Fixed the fusion-glow flicker on the PSP, but the GE cost in Heaven and field 20 (90-109 of 128 frames) was not measured. **Off again** (b384); the flicker is open. |
| b366 audit | Lazy interpolation, far animation, held AddAnimTime, native AddAnimTime alone | About 1 ms CPU or less each, no clear frame gain. Lazy and far stay on as before. |

## Diagnostics added

| Build | Tool | What it showed |
|---|---|---|
| b354-b355 | Timing of static-list recording; draws without a list counted by cause; histogram of guard-cut triangles | The ceiling of an offline (PC-built) static pack, and why lists are refused. |
| b356 | Profiler sections on the system clock without the thread profiler (`p4_prof_clock`) | Where the work is in PPSSPP. |
| b358 | Bone frame census (`p4_frame_census`) | About 640 bone frames written a tick, about 35 read. |
| b362 | Probe bits 128/256: hide only characters or only scenery | PSP GE alone about 26 ms: 8 characters 10.6 ms, 2D 8.4 ms, translucent cloud and floor planes and 84 flowers make most of the rest. |
| b363 | Per-frame CPU/GE timeline (`p4_timeline`) | CPU 47.8 ms and GE alone 26 ms, yet 67 ms a frame: they do not overlap. See [docs/ge_frame.md](docs/ge_frame.md). |
| b377 | Heap map (`p4_heapmap`), 2D texture census | The bus error after battles: a 2 MB request with 18 MB free in pieces, largest 1.4 MB. |
| b387 | Guard cut census per geometry (`p4_guard_census`), camera near/far in the log | Battle 512 cuts 1400-7300 triangles a window from two geometries (long edges about 6700 and 1100); Junes 0. Input for offline tessellation. |
| b388 | `p4_guard_tiny`: skip the cut for tiny geometry at any depth | Off; pick the length from the b387 histogram. |

## Preparation utility

- Build-cache paths stay under 250 characters: the job folder is named by 16 hex characters instead of 64,
  and the build stops early with a clear message when the longest workspace path plus 24 characters for
  compiler include joins would pass 250 (a deep custom cache folder). The freeze step reports its longest
  temporary path through the same check.
- The utility builds the character strip pack (`p4strips.bin`) from the player's ISO and installs it next to the
  EBOOT. Earlier packages never made it, so their EBOOT built strips on the PSP: 78.4 ms a frame against 67.6 ms
  with the pack (b366 audit). The frozen executable's process pool hung until `freeze_support` was called and the
  task function was passed by module name.
- `pack-pbp` takes ICON0/PIC1 from a local, git-ignored `build/icons/` when present. No artwork is
  shipped; packaged builds without icons stay byte-identical to the reference.

## Documentation

- [docs/hardware_b366.md](docs/hardware_b366.md): the b366 PSP audit (34 arms, 13,056 frames).
- [docs/cpu_live_b366.md](docs/cpu_live_b366.md): live CPU capture.
- [docs/animation_psp.md](docs/animation_psp.md): P4 animation costs and pose-path measurements.
- [docs/archive/runtime_controls_b366.md](docs/archive/runtime_controls_b366.md): all 230 runtime switches (translated to English).
- [docs/ge_frame.md](docs/ge_frame.md), [docs/visual_issues.md](docs/visual_issues.md): GE frame and fixed visual issues.
