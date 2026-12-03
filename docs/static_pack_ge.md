# Static pack: GE time on the PSP (b531-b532)

`p4_static_pack` (b530, [static_pack_runtime.h](../port/static_pack_runtime.h)) draws static geometry from
`p4static.bin` instead of lists recorded on the PSP. On a real PSP it made Heaven drop from 30 to 20 FPS. b532
turned it off by default; the cause was the entries' index buffers; b533 writes them flat with 5650 colour (P4ST v3)
and b534 turns the pack on again at 30 FPS. This page holds the measurements.

All numbers: real PSP, 333 MHz, PSPLink build, profiler off, hitch log off (`p4_hitch_ms 0`), Heaven 10th Paradise
at the save-3 spot (= `psp_scene.py floor 110`). `p4_static_pack` only takes effect at the next field load, so each
arm is set and then reloaded with `psp_scene.py floor 110`.

## The regression

| Build | Frame | CPU (`cpu_us`) | FPS |
|---|---|---|---|
| b481 | 33.6 ms | 31.5 ms | 30 |
| b511 | 33.8 ms | 32.1 ms | 30 |
| b524 | 33.8 ms | 32.0 ms | 30 |
| b529 | 33.6 ms | 30.0 ms | 30 |
| b531 pack on (b530/b531 default) | 50.2 ms | 36.4 ms, GE wait 13.7 ms | 20 |
| b531 pack off | 33.7 ms | 29.0 ms | 30 |

The b513 hitch log (`p4_hitch_ms 50`) prints a line for nearly every slow frame over PSPLink's USB: it costs
~10 ms of CPU a frame on PSPLink builds (b531: 46 -> 36 ms). Benchmarks run with it off.

## GE execution time (b532, `p4_timeline`)

GE execution = `ge done - gate` of the timeline lines (the GE starts a frame's list at the gate and the list is
complete by then: present comes first). Median of ~40 frames. `p4_exp_scissor` (b532): 1 = 3D drawn into a 16x16
corner, 25/50 = a centred box of 25 % / 50 % of the width and height (1/16 and 1/4 of the pixels).

| Scissor | Pack off | Pack on | Difference |
|---|---|---|---|
| 16x16 | 7.9 ms | 8.2 ms | +0.3 ms |
| 25 % box | 16.4 ms | 20.3 ms | +3.9 ms |
| 50 % box | 21.0 ms | 33.5 ms | +12.5 ms |
| full screen | 24.4 ms | 36.7 ms | +12.3 ms |

Frame (hwperf, ms per frame / cpu_us): pack off 33.6 / 28.6 at every scissor size down to 25 % (cpu 24.0 at 25 %,
21.9 at 16x16); pack on 50.0 / 36.4 full and 75 %, 40 / 35.3 at 50 %, 33.7 / 28.8 at 25 %, 33.5 / 21.9 at 16x16.
The CPU number includes waiting on the GE (gate), which is why it drops with the scissor.

- Not vertex or command work: with almost no pixels drawn the pack costs the GE 0.3 ms.
- Grows with the screen area the pack's geometry covers: in this view the pack's draws lie mostly between the
  25 % and 75 % boxes (below), and that is where the difference appears.
- `p4_static_pack 2` (only world packets from the pack): Heaven has none, GE 24.3 ms = pack off. All of the cost is
  local entries: 1280 hits per 256 frames, i.e. **5 atomics a frame**.
- Without the pipeline (`p4_pipeline 0`) the same: pack off 37.5 ms frames, cpu 29.0, GE wait 5.0; pack on 50.7 ms,
  cpu 36.7, GE wait 10.3. Not a pipelining or gate effect.

## Identical frames compared (GE dumps)

Two GE dumps (L+R+SQUARE, [ge_dump.h](../port/ge_dump.h)) of the same view, b531, pack on and pack off, compared with
[tools/ge_dump_compare.py](../tools/ge_dump_compare.py) (draws, vertices, triangles, state per draw, texture
formats/levels/filters, a software coverage and depth walk) and per-texture register and triangle comparisons.

| | Pack on | Pack off |
|---|---|---|
| Draws (PRIM) | 2734 | 1497 |
| Vertices | 94,476 | 95,158 |
| Triangles (incl. strip joins) | 80,324 | 87,722 |
| Fragments rasterised (estimate) | 2.17 M (16.6x screen) | 2.17 M |
| Fragments passing depth | 1.157 M | 1.157 M |
| 3D draws with back-face culling | 0 | 0 |
| Texture binds (TFLUSH) | 330 | 351 |

What the pack does **not** change in this frame:

- **Geometry**: per texture (matched by the texture's bytes, 72 textures in both) the same non-degenerate triangles,
  the same screen area and the same level-0 texel density. No simplification (`--error 0` since b530), no lost
  stand-ins: the far stand-ins, instance batches and every non-pack draw are the same draws in both dumps.
- **Material state**: for every pack draw, all GE registers at its PRIM equal those of the same texture's draw
  without the pack (texture format, size, buffer width, levels, swizzle, filter, level mode, texture function,
  alpha test, blending, depth test and write, culling (off in both), fog, lighting), except the vertex type, the
  UV scale/offset (another quantisation window) and the CLUT address.
- **Coverage and overdraw**: the same fragments by state group and by texture; blended 3D fragments equal.
- **Culling**: the pack's templates carry BBOX/BJUMP; the dump records guarded draws as drawn in both arms, and the
  cost is not in vertex work anyway (16x16 row above).

What differs:

- **Vertex format of the pack's draws**: `0x113e`: 16-bit indices, 8888 colour, s8 normal, s16 position, u16 UV,
  20-byte vertices, indexed strips. The static lists draw the same triangles as `0x132`: no index, 5650 colour,
  16-byte vertices, plain strips. The pack's 5 atomics are ~12.5 k triangles, ~69 k pixels of screen area.
- **1,277 extra tiny draws** (`0x112`, untextured, 4-23 vertices, 1.3 k pixels in all): cheap (inside the +0.3 ms).

## Cause: the pack skipped the static lists' vertex rewrite (confirmed, b532-b533)

The command stream asks the GE for the same pixels with the same state; only the vertex fetch differs. That is
exactly what the static lists stopped doing years of builds ago:

- **b393 `p4_static_flat`** ([static_list.h](../port/static_list.h) `sl_flatten`): a recorded list's draws are
  rewritten without index lists, vertices in drawing order, because the GE's scattered index-driven vertex reads
  share the bus (Margaret dialogue: CPU -5 ms).
- **b411 `p4_static_colour16`**: 8888 vertex colours written as 5650 when every alpha is 255 (lit vertex 20 -> 16
  bytes, unlit 16 -> 12).

The pack's templates are built on the PC (`tools/psp_static_pack.py`) and keep an index buffer whenever it is
smaller (`flat = ...` in `make_entry`), and always 8888 colour; the PSP-made entries (`static_build.h`) do the same.
So for the pack's atomics both rewrites are lost. The GE then reads those vertices in index order while it is
fetching texels for the same triangles; the cost shows only where those triangles are rasterised (the 16x16 row:
+0.3 ms), which fits contention for memory rather than vertex work.

The `hits` counter of the `static pack` log line counts only draws that go through `static_pack_try`; once the
field's direct path has learned a pack list (b531) its draws are not counted. A Heaven-only pack showed `hits 31`
per 256 frames while the GE dump still had all the pack's draws. Count pack draws from a dump, not from that line.

Variant tests (Heaven-only packs: `tools/psp_static_pack.py --path F028`, copied over `p4static.bin`, the build
rebooted, `p4_static_pack 1` + reload):

| Pack | GE execution | Frame / CPU |
|---|---|---|
| none (pack off, b532) | 24.4 ms | 33.6 / 28.6 ms |
| Heaven only, v2 as shipped (indexed where smaller, 8888), b532 | 34.8 ms | 50.3 / 35.8 ms |
| Heaven only, no index buffers, 8888, b532 | 24.9 ms | 33.6 / 29.2 ms |
| Heaven only, v3 (no index buffers, 5650), b533 | 24.5 ms | 33.6 / 29.1 ms |
| full v3 pack (18,422 entries, 102 MB), b533 | 24.5 ms | 33.6 / 29.1 ms |
| full v3 pack, **on by default**, b534 boot | 24.3 ms | 33.8 / 31.2 ms (first windows) |

**The index buffers were the cost** (~10 ms of GE a frame for 5 atomics); 16-bit colour on top is in the noise here
but is the rule (smaller vertices, the static lists' format). The v3 frame's GE dump has the pack's draws, the same
fragments as pack off, and the screenshot differs from pack off only on the animated characters and a particle
(939 pixels over 24 grey levels, all on moving things).

## b533-b534: P4ST v3

- **Local entries** (`P4ST_ENTRY`): never indexed, vertices in drawing order; u16 UV, 5650 colour (local entries
  are opaque: the tool and the PSP refuse alpha below 255), s8 normal when lit, s8/s16 position, GE alignment:
  stride 12/16 (lit s8/s16), 10/12 (unlit). [static_pack.h](../port/static_pack.h) `p4_static_local_*`;
  the validator refuses an indexed or 8888 local entry. World packets (`--world`, CPU-clipped batches) keep their
  indexed 8888 form; none in the default pack.
- Pack file version 3: a v2 `p4static.bin` is refused at boot and the PSP makes v3 entries itself
  ([static_build.h](../port/static_build.h), same format, `SB_VERSION 2`: old `static/` parts are deleted).
  **Prepare P4 must be run again** to get a v3 pack (the PC tool writes v3).
- `p4_static_pack` on by default again (b534).
- Host test `tools/test_static_pack.py` (now also with MSVC when there is no gcc): 10 tests pass, including flat
  5650 local entries and version 3.

Not measured: the PSP-made entries path on hardware (needs a v2 pack or none on the card), and a scene where the pack
draws many atomics reached the normal way. `psp_scene.py field 63 1` (corridor) gives ~5 FPS with the pack on or off
(cpu ~180-250 ms, GE 30 ms); entered the normal way it runs at 30 FPS (user), so warp-entered field 63 is not a
benchmark. Its logs still show the pack's memory effect: arena 5.8 MB, 0 refusals with the pack; 8.1 MB full, 121
refusals without.

## b535: group reads off the drawing thread

b534 on a PSP read each group on the drawing thread when the game opened the file. In a cutscene one 8 KB group took
861 ms (the game was reading its own files from the same stick), others 70-200 ms: visible stalls. b535 reads groups on
the disk thread ([disk_jobs.h](../port/disk_jobs.h)), which keeps `p4static.bin` open; until a group is in, its
geometry draws the plain way (static lists). PSP b535, field load and a battle: 13 group reads of 20-200 ms, all
logged "(disk thread)", none counted in a frame. Before a movie the pending reads are waited for (the groups are freed
then anyway).
