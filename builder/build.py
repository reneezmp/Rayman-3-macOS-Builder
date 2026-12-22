#!/usr/bin/python3
"""Make Rayman 3.app from the owner's own GOG installer (or installed game folder), on this Mac.

How build.py talks to the window (this text goes at the top of builder/build.py).
  /usr/bin/python3 -I builder/build.py [--machine] [--both-chips] [--output <folder>] <installer or folder>
  /usr/bin/python3 -I builder/build.py [--machine] --empty-cache
With --machine, stdout has one message per line, UTF-8, flushed at once, fields separated by one TAB:
  STEP      <number> <total> <key> <text>   a step begins. Keys in order: check unpack translate compile pack try deliver
  PROGRESS  <0-100>                         of the whole work; it never goes down
  ASK       running <text>                  the game is open. The window writes "ok" (try again) or "cancel" and a newline to stdin
  DONE      <path of the app> <bytes in the work folder>
  EMPTIED   <bytes freed>                   answer to --empty-cache
  ERROR     <code> <text> <path of the log> the end, nothing was delivered
  CANCELLED <text>                          the end, after SIGTERM or SIGINT, or the answer "cancel"
Exit codes: 0 done, 1 error, 130 cancelled. <text> is ready to show, already in the player's language, and may be two or three sentences, without newlines.
Error codes: tools license macos space source-missing source-kind source-damaged source-version source-incomplete dest translation compile trial busy internal
("busy": another builder is working in the same work folder.)
Environment, also used by the tests:
  R3_BUILDER_LANG=en|fr     otherwise the first preferred macOS language: French if it starts with "fr", else English
  R3_BUILDER_WORK=<folder>  instead of ~/Library/Caches/r3-builder
  R3_BUILDER_LOG=<file>     instead of ~/Library/Logs/r3-builder.log
  R3_BUILDER_DEST=<folder>  instead of /Applications then ~/Applications (--output wins)
  R3_BUILDER_TRASH=<folder> instead of the real Trash
  R3_BUILDER_TEST=disk|dest|tools|license|running   pretend: no space, destination not writable, no tools, licence not accepted, game open

Other things: the work folder keeps the unpacked game (game), the compiled files (build), the app (app),
a throwaway HOME for the test run (try) and a lock. The owner's folder ~/Library/Application Support/Rayman 3
is never read or written. Nothing in the installer or the game folder is ever changed.
"""
import argparse, fcntl, hashlib, lzma, os, platform, plistlib, re, shlex, shutil, signal, stat, struct, subprocess, sys, threading, time, traceback, zlib, glob

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOME = os.path.expanduser('~')
ENV = os.environ
TEST = ENV.get('R3_BUILDER_TEST', '')
BUNDLE_ID = 'local.rayman3.port'
APP_NAME = 'Rayman 3.app'
NEW_TMP = '.r3-builder-new.app'
OLD_TMP = '.r3-builder-old.app'
GB = 1 << 30
STEPS = ['check', 'unpack', 'translate', 'compile', 'pack', 'try', 'deliver']
STEP_NO = {k: i + 1 for i, k in enumerate(STEPS)}
PROG = {'check': 1, 'unpack': 2, 'translate': 12, 'compile': 24, 'pack': 84, 'try': 90, 'deliver': 96}
KNOWN = ('game', 'game.new', 'build', 'runtime', 'app', 'try')
KEPT = ('lock', 'children', 'window', '.DS_Store')          # the window runs from here (start.sh)
EXE_SHA = '64deefd3a7b14a32124aa9b31ebba84e1a7c9a4a54ee40d9b65b4043ff1be15c'
DLL_SHA = '56fdf5e59562a946d140ad564ba2e843a7df7322f02f9cdf65ca15462972d43f'
INNO_MAGIC = b'rDlPtS\xcd\xe6\xd7\x7b\x0b\x2a'
INNO_NAME = b'Inno Setup Setup Data (5.5.7) (u)'
RX_INNO = re.compile(r"after_install\('([0-9a-f]{32})', \d+, \d+\)|before_install\('([0-9a-f]{32})', '([^']+)', (\d+)\)")

# Every message a player can see: (English, French).  Sentences, no jargon, what to do next.
T = {
    'step_check': ('Checking your Mac and your copy of the game', 'Vérification de votre Mac et de votre copie du jeu'),
    'step_unpack': ('Preparing the game files', 'Préparation des fichiers du jeu'),
    'step_translate': ('Translating the game code (the first time takes a while)', 'Traduction du code du jeu (la première fois est longue)'),
    'step_compile': ('Compiling the app', "Compilation de l'app"),
    'step_pack': ('Making the Rayman 3 app', "Création de l'app Rayman 3"),
    'step_try': ('Testing the app', "Test de l'app"),
    'step_deliver': ('Putting the app in place', "Installation de l'app"),
    'tools': ("Apple's developer tools (Command Line Tools) are missing. Install them with Terminal (run: xcode-select --install), wait until they are finished, then try again.",
              "Les outils pour développeurs d'Apple (Command Line Tools) sont absents. Installez-les avec Terminal (commande : xcode-select --install), attendez la fin, puis réessayez."),
    'license': ("Apple's developer licence is not accepted yet. Open Terminal, run: sudo xcodebuild -license, read it and accept, then try again.",
                "La licence des outils pour développeurs d'Apple n'est pas encore acceptée. Ouvrez Terminal, tapez : sudo xcodebuild -license, lisez-la et acceptez, puis réessayez."),
    'macos': ('This app needs macOS 11 or later, and this Mac has macOS {v}. Update macOS, then try again.',
              'Cette app demande macOS 11 ou plus récent ; ce Mac a macOS {v}. Mettez macOS à jour, puis réessayez.'),
    'space': ('There is not enough free space on {where}: {need} GB are needed. Free some space, then try again.',
              "Il n'y a pas assez de place libre sur {where} : il faut {need} Go. Libérez de la place, puis réessayez."),
    'source_missing': ('This file or folder does not exist any more: {path}. Choose your installer again.',
                       "Ce fichier ou ce dossier n'existe plus : {path}. Choisissez de nouveau votre programme d'installation."),
    'source_kind': ('This is not the GOG installer of Rayman 3, nor a folder of the installed game. Choose the file whose name begins with setup_rayman_3, or the installed game folder.',
                    "Ce n'est ni le programme d'installation GOG de Rayman 3, ni le dossier du jeu installé. Choisissez le fichier dont le nom commence par setup_rayman_3, ou le dossier du jeu installé."),
    'source_damaged': ('The installer is damaged or incomplete: its data does not check out. Download Rayman 3 again from GOG, then choose the new installer.',
                       "Le programme d'installation est endommagé ou incomplet : ses données ne sont pas valables. Téléchargez de nouveau Rayman 3 depuis GOG, puis choisissez le nouveau programme d'installation."),
    'source_version': ('This is another version of Rayman 3. This builder only works with the GOG version 1.0.0 (build 22189).',
                       "C'est une autre version de Rayman 3. Ce programme ne fonctionne qu'avec la version GOG 1.0.0 (build 22189)."),
    'source_incomplete': ('Some game files are missing or changed in this folder. Choose the installer, or a complete installed game folder.',
                          "Des fichiers du jeu manquent ou ont été modifiés dans ce dossier. Choisissez le programme d'installation, ou un dossier complet du jeu installé."),
    'dest_unwritable': ('Rayman 3 cannot be put in {path}, because nothing can be written there. Check the free space and the permissions of this folder, then try again.',
                        "Rayman 3 ne peut pas être installé dans {path}, car on ne peut rien y écrire. Vérifiez la place libre et les autorisations de ce dossier, puis réessayez."),
    'dest_other': ('There is already another app called Rayman 3 in {path}, which is not this one. Move it away yourself, then try again.',
                   "Une autre app nommée Rayman 3 existe déjà dans {path}, et ce n'est pas celle-ci. Déplacez-la vous-même, puis réessayez."),
    'translation': ("The game code could not be made the same way as in the approved version, so this app would not be the same game. This Mac's tools are not the ones we tested with. Send the log file to the developer.",
                    "Le code du jeu ne peut pas être fait comme dans la version validée, donc cette app ne serait pas le même jeu. Les outils de ce Mac ne sont pas ceux que nous avons testés. Envoyez le fichier journal au développeur."),
    'compile': ('The app could not be compiled. Try again; if it happens again, send the log file to the developer.',
                "L'app n'a pas pu être compilée. Réessayez ; si cela se reproduit, envoyez le fichier journal au développeur."),
    'trial': ('The new app did not pass its test, so nothing was installed. Your old app, if you have one, is unchanged. Send the log file to the developer.',
              "La nouvelle app n'a pas réussi son test : rien n'a été installé. Votre ancienne app, si vous en avez une, n'a pas changé. Envoyez le fichier journal au développeur."),
    'busy': ('Another builder is already working in this folder. Wait until it is finished, then try again.',
             "Une autre création est en cours. Attendez qu'elle soit terminée, puis réessayez."),
    'internal': ('Something unexpected happened. Nothing was installed, and your game files are unchanged. Send the log file to the developer.',
                 "Un problème inattendu est survenu. Rien n'a été installé, et vos fichiers du jeu n'ont pas changé. Envoyez le fichier journal au développeur."),
    'not_ours': ('This folder does not look like the builder work folder, so nothing was deleted: {path}',
                 "Ce dossier ne ressemble pas au dossier de travail du programme, rien n'a été supprimé : {path}"),
    'running': ('Rayman 3 is open. Quit it (Rayman 3 menu, Quit Rayman 3), then press Return to continue.',
                'Rayman 3 est ouvert. Quittez-le (menu Rayman 3, Quitter Rayman 3), puis appuyez sur Retour pour continuer.'),
    'running_window': ('Rayman 3 is open. Quit it, then try again.', 'Rayman 3 est ouvert. Quittez-le, puis réessayez.'),
    'old_kept': ('Your previous app could not go to the Trash. It is still there, as {path}.',
                 "Votre ancienne app n'a pas pu être mise à la corbeille. Elle est toujours là : {path}."),
    'cancelled': ('Cancelled. Nothing was changed in your game files or in your current app.',
                  "Annulé. Rien n'a été modifié dans vos fichiers du jeu ni dans votre app actuelle."),
    'done': ('Rayman 3 is ready.', 'Rayman 3 est prêt.'),
    'details': ('Details are in {path}.', 'Les détails sont dans {path}.'),
    'work_size': ('The work folder takes {size}. To empty it, run: {cmd}', 'Le dossier de travail prend {size}. Pour le vider, lancez : {cmd}'),
    'emptied': ('Done: {size} freed.', 'Terminé : {size} libérés.'),
}

LANG = 'en'
MACHINE = False
LOGF = None
LOGPATH = ''
LOGLOCK = threading.Lock()
C = {}                      # what this run has made so far: paths, the step, the progress
PRETEND = {'running': TEST == 'running'}


class Fail(Exception):
    def __init__(self, code, key, **kw):
        Exception.__init__(self, key)
        self.code = code
        self.text = tr(key, **kw)


class Cancelled(BaseException):   # not an Exception: no 'except Exception' may swallow it
    pass


class Bad(Exception):           # the installer or a piece of it does not check out
    pass


class Skip(Bad):                # a piece we cannot decode: the installer's own files, never the game's
    pass


class Hold(object):
    """A few lines that a signal must not cut in two; it is answered right after them."""
    def __enter__(s):
        C['hold'] = True

    def __exit__(s, *a):
        C['hold'] = False
        if C.pop('pending', False) and not C.get('stopping'):
            C['stopping'] = True
            raise Cancelled()


def tr(key, **kw):
    en, fr = T[key]
    text = en
    if LANG == 'fr':
        text = re.sub(r" ([:;!?])", "\u00a0\\1", fr.replace("'", "\u2019"))   # French typography
    return text.format(**kw) if kw else text


def home_free(s):
    return s.replace(HOME, '~') if HOME not in ('', '/') else s


def show(p):
    return home_free(p)


def clean(s):
    return str(s).replace('\t', ' ').replace('\n', ' ').replace('\r', ' ')


def log(text):
    if LOGF is None:
        return
    with LOGLOCK:
        LOGF.write('%s %s\n' % (time.strftime('%H:%M:%S'), home_free(text)))
        LOGF.flush()


def out(human, kind, *fields):
    """One message: a TAB line for the window (--machine), or the friendly text."""
    try:
        if MACHINE:
            sys.stdout.write('\t'.join([kind] + [clean(f) for f in fields]) + '\n')
        elif human is not None:
            sys.stdout.write(human + '\n')
        sys.stdout.flush()
    except (BrokenPipeError, OSError):   # the window has closed our output: stop cleanly
        raise Cancelled()


def begin(key):
    now = time.time()
    if C.get('step'):
        log('%s took %.1f s' % (C['step'], now - C['t']))
    C['step'], C['t'] = key, now
    log('step %s' % key)
    n = STEP_NO[key]
    text = tr('step_' + key)
    out('%d/%d  %s' % (n, len(STEPS), text), 'STEP', n, len(STEPS), key, text)
    progress(PROG[key])


def progress(p):
    p = min(99, int(p))
    if p <= C.get('prog', 0):
        return
    C['prog'] = p
    if MACHINE or p >= C.get('shown', 0) + 5:
        C['shown'] = p
        out('  %d %%' % p, 'PROGRESS', p)


def fmt(n):
    s = '%d B' % n
    for unit, size in (('GB', GB), ('MB', 1 << 20), ('KB', 1 << 10)):
        if n >= size:
            s = '%.1f %s' % (n / float(size), unit)
            break
    if LANG == 'fr':
        s = s.replace('.', ',').replace('GB', 'Go').replace('MB', 'Mo').replace('KB', 'Ko')
    return s


def sh(cmd):
    """A short command: (exit code, output)."""
    p = None
    try:
        with Hold():                 # not subprocess.run: a signal while it starts would leave the child alone
            p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text = p.communicate(timeout=300)[0]
        return p.returncode, text.decode('utf-8', 'replace')
    except (OSError, subprocess.TimeoutExpired) as e:
        return 127, str(e)
    finally:
        if p and p.poll() is None:
            p.kill()
            p.wait()


def kill_group(p):
    try:
        os.killpg(p.pid, signal.SIGTERM)
        p.wait(timeout=3)
    except (OSError, subprocess.TimeoutExpired):
        pass
    try:
        os.killpg(p.pid, signal.SIGKILL)     # whatever is left of the group
    except OSError:
        pass


def spawn(cmd, env=None, cwd=None, timeout=None, on_tick=None, markers=()):
    """Run a child in its own process group. Its output goes to the log only.
    Returns (exit code, or None when it was stopped for the time limit, the markers it printed)."""
    p, seen = None, set()

    def pump():
        for raw in p.stdout:
            text = raw.decode('utf-8', 'replace').rstrip('\n')
            log(text)
            for m in markers:
                if m in text:
                    seen.add(m)
    t = threading.Thread(target=pump)
    t.daemon = True
    started = time.time()
    rc = None
    try:
        with Hold():                 # the child holds the second lock, and its group is written in it: see take_locks
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, env=env, cwd=cwd,
                                 start_new_session=True, pass_fds=[C['children']])
            os.pwrite(C['children'], b'%-20d' % p.pid, 0)
            t.start()
        while True:
            rc = p.poll()
            if rc is not None:
                break
            if timeout and time.time() - started > timeout:
                kill_group(p)
                rc = None
                break
            if on_tick:
                on_tick()
            time.sleep(0.25)
    finally:
        if p:
            kill_group(p)            # also whatever is left of the group
            t.join(5)
    return rc, seen


def existing(p):
    while not os.path.exists(p):
        p = os.path.dirname(p)
    return p


def free_bytes(p):
    return shutil.disk_usage(existing(p)).free


def tree_size(p):
    st = os.lstat(p)
    if not stat.S_ISDIR(st.st_mode):
        return st.st_size if stat.S_ISREG(st.st_mode) else 0
    total = 0
    for dp, dn, fn in os.walk(p):
        for name in fn:
            try:
                st = os.lstat(os.path.join(dp, name))
            except OSError:
                continue
            if stat.S_ISREG(st.st_mode):
                total += st.st_size
    return total


def remove_path(p):
    if os.path.islink(p) or os.path.isfile(p):
        os.unlink(p)
    elif os.path.isdir(p):
        shutil.rmtree(p)


def md5file(p):
    h = hashlib.md5()
    with open(p, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def load_files():
    out_list = []
    with open(os.path.join(ROOT, 'builder', 'files.txt'), encoding='utf-8') as f:
        for line in f:
            if line.startswith('#') or not line.strip():
                continue
            md5, size, path = line.rstrip('\n').split('\t')
            out_list.append((md5, int(size), path))
    return out_list


FILES = []


def verify_game(folder):
    """True when every listed file is there with the right size and md5 (language.ini: only present)."""
    for md5, size, path in FILES:
        p = os.path.join(folder, path)
        if not os.path.isfile(p):
            return False
        if path == 'language.ini':
            continue
        if os.path.getsize(p) != size or md5file(p) != md5:
            return False
    return True


# ---- the installer: the sketch's logic, strict ----

def read_block(f):
    head = f.read(9)
    if len(head) < 9:
        raise Bad()
    crc, left, packed = struct.unpack('<IIB', head)
    o = b''
    while left > 0:
        c = f.read(4)
        n = min(4096, left - 4)
        if len(c) < 4 or n <= 0:
            raise Bad()
        d = f.read(n)
        if len(d) != n or zlib.crc32(d) != struct.unpack('<I', c)[0]:
            raise Bad()
        left -= 4 + n
        o += d
    if not packed:                       # (the header's own CRC is not checked: its layout is not known; every
        return o                         # stored byte is covered by the chunk CRCs above, and every piece by its SHA-1)
    try:
        p = o[0]
        dict_size, = struct.unpack_from('<I', o, 1)
        lz = {'id': lzma.FILTER_LZMA1, 'lc': p % 9, 'lp': p // 9 % 5, 'pb': p // 45, 'dict_size': dict_size}
        return lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[lz]).decompress(o[5:])
    except (lzma.LZMAError, struct.error, IndexError, ValueError):
        raise Bad()


def piece(f, data, e):
    f.seek(data + e[2])
    if f.read(4) != b'zlb\x1a':
        raise Bad()
    x = f.read(e[5])
    if len(x) != e[5]:
        raise Bad()
    if e[4] != e[5]:
        try:
            x = zlib.decompress(x)   # Inno's own compression, on top of GOG's
        except zlib.error:
            raise Skip()
    x = x[e[3]:e[3] + e[4]]
    if len(x) != e[4] or hashlib.sha1(x).digest() != e[6]:
        raise Bad()
    return x


def parse_installer(f, size):
    head = f.read(1 << 20)
    i = head.find(INNO_MAGIC)
    if i < 0 or i + 32 > len(head):
        raise Fail('source-kind', 'source_kind')
    script, data = struct.unpack_from('<II', head, i + 32)
    if script >= size or data >= size:
        raise Bad()
    f.seek(script)
    name = f.read(64)
    if len(name) < 64:
        raise Bad()
    if name.rstrip(b'\0') != INNO_NAME:
        raise Fail('source-kind', 'source_kind')
    records, table = read_block(f), read_block(f)
    if len(table) % 74:
        raise Bad()
    entries = [struct.unpack_from('<IIIQQQ20sqIIH', table, k) for k in range(0, len(table), 74)]
    for e in entries:                                   # the file must be as long as the table says
        if data + e[2] + 4 + e[5] > size:
            raise Bad()
    found = []
    for odd in (0, 1):
        text = records[odd:].decode('utf-16le', 'ignore')
        found += [(2 * m.start() + odd, m.groups()) for m in RX_INNO.finditer(text)]
    files, last = [], None
    for _, (part, md5, path, n) in sorted(found):
        if part:
            last = part
            if files and len(files[-1][3]) < files[-1][2]:
                files[-1][3].append(part)
        else:
            files.append((path, md5, int(n), [last]))
    by_path = {}
    for path, md5, n, parts in files:
        p = path.replace('\\', '/')
        if p.startswith('/') or re.match(r'^[A-Za-z]:', p) or '..' in p.split('/'):
            raise Fail('source-damaged', 'source_damaged')
        if len(parts) != n or None in parts:
            raise Bad()
        by_path[p] = (md5, parts)
    return {'data': data, 'entries': entries, 'by_path': by_path}


def folder_index(src):
    idx = {}
    for dp, dn, fn in os.walk(src):
        for name in fn:
            rel = os.path.relpath(os.path.join(dp, name), src).replace(os.sep, '/')
            idx.setdefault(rel.lower(), os.path.join(dp, name))
    return idx


def sha256file(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def check_source(src):
    if not os.path.exists(src):
        raise Fail('source-missing', 'source_missing', path=show(src))
    if os.path.isdir(src):
        if 'rayman3.exe' not in [n.lower() for n in os.listdir(src)]:   # before a walk through, say, a whole home folder
            raise Fail('source-kind', 'source_kind')
        idx = folder_index(src)
        for name, sha in (('rayman3.exe', EXE_SHA), ('binkw32.dll', DLL_SHA)):
            if name not in idx:
                raise Fail('source-incomplete', 'source_incomplete')
        for name, sha in (('rayman3.exe', EXE_SHA), ('binkw32.dll', DLL_SHA)):
            if sha256file(idx[name]) != sha:
                raise Fail('source-version', 'source_version')
        for _, _, p in FILES:
            if p.lower() not in idx:
                raise Fail('source-incomplete', 'source_incomplete')
        return 'folder', None
    try:
        with open(src, 'rb') as f:
            info = parse_installer(f, os.path.getsize(src))
    except Bad:
        raise Fail('source-damaged', 'source_damaged')
    for md5, _, path in FILES:
        got = info['by_path'].get(path)
        if got is None or got[0] != md5:
            raise Fail('source-version', 'source_version')
    return 'installer', info


def unpack_installer(src, info, tmp):
    with open(src, 'rb') as f:
        where = {}
        for e in info['entries']:
            try:
                where[hashlib.md5(zlib.decompress(piece(f, info['data'], e))).hexdigest()] = e
            except (Skip, zlib.error):
                pass                               # not GOG-zlib pieces: the installer's own files, not needed here
        for k, (md5, size, path) in enumerate(FILES):
            target = os.path.join(tmp, path)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            h, total = hashlib.md5(), 0
            with open(target, 'wb') as o:
                for q in info['by_path'][path][1]:
                    if q not in where:
                        raise Bad()
                    x = zlib.decompress(piece(f, info['data'], where[q]))
                    h.update(x)
                    o.write(x)
                    total += len(x)
            if h.hexdigest() != md5 or total != size:
                raise Bad()
            progress(PROG['unpack'] + 10 * (k + 1) / float(len(FILES)))


def copy_folder(src, tmp):
    idx = folder_index(src)
    for k, (md5, size, path) in enumerate(FILES):
        real = idx.get(path.lower())
        if real is None:
            raise Fail('source-incomplete', 'source_incomplete')
        target = os.path.join(tmp, path)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copyfile(real, target)
        if path != 'language.ini' and (os.path.getsize(target) != size or md5file(target) != md5):
            raise Fail('source-incomplete', 'source_incomplete')
        progress(PROG['unpack'] + 10 * (k + 1) / float(len(FILES)))


TRASH_JS = """function run(a) { ObjC.import('Foundation');
  $.NSFileManager.defaultManager.trashItemAtURLResultingItemURLError($.NSURL.fileURLWithPath(a[0]), null, null); }"""

# ---- the steps ----

def destination(args):
    if args.output:
        d = args.output
    elif ENV.get('R3_BUILDER_DEST'):
        d = ENV['R3_BUILDER_DEST']
    elif os.access('/Applications', os.W_OK):
        d = '/Applications'
    else:
        d = os.path.join(HOME, 'Applications')
    return os.path.abspath(os.path.expanduser(d))


def is_ours(app):
    try:
        with open(os.path.join(app, 'Contents', 'Info.plist'), 'rb') as f:
            return plistlib.load(f).get('CFBundleIdentifier') == BUNDLE_ID
    except Exception:
        return False


def app_running(app):
    if PRETEND['running']:
        return True
    rc, txt = sh(['/bin/ps', '-axww', '-o', 'pid=,comm='])
    real = os.path.realpath(app) + '/'
    for line in txt.splitlines():
        parts = line.strip().split(None, 1)
        if len(parts) == 2 and parts[1].startswith(real):
            return True
    return False


def wait_for_quit(app):
    """Ask until the app is closed. Never kill it."""
    while app_running(app):
        text = tr('running')
        if MACHINE:
            out(None, 'ASK', 'running', tr('running_window'))
            answer = sys.stdin.readline().strip()
            if answer in ('', 'cancel'):
                raise Cancelled()
            if answer == 'ok':
                PRETEND['running'] = False
        else:
            out(text, 'ASK')
            try:
                input()
            except EOFError:
                raise Cancelled()
    log('the game is not open')


def to_trash(path):
    """Move an old app to the Trash. When macOS refuses, it stays in its folder under a clear name: never an error."""
    folder, stamp, n = os.path.dirname(path), time.strftime('%Y-%m-%d %H.%M.%S'), 1
    while True:
        old = os.path.join(folder, 'Rayman 3 (old %s%s).app' % (stamp, '' if n == 1 else ' %d' % n))
        if not os.path.lexists(old):
            break
        n += 1
    try:
        os.rename(path, old)
        if ENV.get('R3_BUILDER_TRASH'):
            os.makedirs(ENV['R3_BUILDER_TRASH'], exist_ok=True)
            shutil.move(old, os.path.join(ENV['R3_BUILDER_TRASH'], os.path.basename(old)))
        else:                        # through macOS: a program may not write into ~/.Trash itself
            sh(['/usr/bin/osascript', '-l', 'JavaScript', '-e', TRASH_JS, old])
    except OSError as e:
        log('Trash: %s' % e)
    if os.path.lexists(old):
        C['old_kept'] = old
    log('the old app %s' % ('stays as ' + show(old) if os.path.lexists(old) else 'is in the Trash: ' + os.path.basename(old)))


def tidy_dest(d):
    """Leftovers of a run that was killed: the half copy goes; an old app put aside comes back, or goes to the Trash."""
    new, old, final = os.path.join(d, NEW_TMP), os.path.join(d, OLD_TMP), os.path.join(d, APP_NAME)
    if os.path.lexists(new):
        remove_path(new)
    if os.path.lexists(old) and not os.path.lexists(final):
        os.rename(old, final)
    if os.path.lexists(final) and not is_ours(final):
        raise Fail('dest', 'dest_other', path=show(final))
    if os.path.lexists(old):
        to_trash(old)


def check(args):
    begin('check')
    v = platform.mac_ver()[0]
    if not v or int(v.split('.')[0]) < 11:
        raise Fail('macos', 'macos', v=v or '?')
    rc, _ = sh(['/usr/bin/xcode-select', '-p'])
    if TEST == 'tools' or rc != 0:
        raise Fail('tools', 'tools')
    rc, txt = sh(['/usr/bin/xcrun', '--find', 'clang'])
    if re.search(r'licen[cs]e', txt, re.I):
        raise Fail('license', 'license')
    if rc != 0:
        raise Fail('tools', 'tools')
    rc, txt = sh(['/usr/bin/xcrun', 'clang', '--version'])
    if TEST == 'license' or re.search(r'licen[cs]e', txt, re.I):
        raise Fail('license', 'license')
    if rc != 0:
        raise Fail('tools', 'tools')
    C['clang'] = txt.strip().splitlines()[0]
    log('macOS %s; %s; python %s; %s' % (v, C['clang'], platform.python_version(), platform.machine()))
    log('arguments: %s' % ' '.join(show(a) for a in sys.argv[1:]))
    work = C['work']
    dest = destination(args)
    C['dest'] = dest
    need = 2 if os.path.isdir(C['game']) else 5          # an update has nearly everything already
    if TEST == 'disk' or free_bytes(work) < need * GB:
        raise Fail('space', 'space', need=need, where=show(work))
    if TEST == 'disk' or (os.stat(work).st_dev != os.stat(existing(dest)).st_dev and free_bytes(dest) < 2 * GB):
        raise Fail('space', 'space', need=2, where=show(dest))
    C['source'] = os.path.abspath(os.path.expanduser(args.source))
    C['kind'], C['info'] = check_source(C['source'])
    log('source: %s, %s' % (C['kind'], show(C['source'])))
    try:
        os.makedirs(dest, exist_ok=True)
    except OSError:
        raise Fail('dest', 'dest_unwritable', path=show(dest))
    if TEST == 'dest' or not os.access(dest, os.W_OK):
        raise Fail('dest', 'dest_unwritable', path=show(dest))
    app = os.path.join(dest, APP_NAME)
    C['app'] = app
    C['tmp'] = os.path.join(dest, NEW_TMP)
    tidy_dest(dest)
    if os.path.lexists(app) and not is_ours(app):
        raise Fail('dest', 'dest_other', path=show(app))
    wait_for_quit(app)
    C['dest_ok'] = True


def unpack():
    begin('unpack')
    game, tmp = C['game'], C['game.new']
    if verify_game(game):
        log('the game files in the work folder are right: no unpacking')
        progress(PROG['unpack'] + 10)
        return
    if os.path.lexists(tmp):
        remove_path(tmp)
    os.makedirs(tmp)
    try:
        if C['kind'] == 'installer':
            unpack_installer(C['source'], C['info'], tmp)
        else:
            copy_folder(C['source'], tmp)
    except (Bad, zlib.error):
        raise Fail('source-damaged', 'source_damaged')
    if not verify_game(tmp):
        raise Fail('source-damaged' if C['kind'] == 'installer' else 'source-incomplete',
                   'source_damaged' if C['kind'] == 'installer' else 'source_incomplete')
    if os.path.lexists(game):
        remove_path(game)
    os.rename(tmp, game)
    log('the game files are right: %d of %d' % (len(FILES), len(FILES)))


def compile_total():
    build = C['build']
    n = 0
    for sub in ('gen', 'gen-bink'):
        n += len(glob.glob(os.path.join(build, sub, 'part_*.c'))) + os.path.exists(os.path.join(build, sub, 'table.c'))
    rt = [f for f in os.listdir(os.path.join(ROOT, 'runtime')) if f.endswith(('.c', '.m')) and not f.startswith('test_')]
    return len(C['chips']) * (n + len(rt))


def compile_done():
    build = C['build']
    n = 0
    for a in C['chips']:
        for d in ('game-' + a, 'rel-' + a, 'rel-bink-' + a):
            n += len(glob.glob(os.path.join(build, d, '*.o')))
    return n


def forget_old_objects():
    """tools/build.sh compares dates. A newer version of our code, unpacked from a download into another folder, can be
    older by date than the compiled files of the previous one, so compare the contents here."""
    build, link = C['build'], os.path.join(C['work'], 'runtime')
    if os.path.islink(link):
        os.unlink(link)                          # it may point to the previous folder
    rt, tools = os.path.join(ROOT, 'runtime'), os.path.join(ROOT, 'tools')
    base = [os.path.join(rt, n) for n in ('cpu.h', 'win.h', 'gfx.h')] + [os.path.join(tools, n) for n in ('build.sh', 'decode.py', 'x86dis.py', 'recomp.py')]
    ours = [os.path.join(rt, n) for n in sorted(os.listdir(rt)) if os.path.isfile(os.path.join(rt, n))]
    keys = [hashlib.sha256((C['clang'] + ' '.join(sha256file(p) for p in base)).encode()).hexdigest(),
            hashlib.sha256(' '.join(sha256file(p) for p in ours).encode()).hexdigest()]
    mark = os.path.join(build, 'made-from')
    try:
        with open(mark) as f:
            had = f.read().split()
    except OSError:
        had = []
    if len(had) != 2 or had[0] != keys[0]:
        if os.path.lexists(build):
            log('another version of the translator or of clang: everything is compiled again')
            remove_path(build)
    elif had[1] != keys[1]:
        log('another version of our own code: it is compiled again')
        for a in ('arm64', 'x86_64'):
            if os.path.isdir(os.path.join(build, 'rel-' + a)):
                remove_path(os.path.join(build, 'rel-' + a))
    os.makedirs(build, exist_ok=True)
    with open(mark, 'w') as f:
        f.write(' '.join(keys) + '\n')


def make_app():
    """Translate, compile and pack, all in tools/app.sh (which calls tools/build.sh)."""
    build, work = C['build'], C['work']
    forget_old_objects()
    trans = os.path.join(build, 'translation.sha256')
    rayman = os.path.join(build, 'rayman3')
    if os.path.exists(trans):
        os.remove(trans)
    env = dict(ENV, PATH='/usr/bin:/bin:/usr/sbin:/sbin', R3_GAME=C['game'], R3_WINDOWS=C['no-windows'], R3_BUILD=build,
               R3_CHIPS=' '.join(C['chips']), R3_APP=C['app_bundle'])
    start = time.time()
    st = {'stage': None, 'total': 1}

    def advance(stage):
        st['stage'] = stage
        begin(stage)
    advance('translate')
    progress(PROG['translate'])

    def tick():
        if st['stage'] == 'translate' and os.path.exists(trans):
            advance('compile')
            st['total'] = max(1, compile_total())
            progress(PROG['compile'])
        if st['stage'] == 'compile':
            if os.path.exists(rayman) and os.path.getmtime(rayman) >= start:
                advance('pack')
                progress(PROG['pack'])
            else:
                progress(PROG['compile'] + 59 * min(compile_done(), st['total']) / float(st['total']))
    rc, seen = spawn(['/bin/zsh', os.path.join(ROOT, 'tools', 'app.sh')], env=env, cwd=ROOT,
                     on_tick=tick, markers=('STOP: the translated',))
    if rc != 0:
        if seen:
            raise Fail('translation', 'translation')
        if st['stage'] in ('translate', 'compile'):
            raise Fail('compile', 'compile')
        raise Fail('internal', 'internal')
    if st['stage'] == 'translate':
        advance('compile')                       # a quick run: the steps were all done before the first look
    if st['stage'] == 'compile':
        advance('pack')
    if not os.path.isfile(os.path.join(C['app_bundle'], 'Contents', 'MacOS', 'rayman3')):
        raise Fail('internal', 'internal')
    log('app made in %.1f s' % (time.time() - start))


def trial():
    begin('try')
    app = C['app_bundle']
    if sh(['/usr/bin/codesign', '--verify', '--deep', app])[0] != 0:
        raise Fail('trial', 'trial')
    tdir = os.path.join(C['work'], 'try')
    for videos in (False, True):        # without the videos it gets to the first level; with them it uses the video library
        if os.path.lexists(tdir):
            remove_path(tdir)
        os.makedirs(tdir)
        env = dict(ENV, HOME=tdir, CFFIXED_USER_HOME=tdir, R3_HIDDEN='1', R3_NOVIDEO='0' if videos else '1', R3_CLOCK='17', R3_PICTURES='300')
        try:
            rc, _ = spawn([os.path.join(app, 'Contents', 'MacOS', 'rayman3')], env=env, cwd=tdir, timeout=300)
        finally:
            remove_path(tdir)
        if rc != 0:
            log('the test run %s videos ended with %s' % ('with' if videos else 'without', rc))
            raise Fail('trial', 'trial')
    if sh(['/usr/bin/codesign', '--verify', '--deep', app])[0] != 0:
        raise Fail('trial', 'trial')
    log('the app passed its test, and its signature says that it did not change')


def deliver():
    begin('deliver')
    app, new, old = C['app'], C['tmp'], os.path.join(C['dest'], OLD_TMP)
    if os.path.lexists(new):
        remove_path(new)
    rc, _ = spawn(['/bin/cp', '-cR', C['app_bundle'], new], cwd=C['work'])
    if rc != 0:
        if os.path.lexists(new):
            remove_path(new)
        rc, _ = spawn(['/bin/cp', '-R', C['app_bundle'], new], cwd=C['work'])
    if rc != 0:
        raise Fail('dest', 'dest_unwritable', path=show(C['dest']))
    if sh(['/usr/bin/codesign', '--verify', '--deep', new])[0] != 0:
        raise Fail('internal', 'internal')
    wait_for_quit(app)                           # just before the replacement
    with Hold():                                 # both names change, or none
        try:
            if os.path.lexists(app):
                os.rename(app, old)
            os.rename(new, app)
        except OSError as e:
            log('cannot replace the app: %s' % e)
            if os.path.lexists(old) and not os.path.lexists(app):
                os.rename(old, app)
            raise Fail('dest', 'dest_unwritable', path=show(C['dest']))
        C['stopping'] = True                     # the new app is in place: too late to cancel
        if os.path.lexists(old):
            to_trash(old)
    log('installed: %s' % show(app))


def empty_cache(work):
    names = os.listdir(work)
    if any(n not in KNOWN + KEPT for n in names):
        raise Fail('internal', 'not_ours', path=show(work))
    total = sum(tree_size(os.path.join(work, n)) for n in names if n in KNOWN)
    for n in names:
        if n in KNOWN:
            remove_path(os.path.join(work, n))
    log('emptied %s' % fmt(total))
    text = tr('emptied', size=fmt(total))
    out(text, 'EMPTIED', total)


def run(args):
    if args.empty_cache:
        empty_cache(C['work'])
        return 0
    C['game'] = os.path.join(C['work'], 'game')
    C['game.new'] = os.path.join(C['work'], 'game.new')
    C['build'] = os.path.join(C['work'], 'build')
    C['app_bundle'] = os.path.join(C['work'], 'app', APP_NAME)
    C['no-windows'] = os.path.join(C['work'], 'no-windows')
    C['chips'] = [platform.machine()] if not args.both_chips else ['arm64', 'x86_64']
    if not args.both_chips and C['chips'][0] not in ('arm64', 'x86_64'):
        C['chips'] = ['x86_64']
    check(args)
    unpack()
    make_app()
    trial()
    deliver()
    size = sum(tree_size(os.path.join(C['work'], n)) for n in os.listdir(C['work']) if n in KNOWN)
    if C.get('step'):
        log('%s took %.1f s' % (C['step'], time.time() - C['t']))
    log('done: %s; the work folder is %s' % (show(C['app']), fmt(size)))
    cmd = '/usr/bin/python3 -I %s --empty-cache' % shlex.quote(os.path.join(ROOT, 'builder', 'build.py'))
    kept = tr('old_kept', path=show(C['old_kept'])) + '\n' if C.get('old_kept') else ''
    out('%s\n%s\n%s%s' % (tr('done'), show(C['app']), kept, tr('work_size', size=fmt(size), cmd=cmd)),
        'DONE', C['app'], size)
    return 0


def cleanup():
    """Remove what a stopped run half made. The old app, the source and the owner's folder are not touched."""
    if not C.get('locked'):
        return
    for p in (C.get('game.new'), os.path.join(C.get('work', ''), 'try'), C.get('tmp')):
        if p and os.path.lexists(p):
            try:
                remove_path(p)
                log('removed the half-made %s' % show(p))
            except OSError as e:
                log('could not remove %s: %s' % (show(p), e))


def report_error(code, text):
    log('ERROR %s: %s' % (code, text))
    try:
        out('%s\n%s' % (text, tr('details', path=show(LOGPATH))), 'ERROR', code, text, LOGPATH)
    except Cancelled:
        pass


def take_locks():
    """'lock' belongs to a running builder. 'children' is also held by its compilers: when only that one is taken, their
    builder was killed and they would go on writing here, so they are stopped."""
    def lock(name):
        fd = os.open(os.path.join(C['work'], name), os.O_RDWR | os.O_CREAT, 0o644)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return fd, True
        except OSError:
            return fd, False
    C['lock'], free = lock('lock')
    if not free:
        raise Fail('busy', 'busy')
    for attempt in range(40):
        fd, free = lock('children')
        if free:
            C['children'], C['locked'] = fd, True
            return
        group = os.pread(fd, 20, 0).strip()
        os.close(fd)
        if group.isdigit() and int(group) > 1:
            try:
                os.killpg(int(group), signal.SIGTERM if attempt < 12 else signal.SIGKILL)
            except OSError:
                pass
        time.sleep(0.25)
    raise Fail('busy', 'busy')


def on_signal(signum, frame):
    if C.get('stopping'):            # once is enough: a second signal must not disturb the cleaning up
        return
    if C.get('hold'):
        C['pending'] = True
        return
    C['stopping'] = True
    raise Cancelled()


def pick_lang():
    v = ENV.get('R3_BUILDER_LANG')
    if v in ('en', 'fr'):
        return v
    rc, txt = sh(['/usr/bin/defaults', 'read', '-g', 'AppleLanguages'])
    m = re.search(r'"([^"]+)"', txt) if rc == 0 else None
    return 'fr' if m and m.group(1).lower().startswith('fr') else 'en'


def main():
    global MACHINE, LANG, LOGF, LOGPATH
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    p = argparse.ArgumentParser(description='Make Rayman 3.app from your GOG installer or your installed game.')
    p.add_argument('--machine', action='store_true')
    p.add_argument('--both-chips', action='store_true')
    p.add_argument('--output')
    p.add_argument('--empty-cache', action='store_true')
    p.add_argument('source', nargs='?')
    args = p.parse_args()
    if not args.empty_cache and not args.source:
        p.error('give the GOG installer or the game folder')
    MACHINE = args.machine
    LANG = pick_lang()
    FILES[:] = load_files()
    work = ENV.get('R3_BUILDER_WORK') or os.path.join(HOME, 'Library', 'Caches', 'r3-builder')
    C['work'] = os.path.abspath(os.path.expanduser(work))
    LOGPATH = ENV.get('R3_BUILDER_LOG') or os.path.join(HOME, 'Library', 'Logs', 'r3-builder.log')
    LOGPATH = os.path.abspath(os.path.expanduser(LOGPATH))
    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGHUP, on_signal)
    rc = 1
    try:
        os.makedirs(C['work'], exist_ok=True)
        take_locks()
        os.makedirs(os.path.dirname(LOGPATH), exist_ok=True)
        LOGF = open(LOGPATH, 'w', encoding='utf-8')
        log('builder start; work folder %s' % show(C['work']))
        rc = run(args)
    except Fail as e:
        cleanup()
        report_error(e.code, e.text)
        rc = 1
    except Cancelled:
        cleanup()
        log('cancelled')
        try:
            text = tr('cancelled')
            out(text, 'CANCELLED', text)
        except Cancelled:
            pass
        rc = 130
    except Exception:
        log(traceback.format_exc())
        cleanup()
        report_error('internal', tr('internal'))
        rc = 1
    for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        signal.signal(s, signal.SIG_IGN)     # the end is decided: a late signal must not change the exit code
    if LOGF is not None:
        LOGF.close()
    try:
        sys.stdout.flush()
    except OSError:                  # the window has gone: no error at exit, and the exit code stays as it is
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
    return rc


if __name__ == '__main__':
    sys.exit(main())
