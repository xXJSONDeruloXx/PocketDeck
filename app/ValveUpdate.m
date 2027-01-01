// Gets Steam's Mac client from Valve the way Steam's own updater does: reads the published list, downloads the packages whose hash changed, checks
// them, unpacks them unchanged into Documents/valve/<version>. A new version is used from the next start; one that never drew is not used again.
#import <Foundation/Foundation.h>
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/clonefile.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <zlib.h>

extern NSString *shell_folder(NSString *name);  // shell.m
extern void shell_note(const char *fmt, ...);
#define probe_log shell_note
typedef void (^Tell)(double part);  // 0 to 1
static NSString *const HOST = @"https://client-update.fastly.steamstatic.com/";
static NSString *base;       // Documents/valve
static NSString *in_use;     // version number
#define FM NSFileManager.defaultManager
#define EX __attribute__((visibility("default")))

static NSString *at(NSString *version, NSString *name) { return [[base stringByAppendingPathComponent:version] stringByAppendingPathComponent:name]; }
static bool has(NSString *version, NSString *name) { return [FM fileExistsAtPath:at(version, name)]; }
static bool mark(NSString *version, NSString *name) { return [NSData.data writeToFile:at(version, name) atomically:YES]; }

// The programs, and everything meant for all systems (pages, pictures, sounds, texts)
extern bool shell_standalone(void), shell_development(void);
static bool wanted(NSString *package) {
    static NSSet *programs;
    if (!programs) programs = shell_standalone() ? [NSSet setWithArray:@[@"bins_osx", @"bins_client_osx"]]  // its pages are in WebKit, so it needs no Chromium
                                                 : [NSSet setWithArray:@[@"bins_osx", @"bins_client_osx", @"webhelpers_osx", @"webkit_osx"]];
    return [programs containsObject:package] || ([package hasSuffix:@"_all"] && ![package hasPrefix:@"bins_"]);
}
static bool shared(NSString *package) { return [package hasSuffix:@"_all"]; }
// What Windows games need of Steam. Only the Linux client brings it, as Proton is part of that one.
static NSString *const FOR_WINDOWS = @"bins_misc_linuxarm64";

static NSData *fetch(NSString *name, NSString *to, double expected, void (^part)(double)) {  // to: a file, for the large ones
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block NSData *data = nil;
    NSURLRequest *r = [NSURLRequest requestWithURL:[NSURL URLWithString:[name containsString:@"://"] ? name : [HOST stringByAppendingString:name]] cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:30];
    NSURLSessionTask *task = [NSURLSession.sharedSession downloadTaskWithRequest:r completionHandler:^(NSURL *file, NSURLResponse *answer, NSError *e) {
        if (e || ((NSHTTPURLResponse *)answer).statusCode != 200) probe_log("update: %s: %s", name.UTF8String, e ? e.localizedDescription.UTF8String : "refused");
        else if (to) {
            if (!rename(file.fileSystemRepresentation, to.fileSystemRepresentation))
                data = [NSData dataWithContentsOfFile:to options:NSDataReadingMappedAlways error:nil];
        }
        else data = [NSData dataWithContentsOfURL:file];
        dispatch_semaphore_signal(done);
    }];
    [task resume];
    while (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 5)))
        if (part) part(expected > 0 ? MIN(1., task.countOfBytesReceived / expected) : task.progress.fractionCompleted);
    return data;
}
static NSString *sha256(NSData *d) {
    CC_SHA256_CTX c; CC_SHA256_Init(&c);
    for (size_t i = 0; i < d.length; i += 1 << 20) CC_SHA256_Update(&c, (const char *)d.bytes + i, (CC_LONG)MIN(d.length - i, 1 << 20));
    uint8_t h[32]; CC_SHA256_Final(h, &c);
    NSMutableString *s = [NSMutableString new];
    for (int i = 0; i < 32; i++) [s appendFormat:@"%02x", h[i]];
    return s;
}

static uint32_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t u32(const uint8_t *p) { return u16(p) | u16(p + 2) << 16; }
static bool write_all(int f, const uint8_t *p, size_t n) {
    while (n) { ssize_t w = write(f, p, n); if (w <= 0) return false; p += w; n -= w; }
    return true;
}
static bool unpack_one(const uint8_t *from, size_t size, int method, uint32_t crc, int f) {
    if (method == 0) return crc32(0, from, (uInt)size) == crc && write_all(f, from, size);
    if (method != 8) return false;
    enum { STEP = 1 << 18 };
    uint8_t *out = malloc(STEP);
    z_stream z = {.next_in = (Bytef *)from, .avail_in = (uInt)size};
    int r = inflateInit2(&z, -15);
    uLong sum = 0;
    while (r == Z_OK) {
        z.next_out = out; z.avail_out = STEP;
        r = inflate(&z, Z_NO_FLUSH);
        size_t n = STEP - z.avail_out;
        sum = crc32(sum, out, (uInt)n);
        if ((r == Z_OK || r == Z_STREAM_END) && !write_all(f, out, n)) r = Z_ERRNO;
    }
    inflateEnd(&z); free(out);
    return r == Z_STREAM_END && sum == crc;
}
static bool unpack(NSData *zip, NSString *into, bool (^want)(NSString *name)) {
    const uint8_t *d = zip.bytes; size_t n = zip.length, e = n < 22 ? 0 : n - 22;
    while (e && u32(d + e) != 0x06054b50) e--;
    if (!e) return false;
    const uint8_t *c = d + u32(d + e + 16);
    NSMutableSet *made = [NSMutableSet new];
    for (uint32_t count = u16(d + e + 10); count--; c += 46 + u16(c + 28) + u16(c + 30) + u16(c + 32)) {
        if (c + 46 > d + n || u32(c) != 0x02014b50) return false;
        NSString *name = [[[NSString alloc] initWithBytes:c + 46 length:u16(c + 28) encoding:NSUTF8StringEncoding] stringByReplacingOccurrencesOfString:@"\\" withString:@"/"];
        if (!name || [name hasPrefix:@"/"] || [[name componentsSeparatedByString:@"/"] containsObject:@".."]) return false;
        if (want && !want(name)) continue;
        NSString *to = [into stringByAppendingPathComponent:name], *folder = [name hasSuffix:@"/"] ? to : to.stringByDeletingLastPathComponent;
        if (![made containsObject:folder]) { [FM createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil]; [made addObject:folder]; }
        if ([name hasSuffix:@"/"]) continue;
        const uint8_t *local = d + u32(c + 42), *from = local + 30 + u16(local + 26) + u16(local + 28);
        size_t size = u32(c + 20);
        if (from + size > d + n) return false;
        bool link = (u32(c + 38) >> 28) == 10;
        const char *path = to.fileSystemRepresentation;
        unlink(path);
        int f = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        bool ok = f >= 0 && unpack_one(from, size, u16(c + 10), u32(c + 16), f);
        if (ok && link) {
            char target[1024] = "";
            ok = pread(f, target, sizeof target - 1, 0) > 0 && !unlink(path) && !symlink(target, path);
        }
        close(f);
        if (!ok) { probe_log("update: could not unpack %s", name.UTF8String); return false; }
    }
    return true;
}

// game_prepare copies this directory and runs the evaluator for install scripts.
// A receipt or an unrelated surviving file alone cannot establish readiness.
static bool windows_files(NSString *version) {
    NSString *dir = at(version, FOR_WINDOWS);
    struct stat st;
    for (NSString *name in @[@"legacycompat/iscriptevaluator.exe", @"steamclient.dll", @"steamclient64.dll"])
        if (lstat([dir stringByAppendingPathComponent:name].fileSystemRepresentation, &st) ||
            !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    return true;
}

static bool complete_version(NSString *v) {
    return v.length && has(v, @"complete") && has(v, [@"have/" stringByAppendingString:FOR_WINDOWS]) &&
        windows_files(v);
}

static NSArray<NSString *> *versions(void) {  // complete ones, newest first
    NSMutableArray *a = [NSMutableArray new];
    for (NSString *v in [FM contentsOfDirectoryAtPath:base error:nil])
        if (v.longLongValue && complete_version(v)) [a addObject:v];
    [a sortUsingComparator:^(NSString *x, NSString *y) { return x.longLongValue < y.longLongValue ? NSOrderedDescending : NSOrderedAscending; }];
    return a;
}

// Valve's list: "name" { "file" "..." "sha2" "..." }. Returns its version.
static NSString *read_list(NSString *system, NSMutableDictionary *files, NSMutableDictionary *hashes, NSMutableDictionary *sizes) {
    NSString *channel = [[NSString stringWithContentsOfFile:[base stringByAppendingPathComponent:@"channel"] encoding:NSUTF8StringEncoding error:nil]
        stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSData *raw = fetch(channel.length ? [NSString stringWithFormat:@"steam_client_%@_%@", channel, system] : [@"steam_client_" stringByAppendingString:system], nil, 0, nil);
    NSString *list = raw ? [[NSString alloc] initWithData:raw encoding:NSUTF8StringEncoding] : nil;
    if (!list) return nil;
    NSString *version = nil;
    NSScanner *s = [NSScanner scannerWithString:list];
    NSMutableArray *words = [NSMutableArray new];
    while (!s.atEnd) {
        NSString *w = nil;
        [s scanUpToString:@"\"" intoString:nil];
        if (![s scanString:@"\"" intoString:nil]) break;
        [s scanUpToString:@"\"" intoString:&w]; [s scanString:@"\"" intoString:nil];
        [words addObject:w ?: @""];
    }
    NSString *package = nil;
    for (NSUInteger i = 0; i + 1 < words.count; i++) {
        if ([words[i] isEqual:@"version"] && !version) version = words[i + 1];
        if ([words[i] isEqual:@"file"] && i) { package = words[i - 1]; files[package] = words[i + 1]; }
        if ([words[i] isEqual:@"sha2"] && package) hashes[package] = words[i + 1];
        if ([words[i] isEqual:@"size"] && package) sizes[package] = words[i + 1];
    }
    if (!version.longLongValue || !files.count) { probe_log("update: Valve's list is not understood"); return nil; }
    return version;
}

// A receipt may survive a missing directory or a failed unpack. Reuse
// only a real directory and the receipt for the payload we expect.
static bool has_entries(NSString *dir) {
    struct stat st;
    if (lstat(dir.fileSystemRepresentation, &st) || !S_ISDIR(st.st_mode)) return false;
    return [FM enumeratorAtPath:dir].nextObject != nil;
}
static bool present(NSString *version, NSString *package, NSString *hash) {
    if (!has_entries(at(version, package))) return false;
    NSString *note = at(version, [@"have/" stringByAppendingString:package]);
    return [[NSString stringWithContentsOfFile:note encoding:NSUTF8StringEncoding error:nil] isEqual:hash];
}

static NSString *install_packages(NSString *version, NSDictionary *files, NSDictionary *hashes, NSDictionary *sizes, Tell tell);
static NSString *pinned_version(void) {
    return [NSString stringWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"steam-build" ofType:@"txt"] encoding:NSUTF8StringEncoding error:nil];
}

// Returns the version now installed completely, or nil.
static NSString *update(Tell tell) {
    NSMutableDictionary *files = [NSMutableDictionary new], *hashes = [NSMutableDictionary new], *linux_files = [NSMutableDictionary new], *linux_hashes = [NSMutableDictionary new], *sizes = [NSMutableDictionary new];
    NSString *version = read_list(@"osx", files, hashes, sizes);
    if (!version) return nil;
    NSString *windows = [@"have/" stringByAppendingString:FOR_WINDOWS];
    if (has(version, @"complete") && has(version, windows) && windows_files(version)) return version;
    // Do not promote an incomplete update over the last working version.
    if (![files[@"bins_osx"] length] || !read_list(@"linuxarm64", linux_files, linux_hashes, sizes) ||
        ![linux_files[FOR_WINDOWS] length] || [linux_hashes[FOR_WINDOWS] length] != 64) return nil;
    files[FOR_WINDOWS] = linux_files[FOR_WINDOWS];
    hashes[FOR_WINDOWS] = linux_hashes[FOR_WINDOWS];

    return install_packages(version, files, hashes, sizes, tell);
}

static NSString *install_packages(NSString *version, NSDictionary *files, NSDictionary *hashes, NSDictionary *sizes, Tell tell) {
    // A failed repair must not leave the old marker covering a partial copy.
    if (has(version, @"complete") && ![FM removeItemAtPath:at(version, @"complete") error:nil]) return nil;
    NSString *before = versions().firstObject;
    NSArray *names = [[files.allKeys filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSString *p, NSDictionary *x) { return wanted(p) || [p isEqual:FOR_WINDOWS]; }]]
        sortedArrayUsingSelector:@selector(compare:)];
    [FM createDirectoryAtPath:at(version, @"have") withIntermediateDirectories:YES attributes:nil error:nil];
    probe_log("update: Steam %s, %lu packages", version.UTF8String, names.count);
    double all = 0, sofar = 0;
    for (NSString *p in names) all += [sizes[p] doubleValue];
    CFTimeInterval began = CFAbsoluteTimeGetCurrent();
    for (NSString *p in names) @autoreleasepool {
        double before_this = sofar, size = [sizes[p] doubleValue];
        sofar += size;
        // Shared packages overlap in folders, so each is kept apart and they are put together when Steam's folder is laid out.
        NSString *to = at(version, p), *note = [@"have/" stringByAppendingString:p], *hash = hashes[p];
        bool windowsPart = [p isEqual:FOR_WINDOWS];
        if ((!windowsPart || windows_files(version)) &&
            present(version, p, hash)) continue;
        // Never leave the previous digest covering a partial replacement.
        if (unlink(at(version, note).fileSystemRepresentation) && errno != ENOENT) return nil;
        [FM removeItemAtPath:to error:nil];
        if (before && ![before isEqual:version] && (!windowsPart || windows_files(before)) &&
            present(before, p, hash) &&
            !clonefile(at(before, p).fileSystemRepresentation, to.fileSystemRepresentation, 0)) {
            probe_log("update: %s unchanged", p.UTF8String);
        } else {
            NSString *zip = at(version, @"package.zip");
            NSData *d = fetch(files[p], zip, size, ^(double part) { tell((before_this + size * part) / MAX(all, 1)); });
            if (!d) return nil;
            if (![sha256(d) isEqual:hash]) { probe_log("update: %s does not match Valve's hash", p.UTF8String); return nil; }
            [FM createDirectoryAtPath:to withIntermediateDirectories:YES attributes:nil error:nil];
            if (!unpack(d, to, [p isEqual:FOR_WINDOWS] ? ^bool(NSString *f) { return [f hasPrefix:@"legacycompat/"] || (![f containsString:@"/"] && [f hasSuffix:@".dll"]); } : nil)) return nil;
            unlink(zip.fileSystemRepresentation);
            probe_log("update: %s, %.1f MB, hash matches", p.UTF8String, d.length / 1e6);
        }
        if (!has_entries(to) || (windowsPart && !windows_files(version))) return nil;
        if (![hash writeToFile:at(version, note) atomically:YES encoding:NSUTF8StringEncoding error:nil]) return nil;
    }
    if (![NSData.data writeToFile:at(version, @"complete") atomically:YES]) return nil;
    probe_log("update: Steam %s is ready after %.0f s", version.UTF8String, CFAbsoluteTimeGetCurrent() - began);
    return version;
}

// Puts the shared packages into Steam's folder. File clones: no extra space, and Steam may write to them.
static bool lay(NSString *from, NSString *to) {
    struct stat a;
    if (!clonefile(from.fileSystemRepresentation, to.fileSystemRepresentation, CLONE_NOFOLLOW)) return true;
    if (lstat(from.fileSystemRepresentation, &a) || !S_ISDIR(a.st_mode)) {
        unlink(to.fileSystemRepresentation);
        return !clonefile(from.fileSystemRepresentation, to.fileSystemRepresentation, CLONE_NOFOLLOW);
    }
    NSArray *children = [FM contentsOfDirectoryAtPath:from error:nil];
    if (!children) return false;
    bool ok = true;
    for (NSString *n in children)
        ok &= lay([from stringByAppendingPathComponent:n], [to stringByAppendingPathComponent:n]);
    return ok;
}
static bool lay_shared(NSString *version, NSString *steam) {
    [FM createDirectoryAtPath:steam withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *note = [steam stringByAppendingPathComponent:@"laid_out"];
    if ([[NSString stringWithContentsOfFile:note encoding:NSUTF8StringEncoding error:nil] isEqual:version]) return true;
    NSArray *packages = [[FM contentsOfDirectoryAtPath:at(version, @"") error:nil] filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSString *p, NSDictionary *x) { return shared(p); }]];
    if (!packages.count) return false;
    NSMutableDictionary *entries = [NSMutableDictionary new];
    for (NSString *p in packages) {
        NSArray *names = [FM contentsOfDirectoryAtPath:at(version, p) error:nil];
        if (!names) return false;
        entries[p] = names;
    }
    // A failed switch must not make the previous version skip its own repair.
    if (unlink(note.fileSystemRepresentation) && errno != ENOENT) return false;
    for (NSString *p in packages) for (NSString *n in entries[p]) {
        NSString *old = [steam stringByAppendingPathComponent:n];
        if ([FM fileExistsAtPath:old] && ![FM removeItemAtPath:old error:nil]) return false;
    }
    bool ok = true;
    for (NSString *p in packages) for (NSString *n in entries[p])
        ok &= lay([at(version, p) stringByAppendingPathComponent:n], [steam stringByAppendingPathComponent:n]);
    if (ok) ok = [version writeToFile:note atomically:YES encoding:NSUTF8StringEncoding error:nil];
    probe_log("update: %lu shared packages laid out: %s", packages.count, ok ? "ok" : "FAILED");
    return ok;
}

static NSString *choose(void) {
    for (NSString *v in versions()) if (has(v, @"good") || !has(v, @"tried")) return v;
    return versions().firstObject;
}
static void set_base(void) {
    if (base) return;
    base = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:shell_folder(@"valve")];
    [FM createDirectoryAtPath:base withIntermediateDirectories:YES attributes:nil error:nil];
    [[NSURL fileURLWithPath:base isDirectory:YES] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
}
bool valve_here(void) { set_base(); return choose(); }
static NSDictionary *pinned_packages(NSString *v) {
    NSData *data = [NSData dataWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"steam-packages" ofType:@"json"]];
    NSDictionary *manifest = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    if (!v.length || ![manifest isKindOfClass:NSDictionary.class] || ![manifest[@"version"] isEqual:v]) return nil;
    NSDictionary *packages = manifest[@"packages"];
    if (![packages isKindOfClass:NSDictionary.class]) return nil;
    // Require the same core inventory as tools/pin_steam.py before downloading or launching.
    for (NSString *key in @[FOR_WINDOWS, @"bins_osx", @"bins_client_osx", @"webkit_osx", @"webhelpers_osx", @"steamui_websrc_all"])
        if (!packages[key]) return nil;
    NSCharacterSet *badName = [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"].invertedSet;
    NSCharacterSet *badFile = [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-"].invertedSet;
    NSCharacterSet *badHash = [NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"].invertedSet;
    for (NSString *name in packages) {
        NSArray *p = packages[name];
        NSString *prefix = [name stringByAppendingString:@".zip."];
        if (!name.length || [name rangeOfCharacterFromSet:badName].location != NSNotFound ||
            ![p isKindOfClass:NSArray.class] || p.count != 3 || ![p[0] isKindOfClass:NSString.class] ||
            ![p[0] hasPrefix:prefix] || [p[0] length] == prefix.length || [p[0] rangeOfCharacterFromSet:badFile].location != NSNotFound ||
            ![p[1] isKindOfClass:NSString.class] || [p[1] length] != 64 || [p[1] rangeOfCharacterFromSet:badHash].location != NSNotFound ||
            ![p[2] isKindOfClass:NSNumber.class] || CFGetTypeID((__bridge CFTypeRef)p[2]) == CFBooleanGetTypeID() ||
            CFNumberIsFloatType((__bridge CFNumberRef)p[2]) || [p[2] longLongValue] <= 0) return nil;
    }
    return packages;
}
bool valve_pinned_here(void) {
    set_base();
    NSString *v = pinned_version();
    if (!complete_version(v)) return false;
    NSDictionary *packages = pinned_packages(v);
    if (!packages) return false;
    for (NSString *name in packages)
        if ((wanted(name) || [name isEqual:FOR_WINDOWS]) && !present(v, name, packages[name][1])) return false;  // as install_packages chooses
    return true;
}
bool valve_download_pinned(Tell tell) {
    set_base();
    NSString *v = pinned_version();
    NSDictionary *packages = pinned_packages(v);
    if (!packages) return false;
    NSMutableDictionary *files = [NSMutableDictionary new], *hashes = [NSMutableDictionary new], *sizes = [NSMutableDictionary new];
    for (NSString *name in packages) {
        NSArray *p = packages[name];
        files[name] = p[0];
        hashes[name] = p[1];
        sizes[name] = p[2];
    }
    return install_packages(v, files, hashes, sizes, tell);
}
NSString *valve_local(NSString *steam, bool prepare) {
    set_base();
    NSString *version = prepare ? choose() : pinned_version();
    if (prepare ? !complete_version(version) : !valve_pinned_here()) return nil;
    if (!prepare && !lay_shared(version, steam)) return nil;
    in_use = version;
    return at(version, @"");
}
// For the storage page: what the next start uses, and what it does not. Nothing is spare while an update may be running, and until the one in use has
// worked, neither is the last one that did.
NSArray<NSString *> *valve_now(void) {
    set_base();
    NSString *use = choose();
    return use ? @[at(use, @"")] : @[];
}
NSArray<NSString *> *valve_spare(void) {
    set_base();
    NSString *use = choose();
    NSMutableArray *a = [NSMutableArray new];
    NSString *worked = nil;
    for (NSString *v in versions()) if (!worked && has(v, @"good")) worked = v;
    for (NSString *v in use && !in_use ? [FM contentsOfDirectoryAtPath:base error:nil] : nil)
        if (v.longLongValue && ![v isEqual:use] && !(worked && !has(use, @"good") && [v isEqual:worked]) && ![v isEqual:pinned_version()]) [a addObject:at(v, @"")];
    return a;
}
void valve_forget(void) { set_base(); [FM removeItemAtPath:base error:nil]; base = nil; }
bool valve_download(Tell tell) { set_base(); return update(tell); }
// The folder with Valve's packages to start from, with the shared ones put into Steam's folder; nil if that failed. Later it looks for an update.
NSString *valve_use(NSString *steam) {
    set_base();
    NSString *use = choose();
    if (!use) return nil;
    if (!lay_shared(use, steam)) {
        // An incomplete layout hasn't run yet. Keep it eligible for a retry,
        // but let the last working version restore its shared files now.
        if (has(use, @"good")) return nil;
        NSString *previous = nil;
        for (NSString *v in versions())
            if (v.longLongValue < use.longLongValue && has(v, @"good")) { previous = v; break; }
        if (!previous || !lay_shared(previous, steam)) return nil;
        use = previous;
    }
    mark(use, @"tried");
    in_use = use;
    probe_log("Steam %s%s", use.UTF8String, has(use, @"good") ? "" : ", first start");
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ update(^(double part) {}); });
    return at(use, @"");
}

// Our part of Wine, which runs Windows games: windows-pack.json says where it is and what its hash is. It is downloaded once for every new one. In the app itself
// it made virus scanners on PCs, which know few of Wine's files, take the whole app away from those who install it from there. The App Store build brings it.
#import "WindowsFolder.h"
extern bool shell_standalone(void), shell_development(void);
static NSString *windows_folder(void) { return shell_standalone() ? signed_windows() : classic_windows(); }
static NSDictionary *windows_pack(void) {
    NSData *d = [NSData dataWithContentsOfFile:[NSBundle.mainBundle pathForResource:@"windows-pack" ofType:@"json"]];
    id pack = d ? [NSJSONSerialization JSONObjectWithData:d options:0 error:nil] : nil;
    return [pack isKindOfClass:NSDictionary.class] ? pack : nil;
}
// The version file can outlive Wine. Check both guest paths in the standalone
// pack, or the loader and reset snapshot in the classic pack.
static bool wine_files(NSString *dir) {
    struct stat st;
    NSArray *required = shell_standalone()
        ? @[@"aarch64-windows/ntdll.dll", @"aarch64-windows/libwow64fex.dll", @"i386-windows/ntdll.dll",
            @"arm64ec-windows/ntdll.dll", @"arm64ec-windows/libarm64ecfex.dll", @"cacert.pem"]
        : @[@"libwindows.dylib", @"windows.state"];
    for (NSString *name in required)
        if (lstat([dir stringByAppendingPathComponent:name].fileSystemRepresentation, &st) ||
            !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    return true;
}
static NSString *windows_zip(void) { return [NSBundle.mainBundle pathForResource:@"windows" ofType:@"zip"]; }
bool windows_inside(void) { return windows_zip() != nil; }
bool windows_here(void) {
    NSString *mark = [NSString stringWithContentsOfFile:[windows_folder() stringByAppendingPathComponent:@"version"] encoding:NSUTF8StringEncoding error:nil];
    return (shell_development() && [mark isEqual:@"dev"]) || ([mark isEqual:windows_pack()[@"sha256"]] && wine_files(windows_folder()));
}
bool windows_download(Tell tell) {
    NSString *live = windows_folder();
    if (![FM createDirectoryAtPath:live.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil]) return false;
    NSString *fresh = [live stringByAppendingString:@".new"];
    NSString *zip = [live stringByAppendingPathExtension:@"zip"];
    NSDictionary *pack = windows_pack();
    NSArray *urls = pack[@"urls"];
    NSString *hash = pack[@"sha256"];
    NSNumber *size = pack[@"size"];
    if (![urls isKindOfClass:NSArray.class] || !urls.count) return false;
    for (NSString *url in urls)
        if (![url isKindOfClass:NSString.class] || ![[NSURL URLWithString:url].scheme.lowercaseString isEqual:@"https"]) return false;
    if (![hash isKindOfClass:NSString.class] || hash.length != 64 ||
        ![size isKindOfClass:NSNumber.class] || size.longLongValue <= 0) return false;
    NSData *d = windows_inside() ? [NSData dataWithContentsOfFile:windows_zip() options:NSDataReadingMappedIfSafe error:nil] : nil;
    bool ok = d && d.length == size.unsignedLongLongValue && [sha256(d) isEqual:hash];
    if (!windows_inside()) for (NSString *url in urls) {
        d = fetch(url, zip, size.doubleValue, tell);
        ok = d && d.length == size.unsignedLongLongValue && [sha256(d) isEqual:hash];
        if (ok) break;
        probe_log("windows: Wine package from %s %s", [NSURL URLWithString:url].host.UTF8String, d ? "has the wrong size or hash" : "could not be downloaded");
        [FM removeItemAtPath:zip error:nil];
    }
    if (ok && [FM fileExistsAtPath:fresh]) ok = [FM removeItemAtPath:fresh error:nil];
    if (ok) ok = [FM createDirectoryAtPath:fresh withIntermediateDirectories:NO attributes:nil error:nil] &&
        unpack(d, fresh, nil) && wine_files(fresh) && [hash writeToFile:[fresh stringByAppendingPathComponent:@"version"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    if (ok) {
        // Sibling directories on one volume. Never unlink the working runtime before committing.
        unsigned flag = [FM fileExistsAtPath:live] ? RENAME_SWAP : RENAME_EXCL;
        ok = [live isEqual:windows_folder()] && renamex_np(fresh.fileSystemRepresentation, live.fileSystemRepresentation, flag) == 0;
        if (ok) [[NSURL fileURLWithPath:live isDirectory:YES] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
    }
    [FM removeItemAtPath:fresh error:nil];
    [FM removeItemAtPath:zip error:nil];
    probe_log("windows: Wine is %s", ok ? "here" : "NOT here");
    return ok;
}

// Steam's own Windows files, as the Linux client has them in legacycompat.
EX NSString *valve_for_windows(void) { return in_use ? at(in_use, [FOR_WINDOWS stringByAppendingPathComponent:@"legacycompat"]) : nil; }
// Steam's pages are on screen: this version works. Only it and one older working version are kept.
EX void valve_works(void) {
    if (!in_use || has(in_use, @"good")) return;
    if (!mark(in_use, @"good")) return;
    probe_log("Steam %s works", in_use.UTF8String);
    int older = 0;
    for (NSString *v in versions())
        if (![v isEqual:pinned_version()] && v.longLongValue < in_use.longLongValue && (!has(v, @"good") || older++)) [FM removeItemAtPath:at(v, @"") error:nil];
}
