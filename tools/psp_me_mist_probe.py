#!/usr/bin/env python
"""Build the isolated Scratchpad + Media Engine MIST hardware probe.

Copy EBOOT.PBP to ms0:/PSP/GAME/P4MIST/ or run mist.prx over PSPLink.
Results: ms0:/PSP/GAME/P4MIST/mist.log and PSPLink stdout.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import tempfile

ROOT = Path(__file__).resolve().parent.parent


if 'PSPDEV' not in os.environ:  # psp_link reads it at import
    raise SystemExit('Set PSPDEV to the compiler root.')
from psp_link import run, check_import_ranges


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', type=Path, default=ROOT / 'build/me_mist_probe')
    args = parser.parse_args()
    dev = Path(os.environ['PSPDEV'])
    sdk, binaries = dev / 'psp/sdk', dev / 'bin'
    source = ROOT / 'port/me_mist_probe.c'
    stub = ROOT / 'port/me_mist_kubridge.S'
    with tempfile.TemporaryDirectory(prefix='p4-mist-build-') as temporary:
        work = Path(temporary)
        run(binaries / 'psp-gcc.exe', '-O2', '-G0', '-Wall', '-Wextra', '-Werror',
            '-D_PSP_FW_VERSION=600', f'-I{sdk / "include"}', '-c', source, '-o', work / 'probe.o')
        run(binaries / 'psp-gcc.exe', '-G0', '-D_PSP_FW_VERSION=600', f'-I{sdk / "include"}',
            '-c', stub, '-o', work / 'kubridge.o')
        elf = work / 'probe.elf'
        run(binaries / 'psp-gcc.exe', '-G0', f'-L{sdk / "lib"}', '-Wl,-zmax-page-size=128',
            f'-specs={sdk / "lib/prxspecs"}', f'-Wl,-q,-T{sdk / "lib/linkfile.prx"}',
            work / 'probe.o', work / 'kubridge.o', sdk / 'lib/prxexports.o',
            '-lpspsascore', '-lpspaudiocodec', '-Wl,-u,sceUtilityGetSystemParamInt', '-lpsputility',
            '-lpspaudio', '-lpspgu', '-lpspdisplay', '-lpspdebug', '-lpspge', '-lpspctrl', '-lpsppower', '-o', elf)
        run(binaries / 'psp-fixup-imports.exe', elf)
        check_import_ranges(elf)
        run(binaries / 'psp-prxgen.exe', elf, work / 'mist.prx')
        mksfo = binaries / 'mksfoex.exe' if (binaries / 'mksfoex.exe').exists() else binaries / 'mksfo.exe'
        run(mksfo, '-d', 'MEMSIZE=1', 'P4 MIST Probe', work / 'PARAM.SFO')
        run(binaries / 'pack-pbp.exe', work / 'EBOOT.PBP', work / 'PARAM.SFO',
            'NULL', 'NULL', 'NULL', 'NULL', 'NULL', work / 'mist.prx', 'NULL')
        args.out.mkdir(parents=True, exist_ok=True)
        artifacts = ['probe.elf', 'mist.prx', 'EBOOT.PBP']
        for name in artifacts:
            shutil.copyfile(work / name, args.out / name)
        manifest = {
            'source_sha256': {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
                              for p in [source, stub, Path(__file__).resolve()]},
            'artifact_sha256': {name: hashlib.sha256((args.out / name).read_bytes()).hexdigest()
                                for name in artifacts}}
        (args.out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(args.out.resolve())


if __name__ == '__main__':
    main()
