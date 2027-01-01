// Development only, on with Documents/leaks.txt: remembers each allocation of 4 KB or more, and one in 32 of the others, until it is freed. Logs which code
// keeps the most of what was allocated while a game ran.
#include <sys/resource.h>
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <mach/mach.h>
#include <os/lock.h>

extern void probe_log(const char *fmt, ...);
#ifndef PUBLIC_ONLY  // Apple does not publish it
extern void (*malloc_logger)(uint32_t type, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t result, uint32_t skip);
#endif
enum { SLOTS = 1 << 17, DEPTH = 22 };
typedef struct { uintptr_t at; uint32_t size; uint32_t when; void *by[DEPTH]; } Kept;
static Kept *kept;
static _Atomic uint32_t now_s;
static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;

static uint32_t mix(uintptr_t p) { return (uint32_t)((p >> 4) * 0x9E3779B97F4A7C15ull >> 32); }
enum { LARGE = 4096 };
static bool sampled(uintptr_t p) { return !(mix(p) & 31); }
static uint32_t weight(uint32_t size) { return size >= LARGE ? 1 : 32; }
static void heard(uint32_t type, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t result, uint32_t skip) {
    bool zone = type & 8, alloc = type & 2, gone = type & 4;
    uintptr_t freed = gone ? (zone ? b : a) : 0, size = alloc ? (gone ? (zone ? c : b) : (zone ? b : a)) : 0;
    if (freed) {
        os_unfair_lock_lock(&lock);
        for (uint32_t i = mix(freed) >> 5, n = 0; n < 64 && kept[i % SLOTS].at; i++, n++) if (kept[i % SLOTS].at == freed) { kept[i % SLOTS].at = 1; break; }
        os_unfair_lock_unlock(&lock);
    }
    if (alloc && result && (size >= LARGE || sampled(result))) {
        Kept k = {result, (uint32_t)size, now_s};
        backtrace(k.by, DEPTH);
        os_unfair_lock_lock(&lock);
        for (uint32_t i = mix(result) >> 5, n = 0; n < 64; i++, n++) if (kept[i % SLOTS].at < 2) { kept[i % SLOTS] = k; break; }
        os_unfair_lock_unlock(&lock);
    }
}
void where(char *out, size_t n, void *pc) {
    Dl_info i;
    if (!dladdr(pc, &i)) { snprintf(out, n, "%p", pc); return; }
    const char *f = strrchr(i.dli_fname, '/');
    snprintf(out, n, "%s+%lx(%s)", f ? f + 1 : i.dli_fname, (long)pc - (long)i.dli_fbase, i.dli_sname ?: "?");
}
static void tell(uint32_t from, uint32_t to) {  // what was allocated in this span and is still there
    Kept *copy = malloc(SLOTS * sizeof *copy);
    if (!copy) return;
    os_unfair_lock_lock(&lock); memcpy(copy, kept, SLOTS * sizeof *copy); os_unfair_lock_unlock(&lock);
    NSMutableDictionary *bytes = [NSMutableDictionary new], *count = [NSMutableDictionary new], *example = [NSMutableDictionary new];
    size_t all = 0;
    for (int i = 0; i < SLOTS; i++) {
        Kept *k = &copy[i];
        if (k->at < 2 || k->when < from || k->when >= to) continue;
        NSData *key = [NSData dataWithBytes:k->by + 2 length:8 * sizeof(void *)];
        bytes[key] = @([bytes[key] unsignedLongValue] + k->size * weight(k->size)); count[key] = @([count[key] intValue] + weight(k->size)); example[key] = @(i);
        all += k->size * weight(k->size);
    }
    probe_log("leaks: %zu MB allocated from %u to %u s and still there", all >> 20, from, to);
    int shown = 0;
    for (NSData *key in [bytes keysSortedByValueUsingComparator:^(id x, id y) { return [y compare:x]; }]) {
        if (shown++ == 14) break;
        Kept *k = &copy[[example[key] intValue]];
        probe_log("leaks: %lu KB in %d pieces, such as one of %u bytes:", [bytes[key] unsignedLongValue] >> 10, [count[key] intValue], k->size);
        for (int f = 2; f < DEPTH && k->by[f]; f++) { char s[300]; where(s, sizeof s, k->by[f]); probe_log("leaks:     %.200s", s); }
    }
    free(copy);
}
// Development only: Documents/sample.txt starts ten seconds of looking at the busiest threads, a thousand times a second. Documents/samples.txt then has for
// each what it was in: FEX's code by its address, with the words there, a chain for a word without a piece (see pieces.cpp), or native code.
typedef struct { uint64_t magic, arena, shift, first, other, kinds, kindsEnd, backs, position, chains; } Pieces;
static bool peek(uint64_t at, void *to, size_t n) { vm_size_t got; return !vm_read_overwrite(mach_task_self(), at, n, (vm_address_t)to, &got) && got == n; }
static NSString *waiting(thread_t thread) { // where a thread that does not run stands, and who called that
    arm_thread_state64_t a; mach_msg_type_number_t an = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&a, &an)) return @"waits";
    NSMutableString *said = [NSMutableString stringWithString:@"waits"];
    uint64_t pc = a.__pc & 0xFFFFFFFFFF, frame[2] = {a.__fp, a.__lr};
    for (int i = 0; i < 9 && pc > 0x100000000; i++) {
        char w[300]; where(w, sizeof w, (void *)pc); [said appendFormat:@" %.90s", w];
        if (i) { if (!peek(frame[0], frame, 16)) break; }
        pc = frame[1] & 0xFFFFFFFFFF;
    }
    return said;
}
// The Windows file that an address of a game's own code is in, and the place in it
static NSString *guest_place(uint64_t rip) {
    for (uint64_t at = rip & ~0xffffull, end = at - (256 << 20); at > end && at > 0x10000; at -= 0x10000) {
        uint16_t mz; uint32_t pe, size, dir[2], debug[7];
        if (!peek(at, &mz, 2)) return @"made at run time";
        if (mz != 0x5a4d || !peek(at + 0x3c, &pe, 4) || pe > 0x1000 || !peek(at + pe + 0x50, &size, 4)) continue;
        if (rip - at >= size) return @"made at run time";
        uint16_t kind = 0; char name[260] = "";
        peek(at + pe + 0x18, &kind, 2);
        if (peek(at + pe + (kind == 0x20b ? 0xb8 : 0xa8), dir, 8) && dir[0] && peek(at + dir[0], debug, 28) && peek(at + debug[5] + 24, name, 200)) name[199] = 0;
        char *last = strrchr(name, '\\'); if (!last) last = strrchr(name, '/');
        return [NSString stringWithFormat:@"%s+%llx", last ? last + 1 : name[0] ? name : "?", rip - at];
    }
    return @"made at run time";
}
// Where a thread stands with all its callers. Of a game's own code there are no frames: what is on its stack and comes after a call instead.
static NSString *whole_stack(thread_t thread) {
    thread_extended_info_data_t e = {0}; mach_msg_type_number_t en = THREAD_EXTENDED_INFO_COUNT;
    thread_info(thread, THREAD_EXTENDED_INFO, (thread_info_t)&e, &en);
    NSMutableString *said = [NSMutableString stringWithFormat:@"stack %u %s:", thread, e.pth_name];
    arm_thread_state64_t a; mach_msg_type_number_t an = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&a, &an)) return @"";
    uint64_t pc = a.__pc & 0xFFFFFFFFFF, frame[2] = {a.__fp, a.__lr}, last = 0;
    for (int i = 0; i < 40 && pc > 0x100000000; i++) {
        char w[300] = "";
        bool windows = pc >= 0x7000000000 && pc < 0x7400000000;
        if (!windows) where(w, sizeof w, (void *)pc);
        [said appendFormat:@" %.90s", windows ? guest_place(pc).UTF8String : w];
        if (i) { last = frame[0]; if (!peek(frame[0], frame, 16)) break; }
        pc = frame[1] & 0xFFFFFFFFFF;
    }
    if (last < 0x7000000000 || last >= 0x7400000000) return [said stringByAppendingString:@"\n"];
    [said appendString:@" |"];
    int found = 0;
    for (uint64_t at = last & ~7ull; at < last + 0x3000 && found < 24; at += 8) {
        uint64_t to; uint8_t b[7];
        if (!peek(at, &to, 8)) break;
        if (to < 0x7000000000 || to >= 0x7400000000 || !peek(to - 7, b, 7)) continue;
        if (b[2] != 0xe8 && !(b[5] == 0xff && (b[6] & 0x38) == 0x10) && !(b[4] == 0xff && (b[5] & 0xf8) == 0x50) && !(b[1] == 0xff && (b[2] & 0x38) == 0x10)) continue;
        NSString *place = guest_place(to);
        if (![place hasPrefix:@"made"]) { [said appendFormat:@" %@", place]; found++; }
    }
    return [said stringByAppendingString:@"\n"];
}
// What the busiest threads were at when the system worked for them, and the last address that each faulted at, a thousand times a second. The threads are chosen anew every 200 ms.
static void sample_faults(void) {
    enum { MOST = 4, SAMPLES = 7000 };
    NSCountedSet<NSString *> *regions = [NSCountedSet new], *by = [NSCountedSet new], *work = [NSCountedSet new];
    NSCountedSet<NSNumber *> *pages = [NSCountedSet new];
    thread_t busy[MOST] = {0}, me = mach_thread_self();
    uint64_t last[MOST] = {0}, spent[MOST] = {0};  // microseconds in the system
    int count = 0;
    for (int s = 0; s < SAMPLES; s++) @autoreleasepool {
        if (s % 200 == 0) {
            for (int k = 0; k < count; k++) mach_port_deallocate(mach_task_self(), busy[k]);
            thread_act_array_t all; mach_msg_type_number_t n;
            if (task_threads(mach_task_self(), &all, &n)) return;
            int usage[MOST] = {0};
            count = 0;
            for (mach_msg_type_number_t j = 0; j < n; j++) {
                thread_basic_info_data_t b; mach_msg_type_number_t bn = THREAD_BASIC_INFO_COUNT;
                bool take = all[j] != me && !thread_info(all[j], THREAD_BASIC_INFO, (thread_info_t)&b, &bn) && b.cpu_usage >= TH_USAGE_SCALE / 25 && (count < MOST || usage[MOST - 1] < b.cpu_usage);
                if (!take) { mach_port_deallocate(mach_task_self(), all[j]); continue; }
                if (count == MOST) mach_port_deallocate(mach_task_self(), busy[MOST - 1]);
                int k = count < MOST ? count++ : MOST - 1;
                for (; k && usage[k - 1] < b.cpu_usage; k--) usage[k] = usage[k - 1], busy[k] = busy[k - 1];
                usage[k] = b.cpu_usage, busy[k] = all[j];
            }
            vm_deallocate(mach_task_self(), (vm_address_t)all, n * sizeof *all);
            memset(last, 0, sizeof last), memset(spent, 0, sizeof spent);
            for (int k = 0; k < count; k++) for (int u = 0; u < usage[k] / 10; u++) [work addObject:[NSString stringWithFormat:@"%u", busy[k]]];
        }
        for (int k = 0; k < count; k++) {
            arm_exception_state64_t e; mach_msg_type_number_t en = ARM_EXCEPTION_STATE64_COUNT;
            thread_basic_info_data_t t; mach_msg_type_number_t tn = THREAD_BASIC_INFO_COUNT;
            if (thread_get_state(busy[k], ARM_EXCEPTION_STATE64, (thread_state_t)&e, &en) || thread_info(busy[k], THREAD_BASIC_INFO, (thread_info_t)&t, &tn)) continue;
            uint64_t system = t.system_time.seconds * 1000000ull + t.system_time.microseconds, more = spent[k] ? system - spent[k] : 0;
            bool moved = last[k] && e.__far != last[k];
            last[k] = e.__far, spent[k] = system;
            if (more < 100) continue;
            arm_thread_state64_t a; mach_msg_type_number_t an = ARM_THREAD_STATE64_COUNT;
            if (thread_get_state(busy[k], ARM_THREAD_STATE64, (thread_state_t)&a, &an)) continue;
            vm_address_t at = e.__far & 0xFFFFFFFFFF; vm_size_t size = 0; natural_t depth = 16;
            struct vm_region_submap_info_64 i; mach_msg_type_number_t c = VM_REGION_SUBMAP_INFO_COUNT_64;
            uint64_t page = at >> 14;
            if (vm_region_recurse_64(mach_task_self(), &at, &size, &depth, (vm_region_recurse_info_t)&i, &c)) continue;
            char w[300], v[300];
            where(w, sizeof w, (void *)(a.__pc & 0xFFFFFFFFFF)), where(v, sizeof v, (void *)(a.__lr & 0xFFFFFFFFFF));
            [pages addObject:@(page)];
            [regions addObject:[NSString stringWithFormat:@"%lx + %lx tag %u share %u access %d esr %x", (unsigned long)at, (unsigned long)size, i.user_tag, i.share_mode, i.protection, e.__esr]];
            [by addObject:[NSString stringWithFormat:@"thread %u %s %.120s < %.120s", busy[k], moved ? "new address" : "same address", w, v]];
        }
        usleep(1000);
    }
    NSMutableString *said = [NSMutableString new];
    unsigned long whole = 0;
    for (NSNumber *p in pages) whole += [pages countForObject:p];
    [said appendFormat:@"%lu times in the system, last faults at %lu pages", whole, (unsigned long)pages.count];
    for (NSArray *one in @[@[@"busy", work], @[@"region", regions], @[@"by", by]]) {
        NSCountedSet *set = one[1];
        int shown = 0;
        for (id x in [set.allObjects sortedArrayUsingComparator:^(id a, id b) { return [@([set countForObject:b]) compare:@([set countForObject:a])]; }])
            if (shown++ < 14) [said appendFormat:@" | %@ %lu: %@", one[0], (unsigned long)[set countForObject:x], x];
    }
    int shown = 0;
    for (NSNumber *x in [pages.allObjects sortedArrayUsingComparator:^(NSNumber *a, NSNumber *b) { return [@([pages countForObject:b]) compare:@([pages countForObject:a])]; }])
        if (shown++ < 14) [said appendFormat:@" | page %lu: %llx", (unsigned long)[pages countForObject:x], x.unsignedLongLongValue << 14];
    for (NSString *part in [said componentsSeparatedByString:@" | "]) probe_log("faults: %s", part.UTF8String);
    mach_port_deallocate(mach_task_self(), me);
}
void sample_threads(void) {
    if (!access([NSHomeDirectory() stringByAppendingPathComponent:@"Documents/faults.txt"].fileSystemRepresentation, F_OK)) { sample_faults(); return; }
    enum { MOST = 6, SAMPLES = 8000, PROCESSES = 8 };
    Pieces with[PROCESSES]; int processes = 0;
    for (vm_address_t at = 0x7400000000; at < 0x7c00000000 && processes < PROCESSES;) {
        vm_size_t size; vm_region_basic_info_data_64_t b; mach_msg_type_number_t bn = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t o;
        if (vm_region_64(mach_task_self(), &at, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&b, &bn, &o)) break;
        Pieces p;
        if (b.protection & VM_PROT_READ && peek(at, &p, 72) && p.magic == 0x7365636569702121) { p.chains = at; with[processes++] = p; }
        at += size;
    }
    thread_act_array_t all; mach_msg_type_number_t n;
    if (task_threads(mach_task_self(), &all, &n)) return;
    thread_t busy[MOST], me = mach_thread_self(); int usage[MOST] = {0}, count = 0;
    for (mach_msg_type_number_t j = 0; j < n; j++) {
        thread_basic_info_data_t b; mach_msg_type_number_t bn = THREAD_BASIC_INFO_COUNT;
        if (all[j] == me || thread_info(all[j], THREAD_BASIC_INFO, (thread_info_t)&b, &bn) || b.cpu_usage < TH_USAGE_SCALE / 25) continue;
        if (count == MOST && usage[MOST - 1] >= b.cpu_usage) continue;
        int k = count < MOST ? count++ : MOST - 1;
        for (; k && usage[k - 1] < b.cpu_usage; k--) usage[k] = usage[k - 1], busy[k] = busy[k - 1];
        usage[k] = b.cpu_usage, busy[k] = all[j];
    }
    NSMutableArray<NSCountedSet *> *seen = [NSMutableArray new];
    for (int k = 0; k < count; k++) [seen addObject:[NSCountedSet new]];
    NSMutableDictionary<NSNumber *, NSData *> *lines = [NSMutableDictionary new];  // read when first seen: FEX may throw its code away before the end
    NSCountedSet<NSNumber *> *guest = [NSCountedSet new];
    NSMutableDictionary<NSString *, NSNumber *> *faults = [NSMutableDictionary new];  // the program's page faults since the last look, by what the busiest thread is in
    struct rusage before = {0}, now;
    getrusage(RUSAGE_SELF, &before);
    for (int s = 0; s < SAMPLES; s++) {
        for (int k = 0; k < count; k++) @autoreleasepool {
            arm_thread_state64_t a; mach_msg_type_number_t an = ARM_THREAD_STATE64_COUNT;
            thread_basic_info_data_t b; mach_msg_type_number_t bn = THREAD_BASIC_INFO_COUNT;
            if (thread_info(busy[k], THREAD_BASIC_INFO, (thread_info_t)&b, &bn) || b.run_state != TH_STATE_RUNNING) { [seen[k] addObject:waiting(busy[k])]; continue; }
            if (thread_get_state(busy[k], ARM_THREAD_STATE64, (thread_state_t)&a, &an)) continue;
            uint64_t pc = a.__pc & 0xFFFFFFFFFF, lr = a.__lr & 0xFFFFFFFFFF;
            NSString *what = nil;
            for (int i = 0; i < processes && !what; i++) {
                Pieces *p = &with[i];
                bool chain = pc >= p->kinds && pc < p->kindsEnd;
                if (!chain && (pc < p->first || pc >= p->other)) continue;
                uint64_t cell = p->position == 29 ? a.__fp : a.__x[p->position], cells[2];
                if (chain && cell - p->chains < 1 << 28)
                    for (int far = 0; far < 40 && peek(cell, cells, 16); far++, cell += 16)
                        if (cells[0] >= p->backs && cells[0] < p->kindsEnd) { cell = cells[1] - 16; break; }
                uint64_t code = (cell - p->shift) / 4;
                if (code - p->arena >= 1 << 28) continue; // of another process with the same library
                uint32_t word = 0;
                if (chain) peek(code, &word, 4);
                NSNumber *line = @(code & ~63ull);
                uint32_t w[16];
                if (!lines[line] && peek(code & ~63ull, w, 64)) lines[line] = [NSData dataWithBytes:w length:64];
                uint64_t header, rip; uint32_t tail;  // what FEX notes at a block's start
                if (!k && peek(a.__x[28], &header, 8) && peek(header, &tail, 4) && peek(header + tail + 8, &rip, 8)) [guest addObject:@(rip)];
                what = chain ? [NSString stringWithFormat:@"chain %08x %llx %llx", word, code, pc - p->kinds] : [NSString stringWithFormat:@"piece %llx %llx", code, pc - p->first];
            }
            if (!what) { char w[300], v[300]; where(w, sizeof w, (void *)pc); where(v, sizeof v, (void *)lr); what = [NSString stringWithFormat:@"native %.120s < %.120s", w, v]; }
            [seen[k] addObject:what];
            if (!k && !getrusage(RUSAGE_SELF, &now)) {
                uint64_t header, rip; uint32_t tail;
                NSString *in = [what hasPrefix:@"native"] ? what : peek(a.__x[28], &header, 8) && peek(header, &tail, 4) && peek(header + tail + 8, &rip, 8) ? [@"guest " stringByAppendingString:guest_place(rip)] : @"?";
                faults[in] = @(faults[in].longValue + now.ru_minflt + now.ru_majflt - before.ru_minflt - before.ru_majflt);
                before = now;
            }
        }
        usleep(1000);
    }
    NSMutableString *said = [NSMutableString new];
    for (int i = 0; i < processes; i++) [said appendFormat:@"process %d arena %llx shift %llx\n", i, with[i].arena, with[i].shift];
    for (int k = 0; k < count; k++) {
        thread_extended_info_data_t e = {0}; mach_msg_type_number_t en = THREAD_EXTENDED_INFO_COUNT;
        thread_info(busy[k], THREAD_EXTENDED_INFO, (thread_info_t)&e, &en);
        [said appendFormat:@"thread %u %d%% %s\n", busy[k], usage[k] * 100 / TH_USAGE_SCALE, e.pth_name];
        for (NSString *what in seen[k]) [said appendFormat:@"%lu %@\n", (unsigned long)[seen[k] countForObject:what], what];
    }
    for (mach_msg_type_number_t j = 0; j < n; j++) if (all[j] != me) [said appendString:whole_stack(all[j])];
    NSCountedSet<NSString *> *files = [NSCountedSet new];
    unsigned long whole = 0;
    for (NSNumber *g in guest) {
        NSString *file = [guest_place(g.unsignedLongLongValue) componentsSeparatedByString:@"+"][0];
        for (NSUInteger i = [guest countForObject:g]; i; i--, whole++) [files addObject:file];
    }
    NSMutableString *shares = [NSMutableString new];
    for (NSString *f in [files.allObjects sortedArrayUsingComparator:^(NSString *a, NSString *b) { return [@([files countForObject:b]) compare:@([files countForObject:a])]; }])
        if ([files countForObject:f] * 50 > whole) [shares appendFormat:@" %@ %lu%%", f, (unsigned long)[files countForObject:f] * 100 / whole];
    probe_log("sample: the game's own code, %lu:%s", whole, shares.UTF8String);
    for (NSNumber *g in guest) [said appendFormat:@"guest %lu %llx %@\n", (unsigned long)[guest countForObject:g], g.unsignedLongLongValue, guest_place(g.unsignedLongLongValue)];
    for (NSString *f in faults) if (faults[f].longValue) [said appendFormat:@"faults %@ %@\n", faults[f], f];
    for (NSNumber *l in lines) {
        const uint32_t *w = lines[l].bytes;
        [said appendFormat:@"line %llx", l.unsignedLongLongValue];
        for (int i = 0; i < 16; i++) [said appendFormat:@" %08x", w[i]];
        [said appendString:@"\n"];
    }
    [said writeToFile:[NSHomeDirectory() stringByAppendingPathComponent:@"Documents/samples.txt"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    probe_log("sample: %d threads, %d processes with pieces", count, processes);
    for (mach_msg_type_number_t j = 0; j < n; j++) mach_port_deallocate(mach_task_self(), all[j]);
    mach_port_deallocate(mach_task_self(), me);
    vm_deallocate(mach_task_self(), (vm_address_t)all, n * sizeof *all);
}
static uint32_t began, ended;
void leaks_game(bool starts) {
    os_unfair_lock_lock(&lock);
    if (starts) { began = now_s; ended = 0; } else ended = now_s;
    os_unfair_lock_unlock(&lock);
}
void leaks_start(void) {
    kept = calloc(SLOTS, sizeof *kept);
    if (!kept) return;
    dispatch_queue_t q = dispatch_queue_create("leaks", NULL);
    static dispatch_source_t t;
    t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    dispatch_source_set_timer(t, DISPATCH_TIME_NOW, NSEC_PER_SEC, 0);
    dispatch_source_set_event_handler(t, ^{
        os_unfair_lock_lock(&lock);
        uint32_t from = began, to = ended, now = ++now_s;
        os_unfair_lock_unlock(&lock);
        if (to && now == to + 8) tell(from, to + 1);
    });
    dispatch_resume(t);
#ifndef PUBLIC_ONLY  // Apple does not publish it
    malloc_logger = heard;
#else
    (void)heard;
#endif
}
