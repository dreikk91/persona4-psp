"""Give a .gcda from the PSP (p4_pgo_write, port/main.c) the object summary GCC needs.

  python -I tools/pgo_summary.py IN.gcda OUT.gcda

libgcov's freestanding __gcov_info_to_gcda writes the functions' counters and no OBJECT_SUMMARY (runs, largest count).
Without it GCC 15 takes the run count as 0 and calls nothing "never executed" (count * 20 >= runs), so no block goes
cold and -freorder-blocks-and-partition splits nothing. One run is written; a file that has a summary is copied as is.
Layout (gcov-io.h, GCC 12 on: lengths in bytes): magic, version, stamp, checksum, then records {tag, length, data}; a
negative counter length stands for that many zero bytes.
"""
import struct
import sys
from pathlib import Path

FUNCTION, ARCS, SUMMARY = 0x01000000, 0x01A10000, 0xA1000000


def main():
    data = Path(sys.argv[1]).read_bytes()
    assert data[:4] in (b'adcg', b'gcda'), data[:4]
    at, top, functions, executed, zero = 16, 0, 0, 0, 0
    has = False
    while at + 8 <= len(data):
        tag, length = struct.unpack_from('<Ii', data, at)
        at += 8
        if not tag:
            break
        has |= tag == SUMMARY
        functions += tag == FUNCTION
        if tag == ARCS:
            if length < 0:  # all zero, no data follows
                zero += 1
                continue
            counts = struct.unpack_from(f'<{length // 8}Q', data, at)
            top = max(top, *counts) if counts else top
            executed += any(counts)
        at += max(length, 0)
    print(f'{functions} functions, {executed} executed, largest count {top}, summary {"present" if has else "missing: added (1 run)"}')
    if not has:
        data = data[:16] + struct.pack('<IIII', SUMMARY, 8, 1, min(top, 0xFFFFFFFF)) + data[16:]
    Path(sys.argv[2]).write_bytes(data)


if __name__ == '__main__':
    main()
