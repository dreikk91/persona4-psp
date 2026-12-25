# b958 release validation (2026-12-25)

b958 is b830 plus the b831-b958 work in the [changelog](../CHANGELOG.md#b958-pre-release-2026-12-25). Of the resource packs
only `p4static.bin` changed since b830; an update needs **Build EBOOT only** with **Also prepare strips and other resource
packs** on.

## PSP checks

Light and profiling builds of the same code, PSP at 333 MHz. The XMB EBOOT made by the utility was not run on a PSP.

- b957: the title screen (50.0-50.1 ms a frame, 20 FPS), Heaven, and battle 532 to its end, without a crash. Mouths and portraits blink.
- b955: the tank battle (578) in RUSH 37.21 ms a drawn tick, its command menu 32.23, Heaven standing 30.94, with the defaults
  of b957.
- `p4static.bin` below is byte for byte the pack of the b898 PSP runs (Heaven, RUSH in the tank battle, arenas).
- b958 itself only removes a control that was off (`p4_title_fast`) and was not run on a PSP.

## Frozen package checks

All checks used the frozen `Prepare P4.exe` from the `P4-PSP-b958-windows-x64` package and the original USA ISO (Redump 5576), on a
6-core PC.

- `--cli --check --probe`: build 958, two containers recognised (DATA, BTL; ENV and BGM exist only as converted audio now);
  one ADX and one AHX sample converted, a short H.264 sample encoded from `P4CT020`.
- **Full preparation** with a new build cache, the downloaded toolchain and the pinned upstream source: 1543 s, exit 0. 17,322
  audio streams, 21 movies; the finished `P4` folder takes 2.1 GB. 0 function pointers without a native target.
- `--cli --build-only` afterwards from the same cache: exit 0, the same seven files.
- The first package of this session hung at the end of the static pack step (a pool function that belonged to `__main__`). Fixed
  before the checks above.
- The EBOOT's image slots: ICON0 20219 bytes, PIC1 168980 bytes (from the ISO title screen), ICON1, PIC0 and SND0 empty.
- The package has no host paths of the maintainer and no game files.

## PPSSPP checks of the new installation

The game archives have a new layout (`DATA` without movies and voice archives), so the prepared folder itself was run.

- The utility's EBOOT: start, both opening movies, the title, loading a save, Heaven. All audio streams indexed.
- The b958 light build on the same archives and packs: Junes, and the tank battle in RUSH.
- No missing file, incomplete read or exception in the logs.
- An installation with the b830 archive layout runs with b958 builds too (title, Heaven, camp menu, Junes, battles, Shuffle Time; b957
  and b958 light builds).

## Host tests

- `test_build` and `test_prepare` pass.
- `test_public_docs` passes on the published snapshot.

## Build artifacts

These hashes are from this host build. They have not been matched against a PSP-tested reference, except `p4static.bin`.

| File | SHA256 |
|---|---|
| `EBOOT.PBP` | `595787674221f0b73cc89d0b13114d2a9a35c50481cd641faaf41cf98908e7ed` |
| `p4data.bin` | `415819da2e534284b7bf20e6050d51d72dc3ea7023eaa7a649398d8857d136f8` |
| `p4str.bin` | `12fe395f729b3a8d74b5059315eafae1b3121d2dbb4216e7b824873f443a502a` |
| `p4strips.bin` | `631374991fa230abbb9b914c40a89afb9eca667230f3e1de857067a36cca6075` |
| `p4clut.bin` | `424480fe03a146ee0f44fcb14ddf44287b929931764e536dc07631a608957746` |
| `p4static.bin` | `8ba10b6ca9c0b96b0a9f1cac8bb9d6dd4656e73c48a6a370daf9166472cd5793` |
| `p4sprite.bin` | `5cc91805b0571ca34027a23230c210a87756c1a1414038467a6576d7fb2caeb3` |
| `P4-PSP-b958-windows-x64.zip` | `7717bfb0c2c0199b4eec977c1da374a88c2fd9745b911222234a0ee1814d4165` |

## Not checked

- The new archive layout and the XMB EBOOT on a PSP.
- The issue fixes wait for the reporters to confirm them; #83 was not tried with a save that has the problem.
- The update from b830 was not clicked through in the desktop window, and the self-updater was not run against the published
  release.
- The supported USA UNDUB ISO.
