#!/usr/bin/env python3
# Minimal 8051 disassembler (used to read the PM5644 control EPROMs, see docs/pm5644-line-timing.md).
# Usage: d51.py rom.bin start end   (hex addresses)
import sys

SFR = {0x80: 'P0', 0x81: 'SP', 0x82: 'DPL', 0x83: 'DPH', 0x87: 'PCON', 0x88: 'TCON', 0x89: 'TMOD',
       0x8A: 'TL0', 0x8B: 'TL1', 0x8C: 'TH0', 0x8D: 'TH1', 0x90: 'P1', 0x98: 'SCON', 0x99: 'SBUF',
       0xA0: 'P2', 0xA8: 'IE', 0xB0: 'P3', 0xB8: 'IP', 0xC8: 'T2CON', 0xCA: 'RCAP2L', 0xCB: 'RCAP2H',
       0xCC: 'TL2', 0xCD: 'TH2', 0xD0: 'PSW', 0xE0: 'ACC', 0xF0: 'B'}
BITN = {0x88: ['IT0', 'IE0', 'IT1', 'IE1', 'TR0', 'TF0', 'TR1', 'TF1'],
        0x98: ['RI', 'TI', 'RB8', 'TB8', 'REN', 'SM2', 'SM1', 'SM0'],
        0xA8: ['EX0', 'ET0', 'EX1', 'ET1', 'ES', 'ET2', 'IE.6', 'EA'],
        0xD0: ['P', 'PSW.1', 'OV', 'RS0', 'RS1', 'F0', 'AC', 'CY']}


def direct(a):
    return SFR.get(a, '%02Xh' % a)


def bit(b):
    if b < 0x80:
        return '%02Xh.%d' % (0x20 + b // 8, b % 8)
    base = b & 0xF8
    if base in BITN:
        return BITN[base][b & 7]
    return '%s.%d' % (direct(base), b & 7)


def dis(d, pc):
    op = d[pc]
    b1 = d[pc + 1] if pc + 1 < len(d) else 0
    b2 = d[pc + 2] if pc + 2 < len(d) else 0
    rel = lambda off, n: '%04Xh' % ((pc + n + (off - 256 if off > 127 else off)) & 0xFFFF)
    lo = op & 0x0F
    hi = op >> 4
    if lo == 1:   # AJMP / ACALL
        tgt = ((pc + 2) & 0xF800) | ((op >> 5) << 8) | b1
        return 2, ('ACALL' if op & 0x10 else 'AJMP') + ' %04Xh' % tgt
    regop = {0x0: 'INC', 0x1: 'DEC', 0x2: 'ADD A,', 0x3: 'ADDC A,', 0x4: 'ORL A,', 0x5: 'ANL A,',
             0x6: 'XRL A,', 0x9: 'SUBB A,', 0xC: 'XCH A,', 0xE: 'MOV A,'}
    if lo >= 6:
        r = '@R%d' % (lo - 6) if lo < 8 else 'R%d' % (lo - 8)
        if hi in regop:
            s = regop[hi]
            return 1, (s + r) if s.endswith(',') else s + ' ' + r
        if hi == 0x7: return 2, 'MOV %s,#%02Xh' % (r, b1)
        if hi == 0x8: return 2, 'MOV %s,%s' % (direct(b1), r)
        if hi == 0xA: return 2, 'MOV %s,%s' % (r, direct(b1))
        if hi == 0xB: return 3, 'CJNE %s,#%02Xh,%s' % (r, b1, rel(b2, 3))
        if hi == 0xD:
            if lo >= 8: return 2, 'DJNZ %s,%s' % (r, rel(b1, 2))
            return 1, 'XCHD A,' + r
        if hi == 0xF: return 1, 'MOV %s,A' % r
    T = {
        0x00: (1, 'NOP'), 0x02: (3, 'LJMP %04Xh' % (b1 << 8 | b2)), 0x03: (1, 'RR A'), 0x04: (1, 'INC A'),
        0x05: (2, 'INC ' + direct(b1)), 0x10: (3, 'JBC %s,%s' % (bit(b1), rel(b2, 3))),
        0x12: (3, 'LCALL %04Xh' % (b1 << 8 | b2)), 0x13: (1, 'RRC A'), 0x14: (1, 'DEC A'),
        0x15: (2, 'DEC ' + direct(b1)), 0x20: (3, 'JB %s,%s' % (bit(b1), rel(b2, 3))), 0x22: (1, 'RET'),
        0x23: (1, 'RL A'), 0x24: (2, 'ADD A,#%02Xh' % b1), 0x25: (2, 'ADD A,' + direct(b1)),
        0x30: (3, 'JNB %s,%s' % (bit(b1), rel(b2, 3))), 0x32: (1, 'RETI'), 0x33: (1, 'RLC A'),
        0x34: (2, 'ADDC A,#%02Xh' % b1), 0x35: (2, 'ADDC A,' + direct(b1)), 0x40: (2, 'JC ' + rel(b1, 2)),
        0x42: (2, 'ORL %s,A' % direct(b1)), 0x43: (3, 'ORL %s,#%02Xh' % (direct(b1), b2)),
        0x44: (2, 'ORL A,#%02Xh' % b1), 0x45: (2, 'ORL A,' + direct(b1)), 0x50: (2, 'JNC ' + rel(b1, 2)),
        0x52: (2, 'ANL %s,A' % direct(b1)), 0x53: (3, 'ANL %s,#%02Xh' % (direct(b1), b2)),
        0x54: (2, 'ANL A,#%02Xh' % b1), 0x55: (2, 'ANL A,' + direct(b1)), 0x60: (2, 'JZ ' + rel(b1, 2)),
        0x62: (2, 'XRL %s,A' % direct(b1)), 0x63: (3, 'XRL %s,#%02Xh' % (direct(b1), b2)),
        0x64: (2, 'XRL A,#%02Xh' % b1), 0x65: (2, 'XRL A,' + direct(b1)), 0x70: (2, 'JNZ ' + rel(b1, 2)),
        0x72: (2, 'ORL C,' + bit(b1)), 0x73: (1, 'JMP @A+DPTR'), 0x74: (2, 'MOV A,#%02Xh' % b1),
        0x75: (3, 'MOV %s,#%02Xh' % (direct(b1), b2)), 0x80: (2, 'SJMP ' + rel(b1, 2)),
        0x82: (2, 'ANL C,' + bit(b1)), 0x83: (1, 'MOVC A,@A+PC'), 0x84: (1, 'DIV AB'),
        0x85: (3, 'MOV %s,%s' % (direct(b2), direct(b1))), 0x90: (3, 'MOV DPTR,#%04Xh' % (b1 << 8 | b2)),
        0x92: (2, 'MOV %s,C' % bit(b1)), 0x93: (1, 'MOVC A,@A+DPTR'), 0x94: (2, 'SUBB A,#%02Xh' % b1),
        0x95: (2, 'SUBB A,' + direct(b1)), 0xA0: (2, 'ORL C,/' + bit(b1)), 0xA2: (2, 'MOV C,' + bit(b1)),
        0xA3: (1, 'INC DPTR'), 0xA4: (1, 'MUL AB'), 0xA5: (1, 'DB A5h'), 0xB0: (2, 'ANL C,/' + bit(b1)),
        0xB2: (2, 'CPL ' + bit(b1)), 0xB3: (1, 'CPL C'), 0xB4: (3, 'CJNE A,#%02Xh,%s' % (b1, rel(b2, 3))),
        0xB5: (3, 'CJNE A,%s,%s' % (direct(b1), rel(b2, 3))), 0xC0: (2, 'PUSH ' + direct(b1)),
        0xC2: (2, 'CLR ' + bit(b1)), 0xC3: (1, 'CLR C'), 0xC4: (1, 'SWAP A'), 0xC5: (2, 'XCH A,' + direct(b1)),
        0xD0: (2, 'POP ' + direct(b1)), 0xD2: (2, 'SETB ' + bit(b1)), 0xD3: (1, 'SETB C'), 0xD4: (1, 'DA A'),
        0xD5: (3, 'DJNZ %s,%s' % (direct(b1), rel(b2, 3))), 0xE0: (1, 'MOVX A,@DPTR'),
        0xE2: (1, 'MOVX A,@R0'), 0xE3: (1, 'MOVX A,@R1'), 0xE4: (1, 'CLR A'), 0xE5: (2, 'MOV A,' + direct(b1)),
        0xF0: (1, 'MOVX @DPTR,A'), 0xF2: (1, 'MOVX @R0,A'), 0xF3: (1, 'MOVX @R1,A'), 0xF4: (1, 'CPL A'),
        0xF5: (2, 'MOV %s,A' % direct(b1)),
    }
    return T.get(op, (1, 'DB %02Xh' % op))


if __name__ == '__main__':
    d = open(sys.argv[1], 'rb').read()
    pc, end = int(sys.argv[2], 16), int(sys.argv[3], 16)
    while pc < end:
        n, s = dis(d, pc)
        print('%04X: %-9s %s' % (pc, d[pc:pc + n].hex(' '), s))
        pc += n
