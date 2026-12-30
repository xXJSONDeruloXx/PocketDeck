// SPDX-License-Identifier: GPL-3.0-only
// Substitute the bundled build number and package list. No downloads or real Steam folders.
#import <Foundation/Foundation.h>
#if !TARGET_OS_SIMULATOR
#error Requires the simulator
#endif
@interface TestBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type;
@end
static NSData *answer;
static int attempts;
@interface OfflineSession : NSObject
@property(copy) void (^deliver)(void);
@end
@implementation OfflineSession
+ (instancetype)sharedSession { return [self new]; }
- (void)resume { self.deliver(); }
- (NSURLSessionDownloadTask *)downloadTaskWithRequest:(NSURLRequest *)r
    completionHandler:(void (^)(NSURL *,NSURLResponse *,NSError *))reply {
    self.deliver = ^{
        attempts++;
        if (!answer) { reply(nil,nil,[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorTimedOut userInfo:nil]); return; }
        NSURL *tmp = [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString]];
        if (![answer writeToURL:tmp atomically:YES]) abort();
        reply(tmp,[[NSHTTPURLResponse alloc] initWithURL:r.URL statusCode:200 HTTPVersion:nil headerFields:nil],nil);
    };
    return (id)self;
}
@end
#define NSURLSession OfflineSession
#define NSBundle TestBundle
#import "../app/ValveUpdate.m"
#undef NSURLSession
#undef NSBundle
@implementation TestBundle
+ (instancetype)mainBundle { return [self new]; }
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type {
    return [base stringByAppendingPathComponent:name];
}
@end
void shell_note(const char *fmt, ...) {}
static void put(NSString *file) {
    if (![FM createDirectoryAtPath:file.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil] ||
        ![@"42" writeToFile:file atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
}
int main(void) { @autoreleasepool {
    base = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    put([base stringByAppendingPathComponent:@"steam-build"]);
    NSString *steam = [base stringByAppendingPathComponent:@"steam"];
    put([steam stringByAppendingPathComponent:@"laid_out"]);
    NSString *receipt = at(@"42", [@"have/" stringByAppendingString:FOR_WINDOWS]);
    NSString *file = at(@"42", @"bins_misc_linuxarm64/steamclient.dll");
    put(at(@"42", @"complete"));
    put(at(@"42", @"bins_misc_linuxarm64/legacycompat/iscriptevaluator.exe"));
    put(at(@"42", @"bins_misc_linuxarm64/steamclient64.dll"));
    put(receipt);
    NSString *hash = [@"a" stringByPaddingToLength:64 withString:@"a" startingAtIndex:0];
    NSMutableDictionary *packages = [NSMutableDictionary new];
    for (NSString *name in @[FOR_WINDOWS, @"bins_osx", @"bins_client_osx", @"webkit_osx", @"webhelpers_osx", @"steamui_websrc_all", @"resources_all"]) {
        packages[name] = @[[name stringByAppendingString:@".zip.test"], hash, @42];
        put(at(@"42", [name stringByAppendingString:@"/sample"]));
        if (![hash writeToFile:at(@"42", [@"have/" stringByAppendingString:name]) atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
    }
    // Local ZIP with one file containing "fixture".
    NSData *zip = [[NSData alloc] initWithBase64EncodedString:@"UEsDBBQAAAAAAAAAIQDuQOUFBwAAAAcAAAAXAAAAbGVnYWN5Y29tcGF0L3NhbXBsZS50eHRmaXh0dXJlUEsBAhQDFAAAAAAAAAAhAO5A5QUHAAAABwAAABcAAAAAAAAAAAAAAIABAAAAAGxlZ2FjeWNvbXBhdC9zYW1wbGUudHh0UEsFBgAAAAABAAEARQAAADwAAAAAAA==" options:0];
    NSString *real = sha256(zip);
    packages[@"resources_all"] = @[@"resources_all.zip.test", real, @(zip.length)];
    if (![real writeToFile:at(@"42", @"have/resources_all") atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
    NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"packages":packages, @"version":@"42"} options:0 error:nil];
    if (![data writeToFile:[base stringByAppendingPathComponent:@"steam-packages"] atomically:YES]) abort();
    int ready = valve_pinned_here(), started = valve_local(steam, false) != nil;
    put(file);
    if (![FM removeItemAtPath:receipt error:nil]) abort();
    int missing = valve_pinned_here();
    if (![hash writeToFile:receipt atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
    NSString *folder = at(@"42", @"resources_all");
    if (![FM removeItemAtPath:folder error:nil]) abort();
    if (![FM createDirectoryAtPath:folder withIntermediateDirectories:NO attributes:nil error:nil]) abort();
    int empty = valve_pinned_here() || valve_local(steam, false) != nil;
    printf("emptyPackageAccepted=%d\n", empty);
    if (![FM removeItemAtPath:folder error:nil]) abort();
    int stale = valve_pinned_here() || valve_local(steam, false) != nil;
    put([folder stringByAppendingPathComponent:@"sample"]);
    NSString *note = at(@"42", @"have/resources_all");
    put(note);
    int mismatch = valve_pinned_here() || valve_local(steam, false) != nil;
    if (![real writeToFile:note atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
    printf("missingPackage=%d wrongDigest=%d\n", stale, mismatch);
    int incomplete = 0;
    NSString *manifest = [base stringByAppendingPathComponent:@"steam-packages"];
    for (NSString *key in @[FOR_WINDOWS, @"bins_osx", @"bins_client_osx", @"webkit_osx", @"webhelpers_osx", @"steamui_websrc_all"]) {
        NSMutableDictionary *partial = packages.mutableCopy;
        [partial removeObjectForKey:key];
        NSData *bad = [NSJSONSerialization dataWithJSONObject:@{@"packages":partial, @"version":@"42"} options:0 error:nil];
        if (![bad writeToFile:manifest atomically:YES]) abort();
        if (valve_pinned_here() || valve_local(steam, false) || valve_download_pinned(^(double part) {})) ++incomplete;
    }
    if (![data writeToFile:manifest atomically:YES]) abort();
    int invalid = 0;
    for (NSArray *entry in @[
        @[@"resources_all.zip.test", real, @YES],
        @[@"resources_all.zip.test", real, @1.5],
        @[@"resources_all.zip.", real, @(zip.length)],
        @[@"resources_all.zip.bad?query", real, @(zip.length)],
        @[@"resources_all.zip.test", [real stringByReplacingCharactersInRange:NSMakeRange(0, 1) withString:@"z"], @(zip.length)]
    ]) {
        NSMutableDictionary *broken = packages.mutableCopy;
        broken[@"resources_all"] = entry;
        NSData *bad = [NSJSONSerialization dataWithJSONObject:@{@"packages":broken, @"version":@"42"} options:0 error:nil];
        if (![bad writeToFile:manifest atomically:YES]) abort();
        if (pinned_packages(@"42")) invalid++;
    }
    if (![data writeToFile:manifest atomically:YES]) abort();
    printf("invalidMetadataAccepted=%d\n", invalid);
    printf("incompleteAccepted=%d\n", incomplete);
    int repaired = valve_pinned_here() && valve_local(steam, false) && valve_here();
    printf("ready=%d selected=%d missingReceipt=%d repaired=%d\n", ready, started, missing, repaired);
    if (![FM removeItemAtPath:[folder stringByAppendingPathComponent:@"sample"] error:nil]) abort();
    put(at(@"42", @"bins_osx/keep"));
    Tell progress = ^(double value) {};
    bool refused = !valve_download_pinned(progress) && !valve_pinned_here() && ![FM fileExistsAtPath:note];
    answer = zip;
    bool recovered = valve_download_pinned(progress) && valve_pinned_here() &&
        [FM fileExistsAtPath:at(@"42", @"bins_osx/keep")] &&
        [FM fileExistsAtPath:[folder stringByAppendingPathComponent:@"legacycompat/sample.txt"]];
    printf("offline=%d recovery=%d downloads=%d\n", refused, recovered, attempts);
    if (![FM removeItemAtPath:base error:nil]) abort();
    return empty || invalid || incomplete || ready || started || missing || stale || mismatch || !repaired || !refused || !recovered || attempts != 2;
}}
