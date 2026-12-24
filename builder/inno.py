"""Read the shop's installer (GOG, Inno Setup 5.5.x) with the standard library only. Nothing from it is ever run.

Two kinds are known:
  plain    (about 2012 to 2016)  every file is stored whole, with its SHA-1
  in parts (about 2017 to now)   files are cut into parts, named by MD5, and put together by a script

    with open(path, 'rb') as f:
        i = open_installer(f, size)      Other: not such an installer.  Bad: damaged
        i.names()                        {path: size, or None when the installer does not say}
        i.read(path)                     the contents in pieces, each checked against the installer's own sums
"""
import hashlib, lzma, re, struct, zlib

MAGIC = b'rDlPtS\xcd\xe6\xd7\x7b\x0b\x2a'
KNOWN = re.compile(rb'Inno Setup Setup Data \(5\.5\.[0-9]\) \(u\)$')
PARTS = re.compile(r"after_install\('([0-9a-f]{32})', \d+, \d+\)|before_install\('([0-9a-f]{32})', '([^']+)', (\d+)\)")


class Bad(Exception):           # the installer, or a piece of it, does not check out
    pass


class Other(Exception):         # not an installer of a kind we know
    pass


def block(f):
    head = f.read(9)
    if len(head) < 9: raise Bad()
    crc, left, packed = struct.unpack('<IIB', head)
    o = []
    while left > 0:
        c = f.read(4); n = min(4096, left - 4)
        if len(c) < 4 or n <= 0: raise Bad()
        d = f.read(n)
        if len(d) != n or zlib.crc32(d) != struct.unpack('<I', c)[0]: raise Bad()
        left -= 4 + n; o.append(d)
    o = b''.join(o)
    if not packed: return o
    try:
        p = o[0]; size, = struct.unpack_from('<I', o, 1)
        lz = {'id': lzma.FILTER_LZMA1, 'lc': p % 9, 'lp': p // 9 % 5, 'pb': p // 45, 'dict_size': size}
        return lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[lz]).decompress(o[5:])
    except (lzma.LZMAError, struct.error, IndexError, ValueError):
        raise Bad()


def calls(b):
    """Undo Inno's change to the targets of call and jmp in programs (made in pieces of 64 KB)."""
    b = bytearray(b)
    for s in range(0, len(b), 65536):
        i, end = s, min(s + 65536, len(b)) - 4
        while i < end:
            if b[i] not in (0xe8, 0xe9): i += 1; continue
            i += 1
            if b[i + 3] in (0, 255):
                rel = (b[i] | b[i + 1] << 8 | b[i + 2] << 16) - (i + 4) & 0xffffff
                if rel & 0x800000: b[i + 3] ^= 255
                b[i], b[i + 1], b[i + 2] = rel & 255, rel >> 8 & 255, rel >> 16
            i += 4
    return bytes(b)


def safe(path):
    p = path.replace('\\', '/').lstrip('/')
    if not p or re.match(r'^[A-Za-z]:', p) or '..' in p.split('/') or '{' in p: raise Bad()
    return p


class Installer(object):
    def __init__(s, f, data, table):
        s.f, s.data, s.table, s.files = f, data, table, {}

    def stored(s, k):
        """One stored piece, unpacked and checked against its SHA-1."""
        first, last, start, offset, size, packed, sha, when, v1, v2, flags = s.table[k]
        s.f.seek(s.data + start)
        if s.f.read(4) != b'zlb\x1a': raise Bad()
        x = s.f.read(packed)
        if len(x) != packed: raise Bad()
        try:
            if flags & 0x80 and size:
                q = x[0]; lz = {'id': lzma.FILTER_LZMA2, 'dict_size': (2 | q & 1) << (q // 2 + 11)}
                x = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[lz]).decompress(x[1:])
            elif not flags & 0x80 and packed != size:
                x = zlib.decompress(x)
        except (lzma.LZMAError, zlib.error, IndexError):
            raise Bad()
        x = x[offset:offset + size]
        if flags & 0x10: x = calls(x)
        if len(x) != size or hashlib.sha1(x).digest() != sha: raise Bad()
        return x


class Plain(Installer):
    def names(s):
        return {p: s.table[k][4] for p, k in s.files.items()}

    def read(s, path):
        yield s.stored(s.files[path])


class InParts(Installer):
    where = None

    def names(s):
        return {p: None for p in s.files}

    def read(s, path):
        if s.where is None:                       # which stored piece is which part: only its contents tell
            s.where = {}
            for k in range(len(s.table)):
                try: s.where[hashlib.md5(zlib.decompress(s.stored(k))).hexdigest()] = k
                except (Bad, zlib.error): pass    # the installer's own files; a damaged part is missed below
        md5, parts = s.files[path]
        h = hashlib.md5()
        for part in parts:
            if part not in s.where: raise Bad()
            x = zlib.decompress(s.stored(s.where[part])); h.update(x)
            yield x
        if h.hexdigest() != md5: raise Bad()


def plain_files(records, pieces):
    """File records: 10 texts (the 2nd is the target), Windows versions, place in the table."""
    files, at, key = {}, 0, '{app}'.encode('utf-16le')
    while True:
        at = records.find(key, at)
        if at < 0: return files
        p, texts = at - 8, []
        try:
            for _ in range(10):
                n, = struct.unpack_from('<I', records, p)
                if n > 4096 or n % 2: raise ValueError
                texts.append(records[p + 4:p + 4 + n].decode('utf-16le')); p += 4 + n
            k, = struct.unpack_from('<I', records, p + 20)
            if not texts[0] and len(texts[1]) > 6 and k < pieces: files[safe(texts[1][5:])] = k
        except (ValueError, struct.error): pass
        at += 2


def files_in_parts(records):
    found = []
    for odd in (0, 1):
        found += [(2 * m.start() + odd, m.groups()) for m in PARTS.finditer(records[odd:].decode('utf-16le', 'ignore'))]
    files, last = [], None
    for _, (part, md5, path, n) in sorted(found):
        if part:
            last = part
            if files and len(files[-1][3]) < files[-1][2]: files[-1][3].append(part)
        else: files.append((path, md5, int(n), [last]))
    if any(len(parts) != n or None in parts for _, _, n, parts in files): raise Bad()
    return {safe(path): (md5, parts) for path, md5, n, parts in files}


def open_installer(f, size):
    head = f.read(1 << 21); i = head.find(MAGIC)
    if i < 0 or i + 40 > len(head): raise Other()
    script, data = struct.unpack_from('<II', head, i + 32)
    if script >= size or data >= size: raise Bad()
    f.seek(script); name = f.read(64)
    if len(name) < 64: raise Bad()
    if not KNOWN.match(name.rstrip(b'\0')): raise Other()
    records, table = block(f), block(f)
    if len(table) % 74: raise Bad()
    table = [struct.unpack_from('<IIIQQQ20sqIIH', table, k) for k in range(0, len(table), 74)]
    if any(data + e[2] + 4 + e[5] > size for e in table): raise Bad()       # the file must be as long as the table says
    parts = files_in_parts(records)
    i = (InParts if parts else Plain)(f, data, table)
    i.files = parts or plain_files(records, len(table))
    return i
