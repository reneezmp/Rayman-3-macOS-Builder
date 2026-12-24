/* The program's own menu items: importing saves, the saves folder, Dropbox. */
#import <AppKit/AppKit.h>
#include "game.h"
#include "win.h"
#include "mac.h"
#include "sync.h"

void pk_mac_name(const char *in, char *out, size_t n);
int pk_win_name(const char *in, char *out, size_t n);

static NSString *text(const char *s) { return [NSString stringWithUTF8String:s]; }
static NSString *saves_folder(void) { return [text(pk_owner_dir) stringByAppendingPathComponent:text(pk_game.save_dir)]; }
static NSString *last_name(void) { return text(pk_game.save_dir).lastPathComponent; }
static BOOL is_folder(NSString *p) { BOOL d = NO; return [NSFileManager.defaultManager fileExistsAtPath:p isDirectory:&d] && d; }
static BOOL is_save(NSString *n) { return ![n hasPrefix:@"."] && [n.pathExtension caseInsensitiveCompare:text(pk_game.save_ext)] == NSOrderedSame; }
static NSArray<NSString *> *inside(NSString *dir) { return [[NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:NULL] sortedArrayUsingSelector:@selector(localizedStandardCompare:)]; }
static BOOL has_saves(NSString *dir) { for (NSString *n in inside(dir)) if (is_save(n)) return YES; return NO; }

/* ---- importing ---- */
/* What was found: "full path" -> "path below the saves folder". A path without a folder still needs one. */
static void take_tree(NSString *dir, NSString *below, NSMutableDictionary *out, int depth) {
  for (NSString *n in inside(dir)) {
    if ([n hasPrefix:@"."] || (pk_game.save_flat && !is_save(n))) continue;
    NSString *full = [dir stringByAppendingPathComponent:n], *rel = below.length ? [below stringByAppendingPathComponent:n] : n;
    NSDictionary *a = [NSFileManager.defaultManager attributesOfItemAtPath:full error:NULL];
    if ([a[NSFileType] isEqual:NSFileTypeDirectory]) { if (depth < 4) take_tree(full, rel, out, depth + 1); }
    else if ([a[NSFileType] isEqual:NSFileTypeRegular] && a.fileSize && a.fileSize < 50000000) out[full] = rel;
  }
}
/* The game's saves folder at or below a folder, the nearest one with saves in it. */
static NSString *find_saves(NSString *from) {
  NSMutableArray *queue = [NSMutableArray arrayWithObject:@[from, @0]]; int seen = 0;
  for (NSUInteger i = 0; i < queue.count && seen++ < 20000; i++) {
    NSString *d = queue[i][0]; int depth = [queue[i][1] intValue]; NSMutableArray *subs = [NSMutableArray array];
    for (NSString *n in inside(d)) {
      if ([n hasPrefix:@"."] || [n isEqual:@"Library"] || [n.pathExtension.lowercaseString isEqual:@"app"]) continue;
      NSString *s = [d stringByAppendingPathComponent:n];
      if ([[NSFileManager.defaultManager attributesOfItemAtPath:s error:NULL][NSFileType] isEqual:NSFileTypeDirectory]) [subs addObject:s];
    }
    if ([d.lastPathComponent caseInsensitiveCompare:last_name()] == NSOrderedSame) {
      if (has_saves(d)) return d;
      for (NSString *s in subs) if (has_saves(s)) return d;
    }
    if (depth < 6) for (NSString *s in subs) [queue addObject:@[s, @(depth + 1)]];
  }
  return nil;
}
/* One of the player's files or folders. */
static void collect(NSString *src, NSMutableDictionary *out) {
  NSString *parent = src.stringByDeletingLastPathComponent;
  if (!is_folder(src)) {
    if (!is_save(src.lastPathComponent)) return;
    NSString *up = parent.stringByDeletingLastPathComponent;
    out[src] = !pk_game.save_flat && [up.lastPathComponent caseInsensitiveCompare:last_name()] == NSOrderedSame ? [parent.lastPathComponent stringByAppendingPathComponent:src.lastPathComponent] : src.lastPathComponent;
    return;
  }
  NSString *saves = find_saves(src); if (saves) { take_tree(saves, @"", out, 0); return; }
  if (!has_saves(src)) return;
  if (pk_game.save_flat) { take_tree(src, @"", out, 0); return; }
  /* a folder of saves alone: with the file that belongs to it, if that lies beside it ("Name" and "Name.dat"), it is complete */
  NSString *name = src.lastPathComponent; BOOL whole = NO;
  for (NSString *n in inside(parent)) if (![n isEqual:name] && [n.stringByDeletingPathExtension isEqual:name] && !is_folder([parent stringByAppendingPathComponent:n])) { out[[parent stringByAppendingPathComponent:n]] = n; whole = YES; }
  for (NSString *n in inside(src)) if (is_save(n)) out[[src stringByAppendingPathComponent:n]] = whole || is_folder([saves_folder() stringByAppendingPathComponent:name]) ? [name stringByAppendingPathComponent:n] : n;
}
static NSString *free_name(NSString *path) {
  NSString *stem = path.stringByDeletingPathExtension, *mark = pk_say("imported", "importée", "importado");
  for (int i = 2; pk_game.save_letters && i < 1000; i++) {               /* a game with short names: "Anna2" */
    NSString *n = [NSString stringWithFormat:@"%d", i], *b = stem.lastPathComponent; NSUInteger room = pk_game.save_letters > (int)n.length ? pk_game.save_letters - n.length : 1;
    if (b.length > room) b = [b substringToIndex:room];
    NSString *p = [[stem.stringByDeletingLastPathComponent stringByAppendingPathComponent:[b stringByAppendingString:n]] stringByAppendingPathExtension:path.pathExtension];
    if (![NSFileManager.defaultManager fileExistsAtPath:p]) return p;
  }
  NSUInteger most = 20;                                                 /* the whole name must fit into the game's own list */
  if (stem.lastPathComponent.length > most) stem = [stem.stringByDeletingLastPathComponent stringByAppendingPathComponent:[stem.lastPathComponent substringToIndex:most]];
  for (int i = 1;; i++) {
    NSString *p = i == 1 ? [NSString stringWithFormat:@"%@ (%@).%@", stem, mark, path.pathExtension] : [NSString stringWithFormat:@"%@ (%@ %d).%@", stem, mark, i, path.pathExtension];
    if (![NSFileManager.defaultManager fileExistsAtPath:p]) return p;
  }
}
/* Copies; never writes over anything. The same file is skipped, another with the same name gets a new name (a save) or stays out (the rest). */
static void copy_all(NSDictionary<NSString *, NSString *> *found, NSString *folder, NSMutableArray *copied, NSMutableArray *renamed, NSMutableArray *failed, NSMutableArray *kept) {
  NSFileManager *fm = NSFileManager.defaultManager;
  for (NSString *src in [found.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
    NSString *rel = found[src]; if (folder && !rel.stringByDeletingLastPathComponent.length && is_save(rel)) rel = [folder stringByAppendingPathComponent:rel];
    char game[1024], mac[4096];                                        /* names from Windows may still be in its letters, and must be ones that the game can write */
    pk_mac_name(rel.fileSystemRepresentation, mac, sizeof mac); if (!pk_win_name(mac, game, sizeof game)) { [failed addObject:rel]; continue; }
    pk_mac_name(game, mac, sizeof mac); rel = text(mac); NSString *to = [saves_folder() stringByAppendingPathComponent:rel];
    if ([fm fileExistsAtPath:to]) {
      if ([fm contentsEqualAtPath:src andPath:to]) continue;
      if (!is_save(rel)) { [kept addObject:rel]; continue; }
      to = free_name(to); [renamed addObject:to.lastPathComponent.stringByDeletingPathExtension];
    }
    [fm createDirectoryAtPath:to.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:NULL];
    NSString *part = [to stringByAppendingString:@".part"]; [fm removeItemAtPath:part error:NULL];
    if (![fm copyItemAtPath:src toPath:part error:NULL] || rename(part.fileSystemRepresentation, to.fileSystemRepresentation)) { [fm removeItemAtPath:part error:NULL]; [failed addObject:rel]; continue; }
    if (is_save(rel)) [copied addObject:rel.stringByDeletingPathExtension];
  }
}
static NSString *list(NSArray *a) { return a.count <= 12 ? [a componentsJoinedByString:@"\n"] : [[[a subarrayWithRange:NSMakeRange(0, 11)] componentsJoinedByString:@"\n"] stringByAppendingFormat:@"\n… + %lu", (unsigned long)a.count - 11]; }
static void tell(BOOL quiet, NSString *title, NSString *more) {
  if (quiet) { fprintf(stderr, "import: %s\n%s\n", title.UTF8String, more.UTF8String); return; }
  NSAlert *a = [NSAlert new]; a.messageText = title; a.informativeText = more; [a runModal];
}
/* The saves without a folder: into which of the player's? nil = never mind. */
static NSString *ask_folder(BOOL quiet, unsigned long n) {
  NSMutableArray *have = [NSMutableArray array]; for (NSString *f in inside(saves_folder())) if (![f hasPrefix:@"."] && is_folder([saves_folder() stringByAppendingPathComponent:f])) [have addObject:f];
  if (!have.count) return @"";
  if (have.count == 1 || quiet) return have[0];
  NSAlert *a = [NSAlert new]; NSPopUpButton *p = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 260, 26) pullsDown:NO]; [p addItemsWithTitles:have]; a.accessoryView = p;
  a.messageText = [NSString stringWithFormat:pk_say("Who do these saves belong to? (%lu)", "À qui appartiennent ces sauvegardes ? (%lu)", "De quem são estes jogos salvos? (%lu)"), n];
  [a addButtonWithTitle:pk_say("Import", "Importer", "Importar")]; [a addButtonWithTitle:pk_say("Cancel", "Annuler", "Cancelar")];
  return [a runModal] == NSAlertFirstButtonReturn ? p.titleOfSelectedItem : nil;
}
static void import_from(NSArray<NSString *> *sources, BOOL quiet) {
  NSMutableDictionary *found = [NSMutableDictionary dictionary]; for (NSString *s in sources) collect(s, found);
  unsigned long saves = 0, loose = 0; for (NSString *k in found) if (is_save(found[k])) { saves++; if (![found[k] stringByDeletingLastPathComponent].length) loose++; }
  if (!saves) { tell(quiet, pk_say("No saves found", "Aucune sauvegarde trouvée", "Nenhum jogo salvo encontrado"),
    [NSString stringWithFormat:pk_say("Choose the game's folder from Windows, or its folder “%s”.", "Choisissez le dossier du jeu venant de Windows, ou son dossier « %s ».", "Escolha a pasta do jogo que veio do Windows, ou a pasta “%s” dentro dela."), last_name().UTF8String]); return; }
  NSString *folder = nil;
  if (loose && !pk_game.save_flat) {
    folder = ask_folder(quiet, loose); if (!folder) return;
    if (!folder.length) { tell(quiet, pk_say("These saves need an owner", "Il manque un joueur", "Falta um jogador"),
      pk_say("Start a new game first, so that your name exists. Then import again.", "Commencez d’abord une partie pour créer votre nom, puis recommencez l’importation.", "Primeiro comece um jogo para criar o seu nome. Depois importe de novo.")); return; }
  }
  NSMutableArray *copied = [NSMutableArray array], *renamed = [NSMutableArray array], *failed = [NSMutableArray array], *kept = [NSMutableArray array];
  copy_all(found, folder, copied, renamed, failed, kept);
  NSMutableArray *say = [NSMutableArray array];
  if (copied.count) [say addObject:list(copied)];
  else if (!failed.count) [say addObject:pk_say("Everything was here already.", "Tout était déjà là.", "Já estava tudo aqui.")];
  if (renamed.count) [say addObject:[NSString stringWithFormat:pk_say("Another save had the same name, so these got a new one:\n%@", "Une autre sauvegarde portait déjà ce nom. Nouveaux noms :\n%@", "Já havia outro jogo salvo com o mesmo nome. Novos nomes:\n%@"), list(renamed)]];
  if (kept.count) [say addObject:[NSString stringWithFormat:pk_say("Different here, and left as it was:\n%@", "Différent ici, et laissé tel quel :\n%@", "Diferente aqui, e mantido como estava:\n%@"), list(kept)]];
  if (failed.count) [say addObject:[NSString stringWithFormat:pk_say("Could not be copied:\n%@", "Impossible de copier :\n%@", "Não foi possível copiar:\n%@"), list(failed)]];
  if (copied.count) [say addObject:pk_say("Your old folder was not changed.", "Votre ancien dossier n’a pas été modifié.", "A sua pasta antiga não foi alterada.")];
  tell(quiet, copied.count ? pk_say("Saves imported", "Sauvegardes importées", "Jogos salvos importados") : failed.count ? pk_say("The import failed", "L’importation a échoué", "A importação falhou") : pk_say("Nothing new", "Rien de nouveau", "Nada de novo"), [say componentsJoinedByString:@"\n\n"]);
  if (copied.count) pk_sync_saves_changed();
}

/* Opens the app again once this process is gone. */
static int restart;
static void open_again(void) {
  if (!restart) return;
  NSTask *t = [NSTask new]; t.executableURL = [NSURL fileURLWithPath:@"/bin/sh"];
  t.arguments = @[@"-c", @"while kill -0 \"$1\" 2>/dev/null; do sleep 0.2; done; exec /usr/bin/open \"$2\"", @"sh", [NSString stringWithFormat:@"%d", getpid()], NSBundle.mainBundle.bundlePath];
  [t launchAndReturnError:NULL];
}
void pk_app_restart(void) { if (!restart) { restart = 1; pk_at_end(open_again); } [NSApp terminate:nil]; }

@interface PkApp : NSObject
@end
@implementation PkApp
- (void)importSaves:(id)s {
  (void)s; NSOpenPanel *p = [NSOpenPanel openPanel]; p.canChooseDirectories = p.canChooseFiles = p.allowsMultipleSelection = YES;
  p.prompt = pk_say("Import", "Importer", "Importar");
  p.message = [NSString stringWithFormat:pk_say("Choose the game's folder from Windows, its folder “%s”, or single saves.", "Choisissez le dossier du jeu venant de Windows, son dossier « %s », ou des sauvegardes.", "Escolha a pasta do jogo que veio do Windows, a pasta “%s” dentro dela, ou jogos salvos avulsos."), last_name().UTF8String];
  if ([p runModal] != NSModalResponseOK) return;
  NSMutableArray *a = [NSMutableArray array]; for (NSURL *u in p.URLs) [a addObject:u.path]; import_from(a, NO);
}
- (void)showSaves:(id)s { (void)s; [NSFileManager.defaultManager createDirectoryAtPath:saves_folder() withIntermediateDirectories:YES attributes:nil error:NULL]; [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:saves_folder()]]; }
- (void)openSync:(id)s { (void)s; pk_sync_open(); }
@end
void pk_app_menu(void *app_menu) {
  static PkApp *me; if (pk_game.menu) pk_game.menu(app_menu);
  if (!pk_game.save_dir || !pk_game.save_ext) return;
  NSMenu *m = (__bridge NSMenu *)app_menu; me = [PkApp new]; [m addItem:NSMenuItem.separatorItem];
  [m addItemWithTitle:pk_say("Import Saves…", "Importer des sauvegardes…", "Importar Jogos Salvos…") action:@selector(importSaves:) keyEquivalent:@""].target = me;
  [m addItemWithTitle:pk_say("Show Saves in Finder", "Afficher les sauvegardes dans le Finder", "Mostrar Jogos Salvos no Finder") action:@selector(showSaves:) keyEquivalent:@""].target = me;
  [m addItemWithTitle:pk_say("Dropbox Sync…", "Synchronisation Dropbox…", "Sincronização com o Dropbox…") action:@selector(openSync:) keyEquivalent:@""].target = me;
  const char *t = getenv("PK_IMPORT"); if (t && *t) { import_from([text(t) componentsSeparatedByString:@":"], YES); exit(0); }        /* for tests */
}
