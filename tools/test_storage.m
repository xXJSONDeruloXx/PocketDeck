// SPDX-License-Identifier: GPL-3.0-only
// What the storage page lists and deletes, in a made-up folder; runs on a Mac. "show <folder> [title...]" lists a copy of the app's folder instead, and deletes the titles given.
//   clang -fobjc-arc -Iapp -framework Foundation tools/test_storage.m tools/stand-ins.m -o test_storage && ./test_storage
#import <Foundation/Foundation.h>
#include <sys/clonefile.h>
static NSString *root;
static NSArray *sandbox(NSSearchPathDirectory dir, NSSearchPathDomainMask domain, BOOL expand) {
    return @[[root stringByAppendingPathComponent:dir == NSDocumentDirectory ? @"Documents" : dir == NSCachesDirectory ? @"Library/Caches" : @"Library/Application Support"]];
}
static NSString *sandbox_tmp(void) { return [root stringByAppendingPathComponent:@"tmp"]; }
#define NSSearchPathForDirectoriesInDomains sandbox
#define NSTemporaryDirectory sandbox_tmp
#import "../app/Storage.m"
void shell_note(const char *fmt, ...) {}
static NSString *path(NSString *p) { return [root stringByAppendingPathComponent:p]; }
NSArray<NSString *> *own_games(void) { return names(path(@"Documents/Games")); }
void own_game_remove(NSString *name) { clear(@[path([@"Documents/Games" stringByAppendingPathComponent:name])]); }
NSArray<NSString *> *valve_now(void) { return @[path(@"Documents/valve/200")]; }
NSArray<NSString *> *valve_spare(void) { return @[path(@"Documents/valve/100")]; }

static int checks, failures;
static void expect(bool ok, NSString *what) { checks++; if (!ok) { failures++; printf("FAIL %s\n", what.UTF8String); } }
#define S @"Library/Application Support/home/Steam/"
enum { MB = 1 << 20, INSTALLED = 1700000000 };
static void put(NSString *at, int mb, time_t when) {
    at = path(at);
    [FM createDirectoryAtPath:at.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    NSMutableData *d = [NSMutableData dataWithLength:mb * MB ?: 10];
    arc4random_buf(d.mutableBytes, d.length);
    if (![d writeToFile:at options:0 error:nil] || ![FM setAttributes:@{NSFileModificationDate: [NSDate dateWithTimeIntervalSince1970:when]} ofItemAtPath:at error:nil]) abort();
}
static void part(NSMutableData *to, int field, NSData *d) {
    [to appendBytes:(uint8_t[]){field << 3 | 2, (d.length & 127) | 128, d.length >> 7} length:3];
    [to appendData:d];
}
static void listed(NSString *id, NSArray<NSString *> *files, int encrypted) {
    NSMutableData *names = [NSMutableData new], *all = [NSMutableData new];
    for (NSString *f in files) {
        NSMutableData *entry = [NSMutableData new];
        part(entry, 1, [f dataUsingEncoding:NSUTF8StringEncoding]);
        [entry appendBytes:(uint8_t[]){2 << 3, 200, 1} length:3];  // its size
        part(names, 1, entry);
    }
    [all appendBytes:(uint32_t[]){0x71F617D0, (uint32_t)names.length} length:8];
    [all appendData:names];
    [all appendBytes:(uint32_t[]){0x1F4812BE, 2} length:8];
    [all appendBytes:(uint8_t[]){4 << 3, encrypted} length:2];
    [all appendBytes:(uint32_t[]){0x32C415AB, 0} length:8];
    NSString *at = path([NSString stringWithFormat:S @"depotcache/%@1_77.manifest", id]);
    [FM createDirectoryAtPath:at.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    if (![all writeToFile:at atomically:YES]) abort();
}
static void game(NSString *id, NSString *name, NSString *dir, time_t installed) {
    NSString *m = [NSString stringWithFormat:@"\"AppState\"\n{\n\t\"appid\"\t\t\"%@\"\n\t\"name\"\t\t\"%@\"\n\t\"installdir\"\t\t\"%@\"\n\t\"LastUpdated\"\t\t\"%ld\"\n%@}\n", id, name, dir, installed,
        installed ? [NSString stringWithFormat:@"\t\"InstalledDepots\"\n\t{\n\t\t\"%@1\"\n\t\t{\n\t\t\t\"manifest\"\t\t\"77\"\n\t\t}\n\t}\n\t\"StagedDepots\"\n\t{\n\t\t\"5\"\n\t\t{\n\t\t\t\"manifest\"\t\t\"1\"\n\t\t}\n\t}\n", id] : @""];
    [FM createDirectoryAtPath:path(S @"steamapps") withIntermediateDirectories:YES attributes:nil error:nil];
    if (![m writeToFile:path([NSString stringWithFormat:S @"steamapps/appmanifest_%@.acf", id]) atomically:YES encoding:NSUTF8StringEncoding error:nil]) abort();
}
static NSDictionary *find(NSString *title) {
    for (NSDictionary *i in storage_list()) if ([i[@"title"] isEqual:title]) return i;
    return nil;
}
static bool is(NSString *at) { return [FM fileExistsAtPath:path(at)]; }
static long long mb(NSDictionary *i) { return ([i[@"size"] longLongValue] + MB / 2) / MB; }
static void delete(NSString *title) { void (^b)(void) = find(title)[@"remove"]; expect(b != nil, [title stringByAppendingString:@" can be deleted"]); if (b) b(); }

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc > 2) {
            root = @(argv[2]);
            for (NSDictionary *i in storage_list()) printf("%d %8.1f MB  %s | %s\n", [i[@"group"] intValue], [i[@"size"] doubleValue] / 1e6, [i[@"title"] UTF8String], [i[@"detail"] UTF8String]);
            for (int i = 3; i < argc; i++) delete(@(argv[i]));
            return failures;
        }
        root = [NSHomeDirectory() stringByAppendingPathComponent:[@".test-storage-" stringByAppendingString:NSUUID.UUID.UUIDString]];
        game(@"10", @"Game \\\"One\\\"", @"One", INSTALLED);
        put(S @"steamapps/common/One/data/big.pak", 8, INSTALLED - 50);
        put(S @"steamapps/common/One/saves/slot1.sav", 0, INSTALLED + 5000);
        put(S @"steamapps/common/One/saves/before-an-update.sav", 0, INSTALLED - 5000);
        listed(@"10", @[@"Data", @"Data\\Big.pak"], 0);
        put(S @"steamapps/shadercache/10/x", 2, INSTALLED);
        put(S @"steamapps/workshop/content/10/mod", 1, INSTALLED);
        put(S @"steamapps/workshop/appworkshop_10.acf", 0, INSTALLED);
        put(S @"steamapps/compatdata/10/pfx/save", 3, INSTALLED);
        put(S @"userdata/1/10/remote/save", 0, INSTALLED);
        game(@"20", @"Half", @"Half", 0);  // never installed completely
        put(S @"steamapps/common/Half/save-from-before", 2, INSTALLED + 9);
        put(S @"steamapps/downloading/20/part", 4, INSTALLED + 9);
        game(@"30", @"Pair A", @"Pair", INSTALLED); game(@"31", @"Pair B", @"Pair", INSTALLED);  // one folder for both
        put(S @"steamapps/common/Pair/data", 5, INSTALLED - 1);
        game(@"32", @"Variant A", @"Mixed", INSTALLED); game(@"33", @"Variant B", @"mixed", INSTALLED);
        put(S @"steamapps/common/Mixed/data", 1, INSTALLED);
        listed(@"32", @[@"data"], 0); listed(@"33", @[@"data"], 0);
        listed(@"30", @[@"data"], 0); listed(@"31", @[@"data"], 0);
        game(@"40", @"Bad", @"..", INSTALLED); game(@"41", @"Bad", @"", INSTALLED); game(@"42", @"Bad", @"../../config", INSTALLED);
        game(@"50", @"Proton 11.0", @"Proton 11.0", INSTALLED);
        put(S @"steamapps/common/Proton 11.0/files/a.dll", 6, INSTALLED - 1);
        game(@"60", @"No list", @"NoList", INSTALLED);
        put(S @"steamapps/common/NoList/a", 1, INSTALLED);
        game(@"61", @"Unreadable", @"Unreadable", INSTALLED);
        listed(@"61", @[@"c2VjcmV0"], 1);
        put(S @"steamapps/common/Steam Controller Configs/1/layout", 2, INSTALLED);
        put(S @"steamapps/common/Gone/data", 3, INSTALLED);
        put(S @"steamapps/shadercache/99/x", 2, INSTALLED);
        put(S @"config/htmlcache/Default/Cache/a", 3, INSTALLED);
        put(S @"config/htmlcache/Default/Cookies", 0, INSTALLED);
        put(S @"config/loginusers.vdf", 0, INSTALLED);
        put(S @"config/config.vdf", 0, INSTALLED);
        put(@"Library/Caches/dxmt/a", 1, INSTALLED);
        put(@"tmp/a", 1, INSTALLED);
        put(@"Documents/Games/Mine/mine.exe", 2, INSTALLED);
        put(@"Documents/windows/libwindows.dylib", 1, INSTALLED);
        put(@"Documents/valve/200/client", 4, INSTALLED);
        put(@"Documents/valve/100/old", 2, INSTALLED);
        if (clonefile(path(@"Documents/valve/200/client").fileSystemRepresentation, path(@"Documents/valve/100/client").fileSystemRepresentation, 0) ||
            clonefile(path(@"Documents/valve/200/client").fileSystemRepresentation, path(S @"client").fileSystemRepresentation, 0)) abort();
        [FM createSymbolicLinkAtPath:path(S @"steamapps/common/One/outside") withDestinationPath:path(S @"config") error:nil];

        expect(mb(find(@"Game \"One\"")) == 11, @"size of a game with what belongs to it");
        expect(mb(find(@"Half")) == 6, @"size of an unfinished one");
        expect(mb(find(@"Other copies of Steam")) == 2, @"shared contents are not counted for the old copy");
        expect(mb(find(@"Temporary files")) == 7, @"size of temporary files");
        expect(!find(@"Bad"), @"a manifest that leads elsewhere");
        expect(!find(@"Rest of Gone"), @"no rests while a game's folder is not known");
        for (NSString *n in @[@"40", @"41", @"42"]) [FM removeItemAtPath:path([NSString stringWithFormat:S @"steamapps/appmanifest_%@.acf", n]) error:nil];
        expect(mb(find(@"Steam and PocketDeck")) == 7, @"size of what is in use");  // 4 + 1 + the layouts' 2, the clone once
        expect(!find(@"Rest of Steam Controller Configs") && find(@"Rest of Gone"), @"rests of games");
        for (NSString *n in @[@"No list", @"Unreadable"]) expect([find(n)[@"ask"] containsString:@"with any saves"], @"says that saves in the folder go too");
        expect([find(@"Game \"One\"")[@"ask"] containsString:@"saves stay"], @"says that saves stay");
        expect([find(@"Half")[@"detail"] length], @"says that it is not complete");
        delete(@"No list");
        expect(!is(S @"steamapps/common/NoList"), @"without a list the folder goes");

        delete(@"Game \"One\"");
        expect(!is(S @"steamapps/appmanifest_10.acf") && !is(S @"steamapps/common/One/data") && !is(S @"steamapps/shadercache/10") && !is(S @"steamapps/workshop/content/10") &&
               !is(S @"steamapps/workshop/appworkshop_10.acf"), @"the game is gone");
        expect(is(S @"steamapps/common/One/saves/slot1.sav") && is(S @"steamapps/common/One/saves/before-an-update.sav") && is(S @"steamapps/compatdata/10/pfx/save") && is(S @"userdata/1/10/remote/save"), @"its saves stay");
        expect(is(S @"config/loginusers.vdf"), @"a link is not followed");
        delete(@"Half");
        expect(is(S @"steamapps/common/Half/save-from-before") && find(@"Rest of Half") && !is(S @"steamapps/downloading/20"), @"an unfinished download goes, older files stay");
        delete(@"Variant A");
        expect(is(S @"steamapps/common/Mixed/data"), @"keep data for another spelling of the folder");
        bool same = is(S @"steamapps/common/mixed/data");
        delete(@"Variant B");
        expect(is(S @"steamapps/common/Mixed/data") != same, @"only remove listed files in the resolved folder");
        delete(@"Pair A");
        expect(is(S @"steamapps/common/Pair/data"), @"the other game keeps the folder");
        delete(@"Pair B");
        expect(!is(S @"steamapps/common/Pair"), @"the last one takes it along");
        delete(@"Temporary files");
        expect(!is(S @"config/htmlcache/Default/Cache") && !is(@"tmp/a") && !is(@"Library/Caches/dxmt") && !is(S @"steamapps/shadercache/99"), @"temporary files are gone");
        expect(is(S @"config/htmlcache/Default/Cookies") && is(S @"config/config.vdf") && is(@"tmp") && is(@"Library/Caches"), @"the login stays");
        delete(@"Other copies of Steam");
        expect(!is(@"Documents/valve/100") && is(@"Documents/valve/200/client") && is(S @"client"), @"Steam itself stays");
        delete(@"Mine"); delete(@"Rest of Gone");
        expect(!is(@"Documents/Games/Mine") && !is(S @"steamapps/common/Gone") && is(S @"steamapps/common/Steam Controller Configs/1/layout"), @"own games and rests");
        expect(storage_free() > 0, @"free space");
        [FM removeItemAtPath:root error:nil];
        printf("storage checks=%d failures=%d\n", checks, failures);
        return failures != 0;
    }
}
