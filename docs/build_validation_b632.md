# b632 release validation (2026-12-03)

b632 is b529 plus the b530-b632 work in the [changelog](../CHANGELOG.md#b632-pre-release-2026-12-03): faster world, clump and MatFX paths, memory recovery, the issue #28 A-pose fixes, and new resource pack formats. The utility's **Build EBOOT only** mode now has **Also prepare strips and other resource packs** (on by default; CLI `--no-packs` turns it off), so an older installation can take the new packs without redoing audio and video.

## PSP checks

Profiling builds of b632 (not the release EBOOT), PSP at 333 MHz, warp-entered field 63 and the tank battle:

- Field 63: 198.6 ms a frame with the clump path on, 197.6 ms off (b631 without the eviction guard: 217 ms).
- Tank battle (arena F240): 34.4 ms on, 37.3 ms off. b621: 41.4 -> 34.1 ms with the b616-b619 switches.
- The b632 XMB EBOOT made by the utility was not run on a PSP in this release session.

## Frozen package checks

All checks used the frozen `Prepare P4.exe` from `P4-PSP-b632-windows-x64.zip` and the original USA ISO (Redump 5576).

- `--cli --check --probe`: all five containers recognised; one ADX (`SOUND/BTLMEM.AFS#42`) and one AHX (`SOUND/BATTLE/EM10F_END.AHX`) sample converted; a short H.264 sample encoded from `P4CT020`.
- `--cli --build-only` with a new build cache, the downloaded toolchain and the pinned upstream source: 1076 s, no C input failed to compile; EBOOT, data, strings and the four packs generated and installed: `p4strips.bin`, `p4clut.bin`, `p4static.bin` (18,772 entries in 2,792 groups, 133 s), `p4sprite.bin` (1,218 images, 438 s). The log names the installed packs.
- `--cli --build-only --no-packs` with the same cache: the verified cached build was reused (34 s); only `EBOOT.PBP`, `p4data.bin`, `p4str.bin` and `build_manifest.json` installed. Its EBOOT is byte-identical to the one above.
- The EBOOT's image slots: ICON0 20219 bytes, PIC1 168980 bytes (both made from the ISO title screen), ICON1, PIC0 and SND0 empty. `build_manifest.json` says build 632.
- The package's README, `prepare.json`, `package.json` and source copy have no host paths.

## Host tests

- `test_build` and `test_prepare`: 24 tests pass, including the new check that `packs=False` installs only the launch files. The GUI box is enabled only with Build EBOOT only on (checked by driving the window).
- `test_public_docs`: passes on the private tree and on the published snapshot (host paths removed from three documents).
- Whole `tools` suite: 100 tests, 19 fail or error both before and after this change: they compile host C harnesses (no MSVC `vswhere` on this host) or check older renderer sources. None touches the utility.

## Build artifacts

These hashes are from this host build. They have not been matched against a PSP-tested reference.

| File | SHA256 |
|---|---|
| `EBOOT.PBP` | `9892d31f7168e1025b5867cdb445a71feb50fb14259dd7d16c1f135fb5ccb2e9` |
| `p4data.bin` | `fad6222600ad5e44d31a49b23a63436bf7393e5e0dd743ea90515fbedd493c67` |
| `p4str.bin` | `4bc65004bf091811ee679342eed10efe1dea01ef0fd02c0e189da45adf6e7ee4` |
| `p4strips.bin` | `631374991fa230abbb9b914c40a89afb9eca667230f3e1de857067a36cca6075` |
| `p4clut.bin` | `424480fe03a146ee0f44fcb14ddf44287b929931764e536dc07631a608957746` |
| `p4static.bin` | `24af19c8f460503fc722ba8033d7e227eec05d2ea98dd7ad634dd6017afc5e2f` |
| `p4sprite.bin` | `5cc91805b0571ca34027a23230c210a87756c1a1414038467a6576d7fb2caeb3` |

## Not checked

- A full preparation (audio and video) with this package; those steps did not change since b529.
- The update from b529 to b632 was not clicked through in the desktop window. The updater's check with build 529 (`psp_update.check`) finds the published b632 zip and `SHA256SUMS.txt`.
