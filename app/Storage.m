// What takes up the iPhone's space here and can go: games, temporary files, copies of Steam that are no longer used. Only for before Steam starts, which
// then finds such a game not installed. Saves stay: Steam would take a save that is gone for one the player deleted, and delete it in its cloud too.
#import <Foundation/Foundation.h>
#include <fts.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <unistd.h>

#define FM NSFileManager.defaultManager
extern NSArray<NSString *> *own_games(void), *valve_now(void), *valve_spare(void);  // OwnGames.m, ValveUpdate.m
extern void own_game_remove(NSString *name), shell_note(const char *fmt, ...);
enum { GAMES, OTHER, KEPT };

static NSString *folder(NSSearchPathDirectory which, NSString *in) { return [NSSearchPathForDirectoriesInDomains(which, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:in]; }
static NSString *steam(NSString *in) { return [folder(NSApplicationSupportDirectory, @"home/Steam") stringByAppendingPathComponent:in]; }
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

// As Steam does it, a game's folder keeps what the game wrote after it was installed. Without a time it was never installed completely.
static void clear_game(NSString *at, time_t installed) {
    if (!installed) return clear(@[at]);
    FTS *tree = fts_open((char *[]){(char *)at.fileSystemRepresentation, NULL}, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    for (FTSENT *e; tree && (e = fts_read(tree));) {
        if (e->fts_info == FTS_DP) rmdir(e->fts_accpath);  // only an empty one goes
        else if (e->fts_info == FTS_SL || e->fts_info == FTS_SLNONE || (e->fts_info == FTS_F && e->fts_statp->st_mtime <= installed)) unlink(e->fts_accpath);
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
    long long needed = size([valve_now() arrayByAddingObjectsFromArray:@[folder(NSDocumentDirectory, @"windows"), folder(NSApplicationSupportDirectory, @"windows-classic")]], seen);

    for (NSString *f in names(steam(@"steamapps"))) {
        if (![f hasPrefix:@"appmanifest_"] || ![f.pathExtension isEqual:@"acf"]) continue;
        NSString *id = [f.stringByDeletingPathExtension substringFromIndex:12];
        if (!number(id)) continue;
        [apps addObject:id];
        NSString *manifest = [NSString stringWithContentsOfFile:[steam(@"steamapps") stringByAppendingPathComponent:f] encoding:NSUTF8StringEncoding error:nil], *dir = value(manifest ?: @"", @"installdir");
        if (!plain(dir)) continue;
        if ([folders containsObject:dir.lowercaseString]) [twice addObject:dir.lowercaseString];
        [folders addObject:dir.lowercaseString];
        games[id] = @[value(manifest, @"name") ?: dir, dir, @(value(manifest, @"LastUpdated").longLongValue)];
    }
    for (NSString *id in games) {
        NSString *name = games[id][0], *common = [steam(@"steamapps/common") stringByAppendingPathComponent:games[id][1]];
        time_t installed = [games[id][2] longLongValue];
        bool with_another = [twice containsObject:[games[id][1] lowercaseString]], tool = [name hasPrefix:@"Proton"] || [name hasPrefix:@"Steam Linux Runtime"] || [name hasPrefix:@"Steamworks Common"];
        NSMutableArray *rest = [NSMutableArray new];
        for (NSString *d in @[@"steamapps/downloading", @"steamapps/shadercache", @"steamapps/workshop/content", @"steamapps/workshop/downloads"]) [rest addObject:[steam(d) stringByAppendingPathComponent:id]];
        NSString *manifest = steam([NSString stringWithFormat:@"steamapps/appmanifest_%@.acf", id]), *workshop = steam([NSString stringWithFormat:@"steamapps/workshop/appworkshop_%@.acf", id]);
        [all addObject:item(GAMES, name, tool ? @"Steam gets it again for the next Windows game" : nil, tool ? @"Delete" : @"Delete the game. Its saves stay.", size([rest arrayByAddingObject:common], seen), ^{
            // The manifest first: what is left if this ends early is then not taken for an installed game.
            if (unlink(manifest.fileSystemRepresentation)) return;
            clear([rest arrayByAddingObject:workshop]);
            if (!with_another) clear_game(common, installed);
            shell_note("storage: app %s deleted", id.UTF8String);
        })];
    }
    for (NSString *name in own_games())
        [all addObject:item(GAMES, name, @"Not from Steam", @"Delete the game and its files", size(@[folder(NSDocumentDirectory, [@"Games" stringByAppendingPathComponent:name])], seen), ^{ own_game_remove(name); })];

    for (NSString *dir in names(steam(@"steamapps/common"))) {
        if ([folders containsObject:dir.lowercaseString] || [dir hasPrefix:@"."]) continue;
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
    [all addObject:item(KEPT, @"Steam and DroidDeck", nil, nil, needed, nil)];
    [all filterUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSDictionary *i, NSDictionary *b) { return [i[@"size"] longLongValue] >= 1000000 || [i[@"group"] intValue] == GAMES; }]];
    [all sortUsingDescriptors:@[[NSSortDescriptor sortDescriptorWithKey:@"size" ascending:NO]]];
    return all;
}
