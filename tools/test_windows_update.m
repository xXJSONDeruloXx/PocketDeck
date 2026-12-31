// SPDX-License-Identifier: GPL-3.0-only
// Simulator only. No network or installed runtime. Test real directory updates in a fresh temporary root.
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <errno.h>
#if !TARGET_OS_SIMULATOR
#error Requires iOS Simulator
#endif
static NSString *root, *scenario;
static NSData *zipData;
static int requests;
static NSArray *folders(NSSearchPathDirectory d, NSSearchPathDomainMask mask, BOOL expand) { return @[root]; }
@interface FixtureBundle : NSObject
@end
@implementation FixtureBundle
+ (instancetype)mainBundle { return [self new]; }
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)ext { return [root stringByAppendingPathComponent:@"pack.json"]; }
@end
@interface FixtureFiles : NSFileManager
@end
@implementation FixtureFiles
+ (instancetype)defaultManager { return [self new]; }
- (BOOL)moveItemAtPath:(NSString *)src toPath:(NSString *)dst error:(NSError **)error {
    if ([scenario isEqual:@"commit-error"]) return NO;
    return [super moveItemAtPath:src toPath:dst error:error];
}
@end
static int __attribute__((unused)) commit(const char *a, const char *b, unsigned flags) {
    if ([scenario isEqual:@"commit-error"] || [scenario isEqual:@"prepared-error"]) { errno = EIO; return -1; }
    return renamex_np(a,b,flags);
}
static int move_zip(const char *a, const char *b) {
    if ([scenario isEqual:@"stale-zip"]) { errno = EIO; return -1; }
    return rename(a,b);
}
@interface FixtureSession : NSObject
@property(copy) void (^work)(void);
@end
@implementation FixtureSession
+ (instancetype)sharedSession { return [self new]; }
- (void)resume { self.work(); }
- (NSURLSessionDownloadTask *)downloadTaskWithRequest:(NSURLRequest *)request
    completionHandler:(void (^)(NSURL *,NSURLResponse *,NSError *))reply {
    self.work = ^{
        requests++;
        NSURL *tmp = [NSURL fileURLWithPath:[root stringByAppendingPathComponent:@"source"]];
        BOOL first = [request.URL.host isEqual:@"first.invalid"];
        BOOL fallback = [scenario hasPrefix:@"fallback"];
        if (![(first && [scenario isEqual:@"fallback-hash"] ? [@"invalid" dataUsingEncoding:NSUTF8StringEncoding] : zipData) writeToURL:tmp atomically:YES]) abort();
        if (first && [scenario isEqual:@"fallback-offline"]) {
            reply(nil,nil,[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCannotConnectToHost userInfo:nil]);
            return;
        }
        NSInteger status = [scenario isEqual:@"http"] || (first && fallback && ![scenario isEqual:@"fallback-hash"]) ? 404 : 200;
        reply(tmp,[[NSHTTPURLResponse alloc] initWithURL:request.URL statusCode:status HTTPVersion:nil headerFields:nil],nil);
    };
    return (id)self;
}
@end
#define NSSearchPathForDirectoriesInDomains folders
#define NSBundle FixtureBundle
#define NSURLSession FixtureSession
#define NSFileManager FixtureFiles
#define rename move_zip
#define renamex_np commit
#import "../app/ValveUpdate.m"
#undef NSSearchPathForDirectoriesInDomains
#undef NSBundle
#undef NSURLSession
#undef NSFileManager
#undef rename
#undef renamex_np
void shell_note(const char *fmt, ...) {}
int main(void) { @autoreleasepool {
    if (NSBundle.mainBundle.bundleIdentifier) return 2;
    // Test-owned text in a small deterministic ZIP, never executable code.
    NSData *incomplete = [[NSData alloc] initWithBase64EncodedString:@"UEsDBBQAAAAAAAAAIQDuQOUFBwAAAAcAAAAXAAAAbGVnYWN5Y29tcGF0L3NhbXBsZS50eHRmaXh0dXJlUEsBAhQDFAAAAAAAAAAhAO5A5QUHAAAABwAAABcAAAAAAAAAAAAAAIABAAAAAGxlZ2FjeWNvbXBhdC9zYW1wbGUudHh0UEsFBgAAAAABAAEARQAAADwAAAAAAA==" options:0];
    NSData *good = [[NSData alloc] initWithBase64EncodedString:@"UEsDBBQAAAAAAAAAIQDuQOUFBwAAAAcAAAAQAAAAbGlid2luZG93cy5keWxpYmZpeHR1cmVQSwMEFAAAAAAAAAAhAO5A5QUHAAAABwAAAA0AAAB3aW5kb3dzLnN0YXRlZml4dHVyZVBLAQIUAxQAAAAAAAAAIQDuQOUFBwAAAAcAAAAQAAAAAAAAAAAAAACAAQAAAABsaWJ3aW5kb3dzLmR5bGliUEsBAhQDFAAAAAAAAAAhAO5A5QUHAAAABwAAAA0AAAAAAAAAAAAAAIABNQAAAHdpbmRvd3Muc3RhdGVQSwUGAAAAAAIAAgB5AAAAZwAAAAAA" options:0];
    int failed=0;
    NSArray *cases=@[@"first",@"replace",@"commit-error",@"wrong-size",@"wrong-hash",@"stale-zip",@"http",@"malformed",@"staging",@"incomplete",@"prepared",@"prepared-error",@"prepared-web",@"prepared-proton",@"prepared-loader",@"prepared-i386",@"prepared-arm",@"prepared-compat",@"prepared-cert",@"prepared-list",@"prepared-ec",@"prepared-driver",@"fallback",@"fallback-hash",@"fallback-offline",@"insecure"];
    for (NSString *name in cases) @autoreleasepool {
        scenario=name;
        requests=0;
        root=[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        if (![FM createDirectoryAtPath:root withIntermediateDirectories:NO attributes:nil error:nil]) abort();
        NSString *live=[root stringByAppendingPathComponent:@"windows"];
        if (![windows_folder() isEqual:live]) abort();
        NSString *old=[live stringByAppendingPathComponent:@"previous"];
        BOOL first=[name isEqual:@"first"];
        if (!first && (![FM createDirectoryAtPath:live withIntermediateDirectories:NO attributes:nil error:nil] ||
                       ![good writeToFile:old atomically:YES])) abort();
        BOOL personal=[name hasPrefix:@"prepared"];
        NSString *marker=[name isEqual:@"prepared-ec"] ? @"arm64ec-windows/ntdll.dll" :
            [name isEqual:@"prepared-driver"] ? @"libvulkan_kosmickrisp.dylib" :
            [name isEqual:@"prepared-i386"] ? @"i386-windows/ntdll.dll" :
            [name isEqual:@"prepared-arm"] ? @"aarch64-windows/bcrypt.dll" :
            [name isEqual:@"prepared-compat"] ? @"compat" :
            [name isEqual:@"prepared-cert"] ? @"cacert.pem" :
            [name isEqual:@"prepared-list"] ? @"without.txt" :
            [name isEqual:@"prepared-loader"] ? @"libwindows.dylib" :
            [name isEqual:@"prepared-web"] ? @"web/index.html" :
            [name isEqual:@"prepared-proton"] ? @"prepared/lib/wine/aarch64-windows/proton.dylib" : @"aarch64-windows/code.dylib";
        NSString *personalFile=[live stringByAppendingPathComponent:marker];
        if (personal) {
            if (![FM createDirectoryAtPath:personalFile.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil] ||
                ![good writeToFile:personalFile atomically:YES]) abort();
            live=[root stringByAppendingPathComponent:@"windows-classic"];
        }
        zipData=[name isEqual:@"malformed"] ? [@"invalid" dataUsingEncoding:NSUTF8StringEncoding] : good;
        if ([name isEqual:@"incomplete"]) zipData=incomplete;
        if ([name isEqual:@"stale-zip"] && ![good writeToFile:[live stringByAppendingPathExtension:@"zip"] atomically:YES]) abort();
        if ([name isEqual:@"staging"] && ![good writeToFile:[live stringByAppendingString:@".new"] atomically:YES]) abort();
        NSString *hash=[name isEqual:@"wrong-hash"] ? sha256(NSData.data) : sha256(zipData);
        NSDictionary *manifest=@{@"urls":@[@"https://first.invalid/fixture.zip", [name isEqual:@"insecure"] ? @"http://second.invalid/fixture.zip" : @"https://second.invalid/fixture.zip"], @"sha256":hash,
                                 @"size":@(zipData.length+[name isEqual:@"wrong-size"])};
        if (![[NSJSONSerialization dataWithJSONObject:manifest options:0 error:nil] writeToFile:[root stringByAppendingPathComponent:@"pack.json"] atomically:YES]) abort();
        BOOL ok=windows_download(^(double part){});
        BOOL success=first || [name isEqual:@"replace"] || [name isEqual:@"staging"] || [name hasPrefix:@"fallback"] || (personal && ![name isEqual:@"prepared-error"]);
        BOOL previous=[[NSData dataWithContentsOfFile:old] isEqual:good];
        BOOL payload=[FM fileExistsAtPath:[live stringByAppendingPathComponent:@"libwindows.dylib"]];
        BOOL refused=[@[@"wrong-size",@"wrong-hash",@"stale-zip",@"http"] containsObject:name];
        int expected=[name isEqual:@"insecure"] ? 0 : refused || [name hasPrefix:@"fallback"] ? 2 : 1;
        BOOL pass=ok==success && windows_here()==success && previous==(personal || !success) && payload==success && requests==expected &&
            ![FM fileExistsAtPath:[live stringByAppendingString:@".new"]] && ![FM fileExistsAtPath:[live stringByAppendingString:@".zip"]];
        if (personal) {
            BOOL kept=[[NSData dataWithContentsOfFile:personalFile] isEqual:good];
            printf("personalKept=%d selectedClassic=%d\n",kept,[windows_folder() isEqual:live]);
            pass &= kept && [windows_folder() isEqual:live] && !prepared_windows();
            if (kept && success) {
                if (![FM removeItemAtPath:(![marker containsString:@"/"] ? personalFile : personalFile.stringByDeletingLastPathComponent) error:nil]) abort();
                pass &= [windows_folder() isEqual:live] && windows_here();
            }
        }
        if (success && ok && payload) {
            NSString *loader=[live stringByAppendingPathComponent:@"libwindows.dylib"];
            NSString *state=[live stringByAppendingPathComponent:@"windows.state"];
            if (first) {
                if (![FM removeItemAtPath:loader error:nil]) abort();
            } else if ([name isEqual:@"replace"]) {
                if (![NSData.data writeToFile:state atomically:YES]) abort();
            } else {
                if (![FM removeItemAtPath:state error:nil] ||
                    ![FM createSymbolicLinkAtPath:state withDestinationPath:loader error:nil]) abort();
            }
            if (windows_here()) pass=NO;
        }
        printf("%s installed=%d previous=%d pass=%d\n",name.UTF8String,ok,previous,pass);
        if(!pass) failed++;
        if (![FM removeItemAtPath:root error:nil]) abort();
    }
    root=[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    for (NSString *leaf in @[@"libwindows.dylib", @"windows.state", @"aarch64-windows/code.dylib",
                              @"prepared/lib/wine/aarch64-windows/proton.dylib",
                              @"web/index.html", @"web/page.mjs", @"web/thread.mjs", @"web/later.mjs",
                              @"web/worker.mjs", @"web/helpers.wasm", @"web/helpers-worker.wasm"]) {
        NSString *file=[personal_windows() stringByAppendingPathComponent:leaf];
        if (![FM createDirectoryAtPath:file.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil] ||
            ![NSData.data writeToFile:file atomically:YES]) abort();
        if (prepared_windows()) failed++;
        if (![good writeToFile:file atomically:YES]) abort();
    }
    if (!prepared_windows()) failed++;
    if (![FM removeItemAtPath:root error:nil]) abort();
    printf("cases=%lu failures=%d\n",(unsigned long)cases.count,failed);
    return failed!=0;
}}
