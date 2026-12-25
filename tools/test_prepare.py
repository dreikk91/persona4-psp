"""Release recipe identity, disc-part indexing and interrupted-extraction checks."""
import hashlib
import io
import json
from pathlib import Path
import queue
import struct
import tempfile
import unittest
from unittest.mock import patch

from psp_prepare import LogWriter, apply_recipe, extract_containers, sha256
from psp_prepare_release import make_recipe


class PreparationTests(unittest.TestCase):
    def test_missing_console_keeps_file_log_and_gui_messages(self):
        for failure in ('write', 'flush'):
            with self.subTest(failure=failure):
                log, echo, messages = io.StringIO(), io.StringIO(), queue.Queue()
                writer = LogWriter(messages, log, echo=echo)
                with patch.object(echo, failure, side_effect=OSError(22, 'Invalid argument')):
                    self.assertEqual(writer.write('building\n'), 9)
                    writer.write('finished\n')
                    writer.flush()
                self.assertIsNone(writer.echo)
                self.assertEqual(log.getvalue(), 'building\nfinished\n')
                self.assertEqual([messages.get_nowait(), messages.get_nowait()], ['building\n', 'finished\n'])

    def test_build_paths_stay_under_250(self):
        from psp_build import MAX_TEMP_PATH, check_path_lengths
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / ('a' * (MAX_TEMP_PATH - len(temp) - 11))).write_bytes(b'')  # path is 10 under the limit
            self.assertEqual(check_path_lengths(temp, 10), MAX_TEMP_PATH - 10)
            with self.assertRaises(ValueError):
                check_path_lengths(temp, 12)

    def test_supported_executables_remain_strict(self):
        from psp_build import validate_elf
        for constant in ('RETAIL_SHA1', 'UNDUB_SHA1'):
            with patch('psp_build.' + constant, hashlib.sha1(b'known').hexdigest()):
                validate_elf(b'known')
                with self.assertRaisesRegex(ValueError, 'Unsupported executable'):
                    validate_elf(b'changed')

    def test_recipe_roundtrip_and_wrong_edition(self):
        elf = bytearray(512)
        elf[:6] = b'\x7fELF\x01\x01'
        struct.pack_into('<I', elf, 28, 52)
        struct.pack_into('<HH', elf, 42, 32, 1)
        struct.pack_into('<8I', elf, 52, 1, 128, 0x52da00, 0, 128, 128, 0, 0)
        elf[128:256] = bytes(range(128))
        data = bytearray(elf[128:256])
        data[12:24] = bytes(12)
        struct.pack_into('<I', data, 32, 0x09001234)
        strings = struct.pack('<2I', 32, 64)
        recipe = make_recipe(bytes(elf), bytes(data), strings, b'EBOOT', 164)
        self.assertEqual(recipe['zero_ranges'], [[12, 12]])
        self.assertEqual(apply_recipe(bytes(elf), recipe), (data, strings))
        elf[250] ^= 1
        with self.assertRaisesRegex(ValueError, 'Unsupported game executable'):
            apply_recipe(bytes(elf), recipe)
        recipe['data_sha256'] = 'bad'
        elf[250] ^= 1
        with self.assertRaisesRegex(ValueError, 'does not match'):
            apply_recipe(bytes(elf), recipe)

    def test_extraction_replaces_corruption_resumes_and_indexes_offsets(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            iso, dest, state_path = folder / 'game.iso', folder / 'P4', folder / 'state.json'
            iso.write_bytes(b'prefix00' + bytes(range(64)) + b'otherEND')
            dest.mkdir()
            state = {'files': {}}
            # Small artificial part size exercises boundaries without GiB allocations.
            def files(_src, base, *_args):
                return iter([('COMMON.BIN', 2, 3), ('UNIQUE.BIN', 3, 4)]) if base == 8 + 0x1800 else iter([('COMMON.BIN', 5, 3)])
            with patch('psp_prepare.PART', 32), patch('psp_prepare.root', return_value=(0, 0)), patch('psp_prepare.walk', side_effect=files):
                table = extract_containers(iso, [('DATA', 8, 64), ('BTL', 72, 8)], dest, state, state_path)
                self.assertEqual((dest / 'DATA.0').read_bytes(), bytes(range(32)))
                self.assertEqual((dest / 'DATA.1').read_bytes(), bytes(range(32, 64)))
                self.assertFalse((dest / 'DATA.2').exists())
                index = dict((key, (where, size)) for key, where, size in struct.iter_unpack('<3I', (dest / 'p4files.idx').read_bytes()))
                from psp_disc import path_hash
                self.assertEqual(index[path_hash('COMMON.BIN')], ((2 + 3) * 8, 3))
                self.assertEqual(len(index), 2)  # first container wins
                first_mtime = (dest / 'DATA.0').stat().st_mtime_ns
                (dest / 'DATA.1').write_bytes(b'bad')
                (dest / 'DATA.1.tmp').write_bytes(b'interrupted')
                resumed = json.loads(state_path.read_text())
                second = extract_containers(iso, [('DATA', 8, 64), ('BTL', 72, 8)], dest, resumed, state_path)
                self.assertEqual(table, second)
                self.assertEqual((dest / 'DATA.0').stat().st_mtime_ns, first_mtime)
                self.assertEqual(sha256(dest / 'DATA.1'), hashlib.sha256(bytes(range(32, 64))).hexdigest())
                self.assertFalse((dest / 'DATA.1.tmp').exists())

    def test_truncated_disc_never_commits_part(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary); iso = folder / 'short.iso'; iso.write_bytes(b'short')
            with self.assertRaisesRegex(ValueError, 'truncated'):
                extract_containers(iso, [('DATA', 0, 20)], folder, {'files': {}}, folder / 'state.json')
            self.assertFalse((folder / 'DATA.0').exists())

    def test_containers_omit_unused_zzzzz_and_match_runtime(self):
        import re
        from psp_disc import CONTAINERS
        from psp_prepare import inspect_disc
        self.assertEqual(CONTAINERS, ('DATA', 'BTL'))
        files_c = (Path(__file__).resolve().parent.parent / 'port/files.c').read_text(encoding='utf-8')
        self.assertIn(f'#define NUM_CONTAINERS {len(CONTAINERS)}', files_c)
        names = re.findall(r'"([A-Z]+)"', re.search(r'containers\[NUM_CONTAINERS\]\s*=\s*\{([^}]+)\}', files_c)[1])
        self.assertEqual(tuple(names), CONTAINERS)
        top = [('SLUS_217.82', 0, 4), ('DATA.CVM', 1, 8), ('BTL.CVM', 2, 8),
               ('ENV.CVM', 3, 8), ('BGM.CVM', 4, 8), ('ZZZZZ.BIN', 5, 8)]
        with tempfile.TemporaryDirectory() as temporary:
            iso = Path(temporary) / 'game.iso'
            iso.write_bytes(b'ELF!')
            with patch('psp_prepare.root', return_value=(0, 0)), \
                 patch('psp_prepare.walk', return_value=iter(top)), \
                 patch('psp_build.validate_elf'):
                containers, _, _ = inspect_disc(iso)
            self.assertEqual([name for name, _, _ in containers], list(CONTAINERS))

    def test_unused_movies_skipped(self):
        from psp_video import UNUSED_MOVIES, movies
        self.assertEqual(UNUSED_MOVIES, frozenset({'P3CTOP', 'P4SR'}))
        fake_top = [('DATA.CVM', 10, 4096)]
        fake_cvm = [('SFD/P3CTOP.SFD', 1, 100), ('SFD/P4CTOP1.SFD', 2, 200), ('SFD/P4SR.SFD', 3, 300)]
        with tempfile.TemporaryDirectory() as tmp:
            iso = Path(tmp) / 'p4.iso'
            iso.write_bytes(b'')
            with patch('psp_video.root', return_value=(0, 0)), \
                 patch('psp_video.walk', side_effect=[fake_top, fake_cvm]):
                rows = movies(iso)
        self.assertEqual([p for p, _, _ in rows], ['SFD/P4CTOP1.SFD'])

    def test_unused_bgm_skipped(self):
        from psp_audio import UNUSED_BGM
        self.assertEqual(len(UNUSED_BGM), 53)
        for skipped in ('37.ADX', '38.ADX', '50.ADX', '60.ADX', '70.ADX', '91.ADX', '94.ADX', '115.ADX', 'THEME.ADX'):
            self.assertIn(skipped, UNUSED_BGM)
        for kept in ('01.ADX', '36.ADX', '39.ADX', '48.ADX', '61.ADX', '63.ADX', '92.ADX', '93.ADX', '108.ADX', '110.ADX', 'DUMMY.ADX'):
            self.assertNotIn(kept, UNUSED_BGM)

    def test_repack_strips_converted_sfd_and_afs(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            iso, dest, state_path = folder / 'game.iso', folder / 'P4', folder / 'state.json'
            # Build a fake CVM region with 4 files at LBAs 0..3 (sector = 0x800):
            # kept A (5 bytes), skipped SFD (2048 bytes), skipped AFS (2048 bytes), kept B (3000 bytes).
            cvm_header = bytes(0x1800)
            file_a = b'HELLO'
            file_sfd = b'S' * 0x800
            file_afs = b'A' * 0x800
            file_b = bytes(range(256)) * 11 + b'TAIL' * 46  # 3000 bytes -> 2 sectors
            payload = (
                file_a.ljust(0x800, b'\0')
                + file_sfd
                + file_afs
                + file_b.ljust(0x1000, b'\0')
            )
            iso.write_bytes(cvm_header + payload)
            dest.mkdir()
            state = {'files': {}}
            fake_entries = [
                ('FIELD/A.BIN', 0, len(file_a)),
                ('SFD/OP.SFD', 1, len(file_sfd)),
                ('SOUND/V.AFS', 2, len(file_afs)),
                ('FIELD/B.BIN', 3, len(file_b)),
            ]
            # PART = 0x1000 (2 sectors) forces kept A (1 sector) + kept B (2 sectors) across DATA.0 and DATA.1.
            with patch('psp_prepare.PART', 0x1000), patch('psp_prepare.root', return_value=(0, 0)), \
                 patch('psp_prepare.walk', side_effect=lambda *_: iter(fake_entries)):
                first = extract_containers(iso, [('DATA', 0, len(cvm_header) + len(payload))], dest, state, state_path)
                self.assertEqual((dest / 'DATA.0').stat().st_size, 0x1000)
                self.assertEqual((dest / 'DATA.1').stat().st_size, 0x800)
                self.assertFalse((dest / 'DATA.2').exists())
                joined = (dest / 'DATA.0').read_bytes() + (dest / 'DATA.1').read_bytes()
                index = dict((key, (where, size)) for key, where, size in struct.iter_unpack('<3I', (dest / 'p4files.idx').read_bytes()))
                from psp_disc import path_hash
                self.assertEqual(len(index), 2)
                self.assertNotIn(path_hash('SFD/OP.SFD'), index)
                self.assertNotIn(path_hash('SOUND/V.AFS'), index)
                w_a, s_a = index[path_hash('FIELD/A.BIN')]
                w_b, s_b = index[path_hash('FIELD/B.BIN')]
                self.assertEqual((w_a & 7, w_a >> 3, s_a), (0, 0, len(file_a)))
                self.assertEqual((w_b & 7, w_b >> 3, s_b), (0, 1, len(file_b)))
                self.assertEqual(joined[0:len(file_a)], file_a)
                self.assertEqual(joined[0x800:0x800 + len(file_b)], file_b)
                # Verified resume keeps existing files untouched.
                mtime0 = (dest / 'DATA.0').stat().st_mtime_ns
                resumed = json.loads(state_path.read_text())
                second = extract_containers(iso, [('DATA', 0, len(cvm_header) + len(payload))], dest, resumed, state_path)
                self.assertEqual(first, second)
                self.assertEqual((dest / 'DATA.0').stat().st_mtime_ns, mtime0)


if __name__ == '__main__':
    unittest.main()
