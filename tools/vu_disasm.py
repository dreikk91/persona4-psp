"""Disassemble PS2 VU micro memory (e.g. vu1MicroMem.bin from a PCSX2 save state, .p2s is a zip).

  python -I tools/vu_disasm.py vu1MicroMem.bin [start_pc end_pc]

Each 64-bit word is printed as: pc (in 8-byte units), flags (I E M D T), upper | lower. With I set, the lower word is
the float loaded into the I register. Written for reading the PS2 renderer's clip code; mnemonics follow the VU
manual, fields: dest .xyzw (bits 21-24), ft/it (16-20), fs/is (11-15), fd/id (6-10).
"""
import struct
import sys

BC = 'xyzw'


def dest(w):
    d = (w >> 21) & 15
    return '.' + ''.join(c for i, c in enumerate('xyzw') if d & (8 >> i)) if d else ''


def f(n):
    return f'vf{n:02d}'


def ireg(n):
    return f'vi{n:02d}'


def upper(w):
    op = w & 0x3F
    ft, fs, fd = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    bc = BC[w & 3]
    d = dest(w)
    if op < 0x1C:
        name = ['ADD', 'SUB', 'MADD', 'MSUB', 'MAX', 'MINI', 'MUL'][op >> 2]
        return f'{name}{bc}{d} {f(fd)}, {f(fs)}, {f(ft)}{bc}'
    simple = {0x1C: ('MULq', 'q'), 0x1D: ('MAXi', 'i'), 0x1E: ('MULi', 'i'), 0x1F: ('MINIi', 'i'), 0x20: ('ADDq', 'q'),
              0x21: ('MADDq', 'q'), 0x22: ('ADDi', 'i'), 0x23: ('MADDi', 'i'), 0x24: ('SUBq', 'q'), 0x25: ('MSUBq', 'q'),
              0x26: ('SUBi', 'i'), 0x27: ('MSUBi', 'i')}
    if op in simple:
        n, r = simple[op]
        return f'{n}{d} {f(fd)}, {f(fs)}, {r}'
    three = {0x28: 'ADD', 0x29: 'MADD', 0x2A: 'MUL', 0x2B: 'MAX', 0x2C: 'SUB', 0x2D: 'MSUB', 0x2E: 'OPMSUB', 0x2F: 'MINI'}
    if op in three:
        return f'{three[op]}{d} {f(fd)}, {f(fs)}, {f(ft)}'
    if op >= 0x3C:
        x = ((w >> 6) & 31) << 2 | (w & 3)
        if x < 0x10:
            name = ['ADDA', 'SUBA', 'MADDA', 'MSUBA'][x >> 2]
            return f'{name}{BC[x & 3]}{d} ACC, {f(fs)}, {f(ft)}{BC[x & 3]}'
        if 0x10 <= x < 0x14:
            return f'ITOF{[0, 4, 12, 15][x & 3]}{d} {f(ft)}, {f(fs)}'
        if 0x14 <= x < 0x18:
            return f'FTOI{[0, 4, 12, 15][x & 3]}{d} {f(ft)}, {f(fs)}'
        if 0x18 <= x < 0x1C:
            return f'MULA{BC[x & 3]}{d} ACC, {f(fs)}, {f(ft)}{BC[x & 3]}'
        sp = {0x1C: 'MULAq ACC, {fs}, q', 0x1D: 'ABS{d} {ft}, {fs}', 0x1E: 'MULAi{d} ACC, {fs}, i', 0x1F: 'CLIPw.xyz {fs}, {ft}w',
              0x20: 'ADDAq{d} ACC, {fs}, q', 0x21: 'MADDAq{d} ACC, {fs}, q', 0x22: 'ADDAi{d} ACC, {fs}, i',
              0x23: 'MADDAi{d} ACC, {fs}, i', 0x24: 'SUBAq{d} ACC, {fs}, q', 0x25: 'MSUBAq{d} ACC, {fs}, q',
              0x26: 'SUBAi{d} ACC, {fs}, i', 0x27: 'MSUBAi{d} ACC, {fs}, i', 0x28: 'ADDA{d} ACC, {fs}, {ft}',
              0x29: 'MADDA{d} ACC, {fs}, {ft}', 0x2A: 'MULA{d} ACC, {fs}, {ft}', 0x2C: 'SUBA{d} ACC, {fs}, {ft}',
              0x2D: 'MSUBA{d} ACC, {fs}, {ft}', 0x2E: 'OPMULA ACC, {fs}, {ft}', 0x2F: 'NOP'}
        if x in sp:
            return sp[x].format(d=d, fs=f(fs), ft=f(ft))
    return f'upper? {w:08x}'


def simm(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def lower(w, pc):
    it, is_, id_ = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    d = dest(w)
    if w & 0x80000000 and (w >> 25) == 0x40:
        op = w & 0x3F
        if op == 0x30: return f'IADD {ireg(id_)}, {ireg(is_)}, {ireg(it)}'
        if op == 0x31: return f'ISUB {ireg(id_)}, {ireg(is_)}, {ireg(it)}'
        if op == 0x32: return f'IADDI {ireg(it)}, {ireg(is_)}, {simm(id_, 5)}'
        if op == 0x34: return f'IAND {ireg(id_)}, {ireg(is_)}, {ireg(it)}'
        if op == 0x35: return f'IOR {ireg(id_)}, {ireg(is_)}, {ireg(it)}'
        if op >= 0x3C:
            x = ((w >> 6) & 31) << 2 | (w & 3)
            sp = {0x30: f'MOVE{d} {f(it)}, {f(is_)}', 0x31: f'MR32{d} {f(it)}, {f(is_)}',
                  0x34: f'LQI{d} {f(it)}, ({ireg(is_)}++)', 0x35: f'SQI{d} {f(is_)}, ({ireg(it)}++)',
                  0x36: f'LQD{d} {f(it)}, (--{ireg(is_)})', 0x37: f'SQD{d} {f(is_)}, (--{ireg(it)})',
                  0x38: f'DIV Q, {f(is_)}{BC[(w >> 21) & 3]}, {f(it)}{BC[(w >> 23) & 3]}',
                  0x39: f'SQRT Q, {f(it)}{BC[(w >> 23) & 3]}', 0x3A: f'RSQRT Q, {f(is_)}{BC[(w >> 21) & 3]}, {f(it)}{BC[(w >> 23) & 3]}',
                  0x3B: 'WAITQ', 0x3C: f'MTIR {ireg(it)}, {f(is_)}{BC[(w >> 21) & 3]}', 0x3D: f'MFIR{d} {f(it)}, {ireg(is_)}',
                  0x3E: f'ILWR{d} {ireg(it)}, ({ireg(is_)})', 0x3F: f'ISWR{d} {ireg(it)}, ({ireg(is_)})',
                  0x40: f'RNEXT{d} {f(it)}, R', 0x41: f'RGET{d} {f(it)}, R', 0x42: f'RINIT R, {f(is_)}{BC[(w >> 21) & 3]}',
                  0x43: f'RXOR R, {f(is_)}{BC[(w >> 21) & 3]}', 0x64: f'MFP{d} {f(it)}, P', 0x68: f'XTOP {ireg(it)}',
                  0x69: f'XITOP {ireg(it)}', 0x6C: f'XGKICK {ireg(is_)}', 0x70: f'ESADD P, {f(is_)}', 0x71: f'ERSADD P, {f(is_)}',
                  0x72: f'ELENG P, {f(is_)}', 0x73: f'ERLENG P, {f(is_)}', 0x74: f'EATANxy P, {f(is_)}', 0x75: f'EATANxz P, {f(is_)}',
                  0x76: f'ESUM P, {f(is_)}', 0x77: f'ERCPR P, {f(is_)}{BC[(w >> 21) & 3]}', 0x78: f'ESQRT P, {f(is_)}{BC[(w >> 21) & 3]}',
                  0x79: f'ERSQRT P, {f(is_)}{BC[(w >> 21) & 3]}', 0x7C: f'ESIN P, {f(is_)}{BC[(w >> 21) & 3]}',
                  0x7D: f'EATAN P, {f(is_)}{BC[(w >> 21) & 3]}', 0x7E: f'EEXP P, {f(is_)}{BC[(w >> 21) & 3]}', 0x7F: 'WAITP',
                  0x7B: 'NOP' if (w & 0x7FFFFFFF) == 0x000002FF else None}
            if x in sp and sp[x]:
                return sp[x]
            if (w & 0x7FFFFFFF) == 0x000002FF:
                return 'NOP'
        return f'lower? {w:08x}'
    op = w >> 25
    imm11 = simm(w & 0x7FF, 11)
    imm15 = ((w >> 21) & 15) << 11 | (w & 0x7FF)
    tgt = pc + 1 + imm11
    table = {0x00: f'LQ{d} {f(it)}, {imm11}({ireg(is_)})', 0x01: f'SQ{d} {f(is_)}, {imm11}({ireg(it)})',
             0x04: f'ILW{d} {ireg(it)}, {imm11}({ireg(is_)})', 0x05: f'ISW{d} {ireg(it)}, {imm11}({ireg(is_)})',
             0x08: f'IADDIU {ireg(it)}, {ireg(is_)}, {imm15:#x}', 0x09: f'ISUBIU {ireg(it)}, {ireg(is_)}, {imm15:#x}',
             0x10: f'FCEQ vi01, {w & 0xFFFFFF:#08x}', 0x11: f'FCSET {w & 0xFFFFFF:#08x}', 0x12: f'FCAND vi01, {w & 0xFFFFFF:#08x}',
             0x13: f'FCOR vi01, {w & 0xFFFFFF:#08x}', 0x14: f'FSEQ {ireg(it)}, {((w >> 21) & 1) << 11 | (w & 0x7FF):#x}',
             0x15: f'FSSET {((w >> 21) & 1) << 11 | (w & 0x7FF):#x}', 0x16: f'FSAND {ireg(it)}, {((w >> 21) & 1) << 11 | (w & 0x7FF):#x}',
             0x17: f'FSOR {ireg(it)}, {((w >> 21) & 1) << 11 | (w & 0x7FF):#x}', 0x18: f'FMEQ {ireg(it)}, {ireg(is_)}',
             0x1A: f'FMAND {ireg(it)}, {ireg(is_)}', 0x1B: f'FMOR {ireg(it)}, {ireg(is_)}', 0x1C: f'FCGET {ireg(it)}',
             0x20: f'B {tgt:#05x}', 0x21: f'BAL {ireg(it)}, {tgt:#05x}', 0x24: f'JR {ireg(is_)}', 0x25: f'JALR {ireg(it)}, {ireg(is_)}',
             0x28: f'IBEQ {ireg(it)}, {ireg(is_)}, {tgt:#05x}', 0x29: f'IBNE {ireg(it)}, {ireg(is_)}, {tgt:#05x}',
             0x2C: f'IBLTZ {ireg(is_)}, {tgt:#05x}', 0x2D: f'IBGTZ {ireg(is_)}, {tgt:#05x}', 0x2E: f'IBLEZ {ireg(is_)}, {tgt:#05x}',
             0x2F: f'IBGEZ {ireg(is_)}, {tgt:#05x}'}
    return table.get(op, f'lower? {w:08x}')


def main():
    data = open(sys.argv[1], 'rb').read()
    lo, hi = (int(sys.argv[2], 0), int(sys.argv[3], 0)) if len(sys.argv) > 3 else (0, len(data) // 8)
    for pc in range(lo, hi):
        lw, uw = struct.unpack_from('<II', data, pc * 8)
        flags = ''.join(c if uw & (1 << b) else '.' for c, b in (('I', 31), ('E', 30), ('M', 29), ('D', 28), ('T', 27)))
        lo_txt = f'LOI {struct.unpack("<f", struct.pack("<I", lw))[0]:g}' if uw & 0x80000000 else lower(lw, pc)
        print(f'{pc:04x} {flags} {upper(uw & 0x07FFFFFF):40s} | {lo_txt}')


if __name__ == '__main__':
    main()
