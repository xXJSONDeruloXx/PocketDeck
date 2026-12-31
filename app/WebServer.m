// SPDX-License-Identifier: GPL-3.0-only
// Steam's pages come from https://steamloopback.host, which on a computer is Steam itself. Here WebKit is told of a proxy for that one name (WKWebsiteDataStore
// has a setting for it), and the proxy, on a port of this phone alone, answers in the place of the host: with a certificate that the app makes anew at each
// start and that only the app's own page trusts, and with a password, so that no other app can read here.
#import <Foundation/Foundation.h>
#include "Name.h"
#import <Network/Network.h>
#import <Security/Security.h>
#import <WebKit/WebKit.h>
#include "WebServer.h"

extern void probe_log(const char *fmt, ...);
#if __IPHONE_OS_VERSION_MAX_ALLOWED < 170000  // <Network/proxy_config.h>
typedef NSObject *nw_proxy_config_t;
extern nw_proxy_config_t nw_proxy_config_create_http_connect(nw_endpoint_t to, nw_protocol_options_t tls) __attribute__((ns_returns_retained));
extern void nw_proxy_config_set_username_and_password(nw_proxy_config_t c, const char *name, const char *password), nw_proxy_config_add_match_domain(nw_proxy_config_t c, const char *name),
    nw_proxy_config_set_failover_allowed(nw_proxy_config_t c, bool allowed);
@interface WKWebsiteDataStore (Proxies)
@property(nonatomic, copy) NSArray<nw_proxy_config_t> *proxyConfigurations;
@end
#endif
static const char HOST[] = "steamloopback.host", USER[] = "steam";
static NSString *password;
static NSData *certificate;
static nw_listener_t listener;
static dispatch_queue_t queue;
static WebAnswer answer;

// The certificate. What is in it is written as DER, in which each part is a kind, a length and the content.
static NSData *part(uint8_t kind, NSArray<NSData *> *in) {
    NSMutableData *all = [NSMutableData new], *out = [NSMutableData dataWithBytes:&kind length:1];
    for (NSData *d in in) [all appendData:d];
    size_t n = all.length;
    if (n < 128) [out appendBytes:&(uint8_t){n} length:1];
    else if (n < 256) [out appendBytes:(uint8_t[]){0x81, n} length:2];
    else [out appendBytes:(uint8_t[]){0x82, n >> 8, n} length:3];
    [out appendData:all];
    return out;
}
#define RAW(...) [NSData dataWithBytes:(uint8_t[]){__VA_ARGS__} length:sizeof((uint8_t[]){__VA_ARGS__})]
static NSData *words(uint8_t kind, NSString *s) { return part(kind, @[[s dataUsingEncoding:NSASCIIStringEncoding]]); }
static NSData *made_certificate(SecKeyRef key) {
    enum { WHOLE = 0x30, SET = 0x31, NUMBER = 2, BITS = 3, BYTES = 4, NAME = 6, TEXT = 0x0C, TIME = 0x18 };
    NSDateFormatter *f = [NSDateFormatter new];
    f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"]; f.timeZone = [NSTimeZone timeZoneForSecondsFromGMT:0]; f.dateFormat = @"yyyyMMddHHmmss'Z'";
    uint8_t number[8];
    arc4random_buf(number, sizeof number);
    number[0] = (number[0] & 0x7F) | 1;
    NSData *ecdsa = part(WHOLE, @[RAW(NAME, 8, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 4, 3, 2)]);  // with SHA-256
    NSData *who = part(WHOLE, @[part(SET, @[part(WHOLE, @[RAW(NAME, 3, 0x55, 4, 3), words(TEXT, @(HOST))])])]);
    NSData *when = part(WHOLE, @[words(TIME, [f stringFromDate:[NSDate dateWithTimeIntervalSinceNow:-86400]]), words(TIME, [f stringFromDate:[NSDate dateWithTimeIntervalSinceNow:30 * 86400]])]);
    NSData *point = CFBridgingRelease(SecKeyCopyExternalRepresentation((__bridge SecKeyRef)CFBridgingRelease(SecKeyCopyPublicKey(key)), NULL));
    if (!point) return nil;
    NSData *public = part(WHOLE, @[part(WHOLE, @[RAW(NAME, 7, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 2, 1), RAW(NAME, 8, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 3, 1, 7)]), part(BITS, @[RAW(0), point])]);
    NSData *names = part(WHOLE, @[RAW(NAME, 3, 0x55, 0x1D, 0x11), part(BYTES, @[part(WHOLE, @[words(0x82, @(HOST))])])]);
    NSData *use = part(WHOLE, @[RAW(NAME, 3, 0x55, 0x1D, 0x25), part(BYTES, @[part(WHOLE, @[RAW(NAME, 8, 0x2B, 6, 1, 5, 5, 7, 3, 1)])])]);  // a server
    NSData *body = part(WHOLE, @[part(0xA0, @[RAW(NUMBER, 1, 2)]), part(NUMBER, @[[NSData dataWithBytes:number length:8]]), ecdsa, who, when, who, public, part(0xA3, @[part(WHOLE, @[names, use])])]);
    NSData *signature = CFBridgingRelease(SecKeyCreateSignature(key, kSecKeyAlgorithmECDSASignatureMessageX962SHA256, (__bridge CFDataRef)body, NULL));
    return signature ? part(WHOLE, @[body, ecdsa, part(BITS, @[RAW(0), signature])]) : nil;
}
// iOS puts a key and its certificate together only in the keychain. Those of the start before go.
static sec_identity_t own_identity(void) {
    NSData *tag = [@"com.droiddeck.loopback" dataUsingEncoding:NSUTF8StringEncoding];
    NSString *label = @APP_NAME " loopback";
    SecItemDelete((__bridge CFDictionaryRef)@{(id)kSecClass: (id)kSecClassKey, (id)kSecAttrApplicationTag: tag});
    SecItemDelete((__bridge CFDictionaryRef)@{(id)kSecClass: (id)kSecClassCertificate, (id)kSecAttrLabel: label});
    CFErrorRef e = NULL;
    SecKeyRef key = SecKeyCreateRandomKey((__bridge CFDictionaryRef)@{(id)kSecAttrKeyType: (id)kSecAttrKeyTypeECSECPrimeRandom, (id)kSecAttrKeySizeInBits: @256,
        (id)kSecPrivateKeyAttrs: @{(id)kSecAttrIsPermanent: @YES, (id)kSecAttrApplicationTag: tag, (id)kSecAttrAccessible: (id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly}}, &e);
    if (!key) { probe_log("web server: no key: %s", [CFBridgingRelease(e) description].UTF8String); return nil; }
    certificate = made_certificate(key);
    CFRelease(key);
    SecCertificateRef c = certificate ? SecCertificateCreateWithData(NULL, (__bridge CFDataRef)certificate) : NULL;
    if (!c) { probe_log("web server: no certificate"); return nil; }
    OSStatus r = SecItemAdd((__bridge CFDictionaryRef)@{(id)kSecClass: (id)kSecClassCertificate, (id)kSecValueRef: (__bridge id)c, (id)kSecAttrLabel: label,
        (id)kSecAttrAccessible: (id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly}, NULL);
    CFRelease(c);
    CFTypeRef found = NULL;
    if (!r) r = SecItemCopyMatching((__bridge CFDictionaryRef)@{(id)kSecClass: (id)kSecClassIdentity, (id)kSecAttrApplicationTag: tag, (id)kSecReturnRef: @YES}, &found);
    if (r || !found) { probe_log("web server: no identity (%d)", (int)r); return nil; }
    sec_identity_t it = sec_identity_create((SecIdentityRef)found);
    CFRelease(found);
    return it;
}

// Below TLS: "CONNECT steamloopback.host:443", which is answered here instead of being passed on
static nw_protocol_options_t proxy_part(void) {
    nw_protocol_definition_t kind = nw_framer_create_definition("proxy", NW_FRAMER_CREATE_FLAGS_DEFAULT, ^nw_framer_start_result_t(nw_framer_t f) {
        NSMutableData *asked = [NSMutableData new];
        NSString *wanted = [@"Basic " stringByAppendingString:[[[NSString stringWithFormat:@"%s:%@", USER, password] dataUsingEncoding:NSUTF8StringEncoding] base64EncodedStringWithOptions:0]];
        nw_framer_set_input_handler(f, ^size_t(nw_framer_t f) {
            __block bool whole = false;
            // Byte by byte near the end, so that nothing of what follows is taken
            while (!whole && nw_framer_parse_input(f, 1, 1, NULL, ^size_t(uint8_t *b, size_t n, bool end) {
                if (n) [asked appendBytes:b length:1];
                whole = asked.length >= 4 && !memcmp((char *)asked.bytes + asked.length - 4, "\r\n\r\n", 4);
                return n ? 1 : 0;
            })) if (asked.length > 8192) { nw_framer_mark_failed_with_error(f, EMSGSIZE); return 0; }
            if (!whole) return 1;
            NSString *text = [[NSString alloc] initWithData:asked encoding:NSUTF8StringEncoding];
            asked.length = 0;
            void (^say)(const char *) = ^(const char *s) { nw_framer_write_output_data(f, dispatch_data_create(s, strlen(s), NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT)); };
            if (![text hasPrefix:[NSString stringWithFormat:@"CONNECT %s:443 ", HOST]]) { say("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n"); nw_framer_mark_failed_with_error(f, EACCES); return 0; }
            bool may = false;
            for (NSString *line in [text componentsSeparatedByString:@"\r\n"])
                if ([line.lowercaseString hasPrefix:@"proxy-authorization:"]) may = [[[line substringFromIndex:20] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet] isEqual:wanted];
            if (!may) { say("HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"" APP_NAME "\"\r\nContent-Length: 0\r\n\r\n"); return 1; }
            say("HTTP/1.1 200 Connection established\r\n\r\n");
            nw_framer_pass_through_input(f);
            nw_framer_pass_through_output(f);
            nw_framer_mark_ready(f);
            return 0;
        });
        return nw_framer_start_result_will_mark_ready;
    });
    return nw_framer_create_options(kind);
}

// Above TLS: HTTP/1.1, one request after another
static void serve(nw_connection_t c, NSMutableData *in);
static void reply(nw_connection_t c, NSMutableData *in, NSDictionary<NSString *, NSString *> *asked, bool head, int status, NSString *type, NSData *body) {
    size_t from = 0, n = body.length, all = n;
    unsigned long long a = 0, b = 0;
    NSMutableString *top = [NSMutableString new];
    NSString *range = asked[@"range"];
    if (status == 200 && n && range) {  // for sounds and films
        int got = sscanf(range.UTF8String, "bytes=%llu-%llu", &a, &b);
        if (got >= 1 && a < all && (got == 1 || b >= a)) { from = a; n = (got == 2 ? MIN(b + 1, all) : all) - a; status = 206; [top appendFormat:@"Content-Range: bytes %zu-%zu/%zu\r\n", from, from + n - 1, all]; }
    }
    NSString *first = [NSString stringWithFormat:@"HTTP/1.1 %d %@\r\nContent-Type: %@\r\nContent-Length: %zu\r\nAccept-Ranges: bytes\r\nAccess-Control-Allow-Origin: *\r\nCache-Control: no-cache\r\n%@\r\n",
                       status, status == 200 ? @"OK" : status == 206 ? @"Partial Content" : @"Not Found", type, n, top];
    NSData *said = [first dataUsingEncoding:NSUTF8StringEncoding];
    dispatch_data_t out = dispatch_data_create(said.bytes, said.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    if (n && !head) {
        const void *kept = CFBridgingRetain(body);
        out = dispatch_data_create_concat(out, dispatch_data_create((const char *)body.bytes + from, n, NULL, ^{ CFRelease(kept); }));
    }
    nw_connection_send(c, out, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true, ^(nw_error_t e) { if (e) nw_connection_cancel(c); });
    serve(c, in);
}
static void serve(nw_connection_t c, NSMutableData *in) {
    NSRange end = [in rangeOfData:RAW('\r', '\n', '\r', '\n') options:0 range:NSMakeRange(0, in.length)];
    if (end.location == NSNotFound) {
        if (in.length > 65536) { nw_connection_cancel(c); return; }
        nw_connection_receive(c, 1, 65536, ^(dispatch_data_t d, nw_content_context_t x, bool last, nw_error_t e) {
            if (d) dispatch_data_apply(d, ^bool(dispatch_data_t r, size_t at, const void *b, size_t n) { [in appendBytes:b length:n]; return true; });
            if (!d || e || (last && !dispatch_data_get_size(d))) { nw_connection_cancel(c); return; }
            serve(c, in);
        });
        return;
    }
    NSArray<NSString *> *lines = [[[NSString alloc] initWithData:[in subdataWithRange:NSMakeRange(0, end.location)] encoding:NSISOLatin1StringEncoding] componentsSeparatedByString:@"\r\n"];
    [in replaceBytesInRange:NSMakeRange(0, NSMaxRange(end)) withBytes:NULL length:0];
    NSArray<NSString *> *ask = [lines[0] componentsSeparatedByString:@" "];
    NSMutableDictionary *fields = [NSMutableDictionary new];
    for (NSString *l in lines) {
        NSRange colon = [l rangeOfString:@":"];
        if (l != lines[0] && colon.length) fields[[l substringToIndex:colon.location].lowercaseString] = [[l substringFromIndex:colon.location + 1] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    }
    bool head = [ask[0] isEqual:@"HEAD"];
    NSString *path = ask.count == 3 ? [NSURLComponents componentsWithString:ask[1]].path : nil;
    if ((!head && ![ask[0] isEqual:@"GET"]) || !path || [fields[@"content-length"] intValue]) {
        reply(c, in, fields, head, 404, @"text/plain", nil);
        if ([fields[@"content-length"] intValue]) nw_connection_cancel(c);
        return;
    }
    answer(path, ^(NSString *type, NSData *body) { dispatch_async(queue, ^{ reply(c, in, fields, head, body ? 200 : 404, type, body); }); });
}

bool web_server_trusted(NSURLAuthenticationChallenge *asked) {
    SecTrustRef trust = asked.protectionSpace.serverTrust;
    if (!trust || ![asked.protectionSpace.host isEqual:@(HOST)]) return false;
    NSArray *chain = CFBridgingRelease(SecTrustCopyCertificateChain(trust));
    return chain.count && [(__bridge_transfer NSData *)SecCertificateCopyData((__bridge SecCertificateRef)chain[0]) isEqual:certificate];
}
void web_server_start(WKWebsiteDataStore *store, WebAnswer how, void (^ready)(bool)) {
    answer = how;
    queue = dispatch_queue_create("steam pages", DISPATCH_QUEUE_SERIAL);
    uint8_t secret[24];
    arc4random_buf(secret, sizeof secret);
    password = [[[NSData dataWithBytes:secret length:sizeof secret] base64EncodedStringWithOptions:0] stringByReplacingOccurrencesOfString:@"/" withString:@"_"];
    sec_identity_t who = own_identity();
    if (!who) { ready(false); return; }
    nw_parameters_t p = nw_parameters_create();
    nw_protocol_stack_t s = nw_parameters_copy_default_protocol_stack(p);
    nw_protocol_options_t tcp = nw_tcp_create_options(), tls = nw_tls_create_options();
    nw_tcp_options_set_no_delay(tcp, true);
    nw_protocol_stack_set_transport_protocol(s, tcp);
    nw_protocol_stack_prepend_application_protocol(s, proxy_part());
    sec_protocol_options_t t = nw_tls_copy_sec_protocol_options(tls);
    sec_protocol_options_set_local_identity(t, who);
    sec_protocol_options_add_tls_application_protocol(t, "http/1.1");
    nw_protocol_stack_prepend_application_protocol(s, tls);
    nw_parameters_set_local_endpoint(p, nw_endpoint_create_host("127.0.0.1", "0"));
    listener = nw_listener_create(p);
    nw_listener_set_queue(listener, queue);
    nw_listener_set_new_connection_handler(listener, ^(nw_connection_t c) {
        nw_connection_set_queue(c, queue);
        nw_connection_set_state_changed_handler(c, ^(nw_connection_state_t state, nw_error_t e) {
            static int said;
            if (state == nw_connection_state_failed && said++ < 10) probe_log("web server: a connection failed (%d)", e ? nw_error_get_error_code(e) : 0);
            if (state == nw_connection_state_ready) serve(c, [NSMutableData new]);
            if (state == nw_connection_state_failed) nw_connection_cancel(c);
        });
        nw_connection_start(c);
    });
    __block bool told = false;
    nw_listener_set_state_changed_handler(listener, ^(nw_listener_state_t state, nw_error_t e) {
        if (state != nw_listener_state_ready && state != nw_listener_state_failed) return;
        bool good = state == nw_listener_state_ready;
        uint16_t port = good ? nw_listener_get_port(listener) : 0;
        probe_log("web server: %s, port %d (%d)", good ? "ready" : "FAILED", port, e ? nw_error_get_error_code(e) : 0);
        if (told) return;
        told = true;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (good) {
                nw_proxy_config_t proxy = nw_proxy_config_create_http_connect(nw_endpoint_create_host("127.0.0.1", @(port).stringValue.UTF8String), nil);
                nw_proxy_config_set_username_and_password(proxy, USER, password.UTF8String);
                nw_proxy_config_add_match_domain(proxy, HOST);
                nw_proxy_config_set_failover_allowed(proxy, false);
                store.proxyConfigurations = @[proxy];
            }
            ready(good);
        });
    });
    nw_listener_start(listener);
}
