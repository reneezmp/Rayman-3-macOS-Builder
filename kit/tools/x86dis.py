"""Disassemble 32-bit x86 code to the AT&T text that tools/recomp.py reads.

Apple's objdump writes numbers and names differently from one version to the next, and the translation must be the
same on every Mac, so the translator reads the code itself.  It knows the
instructions of a compiler of 2006, x87, MMX, 3DNow!, SSE and SSE2; anything else is left out.
"""
R32 = ['%eax', '%ecx', '%edx', '%ebx', '%esp', '%ebp', '%esi', '%edi']
R16 = ['%ax', '%cx', '%dx', '%bx', '%sp', '%bp', '%si', '%di']
R8 = ['%al', '%cl', '%dl', '%bl', '%ah', '%ch', '%dh', '%bh']
MM = ['%%mm%d' % i for i in range(8)]
XMM = ['%%xmm%d' % i for i in range(8)]
SEG = ['%es', '%cs', '%ss', '%ds', '%fs', '%gs', None, None]
PSEG = {0x26: '%es:', 0x2e: '%cs:', 0x36: '%ss:', 0x3e: '%ds:', 0x64: '%fs:', 0x65: '%gs:'}
ALU = ['add', 'or', 'adc', 'sbb', 'and', 'sub', 'xor', 'cmp']
SHIFT = ['rol', 'ror', 'rcl', 'rcr', 'shl', 'shr', 'shl', 'sar']
CC = ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']
FAR = ['add', 'mul', 'com', 'comp', 'sub', 'subr', 'div', 'divr']
NOW = {0x0c: 'pi2fw', 0x0d: 'pi2fd', 0x1c: 'pf2iw', 0x1d: 'pf2id', 0x8a: 'pfnacc', 0x8e: 'pfpnacc', 0x90: 'pfcmpge', 0x94: 'pfmin',
       0x96: 'pfrcp', 0x97: 'pfrsqrt', 0x9a: 'pfsub', 0x9e: 'pfadd', 0xa0: 'pfcmpgt', 0xa4: 'pfmax', 0xa6: 'pfrcpit1',
       0xa7: 'pfrsqit1', 0xaa: 'pfsubr', 0xae: 'pfacc', 0xb0: 'pfcmpeq', 0xb4: 'pfmul', 0xb6: 'pfrcpit2', 0xb7: 'pmulhrw',
       0xbb: 'pswapd', 0xbf: 'pavgusb'}
# MMX, and with 66 the same names on SSE2 registers: rm, reg
MMX = {0x60: 'punpcklbw', 0x61: 'punpcklwd', 0x62: 'punpckldq', 0x63: 'packsswb', 0x64: 'pcmpgtb', 0x65: 'pcmpgtw', 0x66: 'pcmpgtd',
       0x67: 'packuswb', 0x68: 'punpckhbw', 0x69: 'punpckhwd', 0x6a: 'punpckhdq', 0x6b: 'packssdw', 0x74: 'pcmpeqb', 0x75: 'pcmpeqw',
       0x76: 'pcmpeqd', 0xd1: 'psrlw', 0xd2: 'psrld', 0xd3: 'psrlq', 0xd4: 'paddq', 0xd5: 'pmullw', 0xd8: 'psubusb', 0xd9: 'psubusw',
       0xda: 'pminub', 0xdb: 'pand', 0xdc: 'paddusb', 0xdd: 'paddusw', 0xde: 'pmaxub', 0xdf: 'pandn', 0xe0: 'pavgb', 0xe1: 'psraw',
       0xe2: 'psrad', 0xe3: 'pavgw', 0xe4: 'pmulhuw', 0xe5: 'pmulhw', 0xe8: 'psubsb', 0xe9: 'psubsw', 0xea: 'pminsw', 0xeb: 'por',
       0xec: 'paddsb', 0xed: 'paddsw', 0xee: 'pmaxsw', 0xef: 'pxor', 0xf1: 'psllw', 0xf2: 'pslld', 0xf3: 'psllq', 0xf4: 'pmuludq',
       0xf5: 'pmaddwd', 0xf6: 'psadbw', 0xf8: 'psubb', 0xf9: 'psubw', 0xfa: 'psubd', 0xfb: 'psubq', 0xfc: 'paddb', 0xfd: 'paddw',
       0xfe: 'paddd'}
SSE = {0x51: 'sqrt', 0x52: 'rsqrt', 0x53: 'rcp', 0x54: 'and', 0x55: 'andn', 0x56: 'or', 0x57: 'xor', 0x58: 'add', 0x59: 'mul',
       0x5c: 'sub', 0x5d: 'min', 0x5e: 'div', 0x5f: 'max'}
CMP = ['eq', 'lt', 'le', 'unord', 'neq', 'nlt', 'nle', 'ord']
PLAIN = {0x27: 'daa', 0x2f: 'das', 0x37: 'aaa', 0x3f: 'aas', 0x90: 'nop', 0x9b: 'wait', 0x9e: 'sahf', 0x9f: 'lahf', 0xc9: 'leave', 0xcc: 'int3',
         0xce: 'into', 0xd7: 'xlatb', 0xf1: 'int1', 0xf4: 'hlt', 0xf5: 'cmc', 0xf8: 'clc', 0xf9: 'stc', 0xfa: 'cli', 0xfb: 'sti',
         0xfc: 'cld', 0xfd: 'std'}
SIZED = {0x60: ('pushaw', 'pushal'), 0x61: ('popaw', 'popal'), 0x98: ('cbtw', 'cwtl'), 0x99: ('cwtd', 'cltd'), 0x9c: ('pushfw', 'pushfl'),
         0x9d: ('popfw', 'popfl'), 0xc3: ('retw', 'retl'), 0xcb: ('lretw', 'lretl'), 0xcf: ('iretw', 'iretl')}
D9 = {0xd0: 'fnop', 0xe0: 'fchs', 0xe1: 'fabs', 0xe4: 'ftst', 0xe5: 'fxam', 0xe8: 'fld1', 0xe9: 'fldl2t', 0xea: 'fldl2e', 0xeb: 'fldpi',
      0xec: 'fldlg2', 0xed: 'fldln2', 0xee: 'fldz', 0xf0: 'f2xm1', 0xf1: 'fyl2x', 0xf2: 'fptan', 0xf3: 'fpatan', 0xf4: 'fxtract',
      0xf5: 'fprem1', 0xf6: 'fdecstp', 0xf7: 'fincstp', 0xf8: 'fprem', 0xf9: 'fyl2xp1', 0xfa: 'fsqrt', 0xfb: 'fsincos', 0xfc: 'frndint',
      0xfd: 'fscale', 0xfe: 'fsin', 0xff: 'fcos'}
FMEM = {0xd9: ['flds', None, 'fsts', 'fstps', 'fldenv', 'fldcw', 'fnstenv', 'fnstcw'],
        0xdb: ['fildl', 'fisttpl', 'fistl', 'fistpl', None, 'fldt', None, 'fstpt'],
        0xdd: ['fldl', 'fisttpll', 'fstl', 'fstpl', 'frstor', None, 'fnsave', 'fnstsw'],
        0xdf: ['filds', 'fisttps', 'fists', 'fistps', 'fbld', 'fildll', 'fbstp', 'fistpll']}


class Unknown(Exception):
    pass


def num(v):
    return '-0x%x' % -v if v < 0 else '0x%x' % v


class Code(object):
    def __init__(s, data, base):
        s.d, s.base = data, base

    def u(s, n):
        v = s.d[s.p:s.p + n]
        if len(v) < n:
            raise Unknown()
        s.p += n
        return int.from_bytes(v, 'little')

    def i(s, n):
        v = s.u(n)
        return v - (1 << 8 * n) if v >> (8 * n - 1) else v

    def modrm(s):
        """Read the ModRM byte and what belongs to it: s.reg, s.rm (a register number, or -1) and s.mem (the text)."""
        m = s.u(1)
        mod, s.reg, rm = m >> 6, m >> 3 & 7, m & 7
        s.rm, s.mem = rm, None
        if mod == 3:
            return
        s.rm = -1
        base = index = ''
        if rm == 4:
            sib = s.u(1)
            b, x, scale = sib & 7, sib >> 3 & 7, 1 << (sib >> 6)
            base = R32[b]
            if b == 5 and mod == 0:
                base = ''
            if x != 4:
                index = ',' + R32[x] + (',%d' % scale if scale > 1 else '')
            elif scale > 1:
                index = ',%%eiz,%d' % scale
            elif not base or b != 4:
                index = ',%eiz'
        else:
            base = '' if rm == 5 and mod == 0 else R32[rm]
        if mod == 1:
            disp = s.i(1)
        elif mod == 2 or not base:
            disp = s.i(4)
        else:
            disp = 0
        disp = num(disp) if disp or not (base or index) else ''
        s.mem = s.seg + disp + ('(' + base + index + ')' if base or index else '')

    def ea(s, regs):
        return s.mem if s.rm < 0 else regs[s.rm]

    def one(s, a):
        """The instruction at address a: (length, mnemonic, operands)."""
        s.p = start = a - s.base
        if start >= len(s.d):
            raise Unknown()
        s.seg, s.o16, s.rep = '', False, 0
        if s.d[start] == 0xf0:
            return 1, 'lock', ''
        while True:
            c = s.u(1)
            if c in PSEG:
                s.seg = PSEG[c]
            elif c == 0x66:
                s.o16 = True
            elif c in (0xf2, 0xf3):
                s.rep = c
            else:
                break
        m, o = s.two() if c == 0x0f else s.op(c)
        if s.rep:
            m, o = {0xf2: 'repne', 0xf3: 'rep'}[s.rep], m + ('\t' + o if o else '')
        return s.p - start, m, o

    def rel(s, n):
        v = s.i(n)
        return '0x%x' % ((s.base + s.p + v) & 0xffffffff)

    def op(s, c):
        w, n, regs = ('w', 2, R16) if s.o16 else ('l', 4, R32)
        if c < 0x40 and c & 7 < 6:
            k = c & 7
            if k == 4: return ALU[c >> 3] + 'b', '$%s, %%al' % num(s.i(1))
            if k == 5: return ALU[c >> 3] + w, '$%s, %s' % (num(s.u(n)), regs[0])
            s.modrm()
            r = regs if k & 1 else R8
            x, y = s.ea(r), r[s.reg]
            return ALU[c >> 3] + (w if k & 1 else 'b'), '%s, %s' % ((x, y) if k & 2 else (y, x))
        if c < 0x20: return ('pop' if c & 1 else 'push') + w, SEG[c >> 3]
        if c in PLAIN:
            if c == 0x90 and s.rep == 0xf3: s.rep = 0; return 'pause', ''
            if c == 0x90 and s.o16: return 'nop', ''
            return PLAIN[c], ''
        if c in SIZED: return SIZED[c][0 if s.o16 else 1], ''
        if 0x40 <= c < 0x60: return ('inc', 'dec', 'push', 'pop')[(c >> 3) - 8] + w, regs[c & 7]
        if c == 0x62:
            s.modrm()
            if s.rm >= 0: raise Unknown()
            return 'bound' + w, '%s, %s' % (s.mem, regs[s.reg])
        if c == 0x63: s.modrm(); return 'arpl', '%s, %s' % (R16[s.reg], s.ea(R16))
        if c == 0x68: return 'push' + w, '$' + num(s.u(n))
        if c == 0x6a: return 'push' + w, '$' + num(s.i(1))
        if c in (0x69, 0x6b):
            s.modrm()
            v = s.u(n) if c == 0x69 else s.i(1)
            return 'imul' + w, '$%s, %s, %s' % (num(v), s.ea(regs), regs[s.reg])
        if c == 0x6c: return 'insb', '%dx, %es:(%edi)'
        if c == 0x6d: return 'ins' + w, '%dx, %es:(%edi)'
        if c == 0x6e: return 'outsb', s.seg + '(%esi), %dx'
        if c == 0x6f: return 'outs' + w, s.seg + '(%esi), %dx'
        if 0x70 <= c < 0x80: return 'j' + CC[c & 15], s.rel(1)
        if 0x80 <= c < 0x84:
            s.modrm()
            if c == 0x81: return ALU[s.reg] + w, '$%s, %s' % (num(s.u(n)), s.ea(regs))
            v = num(s.i(1))
            return ALU[s.reg] + (w if c == 0x83 else 'b'), '$%s, %s' % (v, s.ea(regs if c == 0x83 else R8))
        if 0x84 <= c < 0x8c:
            s.modrm()
            r = regs if c & 1 else R8
            x, y = s.ea(r), r[s.reg]
            if c in (0x86, 0x87) and s.rm >= 0: x, y = y, x
            return ('test', 'xchg', 'mov', 'mov')[(c - 0x84) >> 1] + (w if c & 1 else 'b'), '%s, %s' % ((x, y) if c >= 0x8a else (y, x))
        if c in (0x8c, 0x8e):
            s.modrm()
            if not SEG[s.reg] or (c == 0x8e and s.reg == 1): raise Unknown()
            t = 'w' if s.rm < 0 else w
            if c == 0x8c: return 'mov' + t, '%s, %s' % (SEG[s.reg], s.ea(regs))
            return 'mov' + t, '%s, %s' % (s.ea(regs), SEG[s.reg])
        if c == 0x8d:
            s.modrm()
            if s.rm >= 0: raise Unknown()
            return 'lea' + w, '%s, %s' % (s.mem, regs[s.reg])
        if c == 0x8f:
            s.modrm()
            if s.reg: raise Unknown()
            return 'pop' + w, s.ea(regs)
        if 0x91 <= c < 0x98: return 'xchg' + w, '%s, %s' % (regs[c & 7], regs[0])
        if c in (0x9a, 0xea):
            v = s.u(n)
            return ('lcall' if c == 0x9a else 'ljmp') + w, '$%s, $%s' % (num(s.u(2)), num(v))
        if 0xa0 <= c < 0xa4:
            v = s.seg + num(s.u(4)); r = regs[0] if c & 1 else '%al'
            return 'mov' + (w if c & 1 else 'b'), '%s, %s' % ((r, v) if c & 2 else (v, r))
        if 0xa4 <= c < 0xb0 and c not in (0xa8, 0xa9):
            t, r = (w, regs[0]) if c & 1 else ('b', '%al')
            si, di = s.seg + '(%esi)', '%es:(%edi)'
            return {0xa4: ('movs' + t, si + ', ' + di), 0xa6: ('cmps' + t, di + ', ' + si), 0xaa: ('stos' + t, r + ', ' + di),
                    0xac: ('lods' + t, si + ', ' + r), 0xae: ('scas' + t, di + ', ' + r)}[c & 0xfe]
        if c == 0xa8: return 'testb', '$%s, %%al' % num(s.i(1))
        if c == 0xa9: return 'test' + w, '$%s, %s' % (num(s.u(n)), regs[0])
        if 0xb0 <= c < 0xb8: return 'movb', '$%s, %s' % (num(s.i(1)), R8[c & 7])
        if 0xb8 <= c < 0xc0: return 'mov' + w, '$%s, %s' % (num(s.u(n)), regs[c & 7])
        if c in (0xc0, 0xc1, 0xd0, 0xd1, 0xd2, 0xd3):
            s.modrm()
            t, r = (w, regs) if c & 1 else ('b', R8)
            x = s.ea(r)
            if c < 0xd0: x = '$%s, %s' % (num(s.i(1) if s.d[s.p] < 128 else s.u(1)), x)
            elif c >= 0xd2: x = '%cl, ' + x
            return SHIFT[s.reg] + t, x
        if c in (0xc2, 0xca): return ('ret' if c == 0xc2 else 'lret') + w, '$' + num(s.u(2))
        if c in (0xc4, 0xc5):
            s.modrm()
            if s.rm >= 0: raise Unknown()
            return ('les' if c == 0xc4 else 'lds') + w, '%s, %s' % (s.mem, regs[s.reg])
        if c in (0xc6, 0xc7):
            s.modrm()
            if s.reg: raise Unknown()
            if c == 0xc6: return 'movb', '$%s, %s' % (num(s.i(1)), s.ea(R8))
            return 'mov' + w, '$%s, %s' % (num(s.u(n)), s.ea(regs))
        if c == 0xc8: v = s.u(2); return 'enter', '$%s, $%s' % (num(v), num(s.u(1)))
        if c == 0xcd: return 'int', '$' + num(s.u(1))
        if c in (0xd4, 0xd5):
            v = s.i(1)
            return 'aam' if c == 0xd4 else 'aad', '' if v == 10 else '$' + num(v)
        if 0xd8 <= c < 0xe0: return s.x87(c)
        if 0xe0 <= c < 0xe4: return ('loopne', 'loope', 'loop', 'jecxz')[c & 3], s.rel(1)
        if c in (0xe4, 0xe5): return 'in' + (w if c & 1 else 'b'), '$%s, %s' % (num(s.u(1)), regs[0] if c & 1 else '%al')
        if c in (0xe6, 0xe7): return 'out' + (w if c & 1 else 'b'), '%s, $%s' % (regs[0] if c & 1 else '%al', num(s.u(1)))
        if c in (0xec, 0xed): return 'in' + (w if c & 1 else 'b'), '%%dx, %s' % (regs[0] if c & 1 else '%al')
        if c in (0xee, 0xef): return 'out' + (w if c & 1 else 'b'), '%s, %%dx' % (regs[0] if c & 1 else '%al')
        if c == 0xe8: return 'call' + w, s.rel(n)
        if c == 0xe9: return 'jmp', s.rel(n)
        if c == 0xeb: return 'jmp', s.rel(1)
        if c in (0xf6, 0xf7):
            s.modrm()
            t, r = (w, regs) if c & 1 else ('b', R8)
            if s.reg < 2:
                return 'test' + t, '$%s, %s' % (num(s.u(n) if c & 1 else s.i(1)), s.ea(r))
            return (None, None, 'not', 'neg', 'mul', 'imul', 'div', 'idiv')[s.reg] + t, s.ea(r)
        if c in (0xfe, 0xff):
            s.modrm()
            t, r = (w, regs) if c & 1 else ('b', R8)
            if s.reg < 2: return ('inc', 'dec')[s.reg] + t, s.ea(r)
            if c == 0xfe or s.reg == 7: raise Unknown()
            if s.reg == 6: return 'push' + w, s.ea(r)
            if s.reg in (3, 5) and s.rm >= 0: raise Unknown()
            return (None, None, 'call', 'lcall', 'jmp', 'ljmp')[s.reg] + w, '*' + s.ea(r)
        raise Unknown()

    def x87(s, c):
        s.modrm()
        g, st = s.reg, '%%st(%d)' % s.rm
        if s.rm < 0:
            if c in FMEM:
                m = FMEM[c][g]
                if not m: raise Unknown()
                return m, s.mem
            return {0xd8: 'f%ss', 0xda: 'fi%sl', 0xdc: 'f%sl', 0xde: 'fi%ss'}[c] % FAR[g], s.mem
        full = 0xc0 + 8 * g + s.rm
        if c == 0xd8: return 'f' + FAR[g], st if g in (2, 3) else st + ', %st'
        if c == 0xd9:
            if g < 2: return ('fld', 'fxch')[g], st
            if g == 3: return 'fstpnce', st
            if full in D9: return D9[full], ''
        if c == 0xda:
            if g < 4: return 'fcmov' + ('b', 'e', 'be', 'u')[g], st + ', %st'
            if full == 0xe9: return 'fucompp', ''
        if c == 0xdb:
            if g < 4: return 'fcmov' + ('nb', 'ne', 'nbe', 'nu')[g], st + ', %st'
            if full in (0xe2, 0xe3): return ('fnclex', 'fninit')[full - 0xe2], ''
            if g in (5, 6): return ('fucomi', 'fcomi')[g - 5], st + ', %st'
        if c == 0xdc:                    # AT&T swaps fsub and fsubr, fdiv and fdivr here, compared with Intel's manual
            if g not in (2, 3): return 'f' + FAR[g], '%st, ' + st
        if c == 0xdd:
            m = ('ffree', None, 'fst', 'fstp', 'fucom', 'fucomp', None, None)[g]
            if m: return m, st
        if c == 0xde:
            if full == 0xd9: return 'fcompp', ''
            if g not in (2, 3): return 'f' + FAR[g] + 'p', '%st, ' + st
        if c == 0xdf:
            if full == 0xe0: return 'fnstsw', '%ax'
            if g == 0: return 'ffreep', st
            if g in (5, 6): return ('fucompi', 'fcompi')[g - 5], st + ', %st'
        raise Unknown()

    def sse2(s, c):
        """The conversions and moves whose operands do not follow the usual pattern."""
        if s.o16 and s.rep: return None
        p = {0xf3: 'f3', 0xf2: 'f2'}.get(s.rep, '66' if s.o16 else ''); mem = s.rm < 0
        def to(m, frm, reg): return m, '%s, %s' % (s.ea(frm), reg[s.reg])
        def store(m, reg, dst): return m, '%s, %s' % (reg[s.reg], s.ea(dst))
        if c == 0x2a:
            return to('cvtpi2ps', MM, XMM) if not p else to('cvtpi2pd', MM, XMM) if p == '66' else to('cvtsi2s%sl' % ('s' if p == 'f3' else 'd'), R32, XMM)
        if c in (0x2c, 0x2d):
            t = 'cvtt' if c == 0x2c else 'cvt'
            return to(t + ('ps2pi' if not p else 'pd2pi'), XMM, MM) if p in ('', '66') else to(t + ('ss2si' if p == 'f3' else 'sd2si'), XMM, R32)
        m = {(0x5a, ''): 'cvtps2pd', (0x5a, '66'): 'cvtpd2ps', (0x5a, 'f3'): 'cvtss2sd', (0x5a, 'f2'): 'cvtsd2ss', (0x5b, ''): 'cvtdq2ps', (0x5b, '66'): 'cvtps2dq',
             (0x5b, 'f3'): 'cvttps2dq', (0xe6, '66'): 'cvttpd2dq', (0xe6, 'f3'): 'cvtdq2pd', (0xe6, 'f2'): 'cvtpd2dq', (0x6c, '66'): 'punpcklqdq',
             (0x6d, '66'): 'punpckhqdq', (0x6f, 'f3'): 'movdqu', (0x7e, 'f3'): 'movq'}.get((c, p))
        if m: return to(m, XMM, XMM)
        if (c, p) == (0x7f, 'f3'): return store('movdqu', XMM, XMM)
        if (c, p) == (0xd6, '66'): return store('movq', XMM, XMM)
        if (c, p) == (0xd6, 'f3') and not mem: return to('movq2dq', MM, XMM)
        if (c, p) == (0xd6, 'f2') and not mem: return to('movdq2q', XMM, MM)
        if c == 0xe7 and mem and p in ('', '66'): return store('movntdq', XMM, XMM) if p else store('movntq', MM, MM)
        if c == 0xf7 and not mem and p in ('', '66'): return to('maskmovdqu', XMM, XMM) if p else to('maskmovq', MM, MM)
        if c == 0xc3 and mem and not p: return store('movntil', R32, R32)
        if c == 0x50 and not mem and p in ('', '66'): return to('movmskpd' if p else 'movmskps', XMM, R32)
        if c == 0x70:
            r = XMM if p else MM; v = s.ea(r)
            return {'': 'pshufw', '66': 'pshufd', 'f3': 'pshufhw', 'f2': 'pshuflw'}[p], '$%s, %s, %s' % (num(s.u(1)), v, r[s.reg])
        if c == 0xc4 and p in ('', '66'): v = s.ea(R32); return 'pinsrw', '$%s, %s, %s' % (num(s.u(1)), v, (XMM if p else MM)[s.reg])
        if c == 0xc5 and p in ('', '66') and not mem: r = XMM if p else MM; return 'pextrw', '$%s, %s, %s' % (num(s.u(1)), r[s.rm], R32[s.reg])
        return None

    def two(s):
        c = s.u(1)
        w, n, regs = ('w', 2, R16) if s.o16 else ('l', 4, R32)
        if 0x80 <= c < 0x90: return 'j' + CC[c & 15], s.rel(n)
        if c == 0x0f:
            s.modrm()
            m = NOW.get(s.u(1))
            if not m: raise Unknown()
            return m, '%s, %s' % (s.ea(MM), MM[s.reg])
        if c in (0x05, 0x06, 0x08, 0x09, 0x0b, 0x0e, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x77, 0xa2, 0xaa):
            return {0x05: 'syscall', 0x06: 'clts', 0x08: 'invd', 0x09: 'wbinvd', 0x0b: 'ud2', 0x0e: 'femms', 0x30: 'wrmsr', 0x31: 'rdtsc',
                    0x32: 'rdmsr', 0x33: 'rdpmc', 0x34: 'sysenter', 0x35: 'sysexitl', 0x77: 'emms', 0xa2: 'cpuid', 0xaa: 'rsm'}[c], ''
        if c in (0xa0, 0xa1, 0xa8, 0xa9): return ('pop' if c & 1 else 'push') + w, '%fs' if c < 0xa8 else '%gs'
        if 0xc8 <= c < 0xd0: return 'bswapl', R32[c & 7]
        s.modrm()
        if c == 0x00:
            m = ('sldt', 'str', 'lldt', 'ltr', 'verr', 'verw', None, None)[s.reg]
            if not m: raise Unknown()
            return m + (w if s.reg < 2 and s.rm >= 0 else 'w'), s.ea(regs if s.reg < 2 else R16)
        if 0x40 <= c < 0x50: return 'cmov' + CC[c & 15] + w, '%s, %s' % (s.ea(regs), regs[s.reg])
        if 0x90 <= c < 0xa0: return 'set' + CC[c & 15], s.ea(R8)
        if c in (0xa4, 0xac): v = s.ea(regs); return ('shld' if c == 0xa4 else 'shrd') + w, '$%s, %s, %s' % (num(s.u(1)), regs[s.reg], v)
        if c in (0xa5, 0xad): return ('shld' if c == 0xa5 else 'shrd') + w, '%%cl, %s, %s' % (regs[s.reg], s.ea(regs))
        if c in (0xa3, 0xab, 0xb3, 0xbb): return {0xa3: 'bt', 0xab: 'bts', 0xb3: 'btr', 0xbb: 'btc'}[c] + w, '%s, %s' % (regs[s.reg], s.ea(regs))
        if c == 0xba and s.reg > 3: v = s.ea(regs); return ('bt', 'bts', 'btr', 'btc')[s.reg - 4] + w, '$%s, %s' % (num(s.i(1)), v)
        if c == 0xaf: return 'imul' + w, '%s, %s' % (s.ea(regs), regs[s.reg])
        if c in (0xb0, 0xb1, 0xc0, 0xc1):
            r = regs if c & 1 else R8
            return ('cmpxchg' if c < 0xc0 else 'xadd') + (w if c & 1 else 'b'), '%s, %s' % (r[s.reg], s.ea(r))
        if c in (0xb6, 0xbe): return ('movzb' if c == 0xb6 else 'movsb') + w, '%s, %s' % (s.ea(R8), regs[s.reg])
        if c in (0xb7, 0xbf): return ('movzw' if c == 0xb7 else 'movsw') + w, '%s, %s' % (s.ea(R16), regs[s.reg])
        if c in (0xbc, 0xbd): return ('bsf' if c == 0xbc else 'bsr') + w, '%s, %s' % (s.ea(regs), regs[s.reg])
        if c in (0x0d, 0x18) and s.rm < 0:
            m = ('prefetch', 'prefetchw')[s.reg] if c == 0x0d and s.reg < 2 else ('prefetchnta', 'prefetcht0', 'prefetcht1', 'prefetcht2')[s.reg] if c == 0x18 and s.reg < 4 else None
            if not m: raise Unknown()
            return m, s.ea(R32)
        if c == 0x1f and s.reg == 0: return 'nop' + w, s.ea(regs)
        if c == 0xc7 and s.reg == 1 and s.rm < 0: return 'cmpxchg8b', s.ea(R32)
        if c == 0xae and not s.o16 and not s.rep:
            m = ('fxsave', 'fxrstor', 'ldmxcsr', 'stmxcsr', None, None, None, 'clflush') if s.rm < 0 else (None,) * 5 + ('lfence', 'mfence', 'sfence')
            if not m[s.reg]: raise Unknown()
            return m[s.reg], s.ea(R32) if s.rm < 0 else ''
        out = s.sse2(c)
        if out: s.rep = 0; return out
        vec = XMM if s.o16 else MM
        if s.rep == 0 or c in MMX:
            if c in (0x71, 0x72, 0x73):
                m = {0x71: {2: 'psrlw', 4: 'psraw', 6: 'psllw'}, 0x72: {2: 'psrld', 4: 'psrad', 6: 'pslld'},
                     0x73: {2: 'psrlq', 6: 'psllq', 3: s.o16 and 'psrldq', 7: s.o16 and 'pslldq'}}[c].get(s.reg)
                if not m or s.rm < 0: raise Unknown()
                return m, '$%s, %s' % (num(s.u(1)), vec[s.rm])
            if s.rep == 0 and c in MMX: return MMX[c], '%s, %s' % (s.ea(vec), vec[s.reg])
            if c == 0x6e: return 'movd', '%s, %s' % (s.ea(R32), vec[s.reg])
            if c == 0x7e: return 'movd', '%s, %s' % (vec[s.reg], s.ea(R32))
            if c == 0xd7 and s.rm >= 0: return 'pmovmskb', '%s, %s' % (vec[s.rm], R32[s.reg])
            if c == 0x6f: return 'movdqa' if s.o16 else 'movq', '%s, %s' % (s.ea(vec), vec[s.reg])
            if c == 0x7f: return 'movdqa' if s.o16 else 'movq', '%s, %s' % (vec[s.reg], s.ea(vec))
        kind = {(0, False): 'ps', (0, True): 'pd', (0xf3, False): 'ss', (0xf2, False): 'sd'}.get((s.rep, s.o16))
        if not kind: raise Unknown()
        x, r = s.ea(XMM), XMM[s.reg]
        out = None
        if c in (0x10, 0x11):
            m = ('movu' if kind[0] == 'p' else 'mov') + kind
            out = (m, x, r) if c == 0x10 else (m, r, x)
        elif c in SSE and not (c in (0x52, 0x53) and kind[1] == 'd') and not (c in (0x54, 0x55, 0x56, 0x57) and kind[0] == 's'):
            out = SSE[c] + kind, x, r
        elif c == 0xc2:
            k = s.u(1)
            if k < 8: out = 'cmp' + CMP[k] + kind, x, r
        elif kind[0] == 'p':
            if c in (0x12, 0x16) and s.rm >= 0 and kind == 'ps': out = ('movhlps' if c == 0x12 else 'movlhps'), x, r
            elif c in (0x12, 0x16) and s.rm < 0: out = ('movl' if c == 0x12 else 'movh') + kind, x, r
            elif c in (0x13, 0x17) and s.rm < 0: out = ('movl' if c == 0x13 else 'movh') + kind, r, x
            elif c in (0x14, 0x15): out = ('unpckl' if c == 0x14 else 'unpckh') + kind, x, r
            elif c == 0x28: out = 'mova' + kind, x, r
            elif c == 0x29: out = 'mova' + kind, r, x
            elif c == 0x2b and s.rm < 0: out = 'movnt' + kind, r, x
            elif c in (0x2e, 0x2f): out = ('ucomis' if c == 0x2e else 'comis') + kind[1], x, r
            elif c == 0xc6: return 'shuf' + kind, '$%s, %s, %s' % (num(s.u(1)), x, r)
        if not out: raise Unknown()
        s.rep = 0
        return out[0], '%s, %s' % (out[1], out[2])


def disassemble(data, base, lo, hi):
    """[(address, mnemonic, operands)] from lo to hi; data are the bytes that start at base."""
    c, a, out = Code(data, base), lo, []
    while a < hi:
        k = a - base
        if data[k:k + 8] == bytes(8):        # eight zeros or more are not code: skipped in steps of four, as objdump does
            e = k + 8
            while e < len(data) and base + e < hi and not data[e]: e += 1
            a += (e - k) & ~3
            continue
        try:
            n, m, o = c.one(a)
            if a + n > hi: raise Unknown()
        except Unknown:
            a += max(1, c.p - (a - base))   # left out of the list, like what objdump calls <unknown>
            continue
        out.append((a, m, o))
        a += n
    return out
