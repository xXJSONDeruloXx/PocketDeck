// SPDX-License-Identifier: GPL-3.0-only
// The first start of the app that needs no unlock: it leaves Valve's Chromium out, and then has to be content without it.
#import <Foundation/Foundation.h>
#if !TARGET_OS_SIMULATOR
#error Requires the simulator
#endif
@interface TestBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type;
@end
#define NSBundle TestBundle
#import "../app/ValveUpdate.m"
#undef NSBundle
@implementation TestBundle
+ (instancetype)mainBundle { return [self new]; }
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type { return [base stringByAppendingPathComponent:name]; }
@end
bool shell_standalone(void) { return true; }
void shell_note(const char *fmt, ...) {}
static void put(NSString *file, NSString *text) {
    if (![FM createDirectoryAtPath:file.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil] ||
        ![text writeToFile:file atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
}
int main(void) { @autoreleasepool {
    base = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    NSString *hash = [@"a" stringByPaddingToLength:64 withString:@"a" startingAtIndex:0];
    NSMutableDictionary *packages = [NSMutableDictionary new];
    put([base stringByAppendingPathComponent:@"steam-build"], @"42");
    put(at(@"42", @"complete"), @"");
    for (NSString *file in @[@"legacycompat/iscriptevaluator.exe", @"steamclient.dll", @"steamclient64.dll"])
        put(at(@"42", [FOR_WINDOWS stringByAppendingPathComponent:file]), @"42");
    for (NSString *name in @[FOR_WINDOWS, @"bins_osx", @"bins_client_osx", @"webkit_osx", @"webhelpers_osx", @"steamui_websrc_all"]) {
        packages[name] = @[[name stringByAppendingString:@".zip.test"], hash, @42];
        if ([name hasPrefix:@"web"]) continue;
        put(at(@"42", [name stringByAppendingString:@"/sample"]), @"42");
        put(at(@"42", [@"have/" stringByAppendingString:name]), hash);
    }
    NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"packages":packages, @"version":@"42"} options:0 error:nil];
    if (![data writeToFile:[base stringByAppendingPathComponent:@"steam-packages"] atomically:YES]) abort();
    int ready = valve_pinned_here();
    if (![FM removeItemAtPath:at(@"42", @"have/bins_osx") error:nil]) abort();
    int missing = valve_pinned_here();
    printf("ready=%d withoutSteam=%d\n", ready, missing);
    if (![FM removeItemAtPath:base error:nil]) abort();
    return !ready || missing;
}}
