# b830 release validation (2026-12-15)

b830 is b829 plus the fixes for the issues reported against it: #49, #50, #51, #52, #53, #55, #56, #57, #58, #59,
#60, #62, #63, #65 and #66 (see the [changelog](../CHANGELOG.md#b830-pre-release-2026-12-15)). The resource packs
are the same as b829 (identical hashes below), so **Build EBOOT only** updates a b829 installation. A b632 or older
installation also needs **Also prepare strips and other resource packs** on.

## PSP checks

None in this release session: the b830 XMB EBOOT was not run on a PSP. The issue fixes wait for the reporters to
confirm them.

## Frozen package checks

All checks used the frozen `Prepare P4.exe` from `P4-PSP-b830-windows-x64.zip` and the original USA ISO (Redump 5576).

- `--cli --check --probe`: build 830, four containers recognised (DATA, BTL, ENV, BGM; `ZZZZZ` is no longer used,
  #66); one ADX (`SOUND/BTLMEM.AFS#42`) and one AHX (`SOUND/BATTLE/EM10F_END.AHX`) sample converted; a short H.264
  sample encoded from `P4CT020` (30 frames).
- `--cli --build-only` with a new build cache, the downloaded toolchain and the pinned upstream source: 806 s, exit 0;
  EBOOT, data, strings and the four packs generated and installed. 0 function pointers without a native target.
- The EBOOT's image slots: ICON0 20219 bytes, PIC1 168980 bytes (from the ISO title screen), ICON1, PIC0 and SND0
  empty. `build_manifest.json` says build 830.
- The package's README, `prepare.json`, `package.json` and source copy have no host paths.

## Host tests

- `test_build` and `test_prepare`: 25 tests pass.
- `test_public_docs`: passes on the published snapshot.

## Build artifacts

These hashes are from this host build. They have not been matched against a PSP-tested reference.

| File | SHA256 |
|---|---|
| `EBOOT.PBP` | `07c0d8975463ef3381fcb47ec91a3c9d30bec94c83577c3c8479899d0933abb7` |
| `p4data.bin` | `ac926507ff74b8df7ee7dae915a0162e917dc63b292d459dcdab2196401cf4a2` |
| `p4str.bin` | `12fe395f729b3a8d74b5059315eafae1b3121d2dbb4216e7b824873f443a502a` |
| `p4strips.bin` | `631374991fa230abbb9b914c40a89afb9eca667230f3e1de857067a36cca6075` |
| `p4clut.bin` | `424480fe03a146ee0f44fcb14ddf44287b929931764e536dc07631a608957746` |
| `p4static.bin` | `22d92ccd85b7a2eac6914d88a827a3152094e8f05b5ee4b0abcfc4c28af20bd7` |
| `p4sprite.bin` | `5cc91805b0571ca34027a23230c210a87756c1a1414038467a6576d7fb2caeb3` |
| `P4-PSP-b830-windows-x64.zip` | `0301d6f2697dfb05217ebab417251f55234ba8af15b7e523c80cafadba702ff1` |

## Not checked

- A full preparation (audio and video) with this package; those steps did not change since b829 apart from skipping
  `ZZZZZ`.
- The update from b829 to b830 was not clicked through in the desktop window, and the self-updater was not run
  against the published release.
