"""Host checks for encoding quality, memory-source identity and packed ranges."""
import array
import contextlib
import hashlib
import io
import json
import math
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from psp_audio import audit_signatures, build_encoder, embedded_adx, fingerprint, pack_audio
from psp_disc import path_hash
from psp_video import ffmpeg_path


class AudioTests(unittest.TestCase):
    def test_same_prefix_sparse_differences(self):
        a = bytes(4096)
        b = bytearray(a); b[2307] = 1
        c = bytearray(a); c[2341] = 2
        with tempfile.TemporaryDirectory() as tmp:
            iso = Path(tmp) / 'source.bin'
            iso.write_bytes(a + b + c + a)
            rows = [dict(offset=i*4096, size=4096, signature=fingerprint(a)) for i in range(4)]
            audit_signatures(rows, iso)
            self.assertEqual(rows[0]['signature2'], rows[3]['signature2'])
            self.assertEqual(len({r['signature2'] for r in rows}), 3)
            self.assertEqual(set(rows[0]['signature_offsets']), {2307, 2341})

    def test_streams_inside_pack_files(self):
        def adx(size):
            return b'\x80\0' + struct.pack('>H', 32) + bytes(26) + b'(c)CRI' + bytes(size - 36)
        table = struct.pack('>2I', 0, 3) + struct.pack('>6I', 32, 100, 0, 0, 160, 80)
        pack = b'MODEL' * 9 + table + adx(100) + bytes(28) + adx(80)  # an ACX table; its second entry is empty
        member = b'TITLE_S.ADX'.ljust(252, b'\0') + struct.pack('<I', 64) + adx(64) + bytes(64)  # a PAK member
        self.assertEqual(embedded_adx(pack), [(45 + 32, 100), (45 + 160, 80)])
        self.assertEqual(embedded_adx(member), [(256, 64)])
        self.assertEqual(embedded_adx(b'(c)CRI' * 3), [])

    def test_pack_preserves_ids_and_deduplicates_payloads(self):
        with tempfile.TemporaryDirectory() as tmp:
            loose, packed = Path(tmp) / 'loose', Path(tmp) / 'packed'
            loose.mkdir()
            rows = []
            for i, data in enumerate([b'first stream', b'second stream', b'first stream']):
                key = path_hash(f'SOUND/TEST.AFS#{i}')
                row = dict(hash=key, signature=12, signature2=i, signature_offsets=[123, 456], size=999)
                rows.append(row)
                name = f'{key:08x}.p4a'
                (loose / name).write_bytes(data)
                (loose / (name + '.json')).write_text(json.dumps({'sha256': hashlib.sha256(data).hexdigest()}))
            with contextlib.redirect_stdout(io.StringIO()):
                pack_audio(rows, loose, packed)
            index = (packed / 'audio.idx').read_bytes()
            self.assertEqual(index[:4], b'P4I3')
            count, stride, blob_size = struct.unpack_from('<3I', index, 4)
            self.assertEqual((count, stride, blob_size), (3, 32, 12))
            entries = {r[0]: r for r in struct.iter_unpack('<8I', index[16:16+count*stride])}
            self.assertEqual(entries[rows[0]['hash']][4:6], entries[rows[2]['hash']][4:6])
            payload = (packed / 'AUDIO.0').read_bytes()
            for row, data in zip(rows, [b'first stream', b'second stream', b'first stream']):
                entry = entries[row['hash']]
                self.assertEqual(entry[5] % 64, 0)
                self.assertEqual(payload[entry[5]:entry[5]+len(data)], data)

    def test_vag_roundtrip_signal_quality(self):
        samples = array.array('h', [int(17000*math.sin(i*0.07)+3000*math.sin(i*0.23)) for i in range(10080)])
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            blocks = build_encoder()(samples.tobytes(), 1, -1)
            self.assertEqual(len(blocks), len(samples)//28*16)
            for i in range(0, len(blocks)//16, 256):
                self.assertEqual(blocks[i*16] >> 4, 0)
            header = bytearray(48)
            header[:4] = b'VAGp'
            struct.pack_into('>I', header, 4, 0x20)
            struct.pack_into('>II', header, 12, len(blocks), 24000)
            (p / 'test.vag').write_bytes(header + blocks)
            subprocess.run([ffmpeg_path(), '-v', 'error', '-y', '-i', str(p / 'test.vag'),
                            '-f', 's16le', str(p / 'decoded.pcm')], check=True)
            decoded = array.array('h'); decoded.frombytes((p / 'decoded.pcm').read_bytes())
            self.assertGreaterEqual(len(decoded), len(samples))
            signal = sum(x*x for x in samples)
            error = sum((x-y)**2 for x, y in zip(samples, decoded))
            self.assertGreater(10*math.log10(signal/error), 25)


if __name__ == '__main__':
    unittest.main()
