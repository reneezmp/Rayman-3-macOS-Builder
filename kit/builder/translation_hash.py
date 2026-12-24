#!/usr/bin/python3
"""Print one hash of every generated C file in a build folder.

usage: translation_hash.py <build folder> <subfolder>...

The names are sorted as relative paths.  No dates, absolute paths or Python's
hash order take part, so the answer is the same in another folder, on another
Mac and with another PYTHONHASHSEED.
"""
import hashlib, os, sys

def translation_hash(build, subs):
    h = hashlib.sha256()
    files = []
    for sub in subs:
        d = os.path.join(build, sub)
        if not os.path.isdir(d):
            raise SystemExit('missing generated code folder: %s' % d)
        for name in os.listdir(d):
            if name.endswith('.c'):
                files.append((sub + '/' + name, os.path.join(d, name)))
    for rel, path in sorted(files):
        h.update(rel.encode('utf-8'))
        h.update(b'\0')
        with open(path, 'rb') as f:
            h.update(f.read())
        h.update(b'\0')
    return h.hexdigest()

if __name__ == '__main__':
    if len(sys.argv) < 3:
        raise SystemExit('usage: translation_hash.py <build folder> <subfolder>...')
    print(translation_hash(sys.argv[1], sys.argv[2:]))
