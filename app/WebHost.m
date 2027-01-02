// Plays the part of Valve's "Steam Helper": talks to chromehtml.dylib over its own shared memory streams and has WebKit show Steam's pages, where the
// page side is steam-web.js. So neither Valve's helper nor its Chromium is needed, and the pages' scripts run compiled, in a process of iOS's.
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>
#include "BrowserView.h"
#include "WebServer.h"
#import <objc/runtime.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>

extern void probe_log(const char *fmt, ...);
extern bool shell_development(void), shell_standalone(void);
extern void *valve_at(const char *library, uint64_t offset);  // ValveLoad.m
extern NSString *steam_page_script(void);                     // CefHost.m
extern bool steam_page_said(const char *text, size_t n);
extern void steam_page_seen(void);
extern void menu_pad_start(void), menu_pad_analog(bool on);   // MenuPad.m
static void (*helper_begins)(void), (*helper_ended)(void);      // MacIpc.m, in a library that comes later
static pid_t (*helper_number)(void);
static int (*Zonnect)(int fd, const struct sockaddr *a, socklen_t n);  // MacIpc.m, in a library that comes later

// Steam's side of the streams

// The CSharedMemStream functions in chromehtml.dylib, the same in clients 1797451042 to 1797911173
enum { STREAM_CTOR = 0x532f0, STREAM_GET = 0x535f4, STREAM_PUT = 0x53a54, STREAM_WAIT = 0x539d8 };
enum { STREAM_SIZE = 352, STREAM_READY = 328 };
enum { OPEN_OR_CREATE = 0, CREATE = 1 };
static void (*stream_ctor)(void *, const char *, uint32_t size, uint32_t timeout, uint32_t chunk, int mode);
static uint32_t (*stream_get)(void *, void *, uint32_t), (*stream_put)(void *, const void *, uint32_t);
static bool (*stream_wait)(void *, bool forever, uint32_t timeout);

static void *open_stream(const char *name, uint32_t size, uint32_t timeout, int mode) {
    char *s = calloc(1, STREAM_SIZE);
    stream_ctor(s, name, size, timeout, 0, mode);
    if (!s[STREAM_READY]) { probe_log("web: stream %s did not open", name); return NULL; }
    return s;
}
static _Atomic int life;  // counts how often WebKit has ended the page's process
static bool read_all(void *s, void *to, uint32_t n, int until) {
    for (char *p = to; n;) {
        if (until >= 0 && until != life) return false;
        if (!stream_wait(s, until < 0, 1000)) continue;
        uint32_t got = stream_get(s, p, n);
        if (got > n) return false;
        p += got; n -= got;
    }
    return true;
}
static void *to_steam;
static dispatch_queue_t sending;  // Steam may be slow to read, and the main thread must not wait for it
static void send_to_steam(int cmd, uint32_t browser, NSData *body) {
    dispatch_async(sending, ^{
        if (!to_steam || !body) return;
        uint32_t head[3] = {(uint32_t)body.length, (uint32_t)cmd, browser};
        NSMutableData *m = [NSMutableData dataWithBytes:head length:sizeof head];
        [m appendData:body];
        uint32_t put = stream_put(to_steam, m.bytes, (uint32_t)m.length);
        if (put != m.length) probe_log("web: only %u of %zu bytes sent", put, (size_t)m.length);
    });
}

static NSString *const HOST = @"steamloopback.host";  // where Steam's pages must come from, see WebServer.m

@interface WebHost : NSObject <WKScriptMessageHandler, WKNavigationDelegate>
@end
// In Steam's own browser a list does not go past its end and spring back.
// WebKit makes these views as the page needs them, and may set them up again, so this is done at every touch.
// Returns whether something in it is still gliding.
bool scroll_as_steam(UIView *in) {
    bool gliding = false;
    if ([in isKindOfClass:UIScrollView.class]) {
        ((UIScrollView *)in).bounces = NO;
        gliding = ((UIScrollView *)in).decelerating;
    }
    for (UIView *v in in.subviews) gliding |= scroll_as_steam(v);
    return gliding;
}
// Steam's pages. A touch where they leave a web site uncovered is for the site, which is the next view down.
@interface SteamPages : WKWebView
@end
@implementation SteamPages
- (UIView *)hitTest:(CGPoint)p withEvent:(UIEvent *)e {
    if (browser_view_at([self convertPoint:p toView:self.superview])) return nil;
    if (!self.isFirstResponder) [self becomeFirstResponder];  // as after a tap on a web site. Without it the page marks nothing as focused
    // This touch stops it, and is no tap. The page can't tell: it hears of the movement late.
    if (scroll_as_steam(self)) [self evaluateJavaScript:@"window.__stops?.()" completionHandler:nil];
    return [super hitTest:p withEvent:e];
}
@end
static WebHost *host;
static WKWebView *view;
static NSString *steam;
static NSMutableArray *waiting;  // messages of Steam's for the page
static bool page_ready;
// Steam's screen is wider than the phone's, and what it is in is shown smaller. WebKit draws for the phone's density, so the view has the size that is seen
// and the page is zoomed out in it: at full size every layer would be 45 MB, and iOS ends the page's process at 2 GB.
static CGSize page_size;
static CGFloat page_scale;

// Main thread: everything that came since the last time goes in one call
static void deliver(void) {
    if (!page_ready || !waiting.count) return;
    NSData *json = [NSJSONSerialization dataWithJSONObject:waiting options:0 error:nil];
    [waiting removeAllObjects];
    [view evaluateJavaScript:[NSString stringWithFormat:@"__host(%@)", [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding]]
           completionHandler:^(id r, NSError *e) { if (e) probe_log("web: %s", e.description.UTF8String); }];
}
static void *read_loop(void *from) {
    pthread_setname_np("Web messages");
    int mine = life;
    for (;;) @autoreleasepool {
        uint32_t head[3];
        if (!read_all(from, head, sizeof head, mine)) return NULL;
        if (head[0] > 128u << 20) { probe_log("web: a message of %u bytes, stopping", head[0]); return NULL; }
        NSMutableData *d = [NSMutableData dataWithLength:head[0]];
        if (!read_all(from, d.mutableBytes, head[0], mine)) return NULL;
        NSArray *m = @[@(head[1]), @(head[2]), [d base64EncodedStringWithOptions:0]];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (mine != life) return;
            [waiting addObject:m];
            if (waiting.count == 1) dispatch_async(dispatch_get_main_queue(), ^{ deliver(); });
        });
    }
}
static void *serve(void *unused) {
    pthread_setname_np("Web helper");
    char name[128];
    snprintf(name, sizeof name, "SteamChrome_MasterStream_uid%d_spid%u", getuid(), getpid());
    void *master = open_stream(name, 8192, 500, CREATE);
    if (!master) return NULL;
    probe_log("web: waiting for Steam");
    for (int n = 0;; n++) {
        struct { uint32_t cmd, version, pid; char reply[64]; } hello;
        struct { uint32_t cmd, pid; char stream[64]; } answer = {2, (uint32_t)helper_number(), {0}};
        _Static_assert(sizeof hello == 76 && sizeof answer == 72, "Valve's layout");
        // 1 is a greeting. 4, which has nothing after it, tells a helper to end: Steam says that before it starts another.
        read_all(master, &hello.cmd, sizeof hello.cmd, -1);
        if (hello.cmd != 1) { probe_log("web: Steam says %u", hello.cmd); continue; }
        read_all(master, &hello.version, sizeof hello - sizeof hello.cmd, -1);
        hello.reply[63] = 0;
        probe_log("web: Steam connected (%u, %u)", hello.cmd, hello.version);
        snprintf(answer.stream, sizeof answer.stream, "SteamChrome_%u_%d", getpid(), n);
        char out[80], in[80];
        snprintf(out, sizeof out, "%s_server", answer.stream); snprintf(in, sizeof in, "%s_client", answer.stream);
        void *o = open_stream(out, 26214400, 1000, OPEN_OR_CREATE), *i = open_stream(in, 26214400, 1000, OPEN_OR_CREATE);
        void *reply = open_stream(hello.reply, 8192, 500, OPEN_OR_CREATE);
        if (!o || !i || !reply) return NULL;
        dispatch_sync(sending, ^{ to_steam = o; });
        stream_put(reply, &answer, sizeof answer);
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a); pthread_attr_setstacksize(&a, 4 << 20);
        pthread_create(&t, &a, read_loop, i);
    }
}

// WebKit refuses ws:// to this device from an https page, and Steam's ports are only inside the app (MacIpc.m), so its connections are made here.
static void tell(NSNumber *n, NSString *kind, NSData *data) {
    NSString *js = [NSString stringWithFormat:@"__ws(%d,'%@','%@')", n.intValue, kind, data ? [data base64EncodedStringWithOptions:0] : @""];
    dispatch_async(dispatch_get_main_queue(), ^{ [view evaluateJavaScript:js completionHandler:nil]; });
}
static bool all_in(int fd, void *to, size_t n) {
    for (char *p = to; n;) {
        ssize_t r = recv(fd, p, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r; n -= r;
    }
    return true;
}
static bool all_out(int fd, const void *from, size_t n) {
    for (const char *p = from; n;) {
        ssize_t r = send(fd, p, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r; n -= r;
    }
    return true;
}
@interface Socket : NSObject
@end
@implementation Socket {
    NSNumber *number;
    int fd;
    dispatch_queue_t out;
    bool closed;
}
- (instancetype)initWithNumber:(NSNumber *)n url:(NSURL *)u {
    self = [super init];
    number = n; fd = -1;
    out = dispatch_queue_create("web socket", DISPATCH_QUEUE_SERIAL);
    [NSThread detachNewThreadWithBlock:^{ [self run:u]; }];
    return self;
}
- (bool)open:(NSURL *)u {
    struct sockaddr_in a = {.sin_len = sizeof a, .sin_family = AF_INET, .sin_port = htons(u.port.intValue), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (s < 0) return false;
    if (Zonnect(s, (struct sockaddr *)&a, sizeof a)) { close(s); return false; }
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    fd = s;
    uint8_t key[16];
    arc4random_buf(key, sizeof key);
    NSString *path = [u.absoluteString substringFromIndex:[u.absoluteString rangeOfString:@"/" options:0 range:NSMakeRange(5, u.absoluteString.length - 5)].location];
    NSData *ask = [[NSString stringWithFormat:@"GET %@ HTTP/1.1\r\nHost: %@:%@\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nOrigin: https://%@\r\n"
                    @"Sec-WebSocket-Key: %@\r\nSec-WebSocket-Version: 13\r\n\r\n", path, u.host, u.port, HOST,
                    [[NSData dataWithBytes:key length:sizeof key] base64EncodedStringWithOptions:0]] dataUsingEncoding:NSUTF8StringEncoding];
    if (!all_out(fd, ask.bytes, ask.length)) return false;
    char head[4096];
    size_t n = 0;
    while (n < sizeof head - 1 && all_in(fd, head + n, 1))
        if (++n >= 4 && !memcmp(head + n - 4, "\r\n\r\n", 4)) break;
    head[n] = 0;
    if (strncmp(head, "HTTP/1.1 101", 12)) { probe_log("web: a port answered %.60s", head); return false; }
    return true;
}
- (void)run:(NSURL *)u {
    pthread_setname_np("Web socket");
    if ([self open:u]) {
        tell(number, @"open", nil);
        NSMutableData *whole = nil;
        int kind = 0;
        for (bool on = true; on;) @autoreleasepool {
            uint8_t h[2], more[8];
            if (!all_in(fd, h, 2)) break;
            uint64_t n = h[1] & 127;
            int longer = n == 126 ? 2 : n == 127 ? 8 : 0;
            if (longer) {
                if (!all_in(fd, more, longer)) break;
                n = 0;
                for (int i = 0; i < longer; i++) n = n << 8 | more[i];
            }
            if (h[1] & 128 || n > 256u << 20) break;  // a server does not mask
            NSMutableData *d = [NSMutableData dataWithLength:n];
            if (!all_in(fd, d.mutableBytes, n)) break;
            switch (h[0] & 15) {
                case 8: on = false; break;
                case 9: [self frame:10 data:d]; break;
                case 10: break;
                default:
                    if (h[0] & 15) { kind = h[0] & 15; whole = d; } else [whole appendData:d];
                    if (h[0] & 128) { tell(number, kind == 1 ? @"text" : @"data", whole); whole = nil; }
            }
        }
    } else probe_log("web: no connection to %s", u.absoluteString.UTF8String);
    tell(number, @"close", nil);
    [self close];
}
- (void)frame:(int)kind data:(NSData *)d {
    dispatch_async(out, ^{
        if (self->closed || self->fd < 0) return;
        uint8_t h[14] = {128 | kind};
        uint64_t n = d.length;
        size_t at = 2;
        if (n < 126) h[1] = 128 | n;
        else if (n < 65536) { h[1] = 128 | 126; h[2] = n >> 8; h[3] = n; at = 4; }
        else { h[1] = 128 | 127; for (int i = 0; i < 8; i++) h[2 + i] = n >> (56 - 8 * i); at = 10; }
        NSMutableData *m = [NSMutableData dataWithBytes:h length:at + 4];  // a mask of 0: nothing between the two could mistake the data
        if (d) [m appendData:d];
        all_out(self->fd, m.bytes, m.length);
    });
}
- (void)close {
    dispatch_async(out, ^{
        if (self->closed) return;
        self->closed = true;
        if (self->fd >= 0) shutdown(self->fd, SHUT_RDWR);
    });
}
- (void)dealloc { if (fd >= 0) close(fd); }
@end

static bool over_game;
static NSArray *night_colour;
void web_host_over(bool on), web_host_night(NSArray *colour);
@implementation WebHost {
    NSString *base;
    NSArray<NSDictionary *> *routes;
    NSMutableDictionary<NSNumber *, Socket *> *sockets;
}
- (instancetype)init {
    self = [super init];
    sockets = [NSMutableDictionary new];
    return self;
}
- (void)open { [view loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"https://steamloopback.host/__outer.html"]]]; }
// iOS ends the process of a page that needs too much memory. For Steam its helper has ended then, and it starts another.
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)w {
    probe_log("web: the page's process ended");
    life++;
    page_ready = false;
    [waiting removeAllObjects];
    for (Socket *s in sockets.allValues) [s close];
    [sockets removeAllObjects];
    browser_views_end();
    dispatch_async(sending, ^{ to_steam = NULL; });
    helper_ended();
}
- (void)userContentController:(WKUserContentController *)c didReceiveScriptMessage:(WKScriptMessage *)m {
    NSDictionary *b = m.body;
    if (![m.frameInfo.securityOrigin.host isEqual:HOST] || ![b isKindOfClass:NSDictionary.class]) return;
    if (b[@"log"]) probe_log("page: %s", [b[@"log"] description].UTF8String);
    else if (b[@"said"]) { const char *s = [b[@"said"] description].UTF8String; steam_page_said(s, strlen(s)); }
    else if (b[@"seen"]) {
        steam_page_seen();
        // Not before: two first connections to Steam at the same moment, this one and its own, can leave its own without an engine, and Steam ends.
        static dispatch_once_t once;
        dispatch_once(&once, ^{ menu_pad_start(); });
    }
    else if (b[@"view"]) browser_view_do(b);
    else if (b[@"cookie"]) { NSArray *k = b[@"cookie"]; browser_view_cookie(k[0], k[1], k[2], k[3], [k[4] unsignedIntValue], [k[5] boolValue], [k[6] boolValue]); }
    else if (b[@"analog"]) menu_pad_analog([b[@"analog"] boolValue]);
    else if (b[@"ready"]) { probe_log("web: page ready"); page_ready = true; [view becomeFirstResponder]; deliver(); web_host_over(over_game); web_host_night(night_colour); }
    else if (b[@"routes"]) {
        base = b[@"base"]; routes = b[@"routes"];
        probe_log("web: pages come from %s, %d routes", base.UTF8String, (int)routes.count);
    }
    else if (b[@"ws"]) [self socket:b[@"ws"] message:b];
    else if (b[@"cmd"]) send_to_steam([b[@"cmd"] intValue], [b[@"browser"] unsignedIntValue], [[NSData alloc] initWithBase64EncodedString:b[@"body"] options:0]);
}

- (void)socket:(NSNumber *)n message:(NSDictionary *)b {
    if (![n isKindOfClass:NSNumber.class]) return;
    if (b[@"open"]) {
        NSURL *u = [NSURL URLWithString:b[@"open"]];
        if (![u.scheme isEqual:@"ws"] || !([u.host isEqual:@"127.0.0.1"] || [u.host isEqual:@"localhost"])) { tell(n, @"close", nil); return; }
        sockets[n] = [[Socket alloc] initWithNumber:n url:u];
    } else if (b[@"data"]) {
        [sockets[n] frame:[b[@"text"] boolValue] ? 1 : 2 data:[[NSData alloc] initWithBase64EncodedString:b[@"data"] options:0]];
    } else {
        [sockets[n] close];
        [sockets removeObjectForKey:n];
    }
}

// Steam says which folder answers for which address
- (NSString *)fileFor:(NSString *)path remote:(NSString **)remote {
    NSString *best = nil, *file = [(base ?: [steam stringByAppendingPathComponent:@"steamui"]) stringByAppendingPathComponent:path];
    NSFileManager *fm = NSFileManager.defaultManager;
    for (NSDictionary *r in routes) {
        NSString *u = [r[@"url"] hasPrefix:@"/"] ? r[@"url"] : [@"/" stringByAppendingString:r[@"url"]];
        if (![path hasPrefix:u] || u.length <= best.length) continue;
        best = u;
        NSString *rest = [path substringFromIndex:u.length], *spare = r[@"spare"], *far = r[@"remote"];
        BOOL folder = NO, there = [fm fileExistsAtPath:r[@"path"] isDirectory:&folder];
        file = there && !folder ? r[@"path"] : [r[@"path"] stringByAppendingPathComponent:rest];
        if (spare.length && ![fm fileExistsAtPath:file]) file = [spare stringByAppendingPathComponent:rest];
        *remote = far.length ? [far stringByAppendingString:rest] : nil;
    }
    return [path.pathComponents containsObject:@".."] ? nil : file.stringByStandardizingPath;
}
// Any thread
- (void)answer:(NSString *)path with:(void (^)(NSString *type, NSData *body))with {
    static NSDictionary *kinds;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ kinds = @{@"js": @"text/javascript", @"css": @"text/css", @"html": @"text/html; charset=utf-8", @"svg": @"image/svg+xml",
        @"png": @"image/png", @"jpg": @"image/jpeg", @"gif": @"image/gif", @"webp": @"image/webp", @"json": @"application/json",
        @"ttf": @"font/ttf", @"woff2": @"font/woff2", @"wav": @"audio/wav", @"webm": @"video/webm", @"mp4": @"video/mp4"}; });
    if ([path isEqual:@"/__outer.html"]) {
        with(kinds[@"html"], [[NSString stringWithFormat:@"<!doctype html><meta name=viewport content='width=%.0f,initial-scale=%.5f,minimum-scale=%.5f,"
            "maximum-scale=%.5f,user-scalable=no'><body style='margin:0;background:#000'>", page_size.width, page_scale, page_scale, page_scale] dataUsingEncoding:NSUTF8StringEncoding]);
        return;
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *remote = nil, *file = [self fileFor:path remote:&remote], *type = kinds[file.pathExtension.lowercaseString] ?: @"application/octet-stream";
        BOOL ours = [file hasPrefix:[NSHomeDirectory().stringByStandardizingPath stringByAppendingString:@"/"]];
        NSData *d = ours ? [NSData dataWithContentsOfFile:file options:NSDataReadingMappedIfSafe error:nil] : nil;
        if (d || !remote) {
            if (!d) probe_log("web: no file for %s", path.UTF8String);
            with(type, d);
            return;
        }
        // Pictures Steam keeps on its servers are saved where Steam looks for them.
        [[NSURLSession.sharedSession dataTaskWithURL:[NSURL URLWithString:remote] completionHandler:^(NSData *got, NSURLResponse *r, NSError *e) {
            NSData *good = [r isKindOfClass:NSHTTPURLResponse.class] && [(NSHTTPURLResponse *)r statusCode] == 200 ? got : nil;
            if (good && ours) {
                [NSFileManager.defaultManager createDirectoryAtPath:file.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
                [good writeToFile:file atomically:YES];
            }
            with(type, good);
        }] resume];
    });
}
- (void)webView:(WKWebView *)w didReceiveAuthenticationChallenge:(NSURLAuthenticationChallenge *)asked completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))then {
    bool ours = [asked.protectionSpace.authenticationMethod isEqual:NSURLAuthenticationMethodServerTrust] && web_server_trusted(asked);
    static int said;
    if (said++ < 10) probe_log("web: asked about %s (%s): %s", asked.protectionSpace.host.UTF8String, asked.protectionSpace.authenticationMethod.UTF8String, ours ? "this app's own" : "not ours");
    if (ours)
        then(NSURLSessionAuthChallengeUseCredential, [NSURLCredential credentialForTrust:asked.protectionSpace.serverTrust]);
    else then(NSURLSessionAuthChallengePerformDefaultHandling, nil);
}
- (void)webView:(WKWebView *)w didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e { probe_log("web: page failed: %s", e.localizedDescription.UTF8String); }
@end

__asm__(".section __TEXT,__const\n.globl _steam_web_js\n_steam_web_js:\n.incbin \"app/steam-web.js\"\n.byte 0\n.text\n");
extern const char steam_web_js[];

static void call(NSString *function, NSArray *with) {
    NSData *text = [NSJSONSerialization dataWithJSONObject:with options:0 error:nil];
    NSString *js = [NSString stringWithFormat:@"%@(...%@)", function, [[NSString alloc] initWithData:text encoding:NSUTF8StringEncoding]];
    dispatch_async(dispatch_get_main_queue(), ^{ [view evaluateJavaScript:[js stringByAppendingString:@";0"] completionHandler:nil]; });
}
// Any thread, as cef_host_type
void web_host_type(int code, const char *name, const char *text) {
    NSString *t = text ? @(text) : nil, *key = name ? @(name) : t;
    if (key) call(@"__type", @[@(code), key, t ?: @""]);
}
// Main thread: whether a game shows through where Steam paints nothing
void web_host_over(bool on) { over_game = on; call(@"__over", @[@(on)]); }
// Main thread: what night mode leaves of red, green and blue, or nothing
void web_host_night(NSArray *colour) { night_colour = colour; call(@"__night", @[colour ?: NSNull.null]); }
// Any thread: a controller, one of its actions, whether that is pressed, and for a stick where it is
void web_host_pad(NSArray *message) { call(@"__controller", message); }
// Any thread: runs a script in Steam's own page
void web_host_run(const char *script) {
    call(@"__run", @[@(script)]);
}

// Called when Steam starts its helper
void web_host_start(UIView *in, NSString *folder) {
    static bool started;
    if (started) {
        probe_log("web: starting again");
        helper_begins();
        dispatch_async(dispatch_get_main_queue(), ^{ [host open]; });
        return;
    }
    started = true;
    *(void **)&stream_ctor = valve_at("chromehtml.dylib", STREAM_CTOR);
    *(void **)&stream_get = valve_at("chromehtml.dylib", STREAM_GET);
    *(void **)&stream_put = valve_at("chromehtml.dylib", STREAM_PUT);
    *(void **)&stream_wait = valve_at("chromehtml.dylib", STREAM_WAIT);
    *(void **)&Zonnect = dlsym(RTLD_DEFAULT, "Zonnect");
    *(void **)&helper_begins = dlsym(RTLD_DEFAULT, "helper_begins"); *(void **)&helper_ended = dlsym(RTLD_DEFAULT, "helper_ended"); *(void **)&helper_number = dlsym(RTLD_DEFAULT, "helper_number");
    if (!helper_begins || !helper_ended || !helper_number || !Zonnect || !stream_ctor || !stream_get || !stream_put || !stream_wait) { probe_log("web: no streams"); return; }
    helper_begins();
    steam = folder;
    sending = dispatch_queue_create("web to steam", DISPATCH_QUEUE_SERIAL);
    dispatch_async(dispatch_get_main_queue(), ^{
        waiting = [NSMutableArray new];
        host = [WebHost new];
        WKWebViewConfiguration *c = [WKWebViewConfiguration new];
        c.allowsInlineMediaPlayback = YES; c.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
        c.websiteDataStore = WKWebsiteDataStore.defaultDataStore;
        c.preferences.textInteractionEnabled = NO;  // text that iOS marks for copying takes every touch after it
        [c.userContentController addScriptMessageHandler:host name:@"host"];
        // Development only: a newer page side in Documents goes before the app's own.
        NSString *documents = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES)[0];
        NSString *side = (shell_development() ? [NSString stringWithContentsOfFile:[documents stringByAppendingPathComponent:@"dev/steam-web.js"] encoding:NSUTF8StringEncoding error:nil] : nil) ?: @(steam_web_js);
        NSData *own = [NSJSONSerialization dataWithJSONObject:@[steam_page_script()] options:0 error:nil];
        NSString *before = [NSString stringWithFormat:@"window.__own=%@[0];window.__restricted=%d;", [[NSString alloc] initWithData:own encoding:NSUTF8StringEncoding], shell_standalone()];
        [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:before injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
        [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:side injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:NO]];
        CGSize s = UIScreen.mainScreen.bounds.size;
        page_size = in.bounds.size;
        page_scale = MIN(MAX(s.width, s.height) / page_size.width, MIN(s.width, s.height) / page_size.height);
        view = [[SteamPages alloc] initWithFrame:CGRectMake(0, 0, page_size.width * page_scale, page_size.height * page_scale) configuration:c];
        view.transform = CGAffineTransformMakeScale(1 / page_scale, 1 / page_scale);
        view.center = CGPointMake(page_size.width / 2, page_size.height / 2);
        view.opaque = NO; view.backgroundColor = UIColor.clearColor;
        view.scrollView.scrollEnabled = NO; view.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
        view.navigationDelegate = host;
        if (@available(iOS 16.4, *)) view.inspectable = shell_development();
        [in addSubview:view];
        browser_views_start(in, view, page_scale, call);
        // Development only: Documents/dev/web-run.js runs in Steam's own page, once, and its answer goes to the log.
        NSString *script = [documents stringByAppendingPathComponent:@"dev/web-run.js"];
        if (shell_development() && [NSFileManager.defaultManager fileExistsAtPath:script.stringByDeletingLastPathComponent])
            [NSTimer scheduledTimerWithTimeInterval:.5 repeats:YES block:^(NSTimer *t) {
                NSString *text = [NSString stringWithContentsOfFile:script encoding:NSUTF8StringEncoding error:nil];
                if (!text.length || unlink(script.fileSystemRepresentation)) return;
                [view callAsyncJavaScript:@"return await __try(code)" arguments:@{@"code": text} inFrame:nil inContentWorld:WKContentWorld.pageWorld
                        completionHandler:^(id r, NSError *e) { probe_log("script: %s", [e ?: r ?: @"nothing" description].UTF8String); }];
            }];
        web_server_start(c.websiteDataStore, ^(NSString *path, void (^with)(NSString *, NSData *)) { [host answer:path with:with]; }, ^(bool good) {
            if (good) [host open];
        });
    });
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a); pthread_attr_setstacksize(&a, 4 << 20);
    pthread_create(&t, &a, serve, NULL);
}
