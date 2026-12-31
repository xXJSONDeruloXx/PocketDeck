// SPDX-License-Identifier: GPL-3.0-only
// Simulator only. No real application directories, connections, pairing or Steam.
#import <UIKit/UIKit.h>
#include <arpa/inet.h>
#include "../app/Name.h"
#include <unistd.h>
#include <poll.h>
#include <errno.h>
#include <stdio.h>
#if !TARGET_OS_SIMULATOR
#error simulator only
#endif
static NSString *root;
static NSArray *sandboxDirs(NSSearchPathDirectory dir, NSSearchPathDomainMask domain, BOOL expand) {
    if (!root) abort();
    return @[root];
}
static int exhausted(int family, int type, int protocol) {
    errno = EMFILE;
    return -1;
}
#define NSSearchPathForDirectoriesInDomains sandboxDirs
#define socket exhausted
#import "../app/Unlock.m"
#undef socket
#undef NSSearchPathForDirectoriesInDomains
#define main unused_setup_main
#import "../app/Setup.m"
#undef main
static bool reject;
int unlock_check(const char *address, uint16_t port, const void *data, size_t len) {
    if (!reject) abort();
    return UNLOCK_NOT_PAIRED;  // Inject a rejection only. No transport.
}
bool unlock_pair(void *host, int fd, const char *path, UnlockSay say) { abort(); }
void *unlock_host(void (*tell)(const char *, const char *)) { abort(); }
bool shell_unlocked(void) { return false; }
bool valve_here(void) { return false; }
bool windows_here(void) { return false; }
bool windows_download(Tell cb) { abort(); }
bool valve_download(Tell cb) { abort(); }
bool valve_pinned_here(void) { return false; }
bool valve_download_pinned(Tell cb) { abort(); }
NSString *valve_local(NSString *s, bool prepare) { abort(); }
NSString *shell_signed_start(UIWindow *w, NSString *s, bool prepare) { abort(); }
void valve_forget(void) { abort(); }
NSString *valve_use(NSString *s) { abort(); }
NSString *shell_start(UIWindow *w, NSString *s) { abort(); }
void shell_notes(void) {}
void shell_note(const char *fmt, ...) {}
const char *shell_last_note(void) { return ""; }
NSString *shell_device(void) { return @"test"; }
void shell_leave_debugger(void) { abort(); }
@interface StorageSetup : Setup
@end
@implementation StorageSetup
- (bool)own { return true; }
- (void)refresh {}
- (void)measure {}
@end
static unsigned checks, failures;
static void expect(BOOL ok, const char *name) {
    ++checks;
    if (!ok) { printf("FAIL %s\n", name); ++failures; }
}
int main(void) {
    @autoreleasepool {
        if (NSBundle.mainBundle.bundleIdentifier) return 2;
        // No file removal or network calls. Exercise Done while the background delete is pending.
        StorageSetup *page = [StorageSetup new];
        page.storage = page.clearing = true;
        [page openStorage:false];
        expect(page.storage, "keep setup out of reach while deleting");
        page.storage = page.clearing = false;
        page.busy = true;
        [page openStorage:true];
        expect(!page.storage, "storage during download");
        page.busy = false; page.copying = true;
        [page openStorage:true];
        expect(!page.storage, "storage during import");
        page.copying = false;
        [page openStorage:true];
        expect(page.storage, "storage available again");
        [page openStorage:false];
        expect(!page.storage, "can leave when idle");
        NSFileManager *fm = NSFileManager.defaultManager;
        NSData *marker = [@"fixture" dataUsingEncoding:NSUTF8StringEncoding];
        for (int mode = 0; mode < 4; ++mode) {
            root = [NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
            if (![fm createDirectoryAtPath:root withIntermediateDirectories:NO attributes:nil error:NULL]) abort();
            NSString *path = pairing_file();
            if (![path hasPrefix:[root stringByAppendingString:@"/"]]) abort();
            if (mode < 2) {
                // A directory is present but cannot be read as a regular file.
                if (![fm createDirectoryAtPath:path withIntermediateDirectories:NO attributes:nil error:NULL]) abort();
                if ([NSData dataWithContentsOfFile:path]) abort();
                path = [path stringByAppendingPathComponent:@"marker"];
            }
            if (![marker writeToFile:path atomically:YES]) abort();
            StorageSetup *s = [StorageSetup new];
            reject = mode == 3;
            if (reject) {
                s.starting = false;
                [s look];
                NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:2];
                while (s.looking && limit.timeIntervalSinceNow > 0)
                    [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.01]];
                expect(!s.looking && [s.problem isEqual:NOT_PAIRED], "rejection received");
                expect(![fm fileExistsAtPath:path], "explicit rejection still invalidates");
                expect(!s.started && s.vpn != 1, "no start on rejection");
                if (![fm removeItemAtPath:root error:NULL]) abort();
                continue;
            }
            s.starting = mode != 0;
            if (!mode) [s look]; else [s askHelper];
            expect([marker isEqualToData:[NSData dataWithContentsOfFile:path]],
                   !mode ? "look read error lost marker" : mode == 1 ? "startup read error lost marker" : "local socket error lost marker");
            expect(!s.looking && !s.starting && !s.asking && !s.started && s.vpn != 1, "fail closed");
            expect(![s.problem isEqual:NOT_PAIRED], "local error misclassified as rejection");
            if (![fm removeItemAtPath:root error:NULL]) abort();
        }
        printf("storage checks=%u failures=%u\n", checks, failures);
        return failures ? 1 : 0;
    }
}

// No interaction with the local game catalogue in this fixture.
NSArray<NSString *> *own_games(void) { abort(); }
void own_game_add(UIViewController *on, void (^said)(NSString *, bool)) { abort(); }
void own_game_remove(NSString *name) { abort(); }
NSArray<NSDictionary *> *storage_list(void) { abort(); }
long long storage_free(void) { return 0; }
