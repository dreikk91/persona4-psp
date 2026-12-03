"""Every HI16 relocation of an object must be followed by a LO16 of its own symbol (the PSP's loader pairs them by order).

  python -I tools/psp_reloc_pairs.py FILE.o

GCC's profile-guided split (b611-b614, P4_PGO=use) left the lui of 158 addresses in one section and the low half in another:
b614 hung the console at boot. -mno-explicit-relocs keeps each pair together; the build checks it (psp_hw_debug.py).
"""
import struct
import sys
from pathlib import Path

HI16, LO16, SHT_REL, SHT_SYMTAB = 5, 6, 9, 2


def orphans(path):
    """(HI16 relocations, those without a LO16 of the same symbol next, sections they are in)"""
    d = Path(path).read_bytes()
    table, = struct.unpack_from('<I', d, 32)
    count, names = struct.unpack_from('<HH', d, 48)
    sections = [struct.unpack_from('<10I', d, table + i * 40) for i in range(count)]
    text = sections[names][4]
    total, bad, where = 0, 0, set()
    for s in sections:
        name = d[text + s[0]:d.index(b'\0', text + s[0])].decode()
        if s[1] != SHT_REL or not name.startswith('.rel.text'):
            continue
        rows = [struct.unpack_from('<II', d, s[4] + k * 8) for k in range(s[5] // 8)]
        for k, (_, info) in enumerate(rows):
            if info & 255 != HI16:
                continue
            total += 1
            j = k + 1
            while j < len(rows) and rows[j][1] & 255 == HI16 and rows[j][1] >> 8 == info >> 8:
                j += 1  # several HI16 of one symbol may share the LO16 after them
            if j >= len(rows) or rows[j][1] & 255 != LO16 or rows[j][1] >> 8 != info >> 8:
                bad += 1
                where.add(name)
    return total, bad, len(where)


if __name__ == '__main__':
    t, b, w = orphans(sys.argv[1])
    print(f'{t} HI16 relocations, {b} without their LO16 next, in {w} sections')
    sys.exit(b != 0)
