// SPDX-License-Identifier: GPL-3.0-only
#pragma once
// The app that needs no unlock has the code of all Windows files for ARM64 signed in it (fexwasm/wine/signed.py). The files themselves are plain
// downloads: Proton's from Steam, ours from the pack. A file has to say where its code is in the signed library, which takes a few bytes in its header;
// they are put into a copy here, as marks.json in the app says. The copies share their storage with the files. Once made they stay in use, so an update of
// Proton that this app has no code for changes nothing.
static bool mark_file(NSString *from, NSString *to, NSArray *how) {
    unlink(to.fileSystemRepresentation);
    if (how) {
        NSData *d = [NSData dataWithContentsOfFile:from options:NSDataReadingMappedIfSafe error:nil];
        uint8_t h[CC_SHA256_DIGEST_LENGTH];
        char said[2 * sizeof h + 1];
        if (d.length != [how[0] unsignedLongValue]) return false;
        CC_SHA256(d.bytes, (CC_LONG)d.length, h);
        for (int i = 0; i < sizeof h; i++) snprintf(said + 2 * i, 3, "%02x", h[i]);
        if (![how[1] isEqual:@(said)]) return false;
    }
    if (clonefile(from.fileSystemRepresentation, to.fileSystemRepresentation, 0)) return false;
    if (!how) return true;
    chmod(to.fileSystemRepresentation, 0644);
    int f = open(to.fileSystemRepresentation, O_WRONLY);
    bool good = f >= 0;
    for (NSArray *patch in how[2]) {
        const char *hex = [patch[1] UTF8String];
        uint8_t b[64];
        size_t n = strlen(hex) / 2;
        good = good && n <= sizeof b;
        for (size_t i = 0; good && i < n; i++) good = sscanf(hex + 2 * i, "%2hhx", b + i) == 1;
        good = good && pwrite(f, b, n, [patch[0] longLongValue]) == n;
    }
    if (f >= 0) close(f);
    if (!good) unlink(to.fileSystemRepresentation);
    return good;
}
// The folder with the marked copies: in "proton" those of its lib/wine, and in "own" those of the pack. 32-bit files hold no code that runs as it is, but
// Proton's are to stay the ones that fit the others.
static NSString *signed_files(NSString *proton) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSData *list = [NSData dataWithContentsOfFile:[NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"marks.json"]];
    NSDictionary *marks = list ? [NSJSONSerialization JSONObjectWithData:list options:0 error:nil] : nil;
    if (!marks) return nil;
    uint8_t h[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(list.bytes, (CC_LONG)list.length, h);
    NSString *all = [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:@"signed-files"];
    NSString *to = [all stringByAppendingPathComponent:[NSString stringWithFormat:@"%02x%02x%02x%02x", h[0], h[1], h[2], h[3]]], *done = [to stringByAppendingPathComponent:@"complete"];
    if ([fm fileExistsAtPath:done]) return to;
    CFTimeInterval began = CFAbsoluteTimeGetCurrent();
    __block int copied = 0, other = 0;
    for (NSString *folder in [marks.allKeys arrayByAddingObject:@"proton/i386-windows"]) {
        NSString *from = [folder hasPrefix:@"proton/"] ? [proton stringByAppendingPathComponent:[folder substringFromIndex:7]]
                                                       : [windows_folder() stringByAppendingPathComponent:[folder substringFromIndex:4]], *here = [to stringByAppendingPathComponent:folder];
        NSDictionary *how = marks[folder];
        [fm createDirectoryAtPath:here withIntermediateDirectories:YES attributes:nil error:nil];
        NSArray *names = [fm contentsOfDirectoryAtPath:from error:nil];
        NSObject *lock = [NSObject new];
        dispatch_apply(names.count, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t i) { @autoreleasepool {
            NSString *n = names[i], *source = [from stringByAppendingPathComponent:n];
            BOOL is_folder = NO;
            if ([fm fileExistsAtPath:source isDirectory:&is_folder] && is_folder) return;
            bool good = mark_file(source, [here stringByAppendingPathComponent:n], how[n]);
            @synchronized (lock) { good ? copied++ : other++; }
            if (!good) probe_log("windows: not the file that this app has code for: %s/%s", folder.UTF8String, n.UTF8String);
        } });
        NSSet *there = [NSSet setWithArray:names ?: @[]];
        for (NSString *n in how) if (![there containsObject:n]) { other++; probe_log("windows: not there: %s/%s", folder.UTF8String, n.UTF8String); }
    }
    probe_log("windows: %d files made ready in %.1f s, %d are not the ones that this app has code for", copied, CFAbsoluteTimeGetCurrent() - began, other);
    if (other) { note_to_share("Proton is another version than this app's: %d files differ", other); return to; }
    [NSData.data writeToFile:done atomically:YES];
    for (NSString *n in [fm contentsOfDirectoryAtPath:all error:nil]) if (![n isEqual:to.lastPathComponent]) [fm removeItemAtPath:[all stringByAppendingPathComponent:n] error:nil];
    return to;
}
// The libraries with the code, where Wine looks for them (WINE_SIGNED_CODE), and what says where Wine's variables are
static void link_signed_code(NSString *folder) {
    static NSString *const where[][2] = {{@"aarch64-windows/code.dylib", @"arm64.dylib"}, {@"aarch64-windows/proton.dylib", @"proton.dylib"}, {@"arm64ec-windows/code.dylib", @"arm64ec.dylib"},
                                         {@"prepared/lib/wine/vkd3d-proton/aarch64-windows/code.dylib", @"direct3d12.dylib"}};
    for (int i = 0; i < 4; i++) {
        NSString *at = [folder stringByAppendingPathComponent:where[i][0]];
        [NSFileManager.defaultManager createDirectoryAtPath:at.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
        symlink([NSBundle.mainBundle.privateFrameworksPath stringByAppendingPathComponent:where[i][1]].fileSystemRepresentation, at.fileSystemRepresentation);
    }
    symlink([NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"windows.state"].fileSystemRepresentation, [folder stringByAppendingPathComponent:@"windows.state"].fileSystemRepresentation);
}
