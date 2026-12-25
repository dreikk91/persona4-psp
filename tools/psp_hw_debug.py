#!/usr/bin/env python
"""Link the current compiled game as a PSPLink diagnostic or an XMB release.

PSPDEV must point to the Windows toolchain. Outputs build/psplink_diag;
the normal build, EBOOT and data image are not replaced. --release removes
hardware profiling and emits p4data.bin; tools/psp_release.py packages it.
"""
import os
import re
import struct
import subprocess
import shutil
import tempfile
import argparse
import hashlib
import json
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from psp_data_census import ROOT, load
from psp_link import skin_code_hash, PORT, PORT_ASM, LIB_FLAGS, pbp_icons, run, check_import_ranges, correct_retail_data_symbols, crash_prx_object
from psp_make_data import K, PSP_IMAGE, build
from psp_xref import find_gp

LOAD_BASE = 0x08804000  # main checks the loader used this base before touching retail data


def pgo_order(binpath, obj):
    """b627: linker script lines that put the renderer's hot code together and its cold halves away from it.

    The SDK's script takes .text.* in file order, and there every function's cold part sat right before its hot part (b624:
    all 218 pairs shared a cache line). A conditional branch into the cold part reaches 128 KB, so the order is cold A,
    hot A, hot B, cold B, both halves in the same order: no function is further from its cold part than the larger half.
    ld stops with "relocation truncated" if one does not reach."""
    size = {}
    for line in run(binpath / "psp-objdump.exe", "-h", obj).splitlines():
        f = line.split()
        if len(f) > 3 and f[0].isdigit() and f[1].startswith(".text.") and int(f[2], 16):
            size[f[1]] = int(f[2], 16)
    hot = [n[10:] for n in size if n.startswith(".text.hot.")]
    total, at, a, b = sum(size[".text.hot." + n] + size.get(".text.unlikely." + n, 0) for n in hot), 0, [], []
    for n in hot:
        (a if at < total / 2 else b).append(n)
        at += size[".text.hot." + n] + size.get(".text.unlikely." + n, 0)
    order = [".text.unlikely." + n for n in a] + [".text.hot." + n for n in a + b] + [".text.unlikely." + n for n in b]
    print(f"profile: hot code {sum(size['.text.hot.' + n] for n in hot) >> 10} KB in {len(hot)} functions, kept together", flush=True)
    return "".join(f"    *rwsky.o({n})\n" for n in order if n in size)



def sample_order(binpath, layout, renderer, objects):
    """b845 P4_LAYOUT=FILE ("weight function" lines, tools/pc_sample.py order): linker script lines that put the sampled
    renderer functions and the game objects holding sampled functions first, hottest per KB first, so the code a frame
    runs lies together (16 KB i-cache, 2 ways, 128 sets). Game objects move whole: they have one .text each."""
    weight = {f: float(w) for w, f in (line.split() for line in Path(layout).read_text().splitlines() if line.strip())}
    items = []
    size = {}
    for line in run(binpath / "psp-objdump.exe", "-h", renderer).splitlines():
        f = line.split()
        if len(f) > 3 and f[0].isdigit() and f[1].startswith(".text."):
            size[f[1][6:]] = int(f[2], 16)
    items += [(weight[n] / max(64, s), s, f"*{renderer.name}(.text.{n})") for n, s in size.items() if n in weight]
    for i in range(0, len(objects), 100):
        name, total = None, {}
        for line in run(binpath / "psp-nm.exe", "-A", "-S", "--defined-only", *objects[i:i + 100]).splitlines():
            head, _, rest = line.rpartition(".o:")
            f = rest.split()
            if len(f) == 4 and f[2] in "tTwW":
                t = total.setdefault(Path(head + ".o").name, [0, 0])
                t[0] += int(f[1], 16)
                t[1] += weight.get(f[3], 0) if f[3] not in size else 0
        items += [(w / max(64, s), s, f"*{n}(.text)") for n, (s, w) in total.items() if w]
    items.sort(reverse=True)
    print(f"layout: {len(items)} sampled functions and objects, {sum(i[1] for i in items) >> 10} KB, put first", flush=True)
    return "".join(f"    {i[2]}\n" for i in items)


def check_static_pack(path):
    """b771: refuse a p4static.bin the runtime would reject (b764-b769 ship folders carried a v2 pack, so the PSP ran
    with no pack and nobody noticed). The version must match P4ST_VERSION in port/static_pack.h."""
    if not path.is_file():
        return
    want = int(re.search(r"P4ST_VERSION = (\d+)", (ROOT / "port/static_pack.h").read_text())[1])
    magic, version = struct.unpack("<2I", path.read_bytes()[:8]) if path.stat().st_size >= 8 else (0, 0)
    if version != want:
        raise SystemExit(f"{path}: p4static.bin version {version}, the runtime reads version {want} "
                         "(tools/psp_static_pack.py, or pass --asset-packs build/ship_pack_b770)")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / "build" / "psplink_diag")
    parser.add_argument("--release", action="store_true", help="Build an XMB release without hardware profiling")
    parser.add_argument("--light", action="store_true", help="b868: the release code with frame / field pass counters (port/light_prof.h), for PSPLink")
    parser.add_argument("--asset-packs", type=Path, help="Directory containing p4strips.bin, p4clut.bin, p4static.bin and optional p4sprite.bin")
    args = parser.parse_args()
    args.release |= args.light
    if args.asset_packs and not all((args.asset_packs / name).is_file() for name in ("p4strips.bin", "p4clut.bin", "p4static.bin")):
        parser.error("--asset-packs requires p4strips.bin, p4clut.bin and p4static.bin")
    sdkroot = Path(os.environ["PSPDEV"])
    binpath, sdk = sdkroot / "bin", sdkroot / "psp" / "sdk"
    base = ROOT / "build" / "psp"
    destination = args.out.resolve()
    build_number = int(re.search(r"^#define BUILD (\d+)$", (ROOT / "port/main.c").read_text(), re.M)[1])
    out = Path(tempfile.mkdtemp(prefix="p3f-hwdbg-"))
    print(f"Staging network objects in {out}", flush=True)
    stage = out / "objects"
    stage.mkdir()
    original_objects = [ROOT / "build" / "obj" / Path(line.strip().strip('"')).name
                        for line in (base / "objects.rsp").read_text().splitlines() if line.strip()]
    inputs = list(original_objects)
    inputs += [base / name for name in ("stubs.o", "reasm.o", "image.ld", "symbols.ld")]
    with ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(lambda path: shutil.copyfile(path, stage / path.name), inputs))
    print(f"Staged {len(inputs)} inputs; compiling diagnostic entry and renderer", flush=True)
    gp = find_gp(load()[0]) + K
    flags = [os.environ.get("P4_PORT_OPT", "-O2"), "-g", "-G0", "-D_PSP_FW_VERSION=600",  # P4_PORT_OPT=-Os: b241 instruction-cache experiment
             f"-DP4_GP={gp:#x}u", f"-DP4_K={K:#x}u", f"-DP4_IMAGE={PSP_IMAGE:#x}u", f"-DP4_SKIN_CODE={skin_code_hash():#x}u",
             f"-I{sdk / 'include'}", f"-I{ROOT / 'port'}"]
    if not args.release:
        flags.append("-DP4_HW_PROFILE=1")
    if args.light:
        flags.append("-DP4_LIGHT_PROF=1")
    # b606 P4_PGO: the renderer (rwsky.c) laid out from an execution profile. gen: counters (poke p4_pgo_dump on the PSP
    # writes ms0 rwsky.gcda); use: compile with tools/pgo/rwsky.gcda (or P4_PGO_FILE). Unset: as before. Growing
    # transformations stay off: the instruction cache is 16 KB and the frame's misses are its size.
    pgo = os.environ.get("P4_PGO", "")
    pgo_flags = []
    # GCC names a static function in the profile by the source path and the dump name: the default dump name holds this
    # build's random folder, and then no static function finds its counters (698 of 900). Source path: the same machine's.
    pgo_name = ["-dumpdir", "p4pgo-", "-dumpbase", "rwsky.c", "-dumpbase-ext", ".c"]
    if pgo == "gen":
        pgo_flags = [*pgo_name, "-fprofile-arcs", "-fprofile-update=single", "-fprofile-info-section=p4_gcov_info", "-DP4_PGO_GEN=1"]
        flags.append("-DP4_PGO_MAIN=1")
    elif pgo == "use":
        profile = Path(os.environ.get("P4_PGO_FILE", ROOT / "tools" / "pgo" / "rwsky.gcda"))
        if not profile.is_file():
            raise FileNotFoundError(profile)
        shutil.copyfile(profile, out / "p4pgo-rwsky.gcda") # where -fprofile-use looks: dump name, working folder (the compile runs in out)
        pgo_flags = [*pgo_name, "-DP4_PGO_USE=1", "-fprofile-use", "-ffunction-sections", "-fno-dwarf2-cfi-asm", "-mno-explicit-relocs", "-fprofile-correction", "-Wmissing-profile",  # no path: GCC takes one as a folder; rwsky.gcda lies by the object
                     # function sections: a function and its cold part stay neighbours (a branch reaches 128 KB); dwarf2 cfi: the
                     # assembler refuses the split functions' frame directives
                     "-Wcoverage-mismatch", "-Wno-error=coverage-mismatch", "-fno-unroll-loops", "-fno-peel-loops", "-fno-tracer", "-fno-vpt", "-freorder-blocks-and-partition", "-fno-inline-functions",
                     "-fno-ipa-cp-clone", "-fno-split-loops", "-fno-unswitch-loops", "-fno-tree-vectorize", "-fno-tree-loop-distribute-patterns"]
    elif pgo:
        raise SystemExit("P4_PGO is gen or use")
    layout = os.environ.get("P4_LAYOUT", "")  # b845: see sample_order
    if layout and pgo:
        raise SystemExit("P4_LAYOUT and P4_PGO are two ways to order the renderer: choose one")
    if layout:
        pgo_flags = ["-DP4_PGO_USE=1", "-ffunction-sections"]  # the define: P4_HOT names no section
    source_hashes = {}
    for name in PORT:
        source_path = ROOT / "port" / f"{name}.c"
        source_hashes[str(source_path.relative_to(ROOT))] = hashlib.sha256(source_path.read_bytes()).hexdigest()
        command = [binpath / "psp-gcc.exe", *flags, *(pgo_flags if name == "rwsky" else []), "-c", ROOT / "port" / f"{name}.c", "-o", out / f"{name}.o"]
        if pgo == "use" and name == "rwsky": # say what the profile covered: a profile that is not found changes nothing, silently
            r = subprocess.run([str(c) for c in command], capture_output=True, text=True, errors="replace", cwd=out)
            missing = r.stderr.count("not found in profile")
            if r.returncode or "count data file not found" in r.stderr:
                raise SystemExit(f"profile-guided build failed:\n{r.stderr[-3000:]}")
            from psp_reloc_pairs import orphans
            total, bad, _ = orphans(out / "rwsky.o")
            (out / 'pgo_warnings.txt').write_text(r.stderr) # which functions lost their counters
            if bad:
                raise SystemExit(f"{bad} of {total} HI16 relocations lost their LO16: the PSP would relocate them wrong (psp_reloc_pairs.py)")
            print(f"profile: {missing} functions without counters, {r.stderr.count('may be out of date')} on other lines since (counters used), "
                  f"{r.stderr.count('does not match its profile')} with another control flow (counters dropped)", flush=True)
        else:
            run(*command)
    for name in PORT_ASM:
        source_path = ROOT / "port" / f"{name}.S"
        source_hashes[str(source_path.relative_to(ROOT))] = hashlib.sha256(source_path.read_bytes()).hexdigest()
        run(binpath / "psp-gcc.exe", *flags, "-c", source_path, "-o", out / f"{name}.o")
    # The retail image and $gp retain their runtime addresses. Relocated symbols
    # use offsets from the expected PRX text base; main refuses another base.
    link_script = (sdk / "lib" / "linkfile.prx").read_text()
    assert link_script.count("  _end = .;") == 1
    link_script = link_script.replace("  _end = .;",
        f"  .p4image {PSP_IMAGE - LOAD_BASE:#x} (NOLOAD) : {{ *(.p4image) }}\n  _end = .;")
    if pgo == "use" and os.environ.get("P4_PGO_ORDER", "1") != "0": # 0: the SDK script's order, for an A/B
        script = "    *(.text .stub .text.* .gnu.linkonce.t.*)"
        assert link_script.count(script) == 1
        link_script = link_script.replace(script, pgo_order(binpath, out / "rwsky.o") + script)
    if layout:
        from psp_reloc_pairs import orphans
        total, bad, _ = orphans(out / "rwsky.o")
        if bad:
            raise SystemExit(f"{bad} of {total} HI16 relocations lost their LO16 (psp_reloc_pairs.py)")
        script = "    *(.text .stub .text.* .gnu.linkonce.t.*)"
        assert link_script.count(script) == 1
        link_script = link_script.replace(script, sample_order(binpath, layout, out / "rwsky.o", [stage / path.name for path in original_objects]) + script)
    (stage / "linkfile.prx").write_text(link_script)
    symbols = correct_retail_data_symbols((stage / "symbols.ld").read_text())  # Rush/Stop anchor (persona4-portable 1d0ceec)
    symbols = re.sub(r"= (0x[0-9a-f]+);", lambda m: f"= {int(m[1], 16) - LOAD_BASE:#x};", symbols)
    (stage / "symbols.ld").write_text(symbols)
    # b883 skin_pack.h overrides RpGeometryStreamRead and calls the retail body. A reasm.o from before it calls its own body
    # under the name p4r_: the calls go to the port's, the body keeps the name (psp_link.py does it for a new reasm.o).
    reasm = run(binpath / "psp-nm.exe", stage / "reasm.o")
    if not re.search(r" U func_003c30b0$", reasm, re.M):
        at = re.search(r"^(\w+) T p4r_003c30b0$", reasm, re.M)[1]
        run(binpath / "psp-objcopy.exe", "--redefine-sym", "p4r_003c30b0=func_003c30b0", "--weaken-symbol=func_003c30b0", stage / "reasm.o")
        run(binpath / "psp-objcopy.exe", "--add-symbol", f"p4r_003c30b0=.text:0x{at},global,function", stage / "reasm.o")
    objects = [stage / path.name for path in original_objects]
    for path in objects:
        if not path.is_file():
            raise FileNotFoundError(path)
    rsp = out / "objects.rsp"
    rsp.write_text("".join('"' + p.as_posix() + '"\n' for p in objects), encoding="utf-8")
    elf = out / "p4.elf"
    port = [out / f"{name}.o" for name in (*PORT, *PORT_ASM)] + [crash_prx_object(binpath, sdk, out)]  # b495
    wraps = ["sdkSpriteRequestLoad", "sceGuGetMemory", "sceGuDrawArray", "sceGeListUpdateStallAddr", "func_00397c40",
             "malloc", "calloc", "realloc", "memalign", "free",  # b166 memory census (main.c), as psp_link
             "func_003e22c0", "func_003e1ff0",  # b587 RenderWare resource arena (rwsky.c)
             "sceKernelSleepThread", "sceKernelSleepThreadCB",  # b416 ee.c: every sleep in the watchdog's ring
             "sdkClumpCreateBuckets"]  # b880 a model is ready (skin_fetch.h)
    if args.light:
        wraps += ["sceIoRead",  # b878 every read (frame_log.h)
                  "H_Cdvd_AcquireDirectory", "mdlCreateModelObjectFromResource", "mdlAdvanceAuxLoad", "func_003c2630",
                  "func_003c00e0", "btlUnitReleaseModel", "mdlDestroyModelObject"]  # b879 a model's life (skin_trace.h)
    if not args.release:
        wraps += ["mdlQueueModelForDraw", "mdlComputeIndexedAttachMatrix", "qsort",
                  "mdlEffectFlushWithTable", "mdlEffectAdvanceAndFlushWithTable",
                  "FldResource_QueueDrawCallbacks", "FldResource_QueueDrawCallbacksPrimary",
                  "FldResource_QueueDrawCallbacksSecondary", "PrimAllocQueueNode", "PrimAppendNode",
                  "func_003d5bc0", "func_003d5e40", "func_003d5e90", "func_003d5840", "func_003e9680",
                  "p4r_003ed7e0", "func_003e9cb0", "mdlEffectListInvokeEach",  # b263 frame sync, RwFrameTransform
                  "func_003e9700", "p4r_003e9700", "func_003bfae0", "RwCameraFrustumTestSphere",  # b567 shadow walk timing (shadow_capsules.h)
                  "func_00394d70", "func_00394e70", "FldFrame_RaycastFieldWorlds", "FldFrame_RaycastSelectedWorld",  # b464 collision
                  "mdlEffectListSetUniformScale", "mdlEffectListReleaseHandles", "mdlEffectListRefreshHandles",
                  "mdlSetWrapperValue", "mdlClearWrapperHandle", "mdlRefreshSecondaryEffect", "mdlHasActiveMode",  # b475
                  "mdlEffectAdvanceEmitter", "ParticleUpdateScaled", "mdlEffectCommitChild", "mdlEffectUpdateChildData",  # b477
                  "mdlEffectSampleKeyState", "mdlEffectUpdateParticleTrail"]  # b479  # b358 RwFrameGetLTM: bone frame census (hanim.h)
        wraps += [f"sceGu{name}" for name in (  # b431 gu census (rwsky.c gu_census_report)
            "Enable", "Disable", "StencilFunc", "StencilOp", "AlphaFunc", "DepthMask", "DepthFunc", "PixelMask",
            "FrontFace", "BlendFunc", "TexFunc", "TexFilter", "TexWrap", "TexMode", "TexImage", "TexFlush", "TexSync",
            "SetMatrix", "Scissor")]
    marks = []  # b518: empty labels around the game's objects, for main.c's memstat game/port split
    for mark in ("p4_game_text_begin", "p4_game_text_end"):
        (out / f"{mark}.S").write_text(f".text\n.globl {mark}\n{mark}:\n", encoding="utf-8")
        run(binpath / "psp-gcc.exe", "-c", out / f"{mark}.S", "-o", out / f"{mark}.o")
        marks.append(out / f"{mark}.o")
    run(binpath / "psp-gcc.exe", "-G0", f"-L{sdk / 'lib'}", "-Wl,-zmax-page-size=128",
        f"-specs={sdk / 'lib' / 'prxspecs'}", f"-Wl,-q,-T{(stage / 'linkfile.prx').as_posix()}",
        "-Wl,--allow-multiple-definition", *[f"-Wl,--wrap={name}" for name in wraps],
        *port, sdk / "lib" / "prxexports.o", marks[0],
        stage / "stubs.o", stage / "reasm.o", f"@{rsp.as_posix()}", marks[1], stage / "symbols.ld", *(["-lgcov"] if pgo == "gen" else []), *LIB_FLAGS, "-o", elf)
    run(binpath / "psp-fixup-imports.exe", elf)
    print(f"Validated {check_import_ranges(elf)} PSP import libraries", flush=True)
    nm = run(binpath / "psp-nm.exe", elf)
    image = next(int(p[0], 16) for p in (line.split() for line in nm.splitlines())
                 if len(p) == 3 and p[2] == "p4_image")
    assert image + LOAD_BASE == PSP_IMAGE, f"data image moved: {image:#x}"
    run(binpath / "psp-prxgen.exe", elf, out / "p4.prx")
    data, strings = build(elf=elf, load_base=LOAD_BASE)
    data_name = "p4data.bin" if args.release and not args.light else "p4data.hwdbg.bin"
    (out / data_name).write_bytes(data)
    (out / "p4str.bin").write_bytes(struct.pack(f"<{len(strings)}I", *strings))
    assert (out / "p4str.bin").read_bytes() == (base / "p4str.bin").read_bytes()
    title = f"Persona 4 b{build_number}" if args.release else f"Persona 4 HW Debug b{build_number}"
    run(binpath / "mksfoex.exe", "-d", "MEMSIZE=1", title, out / "PARAM.SFO")
    run(binpath / "pack-pbp.exe", out / "EBOOT.PBP", out / "PARAM.SFO", *pbp_icons(), "NULL", out / "p4.prx", "NULL")
    print(run(binpath / "psp-size.exe", elf).strip())
    destination.mkdir(parents=True, exist_ok=True)
    artifacts = ["p4.elf", "p4.prx", "EBOOT.PBP", data_name, "p4str.bin"]
    packs = [args.asset_packs / name for name in ("p4strips.bin", "p4clut.bin")] if args.asset_packs else [ROOT / "build/psp_dist/PSP/GAME/P4/p4strips.bin"]
    asset_root = args.asset_packs or ROOT / "build/psp_dist/PSP/GAME/P4"
    packs += [asset_root / "p4static.bin", asset_root / "p4sprite.bin"]
    check_static_pack(asset_root / "p4static.bin")
    for pack in packs:
        if pack.is_file():
            shutil.copyfile(pack, out / pack.name)
            artifacts.append(pack.name)
    for name in artifacts:
        shutil.copyfile(out / name, destination / name)
    for path in (ROOT / "port").glob("*.h"):
        source_hashes[str(path.relative_to(ROOT))] = hashlib.sha256(path.read_bytes()).hexdigest()
    manifest = {"build": build_number, "release": args.release, "source_sha256": source_hashes,
                "object_sha256": {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in original_objects}, "artifact_sha256": {
        name: hashlib.sha256((destination / name).read_bytes()).hexdigest()
        for name in artifacts}}
    (destination / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"Diagnostic output: {destination}")


if __name__ == "__main__":
    main()
