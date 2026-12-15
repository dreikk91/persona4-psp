# Contributing

Bug reports, hardware test results and pull requests are welcome. Read the [code of conduct](CODE_OF_CONDUCT.md) first.

## Reporting a bug

Use the issue forms: **Game bug** for anything on the PSP, **Preparation utility** for `Prepare P4.exe` and the build. A good report has:

- the build number (`bNNN`, shown in the release name and in `p4.log`);
- PSP model and firmware (for example PSP-3004, 6.61 PRO-C), or PPSSPP and its version;
- where you were and what you did just before the problem;
- `p4crash.txt` and `p4.log` from `PSP/GAME/P4/` after a crash or hang, attached as files;
- for a visual bug, a screenshot, and one from the PS2 version of the same spot if you have it.

One problem per issue. Check the [open issues](https://github.com/dreikk91/persona4-psp/issues) first and add to an existing one if it matches.

## Never attach game data

Do not attach or commit ISOs, `SLUS_217.82`, extracted archives, music, voices, movies, saves with copyrighted content, or anything the utility generated from the disc (`p4strips.bin`, `p4clut.bin`, `p4static.bin`, `p4sprite.bin`, the built `EBOOT.PBP`). Logs, crash reports and screenshots are fine.

## Changing the code

1. Read [AGENTS.md](AGENTS.md): it says which documents are current, when a runtime switch is allowed, and how to measure.
2. Build as described in [Building from source](docs/building.md) (Windows, the pinned decompilation revision, the PSPDEV toolchain).
3. Keep one change per pull request. Say what you tested: PPSSPP, a real PSP (model), which scene.
4. Performance claims need numbers from the same scene before and after; see [perf status](docs/perf_status.md).
5. Update the documentation that describes what you changed, in the same pull request. After adding or removing a `p4_*` control, regenerate `docs/runtime_controls.md` with `python tools/p4_controls.py --md docs/runtime_controls.md`.
6. Run `python -m unittest discover -s tools -p test_public_docs.py` (documentation must not contain absolute paths from your machine), plus any `tools/test_*.py` that covers the code you changed. Many tests need the ISO or the toolchain.

By contributing you agree that your work is released under the [MIT License](LICENSE).
