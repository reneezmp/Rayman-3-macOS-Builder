/* Dropbox sync of the saves folder. The rules, in short: a change on one side goes to the other; a saved game changed on both sides is
   kept twice; of other files the later one wins; nothing is erased here, it moves to "Save backups"; and files are only installed, renamed or
   removed here in pk_sync_start, because the game is not running yet. One more file may be kept by putting both sides together
   (pk_sync_extra). The first start in a folder of the older app takes over its sync.ini and sync.state, and leaves both as they are. */
#import <AppKit/AppKit.h>
#import <Security/Security.h>
#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include "game.h"
#include "mac.h"
#include "sync.h"
#include "win.h"

#define MAX_BYTES (50u * 1024 * 1024)
/* The older app uses "sync.state" for its own, so the kit writes another name and reads "sync.state" only until this one exists */
#define STATE_FILE @"sync.kitstate"

typedef enum { StatusNone, StatusWorking, StatusNotConnected, StatusSynced, StatusOffline, StatusNewer, StatusDifferent, StatusExpired, StatusError } Status;
typedef enum { DoneOK, DoneConflict, DoneFile, DoneNetwork, DoneFull, DoneAuth } Done;     /* worse comes later */

static int test_mode, test_invalid;
static NSString *server, *test_token;
static NSString *access_token, *refresh_token;
static NSDate *access_expiry;
static int keychain_refused, missing_scope, key_missing;
static dispatch_queue_t queue;
static NSURLSession *session;
static pthread_mutex_t cycle_mutex = PTHREAD_MUTEX_INITIALIZER, status_mutex = PTHREAD_MUTEX_INITIALIZER, retry_mutex = PTHREAD_MUTEX_INITIALIZER;
static Status status_kind;
static NSString *status_detail;
static NSDate *last_ok;
static _Atomic int skip, off, quitting;          /* "Play without waiting"; disconnected while a cycle runs; the game is leaving */
static _Atomic double start_limit, finish_limit; /* no request may outlive these; 0 = none */
static _Atomic unsigned long changes;
static double retry_delay = 2;
static int retry_waiting;
static unsigned long retry_number;
static int start_missed;                         /* this start did not reach Dropbox */
/* what this start did, for its window */
static NSMutableArray<NSString *> *got, *sent, *kept, *gone;
/* the extra file (pk_sync_extra), and what Dropbox had of it when last seen */
static NSString *extra_name, *extra_rev;
static NSData *(*extra_merge)(NSData *, int *, int *, int *);
static NSData *extra_seen;
static _Atomic unsigned long extra_changes;

/* ~/Library/Logs/<game> sync.log: what was asked, the answer's number and the time it took. Never a token, code or key. */
static void note(NSString *fmt, ...) NS_FORMAT_FUNCTION(1, 2);
static void note(NSString *fmt, ...) {
  static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
  va_list ap; va_start(ap, fmt); NSString *t = [[NSString alloc] initWithFormat:fmt arguments:ap]; va_end(ap);
  const char *home = getenv("HOME"); if (!home || !*home) return;
  char path[1200]; snprintf(path, sizeof path, "%s/Library", home); mkdir(path, 0700);
  snprintf(path, sizeof path, "%s/Library/Logs", home); mkdir(path, 0755);
  snprintf(path, sizeof path, "%s/Library/Logs/%s sync.log", home, pk_game.name);
  pthread_mutex_lock(&m);
  struct stat st; FILE *f = fopen(path, !stat(path, &st) && st.st_size > 200000 ? "w" : "a");
  if (f) { time_t n = time(NULL); struct tm tm; localtime_r(&n, &tm); char d[32]; strftime(d, sizeof d, "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "%s  %s\n", d, t.UTF8String); fclose(f); }
  pthread_mutex_unlock(&m);
}
static NSString *game_name(void) { return [NSString stringWithUTF8String:pk_game.name]; }
static int enabled(void) { return pk_game.save_dir && (pk_app_mode || getenv("PK_SYNC_SERVER")); }
static double now(void) { return CFAbsoluteTimeGetCurrent(); }

/* ---------- settings, state, folders ---------- */
static NSString *owner_path(NSString *name) { return [[NSString stringWithUTF8String:pk_owner_dir] stringByAppendingPathComponent:name]; }
static NSString *save_root(void) { return owner_path([[NSString stringWithUTF8String:pk_game.save_dir] stringByReplacingOccurrencesOfString:@"\\" withString:@"/"]); }
static NSMutableDictionary *json_load(NSString *name) {
  NSData *d = [NSData dataWithContentsOfFile:owner_path(name)];
  id j = d ? [NSJSONSerialization JSONObjectWithData:d options:NSJSONReadingMutableContainers error:NULL] : nil;
  return [j isKindOfClass:[NSDictionary class]] ? j : [NSMutableDictionary dictionary];
}
static void json_save(NSString *name, NSDictionary *j) {
  NSData *d = [NSJSONSerialization dataWithJSONObject:j options:NSJSONWritingPrettyPrinted error:NULL];
  mkdir(pk_owner_dir, 0755);
  if (!d || ![d writeToFile:owner_path(name) atomically:YES]) note(@"%@ could not be written", name);
}
static NSString *setting(NSString *k) { id v = json_load(@"sync.settings")[k]; return [v isKindOfClass:[NSString class]] ? v : @""; }
static void set_setting(NSString *k, id v) { NSMutableDictionary *s = json_load(@"sync.settings"); s[k] = v; json_save(@"sync.settings", s); }
static void state_save(NSDictionary *files) { json_save(STATE_FILE, @{@"version": @1, @"files": files}); }
static NSString *key_of(NSString *rel);
static NSMutableDictionary *state_load(void) {
  int first = access(owner_path(STATE_FILE).fileSystemRepresentation, F_OK) != 0;
  id f = json_load(first ? @"sync.state" : STATE_FILE)[@"files"];
  if (![f isKindOfClass:[NSDictionary class]]) return [NSMutableDictionary dictionary];
  if (!first) return f;
  /* Taken over once, from an earlier kit or from the older app. The older app names files as they are written, the kit folds case. */
  NSMutableDictionary *out = [NSMutableDictionary dictionary];
  for (NSString *name in f) {
    NSDictionary *e = f[name];
    if ([e isKindOfClass:[NSDictionary class]] && [e[@"hash"] isKindOfClass:[NSString class]] && [e[@"rev"] isKindOfClass:[NSString class]])
      out[key_of(name)] = @{@"hash": e[@"hash"], @"rev": e[@"rev"]};
  }
  if (out.count) { note(@"sync.state taken over: %lu files", (unsigned long)out.count); state_save(out); }
  return out;
}

static int connected(void) {
  if (off || [setting(@"Disconnected") isEqualToString:@"yes"]) return 0;
  if (test_mode) return server && !test_invalid && (test_token.length || refresh_token.length);
  return refresh_token.length > 0;
}
static int key_valid(NSString *s) {
  if (s.length < 8 || s.length > 64) return 0;
  for (NSUInteger i = 0; i < s.length; i++) { unichar c = [s characterAtIndex:i]; if (c > 0x7f || !isalnum(c)) return 0; }
  return 1;
}

/* The older app kept the App key and "disconnected" in sync.ini: [Dropbox] AppKey=..., [Sync] Disconnected=0 or 1 */
static void take_older_settings(void) {
  if (!access(owner_path(@"sync.settings").fileSystemRepresentation, F_OK)) return;
  NSString *ini = [NSString stringWithContentsOfFile:owner_path(@"sync.ini") encoding:NSISOLatin1StringEncoding error:NULL];
  if (!ini) return;
  NSCharacterSet *space = NSCharacterSet.whitespaceCharacterSet;
  NSString *section = @"", *key = nil; int disconnected = 0;
  for (NSString *line in [ini componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
    NSString *l = [line stringByTrimmingCharactersInSet:space];
    if ([l hasPrefix:@"["] && [l hasSuffix:@"]"]) { section = [l substringWithRange:NSMakeRange(1, l.length - 2)].lowercaseString; continue; }
    NSRange eq = [l rangeOfString:@"="]; if (eq.location == NSNotFound) continue;
    NSString *n = [[l substringToIndex:eq.location] stringByTrimmingCharactersInSet:space].lowercaseString;
    NSString *v = [[l substringFromIndex:eq.location + 1] stringByTrimmingCharactersInSet:space];
    if ([section isEqualToString:@"dropbox"] && [n isEqualToString:@"appkey"] && key_valid(v)) key = v;
    if ([section isEqualToString:@"sync"] && [n isEqualToString:@"disconnected"]) disconnected = v.intValue != 0;
  }
  NSMutableDictionary *s = [@{@"Disconnected": disconnected ? @"yes" : @"no"} mutableCopy];
  if (key) s[@"AppKey"] = s[@"TakenOver"] = key;
  note(@"settings taken over from sync.ini");
  json_save(@"sync.settings", s);
}

static void config_init(void) {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    queue = dispatch_queue_create("portkit.sync", DISPATCH_QUEUE_SERIAL);
    NSURLSessionConfiguration *c = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    c.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    c.timeoutIntervalForRequest = 120; c.timeoutIntervalForResource = 300; c.HTTPShouldSetCookies = NO;
    session = [NSURLSession sessionWithConfiguration:c];
    const char *sv = getenv("PK_SYNC_SERVER"), *tk = getenv("PK_SYNC_TOKEN");
    if (sv) {           /* tests: only a server on this Mac, and never the Keychain */
      test_mode = 1;
      NSURLComponents *u = [NSURLComponents componentsWithString:[NSString stringWithUTF8String:sv]];
      if ([u.scheme isEqualToString:@"http"] && [u.host isEqualToString:@"127.0.0.1"] && u.port) server = [NSString stringWithFormat:@"http://127.0.0.1:%d", u.port.intValue];
      else test_invalid = 1;
      if (tk && *tk) test_token = [NSString stringWithUTF8String:tk];
    }
    take_older_settings();
  });
}

/* ---------- Keychain: "token" or "token<newline>App key", so the connection survives the loss of the game's folder ---------- */
static NSDictionary *kc_query(NSDictionary *more) {
  NSMutableDictionary *q = [@{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: [game_name() stringByAppendingString:@" Dropbox Sync"], (__bridge id)kSecAttrAccount: @"refresh_token"} mutableCopy];
  [q addEntriesFromDictionary:more]; return q;
}
static void take_stored(NSString *v) {
  NSArray<NSString *> *p = [v componentsSeparatedByString:@"\n"];
  refresh_token = p.count ? p[0] : nil;
  if (!setting(@"AppKey").length && p.count > 1 && key_valid(p[1])) { note(@"App key put back into sync.settings"); set_setting(@"AppKey", p[1]); }
}
static void load_token(void) {
  if (test_mode) { const char *t = getenv("PK_SYNC_TEST_REFRESH"); if (t && *t) take_stored([NSString stringWithUTF8String:t]); return; }
  if (keychain_refused || refresh_token.length) return;
  CFTypeRef r = NULL;
  OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)kc_query(@{(__bridge id)kSecReturnData: @YES, (__bridge id)kSecMatchLimit: (__bridge id)kSecMatchLimitOne}), &r);
  if (st == errSecSuccess && r) { take_stored([[NSString alloc] initWithData:(__bridge_transfer NSData *)r encoding:NSUTF8StringEncoding]); return; }
  if (r) CFRelease(r);
  note(@"Keychain: %d", (int)st);
  if (st != errSecItemNotFound) keychain_refused = 1;
}
static OSStatus kc_store(NSString *v) {
  NSData *d = [v dataUsingEncoding:NSUTF8StringEncoding];
  OSStatus st = SecItemAdd((__bridge CFDictionaryRef)kc_query(@{(__bridge id)kSecValueData: d, (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleAfterFirstUnlock}), NULL);
  if (st == errSecDuplicateItem) st = SecItemUpdate((__bridge CFDictionaryRef)kc_query(@{}), (__bridge CFDictionaryRef)@{(__bridge id)kSecValueData: d});
  return st;
}

/* ---------- status ---------- */
static Status status_now(void) { pthread_mutex_lock(&status_mutex); Status k = status_kind; pthread_mutex_unlock(&status_mutex); return k; }
static NSString *status_text(void) {
  pthread_mutex_lock(&status_mutex); Status k = status_kind; NSString *detail = status_detail; NSDate *ok = last_ok; pthread_mutex_unlock(&status_mutex);
  switch (k) {
    case StatusWorking: return pk_say("Syncing…", "Synchronisation…", "Sincronizando…");
    case StatusOffline: return pk_say("Offline. The saves stay on this Mac for now.", "Hors ligne. Les sauvegardes restent sur ce Mac pour l’instant.", "Sem conexão. Por enquanto os jogos salvos ficam neste Mac.");
    case StatusNewer: if (start_missed) return pk_say("Dropbox has newer saves, but it answered too late when the game started. Quit and open the game again to get them.",
        "Dropbox a des sauvegardes plus récentes, mais a répondu trop tard au démarrage. Quittez puis rouvrez le jeu pour les recevoir.",
        "O Dropbox tem jogos salvos mais novos, mas respondeu tarde demais na abertura. Encerre e abra o jogo de novo para recebê-los.");
      return pk_say("Dropbox has newer saves. They arrive at the next start.", "Dropbox a des sauvegardes plus récentes. Elles arriveront au prochain démarrage.", "O Dropbox tem jogos salvos mais novos. Eles chegam na próxima abertura.");
    case StatusDifferent: return pk_say("A save is different in Dropbox. It is sorted out at the next start.", "Une sauvegarde est différente dans Dropbox. Ce sera réglé au prochain démarrage.",
        "Um jogo salvo está diferente no Dropbox. Isso será resolvido na próxima abertura.");
    case StatusExpired:
      if (key_missing) return pk_say("This Mac no longer has the Dropbox App key. Choose Disconnect, then connect again.", "Ce Mac n’a plus la clé de l’app Dropbox. Choisissez Déconnecter, puis reconnectez-vous.",
        "Este Mac não tem mais a chave do app do Dropbox. Escolha Desconectar e conecte de novo.");
      if (missing_scope) return pk_say("The Dropbox app lacks a permission. On its Permissions tab tick files.metadata.read, files.content.read and files.content.write, press Submit, then disconnect here and connect again.",
        "Il manque une autorisation à l’app Dropbox. Dans l’onglet Permissions, cochez files.metadata.read, files.content.read et files.content.write, cliquez sur Submit, puis déconnectez-vous ici et reconnectez-vous.",
        "Falta uma permissão no app do Dropbox. Na aba Permissions, marque files.metadata.read, files.content.read e files.content.write, clique em Submit, depois desconecte aqui e conecte de novo.");
      return pk_say("The Dropbox session has expired. Choose Disconnect, then connect again.", "La session Dropbox a expiré. Choisissez Déconnecter, puis reconnectez-vous.", "A sessão do Dropbox expirou. Escolha Desconectar e conecte de novo.");
    case StatusError: return detail ?: pk_say("Dropbox error.", "Erreur de Dropbox.", "Erro do Dropbox.");
    case StatusSynced: {
      if (!ok) return pk_say("Up to date", "À jour", "Tudo em dia");
      NSDateFormatter *f = [NSDateFormatter new]; f.dateFormat = @"HH:mm";
      return [NSString stringWithFormat:pk_say("Synced at %@", "Synchronisé à %@", "Sincronizado às %@"), [f stringFromDate:ok]];
    }
    default: return pk_say("Not connected", "Non connecté", "Não conectado");
  }
}
static void window_refresh(void);
static void set_status(Status kind, NSString *detail) {
  pthread_mutex_lock(&status_mutex);
  int changed = status_kind != kind; status_kind = kind; status_detail = detail; if (kind == StatusSynced) last_ok = [NSDate date];
  pthread_mutex_unlock(&status_mutex);
  NSString *t = status_text();
  if (changed) note(@"status: %@", t);
  const char *p = getenv("PK_SYNC_TEST_STATUS");
  if (p && test_mode) [[t stringByAppendingString:@"\n"] writeToFile:[NSString stringWithUTF8String:p] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
  dispatch_async(dispatch_get_main_queue(), ^{ window_refresh(); });
}

/* ---------- HTTP, one request at a time, so that a cycle can be simple ---------- */
@interface PkAnswer : NSObject
@property(assign) NSInteger status;
@property(strong) NSData *data;
@property(strong) NSDictionary *headers;
@property(assign) BOOL failed;
@end
@implementation PkAnswer
@end

static double remaining(double cap) {
  if (skip || off) return 0;
  double a = start_limit, b = finish_limit, t = now();
  if (a > 0) cap = MIN(cap, a - t);
  if (b > 0) cap = MIN(cap, b - t);
  return cap < 0.15 ? 0 : cap;
}
static PkAnswer *http(NSMutableURLRequest *req, double cap) {
  PkAnswer *out = [PkAnswer new]; out.failed = YES;
  double timeout = remaining(cap); if (timeout <= 0) return out;
  req.timeoutInterval = timeout;
  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  __block NSInteger code = 0; __block NSData *data = nil; __block NSDictionary *headers = nil; __block NSError *err = nil;
  NSURLSessionDataTask *task = [session dataTaskWithRequest:req completionHandler:^(NSData *d, NSURLResponse *resp, NSError *e) {
    data = d; err = e;
    if ([resp isKindOfClass:[NSHTTPURLResponse class]]) { code = [(NSHTTPURLResponse *)resp statusCode]; headers = [(NSHTTPURLResponse *)resp allHeaderFields]; }
    dispatch_semaphore_signal(sem);
  }];
  [task resume];
  double t0 = now(); NSString *what = req.URL.lastPathComponent; long w;
  do w = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 20));
  while (w && remaining(cap) > 0 && now() - t0 < timeout + 0.05);
  if (w) { [task cancel]; note(@"%@: %@ after %.1f s", what, skip ? @"skipped" : @"no answer", now() - t0); return out; }
  out.status = code; out.data = data; out.headers = headers; out.failed = err != nil;
  note(@"%@: %ld, %.1f s, %lu bytes%@", what, (long)code, now() - t0, (unsigned long)data.length,
    err ? [NSString stringWithFormat:@", error %@ %ld", err.domain, (long)err.code] : @"");
  return out;
}
static NSString *header(PkAnswer *r, NSString *name) {
  for (NSString *k in r.headers) if ([k caseInsensitiveCompare:name] == NSOrderedSame) return r.headers[k];
  return nil;
}
static NSDictionary *as_dictionary(NSData *d) {
  id j = d.length ? [NSJSONSerialization JSONObjectWithData:d options:0 error:NULL] : nil;
  return [j isKindOfClass:[NSDictionary class]] ? j : nil;
}
static NSString *text(id v) { return [v isKindOfClass:[NSString class]] ? v : nil; }
static NSString *dropbox_error(PkAnswer *r) {
  NSDictionary *j = as_dictionary(r.data);
  return text(j[@"error_summary"]) ?: text(j[@"error"]) ?: [NSString stringWithFormat:@"HTTP %ld", (long)r.status];
}
static PkAnswer *token_request(NSDictionary<NSString *, NSString *> *params) {
  NSURLComponents *c = [NSURLComponents new];
  NSMutableArray *q = [NSMutableArray array];
  for (NSString *k in params) [q addObject:[NSURLQueryItem queryItemWithName:k value:params[k]]];
  c.queryItems = q;
  NSString *url = test_mode ? [server ?: @"" stringByAppendingString:@"/oauth2/token"] : @"https://api.dropboxapi.com/oauth2/token";
  NSMutableURLRequest *m = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:url]];
  m.HTTPMethod = @"POST"; m.HTTPBody = [c.percentEncodedQuery dataUsingEncoding:NSUTF8StringEncoding];
  [m setValue:@"application/x-www-form-urlencoded" forHTTPHeaderField:@"Content-Type"];
  return http(m, 60);
}
static void take_access(NSDictionary *j) {
  access_token = text(j[@"access_token"]);
  NSNumber *ex = j[@"expires_in"]; access_expiry = [NSDate dateWithTimeIntervalSinceNow:(ex ? ex.doubleValue : 14400) - 60];
}
/* The token for the next request, refreshed if need be. nil: the status says why. */
static NSString *bearer(Done *why) {
  if (test_mode && !refresh_token.length) return test_token;
  if (access_token.length && access_expiry.timeIntervalSinceNow > 30) return access_token;
  NSString *key = setting(@"AppKey");
  if (!refresh_token.length || !key_valid(key)) { key_missing = 1; *why = DoneAuth; return nil; }
  PkAnswer *r = token_request(@{@"grant_type": @"refresh_token", @"refresh_token": refresh_token, @"client_id": key});
  NSDictionary *j = as_dictionary(r.data);
  if (r.status != 200 || !text(j[@"access_token"])) {
    note(@"token refused: %ld %@", (long)r.status, text(j[@"error"]) ?: @"");
    *why = r.status == 400 || r.status == 401 ? DoneAuth : DoneNetwork; return nil;
  }
  take_access(j); return access_token;
}
/* One Dropbox call. nil and *why when there is no answer to look at. */
static PkAnswer *api(NSString *path, int content, NSDictionary *arg, NSData *upload, Done *why) {
  *why = DoneNetwork;
  NSString *base = test_mode ? server : content ? @"https://content.dropboxapi.com" : @"https://api.dropboxapi.com";
  if (!base) return nil;
  for (int attempt = 0, busy = 0; attempt < 2; attempt++) {
    NSString *tok = bearer(why); if (!tok) return nil;
    NSMutableURLRequest *m = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:[base stringByAppendingString:path]]];
    m.HTTPMethod = @"POST";
    [m setValue:[@"Bearer " stringByAppendingString:tok] forHTTPHeaderField:@"Authorization"];
    NSData *json = [NSJSONSerialization dataWithJSONObject:arg options:0 error:NULL];
    if (content) {          /* a header must be ASCII: a player's file name may not be */
      NSString *j = [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding]; NSMutableString *o = [NSMutableString string];
      for (NSUInteger i = 0; i < j.length; i++) { unichar c = [j characterAtIndex:i]; if (c < 0x7f) [o appendFormat:@"%C", c]; else [o appendFormat:@"\\u%04x", c]; }
      [m setValue:o forHTTPHeaderField:@"Dropbox-API-Arg"];
      [m setValue:@"application/octet-stream" forHTTPHeaderField:@"Content-Type"];
      m.HTTPBody = upload;
    } else { [m setValue:@"application/json" forHTTPHeaderField:@"Content-Type"]; m.HTTPBody = json; }
    PkAnswer *r = http(m, content ? 120 : 60);
    if (r.failed) return nil;
    if (r.status == 401) {
      if (!attempt && refresh_token.length) { access_token = nil; continue; }
      missing_scope = [dropbox_error(r) containsString:@"missing_scope"]; *why = DoneAuth; return nil;
    }
    /* Dropbox asks for a short pause when many files are written in a row */
    if ((r.status == 429 || (r.status == 409 && [dropbox_error(r) containsString:@"too_many_write"])) && busy < 3) {
      double pause = MIN(MAX(header(r, @"Retry-After").doubleValue, 1), 5);
      if (remaining(60) > pause + 1) { usleep((useconds_t)(pause * 1e6)); busy++; attempt--; continue; }
    }
    if (r.status == 429 || r.status >= 500) return nil;
    return r;
  }
  return nil;
}

/* ---------- names and hashes ---------- */
static NSString *hex(const unsigned char *p, size_t n) {
  NSMutableString *s = [NSMutableString string]; for (size_t i = 0; i < n; i++) [s appendFormat:@"%02x", p[i]]; return s;
}
static NSString *content_hash(NSData *d) {          /* Dropbox's: SHA-256 of the SHA-256 of each 4 MB */
  CC_SHA256_CTX all; CC_SHA256_Init(&all); unsigned char h[CC_SHA256_DIGEST_LENGTH];
  for (NSUInteger i = 0; i < d.length; i += 4 << 20) {
    CC_SHA256((const char *)d.bytes + i, (CC_LONG)MIN((NSUInteger)(4 << 20), d.length - i), h); CC_SHA256_Update(&all, h, sizeof h);
  }
  CC_SHA256_Final(h, &all); return hex(h, sizeof h);
}
/* macOS and Dropbox do not tell case apart, and one accented letter can be written in two ways */
static NSString *key_of(NSString *rel) { return rel.precomposedStringWithCanonicalMapping.lowercaseString.precomposedStringWithCanonicalMapping; }
static int ignored_name(NSString *n) { NSString *l = n.lowercaseString; return [n hasPrefix:@"."] || [l hasSuffix:@".part"] || [l hasSuffix:@".tmp"]; }
static int good_path(NSArray<NSString *> *parts) {
  if (!parts.count) return 0;
  for (NSString *p in parts) if (!p.length || [p hasPrefix:@"."] || [p lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 200) return 0;
  return !ignored_name(parts.lastObject);
}
/* Saves directly in the folder. Without a folder of its own the other folders there belong to other games, so it is always so then. */
static int flat(void) { return pk_game.save_flat || (pk_game.cloud && !*pk_game.cloud); }
static int is_save(NSString *rel) { return pk_game.save_ext && ![rel.pathExtension caseInsensitiveCompare:[NSString stringWithUTF8String:pk_game.save_ext]]; }
/* The extra file is not a saved game */
static int is_extra(NSString *rel) { return extra_name && [key_of(rel) isEqualToString:key_of(extra_name)]; }
/* Dropbox forbids some characters: the game's folder there is named without them */
static NSString *dropbox_root(void) {
  if (pk_game.cloud) return [NSString stringWithUTF8String:pk_game.cloud];      /* "" = the root of the app folder */
  return [@"/" stringByAppendingString:[[game_name() componentsSeparatedByCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"\\/:*?\"<>|"]] componentsJoinedByString:@"-"]];
}
static NSString *iso(double unix_time) {
  NSDateFormatter *f = [NSDateFormatter new]; f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  f.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'"; f.timeZone = [NSTimeZone timeZoneForSecondsFromGMT:0];
  return [f stringFromDate:[NSDate dateWithTimeIntervalSince1970:floor(unix_time)]];
}
static double from_iso(NSString *s) { NSDate *d = s ? [[NSISO8601DateFormatter new] dateFromString:s] : nil; return d ? d.timeIntervalSince1970 : 0; }

/* ---------- the two sides ---------- */
/* `blocked` holds what is there but not synced (empty, too large, a link, unreadable): it must not count as deleted. A key ending in "/" covers a folder. */
static int is_blocked(NSSet *blocked, NSString *key) {
  if ([blocked containsObject:key]) return 1;
  for (NSString *b in blocked) if ([b hasSuffix:@"/"] && [key hasPrefix:b]) return 1;
  return 0;
}
static int scan_dir(NSString *rel, NSMutableDictionary *files, NSMutableSet *blocked) {
  NSString *dir = rel.length ? [save_root() stringByAppendingPathComponent:rel] : save_root();
  DIR *d = opendir(dir.fileSystemRepresentation);
  if (!d) return !rel.length && errno == ENOENT;
  int ok = 1; struct dirent *e;
  while (ok && (errno = 0, e = readdir(d))) { @autoreleasepool {
    NSString *name = [NSString stringWithUTF8String:e->d_name];
    if (!name || [name hasPrefix:@"."]) continue;
    NSString *r = rel.length ? [rel stringByAppendingPathComponent:name] : name, *k = key_of(r);
    NSString *path = [save_root() stringByAppendingPathComponent:r];
    struct stat st; if (lstat(path.fileSystemRepresentation, &st)) { if (errno != ENOENT) ok = 0; continue; }
    if (flat() && !is_save(name)) continue;
    if (S_ISDIR(st.st_mode) && !flat()) { ok = scan_dir(r, files, blocked); continue; }
    if (ignored_name(name) || is_extra(r)) continue;
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > MAX_BYTES || !good_path(r.pathComponents)) {
      [blocked addObject:k]; [blocked addObject:[k stringByAppendingString:@"/"]]; continue;
    }
    NSData *data = [NSData dataWithContentsOfFile:path];
    if (!data.length) { [blocked addObject:k]; continue; }
    files[k] = @{@"rel": r, @"data": data, @"hash": content_hash(data), @"mtime": @((double)st.st_mtimespec.tv_sec)};
  } }
  if (errno) ok = 0;
  closedir(d); return ok;
}
/* The game's files in Dropbox (all folders, or only the saves directly there), or nil: a list that was cut short must change nothing. */
static NSMutableDictionary *list_remote(NSMutableSet *blocked, Done *why) {
  NSMutableDictionary *files = [NSMutableDictionary dictionary];
  NSString *root = dropbox_root(), *prefix = [key_of(root) stringByAppendingString:@"/"];
  NSUInteger depth = [root componentsSeparatedByString:@"/"].count;
  PkAnswer *r = api(@"/2/files/list_folder", 0, @{@"path": root, @"recursive": flat() ? @NO : @YES, @"include_deleted": @NO}, nil, why);
  if (r.status == 409 && [dropbox_error(r) containsString:@"path/not_found"]) return files;
  for (;;) {
    if (!r) return nil;
    NSDictionary *j = r.status == 200 ? as_dictionary(r.data) : nil;
    NSArray *entries = j[@"entries"];
    if (![entries isKindOfClass:[NSArray class]]) { *why = DoneNetwork; return nil; }
    for (NSDictionary *e in entries) {
      if (![e isKindOfClass:[NSDictionary class]] || ![text(e[@".tag"]) isEqualToString:@"file"]) continue;
      NSString *path = text(e[@"path_display"]);
      if (!path || ![key_of(path) hasPrefix:prefix]) continue;
      NSArray *parts = [path componentsSeparatedByString:@"/"];        /* "", the game's folder if it has one, ... */
      if (parts.count <= depth) continue;
      parts = [parts subarrayWithRange:NSMakeRange(depth, parts.count - depth)];
      if (flat() && (parts.count != 1 || !is_save(parts[0]))) continue;
      if (parts.count == 1 && is_extra(parts[0])) continue;
      if (!good_path(parts)) { if (!ignored_name(parts.lastObject)) note(@"a name in Dropbox is not used: %@", path); continue; }
      NSString *rel = [parts componentsJoinedByString:@"/"], *k = key_of(rel);
      unsigned long long size = [e[@"size"] isKindOfClass:[NSNumber class]] ? [e[@"size"] unsignedLongLongValue] : 0;
      if (files[k] || !size || size > MAX_BYTES || !text(e[@"rev"]) || !text(e[@"content_hash"])) { [blocked addObject:k]; [files removeObjectForKey:k]; continue; }
      files[k] = @{@"rel": rel, @"path": path, @"rev": e[@"rev"], @"hash": e[@"content_hash"], @"size": @(size), @"mtime": @(from_iso(text(e[@"client_modified"])))};
    }
    if (![j[@"has_more"] boolValue]) return files;
    if (!text(j[@"cursor"])) { *why = DoneNetwork; return nil; }
    r = api(@"/2/files/list_folder/continue", 0, @{@"cursor": j[@"cursor"]}, nil, why);
  }
}

/* ---------- backups and local changes ---------- */
/* A place in "Save backups" for this file, in the same subfolders; only the newest 20 of each are kept. */
static NSString *backup_place(NSString *rel) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSString *dir = [owner_path(@"Save backups") stringByAppendingPathComponent:rel.stringByDeletingLastPathComponent];
  if (![fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL]) return nil;
  NSString *base = rel.lastPathComponent.stringByDeletingPathExtension, *ext = rel.pathExtension;
  NSString *dot = ext.length ? [@"." stringByAppendingString:ext] : @"";
  NSDateFormatter *f = [NSDateFormatter new]; f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"]; f.dateFormat = @"yyyy-MM-dd HH.mm.ss";
  NSString *stem = [NSString stringWithFormat:@"%@ %@", base, [f stringFromDate:[NSDate date]]];
  NSString *dst = [dir stringByAppendingPathComponent:[stem stringByAppendingString:dot]];
  for (int k = 2; [fm fileExistsAtPath:dst]; k++) dst = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"%@ (%d)%@", stem, k, dot]];
  return dst;
}
static void backup_prune(NSString *rel) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSString *dir = [owner_path(@"Save backups") stringByAppendingPathComponent:rel.stringByDeletingLastPathComponent];
  NSString *ext = rel.pathExtension;
  NSString *pattern = [NSString stringWithFormat:@"^%@ [0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}\\.[0-9]{2}\\.[0-9]{2}( \\([0-9]+\\))?%@$",
    [NSRegularExpression escapedPatternForString:rel.lastPathComponent.stringByDeletingPathExtension.precomposedStringWithCanonicalMapping],
    ext.length ? [@"\\." stringByAppendingString:[NSRegularExpression escapedPatternForString:ext]] : @""];
  NSMutableArray<NSArray *> *mine = [NSMutableArray array];
  for (NSString *n in [fm contentsOfDirectoryAtPath:dir error:NULL]) {
    if ([n.precomposedStringWithCanonicalMapping rangeOfString:pattern options:NSRegularExpressionSearch | NSCaseInsensitiveSearch].location == NSNotFound) continue;
    NSString *p = [dir stringByAppendingPathComponent:n];
    [mine addObject:@[[fm attributesOfItemAtPath:p error:NULL][NSFileModificationDate] ?: NSDate.distantPast, p]];
  }
  [mine sortUsingComparator:^NSComparisonResult(NSArray *a, NSArray *b) { return [a[0] compare:b[0]]; }];
  for (NSUInteger i = 0; i + 20 < mine.count; i++) [fm removeItemAtPath:mine[i][1] error:NULL];
}
static int backup_data(NSString *rel, NSData *d) {
  NSString *dst = backup_place(rel);
  if (!dst || ![d writeToFile:dst options:NSDataWritingAtomic error:NULL]) return 0;
  backup_prune(rel); return 1;
}
static void set_mtime(NSString *path, double t) {
  if (t <= 0) return;
  struct timeval tv[2] = {{(time_t)t, 0}, {(time_t)t, 0}}; utimes(path.fileSystemRepresentation, tv);
}
/* Where a file from Dropbox goes: folders that are here already keep their spelling (Dropbox's can have the wrong case). */
static NSString *local_spelling(NSString *rel) {
  NSString *out = @"";
  for (NSString *part in rel.pathComponents) {
    NSString *use = part.precomposedStringWithCanonicalMapping;
    for (NSString *n in [NSFileManager.defaultManager contentsOfDirectoryAtPath:[save_root() stringByAppendingPathComponent:out] error:NULL])
      if ([key_of(n) isEqualToString:key_of(part)]) { use = n; break; }
    out = out.length ? [out stringByAppendingPathComponent:use] : use;
  }
  return out;
}

/* ---------- one file ---------- */
/* Dropbox's version, checked against its size and hash. */
static Done fetch(NSDictionary *rf, NSData **data) {
  Done why;
  PkAnswer *r = api(@"/2/files/download", 1, @{@"path": rf[@"path"]}, nil, &why);
  if (!r) return why;
  if (r.status == 409) return DoneConflict;
  if (r.status != 200) return DoneFile;
  NSDictionary *md = as_dictionary([header(r, @"Dropbox-API-Result") dataUsingEncoding:NSUTF8StringEncoding]);
  if (text(md[@"rev"]) && ![md[@"rev"] isEqual:rf[@"rev"]]) return DoneConflict;
  if (r.data.length != [rf[@"size"] unsignedLongLongValue] || ![content_hash(r.data) isEqual:rf[@"hash"]] ||
      (md[@"content_hash"] && ![md[@"content_hash"] isEqual:rf[@"hash"]])) { note(@"%@: the download does not match, not installed", rf[@"rel"]); return DoneFile; }
  *data = r.data; return DoneOK;
}
/* Puts data at rel: into a temporary file, checked, the old one copied to the backups, then renamed over it. */
static Done install(NSString *rel, NSData *d, NSDictionary *rf) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSString *dst = [save_root() stringByAppendingPathComponent:rel], *dir = dst.stringByDeletingLastPathComponent;
  if (![fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL]) return DoneFile;
  NSString *tmp = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@".%@.tmp", NSUUID.UUID.UUIDString]];
  if (![d writeToFile:tmp atomically:NO] || ![content_hash([NSData dataWithContentsOfFile:tmp]) isEqual:rf[@"hash"]]) { unlink(tmp.fileSystemRepresentation); return DoneFile; }
  set_mtime(tmp, [rf[@"mtime"] doubleValue]);
  NSData *old = [NSData dataWithContentsOfFile:dst];
  if ((!old && !access(dst.fileSystemRepresentation, F_OK)) || (old.length && !backup_data(rel, old)) || rename(tmp.fileSystemRepresentation, dst.fileSystemRepresentation)) {
    unlink(tmp.fileSystemRepresentation); note(@"%@ could not be put in place", rel); return DoneFile;
  }
  note(@"%@ installed, %lu bytes", rel, (unsigned long)d.length);
  return DoneOK;
}
/* rf nil: a new file. Otherwise it replaces exactly the version that was listed. */
static Done upload(NSDictionary *lf, NSDictionary *rf, NSMutableDictionary *state, NSString *k) {
  NSString *path = rf ? rf[@"path"] : [NSString stringWithFormat:@"%@/%@", dropbox_root(), [lf[@"rel"] precomposedStringWithCanonicalMapping]];
  NSDictionary *arg = @{@"path": path, @"mode": rf ? @{@".tag": @"update", @"update": rf[@"rev"]} : @"add", @"autorename": @NO, @"strict_conflict": @YES,
    @"mute": @YES, @"content_hash": lf[@"hash"], @"client_modified": iso([lf[@"mtime"] doubleValue])};
  Done why;
  PkAnswer *r = api(@"/2/files/upload", 1, arg, lf[@"data"], &why);
  if (!r) return why;
  if (r.status == 409) {
    NSString *sum = dropbox_error(r);
    if ([sum containsString:@"insufficient_space"]) return DoneFull;
    if ([sum containsString:@"too_many_write"]) return DoneNetwork;
    note(@"%@: %@", lf[@"rel"], sum);
    return [sum containsString:@"conflict"] || [sum containsString:@"not_found"] ? DoneConflict : DoneFile;
  }
  NSDictionary *j = r.status == 200 ? as_dictionary(r.data) : nil;
  if (!text(j[@"rev"]) || (j[@"content_hash"] && ![j[@"content_hash"] isEqual:lf[@"hash"]])) return DoneFile;
  state[k] = @{@"hash": lf[@"hash"], @"rev": j[@"rev"]}; state_save(state);
  return DoneOK;
}
static Done remove_remote(NSDictionary *rf) {
  Done why;
  PkAnswer *r = api(@"/2/files/delete_v2", 0, @{@"path": rf[@"path"], @"parent_rev": rf[@"rev"]}, nil, &why);
  if (!r) return why;
  if (r.status == 200) return DoneOK;
  if (r.status != 409) return DoneFile;
  return [dropbox_error(r) containsString:@"not_found"] ? DoneOK : DoneConflict;
}

static NSString *shown(NSString *rel) { NSString *n = rel.lastPathComponent; return (is_save(rel) ? n.stringByDeletingPathExtension : n).precomposedStringWithCanonicalMapping; }
/* This Mac's name, as it can stand in a file name on any system */
static NSString *mac_name(void) {
  char h[256] = ""; const char *t = getenv("PK_SYNC_TEST_MACNAME");
  if (test_mode && t) snprintf(h, sizeof h, "%s", t); else gethostname(h, sizeof h - 1);
  char out[17]; int n = 0; size_t len = strlen(h); if (len > 6 && !strcasecmp(h + len - 6, ".local")) h[len - 6] = 0;
  for (const char *p = h; *p && n < 16; p++) if (*p >= 32 && *p < 127 && !strchr("\\/:*?\"<>|", *p)) out[n++] = *p;
  while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
  out[n] = 0; return n ? [NSString stringWithUTF8String:out] : @"Mac";
}
/* "<name> (<Mac>).<ext>", then " 2", " 3"; 40 characters at most (the game's list box holds no more), free on both sides.
   A game with short names (save_letters) gets "<name>2", "<name>3" */
static NSString *kept_name(NSString *rel, NSDictionary *local, NSDictionary *remote, NSSet *blocked) {
  NSString *dir = rel.stringByDeletingLastPathComponent, *ext = rel.pathExtension;
  NSString *base = rel.lastPathComponent.stringByDeletingPathExtension.precomposedStringWithCanonicalMapping, *mac = mac_name();
  for (int k = 1; k < 1000; k++) {
    NSString *tail = pk_game.save_letters ? [NSString stringWithFormat:@"%d.%@", k + 1, ext] : [NSString stringWithFormat:@" (%@)%@.%@", mac, k > 1 ? [NSString stringWithFormat:@" %d", k] : @"", ext];
    NSString *b = base; NSUInteger most = pk_game.save_letters ? pk_game.save_letters + 1 + ext.length : 40;
    while (b.length && b.length + tail.length > most) b = [b substringToIndex:[b rangeOfComposedCharacterSequenceAtIndex:b.length - 1].location];
    NSString *name = [b stringByAppendingString:tail], *r = dir.length ? [dir stringByAppendingPathComponent:name] : name, *key = key_of(r);
    if (!local[key] && !remote[key] && !is_blocked(blocked, key) && access([save_root() stringByAppendingPathComponent:r].fileSystemRepresentation, F_OK)) return r;
  }
  return nil;
}
/* A saved game that differs on both sides: Dropbox's keeps the name, this Mac's gets the Mac's name beside it. */
static Done keep_both(NSString *k, NSDictionary *lf, NSDictionary *rf, NSDictionary *local, NSDictionary *remote, NSSet *blocked, NSMutableDictionary *state) {
  NSData *theirs = nil; Done d = fetch(rf, &theirs); if (d != DoneOK) return d;
  NSString *other = kept_name(lf[@"rel"], local, remote, blocked); if (!other) return DoneFile;
  NSString *from = [save_root() stringByAppendingPathComponent:lf[@"rel"]], *to = [save_root() stringByAppendingPathComponent:other];
  if (renamex_np(from.fileSystemRepresentation, to.fileSystemRepresentation, RENAME_EXCL)) return DoneFile;
  d = install(lf[@"rel"], theirs, rf);
  if (d != DoneOK) { renamex_np(to.fileSystemRepresentation, from.fileSystemRepresentation, RENAME_EXCL); return d; }
  note(@"%@ differs on both sides: this Mac's is now %@", lf[@"rel"], other);
  [kept addObject:[NSString stringWithFormat:pk_say("“%@” (this Mac’s is now “%@”)", "« %@ » (celle de ce Mac s’appelle maintenant « %@ »)", "“%@” (o deste Mac agora é “%@”)"), shown(lf[@"rel"]), shown(other)]];
  state[k] = @{@"hash": rf[@"hash"], @"rev": rf[@"rev"]}; state_save(state);
  NSMutableDictionary *moved = [lf mutableCopy]; moved[@"rel"] = other;
  return upload(moved, nil, state, key_of(other));      /* if this fails, a later cycle finds a new file and sends it */
}

/* ---------- a cycle ---------- */
typedef struct { Done worst; int again, newer, different; } Result;
static void take(Result *res, Done d, NSString *rel, NSMutableArray<NSString *> *bad) {
  if (d == DoneConflict) res->again = 1;
  else if (d != DoneOK) { if (d > res->worst) res->worst = d; if (d == DoneFile) [bad addObject:shown(rel)]; }
}
/* may_install: the game is not running yet, so files here may be written, renamed and moved away. */
static void one_file(NSString *k, int may_install, NSDictionary *local, NSDictionary *remote, NSSet *blocked, NSMutableDictionary *state, Result *res, NSMutableArray *bad) {
  NSDictionary *lf = local[k], *rf = remote[k], *st = [state[k] isKindOfClass:[NSDictionary class]] ? state[k] : nil;
  if (lf && rf) {
    if ([lf[@"hash"] isEqual:rf[@"hash"]]) {
      if (![st[@"hash"] isEqual:rf[@"hash"]] || ![st[@"rev"] isEqual:rf[@"rev"]]) { state[k] = @{@"hash": lf[@"hash"], @"rev": rf[@"rev"]}; state_save(state); }
      return;
    }
    int mine = !st || ![lf[@"hash"] isEqual:st[@"hash"]], theirs = !st || ![rf[@"hash"] isEqual:st[@"hash"]];
    if (mine && !theirs) { Done d = upload(lf, rf, state, k); if (d == DoneOK) [sent addObject:shown(lf[@"rel"])]; take(res, d, lf[@"rel"], bad); return; }
    if (!may_install) { if (mine) res->different = 1; else res->newer = 1; return; }
    if (mine && is_save(lf[@"rel"])) { take(res, keep_both(k, lf, rf, local, remote, blocked, state), lf[@"rel"], bad); return; }
    if (mine && [lf[@"mtime"] doubleValue] > [rf[@"mtime"] doubleValue]) {      /* this Mac's is later: Dropbox's goes to the backups first */
      NSData *old = nil; Done d = fetch(rf, &old);
      if (d == DoneOK) d = backup_data(lf[@"rel"], old) ? upload(lf, rf, state, k) : DoneFile;
      if (d == DoneOK) [sent addObject:shown(lf[@"rel"])];
      take(res, d, lf[@"rel"], bad); return;
    }
  } else if (lf) {
    if (st && [lf[@"hash"] isEqual:st[@"hash"]]) {      /* deleted in Dropbox, unchanged here */
      if (!may_install) { res->newer = 1; return; }
      NSString *to = backup_place(lf[@"rel"]);
      if (!to || rename([save_root() stringByAppendingPathComponent:lf[@"rel"]].fileSystemRepresentation, to.fileSystemRepresentation)) { take(res, DoneFile, lf[@"rel"], bad); return; }
      set_mtime(to, floor(NSDate.date.timeIntervalSince1970)); backup_prune(lf[@"rel"]);
      note(@"%@ was deleted in Dropbox: moved to Save backups", lf[@"rel"]);
      [gone addObject:shown(lf[@"rel"])]; [state removeObjectForKey:k]; state_save(state);
      return;
    }
    Done d = upload(lf, nil, state, k); if (d == DoneOK) [sent addObject:shown(lf[@"rel"])]; take(res, d, lf[@"rel"], bad); return;
  } else if (rf) {
    if (st && [rf[@"hash"] isEqual:st[@"hash"]]) {      /* deleted here, unchanged in Dropbox */
      Done d = remove_remote(rf);
      if (d == DoneOK) { note(@"%@ was deleted here: deleted in Dropbox", rf[@"rel"]); [state removeObjectForKey:k]; state_save(state); }
      take(res, d, rf[@"rel"], bad); return;
    }
    if (!may_install) { res->newer = 1; return; }
  } else { [state removeObjectForKey:k]; state_save(state); return; }
  /* Dropbox's is the one to have here */
  NSString *rel = lf ? lf[@"rel"] : local_spelling(rf[@"rel"]);
  NSData *data = nil; Done d = fetch(rf, &data);
  if (d == DoneOK) d = install(rel, data, rf);
  if (d == DoneOK) { [got addObject:shown(rel)]; state[k] = @{@"hash": rf[@"hash"], @"rev": rf[@"rev"]}; state_save(state); }
  take(res, d, rel, bad);
}

/* ---------- the extra file ---------- */
/* Dropbox's copy, both sides put together, sent back. 1 = Dropbox's changed meanwhile: once more. */
static int extra_try(void) {
  NSString *path = [NSString stringWithFormat:@"%@/%@", dropbox_root(), extra_name]; Done why;
  if (extra_rev) {          /* seen before: downloaded again only if it changed */
    PkAnswer *r = api(@"/2/files/get_metadata", 0, @{@"path": path}, nil, &why);
    if (!r || (r.status != 200 && !(r.status == 409 && [dropbox_error(r) containsString:@"not_found"]))) return 0;
    if (r.status != 200 || ![text(as_dictionary(r.data)[@"rev"]) isEqual:extra_rev]) extra_rev = nil;
  }
  if (!extra_rev) {
    extra_seen = nil;
    PkAnswer *r = api(@"/2/files/download", 1, @{@"path": path}, nil, &why);
    if (!r) return 0;
    if (r.status == 200) {
      NSDictionary *md = as_dictionary([header(r, @"Dropbox-API-Result") dataUsingEncoding:NSUTF8StringEncoding]);
      if (!text(md[@"rev"]) || r.data.length > MAX_BYTES || ![content_hash(r.data ?: [NSData data]) isEqual:md[@"content_hash"]]) { note(@"%@: the download does not match, not used", extra_name); return 0; }
      extra_rev = md[@"rev"]; extra_seen = r.data ?: [NSData data];
    } else if (r.status != 409 || ![dropbox_error(r) containsString:@"not_found"]) return 0;
  }
  int fresh = 0, valid = 1, send = 0;
  NSData *both = extra_merge(extra_seen, &fresh, &valid, &send);
  if (!both || !send) return 0;
  if (extra_seen && !valid && !backup_data(extra_name, extra_seen)) return 0;      /* what cannot be read is kept before it is replaced */
  NSDictionary *arg = @{@"path": path, @"mode": extra_rev ? @{@".tag": @"update", @"update": extra_rev} : @"add", @"autorename": @NO, @"strict_conflict": @YES,
    @"mute": @YES, @"content_hash": content_hash(both), @"client_modified": iso(NSDate.date.timeIntervalSince1970)};
  PkAnswer *r = api(@"/2/files/upload", 1, arg, both, &why);
  if (!r) return 0;
  if (r.status == 409) {
    NSString *sum = dropbox_error(r); note(@"%@: %@", extra_name, sum);
    if (![sum containsString:@"conflict"] && ![sum containsString:@"not_found"]) return 0;
    extra_rev = nil; return 1;
  }
  NSString *rev = r.status == 200 ? text(as_dictionary(r.data)[@"rev"]) : nil;
  if (rev) { extra_rev = rev; extra_seen = both; }
  return 0;
}
/* Never touches the saves' status. after_saves: not worth a try if the saves just found no way to Dropbox. The caller holds cycle_mutex. */
static void extra_body(int after_saves) { @autoreleasepool {
  Status k = status_now();
  if (!extra_merge || !connected() || (after_saves && (k == StatusOffline || k == StatusExpired))) return;
  for (int i = 0; i < 3 && extra_try(); i++) {}
} }
static void extra_run(int after_saves) { pthread_mutex_lock(&cycle_mutex); extra_body(after_saves); pthread_mutex_unlock(&cycle_mutex); }

static void schedule_retry(void);
static void cancel_retry(void) { pthread_mutex_lock(&retry_mutex); retry_number++; retry_waiting = 0; retry_delay = 2; pthread_mutex_unlock(&retry_mutex); }
static void cycle_body(int may_install) { @autoreleasepool {
  if (!connected()) { set_status(StatusNotConnected, nil); return; }
  Result res = {0}; NSMutableArray *bad = [NSMutableArray array];
  for (int pass = 0; pass < 4; pass++) {
    res = (Result){0}; [bad removeAllObjects];
    NSMutableDictionary *state = state_load(), *local = [NSMutableDictionary dictionary]; NSMutableSet *blocked = [NSMutableSet set];
    if (!scan_dir(@"", local, blocked)) {
      set_status(StatusError, pk_say("The saves folder could not be read. Nothing was changed.", "Le dossier des sauvegardes est illisible. Rien n’a été modifié.", "Não foi possível ler a pasta dos jogos salvos. Nada foi alterado."));
      return;
    }
    /* An empty side has lost its files, nobody deleted them: forget the state at once, so that it stays so if Dropbox cannot be reached now */
    if (!local.count && !blocked.count && state.count) { note(@"the saves folder is empty: it is filled again from Dropbox"); [state removeAllObjects]; state_save(state); }
    NSMutableSet *unused = [NSMutableSet set]; Done why = DoneNetwork;
    NSDictionary *remote = list_remote(unused, &why);
    if (!remote) { res.worst = why; break; }
    if (!remote.count && !unused.count && state.count) { note(@"Dropbox's folder is empty: it is filled again from here"); [state removeAllObjects]; state_save(state); }
    [blocked unionSet:unused];
    NSMutableSet *keys = [NSMutableSet setWithArray:local.allKeys]; [keys addObjectsFromArray:remote.allKeys]; [keys addObjectsFromArray:state.allKeys];
    for (NSString *k in [keys.allObjects sortedArrayUsingSelector:@selector(compare:)]) { @autoreleasepool {
      if (is_blocked(blocked, k)) continue;
      if (skip || off || (finish_limit > 0 && remaining(1) <= 0)) { res.worst = DoneNetwork; break; }
      one_file(k, may_install, local, remote, blocked, state, &res, bad);
      if (res.worst >= DoneNetwork) break;
    } }
    if (!res.again || res.worst >= DoneNetwork) break;
  }
  if (res.worst == DoneAuth) set_status(StatusExpired, nil);
  else if (res.worst == DoneNetwork) set_status(StatusOffline, nil);
  else if (res.worst == DoneFull) set_status(StatusError, pk_say("Dropbox is full.", "Dropbox est plein.", "O Dropbox está cheio."));
  else if (res.worst == DoneFile) set_status(StatusError, [NSString stringWithFormat:pk_say("Could not sync: %@", "Non synchronisé : %@", "Não foi possível sincronizar: %@"), [bad componentsJoinedByString:@", "]]);
  else if (res.different || res.again) set_status(StatusDifferent, nil);
  else if (res.newer) set_status(StatusNewer, nil);
  else set_status(StatusSynced, nil);
  if (res.worst == DoneNetwork || res.worst == DoneFull) schedule_retry(); else cancel_retry();
} }
static void cycle(int may_install) { pthread_mutex_lock(&cycle_mutex); cycle_body(may_install); pthread_mutex_unlock(&cycle_mutex); }
static void schedule_retry(void) {
  pthread_mutex_lock(&retry_mutex);
  if (quitting || !connected() || retry_waiting) { pthread_mutex_unlock(&retry_mutex); return; }
  retry_waiting = 1;
  double delay = retry_delay; retry_delay = MIN(retry_delay * 2, 300);
  unsigned long n = ++retry_number;
  pthread_mutex_unlock(&retry_mutex);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), queue, ^{
    pthread_mutex_lock(&retry_mutex);
    int go = !quitting && n == retry_number; if (go) retry_waiting = 0;
    pthread_mutex_unlock(&retry_mutex);
    if (go && connected()) { cycle(0); extra_run(1); }
  });
}

/* ---------- the game's side ---------- */
void pk_sync_saves_changed(void) {
  if (!enabled() || quitting) return;
  config_init();
  unsigned long n = ++changes;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), queue, ^{ if (n == changes && !quitting && connected()) cycle(0); });
}
void pk_sync_extra(const char *name, NSData *(*merge)(NSData *remote, int *new_here, int *valid, int *upload)) {
  @autoreleasepool { extra_name = [NSString stringWithUTF8String:name]; extra_merge = merge; }
}
void pk_sync_extra_changed(void) {
  if (!enabled() || !extra_merge || quitting) return;
  config_init();
  unsigned long n = ++extra_changes;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), queue, ^{ if (n == extra_changes && !quitting) extra_run(0); });
}
void pk_sync_finish(void) {
  if (!enabled()) return;
  @autoreleasepool {
    config_init();
    quitting = 1;
    if (!connected()) return;
    double end = now() + 4.7; finish_limit = end;
    while (pthread_mutex_trylock(&cycle_mutex)) { if (now() >= end) return; usleep(20000); }
    cycle_body(0);
    extra_body(1);
    pthread_mutex_unlock(&cycle_mutex);
  }
}

/* Windows without an Edit menu get no copy and paste: this one does it itself */
@interface PkSyncPanel : NSWindow @end
@implementation PkSyncPanel
- (BOOL)performKeyEquivalent:(NSEvent *)e {
  if ((e.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask & ~NSEventModifierFlagCapsLock) == NSEventModifierFlagCommand) {
    NSString *k = e.charactersIgnoringModifiers.lowercaseString;
    SEL s = [k isEqualToString:@"v"] ? @selector(paste:) : [k isEqualToString:@"c"] ? @selector(copy:) : [k isEqualToString:@"x"] ? @selector(cut:) : [k isEqualToString:@"a"] ? @selector(selectAll:) : NULL;
    if (s && [NSApp sendAction:s to:nil from:self]) return YES;
    if ([k isEqualToString:@"w"]) { [self performClose:nil]; return YES; }
  }
  return [super performKeyEquivalent:e];
}
@end
static int hidden_windows(void) { const char *h = getenv("PK_HIDDEN"); return h && strcmp(h, "0"); }

/* ---------- the waiting window at the start ---------- */
@interface PkSyncWait : NSObject
@property(strong) NSWindow *panel; @property(strong) NSButton *button; @property(strong) NSTextField *label; @property(strong) NSProgressIndicator *bar;
@property(assign) BOOL finished, play;
@end
@implementation PkSyncWait
- (void)press:(id)sender { if (self.finished) self.play = YES; else skip = 1; self.button.enabled = NO; }
- (void)show {
  NSTextField *l = self.label = [NSTextField wrappingLabelWithString:pk_say("Checking your saves in Dropbox…", "Vérification de vos sauvegardes dans Dropbox…", "Verificando seus jogos salvos no Dropbox…")];
  l.alignment = NSTextAlignmentCenter; l.selectable = NO; l.preferredMaxLayoutWidth = 340; [l.widthAnchor constraintEqualToConstant:340].active = YES;
  NSProgressIndicator *p = self.bar = [NSProgressIndicator new]; p.style = NSProgressIndicatorStyleBar; p.indeterminate = YES;
  [p.widthAnchor constraintEqualToConstant:340].active = YES; [p startAnimation:nil];
  self.button = [NSButton buttonWithTitle:pk_say("Play without waiting", "Jouer sans attendre", "Jogar sem esperar") target:self action:@selector(press:)];
  NSStackView *v = [NSStackView stackViewWithViews:@[l, p, self.button]];
  v.orientation = NSUserInterfaceLayoutOrientationVertical; v.spacing = 14; v.edgeInsets = NSEdgeInsetsMake(20, 24, 20, 24);
  [v.widthAnchor constraintEqualToConstant:388].active = YES;
  self.panel = [[PkSyncPanel alloc] initWithContentRect:NSMakeRect(0, 0, 388, 130) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
  self.panel.releasedWhenClosed = NO; self.panel.title = game_name(); self.panel.contentView = v; [self.panel setContentSize:v.fittingSize];
  [self.panel center]; [self.panel makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
}
- (void)tell:(NSString *)t {
  self.finished = YES; self.label.stringValue = t; self.bar.hidden = YES;      /* a stack view closes the gap of a hidden view */
  self.button.title = pk_say("Play", "Jouer", "Jogar"); self.button.enabled = YES; self.button.keyEquivalent = @"\r";
  NSView *v = self.panel.contentView; [v layoutSubtreeIfNeeded]; [self.panel setContentSize:v.fittingSize];
}
@end
static NSString *names(NSArray<NSString *> *a) {
  if (a.count <= 5) return [a componentsJoinedByString:@", "];
  return [NSString stringWithFormat:pk_say("%@ and %lu more", "%@ et %lu autres", "%@ e mais %lu"), [[a subarrayWithRange:NSMakeRange(0, 4)] componentsJoinedByString:@", "], (unsigned long)(a.count - 4)];
}
/* What this start did, or why it did nothing. Kept-both games first, by name: that is what the player must know. */
static NSString *start_text(int skipped) {
  NSMutableArray *l = [NSMutableArray array];
  if (kept.count) [l addObject:[NSString stringWithFormat:pk_say("⚠️ Changed in two places, so both are kept: %@", "⚠️ Modifiées à deux endroits, les deux sont gardées : %@", "⚠️ Alterados em dois lugares, por isso os dois foram mantidos: %@"),
    [kept componentsJoinedByString:@", "]]];
  if (got.count) [l addObject:[NSString stringWithFormat:pk_say("✅ Received from Dropbox: %@", "✅ Reçu de Dropbox : %@", "✅ Recebido do Dropbox: %@"), names(got)]];
  if (sent.count) [l addObject:[NSString stringWithFormat:pk_say("✅ Sent to Dropbox: %@", "✅ Envoyé vers Dropbox : %@", "✅ Enviado ao Dropbox: %@"), names(sent)]];
  if (gone.count) [l addObject:[NSString stringWithFormat:pk_say("Deleted on another Mac, now in “Save backups”: %@", "Supprimées sur un autre Mac, maintenant dans « Save backups » : %@",
    "Apagados em outro Mac, agora em “Save backups”: %@"), names(gone)]];
  Status k = status_now();
  if (skipped) [l addObject:pk_say("Dropbox was not fully checked. You are playing with the saves on this Mac.", "Dropbox n’a pas été entièrement vérifié. Vous jouez avec les sauvegardes de ce Mac.",
    "O Dropbox não foi verificado por completo. Você está jogando com os jogos salvos deste Mac.")];
  else if (k == StatusOffline) [l addObject:pk_say("⚠️ Dropbox did not answer. You are playing with the saves on this Mac.", "⚠️ Dropbox n’a pas répondu. Vous jouez avec les sauvegardes de ce Mac.",
    "⚠️ O Dropbox não respondeu. Você está jogando com os jogos salvos deste Mac.")];
  else if (k != StatusSynced) [l addObject:[@"⚠️ " stringByAppendingString:status_text()]];
  else if (!l.count) [l addObject:pk_say("✅ Your saves are up to date.", "✅ Vos sauvegardes sont à jour.", "✅ Seus jogos salvos estão em dia.")];
  return [l componentsJoinedByString:@"\n"];
}
static void pump(void) { @autoreleasepool {
  NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05] inMode:NSDefaultRunLoopMode dequeue:YES];
  if (e) [NSApp sendEvent:e];
} }
/* The only moment when a save may be installed, so it is worth waiting for a slow Dropbox. Nothing runs on after this returns. */
void pk_sync_start(void) {
  if (!enabled()) return;
  @autoreleasepool {
    config_init(); load_token();
    if (test_invalid) set_status(StatusError, @"The test server must be at 127.0.0.1.");
    if (!connected()) return;
    double limit = 30, click = 0; const char *tl = getenv("PK_SYNC_TEST_START_LIMIT"), *tc = getenv("PK_SYNC_TEST_SKIP_AFTER");
    if (test_mode && tl) limit = atof(tl);
    if (test_mode && tc) click = atof(tc);
    got = [NSMutableArray array]; sent = [NSMutableArray array]; kept = [NSMutableArray array]; gone = [NSMutableArray array];
    double t0 = now(); __block _Atomic int done = 0;
    note(@"--- start"); skip = 0; start_missed = 0; start_limit = t0 + limit; set_status(StatusWorking, nil);
    dispatch_async(queue, ^{
      for (;;) {
        cycle(1);
        /* a network that is not up yet (the Mac just woke): try again for a few seconds */
        if (status_now() != StatusOffline || skip || now() - t0 > 4 || remaining(1) < 1) break;
        usleep(700000);
      }
      extra_run(1);
      done = 1;
    });
    PkSyncWait *w = hidden_windows() ? nil : [PkSyncWait new];
    if (w) { [NSApplication sharedApplication]; NSApp.activationPolicy = NSApplicationActivationPolicyRegular; [w show]; }
    while (!done) {
      if (click > 0 && now() - t0 > click) skip = 1;
      if (w) pump(); else usleep(20000);
    }
    int skipped = status_now() != StatusSynced && (skip || (status_now() == StatusOffline && now() - t0 >= limit - 0.2));
    skip = 0; start_limit = 0;
    start_missed = status_now() == StatusOffline;
    if (start_missed) { cancel_retry(); schedule_retry(); }
    NSString *said = start_text(skipped);
    note(@"told: %@", [said stringByReplacingOccurrencesOfString:@"\n" withString:@" / "]);
    const char *tt = getenv("PK_SYNC_TEST_TOLD");
    if (test_mode && tt) [said writeToFile:[NSString stringWithUTF8String:tt] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    if (w) {        /* long enough to read; "Play" or Return goes on at once */
      int calm = status_now() == StatusSynced;
      [w tell:said];
      double until = now() + (kept.count ? 8 : skipped ? 0 : !calm ? 6 : got.count || sent.count || gone.count ? 3 : 1.5);
      while (!w.play && now() < until) pump();
      [w.panel orderOut:nil];
    }
    got = sent = kept = gone = nil;
    note(@"--- the game starts after %.1f s", now() - t0);
  }
}

/* ---------- connecting ---------- */
static NSString *b64url(const void *p, size_t n) {
  NSString *s = [[NSData dataWithBytes:p length:n] base64EncodedStringWithOptions:0];
  s = [[s stringByReplacingOccurrencesOfString:@"+" withString:@"-"] stringByReplacingOccurrencesOfString:@"/" withString:@"_"];
  return [s stringByReplacingOccurrencesOfString:@"=" withString:@""];
}
static NSString *verifier;
static void open_auth_page(NSString *key) {
  unsigned char r[32], h[CC_SHA256_DIGEST_LENGTH]; arc4random_buf(r, sizeof r);
  verifier = b64url(r, sizeof r);
  CC_SHA256(verifier.UTF8String, (CC_LONG)strlen(verifier.UTF8String), h);
  NSURLComponents *u = [NSURLComponents componentsWithString:@"https://www.dropbox.com/oauth2/authorize"];
  u.queryItems = @[[NSURLQueryItem queryItemWithName:@"client_id" value:key], [NSURLQueryItem queryItemWithName:@"response_type" value:@"code"],
    [NSURLQueryItem queryItemWithName:@"code_challenge" value:b64url(h, sizeof h)], [NSURLQueryItem queryItemWithName:@"code_challenge_method" value:@"S256"],
    [NSURLQueryItem queryItemWithName:@"token_access_type" value:@"offline"]];
  if (!test_mode) { [NSWorkspace.sharedWorkspace openURL:u.URL]; return; }
  const char *p = getenv("PK_SYNC_TEST_AUTH_URL");
  if (p) [u.URL.absoluteString writeToFile:[NSString stringWithUTF8String:p] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}
/* Not on the main thread. nil, or why it did not work. */
static NSString *exchange_code(NSString *key, NSString *code) {
  off = 0; skip = 0;
  PkAnswer *r = token_request(@{@"code": code, @"grant_type": @"authorization_code", @"code_verifier": verifier ?: @"", @"client_id": key});
  NSDictionary *j = as_dictionary(r.data);
  if (r.status == 400 && [text(j[@"error"]) isEqualToString:@"invalid_client"])
    return pk_say("Dropbox did not accept the App key. Go back and check it.", "Dropbox a refusé la clé de l’app. Revenez en arrière et vérifiez-la.", "O Dropbox não aceitou a chave do app. Volte e confira a chave.");
  if (r.status == 400)
    return pk_say("The code is wrong or has expired. Open the page again and paste the new code.", "Le code est faux ou a expiré. Rouvrez la page et collez le nouveau code.", "O código está errado ou expirou. Abra a página de novo e cole o novo código.");
  if (r.status != 200 || !text(j[@"access_token"]))
    return pk_say("Could not reach Dropbox. Check the network and try again.", "Impossible de joindre Dropbox. Vérifiez le réseau et réessayez.", "Não foi possível acessar o Dropbox. Confira a rede e tente de novo.");
  NSString *ref = text(j[@"refresh_token"]);
  pthread_mutex_lock(&cycle_mutex);
  if (ref && !test_mode && kc_store([NSString stringWithFormat:@"%@\n%@", ref, key]) != errSecSuccess) {
    pthread_mutex_unlock(&cycle_mutex);
    return pk_say("The Keychain did not save the connection. This Mac is not connected.", "Le trousseau n’a pas enregistré la connexion. Ce Mac n’est pas connecté.", "As Chaves não salvaram a conexão. Este Mac não está conectado.");
  }
  take_access(j); refresh_token = ref; keychain_refused = missing_scope = key_missing = 0;
  /* What was seen with another account or app says nothing about this one */
  NSString *account = [NSString stringWithFormat:@"%@ %@", key, text(j[@"account_id"]) ?: @""];
  if (![setting(@"Account") isEqualToString:account]) {
    /* what was taken over from the older app stays, if it is connected again with the same App key */
    if (setting(@"Account").length || ![setting(@"TakenOver") isEqualToString:key]) state_save(@{});
    extra_rev = nil; set_setting(@"Account", account);
  }
  set_setting(@"Disconnected", @"no");
  pthread_mutex_unlock(&cycle_mutex);
  return nil;
}
static void sync_now(void) {
  if (!connected()) { set_status(StatusNotConnected, nil); return; }
  set_status(StatusWorking, nil);
  dispatch_async(queue, ^{ cycle(0); extra_run(1); });
}
static void disconnect(void) {
  off = 1; cancel_retry();
  if (!test_mode) SecItemDelete((__bridge CFDictionaryRef)kc_query(@{}));
  set_setting(@"Disconnected", @"yes");
  dispatch_async(queue, ^{        /* after any running cycle, which `off` cuts short */
    pthread_mutex_lock(&cycle_mutex); access_token = nil; refresh_token = nil; pthread_mutex_unlock(&cycle_mutex);
    set_status(StatusNotConnected, nil);
  });
}

/* ---------- the connect window: 1 what to make at Dropbox, 2 App key, 3 code, 4 connected ---------- */
@interface PkSyncWindow : NSObject
@property(strong) NSWindow *window;
@property(strong) NSTextField *keyField, *codeField;
@property(copy) NSString *message;
@property(assign) int screen;
- (void)build;
@end
static PkSyncWindow *sync_window;
static void window_refresh(void) { if (sync_window.screen == 4) [sync_window build]; }   /* never while the player is typing */
static NSTextField *label(NSString *t, NSFont *f) {
  NSTextField *l = [NSTextField wrappingLabelWithString:t]; l.font = f; l.preferredMaxLayoutWidth = 460;
  [l.widthAnchor constraintEqualToConstant:460].active = YES; return l;
}
static NSTextField *field(NSString *t, NSString *placeholder) {
  NSTextField *k = [NSTextField textFieldWithString:t]; k.placeholderString = placeholder; [k.widthAnchor constraintEqualToConstant:460].active = YES; return k;
}
@implementation PkSyncWindow
- (NSButton *)button:(NSString *)t action:(SEL)a { return [NSButton buttonWithTitle:t target:self action:a]; }
- (void)build {
  NSFont *title = [NSFont boldSystemFontOfSize:15], *body = [NSFont systemFontOfSize:13], *small = [NSFont systemFontOfSize:11];
  NSMutableArray<NSView *> *v = [NSMutableArray array]; NSArray<NSButton *> *b; NSButton *next = nil; NSTextField *focus = nil;
  NSString *msg = self.message;
  NSString *back = pk_say("Back", "Retour", "Voltar");
  if (self.screen == 1) {
    [v addObject:label(pk_say("Connect this Mac to Dropbox", "Connecter ce Mac à Dropbox", "Conectar este Mac ao Dropbox"), title)];
    [v addObject:label([NSString stringWithFormat:pk_say(
      "%@ talks to Dropbox itself; the Dropbox program is not needed.\n\nOn the Dropbox page, create an app and choose:\n• Scoped access\n• App folder\n• the permissions files.metadata.read, files.content.read and files.content.write\n\nPress Submit, then copy the App key from the Settings tab.\n\nAlready made one for another game like this? Use the same App key: each game has its own folder.",
      "%@ communique directement avec Dropbox ; le logiciel Dropbox n’est pas nécessaire.\n\nSur la page Dropbox, créez une app et choisissez :\n• Scoped access\n• App folder\n• les autorisations files.metadata.read, files.content.read et files.content.write\n\nCliquez sur Submit, puis copiez la clé (App key) dans l’onglet Settings.\n\nVous en avez déjà créé une pour un autre jeu de ce genre ? Reprenez la même clé : chaque jeu a son propre dossier.",
      "O %@ fala direto com o Dropbox; o programa do Dropbox não é necessário.\n\nNa página do Dropbox, crie um app e escolha:\n• Scoped access\n• App folder\n• as permissões files.metadata.read, files.content.read e files.content.write\n\nClique em Submit e copie a chave (App key) na aba Settings.\n\nJá criou um para outro jogo como este? Use a mesma chave: cada jogo tem a sua própria pasta."), game_name()], body)];
    next = [self button:pk_say("I have an App key", "J’ai déjà une clé", "Já tenho uma chave") action:@selector(haveKey:)];
    b = @[[self button:pk_say("Open the Dropbox page", "Ouvrir la page Dropbox", "Abrir a página do Dropbox") action:@selector(openDevelopers:)], next];
  } else if (self.screen == 2) {
    [v addObject:label(pk_say("Dropbox App key", "Clé de l’app Dropbox", "Chave do app do Dropbox"), title)];
    [v addObject:label(pk_say("Paste the App key of your Dropbox app. The App secret is not needed.", "Collez la clé (App key) de votre app Dropbox. L’App secret n’est pas nécessaire.",
      "Cole a chave (App key) do seu app do Dropbox. O App secret não é necessário."), body)];
    focus = self.keyField = field(self.keyField.stringValue.length ? self.keyField.stringValue : setting(@"AppKey"), @"App key");
    [v addObject:focus];
    if (keychain_refused && !msg.length) msg = pk_say("The Keychain did not give back the connection. Connect again.", "Le trousseau n’a pas rendu la connexion. Reconnectez-vous.", "As Chaves não devolveram a conexão. Conecte de novo.");
    next = [self button:pk_say("Connect", "Connecter", "Conectar") action:@selector(connectPressed:)];
    b = @[[self button:back action:@selector(back:)], next];
  } else if (self.screen == 3) {
    [v addObject:label(pk_say("Dropbox code", "Code Dropbox", "Código do Dropbox"), title)];
    [v addObject:label(pk_say("A Dropbox page has opened in your browser. Allow the app, copy the code it shows and paste it here.", "Une page Dropbox s’est ouverte dans votre navigateur. Autorisez l’app, copiez le code affiché et collez-le ici.",
      "Uma página do Dropbox foi aberta no seu navegador. Autorize o app, copie o código mostrado e cole aqui."), body)];
    focus = self.codeField = field(@"", pk_say("Code", "Code", "Código"));
    [v addObject:focus];
    next = [self button:pk_say("Finish", "Terminer", "Concluir") action:@selector(finishPressed:)];
    b = @[[self button:back action:@selector(back:)], [self button:pk_say("Open the page again", "Rouvrir la page", "Abrir a página de novo") action:@selector(openPageAgain:)], next];
  } else {
    [v addObject:label([NSString stringWithFormat:pk_say("Dropbox Sync for %@", "Synchronisation Dropbox de %@", "Sincronização do %@ com o Dropbox"), game_name()], title)];
    [v addObject:label(status_text(), body)];
    [v addObject:label([NSString stringWithFormat:pk_say("Saves are sent while you play. Those from another Mac arrive when %@ starts.", "Les sauvegardes sont envoyées pendant que vous jouez. Celles d’un autre Mac arrivent au démarrage de %@.",
      "Os jogos salvos são enviados enquanto você joga. Os de outro Mac chegam quando o %@ abre."), game_name()], small)];
    b = @[[self button:pk_say("Sync Now", "Synchroniser", "Sincronizar agora") action:@selector(syncNow:)], [self button:pk_say("Disconnect", "Déconnecter", "Desconectar") action:@selector(disconnect:)]];
  }
  if (msg.length) [v addObject:label(msg, body)];
  NSStackView *row = [NSStackView stackViewWithViews:b]; row.spacing = 10; [v addObject:row];
  NSStackView *root = [NSStackView stackViewWithViews:v];
  root.orientation = NSUserInterfaceLayoutOrientationVertical; root.alignment = NSLayoutAttributeLeading; root.spacing = 12;
  root.edgeInsets = NSEdgeInsetsMake(18, 20, 18, 20); [root.widthAnchor constraintEqualToConstant:500].active = YES;
  self.window.contentView = root; [root layoutSubtreeIfNeeded]; [self.window setContentSize:root.fittingSize];
  next.keyEquivalent = @"\r";
  if (focus) [self.window makeFirstResponder:focus];
}
- (void)go:(int)screen message:(NSString *)m { self.screen = screen; self.message = m; [self build]; }
- (void)openDevelopers:(id)sender {
  if (!test_mode) [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"https://www.dropbox.com/developers/apps"]];
  [self go:2 message:nil];
}
- (void)haveKey:(id)sender { [self go:2 message:nil]; }
- (void)back:(id)sender { [self go:self.screen == 3 ? 2 : 1 message:nil]; }
- (void)openPageAgain:(id)sender { open_auth_page(setting(@"AppKey")); [self go:3 message:nil]; }
- (void)connectPressed:(id)sender {
  NSString *key = [self.keyField.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  if (!key_valid(key)) {
    [self go:2 message:pk_say("That does not look like an App key (8 to 64 letters and numbers).", "Cela ne ressemble pas à une clé d’app (8 à 64 lettres et chiffres).", "Isso não parece uma chave de app (de 8 a 64 letras e números).")];
    return;
  }
  set_setting(@"AppKey", key); open_auth_page(key); [self go:3 message:nil];
}
- (void)finishPressed:(id)sender {
  NSString *code = [self.codeField.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  if (!code.length) { [self go:3 message:pk_say("Paste the code that Dropbox shows.", "Collez le code affiché par Dropbox.", "Cole o código mostrado pelo Dropbox.")]; return; }
  NSString *key = setting(@"AppKey");
  [self go:3 message:pk_say("Connecting…", "Connexion…", "Conectando…")];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSString *err = exchange_code(key, code);
    dispatch_async(dispatch_get_main_queue(), ^{
      if (err) { [self go:3 message:err]; return; }
      [self go:4 message:nil];
      sync_now();       /* the game may be running: this only sends; what Dropbox has arrives at the next start */
    });
  });
}
- (void)syncNow:(id)sender { sync_now(); }
- (void)disconnect:(id)sender { disconnect(); [self go:2 message:nil]; }
@end
void pk_sync_open(void) {
  if (!enabled()) return;
  config_init(); load_token();
  if (!sync_window) sync_window = [PkSyncWindow new];
  PkSyncWindow *s = sync_window;
  int shown_already = s.window.visible;
  if (!s.window) {
    s.window = [[PkSyncPanel alloc] initWithContentRect:NSMakeRect(0, 0, 500, 300) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable backing:NSBackingStoreBuffered defer:NO];
    s.window.releasedWhenClosed = NO;
  }
  s.window.title = pk_say("Dropbox Sync", "Synchronisation Dropbox", "Sincronização com o Dropbox");
  if (connected()) { s.screen = 4; s.message = nil; }
  else if (!shown_already || s.screen < 1 || s.screen > 3) { s.screen = setting(@"AppKey").length ? 2 : 1; s.message = nil; }
  [s build];
  if (hidden_windows()) return;
  if (!shown_already) [s.window center];
  [s.window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
}
