// Ways into the program's code for everything of Apple's that calls it. iOS ends an app that jumps to code it did not sign, so nothing of Apple's
// may ever hold an address of the program's functions: it gets a signed stub (enter.S) instead. Included by valve.cpp.
#include <cstring>
#include <mach/mach.h>
#include <mutex>
#include <objc/message.h>
#include <objc/runtime.h>
#include <signal.h>
#include <unordered_map>

extern "C" {
extern uint8_t valve_ways[], valve_gates[];
extern uint64_t valve_targets[32768];
uint64_t valve_gate(uint64_t n, uint64_t *x);
void valve_returned(uint64_t x0);
}

constexpr uint64_t kObject = 1ull << 63; // valve_returned is to see what the function returns
static uint64_t way(uint64_t at, uint64_t kind = 0) {
    if (!pieces::contains(at)) return at;
    static std::mutex lock;
    static std::unordered_map<uint64_t, uint32_t> have;
    static uint32_t count;
    std::lock_guard g(lock);
    auto [it, fresh] = have.try_emplace(at | kind, count);
    if (fresh) {
        if (count == 32768) { fprintf(stderr, "no more ways in\n"); abort(); }
        valve_targets[count++] = at | kind;
    }
    return uint64_t(valve_ways) + it->second * 8;
}
template <class T> static void turn(T &field) { uint64_t v; memcpy(&v, &field, 8); v = way(v); memcpy(&field, &v, 8); }

static bool codeAt(uint64_t at);  // valve.cpp: whether an address is in the program's instructions
// A block: its function, and those that copy and drop what it holds. One that the program has just made lies on its stack, a constant one in its data
// (virtuals() has turned those), and the runtime makes all others by copying.
extern "C" void *_NSConcreteStackBlock[], *_NSConcreteGlobalBlock[];
struct Block { void *isa; int flags, reserved; uint64_t invoke; struct { uint64_t reserved, size, copy, dispose; } *descriptor; };
static void block(Block *b) {
    if (pieces::contains(b->invoke)) turn(b->invoke);
    if (b->flags & 1 << 25 && pieces::contains(uint64_t(b->descriptor))) turn(b->descriptor->copy), turn(b->descriptor->dispose);
}
static void argument(uint64_t &x, const uint64_t *sp) {
    if (pieces::contains(x)) { if (codeAt(x)) x = way(x); }
    else if (!(x & 7) && x - uint64_t(sp) < 1 << 18 && *reinterpret_cast<void **>(x) == _NSConcreteStackBlock) block(reinterpret_cast<Block *>(x));
}
static void action(uint64_t *x) { // sigaction: a changed copy, for the program may keep its own
    if (!x[1]) return;
    static thread_local struct sigaction copy;
    memcpy(&copy, reinterpret_cast<void *>(x[1]), sizeof copy);
    turn(copy.__sigaction_u.__sa_sigaction);
    x[1] = uint64_t(&copy);
}
static void stream(uint64_t *x) { auto *z = reinterpret_cast<uint64_t *>(x[0]); turn(z[8]), turn(z[9]); } // zlib: zalloc, zfree
static void bzip(uint64_t *x) { auto *z = reinterpret_cast<uint64_t *>(x[0]); turn(z[7]), turn(z[8]); }
static void context(uint64_t at, unsigned from, unsigned to) { if (at) for (unsigned i = from; i <= to; i++) turn(reinterpret_cast<uint64_t *>(at)[i]); }
static void observe(uint64_t *x) { context(x[2], 2, 4); }           // a CF context: version, info, retain, release, copyDescription
static void source(uint64_t *x) { context(x[2], 2, 9); }            // CFRunLoopSourceCreate: and equal, hash, schedule, cancel, perform
static void events(uint64_t *x) { context(x[2], 2, 4); }

struct Taker { unsigned functions; void (*more)(uint64_t *); unsigned blocks; };
static const std::unordered_map<std::string, Taker> takers = {
    {"pthread_create", {1 << 2}}, {"pthread_once", {1 << 1}}, {"pthread_key_create", {1 << 1}}, {"pthread_atfork", {7}}, {"atexit", {1}}, {"__cxa_atexit", {1}},
    {"_tlv_atexit", {1}}, {"__cxa_thread_atexit", {1}}, {"__cxa_throw", {1 << 2}}, {"qsort", {1 << 3}}, {"qsort_r", {1 << 4}}, {"heapsort", {1 << 3}}, {"mergesort", {1 << 3}}, {"bsearch", {1 << 4}},
    {"scandir", {3 << 2}}, {"signal", {1 << 1}}, {"sigaction", {0, action}}, {"makecontext", {1 << 1}}, {"ftw", {1 << 1}}, {"nftw", {1 << 1}}, {"glob", {1 << 2}},
    {"dispatch_async_f", {1 << 2}}, {"dispatch_sync_f", {1 << 2}}, {"dispatch_barrier_async_f", {1 << 2}}, {"dispatch_once_f", {1 << 2}}, {"dispatch_group_async_f", {1 << 3}},
    {"dispatch_group_notify_f", {1 << 3}}, {"dispatch_after_f", {1 << 3}}, {"dispatch_apply_f", {1 << 3}}, {"dispatch_set_finalizer_f", {1 << 1}},
    {"dispatch_source_set_event_handler_f", {1 << 1}}, {"dispatch_source_set_cancel_handler_f", {1 << 1}}, {"dispatch_source_set_registration_handler_f", {1 << 1}},
    {"dispatch_async", {0, nullptr, 1 << 1}}, {"dispatch_sync", {0, nullptr, 1 << 1}}, {"dispatch_once", {0, nullptr, 1 << 1}}, {"dispatch_after", {0, nullptr, 1 << 2}},
    {"dispatch_group_async", {0, nullptr, 1 << 2}}, {"dispatch_source_set_event_handler", {0, nullptr, 1 << 1}}, {"dispatch_source_set_cancel_handler", {0, nullptr, 1 << 1}},
    {"_Block_copy", {0, nullptr, 1}}, {"objc_retainBlock", {0, nullptr, 1}}, {"objc_msgSend", {0, nullptr, 0xfc}}, {"objc_msgSendSuper2", {0, nullptr, 0xfc}}, {"class_addMethod", {1 << 2}}, {"CGDisplayStreamCreateWithDispatchQueue", {0, nullptr, 1 << 6}},
    {"_ZNSt3__111__call_onceERVmPvPFvS2_E", {1 << 2}}, {"_ZSt13set_terminatePFvvE", {1}}, {"_ZSt15set_new_handlerPFvvE", {1}},
    {"SCNetworkReachabilitySetCallback", {1 << 1, observe}}, {"IORegisterForSystemPower", {1 << 2}}, {"IOServiceAddMatchingNotification", {1 << 3}}, {"IOServiceAddInterestNotification", {1 << 3}},
    {"FSEventStreamCreate", {1 << 1, events}}, {"CFRunLoopSourceCreate", {0, source}}, {"CFRunLoopTimerCreate", {1 << 5}}, {"CFRunLoopObserverCreate", {1 << 4}},
    {"SCDynamicStoreCreate", {1 << 2}}, {"CFNotificationCenterAddObserver", {1 << 2}}, {"DARegisterDiskAppearedCallback", {1 << 2}}, {"DARegisterDiskDisappearedCallback", {1 << 2}},
    {"DADiskUnmount", {1 << 2}}, {"DADiskEject", {1 << 2}}, {"DADiskMount", {1 << 3}}, {"DADiskMountWithArguments", {1 << 3}},
    {"AudioDeviceCreateIOProcID", {1 << 1}}, {"AudioObjectAddPropertyListener", {1 << 2}}, {"AudioObjectRemovePropertyListener", {1 << 2}},
    {"VTDecompressionSessionCreate", {0, [](uint64_t *x) { context(x[4], 0, 0); }}}, {"VTCompressionSessionCreate", {1 << 7}},
    {"CVPixelBufferCreateWithBytes", {1 << 6}}, {"CGDataProviderCreateWithData", {1 << 3}},
    {"inflateInit_", {0, stream}}, {"inflateInit2_", {0, stream}}, {"deflateInit_", {0, stream}}, {"deflateInit2_", {0, stream}},
    {"SDL_AddEventWatch", {1}}, {"SDL_SetLogOutputFunction", {1}}, {"SDL_OpenAudioDeviceStream", {1 << 2}},
    {"BZ2_bzDecompressInit", {0, bzip}}, {"BZ2_bzCompressInit", {0, bzip}},
};
static struct { uint64_t to; const Taker *taker; const char *name; bool called; uint8_t told; } gates[4096];

// VALVE_WATCH=1: all of the system's functions go through a gate, which tells of each one's first call and of code addresses that nobody turned
static bool watching() { static const bool is = getenv("VALVE_WATCH"); return is; }
static bool readable(uint64_t at) {
    static const uint64_t page = 16384;
    static thread_local uint64_t good;
    if (at < 1ull << 32 || at & 7 || at >> 47) return false;
    if (at / page == good) return true;
    char seen;
    vm_size_t got = 0;
    if (vm_read_overwrite(mach_task_self(), at & ~(page - 1), 1, vm_address_t(&seen), &got)) return false;
    good = at / page;
    return true;
}
static bool executable(uint64_t at) {
    vm_address_t from = at;
    vm_size_t size = 0;
    natural_t depth = 16;
    vm_region_submap_info_64 about;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
    return !vm_region_recurse_64(mach_task_self(), &from, &size, &depth, vm_region_recurse_info_t(&about), &count) && from <= at && about.protection & VM_PROT_EXECUTE;
}
static void watch(uint64_t n, const uint64_t *x) {
    auto &g = gates[n];
    if (!g.called) g.called = true, fprintf(stderr, "first %s\n", g.name);
    for (unsigned i = 0; i < 8; i++) {
        if (g.told >> i & 1) continue;
        if (codeAt(x[i])) g.told |= 1 << i, fprintf(stderr, "UNTURNED %s x%u\n", g.name, i);
        else if (readable(x[i])) for (unsigned k = 0; k < 6; k++) if (const uint64_t at = x[i] + 8 * k; readable(at) && codeAt(*reinterpret_cast<uint64_t *>(at))) { g.told |= 1 << i; fprintf(stderr, "HOLDS %s x%u+%u\n", g.name, i, k * 8); break; }
    }
}

// What the app and a game get from CreateInterface is an object, whose virtual functions they call themselves. It gets a table of ways in, and so does
// each object that one of those functions returns. The program's own calls go through that table as well.
void valve_returned(uint64_t at) {
    if (!readable(at)) return;
    auto *const object = reinterpret_cast<uint64_t *>(at);
    const uint64_t table = *object;
    if (!pieces::contains(table) || table & 7 || codeAt(table) || !codeAt(*reinterpret_cast<uint64_t *>(table))) return;
    static std::mutex lock;
    static std::unordered_map<uint64_t, uint64_t *> made;
    std::lock_guard g(lock);
    uint64_t *&own = made[table];
    if (!own) {
        const auto *from = reinterpret_cast<uint64_t *>(table);
        size_t n = 0;
        while (n < 4096 && codeAt(from[n])) n++;
        own = static_cast<uint64_t *>(malloc((n + 2) * 8)) + 2;
        own[-2] = from[-2], own[-1] = from[-1];
        for (size_t i = 0; i < n; i++) own[i] = way(from[i], kObject);
    }
    *object = uint64_t(own);
}

uint64_t valve_gate(uint64_t n, uint64_t *x) {
    const Taker &t = *gates[n].taker;
    for (unsigned i = 0; i < 8; i++) {
        if (t.functions >> i & 1) x[i] = way(x[i]);
        if (t.blocks >> i & 1) argument(x[i], x);
    }
    if (t.more) t.more(x);
    if (watching()) watch(n, x);
    return gates[n].to;
}
// What an import of the program becomes. The app's own stand-ins for system functions have the same name after Z or Y.
static uint64_t gate(const char *name, uint64_t to) {
    if (!to || pieces::contains(to)) return to;
    auto it = takers.find(name + 1);
    if (it == takers.end() && (name[1] == 'Z' || name[1] == 'Y')) it = takers.find(name + 2);
    static const Taker nothing = {};
    const Taker *taker = it == takers.end() ? &nothing : &it->second;
    if (taker == &nothing && !(watching() && executable(to))) return to;
    static uint32_t count;
    static std::unordered_map<uint64_t, uint32_t> have;
    auto [at, fresh] = have.try_emplace(to, count);
    if (fresh) {
        if (count == 4096) { fprintf(stderr, "no more gates\n"); abort(); }
        gates[count++] = {to, taker, strdup(name), false, 0};
    }
    return uint64_t(valve_gates) + at->second * 8;
}

// Classes of C++ that have one of Apple's as their base (streams, shared pointers): Apple's code calls their virtual functions.
static void virtuals(uint8_t *from, size_t size, uint64_t kinds[3]) {
    auto *w = reinterpret_cast<uint64_t *>(from);
    const size_t n = size / 8;
    const auto isType = [&](uint64_t at) { return pieces::contains(at) && !(at & 7) && (*reinterpret_cast<uint64_t *>(at) == kinds[0] || *reinterpret_cast<uint64_t *>(at) == kinds[1] || *reinterpret_cast<uint64_t *>(at) == kinds[2]); };
    std::unordered_map<uint64_t, bool> known;
    auto apples = [&](auto &self, uint64_t type, int deep) -> bool {
        if (!type) return false;
        if (!pieces::contains(type)) return true;
        if (!isType(type) || deep > 20) return false;
        if (auto it = known.find(type); it != known.end()) return it->second;
        const auto *t = reinterpret_cast<uint64_t *>(type);
        bool is = false;
        if (t[0] == kinds[1]) is = self(self, t[2], deep + 1);
        else if (t[0] == kinds[2]) for (uint32_t i = 0, count = uint32_t(t[2] >> 32); i < count && i < 32; i++) is |= self(self, t[3 + 2 * i], deep + 1);
        return known[type] = is;
    };
    size_t turned = 0, blocks = 0;
    for (size_t i = 0; i + 4 <= n; i++) if (w[i] == uint64_t(_NSConcreteGlobalBlock) && codeAt(w[i + 2])) block(reinterpret_cast<Block *>(w + i)), blocks++;
    if (blocks) fprintf(stderr, "  %zu constant blocks\n", blocks);
    for (size_t i = 1; i < n; i++) {
        if (int64_t(w[i - 1]) > 0 || int64_t(w[i - 1]) < -(1 << 20) || !isType(w[i]) || !apples(apples, w[i], 0)) continue;
        for (size_t k = i + 1; k < n && pieces::contains(w[k]) && !isType(w[k]); k++) w[k] = way(w[k]), turned++;
    }
    if (turned) fprintf(stderr, "  %zu virtual functions for Apple's classes\n", turned);
}

// Classes of Objective-C, made again for the runtime, with ways in as their methods. Returns old and new.
static void classes(Class *list, size_t n, std::unordered_map<uint64_t, uint64_t> &made) {
    struct Data { uint32_t flags, start, size, reserved; uint64_t layout; const char *name; uint8_t *methods; uint64_t protocols; uint32_t *ivars; };
    struct Ivar { int32_t *offset; const char *name, *type; uint32_t align, size; };
    const auto data = [](uint64_t *c) { return reinterpret_cast<Data *>(c[4] & 0x7ffffffffff8); };
    const auto methods = [](Class to, const Data *d) {
        if (!d->methods) return;
        uint32_t head, count;
        memcpy(&head, d->methods, 4), memcpy(&count, d->methods + 4, 4);
        for (uint32_t i = 0; i < count; i++) {
            uint8_t *at = d->methods + 8 + i * (head & 0xfffc);
            if (head >> 31) {
                const auto *r = reinterpret_cast<int32_t *>(at);
                class_addMethod(to, *reinterpret_cast<SEL *>(at + r[0]), IMP(way(uint64_t(at + 8 + r[2]))), reinterpret_cast<const char *>(at + 4 + r[1]));
            } else {
                const auto *r = reinterpret_cast<uint64_t *>(at);
                class_addMethod(to, sel_registerName(reinterpret_cast<const char *>(r[0])), IMP(way(r[2])), reinterpret_cast<const char *>(r[1]));
            }
        }
    };
    for (size_t i = 0; i < n; i++) {
        auto *c = reinterpret_cast<uint64_t *>(list[i]);
        const Data *d = data(c);
        uint64_t base = c[1];
        if (auto it = made.find(base); it != made.end()) base = it->second;
        Class to = objc_allocateClassPair(reinterpret_cast<Class>(base), d->name, 0);
        if (!to) { fprintf(stderr, "  class %s is there already\n", d->name); made[uint64_t(c)] = uint64_t(objc_getClass(d->name)); continue; }
        const int32_t slide = int32_t(class_getInstanceSize(reinterpret_cast<Class>(base))) - int32_t(d->start);
        if (d->size > d->start) class_addIvar(to, "valve", d->size - d->start, 3, "?");
        if (d->ivars) for (uint32_t k = 0; k < d->ivars[1]; k++) if (auto *v = reinterpret_cast<Ivar *>(d->ivars + 2) + k; v->offset && slide > 0) *v->offset += (slide + 7) & ~7;
        methods(to, d);
        methods(object_getClass(id(to)), data(reinterpret_cast<uint64_t *>(c[0])));
        objc_registerClassPair(to);
        made[uint64_t(c)] = uint64_t(to);
        fprintf(stderr, "  class %s\n", d->name);
    }
}
