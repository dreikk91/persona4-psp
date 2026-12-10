# GE execution time: `p4_ge_prof` (b711)

Branch `perf-alpha-pack`. Code: [port/ge_prof.h](../port/ge_prof.h), [port/ge_prof_body.h](../port/ge_prof_body.h).

## Why a new instrument

- `hwperf ge_wait_us` is the **CPU's** wait at the present. When the CPU is the slower side it is near zero even if the
  GE is busy for most of the frame: a small GE wait never means an idle GE.
- `p4_exp_ge_time` (b80-b482) times pieces serially. It drains the GE before and after each `atomic_draw` and needs
  `p4_pipeline 0`. It never sees prepared lists hit through `sl_try`/`sl_memo_try`, world direct, clump direct or the
  static pack, so it returned zeros in the food court event (b705). It is kept as it was.

## How it measures

With the default pipeline (`p4_pipeline 1`, `p4_list_double 1`), the present first waits until list N-1 has been
shown, then opens the gate for list N, moving the stall address to its end. **At that moment the GE is idle, and list N
is complete.** From that release until the GE reaches N's last word, everything the GE does is list N's work: its own
words and every list it CALLs (static lists, world/clump direct entries, static pack, skin lists, env lists).

- The release time is taken on the CPU right before `gate_poll` at the present.
- N's last word is a `SIGNAL` (0x0E, mode 2 = the GE goes on after the handler) plus `END`, the two words
  `sceGuSignal` writes. The instrument writes them itself, because `sceGuSignal` moves the stall address, which would
  open the gate early. `on_ge_signal` (registered with `sceGuSetCallback(GU_CALLBACK_SIGNAL)`) takes the time. No other
  code writes SIGNAL.
- The CPU's own work on list N+1 runs from N's release to the start of its wait at the next present. GE busy time is
  split into the part that overlapped that CPU work and the part during which the CPU was waiting.

| Mode | Cost | What it adds |
|---|---|---|
| `p4_ge_prof 0` | nothing (default) | |
| `p4_ge_prof 1` | one interrupt and two list words a frame | frame totals |
| `p4_ge_prof 2` | one interrupt per change of work kind (PPSSPP: ~45 a frame in Heaven's field) | GE time by kind |

Mode 2 places a SIGNAL wherever the kind of work changes. Kinds come from the profiler sections that already bracket
these paths (profiling builds), plus the clump callback (all builds):

| Kind | Source |
|---|---|
| `list` | `asl`, `afp`, `aib`: one atomic's prepared list (static list, flat pack, instance batch) |
| `world` | `wpass`: the field's world-direct pass (learned CALLs, static pack entries, RW body fallbacks inside it) |
| `clump` | `K_Clump_RenderAtomicIfVisibleCb`: clump direct |
| `skin` | `geskin`: hardware-skinned characters |
| `env` | `envp`: MatFX environment pass |
| `2d` | `2d`: UI, 2D, clouds |
| `ptank` | `ptank`: particles |
| `imm` | everything else: RW's body, immediate 3D, effects, clears |

The innermost kind wins. Consecutive pieces of the same kind share one signal. A signal written when a kind ends is
**taken back** (the list pointer rewinds two words) if nothing follows it before the next change. No signal is
written while a list is being recorded (`sl_recording`, `sk_recording`) or inside an object
(`gu_object_stack_depth` above the gate's 1), so a recorded list never contains one. The clump path's "nothing written
since" marker (`cd_at`) is moved past a signal, because a signal changes no GE state. `mesh.h`'s replay is left alone
(its copy would include the signal), so mode 2 can cost a missed replay: **read CPU numbers and GE totals from mode 1,
and the split from mode 2.**

Mode 2 needs the default gated pipeline. Otherwise it acts as mode 1, and with `p4_list_double 0` nothing is measured
(the list is streamed while it is written, so a release-to-end span would include waits for the CPU).

## Log lines (every 128 measured frames)

    ge prof 1: frames 128 lost 0; us a frame: period P, GE busy B (sd, max) = with the CPU working O + CPU waiting W; GE idle I; CPU work C
    ge prof split us a frame: imm .. list .. world .. clump .. skin .. env .. 2d .. ptank ..; signals S a frame, taken back T, skipped (recording) K

- `period`: release to release.
- `GE busy`: release to the list's last word. Pure GE execution, including the GE's share of bus contention with the CPU.
- `with the CPU working`: overlap with the CPU building the next list. `CPU waiting`: the GE-bound part.
- `GE idle` = period - busy. `CPU work`: release to the next present's wait.
- `lost`: a frame whose end signal had not arrived when the next present ran. It should stay 0. A watchdog break in
  the present's wait would cause it.

## Validated

- PPSSPP (b711, software GE, Heaven's field): 128 of 128 frames measured, 0 lost; the split sums to the busy total
  (10,958 vs 10,961 us); 45 signals a frame, 206 taken back. PPSSPP's GE timing is not the PSP's: only the mechanism is
  shown there.
- Warp stress with mode 2 on in PPSSPP (field 63, Junes, event 164, Heaven's field, freed blocks poisoned): see
  [sphere_repair.md](sphere_repair.md#b711-root-cause-at-the-source-false-positives-lifetime-ge-time).
- PSP (333 MHz, b711 defaults; GE busy from mode 1, the split from mode 2, ms a frame):

| Scene | Frame | CPU | GE busy (sd) | GE idle | world | skin | 2d | imm | list | clump | ptank | env |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Event 164 (food court) | 33.8 | 28.4 | 24.8 (0.2) | 9.1 | 12.2 | 5.3 | 6.7 | 0.3 | 0.6 | 0.06 | 0 | 0 |
| Heaven field | 40.6 | 38.4 | 30.3 (0.2) | 10.3 | 17.4 | 10.0 | 1.4 | 0.4 | 1.3 | 0.1 | 0.2 | 0.07 |
| Junes West Entrance | 39.1 | 37.7 | 28.8 (0.1) | 10.4 | 16.1 | 8.9 | 1.6 | 0.2 | 1.0 | 0.4 | 0.9 | 0.07 |
| Tank battle 578 | 36.1 | 36.0 | 21.6 (0.2) | 14.5 | 4.9 | 4.6 | 5.2 | 5.9 | 0.03 | 1.0 | 0 | 0 |

  In every scene the GE's busy time overlaps the CPU's work wholly ("CPU waiting" 0-0.24 ms): the frame is CPU-bound,
  and the GE has 9-15 ms of headroom a frame at the measured CPU times. Under a 33.3 ms CPU the GE would still fit
  (21.6-30.3 ms). hwperf's GE wait (0.2-5.6 ms) is the vblank and the present, not GE work.

  Cost: mode 1 within the noise of an arm (event CPU 28.14-28.42 with and without). Mode 2: GE +0.35-0.5 ms
  (37-77 signals), CPU +1.7-3.6 ms in its window (the missed mesh replays and the handlers), hence totals from mode 1.

- Where the GE's time goes, for later work (not acted on here): world-direct lists are half of it in the field
  scenes; hardware skin 5-10 ms; 2D 6.7 ms in the dialogue (portraits and the message window) and 5.2 ms in battle.

## Limits

- Exact only with the default pipeline. With `p4_list_double 0` the GE catches up while the CPU writes.
- Split boundaries follow the profiler sections. `sl_memo_try` (memo CALLs between `aib` and `afp`) counts as `imm`.
  An RW body fallback inside a world-direct pass counts as `world` unless it goes through `asl`.
- Signal cost: each SIGNAL interrupts the GE for the handler (a few us on the PSP). Mode 2's total therefore includes
  `signals x handler time`: compare it with mode 1's total to see that cost.
- Release builds have no profiler sections: mode 2 splits only `clump` from `imm` there.
