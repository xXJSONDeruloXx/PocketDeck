// The store and the other web sites inside Steam's pages: what SteamClient.BrowserView gives in Valve's helper. Sites refuse to be framed, so each is
// a web view of its own, under the one with Steam's pages, which leave their place clear (Steam calls that an underlay). The page side is steam-web.js.
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>
#include "BrowserView.h"

extern void probe_log(const char *fmt, ...);
extern bool shell_development(void), shell_standalone(void);

static NSMutableDictionary<NSNumber *, BrowserView *> *views;
static UIView *parent;
static WKWebView *cover;  // Steam's pages
static CGFloat page_scale;
static void (*to_page)(NSString *function, NSArray *with);
static NSSet<NSString *> *trusted;

__asm__(".section __TEXT,__const\n.globl _site_js\n_site_js:\n.incbin \"app/site.js\"\n.byte 0\n.text\n");
extern const char site_js[];

@interface SitePages : WKWebView
@end
@implementation SitePages
- (UIView *)hitTest:(CGPoint)p withEvent:(UIEvent *)e {
    scroll_as_steam(self);
    return [super hitTest:p withEvent:e];
}
@end

@interface BrowserView () <WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler>
@end
@implementation BrowserView {
    NSNumber *number;
    WKWebView *web;
    NSString *first;         // the address it was made with, which Steam wants to see at the bottom of the history
    NSData *holes;           // for each cell of a grid over the view, whether nothing of Steam's is over it
    int columns;
    NSMutableDictionary<NSString *, NSString *> *headers;
    void (^answer)(bool);    // for the question the page is asking
    bool failed;
    CGFloat page_width;      // of the page, in its own pixels
}

static NSString *json(NSArray *a) {
    return [[NSString alloc] initWithData:[NSJSONSerialization dataWithJSONObject:a options:0 error:nil] encoding:NSUTF8StringEncoding];
}
- (void)userContentController:(WKUserContentController *)c didReceiveScriptMessage:(WKScriptMessage *)m {
    NSDictionary *b = m.body;
    if (![b isKindOfClass:NSDictionary.class]) return;
    if ([b[@"focus"] isKindOfClass:NSArray.class]) [self say:@"node-has-focus" with:b[@"focus"]];
    else if ([b[@"name"] isKindOfClass:NSString.class] && [b[@"text"] isKindOfClass:NSString.class] && m.frameInfo.mainFrame && [self trusts:m.frameInfo.securityOrigin])
        [self say:@"message" with:@[b[@"name"], b[@"text"], web.URL.absoluteString ?: @""]];
}
- (bool)trusts:(WKSecurityOrigin *)o {
    if (![o.protocol isEqual:@"https"]) return false;
    for (NSString *d in trusted) if ([o.host isEqual:d] || [o.host hasSuffix:[@"." stringByAppendingString:d]]) return true;
    return false;
}
- (void)say:(NSString *)event with:(NSArray *)with { to_page(@"__view", [@[number, event] arrayByAddingObjectsFromArray:with]); }

- (instancetype)initWithNumber:(NSNumber *)n agent:(NSString *)agent first:(NSString *)url {
    self = [super init];
    number = n; first = url;
    headers = [NSMutableDictionary new];
    WKWebViewConfiguration *c = [WKWebViewConfiguration new];
    c.websiteDataStore = WKWebsiteDataStore.defaultDataStore;
    c.allowsInlineMediaPlayback = YES;
    c.defaultWebpagePreferences.preferredContentMode = WKContentModeMobile;  // the other one ignores the viewport
    [c.userContentController addScriptMessageHandler:self name:@"view"];
    web = [[SitePages alloc] initWithFrame:CGRectZero configuration:c];
    // Valve's own form, with the browser it really is
    web.customUserAgent = [NSString stringWithFormat:@"Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7; %@/default/0) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/%ld.0 Safari/605.1.15",
        agent, (long)NSProcessInfo.processInfo.operatingSystemVersion.majorVersion];
    web.navigationDelegate = self; web.UIDelegate = self;
    web.hidden = YES;
    [self width:parent.bounds.size.width larger:1];
    web.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
    if (@available(iOS 16.4, *)) web.inspectable = shell_development();
    web.opaque = NO; web.backgroundColor = web.scrollView.backgroundColor = [UIColor colorWithRed:.09 green:.11 blue:.14 alpha:1];  // until a page has painted
    [parent insertSubview:web belowSubview:cover];
    for (NSString *k in @[@"title", @"canGoBack", @"canGoForward", @"URL"]) [web addObserver:self forKeyPath:k options:0 context:NULL];
    [self load:url instead:false];  // Steam waits for this one before it asks for another
    return self;
}
- (void)end {
    for (NSString *k in @[@"title", @"canGoBack", @"canGoForward", @"URL"]) [web removeObserver:self forKeyPath:k];
    [self answer:false];
    [web stopLoading];
    [web.configuration.userContentController removeScriptMessageHandlerForName:@"view"];
    [web removeFromSuperview];
    web = nil;
}
- (void)answer:(bool)yes {
    void (^a)(bool) = answer;
    answer = nil;
    if (a) a(yes);
}
- (void)history {
    WKBackForwardList *l = web.backForwardList;
    NSMutableArray *all = [NSMutableArray arrayWithObject:@{@"url": first}];
    for (WKBackForwardListItem *i in l.backList) [all addObject:@{@"url": i.URL.absoluteString}];
    NSUInteger at = l.currentItem ? all.count : 0;
    if (l.currentItem) [all addObject:@{@"url": l.currentItem.URL.absoluteString}];
    for (WKBackForwardListItem *i in l.forwardList) [all addObject:@{@"url": i.URL.absoluteString}];
    [self say:@"history-changed" with:@[@{@"index": @(at), @"entries": all}]];
}
- (void)observeValueForKeyPath:(NSString *)k ofObject:(id)o change:(NSDictionary *)c context:(void *)x {
    if ([k isEqual:@"title"]) { if (web.title.length) [self say:@"set-title" with:@[web.title]]; }
    else if ([k isEqual:@"URL"]) { if (web.URL && !web.loading) [self history]; }  // a page that changes its own address
    else [self say:@"can-go-back-forward-changed" with:@[@(web.canGoBack), @(web.canGoForward)]];
}

- (void)load:(NSString *)url instead:(bool)instead {
    NSURL *u = [NSURL URLWithString:url];
    if (!u) return;
    if (instead) { [web evaluateJavaScript:[NSString stringWithFormat:@"location.replace(...%@);0", json(@[url])] completionHandler:nil]; return; }
    if ([url isEqual:first] && [u.scheme isEqual:@"data"]) { [self say:@"start-request" with:@[url]]; [self say:@"finished-request" with:@[url, @""]]; [self history]; return; }
    NSMutableURLRequest *r = [NSMutableURLRequest requestWithURL:u];
    for (NSString *k in headers) if ([self mine:u]) [r setValue:headers[k] forHTTPHeaderField:k];
    [web loadRequest:r];
}
- (bool)mine:(NSURL *)u {
    for (NSString *d in trusted) if ([u.scheme isEqual:@"https"] && ([u.host isEqual:d] || [u.host hasSuffix:[@"." stringByAppendingString:d]])) return true;
    return false;
}
// At another size of Steam's interface the site is as much larger as Steam's own pages
- (void)width:(CGFloat)w larger:(CGFloat)by {
    CGFloat zoom = page_scale * by;
    w /= by;
    if (w == page_width) return;
    page_width = w;
    NSString *page = [[[@(site_js) stringByReplacingOccurrencesOfString:@"TRUSTED" withString:json(trusted.allObjects)]
        stringByReplacingOccurrencesOfString:@"WIDE" withString:@(lround(w)).stringValue] stringByReplacingOccurrencesOfString:@"SCALE" withString:[NSString stringWithFormat:@"%.5f", zoom]];
    WKUserContentController *c = web.configuration.userContentController;
    [c removeAllUserScripts];
    [c addUserScript:[[WKUserScript alloc] initWithSource:page injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:NO]];
    [self run:@"__wide" with:@[@(lround(w)), @(zoom)]];
}
- (void)place:(NSArray<NSNumber *> *)b {
    CGFloat w = b[2].doubleValue, h = b[3].doubleValue;
    // As the view with Steam's pages: as large as it is seen, or its layers take ten times the memory
    web.transform = CGAffineTransformIdentity;
    web.bounds = CGRectMake(0, 0, w * page_scale, h * page_scale);
    if (w > 0) [self width:w larger:b[4].doubleValue];
    web.transform = CGAffineTransformMakeScale(1 / page_scale, 1 / page_scale);
    web.center = CGPointMake(b[0].doubleValue + w / 2, b[1].doubleValue + h / 2);
}
- (void)holes:(NSString *)text columns:(int)n {
    probe_log("view %d: %d of %d open", number.intValue, (int)[text componentsSeparatedByString:@"1"].count - 1, (int)text.length);
    holes = [text dataUsingEncoding:NSASCIIStringEncoding]; columns = n;
}
- (bool)uncoveredAt:(CGPoint)p {  // in the parent
    CGRect f = web.frame;
    if (web.hidden || !holes.length || columns <= 0 || !CGRectContainsPoint(f, p)) return false;
    int rows = (int)holes.length / columns;
    int x = MIN(columns - 1, (int)((p.x - f.origin.x) / f.size.width * columns)), y = MIN(rows - 1, (int)((p.y - f.origin.y) / f.size.height * rows));
    return rows > 0 && ((const char *)holes.bytes)[y * columns + x] == '1';
}
- (void)run:(NSString *)function with:(NSArray *)with {
    [web evaluateJavaScript:[NSString stringWithFormat:@"window.%@?.(...%@);0", function, json(with)] completionHandler:nil];
}
- (void)do:(NSDictionary *)b {
    NSString *what = b[@"do"];
    NSArray *a = b[@"with"];
    if ([what isEqual:@"load"]) [self load:a[0] instead:false];
    else if ([what isEqual:@"replace"]) [self load:a[0] instead:true];
    else if ([what isEqual:@"bounds"]) [self place:a];
    else if ([what isEqual:@"visible"]) web.hidden = ![a[0] boolValue];
    else if ([what isEqual:@"holes"]) [self holes:a[0] columns:[a[1] intValue]];
    else if ([what isEqual:@"message"]) { if (web.URL && [self mine:web.URL]) [self run:@"__parent" with:a]; }
    else if ([what isEqual:@"type"]) [self run:@"__type" with:a];
    else if ([what isEqual:@"header"]) headers[a[0]] = a[1];
    else if ([what isEqual:@"answer"]) [self answer:[a[0] boolValue]];
    else if ([what isEqual:@"reload"]) { if (failed && web.URL) [web loadRequest:[NSURLRequest requestWithURL:web.URL]]; else [web reload]; }
    else if ([what isEqual:@"back"]) [web goBack];
    else if ([what isEqual:@"forward"]) [web goForward];
}

// Of Steam's store, only what belongs to an account or is there to read is not for sale.
static bool sells(NSURL *u) {
    NSString *h = u.host.lowercaseString, *p = [u.path.lowercaseString stringByAppendingString:@"/"];
    if ([h isEqual:@"steamcommunity.com"]) return [p hasPrefix:@"/market/"];
    if ([h isEqual:@"checkout.steampowered.com"]) return true;
    if (![h isEqual:@"store.steampowered.com"]) return false;
    for (NSString *fine in @[@"/account/", @"/news/", @"/login/", @"/join/", @"/phone/", @"/twofactor/", @"/parental/", @"/eula/", @"/legal/", @"/privacy_agreement/", @"/subscriber_agreement/", @"/supportmessages/"])
        if ([p hasPrefix:fine]) return false;
    return true;
}
- (void)webView:(WKWebView *)w decidePolicyForNavigationAction:(WKNavigationAction *)n decisionHandler:(void (^)(WKNavigationActionPolicy))then {
    NSURL *u = n.request.URL;
    NSString *s = u.scheme.lowercaseString;
    bool web_page = [@[@"https", @"http", @"about", @"data", @"blob"] containsObject:s];
    if ([s isEqual:@"steam"]) [self say:@"steam-url" with:@[u.absoluteString]];
    else if (!web_page) [self say:@"blocked-request" with:@[u.absoluteString]];
    // Steam closes its store before it opens an address, but not for a link in a page that is open already. It gets that one to judge too, and says why not.
    if (shell_standalone() && n.targetFrame.mainFrame && sells(u)) { [self say:@"store" with:@[u.absoluteString]]; then(WKNavigationActionPolicyCancel); return; }
    // An app that claims the address would take it otherwise
    then(web_page ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webView:(WKWebView *)w didStartProvisionalNavigation:(WKNavigation *)n {
    NSString *u = w.URL.absoluteString ?: @"";
    failed = false;
    [self say:@"start-request" with:@[u]];
}
- (void)webView:(WKWebView *)w didCommitNavigation:(WKNavigation *)n {
    [self say:@"start-loading" with:@[w.URL.absoluteString ?: @"", @NO]];
    [self history];
}
- (void)webView:(WKWebView *)w didFinishNavigation:(WKNavigation *)n {
    [self say:@"finished-request" with:@[w.URL.absoluteString ?: @"", w.title ?: @""]];
    [self history];
}
- (void)webView:(WKWebView *)w didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e { [self failed:e]; }
- (void)webView:(WKWebView *)w didFailNavigation:(WKNavigation *)n withError:(NSError *)e { [self failed:e]; }
- (void)failed:(NSError *)e {
    if ([e.domain isEqual:NSURLErrorDomain] && e.code == NSURLErrorCancelled) return;
    if ([e.domain isEqual:WKErrorDomain] || [e.domain isEqual:@"WebKitErrorDomain"]) return;  // stopped by the policy above
    failed = true;
    probe_log("view %d: a page failed (%ld)", number.intValue, (long)e.code);
    // Chromium's numbers, which Steam knows: no connection, no such host, timed out, anything else
    int code = e.code == NSURLErrorNotConnectedToInternet ? -106 : e.code == NSURLErrorCannotFindHost ? -105 : e.code == NSURLErrorTimedOut ? -118 : -2;
    [self say:@"load-error" with:@[@(code), [e.userInfo[NSURLErrorFailingURLStringErrorKey] description] ?: @"", e.localizedDescription ?: @""]];
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)w {
    probe_log("view %d: the page's process ended, loading it again", number.intValue);
    [w reload];
}
- (WKWebView *)webView:(WKWebView *)w createWebViewWithConfiguration:(WKWebViewConfiguration *)c forNavigationAction:(WKNavigationAction *)n windowFeatures:(WKWindowFeatures *)f {
    if (n.request.URL) [self say:@"new-tab" with:@[n.request.URL.absoluteString, @YES]];
    return nil;
}
- (void)ask:(NSString *)event text:(NSString *)text then:(void (^)(bool))then {
    [self answer:false];
    answer = then;
    [self say:event with:@[text]];
}
- (void)webView:(WKWebView *)w runJavaScriptAlertPanelWithMessage:(NSString *)text initiatedByFrame:(WKFrameInfo *)f completionHandler:(void (^)(void))then {
    [self ask:@"alert-dialog" text:text then:^(bool yes) { then(); }];
}
- (void)webView:(WKWebView *)w runJavaScriptConfirmPanelWithMessage:(NSString *)text initiatedByFrame:(WKFrameInfo *)f completionHandler:(void (^)(BOOL))then {
    [self ask:@"confirm-dialog" text:text then:^(bool yes) { then(yes); }];
}
@end

// Main thread
void browser_views_start(UIView *in, WKWebView *steam, CGFloat scale, void (*page)(NSString *, NSArray *)) {
    views = [NSMutableDictionary new];
    parent = in; cover = steam; page_scale = scale; to_page = page;
    trusted = [NSSet setWithObjects:@"steampowered.com", @"steamcommunity.com", nil];
}
void browser_view_do(NSDictionary *b) {
    NSNumber *n = b[@"view"];
    if (![n isKindOfClass:NSNumber.class] || ![b[@"do"] isKindOfClass:NSString.class] || ![b[@"with"] isKindOfClass:NSArray.class]) return;
    if ([b[@"do"] isEqual:@"create"]) views[n] = [[BrowserView alloc] initWithNumber:n agent:b[@"with"][0] first:b[@"with"][1]];
    else if ([b[@"do"] isEqual:@"destroy"]) { [views[n] end]; [views removeObjectForKey:n]; }
    else [views[n] do:b];
}
void browser_views_end(void) {
    for (BrowserView *v in views.allValues) [v end];
    [views removeAllObjects];
}
bool browser_view_at(CGPoint p) {
    for (BrowserView *v in views.allValues) if ([v uncoveredAt:p]) return true;
    return false;
}
void browser_view_cookie(NSString *name, NSString *value, NSString *path, NSString *host, uint32_t expires, bool secure, bool http_only) {
    NSMutableDictionary *p = [@{NSHTTPCookieName: name, NSHTTPCookieValue: value, NSHTTPCookiePath: path.length ? path : @"/",
        NSHTTPCookieOriginURL: host, NSHTTPCookieDomain: [NSURL URLWithString:host].host ?: host} mutableCopy];
    if (secure) p[NSHTTPCookieSecure] = @"TRUE";
    if (expires) p[NSHTTPCookieExpires] = [NSDate dateWithTimeIntervalSince1970:expires];
    if (http_only) p[@"HttpOnly"] = @"TRUE";
    NSHTTPCookie *c = [NSHTTPCookie cookieWithProperties:p];
    if (c) [WKWebsiteDataStore.defaultDataStore.httpCookieStore setCookie:c completionHandler:nil];
    else probe_log("view: a cookie of Steam's was refused");
}
