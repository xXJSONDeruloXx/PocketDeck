// SPDX-License-Identifier: GPL-3.0-only
// What parts of the app ask of the others, for tests that build only one part: compile this file with the test. A test's own answers come before these.
#import <Foundation/Foundation.h>
#define WEAK __attribute__((weak))
WEAK bool shell_standalone(void) { return false; }
WEAK bool shell_development(void) { return true; }
WEAK NSString *shell_folder(NSString *name) { return name; }
WEAK _Atomic int gamescope_unfiltered;
WEAK void gamescope_shown(void) {}
