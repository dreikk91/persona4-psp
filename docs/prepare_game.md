# Build and prepare Persona 4 for PSP

## Source-build Windows utility

The current utility builds **EBOOT.PBP on your PC**, then prepares resources from your Persona 4 USA or supported USA UNDUB (`SLUS-21782`) ISO. New preparation packages contain our port sources and conversion tools. They contain **no prebuilt game EBOOT, compiled game objects, retail executable, rebased game data or build-specific numerical data recipe**. The pinned upstream decompilation is fetched separately.

The older prebuilt-EBOOT b164 download has been withdrawn. The current source-build package is published as **P4-PSP-b632-windows-x64.zip** in the [b632 pre-release](https://github.com/dreikk91/persona4-psp/releases/tag/b632); creating a package locally does not publish it.

1. Extract the complete new utility archive to a PC folder. Keep `Prepare P4.exe`, `_internal`, `helpers`, `source`, `prepare.json` and any included `toolchain` folder together.
2. Run **Prepare P4.exe** and select your USA or supported USA UNDUB ISO and an output folder outside the utility folder.
3. Click **Build and prepare**. The utility downloads the PSP compiler on the first build (about 100 MB, verified by SHA256, kept in the build cache), verifies the disc, obtains the pinned upstream sources, compiles the game and port, checks the linked image, packages EBOOT and prepares all audio/movies.
4. Wait for **Ready**, then copy the resulting **P4** folder to **PSP/GAME/** on your memory card. Start the game from XMB.

**Updates.** From b524 on, `Prepare P4.exe` checks the project's GitHub releases when it opens. When a newer build exists it asks before downloading; the package is checked against the release's `SHA256SUMS.txt`, unpacked next to the current utility folder and opened. Each package carries its own conversion scripts and sources, so tools added in a new release come with it. Your ISO, output folder and build cache are not touched; delete the old utility folder when you no longer need it. Without Internet access the check is skipped silently.

No separate Python, Git, FFmpeg, PSPLink or PSPDEV installation is required by the frozen source-build Windows utility. The compiler and PSPSDK come from the [toolchain release](https://github.com/dreikk91/persona4-psp/releases/tag/toolchain-gcc15.2): a Windows x64 build of the official pspdev GCC 15.2.0 / binutils 2.44 branches, published with its corresponding source. A package that has `toolchain/pspdev` uses that instead; see [the toolchain notes](building.md). Developer packages without the frozen EXE still need a compatible PSPDEV installation.

The first source download requires Internet access. Later builds can reuse the SHA256-verified archive. The revision is pinned to `363eab8a966d60a9773b45f330f2344329ec4f0a`. An independently obtained ZIP with the expected SHA256 can be supplied through `--upstream-archive` for offline use (this also works when opening the GUI from a command line). Read the upstream license/provenance notices before redistributing material.

Use a local PC disk for preparation and build caching. Reserve at least the ISO size plus 4 GiB for resources, plus space for source/compiler workspaces. Preparation decodes over 17,000 streams and converts all 23 movies. The original ISO is read only. The supported USA UNDUB executable has SHA-1 `e4b3fac598b1d85906d53389dd38baf9b7375ea1`; the original USA executable is `4eeec0360cf2715535d9f7e52eb69d786fb0158c`. Other regions, unknown modified executables and compressed images are not supported. Japanese voices and movies come from the selected ISO; do not mix resource folders from different editions. A homebrew-capable PSP with 64 MB RAM is required; PSP-1000 support is not established.

## PSP menu icon and background

The package contains no game artwork. By default the utility makes the XMB images from your ISO's title screen: the icon is the P4 logo over the school corridor, the background is the corridor, darkened so the white game title stays readable.

To use your own pictures, choose them in **Icon 144x80** and **Background 480x272** before **Build and prepare** (from the command line: `--icon0 <file>` and `--pic1 <file>`). Leave a field empty to keep the image made from the game. Either one can be set alone.

| Field | XMB slot | Best size | Shown as |
|---|---|---|---|
| Icon | ICON0 | 144 x 80 px | the game's tile in the Game list; transparent PNG works |
| Background | PIC1 | 480 x 272 px | the full screen behind the list while the game is selected; keep it dark, the title is drawn over it in white |

PNG, JPG, BMP and WEBP are accepted. A picture of another size is scaled to fill the slot and its edges are trimmed evenly; `prepare.log` says how much was trimmed. The same shape at a larger size (for example 288 x 160 or 960 x 544) loses nothing. Your pictures go into the installed `P4/EBOOT.PBP` only: the compiled build in the cache stays as it is, so changing them later and running the same ISO/output folder again does not recompile the game.

## Build EBOOT only

Enable **Build EBOOT only** to skip archive extraction, audio and movie conversion. With **Also prepare strips and other resource packs** on (the default) this creates:

```text
P4/
  EBOOT.PBP
  p4data.bin
  p4str.bin
  p4strips.bin
  p4clut.bin
  p4static.bin
  p4sprite.bin
  build_manifest.json
```

The packs are made from your ISO: skin and static mesh strips (`p4strips.bin`), texture palettes/indices (`p4clut.bin`), GE-native static geometry (`p4static.bin`) and prescaled 2D images (`p4sprite.bin`). Their format changes between builds and each EBOOT expects the packs built with it, so **keep the box on when you update an older installation**: copy the new `P4` files over the old `P4` folder on the memory card. The disc container parts, `p4files.idx`, `SOUND` and `VIDEO` of an earlier installation stay valid and are not touched.

Turn the box off to install only `EBOOT.PBP`, `p4data.bin` and `p4str.bin` (CLI: `--build-only --no-packs`). Do not combine such an EBOOT with packs from another build.

These are matching launch files and derived packs, **not a complete installation**. Full preparation also creates the disc container parts, `p4files.idx`, `SOUND`, `VIDEO` and `installation.json`. You can rerun the same ISO/output folder with Build EBOOT only disabled to finish resource preparation.

## Cache, resuming and errors

The default compiler cache is `%LOCALAPPDATA%/Persona4PSP`. Its key includes the source package identity, original ELF and actual compiler/library file hashes. A complete build is reused only after all artifact hashes and the EBOOT's embedded PRX are verified. A changed/corrupt result is rebuilt from fresh generated inputs. There is no fallback to a bundled EBOOT after a compilation error.

Each build keeps `build.log` and manifests in its cache directory. General progress/errors go to `prepare.log` in the output folder. Audio/movie conversions retain their existing resumable checks. Use the same ISO/output folder to resume; another ISO, source package or generated EBOOT needs a new output folder. Concurrent instances cannot use the same output or compiler cache job.

Compiler and converter consoles are hidden. Their output appears in the program's log instead of opening separate windows. This also applies to the build worker used by the source CLI.

Keep `.p4-work` on the PC to resume preparation. Copy only `P4` to the PSP. `installation.json` is written only after every required installation output passes verification. Successful preparation does not mean that the unfinished port has been tested through the entire game. A fresh source build can differ from the older hardware-tested b164 binary and needs its own gameplay checks.

## CLI

```powershell
python tools/psp_prepare.py --cli --bundle ./P4-Source-Utility --iso './Persona 4.iso' --output ./PreparedGame --pspdev ./toolchain/pspdev

# Launch files only, with an explicit local cache and offline upstream archive:
python tools/psp_prepare.py --cli --build-only --bundle ./P4-Source-Utility --iso './Persona 4.iso' --output ./PreparedGame --pspdev ./toolchain/pspdev --build-cache ./build/prepare-cache --upstream-archive ./downloads/persona4-upstream.zip
```

Use `Prepare P4.exe` in place of `python tools/psp_prepare.py` when running the frozen package. `--check` performs disc/dependency/source-package preflight; `--probe` additionally converts sample ADX/AHX audio and a short movie. These checks alone do not compile or test gameplay.

## Developer packaging

```powershell
python -m pip install -r tools/requirements-prepare.txt
python tools/psp_prepare_release.py --vgmstream ./helpers/vgmstream --freeze --zip --pspdev ./toolchain/pspdev --out ./build/P4-PSP-b493-windows-x64
```

Supply the complete Windows vgmstream CLI folder, including DLLs and notices. The generator freezes Python/Tk/PyAV/Pillow, bundles conversion helpers, copies the port/build sources and writes their SHA256 manifest. `package.json` inventories the distributed files. Packages do not include PSPDEV by default: the utility downloads the archive named in `tools/build_reference.json` (`recommended_toolchain`) and checks its SHA256. `--bundle-toolchain` with `--pspdev` includes a compiler instead; a bundled compiler takes priority over a user's existing `PSPDEV`, and an explicit `--pspdev` overrides both. The copied `BUILDINFO.txt` replaces that compiler's local installation paths with `${PSPDEV}` while retaining its version/source information; the original file is unchanged. Review the exact third-party binaries' corresponding-source requirements before redistribution.

Static `.a` / `.la` files in the compiler's `lib/bfd-plugins` directory are omitted: Windows BFD tools try to load them as DLLs and can stop with a Bad Image dialog. Target libraries elsewhere and actual DLL plugins are preserved.

The legacy packager remains available explicitly through `--legacy-prebuilt --release build/release_b164`. It includes an EBOOT and the older numerical reconstruction recipe. It is not the default source-build mode.

Packages are created locally. This command does not upload or replace GitHub releases. Local compilation changes what the package distributes; it does not establish legal clearance for the upstream sources, port code or tools. See the repository's license scope and publication notes.

## Offline static geometry (since b451)

New source packages additionally generate `p4static.bin` from the selected ISO and install it beside EBOOT in both build-only and full preparation. The host-only meshoptimizer helper is bundled with its MIT license and verified SHA256; players need no C++ compiler. Building the utility package itself now requires a host `g++` compiler for that helper.

The pack contains integer vertices, optimized indices/strips, conservative per-mesh bounding boxes and relocatable geometry-only GE command templates. Runtime textures, lighting, materials, matrices and GS alpha-test handling remain dynamic. Vertex positions are s8 where the shared grid fits and s16 otherwise; normals are s8, UVs and indices are u16. Vertex buffers contain no floats. Matrix/UV decode parameters remain float metadata as required by GE state.

Position quantization uses one absolute quarter-unit lattice in model space, including across different s8/s16 centres. Simplification locks borders, attribute seams and material boundaries, uses UV/normal/colour attributes and caps its absolute error at 0.125 model units. Degenerate/flipped quantized triangles are rejected. Independent object transforms and screen-space visual quality still require scene testing; an error bound is not a pixel-equivalence guarantee.

`p4_static_pack=1` is the default since b530 (checked in PPSSPP only). The pack is grouped by disc file (format v2): the PSP reads a file's group in one read when the game opens that file; without it, or with a b451 pack, the PSP makes the same entries itself on the first visit of each place and keeps them in `PSP/GAME/P4/static/` (see [offline_caches.md](offline_caches.md#without-p4staticbin-made-on-the-psp)). Prepare P4 always builds the pack. The utility no longer simplifies meshes (`--error 0`). Developers can enable it before loading a scene and use `p4_static_pack_check=1` to rehash source inputs periodically. Check the `static pack` log for actual s8/s16 hits and rejected data; this mode checks source identity, not rendered pixels. Skins, morphing, MatFX, transparent texels/vertices, tinted unlit materials, extreme UVs, out-of-range integer positions and geometry requiring camera-dependent CPU clipping retain the original renderer. That fallback can still use float vertices; the no-float rule applies to the new pack's vertex streams.

Reproduce generation:

```powershell
python tools/psp_static_pack.py --iso './Persona 4 (UNDUB).iso' --out ./build/static/p4static.bin
```

The adjacent JSON reports s8/s16 variants, triangle counts, quantization/simplification errors and exclusions. `--error 0` requests exact simplification; stripification and position/UV quantization still apply. Generated packs and reports contain game-derived data and stay local.
