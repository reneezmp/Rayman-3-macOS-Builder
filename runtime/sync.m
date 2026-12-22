/* Dropbox sync for the app.  App mode only; a game folder on the command line never comes here. */
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <CommonCrypto/CommonDigest.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
#include "win.h"
#include "app.h"
#include "trophies.h"

static NSString *const kSyncKeychainService = @"Rayman 3 Dropbox Sync";
static NSString *const kSyncKeychainAccount = @"refresh_token";
static const char kSyncIni[] = "C:\\Rayman3\\sync.ini";

static int sync_test_mode, sync_test_invalid;
static NSString *sync_server, *sync_test_token;
static NSString *sync_app_key_cache;
static NSString *sync_access, *sync_refresh;
static NSDate *sync_access_expiry, *sync_deadline;
static int sync_keychain_refused, sync_missing_scope, sync_key_missing;
static dispatch_queue_t sync_queue;
static NSURLSession *sync_session;
static NSLock *sync_config_lock;

typedef enum { SyncStatusNone, SyncStatusWorking, SyncStatusNotConnected, SyncStatusSynced,
  SyncStatusOffline, SyncStatusNewer, SyncStatusDifferent, SyncStatusError, SyncStatusExpired } SyncStatusKind;
typedef enum { SyncResultOK, SyncResultConflict, SyncResultFailed } SyncResult;
typedef enum { SyncTrophyDL_OK, SyncTrophyDL_Missing, SyncTrophyDL_Failed } SyncTrophyDL;
typedef enum { SyncProblemNone, SyncProblemNetwork, SyncProblemAuth, SyncProblemFull, SyncProblemOther } SyncProblem;
static SyncStatusKind sync_status_kind;
static NSString *sync_status_detail;
static NSDate *sync_last_ok;
static pthread_mutex_t sync_status_mutex = PTHREAD_MUTEX_INITIALIZER;

static volatile int sync_skip;          /* the owner pressed "Play without waiting" */
static NSMutableArray<NSString *> *sync_got, *sync_sent;   /* what this start did, for its window */
static int sync_trophies_got;
static _Atomic int sync_trophy_pending;
static int sync_start_missed;           /* this start did not finish its check */

/* ~/Library/Logs/Rayman 3 sync.log: what was asked, the answer's number and the time it took.  Never a token, code or key. */
static void sync_log(NSString *fmt, ...) NS_FORMAT_FUNCTION(1, 2);
static void sync_log(NSString *fmt, ...) {
  static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
  va_list ap; va_start(ap, fmt); NSString *t = [[NSString alloc] initWithFormat:fmt arguments:ap]; va_end(ap);
  const char *home = getenv("HOME"); if (!home || !*home) return;
  char path[1200]; snprintf(path, sizeof path, "%s/Library/Logs", home); mkdir(path, 0755);
  snprintf(path, sizeof path, "%s/Library/Logs/Rayman 3 sync.log", home);
  pthread_mutex_lock(&m);
  struct stat st; FILE *f = fopen(path, !stat(path, &st) && st.st_size > 200000 ? "w" : "a");
  if (f) { time_t n = time(NULL); struct tm tm; localtime_r(&n, &tm); char d[32]; strftime(d, sizeof d, "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "%s  %s\n", d, t.UTF8String); fclose(f); }
  pthread_mutex_unlock(&m);
}

static int sync_fr(void) { return !strcmp(r3_app_language(), "French"); }
static NSString *sync_localized(NSString *en, NSString *fr) { return sync_fr() ? fr : en; }

@interface R3SyncWindowController : NSObject <NSWindowDelegate>
@property(strong) NSWindow *window;
@property(strong) NSString *testScreen;
@property(strong) NSString *message;
@property(assign) NSInteger screen;
@property(strong) NSTextField *keyField;
@property(strong) NSTextField *codeField;
@property(strong) NSTextField *statusLabel;
@property(strong) NSTextField *messageLabel;
- (void)open;
- (void)refresh;
- (void)showStep2;
- (void)showConnected;
- (void)build;
- (void)openPageAgain:(id)sender;
@end
static R3SyncWindowController *sync_window;
static pthread_mutex_t sync_cycle_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sync_save_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t sync_retry_mutex = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSString *, NSNumber *> *sync_open_counts, *sync_gens;
static int sync_quitting, sync_make_retry, sync_retry_scheduled;
static double sync_retry_delay = 2.0;
static unsigned long long sync_retry_generation;

@interface R3HTTPResult : NSObject
@property(assign) NSInteger status;
@property(strong) NSData *data;
@property(strong) NSDictionary *headers;
@property(strong) NSError *error;
@property(assign) BOOL timedOut;
@end
@implementation R3HTTPResult
@end

static void sync_set_status(SyncStatusKind kind, NSString *detail);
static NSString *sync_status_text(void);
static void sync_refresh_ui(void);
static NSString *sync_hash_file(NSString *path);
static NSMutableDictionary *sync_state_load(void);
static void sync_state_save(NSMutableDictionary *state);
static NSMutableDictionary *sync_list_remote(NSError **e, NSMutableDictionary *all);
static void sync_manual_now(void);
static void sync_run_manual_cycle(void);
static void sync_run_cycle(BOOL allow_ask, BOOL allow_download, NSDate *deadline);
static void sync_run_full_cycle(BOOL allow_ask, BOOL allow_download, NSDate *deadline);
static NSString *sync_hash_data(NSData *data);
static void sync_schedule_retry(void);
static void sync_cancel_retry(void);
static void sync_run_cycle_body(BOOL allow_ask, BOOL allow_download, NSDate *deadline);
static int sync_sync_trophies(NSDictionary *all, NSDate *deadline);
static SyncStatusKind sync_status_kind_now(void);
static BOOL sync_name_open(NSString *name);
static void sync_write_test_status(void);
static NSString *sync_local_save_dir(void);
static NSDictionary *sync_local_files(void);
static NSString *sync_mac_name(void);
static NSString *sync_iso_now(void);
static void sync_save_app_key(NSString *key);

/* ---------- configuration and tokens ---------- */
static void sync_config_init(void) {
  if (sync_config_lock) return;
  sync_config_lock = [NSLock new];
  sync_queue = dispatch_queue_create("r3.dropbox.sync", DISPATCH_QUEUE_SERIAL);
  NSURLSessionConfiguration *c = [NSURLSessionConfiguration ephemeralSessionConfiguration];
  c.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
  c.timeoutIntervalForRequest = 120;
  c.timeoutIntervalForResource = 300;
  c.HTTPShouldSetCookies = NO;
  sync_session = [NSURLSession sessionWithConfiguration:c];
  const char *sv = getenv("R3_SYNC_SERVER"), *tk = getenv("R3_SYNC_TOKEN");
  if (sv && *sv) {
    sync_test_mode = 1;
    NSString *s = [NSString stringWithUTF8String:sv];
    NSURLComponents *u = [NSURLComponents componentsWithString:s];
    if (u && [u.scheme isEqualToString:@"http"] && [u.host isEqualToString:@"127.0.0.1"] && u.port) {
      sync_server = [NSString stringWithFormat:@"http://127.0.0.1:%ld", (long)u.port.integerValue];
    } else {
      sync_test_invalid = 1;
    }
    if (tk && *tk) sync_test_token = [NSString stringWithUTF8String:tk];
  }
}
static NSString *sync_url(NSString *path, BOOL content) {
  if (sync_test_mode) return sync_server ? [sync_server stringByAppendingString:path] : nil;
  return [(content ? @"https://content.dropboxapi.com" : @"https://api.dropboxapi.com") stringByAppendingString:path];
}
static NSString *sync_token_url(void) {
  if (sync_test_mode) return sync_server ? [sync_server stringByAppendingString:@"/oauth2/token"] : nil;
  return @"https://api.dropboxapi.com/oauth2/token";
}
static NSString *sync_token(void) {
  if (sync_test_mode) return (sync_test_invalid) ? nil : (sync_test_token.length ? sync_test_token : sync_access);
  if (!sync_refresh.length) return nil;
  if (sync_access.length && sync_access_expiry && [sync_access_expiry timeIntervalSinceNow] > 30) return sync_access;
  return nil;
}
static BOOL sync_disconnected_flag(void) { return r3_ini_int(kSyncIni, "Sync", "Disconnected", 0) != 0; }
static void sync_set_disconnected(BOOL v) { r3_ini_set(kSyncIni, "Sync", "Disconnected", v ? "1" : "0"); }
static SyncStatusKind sync_status_kind_now(void) {
  pthread_mutex_lock(&sync_status_mutex); SyncStatusKind k = sync_status_kind; pthread_mutex_unlock(&sync_status_mutex); return k;
}
static NSString *sync_app_key(void) {
  if (sync_app_key_cache) return sync_app_key_cache;
  char b[256]; r3_ini_str(kSyncIni, "Dropbox", "AppKey", "", b, sizeof b);
  sync_app_key_cache = b[0] ? [NSString stringWithUTF8String:b] : @"";
  return sync_app_key_cache;
}
static BOOL sync_app_key_valid(NSString *s) {
  if (s.length < 8 || s.length > 64) return NO;
  for (NSUInteger i = 0; i < s.length; i++) {
    unichar c = [s characterAtIndex:i];
    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return NO;
  }
  return YES;
}
static BOOL sync_connected(void) {
  if (sync_disconnected_flag()) return NO;
  if (sync_test_mode) return sync_server && !sync_test_invalid && (sync_test_token.length > 0 || sync_refresh.length > 0);
  return sync_refresh.length > 0;
}
/* The Keychain item holds "token" or "token<newline>App key": with the key beside it, the connection survives
   the loss of the app's folder (an uninstaller removes that folder when the owner replaces the app). */
static void sync_take_stored(NSString *v) {
  NSArray<NSString *> *p = [v componentsSeparatedByString:@"\n"];
  sync_refresh = p.count ? p[0] : nil;
  struct stat st; char ini[4200]; snprintf(ini, sizeof ini, "%s/sync.ini", r3_owner_dir);
  sync_log(@"stored token: %lu characters, App key beside it: %@, sync.ini: %@", (unsigned long)sync_refresh.length,
    p.count > 1 ? @"yes" : @"no", stat(ini, &st) ? @"MISSING" : [NSString stringWithFormat:@"%lld bytes", (long long)st.st_size]);
  if (!sync_app_key().length && p.count > 1 && sync_app_key_valid(p[1])) { sync_log(@"App key put back into sync.ini"); sync_save_app_key(p[1]); }
}
static BOOL sync_load_refresh(void) {
  if (sync_test_mode) { const char *t = getenv("R3_SYNC_TEST_REFRESH"); if (t && *t) sync_take_stored([NSString stringWithUTF8String:t]); return YES; }
  if (sync_keychain_refused) return NO;
  NSDictionary *q = @{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: kSyncKeychainService, (__bridge id)kSecAttrAccount: kSyncKeychainAccount,
    (__bridge id)kSecReturnData: @YES, (__bridge id)kSecMatchLimit: (__bridge id)kSecMatchLimitOne};
  CFTypeRef r = NULL; OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)q, &r);
  if (st == errSecSuccess && r) {
    NSData *d = (__bridge_transfer NSData *)r;
    sync_take_stored([[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding]);
    return sync_refresh.length > 0;
  }
  if (r) CFRelease(r);
  sync_log(@"Keychain: %d", (int)st);
  if (st != errSecItemNotFound) { sync_keychain_refused = 1; sync_refresh = nil; }
  return NO;
}
static OSStatus sync_kc_store(NSString *token) {
  NSData *d = [token dataUsingEncoding:NSUTF8StringEncoding]; if (!d) return errSecParam;
  NSDictionary *q = @{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: kSyncKeychainService, (__bridge id)kSecAttrAccount: kSyncKeychainAccount};
  NSDictionary *add = @{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: kSyncKeychainService, (__bridge id)kSecAttrAccount: kSyncKeychainAccount,
    (__bridge id)kSecValueData: d, (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleAfterFirstUnlock};
  OSStatus st = SecItemAdd((__bridge CFDictionaryRef)add, NULL);
  if (st == errSecDuplicateItem) st = SecItemUpdate((__bridge CFDictionaryRef)q, (__bridge CFDictionaryRef)@{(__bridge id)kSecValueData: d});
  return st;
}
static OSStatus sync_kc_delete(void) {
  NSDictionary *q = @{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: kSyncKeychainService, (__bridge id)kSecAttrAccount: kSyncKeychainAccount};
  OSStatus st = SecItemDelete((__bridge CFDictionaryRef)q);
  return st == errSecItemNotFound ? errSecSuccess : st;
}

static NSString *sync_b64url(NSData *d) {
  NSString *s = [d base64EncodedStringWithOptions:0];
  s = [s stringByReplacingOccurrencesOfString:@"+" withString:@"-"];
  s = [s stringByReplacingOccurrencesOfString:@"/" withString:@"_"];
  while ([s hasSuffix:@"="]) s = [s substringToIndex:s.length - 1];
  return s;
}
static NSString *sync_random_verifier(void) {
  unsigned char b[32]; if (SecRandomCopyBytes(kSecRandomDefault, sizeof b, b) != errSecSuccess) {
    for (size_t i = 0; i < sizeof b; i++) b[i] = (unsigned char)arc4random();
  }
  return sync_b64url([NSData dataWithBytes:b length:sizeof b]);
}
static NSString *sync_challenge(NSString *verifier) {
  NSData *d = [verifier dataUsingEncoding:NSUTF8StringEncoding];
  unsigned char h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(d.bytes, (CC_LONG)d.length, h);
  return sync_b64url([NSData dataWithBytes:h length:sizeof h]);
}
static NSString *sync_auth_url(NSString *key, NSString *challenge) {
  NSURLComponents *u = [NSURLComponents componentsWithString:@"https://www.dropbox.com/oauth2/authorize"];
  u.queryItems = @[[NSURLQueryItem queryItemWithName:@"client_id" value:key],
    [NSURLQueryItem queryItemWithName:@"response_type" value:@"code"],
    [NSURLQueryItem queryItemWithName:@"code_challenge" value:challenge],
    [NSURLQueryItem queryItemWithName:@"code_challenge_method" value:@"S256"],
    [NSURLQueryItem queryItemWithName:@"token_access_type" value:@"offline"]];
  return u.URL.absoluteString;
}

/* ---------- synchronous HTTP, so a cycle can be simple ---------- */
static R3HTTPResult *sync_http(NSURLRequest *req, NSTimeInterval timeout) {
  R3HTTPResult *out = [R3HTTPResult new];
  if (timeout <= 0.15) { out.timedOut = YES; out.error = [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorTimedOut userInfo:nil]; return out; }
  NSMutableURLRequest *m = [req mutableCopy];
  if (timeout > 0) m.timeoutInterval = timeout;
  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  __block NSInteger status = 0; __block NSData *data = nil; __block NSDictionary *headers = nil; __block NSError *err = nil;
  NSURLSessionDataTask *task = [sync_session dataTaskWithRequest:m completionHandler:^(NSData *d, NSURLResponse *resp, NSError *e) {
    data = d; err = e;
    if ([resp isKindOfClass:[NSHTTPURLResponse class]]) { status = [(NSHTTPURLResponse *)resp statusCode]; headers = [(NSHTTPURLResponse *)resp allHeaderFields]; }
    dispatch_semaphore_signal(sem);
  }];
  [task resume];
  NSDate *t0 = [NSDate date]; NSString *what = req.URL.lastPathComponent; long w;
  do w = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.05 * NSEC_PER_SEC)));
  while (w != 0 && !sync_skip && -t0.timeIntervalSinceNow < timeout + 0.05);
  if (w != 0) {
    sync_log(@"%@: %@ after %.1f s", what, sync_skip ? @"skipped" : @"no answer", -t0.timeIntervalSinceNow);
    [task cancel];
    out.timedOut = YES; out.error = [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorTimedOut userInfo:nil];
    return out;
  }
  out.status = status; out.data = data; out.headers = headers; out.error = err;
  sync_log(@"%@: %ld, %.1f s, %lu bytes%@", what, (long)status, -t0.timeIntervalSinceNow, (unsigned long)data.length,
    err ? [NSString stringWithFormat:@", error %@ %ld", err.domain, (long)err.code] : @"");
  return out;
}
static NSTimeInterval sync_remaining(NSTimeInterval cap) {
  if (sync_skip) return 0;
  if (!sync_deadline) return cap;
  NSTimeInterval r = [sync_deadline timeIntervalSinceNow];
  if (r < 0.15) return 0;
  return MIN(cap, r);
}
static NSString *sync_header(R3HTTPResult *r, NSString *name) {
  for (NSString *k in r.headers) if ([k caseInsensitiveCompare:name] == NSOrderedSame) return r.headers[k];
  return nil;
}
static id sync_json(R3HTTPResult *r) {
  if (!r.data.length) return nil;
  return [NSJSONSerialization JSONObjectWithData:r.data options:0 error:NULL];
}
static NSString *sync_dropbox_error(R3HTTPResult *r) {
  id j = sync_json(r); if ([j isKindOfClass:[NSDictionary class]]) {
    id s = j[@"error_summary"]; if ([s isKindOfClass:[NSString class]]) return s;
    s = j[@"error"]; if ([s isKindOfClass:[NSString class]]) return s;
    if ([s isKindOfClass:[NSDictionary class]]) { id t = s[@".tag"]; if ([t isKindOfClass:[NSString class]]) return t; }
  }
  return [NSString stringWithFormat:@"HTTP %ld", (long)r.status];
}
static R3HTTPResult *sync_token_request(NSDictionary<NSString*, NSString*> *params) {
  NSString *url = sync_token_url(); if (!url) return nil;
  NSURLComponents *c = [NSURLComponents componentsWithString:url];
  NSMutableArray<NSURLQueryItem *> *qs = [NSMutableArray array];
  for (NSString *k in params) [qs addObject:[NSURLQueryItem queryItemWithName:k value:params[k]]];
  c.queryItems = qs;
  NSURLRequest *req = [NSURLRequest requestWithURL:[NSURL URLWithString:@"https://api.dropboxapi.com/oauth2/token"]];
  NSMutableURLRequest *m = [req mutableCopy];
  m.URL = [NSURL URLWithString:url];
  m.HTTPMethod = @"POST";
  m.HTTPBody = [c.percentEncodedQuery dataUsingEncoding:NSUTF8StringEncoding];
  [m setValue:@"application/x-www-form-urlencoded" forHTTPHeaderField:@"Content-Type"];
  return sync_http(m, sync_remaining(60));
}
static R3HTTPResult *sync_api_call(NSString *method, NSString *url, NSString *contentType, NSData *body, NSDictionary<NSString*,NSString*> *extra, NSTimeInterval timeout, BOOL auth, NSError **err) {
  if (!url) { if (err) *err = [NSError errorWithDomain:@"Rayman3Sync" code:1 userInfo:nil]; return nil; }
  for (int attempt = 0; attempt < 2; attempt++) {
    NSString *tok = nil;
    if (auth) {
      if (sync_test_mode && !sync_refresh.length) tok = sync_token();
      else {
        if (!sync_access.length || !sync_access_expiry || [sync_access_expiry timeIntervalSinceNow] <= 30) {
          /* refresh before the call */
          NSString *key = sync_app_key();
          if (!sync_refresh.length || !sync_app_key_valid(key)) {
            sync_log(@"token: not asked, %@ (%lu characters)", sync_refresh.length ? @"no usable App key in sync.ini" : @"nothing stored", (unsigned long)key.length);
            sync_key_missing = 1; sync_set_status(SyncStatusExpired, nil); return nil;
          }
          R3HTTPResult *tr = sync_token_request(@{@"grant_type": @"refresh_token", @"refresh_token": sync_refresh, @"client_id": key});
          if (!tr || tr.status != 200) {
            id ej = tr ? sync_json(tr) : nil; id why = [ej isKindOfClass:[NSDictionary class]] ? ej[@"error"] : nil;    /* e.g. invalid_grant */
            sync_log(@"token refused: %ld %@", (long)tr.status, [why isKindOfClass:[NSString class]] ? why : @"");
            if (tr && (tr.status == 400 || tr.status == 401)) sync_set_status(SyncStatusExpired, nil);
            else sync_set_status(SyncStatusOffline, nil);
            return nil;
          }
          id j = sync_json(tr); if (![j isKindOfClass:[NSDictionary class]] || ![j[@"access_token"] isKindOfClass:[NSString class]]) { sync_log(@"token: answer not understood"); return nil; }
          sync_access = j[@"access_token"];
          NSNumber *ex = j[@"expires_in"]; sync_access_expiry = [NSDate dateWithTimeIntervalSinceNow:(ex ? ex.doubleValue : 14400) - 60];
        }
        tok = sync_access;
      }
      if (!tok.length) return nil;
    }
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:url]];
    req.HTTPMethod = method;
    if (body) req.HTTPBody = body;
    if (contentType) [req setValue:contentType forHTTPHeaderField:@"Content-Type"];
    for (NSString *k in extra) [req setValue:extra[k] forHTTPHeaderField:k];
    if (auth) [req setValue:[@"Bearer " stringByAppendingString:tok] forHTTPHeaderField:@"Authorization"];
    R3HTTPResult *r = sync_http(req, sync_remaining(timeout));
    if (auth && r.status == 401 && attempt == 0 && sync_refresh.length) { sync_access = nil; sync_access_expiry = nil; continue; }
    if (auth && r.status == 401) sync_missing_scope = [sync_dropbox_error(r) containsString:@"missing_scope"];
    if (err && r.error) *err = r.error;
    return r;
  }
  return nil;
}
static R3HTTPResult *sync_api_json(NSString *path, NSDictionary *arg, BOOL content, NSTimeInterval timeout, NSError **err) {
  NSData *body = arg ? [NSJSONSerialization dataWithJSONObject:arg options:0 error:NULL] : nil;
  return sync_api_call(@"POST", sync_url(path, content), @"application/json", body, nil, timeout, YES, err);
}

/* ---------- hashes and state ---------- */
static NSString *sync_hex(const unsigned char *p, size_t n) {
  NSMutableString *s = [NSMutableString stringWithCapacity:n * 2];
  for (size_t i = 0; i < n; i++) [s appendFormat:@"%02x", p[i]];
  return s;
}
static NSString *sync_hash_file(NSString *path) {
  NSFileHandle *fh = [NSFileHandle fileHandleForReadingAtPath:path]; if (!fh) return nil;
  CC_SHA256_CTX outer; CC_SHA256_Init(&outer);
  for (;;) { @autoreleasepool {
    NSData *d = [fh readDataOfLength:4 * 1024 * 1024]; if (!d.length) break;
    unsigned char h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(d.bytes, (CC_LONG)d.length, h);
    CC_SHA256_Update(&outer, h, sizeof h);
  } }
  [fh closeFile];
  unsigned char final[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_Final(final, &outer);
  return sync_hex(final, sizeof final);
}
static NSString *sync_hash_data(NSData *data) {
  CC_SHA256_CTX outer; CC_SHA256_Init(&outer);
  for (NSUInteger i = 0; i < data.length; i += 4 * 1024 * 1024) {
    NSUInteger n = MIN((NSUInteger)(4 * 1024 * 1024), data.length - i);
    NSData *chunk = [data subdataWithRange:NSMakeRange(i, n)];
    unsigned char h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(chunk.bytes, (CC_LONG)chunk.length, h);
    CC_SHA256_Update(&outer, h, sizeof h);
  }
  unsigned char final[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_Final(final, &outer);
  return sync_hex(final, sizeof final);
}
static NSString *sync_state_path(void) { return [[NSString stringWithUTF8String:r3_owner_dir] stringByAppendingPathComponent:@"sync.state"]; }
static NSMutableDictionary *sync_state_load(void) {
  NSData *d = [NSData dataWithContentsOfFile:sync_state_path()]; if (!d) return [NSMutableDictionary dictionary];
  id j = [NSJSONSerialization JSONObjectWithData:d options:0 error:NULL];
  if (![j isKindOfClass:[NSDictionary class]]) return [NSMutableDictionary dictionary];
  NSDictionary *f = j[@"files"]; return [f isKindOfClass:[NSDictionary class]] ? [f mutableCopy] : [NSMutableDictionary dictionary];
}
static void sync_state_save(NSMutableDictionary *files) {
  NSDictionary *j = @{@"version": @1, @"files": files ?: @{}};
  NSData *d = [NSJSONSerialization dataWithJSONObject:j options:NSJSONWritingPrettyPrinted error:NULL]; if (!d) return;
  [d writeToFile:sync_state_path() atomically:YES];
}
static NSString *sync_local_save_dir(void) { return [[NSString stringWithUTF8String:r3_owner_dir] stringByAppendingPathComponent:@"GAMEDATA/SaveGame"]; }
static BOOL sync_name_open(NSString *name) {
  pthread_mutex_lock(&sync_save_mutex);
  NSNumber *n = sync_open_counts[name]; BOOL r = n && n.integerValue > 0;
  pthread_mutex_unlock(&sync_save_mutex); return r;
}
static NSDictionary *sync_local_files(void) {
  NSMutableDictionary *m = [NSMutableDictionary dictionary]; NSString *dir = sync_local_save_dir();
  NSFileManager *fm = [NSFileManager defaultManager];
  for (NSString *n in [fm contentsOfDirectoryAtPath:dir error:NULL]) {
    if (![n.pathExtension.lowercaseString isEqualToString:@"sav"]) continue;
    NSString *p = [dir stringByAppendingPathComponent:n];
    NSDictionary *at = nil; NSData *d = nil;
    pthread_mutex_lock(&sync_save_mutex);
    NSNumber *oc = sync_open_counts[n]; BOOL open = oc && oc.integerValue > 0;
    if (!open) {
      at = [fm attributesOfItemAtPath:p error:NULL];
      if ([at[NSFileType] isEqualToString:NSFileTypeRegular]) d = [NSData dataWithContentsOfFile:p];
    }
    pthread_mutex_unlock(&sync_save_mutex);
    if (open || !d.length) continue;
    NSString *h = sync_hash_data(d); if (!h) continue;
    m[n] = @{@"path": p, @"hash": h, @"size": @(d.length), @"mtime": at[NSFileModificationDate] ?: [NSDate date], @"data": d};
  }
  return m;
}
/* The table is done in one place; a missing or unreadable file is not uploaded. */
static NSMutableDictionary *sync_list_remote(NSError **err, NSMutableDictionary *all) {
  NSMutableDictionary *m = [NSMutableDictionary dictionary];
  NSData *body = [NSJSONSerialization dataWithJSONObject:@{@"path": @"", @"recursive": @NO, @"include_deleted": @NO} options:0 error:NULL];
  R3HTTPResult *r = sync_api_call(@"POST", sync_url(@"/2/files/list_folder", NO), @"application/json", body, nil, 60, YES, err);
  if (!r || r.status != 200) { if (r && r.status == 401) sync_set_status(SyncStatusExpired, nil); return nil; }
  for (;;) {
    id j = sync_json(r); if (![j isKindOfClass:[NSDictionary class]]) return nil;
    for (NSDictionary *ent in j[@"entries"]) {
      if (![ent isKindOfClass:[NSDictionary class]]) continue;
      if (![ent[@".tag"] isKindOfClass:[NSString class]] || ![ent[@".tag"] isEqualToString:@"file"]) continue;
      NSString *name = [ent[@"name"] isKindOfClass:[NSString class]] ? ent[@"name"] : nil;
      if (!name.length) continue;
      if (all) all[name] = ent;
      if (![name.pathExtension.lowercaseString isEqualToString:@"sav"]) continue;
      m[name] = ent;
    }
    if (![j[@"has_more"] isKindOfClass:[NSNumber class]] || ![j[@"has_more"] boolValue]) break;
    if (![j[@"cursor"] isKindOfClass:[NSString class]]) break;
    NSData *cb = [NSJSONSerialization dataWithJSONObject:@{@"cursor": j[@"cursor"]} options:0 error:NULL];
    r = sync_api_call(@"POST", sync_url(@"/2/files/list_folder/continue", NO), @"application/json", cb, nil, 60, YES, err);
    if (!r || r.status != 200) { if (r && r.status == 401) sync_set_status(SyncStatusExpired, nil); return nil; }
  }
  return m;
}
static NSString *sync_mac_name(void) {
  char h[256] = ""; gethostname(h, sizeof h - 1);
  NSString *s = [NSString stringWithUTF8String:h]; if (!s.length) return @"This Mac";
  if ([s hasSuffix:@".local"]) s = [s substringToIndex:s.length - 6];
  return s;
}
static NSString *sync_iso_now(void) {
  NSDateFormatter *f = [NSDateFormatter new]; f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  f.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'"; f.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
  return [f stringFromDate:[NSDate date]];
}

/* ---------- one save: upload, download, backup, question ---------- */
static BOOL sync_local_valid(NSDictionary *l) {
  return l && [l[@"size"] isKindOfClass:[NSNumber class]] && [l[@"size"] unsignedLongLongValue] > 0 &&
    [l[@"hash"] isKindOfClass:[NSString class]] && [l[@"hash"] length] == 64;
}
static BOOL sync_remote_valid(NSDictionary *r) {
  return r && [r[@"size"] isKindOfClass:[NSNumber class]] && [r[@"size"] unsignedLongLongValue] > 0 &&
    [r[@"content_hash"] isKindOfClass:[NSString class]] && [r[@"content_hash"] length] == 64;
}
static NSString *sync_base_name(NSString *name) { return name.stringByDeletingPathExtension; }
static NSDate *sync_parse_date(id v) {
  if ([v isKindOfClass:[NSDate class]]) return v;
  if ([v isKindOfClass:[NSString class]]) {
    NSISO8601DateFormatter *f = [NSISO8601DateFormatter new];
    NSDate *d = [f dateFromString:v]; if (d) return d;
    NSDateFormatter *g = [NSDateFormatter new]; g.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"]; g.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'";
    g.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"]; return [g dateFromString:v];
  }
  return nil;
}
static NSString *sync_date_text(id v) {
  NSDate *d = sync_parse_date(v); if (!d) return sync_localized(@"(unknown)", @"(inconnu)");
  NSDateFormatter *f = [NSDateFormatter new]; f.locale = [NSLocale localeWithLocaleIdentifier:sync_fr() ? @"fr_FR" : @"en_US"];
  f.dateStyle = NSDateFormatterMediumStyle; f.timeStyle = NSDateFormatterMediumStyle;
  return [f stringFromDate:d];
}
static int sync_ask_conflict(NSString *name, NSDictionary *lf, NSDictionary *rf) {
  NSDate *qstart = [NSDate date];
  const char *ans = getenv("R3_SYNC_ANSWER");
  if (ans && *ans) {
    if (!strcasecmp(ans, "local") || !strcasecmp(ans, "this")) return 0;
    if (!strcasecmp(ans, "dropbox") || !strcasecmp(ans, "other")) return 1;
    if (!strcasecmp(ans, "later")) return 2;
  }
  __block NSInteger answer = 2;
  dispatch_block_t show = ^{
    @autoreleasepool {
      NSAlert *a = [NSAlert new];
      a.window.title = sync_localized(@"Save conflict", @"Conflit de sauvegarde");
      NSString *base = sync_base_name(name);
      a.messageText = [NSString stringWithFormat:sync_localized(@"%@ is different on this Mac and in Dropbox", @"%@ est différent sur ce Mac et dans Dropbox"), base];
      NSMutableArray *lines = [NSMutableArray array];
      [lines addObject:[NSString stringWithFormat:sync_localized(@"This Mac: %@", @"Ce Mac : %@"), sync_date_text(lf[@"mtime"])]];
      [lines addObject:[NSString stringWithFormat:sync_localized(@"Dropbox: %@", @"Dropbox : %@"), sync_date_text(rf[@"server_modified"])]];
      [lines addObject:sync_localized(@"\nIf you use Dropbox's, this Mac's is first copied to the folder “Save backups”.", @"\nSi vous utilisez celle de Dropbox, celle de ce Mac est d'abord copiée dans le dossier « Save backups ».")];
      a.informativeText = [lines componentsJoinedByString:@"\n"];
      [a addButtonWithTitle:sync_localized(@"Use this Mac's", @"Utiliser celle de ce Mac")];
      [a addButtonWithTitle:sync_localized(@"Use Dropbox's", @"Utiliser celle de Dropbox")];
      [a addButtonWithTitle:sync_localized(@"Decide later", @"Décider plus tard")];
      a.buttons[0].keyEquivalent = @""; a.buttons[2].keyEquivalent = @"\033";
      [NSApp activateIgnoringOtherApps:YES];
      NSModalResponse r = [a runModal];
      if (r == NSAlertFirstButtonReturn) answer = 0; else if (r == NSAlertSecondButtonReturn) answer = 1; else answer = 2;
    }
  };
  if ([NSThread isMainThread]) show(); else dispatch_sync(dispatch_get_main_queue(), show);
  if (sync_deadline) sync_deadline = [sync_deadline dateByAddingTimeInterval:[[NSDate date] timeIntervalSinceDate:qstart]];
  return (int)answer;
}
static BOOL sync_backup_save(NSString *name, NSString *src) {
  if (!src.length) return YES;
  NSFileManager *fm = [NSFileManager defaultManager];
  if (![fm fileExistsAtPath:src]) return YES;
  NSString *dir = [[NSString stringWithUTF8String:r3_owner_dir] stringByAppendingPathComponent:@"Save backups"];
  [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
  NSDateFormatter *f = [NSDateFormatter new]; f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  f.dateFormat = @"yyyy-MM-dd HH.mm.ss"; f.timeZone = [NSTimeZone localTimeZone];
  NSString *base = sync_base_name(name), *stem = [NSString stringWithFormat:@"%@ %@", base, [f stringFromDate:[NSDate date]]];
  NSString *dst = [[dir stringByAppendingPathComponent:stem] stringByAppendingPathExtension:@"sav"];
  int k = 2; while ([fm fileExistsAtPath:dst]) dst = [[dir stringByAppendingPathComponent:[NSString stringWithFormat:@"%@ (%d)", stem, k++]] stringByAppendingPathExtension:@"sav"];
  NSError *e = nil; if (![fm copyItemAtPath:src toPath:dst error:&e]) return NO;
  [fm setAttributes:@{NSFileModificationDate: [NSDate date]} ofItemAtPath:dst error:NULL];
  NSArray *all = [fm contentsOfDirectoryAtPath:dir error:NULL];
  NSMutableArray<NSDictionary *> *mine = [NSMutableArray array];
  for (NSString *fn in all) if ([fn hasPrefix:[base stringByAppendingString:@" "]] &&
      [[fn substringFromIndex:base.length + 1] rangeOfString:@"^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}\\.[0-9]{2}\\.[0-9]{2}( \\([0-9]+\\))?\\.sav$" options:NSRegularExpressionSearch | NSCaseInsensitiveSearch].location != NSNotFound && [fn.pathExtension.lowercaseString isEqualToString:@"sav"]) {
    NSDictionary *at = [fm attributesOfItemAtPath:[dir stringByAppendingPathComponent:fn] error:NULL];
    [mine addObject:@{@"name": fn, @"date": at[NSFileModificationDate] ?: [NSDate distantPast]}];
  }
  [mine sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) { return [a[@"date"] compare:b[@"date"]]; }];
  while (mine.count > 20) { [fm removeItemAtPath:[dir stringByAppendingPathComponent:mine[0][@"name"]] error:NULL]; [mine removeObjectAtIndex:0]; }
  return YES;
}
/* A header must be ASCII: a player's name may not be. */
static NSString *sync_api_arg(NSDictionary *arg) {
  NSString *j = [[NSString alloc] initWithData:[NSJSONSerialization dataWithJSONObject:arg options:0 error:NULL] encoding:NSUTF8StringEncoding];
  NSMutableString *o = [NSMutableString stringWithCapacity:j.length];
  for (NSUInteger i = 0; i < j.length; i++) { unichar c = [j characterAtIndex:i]; if (c < 0x7f) [o appendFormat:@"%C", c]; else [o appendFormat:@"\\u%04x", c]; }
  return o;
}
static SyncResult sync_upload(NSString *name, NSDictionary *local, NSDictionary *remote, NSString *rev, NSMutableDictionary *state, SyncProblem *problem) {
  if (!sync_local_valid(local)) return SyncResultFailed;
  NSData *d = local[@"data"]; if (![d isKindOfClass:[NSData class]] || !d.length) { if (problem) *problem = SyncProblemOther; return SyncResultFailed; }
  NSMutableDictionary *arg = [NSMutableDictionary dictionaryWithDictionary:@{
    @"path": [@"/" stringByAppendingString:name], @"autorename": @NO, @"strict_conflict": @YES, @"content_hash": local[@"hash"]}];
  if (rev.length) arg[@"mode"] = @{@".tag": @"update", @"update": rev}; else arg[@"mode"] = @"add";
  NSString *uurl = sync_url(@"/2/files/upload", YES);
  R3HTTPResult *r = sync_api_call(@"POST", uurl, @"application/octet-stream", d,
    @{@"Dropbox-API-Arg": sync_api_arg(arg)}, 120, YES, NULL);
  if (!r || r.error) { if (problem) *problem = (sync_status_kind_now() == SyncStatusExpired) ? SyncProblemAuth : SyncProblemNetwork; return SyncResultFailed; }
  if (r.status == 409) {
    NSString *sum = sync_dropbox_error(r);
    if ([sum containsString:@"insufficient_space"]) { if (problem) *problem = SyncProblemFull; return SyncResultFailed; }
    if ([sum containsString:@"too_many_write_operations"]) { if (problem) *problem = SyncProblemNetwork; return SyncResultFailed; }
    if (r.status == 400) { if (problem) *problem = SyncProblemOther; return SyncResultFailed; }
    return SyncResultConflict;
  }
  if (r.status == 429 || r.status >= 500) { if (problem) *problem = SyncProblemNetwork; return SyncResultFailed; }
  if (r.status == 401) { if (problem) *problem = SyncProblemAuth; return SyncResultFailed; }
  if (r.status != 200) { if (problem) *problem = SyncProblemOther; return SyncResultFailed; }
  id j = sync_json(r);
  if (![j isKindOfClass:[NSDictionary class]] || ![j[@"rev"] isKindOfClass:[NSString class]]) { if (problem) *problem = SyncProblemOther; return SyncResultFailed; }
  if ([j[@"content_hash"] isKindOfClass:[NSString class]] && ![j[@"content_hash"] isEqual:local[@"hash"]]) { if (problem) *problem = SyncProblemOther; return SyncResultFailed; }
  state[name] = @{@"hash": local[@"hash"], @"rev": j[@"rev"], @"uploadedBy": sync_mac_name(), @"at": sync_iso_now()};
  return SyncResultOK;
}
static SyncResult sync_download(NSString *name, NSDictionary *remote, SyncProblem *problem, NSString **detail, NSString **outRev, NSString **outHash) {
  *problem = SyncProblemNone; if (detail) *detail = nil;
  NSString *arg = sync_api_arg(@{@"path": [@"/" stringByAppendingString:name]});
  R3HTTPResult *r = sync_api_call(@"POST", sync_url(@"/2/files/download", YES), @"application/octet-stream", nil,
    @{@"Dropbox-API-Arg": arg}, 120, YES, NULL);
  if (!r || r.error) { *problem = (sync_status_kind_now() == SyncStatusExpired) ? SyncProblemAuth : SyncProblemNetwork; return SyncResultFailed; }
  if (r.status == 409) return SyncResultConflict;
  if (r.status == 401) { *problem = SyncProblemAuth; return SyncResultFailed; }
  if (r.status == 429 || r.status >= 500) { *problem = SyncProblemNetwork; return SyncResultFailed; }
  if (r.status != 200) { *problem = SyncProblemOther; if (detail) *detail = sync_localized(@"Dropbox's save could not be downloaded.", @"La sauvegarde Dropbox n'a pas pu être téléchargée."); return SyncResultFailed; }
  NSDictionary *md = nil; NSString *mds = sync_header(r, @"Dropbox-API-Result");
  if (mds) { id j = [NSJSONSerialization JSONObjectWithData:[mds dataUsingEncoding:NSUTF8StringEncoding] options:0 error:NULL]; if ([j isKindOfClass:[NSDictionary class]]) md = j; }
  NSNumber *rsize = ([md[@"size"] isKindOfClass:[NSNumber class]]) ? md[@"size"] : remote[@"size"];
  NSString *rhash = ([md[@"content_hash"] isKindOfClass:[NSString class]]) ? md[@"content_hash"] : remote[@"content_hash"];
  NSString *rrev = ([md[@"rev"] isKindOfClass:[NSString class]]) ? md[@"rev"] : remote[@"rev"];
  if ([remote[@"rev"] isKindOfClass:[NSString class]] && rrev && ![rrev isEqual:remote[@"rev"]]) return SyncResultConflict;
  unsigned long long expected = [rsize isKindOfClass:[NSNumber class]] ? [rsize unsignedLongLongValue] : 0;
  if (!expected || !r.data.length || r.data.length != expected || !rhash || rhash.length != 64 ||
      ![sync_hash_data(r.data) isEqual:rhash]) {
    *problem = SyncProblemOther;
    if (detail) *detail = sync_localized(@"Dropbox's save did not match its size or hash; it was not installed.", @"La sauvegarde Dropbox ne correspond pas à sa taille ou à son empreinte ; elle n'a pas été installée.");
    return SyncResultFailed;
  }
  NSString *dir = sync_local_save_dir(); NSFileManager *fm = [NSFileManager defaultManager];
  [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
  NSString *tmp = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@".%@.sync.%@.tmp", name, NSUUID.UUID.UUIDString]];
  if (![r.data writeToFile:tmp atomically:NO]) { *problem = SyncProblemOther; if (detail) *detail = sync_localized(@"The download could not be written.", @"Le téléchargement n'a pas pu être écrit."); return SyncResultFailed; }
  NSDictionary *at = [fm attributesOfItemAtPath:tmp error:NULL];
  if (![at[NSFileSize] isKindOfClass:[NSNumber class]] || [at[NSFileSize] unsignedLongLongValue] != expected || ![sync_hash_file(tmp) isEqual:rhash]) {
    [fm removeItemAtPath:tmp error:NULL]; *problem = SyncProblemOther;
    if (detail) *detail = sync_localized(@"Dropbox's save did not match its size or hash; it was not installed.", @"La sauvegarde Dropbox ne correspond pas à sa taille ou à son empreinte ; elle n'a pas été installée.");
    return SyncResultFailed;
  }
  NSString *dst = [dir stringByAppendingPathComponent:name];
  pthread_mutex_lock(&sync_save_mutex);
  NSNumber *oc = sync_open_counts[name];
  if (oc && oc.integerValue > 0) {
    pthread_mutex_unlock(&sync_save_mutex); [fm removeItemAtPath:tmp error:NULL]; *problem = SyncProblemOther;
    if (detail) *detail = sync_localized(@"The game is using this save; it was not replaced.", @"Le jeu utilise cette sauvegarde ; elle n'a pas été remplacée.");
    return SyncResultFailed;
  }
  if ([fm fileExistsAtPath:dst] && !sync_backup_save(name, dst)) {
    pthread_mutex_unlock(&sync_save_mutex); [fm removeItemAtPath:tmp error:NULL]; *problem = SyncProblemOther;
    if (detail) *detail = sync_localized(@"The old save could not be backed up; nothing was replaced.", @"L'ancienne sauvegarde n'a pas pu être copiée ; rien n'a été remplacé.");
    return SyncResultFailed;
  }
  if (rename(tmp.UTF8String, dst.UTF8String) != 0) {
    pthread_mutex_unlock(&sync_save_mutex); [fm removeItemAtPath:tmp error:NULL]; *problem = SyncProblemOther;
    if (detail) *detail = sync_localized(@"The downloaded save could not be put in place.", @"La sauvegarde téléchargée n'a pas pu être mise en place.");
    return SyncResultFailed;
  }
  pthread_mutex_unlock(&sync_save_mutex);
  sync_log(@"%@ installed, %lu bytes", name, (unsigned long)r.data.length);
  if (outRev) *outRev = rrev; if (outHash) *outHash = rhash;
  return SyncResultOK;
}
static void sync_remember(NSMutableDictionary *state, NSString *name, NSDictionary *lf, NSDictionary *rf) {
  NSDictionary *old = state[name];
  id up = (old && [old[@"rev"] isEqual:rf[@"rev"]]) ? old[@"uploadedBy"] : NSNull.null;
  state[name] = @{@"hash": lf[@"hash"], @"rev": rf[@"rev"], @"uploadedBy": up, @"at": sync_iso_now()};
}
static SyncResult sync_action_upload(NSString *name, NSDictionary *lf, NSDictionary *rf, NSMutableDictionary *state, SyncProblem *p) {
  SyncResult q = sync_upload(name, lf, rf, rf ? rf[@"rev"] : nil, state, p);
  if (q == SyncResultOK) [sync_sent addObject:sync_base_name(name)];
  return q;
}
static SyncResult sync_action_download(NSString *name, NSDictionary *rf, NSMutableDictionary *state, SyncProblem *p, NSString **detail) {
  NSString *rv = nil, *rh = nil;
  SyncResult q = sync_download(name, rf, p, detail, &rv, &rh);
  if (q == SyncResultOK) [sync_got addObject:sync_base_name(name)];
  if (q == SyncResultOK) state[name] = @{@"hash": rh, @"rev": rv, @"uploadedBy": NSNull.null, @"at": sync_iso_now()};
  return q;
}
static SyncTrophyDL sync_trophy_download(NSString *name, NSDictionary *meta, NSData **outData, NSString **outRev) {
  if (outData) *outData = nil;
  if (outRev) *outRev = nil;
  NSString *arg = sync_api_arg(@{@"path": [@"/" stringByAppendingString:name]});
  R3HTTPResult *r = sync_api_call(@"POST", sync_url(@"/2/files/download", YES), @"application/octet-stream", nil,
    @{@"Dropbox-API-Arg": arg}, 60, YES, NULL);
  if (!r || r.error) return SyncTrophyDL_Failed;
  if (r.status == 409) return [sync_dropbox_error(r) containsString:@"not_found"] ? SyncTrophyDL_Missing : SyncTrophyDL_Failed;
  if (r.status != 200) return SyncTrophyDL_Failed;
  NSDictionary *md = nil; NSString *mds = sync_header(r, @"Dropbox-API-Result");
  if (mds) {
    id j = [NSJSONSerialization JSONObjectWithData:[mds dataUsingEncoding:NSUTF8StringEncoding] options:0 error:NULL];
    if ([j isKindOfClass:[NSDictionary class]]) md = j;
  }
  NSString *rev = ([md[@"rev"] isKindOfClass:[NSString class]]) ? md[@"rev"] : meta[@"rev"];
  if ([meta[@"rev"] isKindOfClass:[NSString class]] && rev && ![rev isEqual:meta[@"rev"]]) return SyncTrophyDL_Missing;
  NSNumber *rsize = ([md[@"size"] isKindOfClass:[NSNumber class]]) ? md[@"size"] : meta[@"size"];
  NSString *rhash = ([md[@"content_hash"] isKindOfClass:[NSString class]]) ? md[@"content_hash"] : meta[@"content_hash"];
  if (outRev) *outRev = [rev isKindOfClass:[NSString class]] ? rev : nil;
  if (![rsize isKindOfClass:[NSNumber class]] || ![rhash isKindOfClass:[NSString class]] ||
      [rsize unsignedLongLongValue] != r.data.length || ![sync_hash_data(r.data) isEqual:rhash])
    return SyncTrophyDL_Failed;              /* broken on its way here: the file in Dropbox may be fine, never replace it */
  if (outData) *outData = r.data;
  return SyncTrophyDL_OK;
}
static int sync_trophy_upload(NSString *name, NSData *data, NSString *rev, int *conflict) {
  if (conflict) *conflict = 0;
  NSString *hash = sync_hash_data(data);
  NSMutableDictionary *arg = [NSMutableDictionary dictionaryWithDictionary:@{
    @"path": [@"/" stringByAppendingString:name], @"autorename": @NO, @"strict_conflict": @YES, @"content_hash": hash}];
  if (rev.length) arg[@"mode"] = @{@".tag": @"update", @"update": rev}; else arg[@"mode"] = @"add";
  R3HTTPResult *r = sync_api_call(@"POST", sync_url(@"/2/files/upload", YES), @"application/octet-stream", data,
    @{@"Dropbox-API-Arg": sync_api_arg(arg)}, 60, YES, NULL);
  if (!r || r.error) return 0;
  if (r.status == 409) { if (conflict) *conflict = 1; return 0; }
  if (r.status != 200) return 0;
  id j = sync_json(r);
  if (![j isKindOfClass:[NSDictionary class]] || ![j[@"rev"] isKindOfClass:[NSString class]]) return 0;
  if ([j[@"content_hash"] isKindOfClass:[NSString class]] && ![j[@"content_hash"] isEqual:hash]) return 0;
  return 1;
}
/* The saves have gone first.  A trophy error never changes the saves' status line. */
static int sync_sync_trophies(NSDictionary *all, NSDate *deadline) {
  if (sync_quitting || !sync_connected()) return 0;
  sync_deadline = deadline;
  NSMutableDictionary *entries = all ? [all mutableCopy] : nil;
  for (int attempt = 0; attempt < 3; attempt++) {
    if (!entries) {
      NSError *e = nil; NSMutableDictionary *now = [NSMutableDictionary dictionary];
      if (!sync_list_remote(&e, now)) return 1;
      entries = now;
    }
    NSDictionary *meta = entries[@"trophies.json"];
    if (meta && (![meta isKindOfClass:[NSDictionary class]] || ![meta[@".tag"] isEqualToString:@"file"])) meta = nil;
    NSData *remoteData = nil; NSString *rev = nil;
    if (meta) {
      SyncTrophyDL dl = sync_trophy_download(@"trophies.json", meta, &remoteData, &rev);
      if (dl == SyncTrophyDL_Failed) return 1;
      if (dl == SyncTrophyDL_Missing) { entries = nil; continue; }
    }
    int nnew = 0, remote_valid = 0, upload = 0;
    NSData *unionData = r3_trophies_merge_remote(remoteData, &nnew, &remote_valid, &upload);
    if (!unionData) return 1;
    sync_trophies_got += nnew;
    if (!upload) return 0;
    int conflict = 0;
    if (!sync_trophy_upload(@"trophies.json", unionData, rev, &conflict)) {
      if (conflict) { entries = nil; continue; }
      return 1;
    }
    return 0;
  }
  return 1;
}
static void sync_run_cycle_body(BOOL allow_ask, BOOL allow_download, NSDate *deadline) {
  @autoreleasepool {
    sync_deadline = deadline; sync_make_retry = 0;
    if (!sync_connected()) { sync_set_status(SyncStatusNotConnected, nil); sync_deadline = nil; return; }
    SyncProblem problem = SyncProblemNone; NSString *detail = nil; BOOL newer = NO, different = NO;
    NSMutableDictionary *last_all = nil;
    for (int pass = 0; pass < 4; pass++) {
      NSError *e = nil; NSMutableDictionary *all = [NSMutableDictionary dictionary]; NSMutableDictionary *remote = sync_list_remote(&e, all);
      last_all = remote ? all : nil;
      if (!remote) {
        pthread_mutex_lock(&sync_status_mutex); SyncStatusKind sk = sync_status_kind; pthread_mutex_unlock(&sync_status_mutex);
        if (sk != SyncStatusExpired) sync_set_status(SyncStatusOffline, nil);
        sync_make_retry = 1;
        break;
      }
      NSDictionary *local = sync_local_files();
      NSMutableDictionary *state = sync_state_load();
      NSMutableArray *names = [NSMutableArray arrayWithArray:[local.allKeys sortedArrayUsingSelector:@selector(compare:)]];
      for (NSString *n in [remote.allKeys sortedArrayUsingSelector:@selector(compare:)]) if (!local[n]) [names addObject:n];
      BOOL pass_conflict = NO; problem = SyncProblemNone; detail = nil; newer = NO; different = NO;
      for (NSString *name in names) {
        NSDictionary *lf = local[name], *rf = remote[name], *st = state[name];
        BOOL lv = sync_local_valid(lf), rv = sync_remote_valid(rf);
        if (!lv && !rv) continue;
        if (!lv && rv) {
          if (allow_download) {
            SyncProblem p = SyncProblemNone; NSString *d = nil;
            SyncResult q = sync_action_download(name, rf, state, &p, &d);
            if (q == SyncResultConflict) { pass_conflict = YES; break; }
            if (q != SyncResultOK) { problem = p; detail = d; break; }
          } else newer = YES;
          continue;
        }
        if (lv && !rv) {
          SyncProblem p = SyncProblemNone;
          SyncResult q = sync_action_upload(name, lf, rf, state, &p);
          if (q == SyncResultConflict) { pass_conflict = YES; break; }
          if (q != SyncResultOK) { problem = p; break; }
          continue;
        }
        BOOL localChanged = st ? ![lf[@"hash"] isEqual:st[@"hash"]] : YES;
        BOOL remoteChanged = st ? (![rf[@"rev"] isEqual:st[@"rev"]] || ![rf[@"content_hash"] isEqual:st[@"hash"]]) : YES;
        if (!st) {
          if ([lf[@"hash"] isEqual:rf[@"content_hash"]]) { sync_remember(state, name, lf, rf); continue; }
          if (allow_ask && allow_download) {
            int a = sync_ask_conflict(name, lf, rf);
            if (a == 0) {
              SyncProblem p = SyncProblemNone; SyncResult q = sync_action_upload(name, lf, rf, state, &p);
              if (q == SyncResultConflict) { pass_conflict = YES; break; }
              if (q != SyncResultOK) { problem = p; break; }
            } else if (a == 1) {
              SyncProblem p = SyncProblemNone; NSString *d = nil; SyncResult q = sync_action_download(name, rf, state, &p, &d);
              if (q == SyncResultConflict) { pass_conflict = YES; break; }
              if (q != SyncResultOK) { problem = p; detail = d; break; }
            } else different = YES;
          } else different = YES;
          continue;
        }
        if (!localChanged && !remoteChanged) continue;
        if (localChanged && !remoteChanged) {
          SyncProblem p = SyncProblemNone; SyncResult q = sync_action_upload(name, lf, rf, state, &p);
          if (q == SyncResultConflict) { pass_conflict = YES; break; }
          if (q != SyncResultOK) { problem = p; break; }
          continue;
        }
        if (!localChanged && remoteChanged) {
          if (allow_download) {
            SyncProblem p = SyncProblemNone; NSString *d = nil; SyncResult q = sync_action_download(name, rf, state, &p, &d);
            if (q == SyncResultConflict) { pass_conflict = YES; break; }
            if (q != SyncResultOK) { problem = p; detail = d; break; }
          } else newer = YES;
          continue;
        }
        if ([lf[@"hash"] isEqual:rf[@"content_hash"]]) { sync_remember(state, name, lf, rf); continue; }
        if (allow_ask && allow_download) {
          int a = sync_ask_conflict(name, lf, rf);
          if (a == 0) {
            SyncProblem p = SyncProblemNone; SyncResult q = sync_action_upload(name, lf, rf, state, &p);
            if (q == SyncResultConflict) { pass_conflict = YES; break; }
            if (q != SyncResultOK) { problem = p; break; }
          } else if (a == 1) {
            SyncProblem p = SyncProblemNone; NSString *d = nil; SyncResult q = sync_action_download(name, rf, state, &p, &d);
            if (q == SyncResultConflict) { pass_conflict = YES; break; }
            if (q != SyncResultOK) { problem = p; detail = d; break; }
          } else different = YES;
        } else different = YES;
      }
      sync_state_save(state);
      if (pass_conflict && pass < 3) continue;
      if (pass_conflict) different = YES;
      if (problem == SyncProblemNetwork) { sync_make_retry = 1; sync_set_status(SyncStatusOffline, nil); }
      else if (problem == SyncProblemAuth) { sync_make_retry = 1; sync_set_status(SyncStatusExpired, nil); }
      else if (problem == SyncProblemFull) { sync_make_retry = 1; sync_set_status(SyncStatusError, sync_localized(@"Dropbox is full.", @"Dropbox est plein.")); }
      else if (problem == SyncProblemOther) sync_set_status(SyncStatusError, detail ?: sync_localized(@"Dropbox's save was not used.", @"La sauvegarde Dropbox n'a pas été utilisée."));
      else if (different) sync_set_status(SyncStatusDifferent, nil);
      else if (newer) sync_set_status(SyncStatusNewer, nil);
      else { sync_last_ok = [NSDate date]; sync_set_status(SyncStatusSynced, nil); }
      break;
    }
    if (!sync_make_retry && last_all && sync_connected()) {
      if (sync_sync_trophies(last_all, deadline)) sync_make_retry = 1;
    }
    if (sync_make_retry) sync_schedule_retry(); else sync_cancel_retry();
    sync_deadline = nil;
  }
}
static int sync_cycle_lock_until(NSDate *deadline) {
  for (;;) {
    if (pthread_mutex_trylock(&sync_cycle_mutex) == 0) return 1;
    if (!deadline || [deadline timeIntervalSinceNow] <= 0) return 0;
    usleep(20000);
  }
}
static void sync_run_cycle(BOOL allow_ask, BOOL allow_download, NSDate *deadline) {
  pthread_mutex_lock(&sync_cycle_mutex);
  sync_run_cycle_body(allow_ask, allow_download, deadline);
  pthread_mutex_unlock(&sync_cycle_mutex);
}
static void sync_cancel_retry(void) {
  pthread_mutex_lock(&sync_retry_mutex);
  sync_retry_generation++; sync_retry_scheduled = 0; sync_retry_delay = 2.0;
  pthread_mutex_unlock(&sync_retry_mutex);
}
static void sync_schedule_retry(void) {
  pthread_mutex_lock(&sync_retry_mutex);
  if (sync_quitting || !sync_connected() || sync_retry_scheduled) { pthread_mutex_unlock(&sync_retry_mutex); return; }
  sync_retry_scheduled = 1;
  double delay = sync_retry_delay; if (sync_retry_delay < 300.0) sync_retry_delay *= 2.0;
  unsigned long long gen = ++sync_retry_generation;
  pthread_mutex_unlock(&sync_retry_mutex);
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), sync_queue, ^{
    pthread_mutex_lock(&sync_retry_mutex);
    BOOL go = !sync_quitting && gen == sync_retry_generation;
    if (go) sync_retry_scheduled = 0;
    pthread_mutex_unlock(&sync_retry_mutex);
    if (go && sync_connected()) sync_run_cycle(NO, NO, nil);
  });
}
static void sync_run_manual_cycle(void) { sync_run_cycle(NO, NO, nil); }
static void sync_run_full_cycle(BOOL allow_ask, BOOL allow_download, NSDate *deadline) { sync_run_cycle(allow_ask, allow_download, deadline); }
static void sync_manual_now(void) {
  if (!sync_connected()) { sync_set_status(SyncStatusNotConnected, nil); return; }
  sync_set_status(SyncStatusWorking, nil);
  dispatch_async(sync_queue, ^{ sync_run_manual_cycle(); });
}
/* A new trophy joins the other Mac's at Dropbox, without disturbing the saves' status line. */
void r3_sync_trophy_changed(void) {
  if (!r3_app_mode || sync_quitting || !sync_config_lock || !sync_connected()) return;
  if (atomic_exchange_explicit(&sync_trophy_pending, 1, memory_order_acq_rel)) return;
  dispatch_async(sync_queue, ^{
    atomic_store_explicit(&sync_trophy_pending, 0, memory_order_release);
    if (!sync_quitting && sync_connected()) sync_run_cycle(NO, NO, nil);
  });
}

/* ---------- status, UI refresh, test switches ---------- */
static void sync_set_status(SyncStatusKind kind, NSString *detail) {
  pthread_mutex_lock(&sync_status_mutex);
  int changed = sync_status_kind != kind; sync_status_kind = kind; sync_status_detail = detail;
  pthread_mutex_unlock(&sync_status_mutex);
  if (changed) sync_log(@"status: %@", sync_status_text());
  sync_write_test_status();
  dispatch_async(dispatch_get_main_queue(), ^{ sync_refresh_ui(); });
}
static NSString *sync_status_text(void) {
  SyncStatusKind k; NSString *detail;
  pthread_mutex_lock(&sync_status_mutex); k = sync_status_kind; detail = sync_status_detail; pthread_mutex_unlock(&sync_status_mutex);
  switch (k) {
    case SyncStatusWorking: return sync_localized(@"Syncing…", @"Synchronisation…");
    case SyncStatusNotConnected: return sync_localized(@"Not connected", @"Non connecté");
    case SyncStatusOffline: return sync_localized(@"Offline", @"Hors ligne");
    case SyncStatusNewer: if (sync_start_missed) return sync_localized(@"A newer save is in Dropbox. Dropbox answered too late when the app started: quit the app and open it again to install it.", @"Une sauvegarde plus récente est dans Dropbox. Dropbox a répondu trop tard au démarrage : quittez l'app et rouvrez-la pour l'installer.");
      return sync_localized(@"A newer save is in Dropbox; it will be installed at the next start.", @"Une sauvegarde plus récente est dans Dropbox ; elle sera installée au prochain démarrage.");
    case SyncStatusDifferent: return sync_localized(@"A save is different in Dropbox; decide at the next start.", @"Une sauvegarde diffère dans Dropbox ; à décider au prochain démarrage.");
    case SyncStatusExpired: if (sync_key_missing) return sync_localized(@"This Mac no longer has the Dropbox App key: its folder “Application Support/Rayman 3” was emptied. Open Dropbox Sync in the Rayman 3 menu, choose Disconnect, then connect again.", @"Ce Mac n'a plus la clé de l'app Dropbox : son dossier « Application Support/Rayman 3 » a été vidé. Ouvrez Synchronisation Dropbox dans le menu Rayman 3, choisissez Déconnecter, puis reconnectez-vous.");
      if (sync_missing_scope) return sync_localized(@"The Dropbox app lacks a permission. On its Permissions tab tick files.metadata.read, files.content.read and files.content.write, press Submit, then choose Disconnect here and connect again.", @"Il manque une permission à l'app Dropbox. Dans son onglet Permissions, cochez files.metadata.read, files.content.read et files.content.write, appuyez sur Submit, puis choisissez Déconnecter ici et reconnectez-vous.");
      return sync_localized(@"Dropbox session expired: choose Disconnect, then connect again.", @"La session Dropbox a expiré : choisissez Déconnecter, puis reconnectez-vous.");
    case SyncStatusError: return detail.length ? detail : sync_localized(@"Dropbox error.", @"Erreur Dropbox.");
    case SyncStatusSynced: {
      if (!sync_last_ok) return sync_localized(@"Synchronised", @"Synchronisé");
      NSDateFormatter *f = [NSDateFormatter new]; f.dateFormat = @"HH:mm";
      return [NSString stringWithFormat:sync_localized(@"Synchronised at %@", @"Synchronisé à %@"), [f stringFromDate:sync_last_ok]];
    }
    default: return sync_localized(@"Not connected", @"Non connecté");
  }
}
static void sync_write_test_status(void) {
  const char *p = getenv("R3_SYNC_TEST_STATUS"); if (!p || !*p) return;
  NSString *s = [sync_status_text() stringByAppendingString:@"\n"];
  [s writeToFile:[NSString stringWithUTF8String:p] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}
static void sync_refresh_ui(void) {
  if (!sync_window) return;
  [sync_window refresh];
}
static void sync_show_screen(NSString *screen) {
  if ([screen isEqualToString:@"connected"]) {
    if (!sync_connected()) { sync_last_ok = [NSDate date]; sync_set_status(SyncStatusSynced, nil); }
    else if (sync_status_kind_now() == SyncStatusNone || sync_status_kind_now() == SyncStatusNotConnected) { sync_last_ok = [NSDate date]; sync_set_status(SyncStatusSynced, nil); }
  }
  else if ([screen isEqualToString:@"error"]) sync_set_status(SyncStatusOffline, nil);
  if (!sync_window) sync_window = [R3SyncWindowController new];
  sync_window.testScreen = screen;
  [sync_window open];
}
static void sync_open_test_screen(void) {
  const char *s = getenv("R3_SYNC_TEST_SCREEN"); if (s && *s) sync_show_screen([NSString stringWithUTF8String:s]);
}
static void sync_save_app_key(NSString *key) {
  sync_app_key_cache = key;
  sync_key_missing = 0;
  if (!r3_ini_set(kSyncIni, "Dropbox", "AppKey", key.UTF8String)) sync_log(@"sync.ini could not be written");
}
static void sync_forget_token(void) {
  sync_cancel_retry();
  sync_access = nil; sync_access_expiry = nil; sync_refresh = nil;
  if (!sync_test_mode) sync_kc_delete();
  sync_set_disconnected(YES);
  sync_set_status(SyncStatusNotConnected, nil);
  if (sync_window) { sync_window.testScreen = nil; [sync_window showStep2]; }
}

/* ---------- OAuth: connect, token exchange ---------- */
static NSString *sync_pkce_verifier;
static NSString *sync_pkce_challenge;
static void sync_prepare_auth(NSString *key) {
  sync_pkce_verifier = sync_random_verifier();
  sync_pkce_challenge = sync_challenge(sync_pkce_verifier);
  NSString *url = sync_auth_url(key, sync_pkce_challenge);
  const char *tp = getenv("R3_SYNC_TEST_AUTH_URL");
  if (tp && *tp) [url writeToFile:[NSString stringWithUTF8String:tp] atomically:YES encoding:NSUTF8StringEncoding error:NULL];
  if (!getenv("R3_SYNC_TEST_NOBROWSER")) [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:url]];
}
static NSString *sync_exchange_code(NSString *key, NSString *code, NSString *verifier) {
  if (!code.length) return sync_localized(@"Paste the code Dropbox shows.", @"Collez le code affiché par Dropbox.");
  R3HTTPResult *r = sync_token_request(@{@"code": code, @"grant_type": @"authorization_code", @"code_verifier": verifier ?: @"", @"client_id": key});
  if (!r || r.status != 200) {
    if (r && r.status == 400) {
      id j = sync_json(r); NSString *ec = ([j isKindOfClass:[NSDictionary class]] && [j[@"error"] isKindOfClass:[NSString class]]) ? j[@"error"] : @"";
      if ([ec isEqualToString:@"invalid_client"]) return sync_localized(@"Dropbox did not accept the App key. Go back and check it.", @"Dropbox n'a pas accepté la clé de l'app. Revenez en arrière et vérifiez-la.");
      if ([ec isEqualToString:@"invalid_grant"] || [ec isEqualToString:@"access_denied"]) return sync_localized(@"The code is wrong or has expired. Open the page again and paste a new code.", @"Le code est faux ou a expiré. Rouvrez la page et collez un nouveau code.");
    }
    return sync_localized(@"Could not connect to Dropbox. Check the network and try again.", @"Impossible de se connecter à Dropbox. Vérifiez le réseau et réessayez.");
  }
  id j = sync_json(r); if (![j isKindOfClass:[NSDictionary class]] || ![j[@"access_token"] isKindOfClass:[NSString class]]) return sync_localized(@"Dropbox's answer was not understood.", @"La réponse de Dropbox n'est pas comprise.");
  sync_access = j[@"access_token"];
  NSNumber *ex = j[@"expires_in"]; sync_access_expiry = [NSDate dateWithTimeIntervalSinceNow:(ex ? ex.doubleValue : 14400) - 60];
  if ([j[@"refresh_token"] isKindOfClass:[NSString class]]) {
    sync_refresh = j[@"refresh_token"];
    if (!sync_test_mode) {
      if (sync_kc_store([NSString stringWithFormat:@"%@\n%@", sync_refresh, key]) != errSecSuccess) {
        sync_access = nil; sync_access_expiry = nil; sync_refresh = nil;
        sync_keychain_refused = 1;
        return sync_localized(@"The Keychain would not save the Dropbox token. The app is not connected.", @"Le trousseau n'a pas voulu enregistrer le jeton Dropbox. L'app n'est pas connectée.");
      }
    }
  }
  sync_set_disconnected(NO);
  sync_last_ok = [NSDate date];
  sync_set_status(SyncStatusSynced, nil);
  return nil;
}
static void sync_connect_done(void) {
  if (sync_window) { sync_window.testScreen = nil; [sync_window showConnected]; }
  /* The game is running and holds its own copy in memory: a save installed now would be written over
     at its next save, and that old progress sent to Dropbox. Upload only; the rest waits for the next start. */
  sync_manual_now();
}

@interface R3SyncWindowController ()
- (void)open;
- (void)refresh;
- (void)showStep2;
- (void)showConnected;
- (void)build;
@end
static NSButton *sync_find_button(NSView *v, SEL a) {
  if ([v isKindOfClass:[NSButton class]] && ((NSButton *)v).action == a) return (NSButton *)v;
  for (NSView *c in v.subviews) { NSButton *b = sync_find_button(c, a); if (b) return b; }
  return nil;
}
@implementation R3SyncWindowController
- (void)open {
  if (!self.testScreen) {
    if (sync_connected()) self.screen = 4;
    else if (!self.window.visible || self.screen < 1 || self.screen > 3) self.screen = sync_app_key().length ? 2 : 1;
  }
  if (!self.window) {
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 500, 360)
      styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable) backing:NSBackingStoreBuffered defer:NO];
    w.title = sync_localized(@"Dropbox Sync", @"Synchronisation Dropbox");
    w.releasedWhenClosed = NO; w.delegate = self;
    self.window = w;
  } else [self.window setTitle:sync_localized(@"Dropbox Sync", @"Synchronisation Dropbox")];
  [self build];
  [self.window center];
  [self.window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
}
- (void)showStep2 { self.testScreen = nil; self.screen = 2; [self build]; }
- (void)showConnected { self.testScreen = nil; self.screen = 4; [self build]; }
- (void)refresh { if (self.window && self.screen >= 4) [self build]; }   /* never while the owner is typing */
- (void)windowWillClose:(NSNotification *)n { (void)n; }
- (NSTextField *)label:(NSString *)t font:(NSFont *)f wrap:(BOOL)wrap width:(CGFloat)w {
  NSTextField *l = wrap ? [NSTextField wrappingLabelWithString:t] : [NSTextField labelWithString:t];
  if (f) l.font = f;
  if (wrap && w > 0) { l.preferredMaxLayoutWidth = w; [l.widthAnchor constraintLessThanOrEqualToConstant:w].active = YES; }
  return l;
}
- (NSButton *)button:(NSString *)t action:(SEL)a {
  NSButton *b = [NSButton buttonWithTitle:t target:self action:a]; return b;
}
- (NSStackView *)buttons:(NSArray<NSView *> *)views {
  NSStackView *s = [NSStackView stackViewWithViews:views];
  s.orientation = NSUserInterfaceLayoutOrientationHorizontal; s.spacing = 10; s.alignment = NSLayoutAttributeCenterY;
  return s;
}
- (void)build {
  if (!self.window) return;
  BOOL fr = sync_fr(); (void)fr;
  NSString *screen = self.testScreen;
  if (screen && [screen isEqualToString:@"step1"]) self.screen = 1;
  else if (screen && [screen isEqualToString:@"step2"]) self.screen = 2;
  else if (screen && [screen isEqualToString:@"step3"]) self.screen = 3;
  else if (screen && [screen isEqualToString:@"connected"]) self.screen = 4;
  else if (screen && [screen isEqualToString:@"error"]) self.screen = 5;
  CGFloat W = 460;
  NSFont *title = [NSFont boldSystemFontOfSize:15], *body = [NSFont systemFontOfSize:13], *small = [NSFont systemFontOfSize:11];
  NSMutableArray<NSView *> *v = [NSMutableArray array];
  NSTextField *msg = [self label:self.message ?: @"" font:body wrap:YES width:W];
  self.messageLabel = msg;
  if (self.screen == 1) {
    [v addObject:[self label:sync_localized(@"Connect this Mac to Dropbox", @"Connecter ce Mac à Dropbox") font:title wrap:NO width:0]];
    [v addObject:[self label:sync_localized(@"The app talks to Dropbox itself. The Dropbox program is not needed.\n\nOn the Dropbox page choose:\n• Scoped access\n• App folder\n• the permissions files.metadata.read, files.content.read and files.content.write\n\nthen press Submit. Copy the App key from the app's Settings tab. The App secret is not needed.", @"L'app parle à Dropbox elle-même. Le programme Dropbox n'est pas nécessaire.\n\nSur la page Dropbox choisissez :\n• Accès limité (Scoped access)\n• Dossier d'application (App folder)\n• les permissions files.metadata.read, files.content.read et files.content.write\n\npuis appuyez sur Submit. Copiez la clé de l'app dans l'onglet Settings. Le secret de l'app n'est pas nécessaire.") font:body wrap:YES width:W]];
    [v addObject:[self buttons:@[[self button:sync_localized(@"Open the Dropbox page", @"Ouvrir la page Dropbox") action:@selector(openDevelopers:)], [self button:sync_localized(@"I have an App key", @"J'ai déjà une clé") action:@selector(haveKey:)]]]];
  } else if (self.screen == 2) {
    [v addObject:[self label:sync_localized(@"Dropbox App key", @"Clé de l'app Dropbox") font:title wrap:NO width:0]];
    [v addObject:[self label:sync_localized(@"Paste the App key of your Dropbox app. Spaces at the ends are removed.", @"Collez la clé de l'app de votre application Dropbox. Les espaces aux extrémités sont enlevés.") font:body wrap:YES width:W]];
    NSTextField *k = [NSTextField textFieldWithString:sync_app_key()];
    k.placeholderString = sync_localized(@"App key", @"Clé de l'app"); k.font = body;
    [k.widthAnchor constraintEqualToConstant:W].active = YES; self.keyField = k;
    [v addObject:[self label:sync_localized(@"App key", @"Clé de l'app") font:small wrap:NO width:0]];
    [v addObject:k];
    [v addObject:[self label:sync_localized(@"The App secret is not needed.", @"Le secret de l'app n'est pas nécessaire.") font:small wrap:NO width:0]];
    if (sync_keychain_refused && !self.message.length) msg.stringValue = sync_localized(@"Not connected: the Keychain refused the token. Connect again.", @"Non connecté : le trousseau a refusé le jeton. Reconnectez-vous.");
    [v addObject:[self buttons:@[[self button:sync_localized(@"Back", @"Retour") action:@selector(back:)], [self button:sync_localized(@"Connect", @"Connecter") action:@selector(connectPressed:)]]]];
  } else if (self.screen == 3) {
    [v addObject:[self label:sync_localized(@"Dropbox code", @"Code Dropbox") font:title wrap:NO width:0]];
    [v addObject:[self label:sync_localized(@"A Dropbox page should be open in your browser. Allow the app, copy the code Dropbox shows, and paste it here.", @"Une page Dropbox doit être ouverte dans votre navigateur. Autorisez l'app, copiez le code affiché par Dropbox et collez-le ici.") font:body wrap:YES width:W]];
    NSTextField *cf = [NSTextField textFieldWithString:@""];   /* used once, then worthless: the owner may see it */
    cf.placeholderString = sync_localized(@"Code", @"Code"); cf.font = body;
    [cf.widthAnchor constraintEqualToConstant:W].active = YES; self.codeField = cf;
    [v addObject:[self label:sync_localized(@"Code", @"Code") font:small wrap:NO width:0]];
    [v addObject:cf];
    [v addObject:[self buttons:@[[self button:sync_localized(@"Back", @"Retour") action:@selector(back:)], [self button:sync_localized(@"Open the page again", @"Rouvrir la page") action:@selector(openPageAgain:)], [self button:sync_localized(@"Finish", @"Terminer") action:@selector(finishPressed:)]]]];
  } else {
    if (self.screen == 5) {
      [v addObject:[self label:sync_localized(@"Dropbox Sync", @"Synchronisation Dropbox") font:title wrap:NO width:0]];
      [v addObject:[self label:sync_localized(@"Offline", @"Hors ligne") font:body wrap:YES width:W]];
      [v addObject:[self label:sync_localized(@"The game continues while Dropbox is unavailable. The app will try again.", @"Le jeu continue pendant que Dropbox est indisponible. L'app réessaiera.") font:small wrap:YES width:W]];
      [v addObject:[self buttons:@[[self button:sync_localized(@"Sync Now", @"Synchroniser maintenant") action:@selector(syncNow:)], [self button:sync_localized(@"Disconnect", @"Déconnecter") action:@selector(disconnect:)] ]]];
    } else {
      [v addObject:[self label:sync_localized(@"Dropbox Sync", @"Synchronisation Dropbox") font:title wrap:NO width:0]];
      NSTextField *s = [self label:sync_status_text() font:body wrap:YES width:W]; self.statusLabel = s;
      [v addObject:s];
      [v addObject:[self buttons:@[[self button:sync_localized(@"Sync Now", @"Synchroniser maintenant") action:@selector(syncNow:)], [self button:sync_localized(@"Disconnect", @"Déconnecter") action:@selector(disconnect:)]]]];
    }
  }
  [v addObject:msg];
  NSStackView *root = [NSStackView stackViewWithViews:v];
  root.orientation = NSUserInterfaceLayoutOrientationVertical; root.alignment = NSLayoutAttributeLeading; root.spacing = 10;
  root.edgeInsets = NSEdgeInsetsMake(18, 20, 18, 20); root.translatesAutoresizingMaskIntoConstraints = NO;
  NSView *content = [[NSView alloc] initWithFrame:NSZeroRect]; [content addSubview:root];
  [NSLayoutConstraint activateConstraints:@[
    [root.leadingAnchor constraintEqualToAnchor:content.leadingAnchor], [root.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
    [content.widthAnchor constraintEqualToConstant:W + 40],
    [root.topAnchor constraintEqualToAnchor:content.topAnchor], [root.bottomAnchor constraintEqualToAnchor:content.bottomAnchor]]];
  self.window.contentView = content;
  [content layoutSubtreeIfNeeded]; NSSize fit = content.fittingSize;
  [self.window setContentSize:NSMakeSize(fit.width, fit.height)];
  [self.window.contentView setFrameSize:NSMakeSize(fit.width, fit.height)];
  NSButton *next = sync_find_button(content, self.screen == 2 ? @selector(connectPressed:) : @selector(finishPressed:));
  next.keyEquivalent = @"\r";
  if (self.screen == 2) [self.window makeFirstResponder:self.keyField]; else if (self.screen == 3) [self.window makeFirstResponder:self.codeField];
}
- (void)openDevelopers:(id)sender {
  (void)sender;
  if (!getenv("R3_SYNC_TEST_NOBROWSER")) [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://www.dropbox.com/developers/apps"]];
  self.screen = 2; self.message = nil; [self build];
}
- (void)openPageAgain:(id)sender {
  (void)sender;
  sync_prepare_auth(sync_app_key()); self.message = nil; [self build];
}
- (void)back:(id)sender { (void)sender; self.testScreen = nil; self.screen = self.screen == 3 ? 2 : 1; self.message = nil; [self build]; }
- (void)haveKey:(id)sender { (void)sender; self.testScreen = nil; self.screen = 2; self.message = nil; [self build]; }
- (void)connectPressed:(id)sender {
  (void)sender;
  NSString *key = [self.keyField.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (!key.length) { self.message = sync_localized(@"Enter the App key from the Dropbox page.", @"Entrez la clé de l'app depuis la page Dropbox."); [self build]; return; }
  if (!sync_app_key_valid(key)) { self.message = sync_localized(@"That does not look like a Dropbox App key (8 to 64 letters and numbers).", @"Cela ne ressemble pas à une clé d'app Dropbox (8 à 64 lettres et chiffres)."); [self build]; return; }
  sync_save_app_key(key); self.message = nil;
  sync_prepare_auth(key);
  self.screen = 3; [self build];
}
- (void)finishPressed:(id)sender {
  (void)sender;
  NSString *code = [self.codeField.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (!code.length) { self.message = sync_localized(@"Paste the code Dropbox shows.", @"Collez le code affiché par Dropbox."); [self build]; return; }
  NSString *key = sync_app_key(), *verifier = sync_pkce_verifier;
  self.message = sync_localized(@"Connecting…", @"Connexion…"); [self build];
  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    NSString *err = sync_exchange_code(key, code, verifier);
    dispatch_async(dispatch_get_main_queue(), ^{
      if (err) { self.message = err; [self build]; }
      else {
        self.message = nil;
        sync_connect_done();
      }
    });
  });
}
- (void)syncNow:(id)sender { (void)sender; sync_manual_now(); }
- (void)disconnect:(id)sender {
  (void)sender;
  sync_forget_token();
  self.message = nil; [self build];
}
@end
void r3_sync_open(void) {
  if (!r3_app_mode) return;
  if (!sync_window) sync_window = [R3SyncWindowController new];
  [sync_window open];
}

/* ---------- startup hook and test switches ---------- */
@interface R3SyncWait : NSObject
@property(strong) NSPanel *panel; @property(strong) NSButton *button; @property(strong) NSTextField *label; @property(strong) NSProgressIndicator *bar;
@property(assign) BOOL finished, play;
@end
@implementation R3SyncWait
- (void)skip:(id)sender { (void)sender; if (self.finished) self.play = YES; else sync_skip = 1; self.button.enabled = NO; }
- (void)show {
  NSTextField *l = self.label = [NSTextField wrappingLabelWithString:sync_localized(@"Checking your saves in Dropbox…", @"Vérification de vos sauvegardes dans Dropbox…")];
  l.alignment = NSTextAlignmentCenter; l.selectable = NO; l.preferredMaxLayoutWidth = 320; [l.widthAnchor constraintEqualToConstant:320].active = YES;
  NSProgressIndicator *p = self.bar = [NSProgressIndicator new]; p.style = NSProgressIndicatorStyleBar; p.indeterminate = YES;
  [p.widthAnchor constraintEqualToConstant:320].active = YES; [p startAnimation:nil];
  self.button = [NSButton buttonWithTitle:sync_localized(@"Play without waiting", @"Jouer sans attendre") target:self action:@selector(skip:)];
  NSStackView *v = [NSStackView stackViewWithViews:@[l, p, self.button]];
  v.orientation = NSUserInterfaceLayoutOrientationVertical; v.spacing = 14; v.edgeInsets = NSEdgeInsetsMake(20, 24, 20, 24);
  [v.widthAnchor constraintEqualToConstant:368].active = YES;
  self.panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 368, 130) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
  self.panel.releasedWhenClosed = NO; self.panel.title = @"Rayman 3"; self.panel.contentView = v; [self.panel setContentSize:v.fittingSize];
  [self.panel center]; [self.panel makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES];
}
- (void)tell:(NSString *)t {
  self.finished = YES; self.label.stringValue = t; self.bar.hidden = YES;      /* a stack view closes the gap of a hidden view */
  self.button.title = sync_localized(@"Play", @"Jouer"); self.button.enabled = YES; self.button.keyEquivalent = @"\r";
  NSView *v = self.panel.contentView; [v layoutSubtreeIfNeeded]; [self.panel setContentSize:v.fittingSize];
}
- (void)picture:(const char *)path {
  if (!path || !self.panel) return;
  NSView *v = self.panel.contentView.superview; [v layoutSubtreeIfNeeded]; NSBitmapImageRep *b = [v bitmapImageRepForCachingDisplayInRect:v.bounds]; [v cacheDisplayInRect:v.bounds toBitmapImageRep:b];
  [[b representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithUTF8String:path] atomically:YES];
}
@end
/* One plain sentence: what this start did, or why it did nothing. */
static NSString *sync_start_text(BOOL skipped) {
  NSMutableArray *l = [NSMutableArray array];
  if (sync_got.count) [l addObject:[NSString stringWithFormat:sync_localized(@"✅ Downloaded from Dropbox: %@", @"✅ Reçu de Dropbox : %@"), [sync_got componentsJoinedByString:@", "]]];
  if (sync_sent.count) [l addObject:[NSString stringWithFormat:sync_localized(@"✅ Sent to Dropbox: %@", @"✅ Envoyé vers Dropbox : %@"), [sync_sent componentsJoinedByString:@", "]]];
  if (sync_trophies_got == 1) [l addObject:sync_localized(@"✅ 1 trophy from the other Mac", @"✅ 1 trophée de l'autre Mac")];
  else if (sync_trophies_got > 1) [l addObject:[NSString stringWithFormat:sync_localized(@"✅ %d trophies from the other Mac", @"✅ %d trophées de l'autre Mac"), sync_trophies_got]];
  SyncStatusKind k = sync_status_kind_now();
  if (skipped) [l addObject:sync_localized(@"Dropbox was not checked. You are playing with this Mac's saves.", @"Dropbox n'a pas été vérifié. Vous jouez avec les sauvegardes de ce Mac.")];
  else if (k == SyncStatusOffline) [l addObject:sync_localized(@"⚠️ Dropbox did not answer. You are playing with this Mac's saves.", @"⚠️ Dropbox n'a pas répondu. Vous jouez avec les sauvegardes de ce Mac.")];
  else if (k != SyncStatusSynced) [l addObject:[@"⚠️ " stringByAppendingString:sync_status_text()]];
  else if (!l.count) [l addObject:sync_localized(@"✅ Your saves are up to date.", @"✅ Vos sauvegardes sont à jour.")];
  return [l componentsJoinedByString:@"\n"];
}
/* The game has not started: this is the only moment a save may be installed, so it is worth waiting for a slow
   Dropbox.  Main always waits until the work has stopped; nothing can be installed once this returns. */
static void sync_start_cycle(void) {
  double limit = 30; const char *tl = getenv("R3_SYNC_TEST_START_LIMIT"), *ts = getenv("R3_SYNC_TEST_SKIP_AFTER"), *h = getenv("R3_HIDDEN");
  if (sync_test_mode && tl) limit = atof(tl);
  double click = sync_test_mode && ts ? atof(ts) : 0; const char *shot = sync_test_mode ? getenv("R3_SYNC_TEST_WAIT_SHOT") : NULL; int hidden = h && strcmp(h, "0") && !click && !shot;
  sync_got = [NSMutableArray array]; sync_sent = [NSMutableArray array]; sync_trophies_got = 0; __block BOOL skipped = NO;
  NSDate *t0 = [NSDate date]; __block volatile int done = 0; R3SyncWait *w = [R3SyncWait new];
  sync_log(@"--- start"); sync_set_status(SyncStatusWorking, nil);
  dispatch_async(sync_queue, ^{
    for (;;) {
      sync_run_cycle(YES, YES, [t0 dateByAddingTimeInterval:limit]);
      /* a network that is not up yet (the Mac just woke): try again for a few seconds */
      if (sync_status_kind_now() != SyncStatusOffline || sync_skip || -t0.timeIntervalSinceNow > 4) break;
      usleep(700000);
    }
    sync_start_missed = sync_status_kind_now() == SyncStatusOffline;
    skipped = sync_skip != 0;
    if (sync_start_missed) { sync_skip = 0; sync_cancel_retry(); sync_schedule_retry(); }
    done = 1;
  });
  while (!done) { @autoreleasepool {
    NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05] inMode:NSDefaultRunLoopMode dequeue:YES];
    if (e) [NSApp sendEvent:e];
    double t = -t0.timeIntervalSinceNow;
    if (!hidden && !w.panel) [w show];
    if (click > 0 && t > click && w.button.enabled) {
      [w.button performClick:nil];
    }
  } }
  sync_skip = 0;
  /* Say what happened, long enough to read; "Play" or Return goes on at once. */
  NSString *said = sync_start_text(skipped); sync_log(@"told: %@", [said stringByReplacingOccurrencesOfString:@"\n" withString:@" / "]);
  BOOL plain = !sync_got.count && !sync_sent.count && !sync_trophies_got && sync_status_kind_now() == SyncStatusSynced;
  if (w.panel) {
    [w tell:said]; [w picture:shot];
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:skipped ? 0 : plain ? 1.5 : sync_status_kind_now() == SyncStatusSynced ? 3 : 6];
    while (!w.play && until.timeIntervalSinceNow > 0) { @autoreleasepool {
      NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05] inMode:NSDefaultRunLoopMode dequeue:YES];
      if (e) [NSApp sendEvent:e];
      if (click > 0 && sync_test_mode && -t0.timeIntervalSinceNow > click) [w.button performClick:nil];
    } }
    [w.panel orderOut:nil];
  }
  sync_got = sync_sent = nil;
  sync_log(@"--- the game starts after %.1f s", -t0.timeIntervalSinceNow);
}
/* R3_SYNC_TEST_UI="openDevelopers: key=abc connectPressed: code=xyz finishPressed: wait": presses the real buttons, printing the step after each. */
static void sync_test_ui(void) {
  const char *u = getenv("R3_SYNC_TEST_UI"); if (!u || !sync_test_mode) return;
  r3_sync_open(); fprintf(stderr, "ui: open -> %ld\n", (long)sync_window.screen);
  for (NSString *w in [[NSString stringWithUTF8String:u] componentsSeparatedByString:@" "]) {
    if ([w hasPrefix:@"key="]) sync_window.keyField.stringValue = [w substringFromIndex:4];
    else if ([w hasPrefix:@"code="]) sync_window.codeField.stringValue = [w substringFromIndex:5];
    else if ([w hasPrefix:@"shot="]) {      /* the window drawn into a picture, no screen needed */
      NSView *v = sync_window.window.contentView.superview; NSBitmapImageRep *b = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
      [v cacheDisplayInRect:v.bounds toBitmapImageRep:b];
      [[b representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[w substringFromIndex:5] atomically:YES]; continue;
    } else if (![w isEqualToString:@"wait"]) {
      NSButton *b = sync_find_button(sync_window.window.contentView, NSSelectorFromString(w));
      if (!b) { fprintf(stderr, "ui: %s -> no such button on step %ld\n", w.UTF8String, (long)sync_window.screen); return; }
      [b performClick:nil];
    }
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:[w isEqualToString:@"wait"] ? 2.0 : 0.3]];
    fprintf(stderr, "ui: %s -> %ld %s\n", [w hasPrefix:@"code="] ? "code" : w.UTF8String, (long)sync_window.screen, sync_window.message.UTF8String ?: "");
  }
  fprintf(stderr, "ui: status %s\n", sync_status_text().UTF8String);
}
static void sync_test_connect_from_env(void) {
  const char *kp = getenv("R3_SYNC_TEST_CONNECT_KEY"); if (!kp || !*kp) return;
  NSString *key = [[NSString stringWithUTF8String:kp] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if (!key.length) { sync_set_status(SyncStatusError, sync_localized(@"Enter the App key from the Dropbox page.", @"Entrez la clé de l'app depuis la page Dropbox.")); return; }
  if (!sync_app_key_valid(key)) { sync_set_status(SyncStatusError, sync_localized(@"That does not look like a Dropbox App key (8 to 64 letters and numbers).", @"Cela ne ressemble pas à une clé d'app Dropbox (8 à 64 lettres et chiffres).")); return; }
  sync_save_app_key(key);
  sync_prepare_auth(key);
  const char *cp = getenv("R3_SYNC_TEST_CONNECT_CODE");
  NSString *code = cp ? [NSString stringWithUTF8String:cp] : @"";
  NSString *err = sync_exchange_code(key, code, sync_pkce_verifier);
  if (err) sync_set_status(SyncStatusError, err);
}
static NSString *sync_save_name(const char *path) {
  if (!r3_app_mode || !path || !*path) return nil;
  NSString *p = [[NSString stringWithUTF8String:path] stringByStandardizingPath];
  if (![p.pathExtension.lowercaseString isEqualToString:@"sav"]) return nil;
  if (![[p.stringByDeletingLastPathComponent stringByStandardizingPath] isEqualToString:[sync_local_save_dir() stringByStandardizingPath]]) return nil;
  return p.lastPathComponent;
}
int r3_sync_save_preopen(const char *path) {
  if (!r3_app_mode) return 0;
  NSString *name = sync_save_name(path); if (!name.length) return 0;
  pthread_mutex_lock(&sync_save_mutex);
  if (!sync_open_counts) { sync_open_counts = [NSMutableDictionary dictionary]; sync_gens = [NSMutableDictionary dictionary]; }
  NSNumber *n = sync_open_counts[name];
  sync_open_counts[name] = @(n.integerValue + 1);
  pthread_mutex_unlock(&sync_save_mutex);
  return 1;
}
void r3_sync_save_open_failed(const char *path) {
  if (!r3_app_mode) return;
  NSString *name = sync_save_name(path); if (!name.length) return;
  pthread_mutex_lock(&sync_save_mutex);
  NSNumber *n = sync_open_counts[name];
  if (n.integerValue > 0) {
    if (n.integerValue == 1) [sync_open_counts removeObjectForKey:name];
    else sync_open_counts[name] = @(n.integerValue - 1);
  }
  pthread_mutex_unlock(&sync_save_mutex);
}
void r3_sync_save_closed(const char *path) {
  if (!r3_app_mode) return;
  NSString *name = sync_save_name(path); if (!name.length) return;
  sync_config_init();
  unsigned long long gen = 0; BOOL schedule = NO;
  pthread_mutex_lock(&sync_save_mutex);
  NSNumber *n = sync_open_counts[name];
  if (n.integerValue > 0) {
    if (n.integerValue == 1) [sync_open_counts removeObjectForKey:name];
    else sync_open_counts[name] = @(n.integerValue - 1);
    gen = [sync_gens[name] unsignedLongLongValue] + 1; sync_gens[name] = @(gen);
    NSNumber *left = sync_open_counts[name];
    if (!left || left.integerValue == 0) schedule = YES;
  }
  pthread_mutex_unlock(&sync_save_mutex);
  if (!schedule) return;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)), sync_queue, ^{
    pthread_mutex_lock(&sync_save_mutex);
    NSNumber *left = sync_open_counts[name]; NSNumber *g = sync_gens[name];
    BOOL ok = (!left || left.integerValue == 0) && g.unsignedLongLongValue == gen;
    pthread_mutex_unlock(&sync_save_mutex);
    if (ok && !sync_quitting && sync_connected()) sync_run_cycle(NO, NO, nil);
  });
}
void r3_sync_start(void) {
  if (!r3_app_mode) return;
  @autoreleasepool {
    sync_config_init();
    sync_load_refresh();
    if (sync_keychain_refused && !sync_connected()) sync_set_status(SyncStatusNotConnected, nil);
    if (sync_test_invalid) sync_set_status(SyncStatusError, sync_localized(@"The test server must be at 127.0.0.1.", @"Le serveur de test doit être à 127.0.0.1."));
    sync_test_connect_from_env();
    sync_open_test_screen();
    sync_test_ui();
    const char *run = getenv("R3_SYNC_TEST_RUN");
    BOOL testHook = run || getenv("R3_SYNC_TEST_SCREEN") || getenv("R3_SYNC_TEST_UI") || getenv("R3_SYNC_TEST_CONNECT_KEY");
    if (!testHook && sync_connected()) sync_start_cycle();
    if (run && !strcmp(run, "manual")) sync_run_manual_cycle();
    else if (run && !strcmp(run, "full")) sync_run_full_cycle(YES, YES, nil);
    else if (run && !strcmp(run, "background")) sync_run_full_cycle(NO, NO, nil);
    const char *bw = getenv("R3_SYNC_TEST_BEFORE_WRITE_WAIT");
    if (bw && *bw) { double secs = atof(bw); if (secs > 0) usleep((useconds_t)(secs * 1000000.0)); }
    const char *wn = getenv("R3_SYNC_TEST_WRITE");
    if (wn && *wn) {
      NSString *name = [NSString stringWithUTF8String:wn];
      NSString *dir = sync_local_save_dir();
      NSString *p = [dir stringByAppendingPathComponent:name];
      NSData *d = nil;
      const char *wd = getenv("R3_SYNC_TEST_WRITE_DATA");
      const char *wf = getenv("R3_SYNC_TEST_WRITE_FILE");
      if (wf && *wf) d = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:wf]];
      else if (wd) d = [[NSString stringWithUTF8String:wd] dataUsingEncoding:NSUTF8StringEncoding];
      if (d) {
        r3_sync_save_preopen(p.UTF8String);
        [d writeToFile:p atomically:NO];
        r3_sync_save_closed(p.UTF8String);
      }
    }
    const char *ws = getenv("R3_SYNC_TEST_WAIT");
    if (ws && *ws) { double secs = atof(ws); if (secs > 0) usleep((useconds_t)(secs * 1000000.0)); }
    if (getenv("R3_SYNC_TEST_QUIT")) { r3_sync_finish(); exit(0); }
    if (getenv("R3_SYNC_OPEN")) r3_sync_open();
    if (getenv("R3_SYNC_TEST_SCREEN") && !sync_window) r3_sync_open();
    if (getenv("R3_SYNC_TEST_EXIT")) { sync_write_test_status(); exit(0); }
  }
}
void r3_sync_finish(void) {
  if (!r3_app_mode) return;
  @autoreleasepool {
    sync_config_init();
    sync_quitting = 1;
    if (sync_connected()) {
      NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:4.7];
      if (sync_cycle_lock_until(deadline)) {
        sync_run_cycle_body(NO, NO, deadline);
        pthread_mutex_unlock(&sync_cycle_mutex);
      }
    }
  }
  r3_trophies_finish();
}
