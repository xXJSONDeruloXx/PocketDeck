#import <WebKit/WebKit.h>

@interface BrowserView : NSObject
@end

// Main thread. `page` calls a function of steam-web.js.
void browser_views_start(UIView *in, WKWebView *steam, CGFloat scale, void (*page)(NSString *function, NSArray *with));
void browser_view_do(NSDictionary *message);
void browser_views_end(void);
// Whether a touch at this place in the parent is for a web site and not for Steam's own page
bool browser_view_at(CGPoint p);
void scroll_as_steam(UIView *in);  // in WebHost.m
void browser_view_cookie(NSString *name, NSString *value, NSString *path, NSString *host, uint32_t expires, bool secure, bool http_only);
