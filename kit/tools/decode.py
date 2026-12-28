"""Decode an exe or a DLL into an instruction map and a list of functions.

usage: decode.py <pe file> <out.pkl>

The base and ranges come from the PE file.  An exe is decoded from its entry point, its data
tables and immediates; a DLL from its exports and the code addresses in its relocations.
"""
import collections, os, pickle, re, struct, sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import x86dis

DIRECT = re.compile(r'0x([0-9a-f]+)$')
TABLE = re.compile(r'\*0x([0-9a-f]+)\(,%\w+,4\)$')
IMM = re.compile(r'\$0x([0-9a-f]+)')

class Image:
    def __init__(s, path):
        s.d = open(path, 'rb').read(); pe, = struct.unpack_from('<I', s.d, 60); s.pe = pe
        n, = struct.unpack_from('<H', s.d, pe + 6); oh, = struct.unpack_from('<H', s.d, pe + 20)
        s.base, = struct.unpack_from('<I', s.d, pe + 24 + 28)
        s.dll = bool(struct.unpack_from('<H', s.d, pe + 22)[0] & 0x2000)
        s.sec = []; code = []
        for i in range(n):
            name, vs, va, rs, rp = struct.unpack_from('<8sIIII', s.d, pe + 24 + oh + 40 * i)
            flags, = struct.unpack_from('<I', s.d, pe + 24 + oh + 40 * i + 36); s.sec.append((name.rstrip(b'\0'), vs, va, rs, rp))
            if name[:6] == b'.text\0' or s.dll and flags & 0x20: code.append((vs, va, rs, rp))
        # Some libraries spread their code over several sections. Here it is one piece from the first to the last, with int3 between them.
        s.lo = s.base + min(c[1] for c in code); s.hi = s.base + max(va + vs for vs, va, _, _ in code)
        end = max(va + rs for _, va, rs, _ in code) + s.base; s.code = bytearray(b'\xcc' * (end - s.lo))
        for vs, va, rs, rp in code: s.code[s.base + va - s.lo:s.base + va - s.lo + rs] = s.d[rp:rp + rs]
        s.code = bytes(s.code)
        s.entry = s.base + struct.unpack_from('<I', s.d, pe + 40)[0]
    def file_data(s, rva):
        for name, vs, va, rs, rp in s.sec:
            if va <= rva < va + rs: return rp + rva - va
        return None
    def u32(s, a):
        for name, vs, va, rs, rp in s.sec:
            if s.base + va <= a <= s.base + va + rs - 4:
                return struct.unpack_from('<I', s.d, rp + a - s.base - va)[0]
    def text_range(s): return s.lo, s.hi
    def disassemble(s, lo, hi): return x86dis.disassemble(s.code, s.lo, lo, min(hi, s.lo + len(s.code)))
    def gaps(s, reach, ins, nxt):
        """{address: where the next instruction should begin}, if the disassembler left something out there."""
        out = {}; c = x86dis.Code(s.code, s.lo)
        for a in reach:
            if a in nxt and ins[a][0] not in ('jmp', 'jmpl', 'retl', 'int3', 'hlt'):
                b = a + c.one(a)[0]
                if nxt[a] != b: out[a] = b
        return out
    def table_range(s):
        lo = hi = 0
        for name, vs, va, rs, rp in s.sec:
            if name == b'.rdata': lo = s.base + va
            elif name == b'.data': hi = s.base + va + rs
        return lo, hi
    def directory(s, i):
        rva, sz = struct.unpack_from('<II', s.d, s.pe + 24 + 96 + 8 * i)
        return (s.base + rva, sz) if rva and sz else (0, 0)
    def import_range(s):
        lo, sz = s.directory(12)
        return (lo, lo + sz) if lo else (0, 0)
    def exports(s):
        lo, sz = s.directory(0)
        if not lo: return []
        p = s.file_data(lo - s.base)
        n, = struct.unpack_from('<I', s.d, p + 20)
        fn, = struct.unpack_from('<I', s.d, p + 28)
        tlo, thi = s.text_range(); out = []
        for i in range(n):
            v = s.u32(s.base + fn + 4 * i)
            if v and tlo <= s.base + v < thi: out.append(s.base + v)
        return out
    def reloc_code(s):
        lo, sz = s.directory(5)
        if not lo: return []
        p = s.file_data(lo - s.base)
        if p is None: return []
        end = p + sz
        out = []; tlo, thi = s.text_range()
        while p < end:
            page, n = struct.unpack_from('<II', s.d, p)
            if not n: break
            for k in range((n - 8) // 2):
                e, = struct.unpack_from('<H', s.d, p + 8 + 2 * k)
                if e >> 12 == 3:
                    a = s.base + page + (e & 0xfff); v = s.u32(a)
                    if not (tlo <= a < thi) and v is not None and tlo <= v < thi: out.append(v)
            p += n
        return out

def main(exe, out):
    img = Image(exe); ins = {}; nxt = {}
    text_lo, text_hi = img.text_range()
    def code(a): return text_lo <= a < text_hi
    objdump = img.disassemble
    lin = objdump(text_lo, text_hi)
    def last(ch):      # the pairs below leave out the final instruction: keep it if nothing has to follow it
        if ch and ch[-1][1] in ('retl', 'jmp', 'jmpl'): ins[ch[-1][0]] = ch[-1][1:]
    for (a, m, o), (b, _, _) in zip(lin, lin[1:]): ins[a] = (m, o); nxt[a] = b
    last(lin)
    bad = {}
    def resync(t):
        """The linear listing went out of step here (junk bytes between functions): decode again from t."""
        ch = objdump(t, min(t + 0x400, text_hi))
        if not ch or ch[0][0] != t: bad[t] = 'no decode'; return False
        for (a, m, o), (b, _, _) in zip(ch, ch[1:]):
            if a in ins: return True
            if '(bad)' in m or m == '<unknown>': bad[t] = 'junk at %x' % a; return False
            ins[a] = (m, o); nxt[a] = b
        if t + 0x400 >= text_hi: last(ch)
        return True
    funcs = {img.entry: 'entry'}
    if img.dll:
        for a in img.exports(): funcs.setdefault(a, 'call')
        for a in img.reloc_code(): funcs.setdefault(a, 'table')
    else:
        lo, hi = img.table_range()
        for a in range(lo, hi, 4):
            v = img.u32(a)
            if v and code(v): funcs.setdefault(v, 'table')
        for a, m, o in lin:
            if m in ('pushl', 'movl'):
                k = IMM.match(o)
                if k and code(int(k[1], 16)): funcs.setdefault(int(k[1], 16), 'imm')
    reach = set(); tables = {}; st = collections.Counter(); todo = list(funcs); jt = set()
    while todo:
        a = todo.pop()
        while a not in reach:
            if not code(a): bad[a] = 'outside .text'; break
            if a not in ins:
                st['resync'] += 1
                if not resync(a): break
                if a not in ins: break
            reach.add(a); m, o = ins[a]; k = DIRECT.match(o)
            if m in ('pushl', 'movl'):    # the linear listing above misses the parts that were decoded again
                q = IMM.match(o)
                if q and code(int(q[1], 16)) and int(q[1], 16) not in funcs: funcs[int(q[1], 16)] = 'imm'; todo.append(int(q[1], 16))
            if m == 'calll' and k:
                t = int(k[1], 16); funcs[t] = 'call'; todo.append(t)
            elif m in ('jmp', 'jmpl'):
                if k: a = int(k[1], 16); continue
                q = TABLE.match(o)
                if q:
                    tbl = int(q[1], 16); b = tbl; L = []; skipped = 0
                    while len(L) < 1024:
                        v = img.u32(b)
                        if not v: break
                        if code(v):
                            L.append(v); b += 4
                        elif L or skipped >= 8: break
                        else: skipped += 1; b += 4
                    q = tbl - 4; back = 0     # "lea 0(%ecx),%ecx" pads before a table (8d 49 00): it is not an entry
                    while back < 16 and code(img.u32(q)) and not (img.u32(q) >> 8 == 0x498d and abs(img.u32(q) - a) > 0x1000):
                        L.append(img.u32(q)); q -= 4; back += 1
                    tables[a] = L; jt.update(L); todo += L
                break
            elif (m[0] == 'j' or m.startswith('loop')) and k: todo.append(int(k[1], 16))
            elif m.startswith('ret') or m in ('int3', 'hlt'): break
            if a not in nxt: break
            a = nxt[a]
    for t in jt:                      # an immediate switch label is not a function;
        if funcs.get(t) == 'imm': del funcs[t]  # a table entry may be a handler tail-called from the switch
    for t in bad: funcs.pop(t, None)
    gaps = img.gaps(reach, ins, nxt)
    ilo, ihi = img.import_range()
    D = dict(ins=ins, nxt=nxt, reach=reach, funcs=funcs, tables=tables, bad=bad, gaps=gaps,
             base=img.base, text_lo=text_lo, text_hi=text_hi, import_lo=ilo, import_hi=ihi, dll=img.dll, mmx=img.dll)
    with open(out + '.part', 'wb') as f: pickle.dump(D, f)
    os.replace(out + '.part', out)                 # whole, or not there: a stopped run must not leave half a map
    print('instructions', len(reach), 'functions', dict(collections.Counter(funcs.values())), 'jump tables', len(tables),
          'resynced', st['resync'], 'undecodable', len(bad), 'unknown instructions inside code', len(gaps))
    if '-v' in sys.argv:
        for t, w in sorted(bad.items())[:60]: print('  %x %s' % (t, w))

main(sys.argv[1], sys.argv[2])
