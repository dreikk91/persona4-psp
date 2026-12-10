# b829 release validation (2026-12-10)

b829 is b632 plus the b633-b829 work in the [changelog](../CHANGELOG.md#b829-pre-release-2026-12-10): the issue
fixes of 2026-12-08/09 (#27, #30, #31, #32, #34, #36, #37, #39, #40, #41, #43, #44, #46, #48), the fixes taken from
the persona4-portable fork, and the speed and memory work measured on the PSP. The utility has no new options; the
static pack format changed since b632 (b812), so **Build EBOOT only** with **Also prepare strips and other resource
packs** on is the way to update a b632 installation.

## PSP checks

Profiling builds (not the release EBOOT), PSP at 333 MHz, numbers from the changelog sections:

- Junes food court event (04/17): 72.9 ms a frame at b632 -> 33.7 ms at b710 (30 FPS cap).
- Junes CPU 28.4 -> 21.8 ms with the field shadow cameras from prepared meshes (b794).
- Field 20 entry, worst frame 274 -> 46 ms (b776).
- World GE time from the pack: Junes 20.6 -> 15.1 ms, Heaven 20.8 -> 15.8 ms (b811 -> b813).
- b826-b829 defaults: -0.4, -0.2 and -0.7 ms CPU on the Heaven run (s824-s828).
- The b829 XMB EBOOT made by the utility was not run on a PSP in this release session. The issue fixes of 2026-12-09
  wait for the reporters to confirm them.

## Frozen package checks

All checks used the frozen `Prepare P4.exe` from `P4-PSP-b829-windows-x64.zip` and the original USA ISO (Redump 5576).

- `--cli --check --probe`: build 829, all five containers recognised; one ADX (`SOUND/BTLMEM.AFS#42`) and one AHX
  (`SOUND/BATTLE/EM10F_END.AHX`) sample converted; a short H.264 sample encoded from `P4CT020` (30 frames).
- `--cli --build-only` with a new build cache, the downloaded toolchain and the pinned upstream source: 733 s, exit 0;
  EBOOT, data, strings and the four packs generated and installed. `p4static.bin`: version 3, 18,806 entries in 2,793
  groups, largest group 1,184,576 bytes (91 s).
- The EBOOT's image slots: ICON0 20219 bytes, PIC1 168980 bytes (from the ISO title screen), ICON1, PIC0 and SND0
  empty. `build_manifest.json` says build 829.
- The package's README, `prepare.json`, `package.json` and source copy have no host paths.

## Host tests

- `test_build` and `test_prepare`: 24 tests pass.
- `test_public_docs`: passes on the published snapshot.

## Build artifacts

These hashes are from this host build. They have not been matched against a PSP-tested reference.

| File | SHA256 |
|---|---|
| `EBOOT.PBP` | `afd3ec817ecb11c176eee9f4e2e15e51bce1a4124da7831e1b0cb2f36751480e` |
| `p4data.bin` | `9f56dc50721f38b8e9746198f86676e8d422ce08b03117bbe3fc40be2101e8b9` |
| `p4str.bin` | `4bc65004bf091811ee679342eed10efe1dea01ef0fd02c0e189da45adf6e7ee4` |
| `p4strips.bin` | `631374991fa230abbb9b914c40a89afb9eca667230f3e1de857067a36cca6075` |
| `p4clut.bin` | `424480fe03a146ee0f44fcb14ddf44287b929931764e536dc07631a608957746` |
| `p4static.bin` | `22d92ccd85b7a2eac6914d88a827a3152094e8f05b5ee4b0abcfc4c28af20bd7` |
| `p4sprite.bin` | `5cc91805b0571ca34027a23230c210a87756c1a1414038467a6576d7fb2caeb3` |
| `P4-PSP-b829-windows-x64.zip` | `2993a1be73f0dbdbaca7ae03a2272d05b125de9d2c843dec9c7ddcf4acfc0ad6` |

## Not checked

- A full preparation (audio and video) with this package; those steps did not change since b632.
- The update from b632 to b829 was not clicked through in the desktop window.
