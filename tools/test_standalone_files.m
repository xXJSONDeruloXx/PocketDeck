// SPDX-License-Identifier: GPL-3.0-only
// Compile with ARC, Foundation and zlib. No Steam files or network required.
#import "../app/ValveUpdate.m"

static bool standalone;
bool shell_standalone(void) { return standalone; }
bool shell_development(void) { return false; }
NSString *shell_folder(NSString *s) { return s; }
void shell_note(const char *fmt, ...) {}

static int check(NSString *root, NSArray *names) {
    NSFileManager *fm = NSFileManager.defaultManager;
    for (NSString *name in names) {
        NSString *path = [root stringByAppendingPathComponent:name];
        if (![fm createDirectoryAtPath:path.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil] ||
            ![@"ok" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil]) return 1;
    }
    if (!wine_files(root)) return 2;
    for (NSString *name in names) {
        NSString *path = [root stringByAppendingPathComponent:name];
        if (![fm removeItemAtPath:path error:nil]) return 3;
        if (wine_files(root)) { fprintf(stderr, "accepted missing %s\n", name.UTF8String); return 4; }
        if (![NSData.data writeToFile:path atomically:YES] || wine_files(root) || ![fm removeItemAtPath:path error:nil]) return 5;
        if (![fm createSymbolicLinkAtPath:path withDestinationPath:root error:nil] || wine_files(root) ||
            ![fm removeItemAtPath:path error:nil]) return 6;
        if (![fm createDirectoryAtPath:path withIntermediateDirectories:NO attributes:nil error:nil] ||
            wine_files(root) || ![fm removeItemAtPath:path error:nil]) return 7;
        if (![@"ok" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:nil] || !wine_files(root)) return 8;
    }
    return 0;
}

int main(void) {
    @autoreleasepool {
        NSString *root = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
        int result = check(root, @[@"libwindows.dylib", @"windows.state"]);
        standalone = true;
        if (!result && wine_files(root)) result = 9;
        if (!result) result = check(root, @[@"arm64ec-windows/libarm64ecfex.dll", @"arm64ec-windows/ntdll.dll",
            @"aarch64-windows/libwow64fex.dll", @"aarch64-windows/ntdll.dll", @"i386-windows/ntdll.dll", @"cacert.pem"]);
        [NSFileManager.defaultManager removeItemAtPath:root error:nil];
        return result;
    }
}
