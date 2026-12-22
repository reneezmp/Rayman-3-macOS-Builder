/* The app-only UI: menu, Import Saves, the window state and (later) the settings. */
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "win.h"
#include "app.h"
#include "trophies.h"

/* The game's five languages, by the names its ubi.ini uses. */
static const struct { const char *code, *name; NSString *title; } languages[] = {
  {"en", "English", @"English"}, {"fr", "French", @"Français"}, {"de", "German", @"Deutsch"}, {"it", "Italian", @"Italiano"}, {"es", "Spanish", @"Español"} };
#define N_LANGUAGES 5
static const char kUbi[] = "C:\\windows\\Ubisoft\\ubi.ini";
/* The first start's choice: the Mac's language if the game speaks it. */
const char *r3_first_language(void) {
  const char *lang = getenv("R3_LANG"); NSArray<NSString *> *l = [NSLocale preferredLanguages];
  if (!lang || !*lang) lang = l.count ? l[0].UTF8String : "en";
  for (int i = 0; i < N_LANGUAGES; i++) if (!strncasecmp(lang, languages[i].code, 2)) return languages[i].name;
  return "English";
}
static int language_index(void) {
  char b[64]; r3_ini_str(kUbi, "Rayman3", "Language", "", b, sizeof b);
  for (int i = 0; i < N_LANGUAGES; i++) if (!strcasecmp(b, languages[i].name)) return i;
  return -1;
}
/* The app's own windows exist in French and in English: they follow the game. */
const char *r3_app_language(void) {
  const char *lang = getenv("R3_LANG");
  if (lang && *lang) return !strncasecmp(lang, "fr", 2) ? "French" : "English";
  static int french = -1;                       /* fixed for this run, as the game's is */
  if (french < 0) { int i = r3_app_mode ? language_index() : -1; french = !strcmp(i >= 0 ? languages[i].name : r3_first_language(), "French"); }
  return french ? "French" : "English";
}
static int app_french(void) { return !strcmp(r3_app_language(), "French"); }
static NSString *app_string(const char *s) { return s ? [NSString stringWithUTF8String:s] : @""; }

static int app_restart;
/* Called when the game has ended and its saves are sent: opens the app again once this process is gone. */
void r3_app_restart_if_asked(void) {
  if (!app_restart) return;
  app_restart = 0;
  NSTask *t = [NSTask new]; t.executableURL = [NSURL fileURLWithPath:@"/bin/sh"];
  t.arguments = @[@"-c", @"while kill -0 \"$1\" 2>/dev/null; do sleep 0.2; done; exec /usr/bin/open \"$2\"", @"sh",
    [NSString stringWithFormat:@"%d", getpid()], [NSBundle mainBundle].bundlePath];
  [t launchAndReturnError:NULL];
}

@interface R3AppController : NSObject <NSMenuDelegate>
- (void)importSaves:(id)sender;
- (void)openSettings:(id)sender;
- (void)openSync:(id)sender;
- (void)openTrophies:(id)sender;
- (void)importFromFolder:(NSString *)src force:(BOOL)force;
@end
@implementation R3AppController
- (void)openSettings:(id)sender { (void)sender; r3_app_settings_open(); }
- (void)openSync:(id)sender { (void)sender; r3_sync_open(); }
- (void)openTrophies:(id)sender { (void)sender; r3_trophies_open_page(); }
- (void)menuNeedsUpdate:(NSMenu *)menu {
  int now = language_index();
  for (NSMenuItem *m in menu.itemArray) m.state = m.tag == now ? NSControlStateValueOn : NSControlStateValueOff;
}
- (void)chooseLanguage:(NSMenuItem *)m {
  int i = (int)m.tag; if (i < 0 || i >= N_LANGUAGES || i == language_index()) return;
  BOOL fr = app_french(); NSAlert *a = [NSAlert new];
  if (!r3_ini_set(kUbi, "Rayman3", "Language", languages[i].name)) {
    a.messageText = fr ? @"La langue n'a pas pu être enregistrée." : @"The language could not be saved."; [a runModal]; return;
  }
  if (getenv("R3_TEST_LANGUAGE")) return;
  a.messageText = [NSString stringWithFormat:fr ? @"Langue du jeu : %@" : @"Game language: %@", languages[i].title];
  a.informativeText = fr ? @"Le jeu doit redémarrer pour changer de langue. Ce que vous avez fait depuis la dernière sauvegarde du jeu sera perdu." :
    @"The game must restart to change its language. Anything since the game's last save will be lost.";
  [a addButtonWithTitle:fr ? @"Redémarrer" : @"Restart Now"]; [a addButtonWithTitle:fr ? @"Plus tard" : @"Later"];
  a.buttons[1].keyEquivalent = @"\033";
  if ([a runModal] == NSAlertFirstButtonReturn) { app_restart = 1; [NSApp terminate:nil]; }
}
- (void)importSaves:(id)sender {
  (void)sender;
  NSOpenPanel *p = [NSOpenPanel openPanel];
  p.canChooseDirectories = YES; p.canChooseFiles = NO; p.allowsMultipleSelection = NO;
  BOOL fr = app_french();
  p.prompt = fr ? @"Importer" : @"Import";
  p.message = fr ? @"Choisissez le dossier où se trouvent vos anciennes sauvegardes : par exemple Rayman3-Test (le dossier avec Play.command). Un dossier qui le contient marche aussi : l'app cherche les sauvegardes dedans." :
                   @"Choose the folder that holds your old saves: for example Rayman3-Test (the folder with Play.command). A folder that contains it works too: the app looks inside for the saves.";
  NSString *dev = [NSHomeDirectory() stringByAppendingPathComponent:@"Developer"];
  if ([[NSFileManager defaultManager] fileExistsAtPath:dev]) p.directoryURL = [NSURL fileURLWithPath:dev];
  if ([p runModal] != NSModalResponseOK) return;
  [self importFromFolder:p.URL.path force:NO];
}
- (void)copyFirstStartUbi:(NSString *)src to:(NSString *)dst fm:(NSFileManager *)fm {
  if (![fm fileExistsAtPath:src]) return;
  if ([fm fileExistsAtPath:dst]) {
    NSString *s = [NSString stringWithContentsOfFile:dst encoding:NSUTF8StringEncoding error:NULL];
    if (!s || [s rangeOfString:@"Rayman 3 first-start defaults"].location == NSNotFound) return;
    [fm removeItemAtPath:dst error:NULL];
  }
  NSString *dir = [dst stringByDeletingLastPathComponent];
  [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
  NSError *e = nil;
  if (![fm copyItemAtPath:src toPath:dst error:&e]) {
    NSAlert *a = [[NSAlert alloc] init];
    a.messageText = app_french() ? @"L'importation a échoué." : @"The import failed.";
    a.informativeText = e ? e.localizedDescription : dst;
    [a runModal];
  }
}
- (void)copyIfMissing:(NSString *)src to:(NSString *)dst fm:(NSFileManager *)fm {
  if (![fm fileExistsAtPath:src]) return;
  if ([fm fileExistsAtPath:dst]) return;
  NSString *dir = [dst stringByDeletingLastPathComponent];
  [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
  NSError *e = nil;
  if (![fm copyItemAtPath:src toPath:dst error:&e]) {
    NSAlert *a = [[NSAlert alloc] init];
    a.messageText = app_french() ? @"L'importation a échoué." : @"The import failed.";
    a.informativeText = e ? e.localizedDescription : dst;
    [a runModal];
  }
}
/* The SaveGame folder (with at least one .sav) at or below src, at most five levels down; nil if none. */
static NSString *find_save_dir(NSFileManager *fm, NSString *src) {
  NSMutableArray<NSString *> *queue = [NSMutableArray arrayWithObject:src];
  NSMutableArray<NSNumber *> *depth = [NSMutableArray arrayWithObject:@0];
  int visited = 0;
  while (queue.count && visited++ < 20000) {
    NSString *d = queue[0]; int k = depth[0].intValue; [queue removeObjectAtIndex:0]; [depth removeObjectAtIndex:0];
    if ([d.lastPathComponent caseInsensitiveCompare:@"SaveGame"] == NSOrderedSame) {
      for (NSString *n in [fm contentsOfDirectoryAtPath:d error:NULL]) if ([n.pathExtension.lowercaseString isEqualToString:@"sav"]) return d;
    }
    if (k >= 5) continue;
    for (NSString *n in [[fm contentsOfDirectoryAtPath:d error:NULL] sortedArrayUsingSelector:@selector(compare:)]) {
      if ([n hasPrefix:@"."] || [n isEqualToString:@"Library"] || [n.pathExtension.lowercaseString isEqualToString:@"app"]) continue;
      NSString *c = [d stringByAppendingPathComponent:n]; BOOL dir = NO;
      NSDictionary *at = [fm attributesOfItemAtPath:c error:NULL];
      if ([at[NSFileType] isEqualToString:NSFileTypeSymbolicLink]) continue;
      if ([fm fileExistsAtPath:c isDirectory:&dir] && dir) { [queue addObject:c]; [depth addObject:@(k + 1)]; }
    }
  }
  return nil;
}
static void import_note(BOOL quiet, NSString *title, NSString *text) {
  if (quiet) { fprintf(stderr, "import: %s: %s\n", title.UTF8String, text.UTF8String); return; }
  NSAlert *a = [[NSAlert alloc] init]; a.messageText = title; a.informativeText = text; [a runModal];
}
- (void)importFromFolder:(NSString *)src force:(BOOL)force {
  NSFileManager *fm = [NSFileManager defaultManager];
  BOOL fr = app_french(), quiet = force;
  NSString *saveDir = find_save_dir(fm, src);
  if (!saveDir) {
    import_note(quiet, fr ? @"Aucune sauvegarde trouvée" : @"No saves found",
      [NSString stringWithFormat:fr ? @"Il n'y a pas de sauvegarde dans « %@ ».\n\nChoisissez le dossier Rayman3-Test (celui avec Play.command)." :
                                      @"There are no saves in \u201c%@\u201d.\n\nChoose the Rayman3-Test folder (the one with Play.command).", src.lastPathComponent]);
    return;
  }
  /* SaveGame is <game>/GAMEDATA/SaveGame; the game's windows folder sits beside <game>. */
  NSString *game = [[saveDir stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
  NSString *windows = [[game stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"windows"];
  NSArray<NSString *> *items = [fm contentsOfDirectoryAtPath:saveDir error:NULL];
  NSMutableArray<NSString *> *saves = [NSMutableArray array];
  for (NSString *n in items) if ([n.pathExtension.lowercaseString isEqualToString:@"sav"]) [saves addObject:n];
  NSString *owner = app_string(r3_owner_dir);
  NSString *destDir = [[owner stringByAppendingPathComponent:@"GAMEDATA"] stringByAppendingPathComponent:@"SaveGame"];
  NSMutableArray<NSString *> *existing = [NSMutableArray array];
  for (NSString *n in saves) if ([fm fileExistsAtPath:[destDir stringByAppendingPathComponent:n]]) [existing addObject:n];
  if (existing.count && !force) {
    NSAlert *a = [[NSAlert alloc] init];
    a.messageText = fr ? @"Remplacer les sauvegardes existantes ?" : @"Replace existing saves?";
    a.informativeText = [NSString stringWithFormat:fr ? @"Ces sauvegardes existent déjà :\n%@\n\nElles seront remplacées. Les fichiers de l'ancien dossier ne sont pas modifiés." :
                                                       @"These saves already exist:\n%@\n\nThey will be replaced. The old folder is not changed.",
                         [existing componentsJoinedByString:@"\n"]];
    [a addButtonWithTitle:fr ? @"Remplacer" : @"Replace"];
    [a addButtonWithTitle:fr ? @"Annuler" : @"Cancel"];
    if ([a runModal] != NSAlertFirstButtonReturn) return;
  }
  [fm createDirectoryAtPath:destDir withIntermediateDirectories:YES attributes:nil error:NULL];
  NSError *e = nil;
  for (NSString *n in saves) {
    NSString *dst = [destDir stringByAppendingPathComponent:n];
    if ([fm fileExistsAtPath:dst]) [fm removeItemAtPath:dst error:NULL];
    if (![fm copyItemAtPath:[saveDir stringByAppendingPathComponent:n] toPath:dst error:&e]) {
      NSAlert *a = [[NSAlert alloc] init];
      a.messageText = fr ? @"L'importation a échoué." : @"The import failed.";
      a.informativeText = e ? e.localizedDescription : dst;
      [a runModal];
      return;
    }
  }
  [self copyFirstStartUbi:[game stringByAppendingPathComponent:@"controller.ini"] to:[owner stringByAppendingPathComponent:@"controller.ini"] fm:fm];
  [self copyFirstStartUbi:[game stringByAppendingPathComponent:@"display.ini"] to:[owner stringByAppendingPathComponent:@"display.ini"] fm:fm];
  /* The old ubi.ini holds the game's language and its own 4:3 mode.  It replaces the
     first-start default, but not a file the owner has edited. */
  [self copyFirstStartUbi:[windows stringByAppendingPathComponent:@"Ubisoft/ubi.ini"] to:[owner stringByAppendingPathComponent:@"windows/Ubisoft/ubi.ini"] fm:fm];
  NSMutableArray<NSString *> *names = [NSMutableArray array];
  for (NSString *n in saves) [names addObject:n.stringByDeletingPathExtension];
  import_note(quiet, fr ? @"Sauvegardes importées" : @"Saves imported",
    [NSString stringWithFormat:fr ? @"%@\n\nQuittez Rayman 3 (⌘Q) et rouvrez-le, puis choisissez « Continuer » dans le menu du jeu. L'ancien dossier n'a pas été modifié." :
                                    @"%@\n\nQuit Rayman 3 (⌘Q) and open it again, then choose \u201cContinue\u201d in the game's menu. The old folder was not changed.",
     [names componentsJoinedByString:@", "]]);
}
@end

@interface R3SettingsController : NSObject <NSWindowDelegate>
@property(strong) NSWindow *window;
@property(strong) NSButton *wide, *vsync, *invX, *invY, *trophy;
@property(strong) NSPopUpButton *res, *menu;
@property(strong) NSSlider *dead;
@property(strong) NSTextField *deadLabel;
- (void)changed:(id)sender;
@end
static NSStackView *settings_row(NSString *title, NSView *control, CGFloat label_w, CGFloat control_w) {
  NSTextField *l = [NSTextField labelWithString:title];
  NSStackView *row = [NSStackView stackViewWithViews:@[l, control]];
  row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  row.alignment = NSLayoutAttributeCenterY;
  row.spacing = 12;
  [l.widthAnchor constraintEqualToConstant:label_w].active = YES;
  if (control) [control.widthAnchor constraintEqualToConstant:control_w].active = YES;
  return row;
}
@implementation R3SettingsController
- (void)open {
  if (self.window) { [self.window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES]; return; }
  BOOL fr = app_french();
  self.wide = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.vsync = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.invX = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.invY = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.trophy = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.res = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  NSArray<NSString *> *rt = fr ? @[@"Natif", @"1440", @"1080", @"900"] : @[@"Native", @"1440", @"1080", @"900"];
  for (NSString *t in rt) [self.res addItemWithTitle:t];
  self.res.target = self; self.res.action = @selector(changed:);
  self.menu = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  NSArray<NSString *> *mt = fr ? @[@"Disposition Nintendo", @"Disposition Xbox", @"Automatique"] :
                                 @[@"Nintendo layout", @"Xbox layout", @"Automatic"];
  for (NSString *t in mt) [self.menu addItemWithTitle:t];
  [[self.menu itemAtIndex:0] setTag:1]; [[self.menu itemAtIndex:1] setTag:0]; [[self.menu itemAtIndex:2] setTag:2];
  self.menu.target = self; self.menu.action = @selector(changed:);
  self.dead = [NSSlider sliderWithValue:15 minValue:0 maxValue:50 target:self action:@selector(changed:)];
  self.dead.continuous = YES;
  self.deadLabel = [NSTextField labelWithString:@"15 %"];
  NSArray<NSString *> *titles = @[fr ? @"Grand écran" : @"Widescreen", fr ? @"Résolution" : @"Resolution",
    fr ? @"Synchronisation verticale" : @"VSync", fr ? @"Boutons des menus" : @"Menu buttons",
    fr ? @"Inverser la caméra X" : @"Invert camera X", fr ? @"Inverser la caméra Y" : @"Invert camera Y",
    fr ? @"Zone morte" : @"Dead zone", fr ? @"Notifications de trophées" : @"Trophy notifications"];
  CGFloat label_w = 0;
  for (NSString *t in titles) {
    NSTextField *l = [NSTextField labelWithString:t];
    label_w = MAX(label_w, l.intrinsicContentSize.width);
  }
  CGFloat control_w = MAX(220, MAX([self.res fittingSize].width, [self.menu fittingSize].width));
  NSFont *bold = [NSFont boldSystemFontOfSize:13];
  NSTextField *(^sec)(NSString *) = ^(NSString *t) { NSTextField *l = [NSTextField labelWithString:t]; l.font = bold; return l; };
  NSStackView *sliderRow = [NSStackView stackViewWithViews:@[self.dead, self.deadLabel]];
  sliderRow.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  sliderRow.alignment = NSLayoutAttributeCenterY;
  sliderRow.spacing = 8;
  [self.dead.widthAnchor constraintEqualToConstant:control_w - 48].active = YES;
  NSStackView *root = [NSStackView stackViewWithViews:@[
    sec(fr ? @"Image" : @"Picture"),
    settings_row(fr ? @"Grand écran" : @"Widescreen", self.wide, label_w, control_w),
    settings_row(fr ? @"Résolution" : @"Resolution", self.res, label_w, control_w),
    settings_row(fr ? @"Synchronisation verticale" : @"VSync", self.vsync, label_w, control_w),
    settings_row(fr ? @"Notifications de trophées" : @"Trophy notifications", self.trophy, label_w, control_w),
    sec(fr ? @"Manette" : @"Controller"),
    settings_row(fr ? @"Boutons des menus" : @"Menu buttons", self.menu, label_w, control_w),
    settings_row(fr ? @"Inverser la caméra X" : @"Invert camera X", self.invX, label_w, control_w),
    settings_row(fr ? @"Inverser la caméra Y" : @"Invert camera Y", self.invY, label_w, control_w),
    settings_row(fr ? @"Zone morte" : @"Dead zone", sliderRow, label_w, control_w)
  ]];
  root.orientation = NSUserInterfaceLayoutOrientationVertical;
  root.alignment = NSLayoutAttributeLeading;
  root.spacing = 8;
  root.edgeInsets = NSEdgeInsetsMake(18, 20, 18, 20);
  root.translatesAutoresizingMaskIntoConstraints = NO;
  NSView *content = [[NSView alloc] initWithFrame:NSZeroRect];
  [content addSubview:root];
  [NSLayoutConstraint activateConstraints:@[
    [root.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
    [root.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
    [root.topAnchor constraintEqualToAnchor:content.topAnchor],
    [root.bottomAnchor constraintEqualToAnchor:content.bottomAnchor]
  ]];
  NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 460, 360)
    styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable) backing:NSBackingStoreBuffered defer:NO];
  w.title = fr ? @"Réglages" : @"Settings";
  w.releasedWhenClosed = NO;
  w.delegate = self;
  w.contentView = content;
  [content layoutSubtreeIfNeeded];
  NSSize fit = content.fittingSize;
  [w setContentSize:NSMakeSize(fit.width, fit.height)];
  self.window = w;
  [self.window center];
  [self loadValues];
  [self.window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}
- (void)loadValues {
  const char *d = "C:\\Rayman3\\display.ini", *c = "C:\\Rayman3\\controller.ini";
  self.wide.state = r3_ini_int(d, "Display", "Widescreen", 1) ? NSControlStateValueOn : NSControlStateValueOff;
  self.vsync.state = r3_ini_int(d, "Display", "VSync", 1) ? NSControlStateValueOn : NSControlStateValueOff;
  self.trophy.state = r3_ini_int(d, "Display", "TrophyNotifications", 1) ? NSControlStateValueOn : NSControlStateValueOff;
  char rv[64]; r3_ini_str(d, "Display", "Resolution", "native", rv, sizeof rv);
  if (!strcasecmp(rv, "1440")) [self.res selectItemAtIndex:1];
  else if (!strcasecmp(rv, "1080")) [self.res selectItemAtIndex:2];
  else if (!strcasecmp(rv, "900")) [self.res selectItemAtIndex:3];
  else [self.res selectItemAtIndex:0];
  self.invX.state = r3_ini_int(c, "Controller", "InvertCameraX", 0) ? NSControlStateValueOn : NSControlStateValueOff;
  self.invY.state = r3_ini_int(c, "Controller", "InvertCameraY", 0) ? NSControlStateValueOn : NSControlStateValueOff;
  [self.menu selectItemWithTag:r3_ini_int(c, "Controller", "MenuSwapAB", 2)];
  int dz = r3_ini_int(c, "Controller", "DeadzonePercent", 15);
  if (dz < 0) dz = 0; if (dz > 50) dz = 50;
  self.dead.integerValue = dz;
  self.deadLabel.stringValue = [NSString stringWithFormat:@"%d %%", dz];
}
- (void)changed:(id)sender {
  (void)sender;
  const char *d = "C:\\Rayman3\\display.ini", *c = "C:\\Rayman3\\controller.ini";
  r3_ini_set(d, "Display", "Widescreen", self.wide.state == NSControlStateValueOn ? "1" : "0");
  const char *rv = "native";
  switch (self.res.indexOfSelectedItem) { case 1: rv = "1440"; break; case 2: rv = "1080"; break; case 3: rv = "900"; break; }
  r3_ini_set(d, "Display", "Resolution", rv);
  r3_ini_set(d, "Display", "VSync", self.vsync.state == NSControlStateValueOn ? "1" : "0");
  r3_ini_set(d, "Display", "TrophyNotifications", self.trophy.state == NSControlStateValueOn ? "1" : "0");
  r3_trophies_settings_changed();
  r3_display_reload();
  char t[16]; snprintf(t, sizeof t, "%ld", (long)self.menu.selectedItem.tag);
  r3_ini_set(c, "Controller", "MenuSwapAB", t);
  r3_ini_set(c, "Controller", "InvertCameraX", self.invX.state == NSControlStateValueOn ? "1" : "0");
  r3_ini_set(c, "Controller", "InvertCameraY", self.invY.state == NSControlStateValueOn ? "1" : "0");
  snprintf(t, sizeof t, "%ld", (long)self.dead.integerValue);
  r3_ini_set(c, "Controller", "DeadzonePercent", t);
  r3_pad_reload();
  self.deadLabel.stringValue = [NSString stringWithFormat:@"%ld %%", (long)self.dead.integerValue];
}
@end
static R3SettingsController *g_settings;
void r3_app_settings_open(void) {
  if (!g_settings) g_settings = [R3SettingsController new];
  [g_settings open];
}
void r3_app_test_settings(void) {
  if (!g_settings || !g_settings.window) return;
  [g_settings.res selectItemAtIndex:2];
  g_settings.wide.state = NSControlStateValueOff;
  g_settings.vsync.state = NSControlStateValueOff;
  [g_settings.menu selectItemWithTag:1];
  g_settings.invX.state = NSControlStateValueOn;
  g_settings.invY.state = NSControlStateValueOn;
  g_settings.dead.integerValue = 25;
  [g_settings changed:nil];
}
static R3AppController *g_controller;
static NSMenu *g_language_menu;
void r3_app_test_import(void) {
  const char *tl = getenv("R3_TEST_LANGUAGE");       /* choose through the menu, as a click does */
  if (tl) for (int i = 0; i < N_LANGUAGES; i++) if (!strcmp(languages[i].name, tl)) [g_language_menu performActionForItemAtIndex:i];
  const char *f = getenv("R3_IMPORT_FOLDER");
  if (!f || !*f || !g_controller) return;
  [g_controller importFromFolder:app_string(f) force:getenv("R3_IMPORT_REPLACE") != NULL];
}
void r3_app_menu_setup(void *appMenuPtr, void *viewMenuPtr) {
  if (!r3_app_mode) return;
  @autoreleasepool {
    NSMenu *appMenu = (__bridge NSMenu *)appMenuPtr;
    NSMenu *viewMenu = (__bridge NSMenu *)viewMenuPtr;
    g_controller = [R3AppController new];
    BOOL fr = app_french();
    NSMenuItem *settings = [[NSMenuItem alloc] initWithTitle:(fr ? @"Réglages…" : @"Settings…") action:@selector(openSettings:) keyEquivalent:@","];
    settings.target = g_controller;
    [appMenu insertItem:settings atIndex:0];
    NSMenuItem *imp = [[NSMenuItem alloc] initWithTitle:(fr ? @"Importer des sauvegardes…" : @"Import Saves…") action:@selector(importSaves:) keyEquivalent:@""];
    imp.target = g_controller;
    [appMenu insertItem:imp atIndex:1];
    NSMenuItem *syn = [[NSMenuItem alloc] initWithTitle:(fr ? @"Synchronisation Dropbox…" : @"Dropbox Sync…") action:@selector(openSync:) keyEquivalent:@""];
    syn.target = g_controller;
    [appMenu insertItem:syn atIndex:2];
    NSMenu *lm = [[NSMenu alloc] initWithTitle:fr ? @"Langue du jeu" : @"Game Language"]; lm.delegate = g_controller;
    for (int i = 0; i < N_LANGUAGES; i++) {
      NSMenuItem *m = [[NSMenuItem alloc] initWithTitle:languages[i].title action:@selector(chooseLanguage:) keyEquivalent:@""];
      m.tag = i; m.target = g_controller; [lm addItem:m];
    }
    NSMenuItem *li = [[NSMenuItem alloc] initWithTitle:lm.title action:nil keyEquivalent:@""];
    li.submenu = lm; [appMenu insertItem:li atIndex:1];
    [appMenu insertItem:[NSMenuItem separatorItem] atIndex:4];
    NSMenuItem *tro = [[NSMenuItem alloc] initWithTitle:(fr ? @"Trophées…" : @"Trophies…") action:@selector(openTrophies:) keyEquivalent:@""];
    tro.target = g_controller;
    [appMenu insertItem:tro atIndex:1];
    g_language_menu = lm;
    /* Without an Edit menu, Cmd-V does nothing in a text field. */
    NSMenu *edit = [[NSMenu alloc] initWithTitle:fr ? @"Édition" : @"Edit"];
    [edit addItemWithTitle:fr ? @"Couper" : @"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:fr ? @"Copier" : @"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:fr ? @"Coller" : @"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:fr ? @"Tout sélectionner" : @"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    NSMenuItem *editItem = [[NSMenuItem alloc] initWithTitle:edit.title action:nil keyEquivalent:@""];
    editItem.submenu = edit; [viewMenu.supermenu insertItem:editItem atIndex:1];
    if (viewMenu.numberOfItems > 0) {
      NSMenuItem *fs = [viewMenu itemAtIndex:0];
      fs.title = fr ? @"Plein écran" : @"Toggle Full Screen";
    }
  }
}

/* The window state is kept in the owner's folder, so tests with HOME stay there too. */
static int app_want_full;
static NSRect app_normal_frame;
static NSString *app_state_path(void) {
  const char *d = r3_owner_dir[0] ? r3_owner_dir : getenv("HOME");
  if (!d) return nil;
  return [app_string(d) stringByAppendingPathComponent:@"window.state"];
}
static void app_write_state(NSWindow *w, int full) {
  if (!r3_app_mode) return;
  NSString *p = app_state_path(); if (!p) return;
  char b[512];
  snprintf(b, sizeof b, "%.2f %.2f %.2f %.2f %d\n", app_normal_frame.origin.x, app_normal_frame.origin.y, app_normal_frame.size.width, app_normal_frame.size.height, full);
  [app_string(b) writeToFile:p atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}
int r3_app_window_restore(void *windowPtr) {
  if (!r3_app_mode || getenv("R3_WINDOW")) return 0;
  NSWindow *w = (__bridge NSWindow *)windowPtr;
  NSString *p = app_state_path(); if (!p) return 0;
  NSString *s = [NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:NULL];
  if (!s) return 0;
  double x, y, ww, hh; int full = 0;
  if (sscanf(s.UTF8String, "%lf %lf %lf %lf %d", &x, &y, &ww, &hh, &full) != 5) return 0;
  if (ww < 100 || hh < 100) return 0;
  app_normal_frame = NSMakeRect(x, y, ww, hh);
  [w setFrame:app_normal_frame display:NO];
  app_want_full = full;
  return 1;
}
void r3_app_window_shown(void *windowPtr) {
  if (!r3_app_mode) return;
  if (app_want_full) {
    NSWindow *w = (__bridge NSWindow *)windowPtr;
    app_want_full = 0;
    [w toggleFullScreen:nil];
  }
}
void r3_app_window_changed(void *windowPtr) {
  if (!r3_app_mode) return;
  NSWindow *w = (__bridge NSWindow *)windowPtr;
  int full = (w.styleMask & NSWindowStyleMaskFullScreen) != 0;
  if (!full) app_normal_frame = w.frame;
  app_write_state(w, full);
}
void r3_app_window_fullscreen(void *windowPtr, int full) {
  if (!r3_app_mode) return;
  NSWindow *w = (__bridge NSWindow *)windowPtr;
  if (!full) app_normal_frame = w.frame;
  app_write_state(w, full);
}
