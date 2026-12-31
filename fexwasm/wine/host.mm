// The app's end: one hidden web view for each 32-bit Windows process, and the functions that the CPU module (WebCpu.inc) calls. See RUNTIME.md.
#import <Metal/Metal.h>
#import <WebKit/WebKit.h>
#import <arpa/inet.h>
#import <dlfcn.h>
#import <mach/mach.h>
#import <mach/mach_time.h>
#import <sys/event.h>
#import <sys/mman.h>
#import <sys/socket.h>
#import <sys/stat.h>
#include "../runtime.h"
#include "calls.h"
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <algorithm>
#include <vector>
#include <unordered_map>

using namespace fexwasm;
typedef int32_t NTSTATUS;

extern "C" { // virtual_ios.c, see patch.py
extern void (*fexwasm_access)(const void *addr, size_t size);
extern int (*fexwasm_fault)(void *addr);
int fexwasm_prot(const void *page);
int fexwasm_kind(const void *page);
void fexwasm_protect(void *page, int watch);
void fexwasm_lock(int take);
}

static void say(NSString *format, ...) {
    va_list a;
    va_start(a, format);
    NSString *s = [[NSString alloc] initWithFormat:format arguments:a];
    va_end(a);
    fprintf(stderr, "[fexwasm] %s\n", s.UTF8String);
}
static double now() {
    static mach_timebase_info_data_t t;
    if (!t.denom) mach_timebase_info(&t);
    return double(mach_absolute_time()) * t.numer / t.denom / 1e6;
}

// OpenGL: its functions for 32-bit programs, and which of them may run later (later.py).
extern "C" NTSTATUS (*const opengl32_unix_call_wow64_funcs[])(void *);
extern "C" NTSTATUS (*const opengl32_unix_call_funcs[])(void *);
extern "C" int ios_teb_tls_slot_offset;
#include "later.h"

// Where the queued calls of each thread are in the guest's addresses. Wine keeps that range free, see RUNTIME.md.
constexpr uint32_t kScratch = 0xF0000000, kScratchSize = kRoom;

struct Process {
    uint8_t *window;
    uint32_t unixCall;
    Runtime *runtime;
    WKWebView *web;
    int number;
    std::atomic<uint32_t> map{0};
    std::atomic<bool> dead{false}, ended{false};
    id page;
    std::atomic<uint8_t *> channels[kMostThreads];
    int files[kMostThreads]{}, queues[kMostThreads]{}; // of the channels: a queue reports writes to its file
    std::atomic<double> answered[kMostThreads]; // when a worker last had something to do
    bool taken[kMostThreads];
    std::atomic<Pause *> pauses[kMostThreads];
    std::unordered_set<uint32_t> shown; // for profiles
    struct { std::atomic<double> since{0}, spent{0}, parts[5]{}; std::atomic<uint32_t> at{0}, call{0}, native{0}, port{0}, stack{0}, times{0}, units{0}, reasons[8]{}; double left = 0; std::atomic<Link *> link{nullptr}; std::mutex lock; std::unordered_map<uint32_t, std::pair<uint32_t, double>> calls; } seen[kMostThreads]; // for report()
    std::mutex lock;
    uint32_t work[5]{}; // of the web, and both sides as last reported
    Sync<Native>::Work before[2]{};
    struct { std::unordered_set<uint64_t> units, blocks; uint64_t sent = 0, blocksSent = 0, bytes = 0; } code; // for report()
};
static std::atomic<Process *> processes[32];
static thread_local Process *current; // memory also changes on threads that run no guest code, which find() has to help

struct Use {
    Process *before = current;
    Use(Process *p) { current = p; }
    ~Use() { current = before; }
};
static Process *find(const void *address) {
    for (auto &p : processes)
        if (Process *x = p.load(std::memory_order_acquire))
            if ((uint8_t *)address >= x->window && (uint8_t *)address < x->window + (1ull << 32)) return x;
    return nullptr;
}
// Views of sections and files, of 32-bit processes and of all others, which are in this process too. A page may be writable at any of its
// addresses only while every web CPU that has it compares it. Guarded by Wine's virtual_mutex.
struct View { size_t size; uint64_t device, file; int64_t offset; };
static std::map<uint8_t *, View> views;
static std::multimap<uint64_t, uint8_t *> viewsOf; // by file
template <class F> static bool everyPlace(uint8_t *page, F f) { // calls f with each address of a page that is mapped more than once
    auto v = views.upper_bound(page);
    if (v == views.begin() || page >= (--v)->first + v->second.size) return false;
    const View &one = v->second;
    const int64_t at = one.offset + (page - v->first);
    auto [from, to] = viewsOf.equal_range(one.file);
    if (std::next(from) == to) return false;
    for (; from != to; ++from) {
        const View &o = views[from->second];
        if (o.device == one.device && at >= o.offset && at < o.offset + int64_t(o.size)) f(from->second + (at - o.offset));
    }
    return true;
}
static bool open(uint8_t *page) { // lets writes through, after every web CPU has begun to compare
    page = (uint8_t *)(uintptr_t(page) & ~uintptr_t(kUnit - 1));
    static bool within;
    if (within) return true;
    within = true;
    bool good = true;
    const bool many = everyPlace(page, [&](uint8_t *place) {
        if (Process *q = find(place)) { Use use(q); good &= q->runtime->compare(uint32_t((place - q->window) >> kUnitBits)); }
    });
    if (many && good) everyPlace(page, [](uint8_t *place) { fexwasm_protect(place, false); });
    within = false;
    return many && good;
}
extern "C" void fexwasm_unview(void *address, size_t size) { // virtual_ios.c
    for (auto v = views.begin(); v != views.end();) {
        if (v->first + v->second.size <= (uint8_t *)address || v->first >= (uint8_t *)address + size) { ++v; continue; }
        auto [from, to] = viewsOf.equal_range(v->second.file);
        for (; from != to; ++from) if (from->second == v->first) { viewsOf.erase(from); break; }
        v = views.erase(v);
    }
}
extern "C" void fexwasm_view(void *address, size_t size, uint64_t device, uint64_t file, int64_t offset) { // virtual_ios.c
    fexwasm_unview(address, size);
    views[(uint8_t *)address] = {size, device, file, offset};
    viewsOf.emplace(file, (uint8_t *)address);
}
static void closeChannel(Process *p, uint32_t n) {
    uint8_t *at = p->channels[n].exchange(nullptr);
    if (!at) return;
    munmap(at, 2 * size_t(kHalf));
    if (p->queues[n]) close(p->queues[n]);
    close(p->files[n]);
    p->queues[n] = p->files[n] = 0;
}
// Buffers in a program's memory. One is compared at every crossing from the first command on that lets the GPU write to it; most only the CPU writes.
struct Buffer { size_t written; int times; };
static std::unordered_map<uint8_t *, Buffer> buffers;
static std::mutex buffersLock;
static std::vector<Process *> over;
// The program in this window has ended (reuse false), or the window goes to another one, and no thread of the old one is left.
extern "C" void fexwasm_end(void *window, int reuse) { // virtual_ios.c
    fexwasm_lock(1);
    for (auto &q : processes) {
        Process *p = q;
        if (!p || p->window != window) continue;
        p->ended = true;
        q = nullptr;
        over.push_back(p);
        dispatch_async(dispatch_get_main_queue(), ^{
            p->web.navigationDelegate = nil;
            [p->web removeFromSuperview];
            p->web = nil;
            p->page = nil;
        });
    }
    if (reuse) {
        std::lock_guard<std::mutex> g(buffersLock);
        for (auto b = buffers.begin(); b != buffers.end();) b = b->first - (uint8_t *)window < 1ll << 32 && b->first >= (uint8_t *)window ? buffers.erase(b) : std::next(b);
    }
    if (reuse) for (auto i = over.begin(); i != over.end();) {
        Process *p = *i;
        if (p->window != window) { ++i; continue; }
        i = over.erase(i);
        for (uint32_t n = 0; n < kMostThreads; n++) closeChannel(p, n);
        delete p->runtime;
        dispatch_async(dispatch_get_main_queue(), ^{ delete p; });
    }
    fexwasm_lock(0);
}
static void onAccess(const void *address, size_t size) {
    if (!size) return;
    if (auto v = views.upper_bound((uint8_t *)address + size - 1); v != views.begin() && (--v)->first + v->second.size > (uint8_t *)address)
        for (size_t i = 0; i < size; i += kUnit) open((uint8_t *)address + i);
    Process *p = find(address);
    if (!p) return;
    Use use(p);
    const uint64_t from = uint64_t((uint8_t *)address - p->window) >> kUnitBits;
    const uint64_t to = (uint64_t((uint8_t *)address - p->window) + size - 1) >> kUnitBits;
    p->runtime->accessRange(uint32_t(from), uint32_t(std::min<uint64_t>(to + 1, kUnits)), [p](uint32_t u) {
        return fexwasm_prot(p->window + (u << kUnitBits)) & PROT_READ;
    });
}
static std::atomic<int64_t> sharedBytes;
static void share(void *address, size_t size, bool on) {
    Process *p = find(address);
    if (!p) return;
    Use use(p);
    p->runtime->shared(uint32_t((uint8_t *)address - p->window), size, on);
    const int64_t all = sharedBytes += on ? int64_t(size) : -int64_t(size);
    static std::atomic<int64_t> most{0};
    if (all > most + (4 << 20)) { most = all; say(@"process %d: the GPU writes to %lld KB", p->number, all >> 10); }
}
extern "C" void fexwasm_shared(void *address, size_t size, int on) { // winemetal_unix.c
    if (on && !find(address)) return;
    {
        std::lock_guard<std::mutex> g(buffersLock);
        if (!on && !buffers.count((uint8_t *)address)) return;
        Buffer &b = buffers[(uint8_t *)address];
        if (on) { ++b.times; return; }
        if (--b.times > 0) return;
        size = b.written;
        buffers.erase((uint8_t *)address);
    }
    if (size) share(address, size, false);
}
extern "C" void fexwasm_written(void *resource) {
    id r = (__bridge id)resource;
    if (!r) return;
    id<MTLBuffer> buffer = [r respondsToSelector:@selector(contents)] ? r : [r respondsToSelector:@selector(buffer)] ? [(id<MTLTexture>)r buffer] : nil;
    if (!buffer || buffer.storageMode == MTLStorageModePrivate) return;
    void *address = buffer.contents;
    const size_t length = buffer.length;
    {
        std::lock_guard<std::mutex> g(buffersLock);
        auto b = buffers.find((uint8_t *)address);
        if (b == buffers.end() || b->second.written >= length) return;
    }
    // Aliases starting at the same address may have different lengths. Publish
    // coverage only after the last new page is tracked. Never wait for Wine
    // under buffersLock (window teardown takes the locks in the other order).
    fexwasm_lock(1);
    size_t before = length;
    {
        std::lock_guard<std::mutex> g(buffersLock);
        auto b = buffers.find((uint8_t *)address);
        if (b != buffers.end()) before = b->second.written;
    }
    if (before < length) {
        const uintptr_t base = (uintptr_t)address;
        size_t start = before ? ((base + before + kUnit - 1) & ~uintptr_t(kUnit - 1)) - base : 0;
        start = std::min(start, length);
        if (start < length) share((uint8_t *)address + start, length - start, true);
        if (start > before) sharedBytes += int64_t(start - before);
        // The command still owns the buffer. Keep all written pages until
        // the last alias goes away, including asynchronous GPU work.
        std::lock_guard<std::mutex> g(buffersLock);
        auto b = buffers.find((uint8_t *)address);
        if (b != buffers.end()) b->second.written = length;
    }
    fexwasm_lock(0);
}
static int onFault(void *address) {
    fexwasm_lock(1);
    const bool opened = open((uint8_t *)address);
    fexwasm_lock(0);
    if (opened) return 1;
    Process *p = find(address);
    Use use(p);
    return p && p->runtime->fault(uint32_t((uint8_t *)address - p->window));
}

@interface FexWasmPage : NSObject <WKNavigationDelegate>
@property Process *process;
@end
@implementation FexWasmPage
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)w {
    say(@"process %d: iOS ended the web page", self.process->number);
    self.process->dead = true;
}
- (void)webView:(WKWebView *)w didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e {
    say(@"process %d: %@", self.process->number, e);
    self.process->dead = true;
}
@end

// The files, and the workers' questions, over a local connection: only a page from http://127.0.0.1 may have shared memory and a file of its own.
static uint8_t *mapChannel(NSString *magic, int &file, int &queue) {
    NSString *lib = NSSearchPathForDirectoriesInDomains(NSLibraryDirectory, NSUserDomainMask, YES)[0];
    NSString *root = [lib stringByAppendingPathComponent:@"WebKit"];
    const off_t size = 2 * off_t(kHalf);
    for (NSString *name in [NSFileManager.defaultManager enumeratorAtPath:root]) {
        const char *path = [root stringByAppendingPathComponent:name].fileSystemRepresentation;
        struct stat st;
        if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size != size + 4096) continue;
        int fd = open(path, O_RDWR);
        if (fd < 0) continue;
        char text[64]{};
        if (pread(fd, text, sizeof text - 1, size) > 0 && !strcmp(text, magic.UTF8String)) {
            void *m = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (m == MAP_FAILED) { close(fd); return nullptr; }
            struct kevent e;
            EV_SET(&e, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE, 0, nullptr);
            file = fd;
            queue = kqueue();
            if (kevent(queue, &e, 1, nullptr, 0, nullptr)) { say(@"no events for a channel: %s", strerror(errno)); close(queue); queue = 0; }
            return (uint8_t *)m;
        }
        close(fd);
    }
    return nullptr;
}
static NSData *respond(NSString *path, NSString **type) {
    NSURLComponents *u = [NSURLComponents componentsWithString:path];
    NSMutableDictionary *q = [NSMutableDictionary new];
    for (NSURLQueryItem *i in u.queryItems) q[i.name] = i.value ?: @"";
    Process *p = processes[[q[@"p"] intValue] & 31].load();
    *type = @"text/plain";
    if ([u.path isEqual:@"/log"]) {
        NSString *text = q[@"s"];
        say(@"process %@: %@", q[@"p"], text);
        const NSRange hot = [text rangeOfString:@" hot "];
        if (p && hot.length) { // the code at the places of a profile
            for (NSString *place in [[text substringFromIndex:NSMaxRange(hot)] componentsSeparatedByString:@" "]) {
                const uint32_t at = uint32_t(strtoul(place.UTF8String, nullptr, 16));
                if (!(fexwasm_prot(p->window + at) & PROT_READ) || !(fexwasm_prot(p->window + at + 63) & PROT_READ)) continue;
                { std::lock_guard g(p->lock); if (!p->shown.insert(at).second) continue; }
                NSMutableString *code = [NSMutableString new];
                for (int i = 0; i < 64; i++) [code appendFormat:@"%02x", ((const uint8_t *)p->window)[at + i]];
                say(@"process %@: code at %08x %@", q[@"p"], at, code);
            }
        }
        return [NSData data];
    }
    if ([u.path isEqual:@"/ready"]) { if (p) p->map = uint32_t([q[@"map"] longLongValue]); const char *on = getenv("FEXWASM_TRACE"); return on && *on == '1' ? [@"profile" dataUsingEncoding:NSUTF8StringEncoding] : [NSData data]; }
    if ([u.path isEqual:@"/later"]) {
        const char *on = getenv("FEXWASM_LATER");
        if (!p || (on && *on == '0')) return [@"null" dataUsingEncoding:NSUTF8StringEncoding];
        const auto handle = uint64_t(uintptr_t(opengl32_unix_call_wow64_funcs));
        NSMutableArray *sizes = [NSMutableArray new], *kinds = [NSMutableArray new];
        for (uint8_t size : kLater) [sizes addObject:@(size)];
        for (uint8_t kind : kLaterKind) [kinds addObject:@(kind)];
        NSMutableArray *keys = [NSMutableArray new], *each = [NSMutableArray new], *counts = [NSMutableArray new];
        for (uint16_t key : kLaterKey) [keys addObject:@(key)];
        for (uint8_t n : kLaterEach) [each addObject:@(n)];
        for (uint8_t n : kLaterCount) [counts addObject:@(n)];
        return [NSJSONSerialization dataWithJSONObject:@{@"at": @(p->unixCall), @"low": @(uint32_t(handle)), @"high": @(uint32_t(handle >> 32)), @"sizes": sizes, @"kinds": kinds, @"keys": keys, @"each": each, @"counts": counts, @"scratch": @(kScratch + [q[@"n"] intValue] * kScratchSize)}
                                               options:0 error:nil];
    }
    if ([u.path isEqual:@"/channel"]) {
        const uint32_t n = [q[@"n"] intValue] % kMostThreads;
        uint8_t *m = p ? mapChannel(q[@"magic"], p->files[n], p->queues[n]) : nullptr;
        if (m) p->channels[n] = m;
        return [m ? @"ok" : @"no file" dataUsingEncoding:NSUTF8StringEncoding];
    }
    static NSSet *files;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ files = [NSSet setWithArray:@[@"index.html", @"page.mjs", @"thread.mjs", @"later.mjs", @"worker.mjs", @"helpers.wasm", @"helpers-worker.wasm"]]; });
    NSString *name = [u.path isEqual:@"/"] ? @"index.html" : u.path.lastPathComponent;
    if (![files containsObject:name]) return nil;
    if ([name hasSuffix:@".html"]) *type = @"text/html";
    if ([name hasSuffix:@".mjs"]) *type = @"text/javascript";
    if ([name hasSuffix:@".wasm"]) *type = @"application/wasm";
    return [NSData dataWithContentsOfFile:[@(getenv("FEXWASM_FILES") ?: "") stringByAppendingPathComponent:name]];
}
static int serve() {
    int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(28461); // the same each time: the page's files belong to its address
    if (bind(l, (sockaddr *)&a, sizeof a)) { a.sin_port = 0; bind(l, (sockaddr *)&a, sizeof a); }
    socklen_t n = sizeof a;
    if (listen(l, 64) || getsockname(l, (sockaddr *)&a, &n)) { close(l); return 0; }
    [NSThread detachNewThreadWithBlock:^{
        for (;;) {
            int s = accept(l, nullptr, nullptr);
            if (s < 0) { if (errno == EINTR || errno == ECONNABORTED) continue; say(@"accept: %s", strerror(errno)); return; }
            setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                std::string in;
                char part[4096];
                while (in.find("\r\n\r\n") == std::string::npos && in.size() < 65536) {
                    ssize_t r = read(s, part, sizeof part);
                    if (r <= 0) break;
                    in.append(part, size_t(r));
                }
                const size_t from = in.find(' '), to = from == std::string::npos ? from : in.find(' ', from + 1);
                NSString *type = @"text/plain";
                NSData *body = to == std::string::npos ? nil : respond(@(in.substr(from + 1, to - from - 1).c_str()), &type);
                NSString *head = [NSString stringWithFormat:@"HTTP/1.1 %@\r\nContent-Type: %@\r\nContent-Length: %lu\r\nConnection: close\r\nCache-Control: no-store\r\n"
                    "Cross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp\r\nCross-Origin-Resource-Policy: same-origin\r\n\r\n",
                    body ? @"200 OK" : @"404 Not Found", type, (unsigned long)body.length];
                NSMutableData *out = [[head dataUsingEncoding:NSUTF8StringEncoding] mutableCopy];
                if (body) [out appendData:body];
                for (size_t at = 0; at < out.length;) { ssize_t w = write(s, (char *)out.bytes + at, out.length - at); if (w <= 0) break; at += size_t(w); }
                close(s);
            });
        }
    }];
    return ntohs(a.sin_port);
}
static void script(Process *p, NSString *s) { dispatch_async(dispatch_get_main_queue(), ^{ [p->web evaluateJavaScript:s completionHandler:nil]; }); }

static uint8_t *openChannel(uint32_t n) {
    Process *p = current;
    p->channels[n] = nullptr;
    script(p, [NSString stringWithFormat:@"start(%u)", n]);
    const double from = now();
    while (!p->channels[n] && !p->dead && now() - from < 10000) usleep(200);
    p->answered[n] = now();
    return p->channels[n];
}
static void wake(uint32_t n) {
    Process *p = current;
    const double t = now();
    if (t - p->answered[n] > 100) script(p, [NSString stringWithFormat:@"wake(%u)", n]); // it sleeps after 120 ms, see thread.mjs
    p->answered[n] = t;
}
static void relax(uint32_t spins, uint32_t n) {
    if (Pause *w = current && n < kMostThreads ? current->pauses[n].load() : nullptr; w && w->asked == 1) {
        w->asked = 2;
        script(current, [NSString stringWithFormat:@"pause(%u)", n]);
    }
    if (spins < 4000) __asm__ volatile("isb");
    else {
        while (current && current->ended) sleep(1); // a thread that outlived its program
        if (current && current->dead) { say(@"the page is gone"); abort(); }
        const int queue = current && n < kMostThreads ? current->queues[n] : 0;
        struct kevent e;
        const timespec most{0, 50000000};
        if (queue) kevent(queue, nullptr, 0, &e, 1, &most);
        else usleep(spins < 6000 ? 20 : 200);
    }
}

static void report();
static void reportSamples();
static void sampler();
static void everyThread();
static std::mutex reporting; // while a report reads the processes
// No thread of any program is left, and all of their memory goes next.
extern "C" __attribute__((visibility("default"))) bool fexwasm_stop() { // Session.m
    std::lock_guard g(reporting);
    std::vector<Process *> all;
    all.swap(over);
    for (auto &q : processes) if (Process *p = q.exchange(nullptr)) { p->ended = true; all.push_back(p); }
    views.clear();
    { std::lock_guard b(buffersLock); buffers.clear(); }
    if (all.empty()) return true;
    dispatch_semaphore_t gone = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_main_queue(), ^{
        for (Process *p : all) {
            p->web.navigationDelegate = nil;
            [p->web removeFromSuperview];
            p->web = nil;
            p->page = nil;
            for (uint32_t n = 0; n < kMostThreads; n++) closeChannel(p, n);
            munmap(p->window + kScratch, size_t(kMostThreads) * kScratchSize); // Session.m does not know it as the program's
            delete p->runtime;
            delete p;
        }
        dispatch_semaphore_signal(gone);
    });
    if (dispatch_semaphore_wait(gone, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) {
        say(@"the pages did not go away");
        return false;
    }
    say(@"%zu pages closed", all.size());
    return true;
}
// iOS starts to end programs when about a seventh of the device's memory is left.
static int64_t spare() {
    vm_statistics64_data_t s;
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    static const uint64_t keep = NSProcessInfo.processInfo.physicalMemory / 5;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&s, &n)) return int64_t(keep);
    const uint64_t left = (uint64_t(s.free_count) + s.external_page_count + s.purgeable_count) * vm_kernel_page_size;
    return int64_t(left) - int64_t(keep);
}
// For the signal that SuspendThread sends, on the thread itself. True: the thread stops later, see WebCpu.inc.
static pthread_key_t pausing;
extern "C" int (*fexwasm_pause)(void);
static int askPause() {
    auto *w = (Pause *)pthread_getspecific(pausing);
    if (!w || !w->inside) return 0;
    if (!w->asked) w->asked = 1;
    return 1;
}
static NTSTATUS pause(void *) {
    pthread_kill(pthread_self(), SIGUSR1);
    return 0;
}
static NTSTATUS init(void *args) {
    auto *a = (WebCpuInit *)args;
    static int port = serve();
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        pthread_key_create(&pausing, nullptr);
        fexwasm_pause = askPause;
        static dispatch_source_t timer;
        timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC, 0);
        dispatch_source_set_event_handler(timer, ^{
            const char *on = getenv("FEXWASM_TRACE"); // set for one game, while the app goes on
            if (on && *on == '1') { std::lock_guard g(reporting); report(); reportSamples(); }
        });
        dispatch_resume(timer);
    });
    if (!port) return 0xC0000001;
    auto *p = new Process{};
    p->window = (uint8_t *)a->window;
    p->unixCall = a->unixCall;
    p->runtime = new Runtime(p->window, {
        [](bool take) { fexwasm_lock(take); },
        [](uint32_t unit, bool watch) {
            uint8_t *page = current->window + (uint64_t(unit) << kUnitBits);
            if (!watch) { if (!open(page)) fexwasm_protect(page, false); }
            else if (!everyPlace(page, [](uint8_t *place) { fexwasm_protect(place, true); })) fexwasm_protect(page, true);
        },
        [](uint32_t unit) {
            static std::atomic<int> told{0};
            if (told++ < 40) say(@"process %d: dropped a write to missing memory near %08x", current->number, unit << kUnitBits);
            return false;
        },
        [](uint32_t unit) { open(current->window + (uint64_t(unit) << kUnitBits)); },
        [](uint32_t unit) { return Unit(fexwasm_kind(current->window + (uint64_t(unit) << kUnitBits))); },
        openChannel, wake, relax,
        [](uint32_t unit, uint8_t *old) -> uint8_t * {
            if (old) { vm_deallocate(mach_task_self(), vm_address_t(old), kUnit); return nullptr; }
            uint8_t *page = current->window + (uint64_t(unit) << kUnitBits);
            const auto v = views.upper_bound(page + kUnit - 1); // all addresses of those have to agree
            if (v != views.begin() && std::prev(v)->first + std::prev(v)->second.size > page) return nullptr;
            if (!(fexwasm_prot(page) & PROT_WRITE)) return nullptr;
            vm_address_t to = 0;
            vm_prot_t now, most;
            if (vm_remap(mach_task_self(), &to, kUnit, 0, VM_FLAGS_ANYWHERE, mach_task_self(), vm_address_t(page), false, &now, &most, VM_INHERIT_NONE)) return nullptr;
            if (vm_protect(mach_task_self(), to, kUnit, false, VM_PROT_READ | VM_PROT_WRITE)) { vm_deallocate(mach_task_self(), to, kUnit); return nullptr; }
            return (uint8_t *)to;
        }});
    p->runtime->spare = spare;
    current = p;
    int slot = 0;
    for (Process *none = nullptr; slot < 32 && !processes[slot].compare_exchange_strong(none, p); none = nullptr) slot++;
    if (slot == 32) return 0xC0000001;
    p->number = slot;
    static std::atomic<bool> samples{false};
    if (const char *on = getenv("FEXWASM_TRACE"); on && *on == '1' && !samples.exchange(true))
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ sampler(); samples = false; }); // not a thread of the session, which waits for its own
    dispatch_async(dispatch_get_main_queue(), ^{
        FexWasmPage *page = [FexWasmPage new];
        page.process = p;
        p->page = page;
        p->web = [[WKWebView alloc] initWithFrame:CGRectMake(0, 0, 8, 8) configuration:[WKWebViewConfiguration new]];
        p->web.navigationDelegate = page;
        p->web.alpha = 0.02;  // iOS slows down pages that nobody can see
        p->web.userInteractionEnabled = NO;
        UIWindow *window = nil;
        for (UIWindowScene *s in UIApplication.sharedApplication.connectedScenes)
            if ([s isKindOfClass:UIWindowScene.class]) for (UIWindow *w in s.windows) if (!window || w.isKeyWindow) window = w;
        [window addSubview:p->web];
        [p->web loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%d/?p=%d", port, slot]]]];
    });
    const double from = now();
    while (!p->map && !p->dead && now() - from < 20000) usleep(500);
    if (!p->map) { say(@"process %d: the page did not start", slot); return 0xC0000001; }
    fexwasm_lock(1);
    fexwasm_fault = onFault;
    fexwasm_access = onAccess;
    onAccess(p->window, 1ull << 32); // all that is there already
    if (p->runtime->memory().beyond) say(@"process %d: memory in use above 0xF0000000", slot);
    fexwasm_lock(0);
    say(@"process %d: window %p, page ready after %.0f ms", slot, p->window, now() - from);
    a->storeMap = p->map;
    a->process = (uint64_t)p;
    return 0;
}
// Runs what waited (web/later.mjs). A part of a buffer that the guest wrote has the number ~0: it goes there as in a map that waits for nothing.
static void writeBuffer(const uint8_t *args) {
    struct { uint32_t target, offset, length, access; } w;
    memcpy(&w, args, sizeof w);
    uint64_t slots;
    asm("mrs %0, tpidrro_el0" : "=r"(slots));
    void *teb = *(void **)((slots & ~7ull) + ios_teb_tls_slot_offset);
    struct { void *teb; uint32_t target; int64_t offset, length; uint32_t access; void *at; } map = {teb, w.target, w.offset, w.length, (w.access & ~0x10u) | 4, nullptr}; // INVALIDATE_RANGE
    opengl32_unix_call_funcs[kMapBufferRange](&map);
    if (!map.at) { static int told; if (told++ < 5) say(@"a buffer of target %x did not map for %u bytes at %x, access %x", w.target, w.length, w.offset, w.access); return; }
    memcpy(map.at, args + 24, w.length);
    struct { void *teb; uint32_t target; uint8_t done; } unmap = {teb, w.target, 0};
    opengl32_unix_call_funcs[kUnmapBuffer](&unmap);
}
static thread_local uint8_t *scratch;
static void runCalls(Link &link) {
    uint32_t size;
    const uint8_t *from = link.calls(size);
    if (size > kScratchSize) return;
    memcpy(scratch, from, size);
    for (uint32_t at = 0, head[2]; at < size; at += 8 + head[1]) {
        memcpy(head, scratch + at, 8);
        if (head[0] == ~0u) writeBuffer(scratch + at + 8);
        else opengl32_unix_call_wow64_funcs[head[0]](scratch + at + 8);
    }
}
static NTSTATUS openThread(void *args) {
    auto *a = (WebCpuOpen *)args;
    auto *p = current = (Process *)a->process;
    uint32_t n = 0;
    {
        std::lock_guard g(p->lock);
        while (n < kMostThreads && p->taken[n]) n++;
        if (n == kMostThreads) { say(@"process %d: too many threads", p->number); return 0xC0000001; }
        p->taken[n] = true;
    }
    auto *l = new Link(*p->runtime, n);
    if (!p->channels[n]) { say(@"process %d: no channel for thread %u", p->number, n); return 0xC0000001; }
    scratch = p->window + kScratch + n * kScratchSize;
    if (mmap(scratch, kScratchSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED) return 0xC0000017;
    l->onCalls = runCalls;
    p->pauses[n] = (Pause *)a->pause;
    pthread_setspecific(pausing, (void *)a->pause);
    a->link = (uint64_t)l;
    a->index = n;
    return 0;
}
// With FEXWASM_TRACE=1: where threads are while they run a native function, every 4 ms. native_profile.py adds the names.
static std::mutex sampling;
static std::map<std::vector<uint64_t>, uint32_t> samples; // process and thread, call, then the addresses from the innermost
static uint32_t walk(mach_port_t thread, uint64_t (&at)[14]) { // where it is and was called from, without a lock: it may have any of them
    uint32_t many = 0;
    if (thread_suspend(thread)) return 0;
    arm_thread_state64_t s;
    mach_msg_type_number_t size = ARM_THREAD_STATE64_COUNT;
    if (!thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&s, &size)) {
        at[many++] = arm_thread_state64_get_pc(s);
        uint64_t frame[2] = {arm_thread_state64_get_fp(s), 0};
        vm_size_t got;
        while (many < 14 && frame[0] && !vm_read_overwrite(mach_task_self(), frame[0], 16, (vm_address_t)frame, &got) && frame[1]) at[many++] = frame[1] & 0xfffffffffull;
    }
    thread_resume(thread);
    return many;
}
static NSString *places(const uint64_t *at, size_t many) {
    NSMutableString *line = [NSMutableString new];
    for (size_t f = 0; f < many; f++) {
        Dl_info d{};
        dladdr((void *)at[f], &d);
        const char *image = d.dli_fname ? strrchr(d.dli_fname, '/') : nullptr;
        if (image && !strcmp(image, "/libwindows.dylib")) [line appendFormat:@" +%llx", at[f] - (uint64_t)d.dli_fbase];
        else [line appendFormat:@" %s", d.dli_sname ?: image ? image + 1 : "?"];
    }
    return line;
}
static void everyThread() { // of the app, when some wait for long
    thread_act_array_t all;
    mach_msg_type_number_t count;
    if (task_threads(mach_task_self(), &all, &count)) return;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t at[14];
        char name[64]{};
        if (all[i] != mach_thread_self())
            if (const uint32_t many = walk(all[i], at)) {
                if (pthread_t t = pthread_from_mach_thread_np(all[i])) pthread_getname_np(t, name, sizeof name);
                say(@"all threads: %u %s:%@", all[i], name, places(at, many));
            }
        mach_port_deallocate(mach_task_self(), all[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)all, count * sizeof *all);
}
static void sampler() {
    const auto running = [] { for (auto &q : processes) if (Process *p = q; p && !p->ended) return true; return false; };
    while (running()) {
        usleep(4000);
        for (auto &q : processes) for (uint32_t n = 0; n < kMostThreads; n++) {
            Process *p = q.load();
            if (!p || p->ended) break;
            auto &x = p->seen[n];
            const double since = x.since;
            const uint32_t call = since && x.port && now() - since > 1000 ? ~0u : x.native.load(); // ~0: it waits for the web or for a lock
            if (!call) continue;
            uint64_t at[14];
            const uint32_t many = walk(x.port, at);
            if (!many) continue;
            std::vector<uint64_t> key{uint64_t(p->number) << 32 | n, call};
            key.insert(key.end(), at, at + many);
            std::lock_guard g(sampling);
            samples[key]++;
        }
    }
}
static void reportSamples() {
    std::map<std::vector<uint64_t>, uint32_t> all;
    { std::lock_guard g(sampling); all.swap(samples); }
    std::vector<std::pair<uint32_t, const std::vector<uint64_t> *>> most;
    for (auto &s : all) most.push_back({s.second, &s.first});
    std::sort(most.begin(), most.end(), [](auto &a, auto &b) { return a.first > b.first; });
    for (size_t i = 0; i < most.size() && i < 60; i++) {
        const auto &k = *most[i].second;
        say(@"native: %u of process %u thread %u call %x:%@", most[i].first, uint32_t(k[0] >> 32), uint32_t(k[0]), uint32_t(k[1]), places(k.data() + 2, k.size() - 2));
    }
}
static uint64_t footprint() { task_vm_info_data_t i; mach_msg_type_number_t n = TASK_VM_INFO_COUNT; task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&i, &n); return i.phys_footprint >> 20; }
static void report() { // with FEXWASM_TRACE=1: what each thread does, every 5 s
    for (auto &q : processes) {
        Process *p = q.load();
        if (!p) continue;
        {
            Sync<Native>::Work w = p->runtime->memory().work, v;
            const uint32_t *const web = p->work;
            memcpy(&v, web, sizeof v);
            const auto each = [](uint32_t now, uint32_t before, uint32_t scans) { return double(now - before) / (scans ?: 1); };
            const auto &a = p->before[0], &b = p->before[1];
            const uint32_t s = w.scans - a.scans, t = v.scans - b.scans;
            say(@"process %d compares: here %u times, %.1f units of which %.1f changed, %.0f bytes sent, %u new; there %u times, %.1f units of which %.1f changed, %.0f bytes sent, %u new", p->number,
                s, each(w.units, a.units, s), each(w.changed, a.changed, s), each(w.bytes, a.bytes, s), w.touched - a.touched, t, each(v.units, b.units, t), each(v.changed, b.changed, t), each(v.bytes, b.bytes, t), v.touched - b.touched);
            p->before[0] = w;
            p->before[1] = v;
            uint32_t there = 0, compared = 0, gpu = 0, used = 0, twins = 0;
            for (uint32_t u = 0; u < kGuestUnits; u++) used += p->runtime->memory().sent[u], twins += !!p->runtime->memory().seconds[u];
            say(@"process %d: %u MB used in the web, %u MB mapped twice, %zu MB of twins, footprint %llu MB", p->number, used >> 6, twins >> 6, p->runtime->memory().slabs.size(), footprint());
            for (uint32_t u = 0; u < kGuestUnits; u++) there += p->runtime->memory().state[u] == Native::Known, compared += !!p->runtime->memory().slotOf[u], gpu += !!p->runtime->memory().shared[u];
            std::lock_guard g(p->lock);
            say(@"process %d: %llu units installed, %zu different, %llu blocks, %zu different, %.1f MB of code, %u MB of memory in the web, %u units compared, %u of the GPU, %llu MB of %llu for modules, made room %u times, %lld MB to spare", p->number, p->code.sent,
                p->code.units.size(), p->code.blocksSent, p->code.blocks.size(), p->code.bytes / 1e6, there >> (20 - kUnitBits), compared, gpu, p->runtime->compiled.load() >> 20, p->runtime->room() >> 20, p->runtime->shrunk.load(), spare() >> 20);
        }
        say(@"process %d: batches %u, applied %u", p->number, p->runtime->memory().issued, p->runtime->memory().applied);
        for (uint32_t n = 0; n < kMostThreads; n++) {
            auto &x = p->seen[n];
            const double since = x.since;
            if (Link *l = since && now() - since > 1000 ? x.link.load() : nullptr) {
                static double told;
                if (now() - told > 60000) { told = now(); everyThread(); }
                const auto w = l->where();
                say(@"process %d thread %u waits: asked %u kind %u batch %u after %u, answered %u kind %u batch %u after %u", p->number, n, w.asked, w.kind, w.ticket, w.after, w.answered, w.answer, w.itsTicket, w.itsAfter);
            }
            const uint32_t times = x.times.exchange(0);
            if (!p->taken[n] || !x.at) continue;
            NSMutableString *stack = [NSMutableString new]; // where it called Windows from, when it is there now
            for (uint32_t i = 0, a = x.stack & ~3u; !since && a && i < 700; i++, a += 4) {
                if (!(fexwasm_prot(p->window + a) & PROT_READ)) break;
                const uint32_t v = *(uint32_t *)(p->window + a);
                if (i < 8 || (v > 0x10000 && fexwasm_prot(p->window + v) & PROT_EXEC)) [stack appendFormat:@" %x", v];
                if (i == 2 && x.call == 0xff && fexwasm_prot(p->window + v) & PROT_READ) [stack appendFormat:@" [%08x %08x]", *(uint32_t *)(p->window + (v & ~3u)), *(uint32_t *)(p->window + (v & ~3u) + 4)];
            }
            std::vector<std::pair<uint32_t, std::pair<uint32_t, double>>> calls;
            {
                std::lock_guard g(x.lock);
                calls.assign(x.calls.begin(), x.calls.end());
                x.calls.clear();
            }
            std::sort(calls.begin(), calls.end(), [](auto &a, auto &b) { return a.second.second > b.second.second; });
            NSMutableString *most = [NSMutableString new];
            for (size_t i = 0; i < calls.size() && i < 14; i++) [most appendFormat:@" %x:%u=%.0f", calls[i].first, calls[i].second.first, calls[i].second.second];
            if (calls.size()) say(@"process %d thread %u calls (number:times=ms):%@", p->number, n, most);
            NSMutableString *why = [NSMutableString new];
            for (int r = 0; r < 8; r++) if (uint32_t c = x.reasons[r].exchange(0)) [why appendFormat:@" %d:%u", r, c];
            say(@"process %d thread %u: %u runs, %u units installed, %.0f ms in the web (changes here %.0f, answer %.0f with %.0f in guest code and %.0f for changes there, applying %.0f), reasons%@, at %08x%@", p->number, n, times, x.units.exchange(0), x.spent.exchange(0), x.parts[0].exchange(0), x.parts[1].exchange(0), x.parts[2].exchange(0), x.parts[3].exchange(0), x.parts[4].exchange(0), why, x.at.load(),
                since && now() - since > 100 ? [NSString stringWithFormat:@", away for %.0f ms", now() - since] : [NSString stringWithFormat:@", call %x, stack%@", x.call.load(), stack]);
        }
    }
}
static NTSTATUS run(void *args) {
    auto *a = (WebCpuRun *)args;
    current = (Process *)a->process;
    auto &x = current->seen[a->index];
    const double from = now();
    const uint8_t *state = (const uint8_t *)a->state; // FEX's CPUState: rip is at a->rip, the registers follow it
    const auto word = [&](uint32_t at) { uint32_t v; memcpy(&v, state + a->rip + at, 4); return v; };
    x.at = word(0);
    x.link = (Link *)a->link;
    x.since = from;
    static const bool traced = [] { const char *on = getenv("FEXWASM_TRACE"); return on && *on == '1'; }();
    x.native = 0;
    if (traced && x.left) { // the time since the last run went to the call that ended it
        std::lock_guard g(x.lock);
        auto &c = x.calls[x.call];
        c.first++;
        c.second += from - x.left;
    }
    a->step = ((Link *)a->link)->run((uint8_t *)a->state, a->size, a->rip);
    x.since = 0;
    x.link = nullptr;
    x.at = word(0);
    x.call = word(8);
    x.stack = word(8 + 4 * 8);
    if (x.at == current->unixCall && fexwasm_prot(current->window + x.stack + 15) & PROT_READ) x.call = 0x1000000 | *(uint32_t *)(current->window + x.stack + 12); // a native library's function: its number
    x.spent = x.spent + (now() - from);
    for (int i = 0; i < 5; i++) x.parts[i] = x.parts[i] + ((Link *)a->link)->spent[i] / 1000;
    memcpy(current->work, ((Link *)a->link)->work, sizeof current->work);
    x.times++;
    x.reasons[a->step.kind & 7]++;
    current->answered[a->index] = x.left = now();
    if (traced) {
        if (!x.port) x.port = pthread_mach_thread_np(pthread_self());
        x.native = x.call.load(); // also those of Windows itself, to see where one waits
    }
    return 0;
}
static NTSTATUS answer(void *args) {
    auto *a = (WebCpuRun *)args;
    current = (Process *)a->process;
    a->step = ((Link *)a->link)->answer(a->values, (uint8_t *)a->state, a->size);
    current->answered[a->index] = now();
    return 0;
}
static NTSTATUS install(void *args) {
    auto *a = (WebCpuInstall *)args;
    current = (Process *)a->process;
    current->seen[a->index].units++;
    if (const char *on = getenv("FEXWASM_TRACE"); on && *on == '1') {
        std::lock_guard g(current->lock);
        auto &c = current->code;
        c.sent++;
        c.units.insert(a->unit);
        c.blocksSent += a->count;
        c.blocks.insert((const uint64_t *)a->entries, (const uint64_t *)a->entries + a->count);
        c.bytes += a->size;
    }
    return ((Link *)a->link)->install(a->unit, (const uint64_t *)a->entries, a->count, (const uint8_t *)a->wasm, a->size) ? 0 : 0xC0000001;
}
static NTSTATUS forget(void *args) {
    auto *a = (WebCpuForget *)args;
    current = (Process *)a->process;
    ((Link *)a->link)->forget((const uint32_t *)a->units, a->count);
    return 0;
}
static NTSTATUS closeThread(void *args) {
    auto *a = (WebCpuOpen *)args;
    auto *p = current = (Process *)a->process;
    pthread_setspecific(pausing, nullptr);
    p->pauses[a->index] = nullptr;
    ((Link *)a->link)->quit();
    delete (Link *)a->link;
    closeChannel(p, a->index);
    mmap(scratch, kScratchSize, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0);
    std::lock_guard g(p->lock);
    p->taken[a->index] = false;
    return 0;
}
// For the trace: the guest's memory at its first exception, as address, size and bytes behind the nine registers.
static NTSTATUS dump(void *args) {
    auto *a = (WebCpuDump *)args;
    static std::atomic<bool> done;
    if (done.exchange(true)) return 0;
    const uint8_t *window = ((Process *)a->process)->window;
    FILE *f = fopen([NSHomeDirectory() stringByAppendingPathComponent:@"Documents/guest.bin"].UTF8String, "wb");
    if (!f) return 0;
    fwrite(a->registers, 1, sizeof a->registers, f);
    const auto readable = [&](uint64_t at) { return at < 0xf0000000 && fexwasm_prot(window + at) & PROT_READ; };
    for (uint64_t from = 0, to; from < 0xf0000000; from = to) {
        for (to = from; to - from < 1 << 20 && readable(to);) to += 4096;
        if (to == from) { to += 4096; continue; }
        const uint32_t head[] = {uint32_t(from), uint32_t(to - from)};
        fwrite(head, 1, sizeof head, f);
        fwrite(window + from, 1, to - from, f);
    }
    fclose(f);
    say(@"guest memory is in Documents/guest.bin");
    return 0;
}
static NTSTATUS (*const calls[])(void *) = {init, openThread, run, answer, install, forget, closeThread, pause, dump};

// Tells the CPU module where the functions are. It uses them for a program that has FEXWASM=1. The files are in the folder web beside the library.
__attribute__((constructor)) static void enable() {
    Dl_info me;
    if (!dladdr((const void *)calls, &me)) return;
    setenv("FEXWASM_CALLS", [NSString stringWithFormat:@"%llx", (unsigned long long)(uintptr_t)calls].UTF8String, 1);
    setenv("FEXWASM_FILES", [[@(me.dli_fname) stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"web"].UTF8String, 1);
    if (!access([@(getenv("FEXWASM_FILES")) stringByAppendingPathComponent:@"trace"].fileSystemRepresentation, F_OK)) setenv("FEXWASM_TRACE", "1", 0); // for all games, without launch options
}
