# Heaven guard boxes, b842

The existing [guard path](../../port/guard.h) uses eight consecutive triangles per block. Earlier
[offline tests](../guard_offline.md) found regrouping changed triangle order, a risk with blended meshes.
b842 retains order, the screen and guard planes, and the partial-block clipper. It computes the centre
and half size once when building each box, at a cost of 32 instead of 24 bytes per cached block.
Two aligned VFPU loads replace six scalar loads and the repeated conversion. The draw loop increments
the block number instead of dividing by the block size.

## PSP, 333 MHz, thread profiler off

Third save, Heaven field 28 room 2 step 110. Fresh boots for the first two rows, then two additional
runs on b842 without reloading. [Sideways route](../../tools/routes/side_lr.txt) started with
`p4_route_go`. Discard the first hwperf report after ROUTE mid and stop before the last PADS release.
FPS is total presented frames divided by total elapsed seconds. Each window covers 128 frames.

| Build | p4_guard_runs | Windows | CPU ms/frame | GE wait ms/frame | FPS |
|---|---:|---:|---:|---:|---:|
| b841 | 0 | 7 | 42.74 | 1.00 | 22.81 |
| b842 | 0 | 7 | 42.38 | 1.26 | 22.86 |
| b842 | 1 | 8 | 41.94 | 1.16 | 23.15 |
| b842 | 0 | 8 | 42.35 | 1.36 | 22.83 |

The cache change shows no convincing FPS gain. Direct index runs saved little on this route and
remain off. The party ended at slightly different positions. A previous interrupted USB session is
excluded. Its separate VFPU versus scalar check reported 502,052 boxes with zero disagreements.
Both classifiers read the same cache. A separate MSVC host test compared the extracted cache conversion
against the old scalar expression on one million generated boxes including flat axes, all bitwise equal.

## PPSSPP regression check

Both builds reached the same field and room with longer card-read waits and a short sideways run.
Both continued logging hwperf. 47 of 48 mainpass traces matched after removing the build tag.
One bone position differed. Window captures show the bridge and stairs intact with different party
positions. The debugger could not capture renderColor, so these are cropped client captures, not
pixel-identical frame checks. Emulator timings were excluded. Local evidence is in
`build/heaven_b842_psp/`. Both diagnostic and release builds linked.

## b842 pack comparison, PSP 333 MHz, thread profiler off

Same save and sideways route as above. A is the first b842 run above. B uses the
[windowed all-field pack from s821](../world_packets_corridor_b808.md#b821-b822-still-tolerance-with-a-screen-margin-heaven-run-on-b821-psp-333-mhz).
Both files were read back from the PSP. SHA-256 prefixes identify the actual files.
The old test pack differs from the [b830 artifact](../build_validation_b830.md).

| Pack | Heaven entries | Moving windows | Moving CPU ms | Moving FPS | Settled CPU ms | Settled FPS |
|---|---:|---:|---:|---:|---:|---:|
| A, ship d4524a5d | 64 | 7 | 42.38 | 22.86 | 31.35 | 29.68 |
| B, all fields 58bca228 | 116 | 8 | 40.98 | 23.90 | 31.96 | 29.45 |

Settled values use the final four hwperf samples in settled0.txt and settled2.txt after movement,
with no camera changes. The pre-route samples include small camera changes. The end positions varied.
An initial B run with manual stick movement before the route was excluded. One paired route gives
a small movement gain and no clear improvement at rest. World packets direct went from 0 to 3328
per 256 settled frames. The b821 23.4 ms measurement was in field 44, as shown in history821.txt.
The last s829 Heaven group load had 116 entries and the first s916 load had 64. The log does not
identify the writer. Standard preparation calls psp_static_pack.py with --iso and defaults to
BATTLE_WORLD, which excludes F028. No packaging defaults changed.
