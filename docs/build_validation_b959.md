# b959 release validation (2026-12-25)

b959 is b958 plus the fixes for issues #74 and #78 in the [changelog](../CHANGELOG.md#b959-pre-release-2026-12-25). The archives and
resource packs are byte for byte those of [b958](build_validation_b958.md); `EBOOT.PBP`, `p4data.bin` and the sound pack changed.

## Fix checks (PPSSPP)

b959 light build, normal interface.

- **#78**: from the Shopping District the picture goes to black and the entering animation opens from it. Before the fix the same
  frames showed the sky and the bare shop. The store was opened with `psp_scene.py screen 23`, not through its door.
- **#74**: the logo's sound starts 2.8 s after the music (frame 85, as in the retail code). With the older pack the request failed.
- **Party sounds**: battle 518 with the same button presses had 9 failed sound requests with the older pack and none with the new one.
- The blend table was compared with the retail executable: 35 of 36 entries are the same, the other one (`ONE/ONE`) is left out on
  purpose, see [alpha rendering](alpha_rendering.md#blend-factors-write-alpha_1-b959-issue-78).
- All 1366 sound streams found inside pack files are in the catalogue. The 17,322 older entries kept their keys and sizes.

## Frozen package checks

All checks used the frozen `Prepare P4.exe` from the `P4-PSP-b959-windows-x64` package and the original USA ISO (Redump 5576), on a
6-core PC.

- `--cli --check --probe`: build 959, one ADX and one AHX sample and a short movie converted.
- **Full preparation** with a new build cache, the downloaded toolchain and the pinned upstream source: 1629 s, exit 0. 17,495 audio
  streams, 21 movies; the finished `P4` folder takes 2.1 GB. 0 function pointers without a native target.
- The package has no host paths of the maintainer and no game files.
- The prepared folder in PPSSPP with the utility's own EBOOT: the opening movies, the title with its logo sound, loading a save,
  Heaven. No failed sound request, missing file or exception.

## Host tests

- `test_audio`, `test_build`, `test_prepare` and the new blend test in `test_render_state` pass.
- Two older tests in `test_render_state` and the one in `test_ui_sprite` fail: they do not know variables added to the renderer
  in earlier builds.
- `test_public_docs` passes on the published snapshot.

## Build artifacts

These hashes are from this host build. They have not been matched against a PSP-tested reference, except `p4static.bin` (see b958).

| File | SHA256 |
|---|---|
| `EBOOT.PBP` | `e12cf995e9d3aa6cda9a007c203bfab8c2e2b37834dba4bb7106cca531527699` |
| `p4data.bin` | `8a248afcf700b2784b6273adc9599c0fa37aacdbb3a15de3501dcc292e41de9f` |
| `p4str.bin` | `12fe395f729b3a8d74b5059315eafae1b3121d2dbb4216e7b824873f443a502a` |
| `p4strips.bin` | `631374991fa230abbb9b914c40a89afb9eca667230f3e1de857067a36cca6075` |
| `p4clut.bin` | `424480fe03a146ee0f44fcb14ddf44287b929931764e536dc07631a608957746` |
| `p4static.bin` | `8ba10b6ca9c0b96b0a9f1cac8bb9d6dd4656e73c48a6a370daf9166472cd5793` |
| `p4sprite.bin` | `5cc91805b0571ca34027a23230c210a87756c1a1414038467a6576d7fb2caeb3` |
| `SOUND/AUDIO.0` | `3038eb4fbf5fa398b1699a46af75e00be2c1c6fbc0bf3f86466b4c50d9e2e03a` |
| `SOUND/audio.idx` | `f654c4d51e288519513e7c846d2866dfd731a5371855cc5cf3c9e1436ac5a2e8` |
| `P4-PSP-b959-windows-x64.zip` | `372ca0e43680da998be1d8a5033c79c0458d41baf67b1ccee81f8079155f5fd7` |

## Not checked

- Nothing of b959 was run on a PSP.
- The Shiroku Store through its door, and the fixes by the reporters of #74 and #78.
- Daidara shows one frame from a wrong camera when it opens. The retail code has no cover there; not compared with a PS2.
- The self-updater against the published release.
- The supported USA UNDUB ISO.
