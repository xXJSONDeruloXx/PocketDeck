// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <errno.h>
#include <sys/stat.h>
#import <Foundation/Foundation.h>

// Leave the personal FEX/Wasm installation in its documented location.
// Recognizing a partial tree and accepting it for launch are separate decisions.
static inline NSString *windows_documents(void) {
    return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES)[0];
}
static inline NSString *personal_windows(void) {
    return [windows_documents() stringByAppendingPathComponent:@"windows"];
}
static inline bool prepared_windows(void) {
    NSString *root = personal_windows();
    struct stat st;
    for (NSString *name in @[@"libwindows.dylib", @"windows.state", @"aarch64-windows/code.dylib",
                             @"prepared/lib/wine/aarch64-windows/proton.dylib",
                             @"web/index.html", @"web/page.mjs", @"web/thread.mjs", @"web/later.mjs",
                             @"web/worker.mjs", @"web/helpers.wasm", @"web/helpers-worker.wasm"])
        if (lstat([root stringByAppendingPathComponent:name].fileSystemRepresentation, &st) ||
            !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    return true;
}
// The files of the app that needs no unlock. Their code is in the app, signed, so they belong to one version of it.
static inline NSString *signed_windows(void) {
    return [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:@"windows-signed"];
}
static inline NSString *classic_windows(void) {
    NSString *root = personal_windows();
    NSString *separate = [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:@"windows-classic"];
    // Keep using the separate install while a personal tree is being repaired.
    struct stat st;
    NSString *mark = [root stringByAppendingPathComponent:@"version"];
    // A transfer can start with shared files. Classic installs carry a version.
    if (lstat(mark.fileSystemRepresentation, &st)) {
        if (errno != ENOENT) return separate;
        for (NSString *name in @[@"libwindows.dylib", @"windows.state", @"aarch64-windows",
                                 @"arm64ec-windows", @"i386-windows", @"libvulkan_kosmickrisp.dylib",
                                 @"compat", @"cacert.pem", @"without.txt"])
            if (!lstat([root stringByAppendingPathComponent:name].fileSystemRepresentation, &st) || errno != ENOENT) return separate;
    }
    for (NSString *name in @[@"web", @"prepared", @"aarch64-windows/code.dylib"])
        if (!lstat([root stringByAppendingPathComponent:name].fileSystemRepresentation, &st) || errno != ENOENT) return separate;
    if ([[NSString stringWithContentsOfFile:mark encoding:NSUTF8StringEncoding error:nil] isEqual:@"dev"]) return root;
    if (!lstat(separate.fileSystemRepresentation, &st) || errno != ENOENT) return separate;
    return root;
}
