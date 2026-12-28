#!/usr/bin/python3
"""Make a game's Mac app from the owner's own GOG installer (or installed game folder), on this Mac.
Everything about the game is beside this file: game.plist, files.txt, expected.txt (see docs/BUILDER.md of PortKit).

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
  PK_BUILDER_LANG=en|fr     otherwise the first preferred macOS language: French if it starts with "fr", else English
  PK_BUILDER_WORK=<folder>  instead of ~/Library/Caches/<id>-builder
  PK_BUILDER_LOG=<file>     instead of ~/Library/Logs/<id>-builder.log
  PK_BUILDER_DEST=<folder>  instead of /Applications then ~/Applications (--output wins)
  PK_BUILDER_TRASH=<folder> instead of the real Trash
  PK_BUILDER_TEST=disk|dest|tools|license|running   pretend: no space, destination not writable, no tools, licence not accepted, game open

Other things: the work folder keeps the unpacked game (game), the compiled files (build), the app (app),
a throwaway HOME for the test run (try) and a lock. The owner's folder ~/Library/Application Support/<game>
is never read or written. Nothing in the installer or the game folder is ever changed.
"""
import argparse, fcntl, glob, hashlib, importlib.util, os, platform, plistlib, re, shlex, shutil, signal, stat, struct, subprocess, sys, threading, time, traceback

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOME = os.path.expanduser('~')
ENV = os.environ
TEST = ENV.get('PK_BUILDER_TEST', '')
BUILDER = os.path.join(ROOT, 'builder')
with open(os.path.join(BUILDER, 'game.plist'), 'rb') as _f:
    G = plistlib.load(_f)
NAME, ID, PROGRAM, BUNDLE_ID = G['Name'], G['Id'], G['Program'], G['BundleId']
APP_NAME = NAME + '.app'
NEW_TMP = '.%s-builder-new.app' % ID
OLD_TMP = '.%s-builder-old.app' % ID
_spec = importlib.util.spec_from_file_location('inno', os.path.join(BUILDER, 'inno.py'))     # -I leaves our own folder out of the search
inno = importlib.util.module_from_spec(_spec)
sys.dont_write_bytecode = True
_spec.loader.exec_module(inno)
Bad = inno.Bad
GB = 1 << 30
STEPS = ['check', 'unpack', 'translate', 'compile', 'pack', 'try', 'deliver']
STEP_NO = {k: i + 1 for i, k in enumerate(STEPS)}
PROG = {'check': 1, 'unpack': 2, 'translate': 12, 'compile': 24, 'pack': 84, 'try': 90, 'deliver': 96}
KNOWN = ('game', 'game.new', 'build', 'app', 'try', 'runtime')      # runtime: a link that an earlier builder left
KEPT = ('lock', 'children', 'window', '.DS_Store')          # the window runs from here (start.sh)
# Every message a player can see: (English, French).  Sentences, no jargon, what to do next.
T = {
    'step_check': ('Checking your Mac and your copy of the game', 'Vérification de votre Mac et de votre copie du jeu'),
    'step_unpack': ('Preparing the game files', 'Préparation des fichiers du jeu'),
    'step_translate': ('Translating the game code (the first time takes a while)', 'Traduction du code du jeu (la première fois est longue)'),
    'step_compile': ('Compiling the app', "Compilation de l'app"),
    'step_pack': ('Making the {name} app', "Création de l'app {name}"),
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
    'source_kind': ('This is not the GOG installer of {name}, nor a folder of the installed game. Choose the file whose name begins with {prefix}, or the installed game folder.',
                    "Ce n'est ni le programme d'installation GOG {of_fr}, ni le dossier du jeu installé. Choisissez le fichier dont le nom commence par {prefix}, ou le dossier du jeu installé."),
    'source_damaged': ('The installer is damaged or incomplete: its data does not check out. Download {name} again from GOG, then choose the new installer.',
                       "Le programme d'installation est endommagé ou incomplet : ses données ne sont pas valables. Téléchargez de nouveau {name} depuis GOG, puis choisissez le nouveau programme d'installation."),
    'source_part': ('This installer comes in several files, and "{part}" is not there or is not complete. Put all of them in the same folder, with the names that GOG gave them; if that does not help, download "{part}" again. Then try again.',
                    'Ce programme d\'installation est en plusieurs fichiers, et «\u00a0{part}\u00a0» est absent ou incomplet. Mettez-les tous dans le même dossier, avec les noms donnés par GOG ; si cela ne suffit pas, téléchargez de nouveau «\u00a0{part}\u00a0». Puis réessayez.'),
    'source_version': ('This is another version of {name}. This builder only works with the GOG version {version}.',
                       "C'est une autre version {of_fr}. Ce programme ne fonctionne qu'avec la version GOG {version}."),
    'source_incomplete': ('Some game files are missing or changed in this folder. Choose the installer, or a complete installed game folder.',
                          "Des fichiers du jeu manquent ou ont été modifiés dans ce dossier. Choisissez le programme d'installation, ou un dossier complet du jeu installé."),
    'dest_unwritable': ('{name} cannot be put in {path}, because nothing can be written there. Check the free space and the permissions of this folder, then try again.',
                        "{name} ne peut pas être installé dans {path}, car on ne peut rien y écrire. Vérifiez la place libre et les autorisations de ce dossier, puis réessayez."),
    'dest_other': ('There is already another app called {name} in {path}, which is not this one. Move it away yourself, then try again.',
                   "Une autre app nommée {name} existe déjà dans {path}, et ce n'est pas celle-ci. Déplacez-la vous-même, puis réessayez."),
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
    'running': ('{name} is open. Quit it ({name} menu, Quit {name}), then press Return to continue.',
                '{name} est ouvert. Quittez-le (menu {name}, Quitter {name}), puis appuyez sur Retour pour continuer.'),
    'running_window': ('{name} is open. Quit it, then try again.', '{name} est ouvert. Quittez-le, puis réessayez.'),
    'old_kept': ('Your previous app could not go to the Trash. It is still there, as {path}.',
                 "Votre ancienne app n'a pas pu être mise à la corbeille. Elle est toujours là : {path}."),
    'cancelled': ('Cancelled. Nothing was changed in your game files or in your current app.',
                  "Annulé. Rien n'a été modifié dans vos fichiers du jeu ni dans votre app actuelle."),
    'done': ('{name} is ready.', '{name} est prêt.'),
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
    return text.format(name=NAME, of_fr=G['OfNameFrench'], version=G['Version'], prefix=G['InstallerPrefix'], **kw)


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


def spawn(cmd, env=None, cwd=None, timeout=None, on_tick=None, seen=None):
    """Run a child in its own process group. Its output goes to the log only.
    Returns (exit code, or None when it was stopped for the time limit, the @words it printed)."""
    p, seen = None, {} if seen is None else seen

    def pump():
        for raw in p.stdout:
            text = raw.decode('utf-8', 'replace').rstrip('\n')
            log(text)
            if text.startswith('@'):           # our scripts say how far they are: @word or @word value
                word, _, value = text[1:].partition(' ')
                seen[word] = value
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
PROGRAM_FILE = G['Translated'][0]                 # the game's own program; the others are libraries that are translated too


def verify_game(folder):
    """True when every listed file is there with the right size and md5 (the ones a player may have changed: only present)."""
    for md5, size, path in FILES:
        p = os.path.join(folder, path)
        if not os.path.isfile(p):
            return False
        if path in G['MayDiffer']:
            continue
        if os.path.getsize(p) != size or md5file(p) != md5:
            return False
    return True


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
        if PROGRAM_FILE.lower() not in [n.lower() for n in os.listdir(src)]:   # before a walk through, say, a whole home folder
            raise Fail('source-kind', 'source_kind')
        idx = folder_index(src)
        for md5, size, path in FILES:
            if path in G['Translated']:
                if path.lower() not in idx:
                    raise Fail('source-incomplete', 'source_incomplete')
                if md5file(idx[path.lower()]) != md5:
                    raise Fail('source-version', 'source_version')
        for _, _, p in FILES:
            if p.lower() not in idx:
                raise Fail('source-incomplete', 'source_incomplete')
        return 'folder', None
    try:
        with open(src, 'rb') as f:
            names = inno.open_installer(f, os.path.getsize(src)).names()
    except inno.Other:
        raise Fail('source-kind', 'source_kind')
    except inno.Missing as e:
        raise Fail('source-damaged', 'source_part', part=e.name)
    except Bad:
        raise Fail('source-damaged', 'source_damaged')
    if PROGRAM_FILE not in names:                                    # the shop's installer of another game
        raise Fail('source-kind', 'source_kind')
    for _, size, path in FILES:
        if path not in names or (names[path] not in (None, size) and path not in G['MayDiffer']):
            raise Fail('source-version', 'source_version')
    return 'installer', names


def unpack_installer(src, tmp):
    with open(src, 'rb') as f:
        i = inno.open_installer(f, os.path.getsize(src))
        for k, (md5, size, path) in enumerate(FILES):
            target = os.path.join(tmp, path)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            h = hashlib.md5()
            with open(target, 'wb') as o:
                for x in i.read(path):                               # checked against the installer's own sums: damage stops here
                    h.update(x)
                    o.write(x)
            if h.hexdigest() != md5 and path not in G['MayDiffer']:  # whole, but not the file we know
                raise Fail('source-version', 'source_version')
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
        if path not in G['MayDiffer'] and (os.path.getsize(target) != size or md5file(target) != md5):
            raise Fail('source-incomplete', 'source_incomplete')
        progress(PROG['unpack'] + 10 * (k + 1) / float(len(FILES)))


TRASH_JS = """function run(a) { ObjC.import('Foundation');
  $.NSFileManager.defaultManager.trashItemAtURLResultingItemURLError($.NSURL.fileURLWithPath(a[0]), null, null); }"""

# ---- the steps ----

def destination(args):
    if args.output:
        d = args.output
    elif ENV.get('PK_BUILDER_DEST'):
        d = ENV['PK_BUILDER_DEST']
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
        old = os.path.join(folder, '%s (old %s%s).app' % (NAME, stamp, '' if n == 1 else ' %d' % n))
        if not os.path.lexists(old):
            break
        n += 1
    try:
        os.rename(path, old)
        if ENV.get('PK_BUILDER_TRASH'):
            os.makedirs(ENV['PK_BUILDER_TRASH'], exist_ok=True)
            shutil.move(old, os.path.join(ENV['PK_BUILDER_TRASH'], os.path.basename(old)))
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
    need = 2 if os.path.isdir(C['game']) else G['SpaceGB']          # an update has nearly everything already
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
            unpack_installer(C['source'], tmp)
        else:
            copy_folder(C['source'], tmp)
    except inno.Missing as e:
        raise Fail('source-damaged', 'source_part', part=e.name)
    except Bad:
        raise Fail('source-damaged', 'source_damaged')
    if not verify_game(tmp):
        raise Fail('source-damaged' if C['kind'] == 'installer' else 'source-incomplete',
                   'source_damaged' if C['kind'] == 'installer' else 'source_incomplete')
    if os.path.lexists(game):
        remove_path(game)
    os.rename(tmp, game)
    log('the game files are right: %d of %d' % (len(FILES), len(FILES)))


def forget_old_objects():
    """tools/build.sh compares dates. A newer version of our code, unpacked from a download into another folder, can be
    older by date than the compiled files of the previous one, so compare the contents here."""
    build = C['build']
    def content(folder):
        found = sorted(os.path.join(d, n) for d, _, names in os.walk(folder) for n in names if not n.startswith('.'))
        return ' '.join(os.path.relpath(p, folder) + ' ' + sha256file(p) for p in found)
    rt, tools = os.path.join(ROOT, 'kit', 'runtime'), os.path.join(ROOT, 'kit', 'tools')
    base = [C['clang'], sha256file(os.path.join(rt, 'cpu.h')), sha256file(os.path.join(rt, 'sse.h')), sha256file(os.path.join(ROOT, 'tools', 'build.sh')), sha256file(os.path.join(ROOT, 'game', 'hooks.json')), content(tools)]
    keys = [hashlib.sha256(' '.join(base).encode()).hexdigest(),
            hashlib.sha256((content(rt) + content(os.path.join(ROOT, 'game'))).encode()).hexdigest()]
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
            if os.path.isdir(os.path.join(build, a, 'rt')):
                remove_path(os.path.join(build, a, 'rt'))
    os.makedirs(build, exist_ok=True)
    with open(mark, 'w') as f:
        f.write(' '.join(keys) + '\n')


def make_app():
    """Translate, compile and pack, all in the game's tools/app.sh (which calls its tools/build.sh)."""
    build = C['build']
    forget_old_objects()
    env = dict(ENV, PATH='/usr/bin:/bin:/usr/sbin:/sbin', PK_GAME=C['game'], PK_BUILD=build, PK_CHIPS=' '.join(C['chips']),
               PK_APP=C['app_bundle'], PK_EXPECT=os.path.join(BUILDER, 'expected.txt'))
    env.pop('PK_KIT', None)
    start, stages, said = time.time(), ['translate', 'compile', 'pack'], {}
    begin('translate')

    def tick():
        for word, stage in (('translated', 'compile'), ('compiled', 'pack')):
            if word in said and stages.index(C['step']) < stages.index(stage):
                begin(stage)
        if C['step'] == 'compile':
            total = max(1, int(said['translated'] or 1))
            made = sum(len(glob.glob(os.path.join(build, a, '*', '*.o'))) for a in C['chips'])
            progress(PROG['compile'] + 59 * min(made, total) / float(total))
    rc, _ = spawn(['/bin/zsh', os.path.join(ROOT, 'tools', 'app.sh')], env=env, cwd=ROOT, on_tick=tick, seen=said)
    if rc != 0:
        if 'wrong-translation' in said:
            raise Fail('translation', 'translation')
        if C['step'] in ('translate', 'compile'):
            raise Fail('compile', 'compile')
        raise Fail('internal', 'internal')
    tick()                                       # a quick run: the steps may all be over before the first look
    if not os.path.isfile(os.path.join(C['app_bundle'], 'Contents', 'MacOS', PROGRAM)):
        raise Fail('internal', 'internal')
    log('app made in %.1f s' % (time.time() - start))


def trial():
    begin('try')
    app = C['app_bundle']
    if sh(['/usr/bin/codesign', '--verify', '--deep', app])[0] != 0:
        raise Fail('trial', 'trial')
    tdir = os.path.join(C['work'], 'try')
    for k, run in enumerate(G['Trials']):          # each a set of variables; hidden, silent, with a throwaway HOME
        if os.path.lexists(tdir):
            remove_path(tdir)
        os.makedirs(tdir)
        env = dict(ENV, HOME=tdir, CFFIXED_USER_HOME=tdir, PK_HIDDEN='1', **run)
        try:
            rc, _ = spawn([os.path.join(app, 'Contents', 'MacOS', PROGRAM)], env=env, cwd=tdir, timeout=300)
        finally:
            remove_path(tdir)
        if rc != 0:
            log('test run %d ended with %s' % (k + 1, rc))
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
    v = ENV.get('PK_BUILDER_LANG')
    if v in ('en', 'fr'):
        return v
    rc, txt = sh(['/usr/bin/defaults', 'read', '-g', 'AppleLanguages'])
    m = re.search(r'"([^"]+)"', txt) if rc == 0 else None
    return 'fr' if m and m.group(1).lower().startswith('fr') else 'en'


def main():
    global MACHINE, LANG, LOGF, LOGPATH
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
    p = argparse.ArgumentParser(description='Make ' + APP_NAME + ' from your GOG installer or your installed game.')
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
    work = ENV.get('PK_BUILDER_WORK') or os.path.join(HOME, 'Library', 'Caches', ID + '-builder')
    C['work'] = os.path.abspath(os.path.expanduser(work))
    LOGPATH = ENV.get('PK_BUILDER_LOG') or os.path.join(HOME, 'Library', 'Logs', ID + '-builder.log')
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
