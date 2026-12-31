// SPDX-License-Identifier: GPL-3.0-only
// WebServer.m: https://steamloopback.host for WebKit
#import <WebKit/WebKit.h>
// Answers a path with what is there, or with nil. On any thread, at once or later.
typedef void (^WebAnswer)(NSString *path, void (^with)(NSString *type, NSData *body));
// Calls ready on the main thread, after which the store's pages may be loaded
void web_server_start(WKWebsiteDataStore *store, WebAnswer how, void (^ready)(bool good));
// Whether a page asks about this server's certificate
bool web_server_trusted(NSURLAuthenticationChallenge *asked);
