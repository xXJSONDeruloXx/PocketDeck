// SPDX-License-Identifier: GPL-3.0-only
// Force both allocation failures without installing a real allocator hook.
#import <Foundation/Foundation.h>
#include <mach/mach.h>
#include <os/lock.h>
#include <execinfo.h>
#include <dlfcn.h>
#define malloc_logger fake_logger
#define calloc(a,b) NULL
#define malloc(a) NULL
#import "../app/Leaks.m"
void (*fake_logger)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
void probe_log(const char *fmt, ...) {}
int main(void) {
    leaks_start();
    if (fake_logger) return 1;
    tell(1, 3);
    return 0;
}
