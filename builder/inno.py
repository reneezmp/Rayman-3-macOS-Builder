"""Read the shop's installer (GOG, Inno Setup 5.5 and 5.6) with the standard library only. Nothing from it is ever run.

Two kinds are known:
  plain    (about 2012 to 2016)  every file is stored whole, with its SHA-1
  in parts (about 2017 to now)   files are cut into parts, named by MD5, and put together by a script
Either kind can be one file, or a small setup_x.exe with its data in slices (setup_x-1.bin, -2.bin ...) beside it.

    with open(path, 'rb') as f:
        i = open_installer(f, size)      Other: not such an installer.  Bad: damaged
        i.names()                        {path: size, or None when the installer does not say}
        i.read(path)                     the contents in pieces, checked against the installer's own sums: a
                                         damaged file raises Bad, at the latest after its last piece
        i.size(path), i.total(paths)     unpacked bytes, to look at the disk first
        i.unpack(folder, want, progress) the chosen files (all of them, a list, or a test of the path)

    inno.py <setup.exe> [folder] [--only PATTERN]...    the same as a child process; without a folder it only checks
"""
import hashlib, lzma, os, re, struct, sys, zlib

MAGIC = b'rDlPtS\xcd\xe6\xd7\x7b\x0b\x2a'
KNOWN = re.compile(rb'Inno Setup Setup Data \(5\.[56]\.[0-9]\) \(u\)$')
SLICE = b'idska32\x1a'                                       # then the slice's own length, 4 bytes
STEP = 1 << 20                                             # how much is held at once: the player may have little memory
PARTS = re.compile(r"after_install\('([0-9a-f]{32})', \d+, (\d+)\)|before_install\('([0-9a-f]{32})', '([^']+)', (\d+)\)")


class Bad(Exception):           # the installer, or a piece of it, does not check out
    pass


class Missing(Bad):             # a slice is not there or not whole; the text is for the player, .name is the file
    def __init__(self, name, exe, why='is missing'):
        Bad.__init__(self, 'The file "%s" %s. Download it again from the same place as "%s", put both in the same '
                           'folder, then try again.' % (name, why, exe))
        self.name = name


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


def calls(b, base=0):
    """Undo Inno's change to the targets of call and jmp in programs (made in pieces of 64 KB).
    base: where b lies in the file, a multiple of 64 KB."""
    b = bytearray(b)
    for s in range(0, len(b), 65536):
        i, end = s, min(s + 65536, len(b)) - 4
        while i < end:
            if b[i] not in (0xe8, 0xe9): i += 1; continue
            i += 1
            if b[i + 3] in (0, 255):
                rel = (b[i] | b[i + 1] << 8 | b[i + 2] << 16) - (base + i + 4) & 0xffffff
                if rel & 0x800000: b[i + 3] ^= 255
                b[i], b[i + 1], b[i + 2] = rel & 255, rel >> 8 & 255, rel >> 16
            i += 4
    return bytes(b)


def safe(path):
    p = path.replace('\\', '/').lstrip('/')
    if not p or re.match(r'^[A-Za-z]:', p) or '..' in p.split('/') or '{' in p: raise Bad()
    return p


def unzip(d, pieces):
    """Unpack a stream (zlib or lzma2) with no more than STEP bytes coming out at a time."""
    z = hasattr(d, 'unconsumed_tail')
    try:
        for x in pieces:
            while not d.eof:
                y = d.decompress(x, STEP)
                if y: yield y
                x = d.unconsumed_tail if z else b''
                if not x and (len(y) < STEP if z else d.needs_input): break
    except (lzma.LZMAError, zlib.error):
        raise Bad()
    if not d.eof: raise Bad()


class Installer(object):
    def __init__(s, f, data, table, slices=None):
        s.f, s.data, s.table, s.slices, s.files = f, data, table, slices, {}

    def raw(s, k):
        """The bytes of one stored piece as they lie in the installer; in slices it runs on into the next one."""
        first, last, start, offset, size, packed = s.table[k][:6]
        left, at, no = packed + 4, start if s.slices else s.data + start, first
        magic = b''
        while left:
            if s.slices and no > last: raise Bad()
            g = open(s.slices[no], 'rb') if s.slices else s.f
            try:
                while left:
                    g.seek(at)
                    x = g.read(min(left, STEP))
                    if not x: break
                    left -= len(x); at += len(x)
                    if len(magic) < 4:
                        n = 4 - len(magic); magic += x[:n]; x = x[n:]
                        if not b'zlb\x1a'.startswith(magic): raise Bad()
                    if x: yield x
            finally:
                if s.slices: g.close()
            if left and not s.slices: raise Bad()
            at, no = 12, no + 1

    def pieces(s, k):
        """One stored piece, unpacked bit by bit and checked against its SHA-1 at the end."""
        first, last, start, offset, size, packed, sha, when, v1, v2, flags = s.table[k]
        x = s.raw(k)
        if flags & 0x80 and size:
            q = next(x, b'')
            if not q or q[0] > 40: raise Bad()
            lz = {'id': lzma.FILTER_LZMA2, 'dict_size': min((2 | q[0] & 1) << (q[0] // 2 + 11), 0xffffffff)}
            def after(head=q[1:], rest=x):
                yield head
                yield from rest
            x = unzip(lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[lz]), after())
        elif not flags & 0x80 and packed != size:
            x = unzip(zlib.decompressobj(), x)
        h, held, done, left, skip = hashlib.sha1(), b'', 0, size, offset
        for y in x:
            if skip:
                n = min(skip, len(y)); y = y[n:]; skip -= n
            y = y[:left]; left -= len(y)
            if flags & 0x10:                      # that change is undone in blocks of 64 KB from the file's start
                y = held + y
                n = len(y) if not left else len(y) & ~65535
                y, held = calls(y[:n], done), y[n:]
                done += n
            if y:
                h.update(y)
                yield y
            if not left: break
        if left or h.digest() != sha: raise Bad()

    def stored(s, k):
        """The whole of one stored piece (for small ones)."""
        return b''.join(s.pieces(k))

    def total(s, paths=None):
        return sum(s.size(p) for p in (s.files if paths is None else paths))

    def unpack(s, folder, want=None, progress=None):
        """Write the chosen files under folder (None: only check them). progress(bytes done, bytes in all)."""
        paths = [p for p in s.files if want(p)] if callable(want) else list(s.files if want is None else want)
        done, whole = 0, s.total(paths)
        for path in paths:
            target = folder and os.path.join(folder, path)
            if target: os.makedirs(os.path.dirname(target), exist_ok=True)
            try:
                with open(target or os.devnull, 'wb') as o:
                    for x in s.read(path):
                        o.write(x); done += len(x)
                        if progress: progress(done, whole)
            except BaseException:
                if target and os.path.exists(target): os.remove(target)      # never leave a file that looks finished
                raise
        return done


class Plain(Installer):
    def names(s):
        return {p: s.table[k][4] for p, k in s.files.items()}

    def size(s, path):
        return s.table[s.files[path]][4]

    def read(s, path):
        return s.pieces(s.files[path])


class InParts(Installer):
    where, found = None, False

    def names(s):
        return {p: None for p in s.files}

    def size(s, path):
        return sum(s.sizes[part] for part in s.files[path][1])

    def place(s, part):
        """Which stored piece is this part. The script's records say it; if not, only the contents tell."""
        if part not in s.where and not s.found:
            s.found = True
            for k in range(len(s.table)):
                h = hashlib.md5()
                try:
                    for x in unzip(zlib.decompressobj(), s.pieces(k)): h.update(x)
                    s.where[h.hexdigest()] = k
                except Missing: raise
                except Bad: pass            # the installer's own files; a damaged part is missed below
        if part not in s.where: raise Bad()
        return s.where[part]

    def read(s, path):
        md5, parts = s.files[path]
        h = hashlib.md5()
        for part in parts:
            for x in unzip(zlib.decompressobj(), s.pieces(s.place(part))):
                h.update(x)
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


def places(records, pieces):
    """{part: place in the table}. After a part's after_install come one more text, two Windows versions, the place."""
    where, key = {}, "after_install('".encode('utf-16le')
    at = records.find(key)
    while at >= 0:
        try:
            part = records[at + len(key):at + len(key) + 64].decode('utf-16le')
            p = at + struct.unpack_from('<I', records, at - 4)[0]
            p += 4 + struct.unpack_from('<I', records, p)[0]
            k, = struct.unpack_from('<I', records, p + 20)
            if k < pieces: where[part] = k
        except (ValueError, struct.error): pass
        at = records.find(key, at + 2)
    return where


def files_in_parts(records, sizes=None):
    found = []
    for odd in (0, 1):
        found += [(2 * m.start() + odd, m.groups()) for m in PARTS.finditer(records[odd:].decode('utf-16le', 'ignore'))]
    files, last = [], None
    for _, (part, size, md5, path, n) in sorted(found):
        if part:
            last = part
            if sizes is not None: sizes[part] = int(size)
            if files and len(files[-1][3]) < files[-1][2]: files[-1][3].append(part)
        else: files.append((path, md5, int(n), [last]))
    if any(len(parts) != n or None in parts for _, _, n, parts in files): raise Bad()
    return {safe(path): (md5, parts) for path, md5, n, parts in files}


def slices(exe, table):
    """The files that hold the data: beside the .exe, of the same name plus -1.bin, -2.bin ... A browser may have
    put " (1)" into a name. Each says its own length, and every stored piece must lie inside them."""
    folder, name = os.path.split(os.path.abspath(exe))
    stem = os.path.splitext(name)[0]
    stems = [stem, re.sub(r' \(\d+\)$', '', stem)]
    try: there = sorted(os.listdir(folder))
    except OSError: there = []
    found, lengths = [], []
    for no in range(max([e[1] for e in table] + [0]) + 1):
        wanted = '%s-%d.bin' % (stems[1], no + 1)
        tries = ['%s-%d.bin' % (x, no + 1) for x in stems]
        for x in stems:
            tries += [n for n in there if re.match(r'%s-%d \(\d+\)\.bin$' % (re.escape(x), no + 1), n, re.I)]
        why = None
        for n in tries:
            path = os.path.join(folder, n)
            try:
                with open(path, 'rb') as g:
                    head, length = g.read(12), os.fstat(g.fileno()).st_size
            except OSError: continue
            if head[:8] == SLICE and len(head) == 12 and struct.unpack_from('<I', head, 8)[0] == length:
                found.append(path); lengths.append(length)
                break
            why = why or (n, 'is not complete or is damaged')
        else:
            raise Missing(why[0], name, why[1]) if why else Missing(wanted, name)
    for first, last, start, offset, size, packed in (e[:6] for e in table):
        no, left = first, packed + 4 - (lengths[first] - start if first < len(lengths) else 0)
        while left > 0 and no < last:
            no += 1; left -= lengths[no] - 12
        if no != last or left > 0 or start > lengths[first]: raise Bad()
    return found


def open_installer(f, size):
    """f: the .exe, opened to read; size: its length. For an installer in slices, f.name says where to look."""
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
    beside = None
    if not data:                                             # nothing inside: the data is in slices
        if not isinstance(getattr(f, 'name', None), str): raise Bad()
        beside = slices(f.name, table)
    elif any(data + e[2] + 4 + e[5] > size for e in table): raise Bad()     # the file must be as long as the table says
    sizes = {}
    parts = files_in_parts(records, sizes)
    i = (InParts if parts else Plain)(f, data, table, beside)
    i.files = parts or plain_files(records, len(table))
    if parts: i.sizes, i.where = sizes, places(records, len(table))
    return i


def main(args):
    import fnmatch
    only = []
    while '--only' in args:
        k = args.index('--only'); only.append(args[k + 1]); del args[k:k + 2]
    if not 1 <= len(args) <= 2: raise SystemExit(__doc__)
    told = [-1]

    def progress(done, whole):
        if done * 200 // max(whole, 1) != told[0]:
            told[0] = done * 200 // max(whole, 1)
            print('@unpacked %d' % done, flush=True)

    try:
        with open(args[0], 'rb') as f:
            i = open_installer(f, os.path.getsize(args[0]))
            paths = [p for p in i.files if not only or any(fnmatch.fnmatch(p, o) for o in only)]
            print('@size %d' % i.total(paths), flush=True)
            i.unpack(args[1] if len(args) > 1 else None, paths, progress)
            print('@files %d' % len(paths))
    except Missing as e:
        raise SystemExit(str(e))
    except Bad:
        raise SystemExit('The installer is damaged. Download it again.')
    except Other:
        raise SystemExit('This is not an installer that can be read here.')


if __name__ == '__main__':
    main(sys.argv[1:])
