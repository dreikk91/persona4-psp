"""Source-build integrity, cache recovery and launch-only installation checks."""
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import psp_build as builder
from psp_prepare import prepare, _hide_child_windows
from psp_prepare_release import copy_toolchain, source_package


def release_fixture(folder, build=164):
    folder.mkdir(parents=True, exist_ok=True)
    prx = b'locally generated PRX'
    pbp = b'\0PBP' + struct.pack('<I8I', 0x10000, *([40] * 7 + [40 + len(prx)])) + prx
    for name, data in {'EBOOT.PBP': pbp, 'p4.prx': prx, 'p4.elf': b'ELF',
                       'p4data.bin': b'data', 'p4str.bin': b'strings', 'p4static.bin': b'static pack'}.items():
        (folder / name).write_bytes(data)
    builder.save_json(folder / 'manifest.json', dict(build=build, release=True,
                     artifact_sha256={n: builder.digest(folder / n) for n in builder.ARTIFACTS}))


class SourceBuildTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.folder = Path(self.temp.name)
        self.bundle = self.folder / 'package'; self.bundle.mkdir()
        source = self.bundle / 'source/port/main.c'
        source.parent.mkdir(parents=True); source.write_text('#define BUILD 164\n')
        self.archive = self.folder / 'upstream.zip'
        with zipfile.ZipFile(self.archive, 'w') as archive:
            archive.writestr(f'Persona4-Decompilation-{builder.UPSTREAM_COMMIT}/src/test.c', 'source')
        self.config = dict(version=2, mode='source-build', build=164, audio_streams=17322, movies=21,
                           source_sha256={'port/main.c': builder.digest(source)},
                           upstream=dict(commit=builder.UPSTREAM_COMMIT, url=builder.UPSTREAM_URL,
                                         tree_sha256=builder.tree_digest(self.archive)))
        builder.save_json(self.bundle / 'prepare.json', self.config)
        self.iso = self.folder / 'game.iso'; self.iso.write_bytes(b'original ELF fixture')
        self.cache = self.folder / 'cache with spaces'

    def invoke(self):
        return builder.build_eboot(self.iso, self.bundle, cache=self.cache, archive=self.archive)

    def fake_stage(self, workspace, name, args, env, log):
        if name == 'psp_census.py':
            census = workspace / 'build/census'; census.mkdir()
            (census / 'failed_compile.txt').write_text('\n')
        if name == 'psp_hw_debug.py':
            release_fixture(Path(args[-1]))

    def build_mocks(self):
        # Keep mock lifetimes explicit so failures cannot leak into later tests.
        from contextlib import ExitStack
        stack = ExitStack()
        stack.enter_context(patch.object(builder, 'RETAIL_SHA1', hashlib.sha1(self.iso.read_bytes()).hexdigest()))
        stack.enter_context(patch.object(builder, 'find_pspdev', return_value=self.folder))
        stack.enter_context(patch.object(builder, 'toolchain_identity', return_value={'sha256': 'toolchain', 'gcc': 'test'}))
        stack.enter_context(patch('extract_elf.extract', return_value=self.iso.read_bytes()))
        return stack

    def test_cache_rechecks_artifacts_and_rebuilds_corruption(self):
        with self.build_mocks(), patch.object(builder, 'run_stage', side_effect=self.fake_stage) as stage:
            release = self.invoke()
            self.assertEqual(stage.call_count, 9)
            calls = {call.args[1]: call.args[2] for call in stage.call_args_list}
            self.assertIn('--static', calls['psp_strips.py'])
            self.assertEqual(calls['psp_clut.py'], ['--iso', self.iso.resolve()])
            self.assertEqual(calls['psp_static_pack.py'], ['--iso', self.iso.resolve()])
            self.assertEqual(calls['psp_icons.py'], ['--iso', self.iso.resolve()])
            self.assertIn('--asset-packs', calls['psp_hw_debug.py'])
            self.assertEqual(self.invoke(), release)
            self.assertEqual(stage.call_count, 9)
            (release / 'p4data.bin').write_bytes(b'corruption')
            self.invoke()
            self.assertEqual(stage.call_count, 18)
            self.assertEqual((release / 'p4data.bin').read_bytes(), b'data')

    def test_optional_strip_pack_is_checked_and_unknown_artifacts_are_rejected(self):
        release = self.folder / 'release'
        release_fixture(release)
        manifest = builder.validate_result(release, 164)
        (release / 'p4strips.bin').write_bytes(b'local strip pack')
        manifest['artifact_sha256']['p4strips.bin'] = builder.digest(release / 'p4strips.bin')
        builder.save_json(release / 'manifest.json', manifest)
        builder.validate_result(release, 164)
        (release / 'p4clut.bin').write_bytes(b'local CLUT pack')
        manifest['artifact_sha256']['p4clut.bin'] = builder.digest(release / 'p4clut.bin')
        builder.save_json(release / 'manifest.json', manifest)
        builder.validate_result(release, 164)
        (release / 'p4clut.bin').write_bytes(b'corruption')
        with self.assertRaisesRegex(ValueError, 'hash mismatch: p4clut.bin'):
            builder.validate_result(release, 164)
        (release / 'p4clut.bin').write_bytes(b'local CLUT pack')
        (release / 'p4strips.bin').write_bytes(b'corruption')
        with self.assertRaisesRegex(ValueError, 'hash mismatch: p4strips.bin'):
            builder.validate_result(release, 164)
        manifest['artifact_sha256']['unexpected.bin'] = '0' * 64
        builder.save_json(release / 'manifest.json', manifest)
        with self.assertRaisesRegex(ValueError, 'manifest is incomplete'):
            builder.validate_result(release, 164)

    def test_build_tools_bring_what_they_import(self):
        """the players' workspace holds only BUILD_TOOLS: a tool imported at the top of one has to be in it"""
        import ast
        tools = Path(builder.__file__).parent
        for name in builder.BUILD_TOOLS:
            for node in ast.parse((tools / f'{name}.py').read_text(encoding='utf-8')).body:
                for module in [a.name for a in node.names] if isinstance(node, ast.Import) else [node.module] if isinstance(node, ast.ImportFrom) else []:
                    if (tools / f'{module}.py').is_file():
                        self.assertIn(module, builder.BUILD_TOOLS, name)

    def test_changed_source_is_rejected_before_compiler(self):
        (self.bundle / 'source/port/main.c').write_text('changed')
        with patch.object(builder, 'find_pspdev') as compiler:
            with self.assertRaisesRegex(ValueError, 'incomplete or changed'):
                self.invoke()
            compiler.assert_not_called()

    def test_changed_host_optimizer_is_rejected_before_compiler(self):
        helper = self.bundle / 'helpers/p4meshopt.dll'
        helper.parent.mkdir()
        helper.write_bytes(b'optimizer fixture')
        self.config['host_helpers_sha256'] = {'helpers/p4meshopt.dll': builder.digest(helper)}
        builder.save_json(self.bundle / 'prepare.json', self.config)
        helper.write_bytes(b'changed')
        with patch.object(builder, 'find_pspdev') as compiler:
            with self.assertRaisesRegex(ValueError, 'optimizer helper'):
                self.invoke()
            compiler.assert_not_called()

    def test_wrong_executable_is_rejected_before_compiler(self):
        with patch('extract_elf.extract', return_value=b'wrong'), patch.object(builder, 'find_pspdev') as compiler:
            with self.assertRaisesRegex(ValueError, 'Unsupported executable'):
                self.invoke()
            compiler.assert_not_called()

    def test_failed_compile_cannot_leave_a_reusable_result(self):
        with self.build_mocks(), patch.object(builder, 'run_stage', side_effect=RuntimeError('compile failed')):
            with self.assertRaisesRegex(RuntimeError, 'compile failed'):
                self.invoke()
        self.assertFalse(list(self.cache.rglob('ready.json')))
        self.assertFalse(list(self.cache.rglob('EBOOT.PBP')))

    def test_pbp_requires_the_matching_embedded_prx(self):
        release = self.folder / 'release'; release_fixture(release)
        pbp = release / 'EBOOT.PBP'; data = bytearray(pbp.read_bytes()); data[-1] ^= 1; pbp.write_bytes(data)
        manifest = json.loads((release / 'manifest.json').read_text())
        manifest['artifact_sha256']['EBOOT.PBP'] = builder.digest(pbp)
        builder.save_json(release / 'manifest.json', manifest)
        with self.assertRaisesRegex(ValueError, 'matching PRX'):
            builder.validate_result(release, 164)

    def test_archive_paths_cannot_escape_the_workspace(self):
        with zipfile.ZipFile(self.archive, 'w') as archive:
            archive.writestr(f'Persona4-Decompilation-{builder.UPSTREAM_COMMIT}/../../outside', 'bad')
        with self.assertRaisesRegex(ValueError, 'Unsafe package path'):
            builder.extract_upstream(self.archive, self.folder / 'workspace')
        self.assertFalse((self.folder / 'outside').exists())

    def test_probe_archive_is_not_extracted(self):
        top = f'Persona4-Decompilation-{builder.UPSTREAM_COMMIT}'
        with zipfile.ZipFile(self.archive, 'w') as archive:
            archive.writestr(f'{top}/docs/probe_archive/x' + 'y' * 120 + '.json', '{}')
            archive.writestr(f'{top}/docs/sky2/a.json', '{}')
        builder.extract_upstream(self.archive, self.folder / 'workspace')
        self.assertTrue((self.folder / 'workspace/docs/sky2/a.json').exists())
        self.assertFalse((self.folder / 'workspace/docs/probe_archive').exists())

    def test_build_only_installs_consistent_files_without_media_or_complete_marker(self):
        release = self.folder / 'release'; release_fixture(release)
        manifest = builder.validate_result(release, 164)
        for name in ('p4strips.bin', 'p4clut.bin', 'p4static.bin', 'p4sprite.bin'):
            (release / name).write_bytes(name.encode())
            manifest['artifact_sha256'][name] = builder.digest(release / name)
        builder.save_json(release / 'manifest.json', manifest)
        with patch('psp_prepare.inspect_disc', return_value=([], None, None)), \
             patch.object(builder, 'build_eboot', return_value=release), \
             patch('psp_audio.catalogue') as catalogue, patch('psp_video.movies') as movies:
            result = prepare(self.iso, self.folder / 'output', self.bundle, build_only=True)
            catalogue.assert_not_called(); movies.assert_not_called()
            self.assertEqual((result / 'EBOOT.PBP').read_bytes(), (release / 'EBOOT.PBP').read_bytes())
            for name in ('p4strips.bin', 'p4clut.bin', 'p4static.bin', 'p4sprite.bin'):
                self.assertEqual((result / name).read_bytes(), (release / name).read_bytes())
            self.assertTrue((result / 'build_manifest.json').exists())
            self.assertFalse((result / 'installation.json').exists())
            identity = json.loads((self.folder / 'output/.p4-work/state.json').read_text())
            self.assertEqual(identity['source_config_sha256'], builder.digest(self.bundle / 'prepare.json'))
            marker = result / 'installation.json'
            marker.write_text('existing complete installation marker')
            prepare(self.iso, self.folder / 'output', self.bundle, build_only=True)
            self.assertEqual(marker.read_text(), 'existing complete installation marker')
            bare = self.folder / 'bare'  # b632: packs off installs only the launch files
            result = prepare(self.iso, bare, self.bundle, build_only=True, packs=False)
            self.assertFalse([n for n in ('p4strips.bin', 'p4clut.bin', 'p4static.bin', 'p4sprite.bin') if (result / n).exists()])
            self.assertEqual(sorted(json.loads((result / 'build_manifest.json').read_text())['files']),
                             ['EBOOT.PBP', 'p4data.bin', 'p4str.bin'])

    def test_player_pictures_go_into_the_installed_eboot_only(self):
        from PIL import Image
        release = self.folder / 'release'; release_fixture(release)
        picture = self.folder / 'my icon.jpg'; Image.new('RGB', (288, 160), (10, 20, 30)).save(picture)
        output = self.folder / 'output'
        with patch('psp_prepare.inspect_disc', return_value=([], None, None)), \
             patch.object(builder, 'build_eboot', return_value=release):
            result = prepare(self.iso, output, self.bundle, build_only=True, icon0=picture)
            eboot = (result / 'EBOOT.PBP').read_bytes()
            offsets = list(struct.unpack_from('<8I', eboot, 8)) + [len(eboot)]
            self.assertEqual(Image.open(io.BytesIO(eboot[offsets[1]:offsets[2]])).size, (144, 80))
            self.assertEqual(eboot[offsets[6]:offsets[7]], b'locally generated PRX')
            self.assertEqual((release / 'EBOOT.PBP').read_bytes()[:8], eboot[:8])  # the cached build is untouched
            self.assertNotEqual((release / 'EBOOT.PBP').read_bytes(), eboot)
            manifest = json.loads((result / 'build_manifest.json').read_text())
            self.assertEqual(manifest['files']['EBOOT.PBP'], builder.digest(result / 'EBOOT.PBP'))
            prepare(self.iso, output, self.bundle, build_only=True)  # no pictures now: same folder, the built EBOOT
            self.assertEqual((result / 'EBOOT.PBP').read_bytes(), (release / 'EBOOT.PBP').read_bytes())
            with self.assertRaises(ValueError):
                prepare(self.iso, output, self.bundle, build_only=True, pic1=self.iso)  # not a picture

    def test_source_payload_contains_no_game_binaries_or_recipe(self):
        root = Path(__file__).resolve().parent.parent
        config = source_package(root, self.bundle)
        self.assertEqual(config['mode'], 'source-build')
        self.assertNotIn('words', config)
        self.assertNotIn('eboot_sha256', config)
        self.assertFalse((self.bundle / 'P4').exists())
        source = self.bundle / 'source'
        self.assertTrue(all(path.suffix in ('.c', '.h', '.S', '.py')  # no artwork: psp_icons.py makes it from the ISO
                            for path in source.rglob('*') if path.is_file()))
        builder.verify_payload(self.bundle, config)

    def test_bundled_toolchain_keeps_provenance_without_local_install_paths(self):
        compiler = self.folder / 'maintainer tools'; compiler.mkdir()
        posix = compiler.as_posix()
        original = ('GCC 15.2.0; source snapshot abc123\n' + str(compiler) + '\n' +
                    posix + '\n/' + posix[0].lower() + posix[2:] + '/psp\n')
        (compiler / 'BUILDINFO.txt').write_text(original, encoding='utf-8')
        (compiler / 'compiler.exe').write_bytes(b'compiler')
        plugins = compiler / 'lib/bfd-plugins'; plugins.mkdir(parents=True)
        for name in ('libdep.a', 'libdep.la', 'valid.dll'):
            (plugins / name).write_bytes(b'plugin fixture')
        target = self.bundle / 'toolchain/pspdev'
        copy_toolchain(compiler, target)
        self.assertEqual((target / 'BUILDINFO.txt').read_text(encoding='utf-8'),
                         'GCC 15.2.0; source snapshot abc123\n${PSPDEV}\n${PSPDEV}\n${PSPDEV}/psp\n')
        self.assertEqual((compiler / 'BUILDINFO.txt').read_text(encoding='utf-8'), original)
        self.assertEqual((target / 'compiler.exe').read_bytes(), b'compiler')
        self.assertEqual([p.name for p in (target / 'lib/bfd-plugins').iterdir()], ['valid.dll'])
        self.assertTrue((plugins / 'libdep.a').is_file())

    def test_bundled_compiler_wins_over_environment_unless_explicitly_selected(self):
        bundled = self.bundle / 'toolchain/pspdev'
        other = self.folder / 'other SDK'
        for compiler in (bundled, other):
            (compiler / 'bin').mkdir(parents=True)
            for name in builder.TOOLS:
                (compiler / 'bin' / (name + '.exe')).touch()
            (compiler / 'psp/sdk/lib').mkdir(parents=True)
            (compiler / 'psp/sdk/lib/linkfile.prx').touch()
        with patch.dict(os.environ, {'PSPDEV': str(other)}):
            self.assertEqual(builder.find_pspdev(self.bundle), bundled.resolve())
            self.assertEqual(builder.find_pspdev(self.bundle, other), other.resolve())

    def test_compiler_download_is_verified_extracted_once_and_cleaned(self):
        import io
        payload = io.BytesIO()
        with zipfile.ZipFile(payload, 'w') as archive:
            archive.writestr('pspdev/bin/psp-gcc.exe', 'gcc')
        data = payload.getvalue()
        url = 'https://github.com/dreikk91/persona4-psp/releases/download/toolchain-gcc15.2/pspdev.zip'
        config = dict(reference=dict(recommended_toolchain=dict(url=url, archive_sha256='0' * 64)))
        root = builder.prepare_cache(self.cache)
        with patch('urllib.request.urlopen', return_value=io.BytesIO(data)):
            with self.assertRaises(RuntimeError):
                builder.download_toolchain(root, config)
        self.assertFalse((root / 'toolchain').exists())
        config['reference']['recommended_toolchain']['archive_sha256'] = hashlib.sha256(data).hexdigest()
        with patch('urllib.request.urlopen', return_value=io.BytesIO(data)) as fetch:
            compiler = builder.download_toolchain(root, config)
            self.assertEqual(builder.download_toolchain(root, config), compiler)
        fetch.assert_called_once()
        self.assertEqual((compiler / 'bin/psp-gcc.exe').read_text(), 'gcc')
        builder.clean_cache(self.cache, include_downloads=True)
        self.assertFalse((root / 'toolchain').exists())


class CertificateFallback(unittest.TestCase):
    def test_certificate_failure_retries_with_curl(self):
        import ssl, urllib.error
        failure = urllib.error.URLError(ssl.SSLCertVerificationError('unable to get local issuer certificate'))
        done = builder.subprocess.CompletedProcess([], 0)
        with patch('urllib.request.urlopen', side_effect=failure),                 patch.object(builder.os, 'name', 'nt'),                 patch.object(builder.shutil, 'which', return_value='curl.exe'),                 patch.object(builder.subprocess, 'CREATE_NO_WINDOW', 0x08000000, create=True),                 patch.object(builder.subprocess, 'run', return_value=done) as run:
            builder.fetch('https://example.invalid/a.zip', Path('a.download'))
        self.assertEqual(run.call_args.args[0][0], 'curl.exe')
        with patch('urllib.request.urlopen', side_effect=urllib.error.URLError('offline')):
            with self.assertRaises(urllib.error.URLError):
                builder.fetch('https://example.invalid/a.zip', Path('a.download'))


class WindowedWorkers(unittest.TestCase):
    def test_source_cli_uses_the_worker_bootstrap_too(self):
        with patch.object(builder.sys, 'frozen', False, create=True):
            command = builder.script_command(Path('tools/psp_census.py'), '--compile')
        self.assertIn('--build-worker', command)
        self.assertTrue(command[2].endswith('psp_prepare.py'))
        self.assertEqual(command[-2:], [str(Path('tools/psp_census.py')), '--compile'])

    @unittest.skipUnless(os.name == 'nt', 'Windows process flags')
    def test_hidden_workers_preserve_other_creation_flags(self):
        sentinel = object()
        with patch.object(subprocess.Popen, '__init__') as original:
            _hide_child_windows()
            subprocess.Popen.__init__(sentinel, ['compiler'], creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
            original.assert_called_once_with(sentinel, ['compiler'], creationflags=(
                subprocess.CREATE_NO_WINDOW | subprocess.CREATE_NEW_PROCESS_GROUP))


if __name__ == '__main__':
    unittest.main()
