// What takes up the iPhone's space here and can go: games, temporary files, copies of Steam that are no longer used. Only for before Steam starts, which
// then finds such a game not installed. Saves stay: Steam would take a save that is gone for one the player deleted, and delete it in its cloud too.
#import <Foundation/Foundation.h>
#include "Name.h"
#include <fts.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

#define FM NSFileManager.defaultManager
extern NSString *shell_folder(NSString *name);  // shell.m
extern NSArray<NSString *> *own_games(void), *valve_now(void), *valve_spare(void);  // OwnGames.m, ValveUpdate.m
extern void own_game_remove(NSString *name), shell_note(const char *fmt, ...);
enum { GAMES, OTHER, KEPT };

static NSString *folder(NSSearchPathDirectory which, NSString *in) { return [NSSearchPathForDirectoriesInDomains(which, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:in]; }
static NSString *steam(NSString *in) { return [folder(NSApplicationSupportDirectory, [shell_folder(@"home") stringByAppendingString:@"/Steam"]) stringByAppendingPathComponent:in]; }
static NSArray<NSString *> *names(NSString *at) { return [FM contentsOfDirectoryAtPath:at error:nil] ?: @[]; }
// A name that Steam wrote into a file must not lead out of its folder, nor be the folder.
static bool plain(NSString *name) { return name.length && ![name containsString:@"/"] && ![name isEqual:@"."] && ![name isEqual:@".."]; }
static bool number(NSString *name) { return name.length && ![name stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"0123456789"]].length; }

// Files that share their contents, as the app's copies of Valve's do, count once.
static uint64_t shared_with(const char *path) {
    struct attrlist want = {.bitmapcount = ATTR_BIT_MAP_COUNT, .forkattr = ATTR_CMNEXT_CLONEID};
    struct { uint32_t size; uint64_t id; } __attribute__((packed, aligned(4))) got = {0};
    return getattrlist(path, &want, &got, sizeof got, FSOPT_ATTR_CMN_EXTENDED | FSOPT_NOFOLLOW) || got.size < sizeof got ? 0 : got.id;
}
static long long size(NSArray<NSString *> *paths, NSMutableSet *seen) {
    long long all = 0;
    for (NSString *path in paths) {
        FTS *tree = fts_open((char *[]){(char *)path.fileSystemRepresentation, NULL}, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
        for (FTSENT *e; tree && (e = fts_read(tree));) {
            if (e->fts_info != FTS_F || !e->fts_statp->st_blocks) continue;
            @autoreleasepool {
                uint64_t data = shared_with(e->fts_accpath);
                id key = data ? @(data) : [NSString stringWithFormat:@"%llu", e->fts_statp->st_ino];
                if ([seen containsObject:key]) continue;
                [seen addObject:key];
            }
            all += e->fts_statp->st_blocks * 512LL;
        }
        if (tree) fts_close(tree);
    }
    return all;
}
static void clear(NSArray<NSString *> *paths) { for (NSString *p in paths) [FM removeItemAtPath:p error:nil]; }
static NSArray<NSString *> *inside(NSString *at) {
    NSMutableArray *a = [NSMutableArray new];
    for (NSString *n in names(at)) [a addObject:[at stringByAppendingPathComponent:n]];
    return a;
}

// Steam's list of the files of one installed part of a game (a protocol buffer: field 1 of each entry is the path), nil if it is not there or not readable
static bool number_at(const uint8_t **p, const uint8_t *end, uint64_t *n) {
    *n = 0;
    for (int shift = 0; *p < end && shift < 64; shift += 7) {
        uint8_t b = *(*p)++;
        *n |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) return true;
    }
    return false;
}
static bool each(const uint8_t *p, const uint8_t *end, bool (^field)(uint64_t number, const uint8_t *data, uint64_t value)) {
    while (p < end) {
        uint64_t key, n;
        if (!number_at(&p, end, &key)) return false;
        int kind = key & 7;
        if (kind == 1 || kind == 5) n = kind == 1 ? 8 : 4;
        else if ((kind && kind != 2) || !number_at(&p, end, &n)) return false;
        if (kind && n > (uint64_t)(end - p)) return false;
        if (!field(key >> 3, kind == 2 ? p : NULL, n)) return false;
        if (kind) p += n;
    }
    return true;
}
static NSArray<NSString *> *files_of(NSString *list) {
    NSData *d = [NSData dataWithContentsOfFile:list];
    const uint8_t *p = d.bytes, *end = p + d.length;
    NSMutableArray *files = [NSMutableArray new];
    bool plain_names = false, any = false;
    for (uint32_t head[2]; end - p >= 8; p += head[1]) {
        memcpy(head, p, 8); p += 8;
        if (head[1] > (size_t)(end - p)) return nil;
        if (head[0] == 0x71F617D0) any = each(p, p + head[1], ^bool(uint64_t n, const uint8_t *entry, uint64_t size) {
            return n != 1 || !entry || each(entry, entry + size, ^bool(uint64_t n, const uint8_t *name, uint64_t size) {
                NSString *s = n == 1 && name ? [[NSString alloc] initWithBytes:name length:size encoding:NSUTF8StringEncoding] : nil;
                if (s) [files addObject:[s stringByReplacingOccurrencesOfString:@"\\" withString:@"/"].lowercaseString];
                return n != 1 || s;
            });
        });
        else if (head[0] == 0x1F4812BE) {
            __block bool encrypted = false;
            plain_names = each(p, p + head[1], ^bool(uint64_t n, const uint8_t *data, uint64_t value) { encrypted |= n == 4 && value; return true; }) && !encrypted;
        }
    }
    return any && plain_names ? files : nil;
}
static NSSet<NSString *> *installed_files(NSString *manifest) {
    NSMutableSet *all = [NSMutableSet new];
    NSRange from = [manifest rangeOfString:@"\"InstalledDepots\""];
    if (from.location == NSNotFound) return all;
    NSRange to = [manifest rangeOfString:@"\n\t}" options:0 range:NSMakeRange(NSMaxRange(from), manifest.length - NSMaxRange(from))];
    if (to.location == NSNotFound) return nil;
    NSRegularExpression *part = [NSRegularExpression regularExpressionWithPattern:@"\"(\\d+)\"\\s*\\{\\s*\"manifest\"\\s+\"(\\d+)\"" options:0 error:nil];
    for (NSTextCheckingResult *m in [part matchesInString:manifest options:0 range:NSMakeRange(from.location, to.location - from.location)]) {
        NSArray *files = files_of(steam([NSString stringWithFormat:@"depotcache/%@_%@.manifest", [manifest substringWithRange:[m rangeAtIndex:1]], [manifest substringWithRange:[m rangeAtIndex:2]]]));
        if (!files) return nil;
        [all addObjectsFromArray:files];
    }
    return all;
}
// As when Steam uninstalls it, a game's folder keeps what Steam did not put there: a few games have their saves in it.
static void clear_game(NSString *at, NSSet<NSString *> *files) {
    if (!files) return clear(@[at]);
    size_t skip = strlen(at.fileSystemRepresentation) + 1;
    FTS *tree = fts_open((char *[]){(char *)at.fileSystemRepresentation, NULL}, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    for (FTSENT *e; tree && (e = fts_read(tree));) @autoreleasepool {
        if (e->fts_info == FTS_DP) rmdir(e->fts_accpath);  // only an empty one goes
        else if (e->fts_info == FTS_SL || e->fts_info == FTS_SLNONE || (e->fts_info == FTS_F && [files containsObject:@(e->fts_path + skip).lowercaseString])) unlink(e->fts_accpath);
    }
    if (tree) fts_close(tree);
}

static NSString *value(NSString *manifest, NSString *name) {
    NSRegularExpression *r = [NSRegularExpression regularExpressionWithPattern:[NSString stringWithFormat:@"\"%@\"\\s+\"((?:[^\"\\\\]|\\\\.)*)\"", name] options:NSRegularExpressionCaseInsensitive error:nil];
    NSTextCheckingResult *m = [r firstMatchInString:manifest options:0 range:NSMakeRange(0, manifest.length)];
    return m ? [[manifest substringWithRange:[m rangeAtIndex:1]] stringByReplacingOccurrencesOfString:@"\\\"" withString:@"\""] : nil;
}

static NSDictionary *item(int group, NSString *title, NSString *detail, NSString *ask, long long bytes, void (^remove)(void)) {
    NSMutableDictionary *i = [@{@"group": @(group), @"title": title, @"detail": detail ?: @"", @"ask": ask ?: @"", @"size": @(bytes)} mutableCopy];
    if (remove) i[@"remove"] = remove;
    return i;
}

long long storage_free(void) {
    NSNumber *n = nil;
    [[NSURL fileURLWithPath:NSHomeDirectory()] getResourceValue:&n forKey:NSURLVolumeAvailableCapacityForImportantUsageKey error:nil];
    return n.longLongValue;
}

// {group, title, detail, size, ask: the words for deleting it, remove: does it}, the largest first. Takes a while.
NSArray<NSDictionary *> *storage_list(void) {
    NSMutableArray *all = [NSMutableArray new];
    NSMutableSet *seen = [NSMutableSet new], *folders = [NSMutableSet setWithObject:@"steam controller configs"], *twice = [NSMutableSet new], *apps = [NSMutableSet new];
    NSMutableDictionary *games = [NSMutableDictionary new];
    bool unknown = false;  // which folder a game is in
    long long needed = size([valve_now() arrayByAddingObjectsFromArray:@[folder(NSDocumentDirectory, @"windows"), folder(NSApplicationSupportDirectory, @"windows-classic")]], seen);

    for (NSString *f in names(steam(@"steamapps"))) {
        if (![f hasPrefix:@"appmanifest_"] || ![f.pathExtension isEqual:@"acf"]) continue;
        NSString *id = [f.stringByDeletingPathExtension substringFromIndex:12];
        if (!number(id)) continue;
        [apps addObject:id];
        NSString *at = [steam(@"steamapps") stringByAppendingPathComponent:f];
        NSString *manifest = [NSString stringWithContentsOfFile:at encoding:NSUTF8StringEncoding error:nil] ?: [NSString stringWithContentsOfFile:at encoding:NSISOLatin1StringEncoding error:nil] ?: @"";
        NSString *dir = value(manifest, @"installdir");
        if (!plain(dir)) { unknown = true; continue; }
        if ([folders containsObject:dir.lowercaseString]) [twice addObject:dir.lowercaseString];
        [folders addObject:dir.lowercaseString];
        games[id] = @[value(manifest, @"name") ?: dir, dir, manifest];
    }
    for (NSString *id in games) {
        NSString *name = games[id][0], *common = [steam(@"steamapps/common") stringByAppendingPathComponent:games[id][1]];
        NSSet *files = installed_files(games[id][2]);
        bool unfinished = value(games[id][2], @"LastUpdated").longLongValue == 0;
        bool with_another = [twice containsObject:[games[id][1] lowercaseString]], tool = [name hasPrefix:@"Proton"] || [name hasPrefix:@"Steam Linux Runtime"] || [name hasPrefix:@"Steamworks Common"];
        NSMutableArray *rest = [NSMutableArray new];
        for (NSString *d in @[@"steamapps/downloading", @"steamapps/shadercache", @"steamapps/workshop/content", @"steamapps/workshop/downloads"]) [rest addObject:[steam(d) stringByAppendingPathComponent:id]];
        NSString *manifest = steam([NSString stringWithFormat:@"steamapps/appmanifest_%@.acf", id]), *workshop = steam([NSString stringWithFormat:@"steamapps/workshop/appworkshop_%@.acf", id]);
        [all addObject:item(GAMES, name, tool ? @"Steam gets it again for the next Windows game" : unfinished ? @"Not downloaded completely" : nil,
                             tool ? @"Delete" : files ? @"Delete the game. Its saves stay." : @"Delete the game, with any saves in its own folder", size([rest arrayByAddingObject:common], seen), ^{
            // The manifest first: what is left if this ends early is then not taken for an installed game.
            if (unlink(manifest.fileSystemRepresentation)) return;
            clear([rest arrayByAddingObject:workshop]);
            if (!with_another) clear_game(common, files);
            shell_note("storage: app %s deleted", id.UTF8String);
        })];
    }
    for (NSString *name in own_games())
        [all addObject:item(GAMES, name, @"Not from Steam", @"Delete the game and its files", size(@[folder(NSDocumentDirectory, [@"Games" stringByAppendingPathComponent:name])], seen), ^{ own_game_remove(name); })];

    for (NSString *dir in names(steam(@"steamapps/common"))) {
        if (unknown || [folders containsObject:dir.lowercaseString] || [dir hasPrefix:@"."]) continue;
        NSString *at = [steam(@"steamapps/common") stringByAppendingPathComponent:dir];
        [all addObject:item(OTHER, [@"Rest of " stringByAppendingString:dir], @"No longer installed. A few games keep saves there.", @"Delete, with any saves in it", size(@[at], seen), ^{ clear(@[at]); })];
    }

    NSArray *spare = valve_spare();
    [all addObject:item(OTHER, @"Other copies of Steam", @"From before or during an update", @"Delete", size(spare, seen), ^{ clear(spare); })];

    // Of Steam's pages only what they fetch or make again. The login is beside it.
    NSMutableArray *temporary = [NSMutableArray new];
    for (NSString *d in @[@"", @"Default/"]) for (NSString *n in @[@"Cache", @"Code Cache", @"GPUCache", @"ShaderCache", @"GrShaderCache", @"GraphiteDawnCache", @"DawnGraphiteCache", @"DawnWebGPUCache"])
        [temporary addObject:steam([NSString stringWithFormat:@"config/htmlcache/%@%@", d, n])];
    for (NSString *n in @[@"appcache/httpcache", @"appcache/librarycache", @"logs", @"dumps", @"steamapps/temp"]) [temporary addObject:steam(n)];
    for (NSString *d in @[@"steamapps/shadercache", @"steamapps/downloading"]) for (NSString *n in names(steam(d)))
        if (!games[n] && !([apps containsObject:n])) [temporary addObject:[steam(d) stringByAppendingPathComponent:n]];
    [temporary addObjectsFromArray:inside(folder(NSCachesDirectory, @""))];
    [temporary addObjectsFromArray:inside(NSTemporaryDirectory())];
    [all addObject:item(OTHER, @"Temporary files", @"Pictures, pages and shaders. Steam and games take longer once.", @"Delete", size(temporary, seen), ^{ clear(temporary); })];

    long long saves = size(@[steam(@"steamapps/compatdata"), steam(@"userdata")], seen);
    needed += size(@[folder(NSApplicationSupportDirectory, @""), folder(NSDocumentDirectory, @"")], seen);  // what has not been counted yet
    [all addObject:item(KEPT, @"Saves and settings of games", nil, nil, saves, nil)];
    [all addObject:item(KEPT, @"Steam and " APP_NAME, nil, nil, needed, nil)];
    [all filterUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSDictionary *i, NSDictionary *b) { return [i[@"size"] longLongValue] >= 1000000 || [i[@"group"] intValue] == GAMES; }]];
    [all sortUsingDescriptors:@[[NSSortDescriptor sortDescriptorWithKey:@"size" ascending:NO]]];
    return all;
}
