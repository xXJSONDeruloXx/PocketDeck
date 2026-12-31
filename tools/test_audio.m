// SPDX-License-Identifier: GPL-3.0-only
// ARM64 simulator. Replace only the system output and count registered sources.
#import <AVFAudio/AVFAudio.h>
#import <AudioToolbox/AudioToolbox.h>
#import <UIKit/UIKit.h>
#include <assert.h>
static int fail, step, drops, starts, stops;
static OSStatus check(void) { return ++step == fail ? -55 : noErr; }
static OSStatus create(AudioUnit *p) {
    OSStatus rc = check();
    if (!rc) *p = (AudioUnit)99;
    return rc;
}
#define AudioComponentFindNext(...) ((AudioComponent)1)
#define AudioComponentInstanceNew(c,p) create(p)
#define AudioUnitSetProperty(...) check()
#define AudioUnitInitialize(...) check()
#define AudioComponentInstanceDispose(u) (++drops, noErr)
#define AudioOutputUnitStart(u) (++starts, check())
#define AudioOutputUnitStop(u) (++stops, noErr)
#import "../app/MacAudio.m"
void probe_log(const char *fmt, ...) {}
static int count(void) {
    int n = 0;
    for (int i = 0; i < UNITS; i++) n += playing[i] != NULL;
    return n;
}
int main(void) {
    AudioUnit a = (AudioUnit)1;
    int errors = 0;
    for (fail = 1; fail <= 6; fail++) {
        step = drops = 0;
        if (!set_playing(a, true) || count() || (fail < 6 && output) || drops != (fail > 1 && fail < 6)) errors++;
        if (set_playing(a, true) || count() != 1 || !output) errors++;
        if (set_playing(a, false) || count()) errors++;
        output = NULL; // fake handle
    }
    fail = 0;
    for (uintptr_t i = 1; i <= UNITS; i++) if (set_playing((AudioUnit)i, true)) errors++;
    if (!set_playing((AudioUnit)40, true) || count() != UNITS) errors++;
    if (set_playing(a, true) || count() != UNITS) errors++;
    int before = starts;
    if (set_playing(NULL, false) || starts != before + 1) errors++;
    for (uintptr_t i = 1; i <= UNITS; i++) set_playing((AudioUnit)i, false);
    printf("errors=%d active=%d stops=%d\n", errors, count(), stops);
    return errors || count() || !stops;
}
