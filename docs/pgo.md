# Profile-guided build of the renderer (b606-b629)

`port/rwsky.c` (the renderer, ~417 KB of code) can be compiled from an execution profile taken on the PSP. Off unless asked
for: `P4_PGO` unset builds as before.

## How

1. Training build: `P4_PGO=gen python tools/local_build.py` (or `--release`). rwsky.c gets arc counters
   (`-fprofile-arcs -fprofile-update=single`, their records in section `p4_gcov_info`), the vertex pool is halved for their
   .bss, and `-lgcov` is linked.
2. On the PSP: Heaven, Junes, the tank battle; then poke `p4_pgo_dump` 1: `p4_mem_audit_report` writes the counters with
   libgcov's freestanding `__gcov_info_to_gcda` to `ms0:/PSP/GAME/P4/rwsky.gcda`. Scripts: `train.sh N` (profiling build),
   `trainrel.sh N` (release) in the session folder.
3. `python -I tools/pgo_summary.py IN.gcda tools/pgo/rwsky.gcda`: libgcov's call writes no object summary; without one GCC 15
   takes the run count as 0 and calls nothing cold.
4. `P4_PGO=use python tools/local_build.py`: the build prints how many functions found no counters, how many moved lines
   (counters used) and how many changed their control flow (counters dropped; names in `pgo_warnings.txt` in the build's
   temporary folder).

Flags: `-fprofile-use -freorder-blocks-and-partition -ffunction-sections`, and everything that grows code off (unrolling,
peeling, tracer, value profiling, inlining by profile, ipa-cp clones, loop splitting and unswitching, vectorizing): the
i-cache is 16 KB. The static functions find their counters only with a fixed dump name (`-dumpdir p4pgo- -dumpbase
rwsky.c`): the default one holds the build's random temporary folder (698 of 900 functions found nothing).

## Two link problems

- **HI16/LO16 pairs (b614, hung at boot):** GCC's partitioning put the `lui` of 158 addresses in one section and the `addiu`
  in another; the PSP's loader pairs HI16 with the next LO16 of the same symbol. `-mno-explicit-relocs` keeps each pair
  together; `tools/psp_reloc_pairs.py` checks every object of a use build (the build stops on an orphan).
- **Cold code next to hot code (b624, found by the audit):** the SDK's linker script takes `.text.*` in file order, and every
  cold part landed right before its hot part (all 218 pairs shared an i-cache line). b627: `psp_hw_debug.py pgo_order` writes
  the renderer's sections into the script as cold A, hot A, hot B, cold B (171 KB of hot code in 317 functions together,
  each cold part at most 98 KB away: a conditional branch reaches 128 KB, and ld would stop if one did not).
  `P4_PGO_ORDER=0`: the SDK order, for an A/B. `P4_HOT` (a hand-picked section) is empty in use builds.

## Measured (PSP, unprofiled, interleaved boots, 3 arms a scene and boot)

| | Junes frame / CPU | Tank battle frame / CPU |
|---|---|---|
| b623 plain (2 boots) | 35.77 / 33.69 | 35.04 / 34.65 |
| b624 PGO, SDK order (1 boot: the second reset hung PSPLink) | 35.79 / 32.14 | 33.95 / 33.00 |
| b628 PGO, SDK order (b627 source, 2 boots) | 36.13 / 33.01 | 34.77 / 34.43 |
| b627 PGO, hot code grouped (2 boots) | 35.58 / 32.31 | 33.85 / 33.05 |

Heaven is held at 30 FPS by vsync; its CPU varies with the frozen pose from boot to boot (25-28 ms), no conclusion there.
Junes is GE-bound now: the CPU gain becomes GE wait. b624 and b628 differ in source (b625-b627 changes), so compare within a
pair only.

The release build drops the counters of 68 functions with a profiling-build profile (its `prof_begin` hooks change their
control flow, every hot function among them): a release has its own profile, `tools/pgo/rwsky_release.gcda` (b629 release
training build, Heaven -> Junes -> tank battle; 828 functions, 576 run). With it 1 function is dropped:
`P4_PGO=use P4_PGO_FILE=tools/pgo/rwsky_release.gcda python tools/local_build.py --release`.

Release validation (b630 plain, b631 with the release profile, the current source; booted from PSPLink next to the installed
game, 2 interleaved boots each, title -> Heaven -> Junes -> tank battle, no crash): frame rate by the overlay's own value,
12 peeks a scene. Junes 29.3-29.4 FPS (animation frozen), tank battle 29.9-30.0 FPS in both: release builds have no
profiling hooks and are faster than the builds measured above, so this measure sits at the 30 FPS cap and cannot tell the
two apart.

## Code layout as a source of build-to-build differences

b627 and b628 differ only in where the renderer's code lies, and the tank battle differs by 0.9 ms. That also fits the
unexplained b593 -> b600 difference (b598-b600's notes): PSP 2026-12-03, fresh boots, tank battle, 3 arms each, 2 boots each:
b593 44.37 / 44.46 ms, b600 with the b594 switches off 45.71 / 45.61, on 41.94 / 42.10. The off path is unused since b597;
the 1.3 ms are most likely its code's placement (not proven: no profiled i-cache comparison was made). Compare builds only
between equal boots, and treat differences under ~1 ms between two builds of different code as possible layout effects.
