/* Rayman 3's own items in the program's menu: trophies, settings and the game's language. */
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win.h"
#include "mac.h"
#include "trophies.h"
#include "rayman.h"

/* The game's five languages, by the names that its ubi.ini uses. */
static const struct { const char *code, *name; NSString *title; } languages[] = {
  {"en", "English", @"English"}, {"fr", "French", @"Français"}, {"de", "German", @"Deutsch"}, {"it", "Italian", @"Italiano"}, {"es", "Spanish", @"Español"} };
#define N_LANGUAGES 5
/* The first start's choice: the Mac's language if the game speaks it. */
static const char *mac_language(void) { const char *l = getenv("PK_LANG"); return l && *l ? l : NSLocale.preferredLanguages.firstObject.UTF8String ?: "en"; }
const char *game_first_language(void) {
  for (int i = 0; i < N_LANGUAGES; i++) if (!strncasecmp(mac_language(), languages[i].code, 2)) return languages[i].name;
  return "English";
}
static int language_index(void) {
  char b[64]; pk_ini_str(UBI_INI, "Rayman3", "Language", "", b, sizeof b);
  for (int i = 0; i < N_LANGUAGES; i++) if (!strcasecmp(b, languages[i].name)) return i;
  return -1;
}
/* French with the French game, otherwise English; Portuguese on a Mac in Portuguese as long as the game is in English, as it does not speak it. Fixed for this run, as the game's is. */
void game_language_start(void) {
  const char *test = getenv("PK_LANG"); int i = pk_app_mode ? language_index() : -1; const char *g = i >= 0 && !(test && *test) ? languages[i].name : game_first_language();
  pk_language = !strcmp(g, "French") ? "fr" : !strcmp(g, "English") && !strncasecmp(mac_language(), "pt", 2) ? "pt" : "en";
}

@interface SettingsWindow : NSObject <NSWindowDelegate>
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
@implementation SettingsWindow
- (void)open {
  if (self.window) { [self.window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES]; return; }
  self.wide = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.vsync = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.invX = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.invY = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.trophy = [NSButton checkboxWithTitle:@"" target:self action:@selector(changed:)];
  self.res = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  NSArray<NSString *> *rt = @[pk_say("Native", "Natif", "Nativa"), @"1440", @"1080", @"900"];
  for (NSString *t in rt) [self.res addItemWithTitle:t];
  self.res.target = self; self.res.action = @selector(changed:);
  self.menu = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  NSArray<NSString *> *mt = @[pk_say("Nintendo layout", "Disposition Nintendo", "Disposição Nintendo"), pk_say("Xbox layout", "Disposition Xbox", "Disposição Xbox"), pk_say("Automatic", "Automatique", "Automática")];
  for (NSString *t in mt) [self.menu addItemWithTitle:t];
  [[self.menu itemAtIndex:0] setTag:1]; [[self.menu itemAtIndex:1] setTag:0]; [[self.menu itemAtIndex:2] setTag:2];
  self.menu.target = self; self.menu.action = @selector(changed:);
  self.dead = [NSSlider sliderWithValue:15 minValue:0 maxValue:50 target:self action:@selector(changed:)];
  self.dead.continuous = YES;
  self.deadLabel = [NSTextField labelWithString:@"15 %"];
  NSArray<NSString *> *titles = @[pk_say("Widescreen", "Grand écran", "Tela larga"), pk_say("Resolution", "Résolution", "Resolução"),
    pk_say("VSync", "Synchronisation verticale", "Sincronização vertical"), pk_say("Menu buttons", "Boutons des menus", "Botões dos menus"),
    pk_say("Invert camera X", "Inverser la caméra X", "Inverter câmera X"), pk_say("Invert camera Y", "Inverser la caméra Y", "Inverter câmera Y"),
    pk_say("Dead zone", "Zone morte", "Zona morta"), pk_say("Trophy notifications", "Notifications de trophées", "Notificações de troféus")];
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
    sec(pk_say("Picture", "Image", "Imagem")),
    settings_row(pk_say("Widescreen", "Grand écran", "Tela larga"), self.wide, label_w, control_w),
    settings_row(pk_say("Resolution", "Résolution", "Resolução"), self.res, label_w, control_w),
    settings_row(pk_say("VSync", "Synchronisation verticale", "Sincronização vertical"), self.vsync, label_w, control_w),
    settings_row(pk_say("Trophy notifications", "Notifications de trophées", "Notificações de troféus"), self.trophy, label_w, control_w),
    sec(pk_say("Controller", "Manette", "Controle")),
    settings_row(pk_say("Menu buttons", "Boutons des menus", "Botões dos menus"), self.menu, label_w, control_w),
    settings_row(pk_say("Invert camera X", "Inverser la caméra X", "Inverter câmera X"), self.invX, label_w, control_w),
    settings_row(pk_say("Invert camera Y", "Inverser la caméra Y", "Inverter câmera Y"), self.invY, label_w, control_w),
    settings_row(pk_say("Dead zone", "Zone morte", "Zona morta"), sliderRow, label_w, control_w)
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
  w.title = pk_say("Settings", "Réglages", "Ajustes");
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
  const char *d = DISPLAY_INI, *c = CONTROLLER_INI;
  self.wide.state = pk_ini_int(d, "Display", "Widescreen", 1) ? NSControlStateValueOn : NSControlStateValueOff;
  self.vsync.state = pk_ini_int(d, "Display", "VSync", 1) ? NSControlStateValueOn : NSControlStateValueOff;
  self.trophy.state = pk_ini_int(d, "Display", "TrophyNotifications", 1) ? NSControlStateValueOn : NSControlStateValueOff;
  char rv[64]; pk_ini_str(d, "Display", "Resolution", "native", rv, sizeof rv);
  if (!strcasecmp(rv, "1440")) [self.res selectItemAtIndex:1];
  else if (!strcasecmp(rv, "1080")) [self.res selectItemAtIndex:2];
  else if (!strcasecmp(rv, "900")) [self.res selectItemAtIndex:3];
  else [self.res selectItemAtIndex:0];
  self.invX.state = pk_ini_int(c, "Controller", "InvertCameraX", 0) ? NSControlStateValueOn : NSControlStateValueOff;
  self.invY.state = pk_ini_int(c, "Controller", "InvertCameraY", 0) ? NSControlStateValueOn : NSControlStateValueOff;
  [self.menu selectItemWithTag:pk_ini_int(c, "Controller", "MenuSwapAB", 2)];
  int dz = pk_ini_int(c, "Controller", "DeadzonePercent", 15);
  if (dz < 0) dz = 0; if (dz > 50) dz = 50;
  self.dead.integerValue = dz;
  self.deadLabel.stringValue = [NSString stringWithFormat:@"%d %%", dz];
}
- (void)changed:(id)sender {
  (void)sender;
  const char *d = DISPLAY_INI, *c = CONTROLLER_INI;
  pk_ini_set(d, "Display", "Widescreen", self.wide.state == NSControlStateValueOn ? "1" : "0");
  const char *rv = "native";
  switch (self.res.indexOfSelectedItem) { case 1: rv = "1440"; break; case 2: rv = "1080"; break; case 3: rv = "900"; break; }
  pk_ini_set(d, "Display", "Resolution", rv);
  pk_ini_set(d, "Display", "VSync", self.vsync.state == NSControlStateValueOn ? "1" : "0");
  pk_ini_set(d, "Display", "TrophyNotifications", self.trophy.state == NSControlStateValueOn ? "1" : "0");
  game_trophies_settings_changed();
  game_display_reload();
  char t[16]; snprintf(t, sizeof t, "%ld", (long)self.menu.selectedItem.tag);
  pk_ini_set(c, "Controller", "MenuSwapAB", t);
  pk_ini_set(c, "Controller", "InvertCameraX", self.invX.state == NSControlStateValueOn ? "1" : "0");
  pk_ini_set(c, "Controller", "InvertCameraY", self.invY.state == NSControlStateValueOn ? "1" : "0");
  snprintf(t, sizeof t, "%ld", (long)self.dead.integerValue);
  pk_ini_set(c, "Controller", "DeadzonePercent", t);
  game_pad_reload();
  self.deadLabel.stringValue = [NSString stringWithFormat:@"%ld %%", (long)self.dead.integerValue];
}
@end
static SettingsWindow *g_settings;
static void settings_open(void) {
  if (!g_settings) g_settings = [SettingsWindow new];
  [g_settings open];
}
static void settings_test(void) {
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

@interface RaymanMenu : NSObject <NSMenuDelegate> @end
@implementation RaymanMenu
- (void)settings:(id)from { settings_open(); }
- (void)trophies:(id)from { pk_trophies_open(); }
- (void)menuNeedsUpdate:(NSMenu *)menu { int now = language_index(); for (NSMenuItem *m in menu.itemArray) m.state = m.tag == now ? NSControlStateValueOn : NSControlStateValueOff; }
- (void)language:(NSMenuItem *)m {
  int i = (int)m.tag; if (i < 0 || i >= N_LANGUAGES || i == language_index()) return;
  NSAlert *a = [NSAlert new];
  if (!pk_ini_set(UBI_INI, "Rayman3", "Language", languages[i].name)) { a.messageText = pk_say("The language could not be saved.", "La langue n’a pas pu être enregistrée.", "Não foi possível salvar o idioma."); [a runModal]; return; }
  if (getenv("PK_TEST_LANGUAGE")) return;
  a.messageText = [NSString stringWithFormat:pk_say("Game language: %@", "Langue du jeu : %@", "Idioma do jogo: %@"), languages[i].title];
  a.informativeText = pk_say("The game must restart to change its language. Anything since the game's last save will be lost.",
    "Le jeu doit redémarrer pour changer de langue. Ce que vous avez fait depuis la dernière sauvegarde du jeu sera perdu.", "O jogo precisa reiniciar para mudar de idioma. O que você fez desde o último salvamento do jogo será perdido.");
  [a addButtonWithTitle:pk_say("Restart Now", "Redémarrer", "Reiniciar")]; [a addButtonWithTitle:pk_say("Later", "Plus tard", "Mais tarde")]; a.buttons[1].keyEquivalent = @"\033";
  if ([a runModal] == NSAlertFirstButtonReturn) pk_app_restart();
}
@end

void game_menu(void *app_menu) {
  if (!pk_app_mode) return;
  static RaymanMenu *me; me = [RaymanMenu new]; NSMenu *m = (__bridge NSMenu *)app_menu; [m addItem:NSMenuItem.separatorItem];
  [m addItemWithTitle:pk_say("Settings…", "Réglages…", "Ajustes…") action:@selector(settings:) keyEquivalent:@","].target = me;
  [m addItemWithTitle:pk_say("Trophies…", "Trophées…", "Troféus…") action:@selector(trophies:) keyEquivalent:@""].target = me;
  NSMenu *l = [[NSMenu alloc] initWithTitle:pk_say("Game Language", "Langue du jeu", "Idioma do Jogo")]; l.delegate = me;
  for (int i = 0; i < N_LANGUAGES; i++) { NSMenuItem *x = [l addItemWithTitle:languages[i].title action:@selector(language:) keyEquivalent:@""]; x.tag = i; x.target = me; }
  [m addItemWithTitle:l.title action:nil keyEquivalent:@""].submenu = l;
  /* For tests: PK_TEST_LANGUAGE chooses through the menu, as a click does; PK_OPEN_SETTINGS opens the window, PK_SET_TEST changes everything in it. */
  const char *t = getenv("PK_TEST_LANGUAGE"); if (t) for (int i = 0; i < N_LANGUAGES; i++) if (!strcmp(languages[i].name, t)) dispatch_async(dispatch_get_main_queue(), ^{ [l performActionForItemAtIndex:i]; });
  if (getenv("PK_OPEN_SETTINGS")) dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ settings_open(); if (getenv("PK_SET_TEST")) settings_test(); });
}
