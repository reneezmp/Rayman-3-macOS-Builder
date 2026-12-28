/* What every kind of window needs: the language of the program's own texts, the menus, and the message when the game stops. */
#import <AppKit/AppKit.h>
#include "win.h"
#include "game.h"
#include "mac.h"
const char *pk_language; static int has_window;
NSString *pk_say(const char *en, const char *fr, const char *pt) {
  NSString *l = pk_language ? [NSString stringWithUTF8String:pk_language] : NSLocale.preferredLanguages.firstObject;
  return [NSString stringWithUTF8String:[l hasPrefix:@"fr"] ? fr : [l hasPrefix:@"pt"] ? pt : en];
}

@interface NSObject (PkZoomActions) - (void)larger:(id)from; - (void)smaller:(id)from; - (void)usual:(id)from; @end      /* the view has them, if the game has zoom */
static void item(NSMenu *m, NSString *title, SEL s, NSString *k, NSEventModifierFlags f) {
  NSMenuItem *i = [m addItemWithTitle:title action:s keyEquivalent:k]; if (f) i.keyEquivalentModifierMask = f;
}
void (*pk_more_menu)(void *app_menu);
void pk_menu_bar(void) {
  has_window = 1;
  NSString *name = [NSString stringWithUTF8String:pk_game.name];
  NSMenu *bar = [NSMenu new], *app = [NSMenu new], *show = [[NSMenu alloc] initWithTitle:pk_say("View", "Présentation", "Visualizar")];
  item(app, [NSString stringWithFormat:pk_say("About %@", "À propos de %@", "Sobre o %@"), name], @selector(orderFrontStandardAboutPanel:), @"", 0);
  pk_app_menu((__bridge void *)app);
  if (pk_more_menu) pk_more_menu((__bridge void *)app);
  [app addItem:NSMenuItem.separatorItem];
  item(app, [NSString stringWithFormat:pk_say("Hide %@", "Masquer %@", "Ocultar %@"), name], @selector(hide:), @"h", 0);
  item(app, pk_say("Hide Others", "Masquer les autres", "Ocultar Outros"), @selector(hideOtherApplications:), @"h", NSEventModifierFlagCommand | NSEventModifierFlagOption);
  [app addItem:NSMenuItem.separatorItem];
  item(app, [NSString stringWithFormat:pk_say("Quit %@", "Quitter %@", "Encerrar %@"), name], @selector(terminate:), @"q", 0);
  item(show, pk_say("Enter Full Screen", "Activer le mode plein écran", "Entrar em Tela Cheia"), @selector(toggleFullScreen:), @"f", NSEventModifierFlagCommand | NSEventModifierFlagControl);
  if (pk_game.zoom) {
    [show addItem:NSMenuItem.separatorItem];
    item(show, pk_say("Zoom In", "Agrandir", "Ampliar"), @selector(larger:), @"+", 0); item(show, pk_say("Zoom Out", "Réduire", "Reduzir"), @selector(smaller:), @"-", 0);
    item(show, pk_say("Usual Size", "Taille habituelle", "Tamanho Normal"), @selector(usual:), @"0", 0);
    item(show, @"+", @selector(larger:), @"=", 0); show.itemArray.lastObject.hidden = YES; show.itemArray.lastObject.allowsKeyEquivalentWhenHidden = YES;       /* + without Shift */
  }
  NSMenuItem *one = [NSMenuItem new], *two = [NSMenuItem new]; one.submenu = app; two.submenu = show;
  NSMenu *edit = [[NSMenu alloc] initWithTitle:pk_say("Edit", "Édition", "Editar")]; NSMenuItem *three = [NSMenuItem new]; three.submenu = edit;       /* without it Cmd-V does nothing in a text field */
  item(edit, pk_say("Cut", "Couper", "Recortar"), @selector(cut:), @"x", 0); item(edit, pk_say("Copy", "Copier", "Copiar"), @selector(copy:), @"c", 0);
  item(edit, pk_say("Paste", "Coller", "Colar"), @selector(paste:), @"v", 0); item(edit, pk_say("Select All", "Tout sélectionner", "Selecionar Tudo"), @selector(selectAll:), @"a", 0);
  [bar addItem:one]; [bar addItem:three]; [bar addItem:two]; NSApp.mainMenu = bar;
}

/* The message when the game stops. Comes back only if there is no window. */
int pk_stop_window(const char *folder, const char *file) {
  if (!has_window) return 0;
  NSString *path = [NSString stringWithFormat:@"%s/%s", folder, file], *text = [NSString stringWithUTF8String:pk_stop_text()];
  void (^tell)(void) = ^{
    NSWindow *win = NSApp.mainWindow; if (win.styleMask & NSWindowStyleMaskFullScreen) [win toggleFullScreen:nil];
    NSAlert *a = [NSAlert new]; a.alertStyle = NSAlertStyleCritical;
    a.messageText = [NSString stringWithFormat:pk_say("%s had to stop", "%s a dû s’arrêter", "O %s precisou parar"), pk_game.name];
    a.informativeText = [NSString stringWithFormat:@"%@\n\n%@", text, pk_say("A report was saved in the Logs folder of your Library.", "Un rapport a été enregistré dans le dossier Logs de votre Bibliothèque.", "Um relatório foi salvo na pasta Logs da sua Biblioteca.")];
    [a addButtonWithTitle:pk_say("Quit", "Quitter", "Encerrar")]; [a addButtonWithTitle:pk_say("Show Report", "Afficher le rapport", "Mostrar Relatório")];
    [NSApp activateIgnoringOtherApps:YES];
    if ([a runModal] == NSAlertSecondButtonReturn) [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:path]]];
    _exit(3);
  };
  if (NSThread.isMainThread) tell(); else dispatch_async(dispatch_get_main_queue(), tell);
  return 1;
}
