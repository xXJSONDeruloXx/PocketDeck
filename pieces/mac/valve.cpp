// Loads Valve's Mac libraries as data and runs them from pieces, on a Mac. A callback that Apple's code makes into them ends in a fault here
// (their memory is never executable) unless it came by a signed way in (ways.h). VALVE_LOOSE=1 lets it in all the same and lists who called.
#include "pieces.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <map>
#include <mutex>
#include <objc/runtime.h>
#include <pthread.h>
#include <set>
#include <signal.h>
#include <sys/resource.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

extern "C" {
void valve_enter();
void valve_back();

uint64_t valve_call5(uint64_t at, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) __asm("_valve_call");
void valve_variable();
int valve_setjmp(void *);
void valve_longjmp(void *, int);
uint64_t valve_thread();
uint64_t valve_variables(uint64_t key);
}

#include "ways.h"

uint64_t valve_call5(uint64_t at, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { return reinterpret_cast<uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t)>(way(at))(a, b, c, d, e); }
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

struct Image {
    std::string name, path, as; // as: what the app calls it
    int group = 0;           // the one whose libraries it uses: a game has a Steam library of its own
    uint64_t first = 0, entry = 0; // the address it is made for; where a program begins
    uint8_t *file, *base;
    size_t size = 0;
    const uint8_t *exports = nullptr, *fixups = nullptr;
    std::vector<std::string> libraries;
    struct Section { std::string segment, name; uint64_t at, size; uint32_t flags; };
    std::vector<Section> sections;
    std::vector<uint64_t> segments;
    pthread_key_t key = 0;
    uint64_t variables = 0, variablesSize = 0;
};
static std::vector<Image *> images;
static std::set<std::string> absent;

static uint64_t number(const uint8_t *&p) { uint64_t v = 0; int s = 0; do v |= uint64_t(*p & 127) << s, s += 7; while (*p++ & 128); return v; }
static const char *leaf(const char *s) { const char *l = strrchr(s, '/'); return l ? l + 1 : s; }
static Image *imageNamed(const char *path, int group = 0) {
    for (auto *i : images) if (i->group == group && (i->name == leaf(path) || i->as == leaf(path))) return i;
    for (auto *i : images) if (!i->group && i->name == leaf(path)) return i;
    return nullptr;
}
static Image *imageAt(uint64_t at) {
    for (auto *i : images) if (at - uint64_t(i->base) < i->size) return i;
    return nullptr;
}
static uint64_t exported(const Image *image, const char *name, bool *weak = nullptr) {
    const uint8_t *trie = image->exports, *p = trie;
    if (!p) return 0;
    for (;;) {
        uint64_t here = number(p);
        if (!*name) {
            if (!here) return 0;
            const uint64_t flags = number(p);
            if (flags & 8) { // from another library, maybe by another name
                const uint64_t ordinal = number(p);
                const char *from = image->libraries[ordinal - 1].c_str(), *as = *p ? reinterpret_cast<const char *>(p) : nullptr;
                if (Image *i = imageNamed(from); i && as) return exported(i, as);
                return as ? uint64_t(dlsym(RTLD_DEFAULT, as + 1)) : 0;
            }
            if (weak) *weak = flags & 4;
            const uint64_t v = number(p);
            return (flags & 3) == 2 ? v : uint64_t(image->base) + v;
        }
        p += here;
        const uint8_t *next = nullptr;
        for (int kids = *p++; kids--;) {
            const size_t n = strlen(reinterpret_cast<const char *>(p));
            const bool is = !strncmp(reinterpret_cast<const char *>(p), name, n);
            p += n + 1;
            const uint64_t to = number(p);
            if (is) { next = trie + to; name += n; break; }
        }
        if (!next) return 0;
        p = next;
    }
}
static bool codeAt(uint64_t at) {
    if (!pieces::contains(at) || at & 3) return false;
    if (Image *i = imageAt(at)) for (auto &s : i->sections) if (s.flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS) && at - uint64_t(i->base) - s.at < s.size) return true;
    return false;
}
static uint64_t anywhere(const char *name, int group = 0) {
    if (group) for (auto *i : images) if (i->group == group) if (const uint64_t at = exported(i, name)) return at;
    for (auto *i : images) if (const uint64_t at = exported(i, name)) return at;
    return uint64_t(dlsym(RTLD_DEFAULT, name + 1));
}

// What the program asks the system's loader for
#ifdef PIECES_APP
static void *OPEN(const char *path, int mode) { static const auto real = reinterpret_cast<void *(*)(const char *, int)>(dlsym(RTLD_DEFAULT, "Zlopen")); return real(path, mode); } // MacIpc.m
#else
#define OPEN dlopen
#endif
static void *ownOpen(const char *path, int mode) {
    if (Image *i = path ? imageNamed(path) : nullptr) return i;
    void *h = OPEN(path, mode);
    fprintf(stderr, "dlopen %s: %s\n", path ?: "itself", h ? "ok" : "no");
    return h;
}
static void *ownSym(void *h, const char *name) {
    if (h == RTLD_DEFAULT || h == RTLD_NEXT || h == RTLD_SELF || h == RTLD_MAIN_ONLY) return reinterpret_cast<void *>(gate((std::string("_") + name).c_str(), anywhere((std::string("_") + name).c_str())));
    for (auto *i : images) if (h == i) return reinterpret_cast<void *>(exported(i, (std::string("_") + name).c_str()));
    return reinterpret_cast<void *>(gate((std::string("_") + name).c_str(), uint64_t(dlsym(h, name))));
}
static int ownClose(void *h) { for (auto *i : images) if (h == i) return 0; return dlclose(h); }
static int ownAddr(const void *at, Dl_info *info) {
    if (Image *i = imageAt(uint64_t(at))) { *info = {i->path.c_str(), i->base, nullptr, nullptr}; return 1; }
    return dladdr(at, info);
}
static const std::map<std::string, void *> own = {{"_dlopen", (void *)ownOpen}, {"_dlsym", (void *)ownSym}, {"_dlclose", (void *)ownClose}, {"_dladdr", (void *)ownAddr},
                                                  {"__tlv_bootstrap", (void *)valve_variable}, {"_setjmp", (void *)valve_setjmp}, {"__setjmp", (void *)valve_setjmp},
                                                  {"_longjmp", (void *)valve_longjmp}, {"__longjmp", (void *)valve_longjmp}};

uint64_t valve_thread() { // a thread's first entry
    static const size_t size = 1 << 16;
    auto *at = static_cast<uint8_t *>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0));
    reinterpret_cast<uint64_t *>(at)[2] = 1; // never matches, never goes
    pthread_setspecific(502, at + 32);
    return uint64_t(at + 32);
}
uint64_t valve_variables(uint64_t key) {
    for (auto *i : images) if (i->key == key) {
        void *v = nullptr;
        posix_memalign(&v, 64, i->variablesSize);
        memset(v, 0, i->variablesSize);
        for (auto &s : i->sections) if ((s.flags & 255) == S_THREAD_LOCAL_REGULAR) memcpy(static_cast<char *>(v) + (s.at - i->variables), i->base + s.at, s.size);
        pthread_setspecific(i->key, v);
        return uint64_t(v);
    }
    abort();
}

static Image *map(const char *path, const char *as = "", int group = 0) {
    const int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) { fprintf(stderr, "no %s\n", path); exit(1); }
    auto *const whole = static_cast<uint8_t *>(mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0)), *f = whole;
    if (const auto *fat = reinterpret_cast<fat_header *>(f); fat->magic == FAT_CIGAM) {
        const auto *a = reinterpret_cast<const fat_arch *>(fat + 1);
        for (uint32_t i = 0; i < OSSwapInt32(fat->nfat_arch); i++) if (OSSwapInt32(a[i].cputype) == CPU_TYPE_ARM64) { f += OSSwapInt32(a[i].offset); break; }
    }
    auto *image = new Image;
    image->name = leaf(path);
    image->as = as;
    image->group = group;
    image->path = path;
    if (const char *folder = getenv("STEAM_BASE_FOLDER")) image->path = std::string(folder) + "/" + image->name; // it finds its folder through its libraries
    image->file = f;
    const auto *h = reinterpret_cast<mach_header_64 *>(f);
    const auto each = [&](auto what) { const uint8_t *c = reinterpret_cast<const uint8_t *>(h + 1); for (uint32_t i = 0; i < h->ncmds; i++, c += reinterpret_cast<const load_command *>(c)->cmdsize) what(reinterpret_cast<const load_command *>(c)); };
    each([&](const load_command *c) {
        if (c->cmd != LC_SEGMENT_64) return;
        const auto *s = reinterpret_cast<const segment_command_64 *>(c);
        if (!strcmp(s->segname, "__TEXT")) image->first = s->vmaddr;
        if (strcmp(s->segname, "__LINKEDIT") && s->maxprot) image->size = std::max<size_t>(image->size, s->vmaddr + s->vmsize - image->first);
    });
    image->base = static_cast<uint8_t *>(pieces::allocate(image->size));
    if (!image->base) { fprintf(stderr, "no room for %s\n", path); exit(1); }
    each([&](const load_command *c) {
        const uint8_t *at = reinterpret_cast<const uint8_t *>(c);
        switch (c->cmd) {
        case LC_SEGMENT_64: {
            const auto *s = reinterpret_cast<const segment_command_64 *>(c);
            const uint64_t to = s->vmaddr - image->first;
            image->segments.push_back(to);
            if (!strcmp(s->segname, "__LINKEDIT") || !s->maxprot) break;
            // The file itself, so that the system can take back what is not written.
            const uint64_t from = f + s->fileoff - whole, pages = s->filesize & ~uint64_t(vm_page_size - 1);
            const bool mapped = pages && !((from | to) & (vm_page_size - 1)) &&
                mmap(image->base + to, pages, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, off_t(from)) != MAP_FAILED;
            const uint64_t done = mapped ? pages : 0;
            memcpy(image->base + to + done, f + s->fileoff + done, s->filesize - done);
            const auto *k = reinterpret_cast<const section_64 *>(s + 1);
            for (uint32_t i = 0; i < s->nsects; i++) image->sections.push_back({std::string(k[i].segname, strnlen(k[i].segname, 16)), std::string(k[i].sectname, strnlen(k[i].sectname, 16)), k[i].addr - image->first, k[i].size, k[i].flags});
            break; }
        case LC_LOAD_DYLIB: case LC_LOAD_WEAK_DYLIB: case LC_REEXPORT_DYLIB: case LC_LOAD_UPWARD_DYLIB:
            image->libraries.push_back(reinterpret_cast<const char *>(at + reinterpret_cast<const dylib_command *>(c)->dylib.name.offset));
            break;
        case LC_MAIN: image->entry = reinterpret_cast<const entry_point_command *>(c)->entryoff; break;
        case LC_DYLD_EXPORTS_TRIE: if (reinterpret_cast<const linkedit_data_command *>(c)->datasize) image->exports = f + reinterpret_cast<const linkedit_data_command *>(c)->dataoff; break;
        case LC_DYLD_CHAINED_FIXUPS: image->fixups = f + reinterpret_cast<const linkedit_data_command *>(c)->dataoff; break;
        }
    });
    close(fd);
    images.push_back(image);
    return image;
}

#ifdef PIECES_APP
extern "C" bool valve_renamed(const char *file, const char *name, char *renamed); // ValveLoad.m: which system functions the app answers itself
#endif
static uint64_t import(Image *image, const char *name, int ordinal, bool weak) {
    if (const auto it = own.find(name); it != own.end()) return uint64_t(it->second);
    uint64_t at = 0;
#ifdef PIECES_APP
    if (char other[256]; valve_renamed(image->name.c_str(), name, other)) {
        if (!(at = uint64_t(dlsym(RTLD_DEFAULT, other + 1)))) fprintf(stderr, "%s: the app has no %s\n", image->name.c_str(), other);
        return gate(name, at);
    }
    if (!strncmp(name, "_OBJC_CLASS_$_", 14) || !strncmp(name, "_OBJC_METACLASS_$_", 18)) { // iOS has hidden classes named like some of the app's stand-ins, see MacDraw.m
        static const auto standIn = reinterpret_cast<void *(*)(const char *)>(dlsym(RTLD_DEFAULT, "shim_class"));
        if (void *it = standIn ? standIn(name + 1) : nullptr) return uint64_t(it);
    }
#endif
    if (ordinal > 0 && ordinal <= int(image->libraries.size())) {
        std::string path = image->libraries[ordinal - 1];
        if (const size_t v = path.find(".framework/Versions/"); v != std::string::npos) path = path.substr(0, v + 11) + leaf(path.c_str()); // as an iPhone has them
        const char *from = path.c_str();
        if (Image *i = imageNamed(from, image->group)) at = exported(i, name);
        else {
            static std::map<std::string, void *> opened;
            auto [it, fresh] = opened.try_emplace(from, nullptr);
            if (fresh) it->second = dlopen(from, RTLD_LAZY);
            if (fresh && !it->second) fprintf(stderr, "%s: no library %s\n", image->name.c_str(), from);
            if (it->second) at = uint64_t(dlsym(it->second, name + 1));
        }
    }
    if (!at) at = anywhere(name, image->group);
    at = gate(name, at);
    if (!at && !weak && absent.insert(name).second) fprintf(stderr, "%s: nothing has %s\n", image->name.c_str(), name);
#ifdef PIECES_APP
    if (!at && !weak) at = uint64_t(dlsym(RTLD_DEFAULT, "Zabsorb"));
#endif
    return at;
}
static void bind(Image *image) {
    struct Header { uint32_t version, starts, imports, symbols, count, format, packed; };
    const uint8_t *f = image->fixups;
    if (!f) { fprintf(stderr, "%s: no fixups of the kind known here\n", image->name.c_str()); return; }
    const auto *h = reinterpret_cast<const Header *>(f);
    if (h->format != 1) { fprintf(stderr, "%s: import format %u\n", image->name.c_str(), h->format); exit(1); }
    std::vector<uint64_t> to(h->count);
    for (uint32_t i = 0; i < h->count; i++) {
        const uint32_t w = reinterpret_cast<const uint32_t *>(f + h->imports)[i];
        to[i] = import(image, reinterpret_cast<const char *>(f + h->symbols + (w >> 9)), int8_t(w & 255) < -3 ? int(w & 255) : int(int8_t(w & 255)), w >> 8 & 1);
    }
    const auto *starts = reinterpret_cast<const uint32_t *>(f + h->starts);
    for (uint32_t s = 0; s < starts[0]; s++) {
        if (!starts[1 + s]) continue;
        const uint8_t *seg = f + h->starts + starts[1 + s];
        uint16_t pageSize, format, pages;
        uint64_t offset;
        memcpy(&pageSize, seg + 4, 2), memcpy(&format, seg + 6, 2), memcpy(&offset, seg + 8, 8), memcpy(&pages, seg + 20, 2);
        if (format != 2 && format != 6) { fprintf(stderr, "%s: pointer format %u\n", image->name.c_str(), format); exit(1); }
        for (unsigned p = 0; p < pages; p++) {
            uint16_t first;
            memcpy(&first, seg + 22 + 2 * p, 2);
            if (first == 0xffff) continue;
            for (uint8_t *at = image->base + offset + size_t(p) * pageSize + first;;) {
                uint64_t v;
                memcpy(&v, at, 8);
                const uint64_t next = v >> 51 & 4095;
                const uint64_t now = v >> 63 ? to[v & 0xffffff] + (v >> 24 & 255) : uint64_t(image->base) + (v & 0xfffffffff) - (format == 2 ? image->first : 0) + ((v >> 36 & 255) << 56);
                memcpy(at, &now, 8);
                if (!next) break;
                at += next * 4;
            }
        }
    }
}
static void prepare(Image *image) {
    uint64_t low = ~0ull, high = 0;
    for (auto &s : image->sections) {
        const unsigned kind = s.flags & 255;
        if (kind == S_THREAD_LOCAL_REGULAR || kind == S_THREAD_LOCAL_ZEROFILL) low = std::min(low, s.at), high = std::max(high, s.at + s.size);
        if (s.name == "__objc_selrefs") for (uint64_t i = 0; i < s.size; i += 8) { auto *p = reinterpret_cast<SEL *>(image->base + s.at + i); *p = sel_registerName(reinterpret_cast<const char *>(*p)); }
        if (s.flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)) pieces::later(image->base + s.at, s.size);
    }
    if (high) {
        image->variables = low, image->variablesSize = high - low;
        pthread_key_create(&image->key, free);
        for (auto &s : image->sections) if ((s.flags & 255) == S_THREAD_LOCAL_VARIABLES) for (uint64_t i = 0; i < s.size; i += 24) *reinterpret_cast<uint64_t *>(image->base + s.at + i + 8) = image->key;
    }
}
static void finish(size_t from) { // when all are bound
    const std::vector<Image *> images(::images.begin() + from, ::images.end());
    uint64_t kinds[3] = {uint64_t(dlsym(RTLD_DEFAULT, "_ZTVN10__cxxabiv117__class_type_infoE")) + 16, uint64_t(dlsym(RTLD_DEFAULT, "_ZTVN10__cxxabiv120__si_class_type_infoE")) + 16,
                         uint64_t(dlsym(RTLD_DEFAULT, "_ZTVN10__cxxabiv121__vmi_class_type_infoE")) + 16};
    std::unordered_map<uint64_t, uint64_t> made;
    for (auto *i : images) for (auto &s : i->sections) {
        if ((s.name == "__const" || s.name == "__data") && s.segment != "__TEXT") virtuals(i->base + s.at, s.size, kinds);
        if (s.name == "__objc_classlist") classes(reinterpret_cast<Class *>(i->base + s.at), s.size / 8, made);
    }
    for (auto *i : images) for (auto &s : i->sections) if (s.name == "__objc_classrefs" || s.name == "__objc_superrefs" || s.name == "__objc_classlist")
        for (uint64_t k = 0; k < s.size; k += 8) if (auto it = made.find(*reinterpret_cast<uint64_t *>(i->base + s.at + k)); it != made.end()) *reinterpret_cast<uint64_t *>(i->base + s.at + k) = it->second;
}
static std::string where(uint64_t at) {
    char text[300];
    Dl_info d;
    if (Image *i = imageAt(at)) snprintf(text, sizeof text, "%s+0x%llx", i->name.c_str(), at - uint64_t(i->base));
    else if (at >= pieces::range()[0] && at < pieces::range()[1]) snprintf(text, sizeof text, "a piece");
    else if (dladdr(reinterpret_cast<void *>(at), &d)) snprintf(text, sizeof text, "%s %s+%lld", leaf(d.dli_fname), d.dli_sname ?: "?", at - uint64_t(d.dli_saddr));
    else snprintf(text, sizeof text, "0x%llx", at);
    return text;
}
static void initialise(Image *image, int argc, char **argv, char **env) {
    const double t = now();
    int n = 0;
    if (watching()) fprintf(stderr, "starting %s\n", image->name.c_str());
    for (auto &s : image->sections) if ((s.flags & 255) == S_INIT_FUNC_OFFSETS)
        for (uint64_t i = 0; i < s.size; i += 4, n++) {
            const uint64_t at = uint64_t(image->base) + *reinterpret_cast<uint32_t *>(image->base + s.at + i);
            if (getenv("VALVE_INIT")) fprintf(stderr, "init %d %s\n", n, where(at).c_str());
            valve_call5(at, uint64_t(argc), uint64_t(argv), uint64_t(env), 0, 0);
        }
    fprintf(stderr, "%s: %d functions at its start, %.1f ms\n", image->name.c_str(), n, (now() - t) * 1000);
}

static std::map<std::string, int> callbacks;
static std::mutex callbacksLock;
static void stack(const uint64_t *x) {
    for (int i = 0; i < 31; i++) fprintf(stderr, "x%d=%llx%c", i, x[i], i % 6 == 5 ? '\n' : ' ');
    fprintf(stderr, "its x17=%p x28=%p\n  from %s\n", pthread_getspecific(500), pthread_getspecific(501), where(x[30]).c_str());
    for (uint64_t fp = x[29], n = 0; fp && !(fp & 7) && n < 40; n++) {
        const auto *p = reinterpret_cast<uint64_t *>(fp);
        fprintf(stderr, "  %s\n", where(p[1]).c_str());
        if (p[0] <= fp) break;
        fp = p[0];
    }
}
static void fault(int number, siginfo_t *info, void *context) {
    auto *m = static_cast<ucontext_t *>(context)->uc_mcontext;
    auto &s = m->__ss;
    if (pieces::contains(s.__pc)) {
        const std::string who = where(s.__lr);
        const uint64_t at = s.__pc;
        s.__x[17 - 0] = at;
        s.__pc = uint64_t(valve_enter);
        if (!getenv("VALVE_LOOSE")) { fprintf(stderr, "NO WAY IN: %s called %s\n", who.c_str(), where(at).c_str()); _exit(4); }
        std::lock_guard g(callbacksLock);
        if (!callbacks[who]++) fprintf(stderr, "callback from %s to %s\n", who.c_str(), where(at).c_str());
        return;
    }
    static std::atomic_flag once;
    if (once.test_and_set()) _exit(3);
    const uint64_t pc = s.__pc;
    uint64_t x[31], sp = s.__sp, code = pc;
    memcpy(x, s.__x, sizeof s.__x);
    x[29] = s.__fp, x[30] = s.__lr;
    uint32_t flags = s.__cpsr;
    const bool in = pieces::toCode({x, &sp, &code, &flags, &m->__ns.__v[0]});
    fprintf(stderr, "signal %d, address %p, at %s%s%s, from %s\n", number, info->si_addr, where(pc).c_str(), in ? " for " : "", in ? where(code).c_str() : "", where(x[30]).c_str());
    if (in) fprintf(stderr, "  word %08x\n", *reinterpret_cast<uint32_t *>(code));
    stack(x);
    _exit(2);
}

int test(int argc, char **argv);
uint64_t valve_symbol(const char *library, const char *name) { Image *i = imageNamed(library); return i ? way(exported(i, name)) : 0; }

static bool ready() {
    for (pthread_key_t k = 0, made[512], n = 0;;) { // ours have places that the pieces know
        if (pthread_key_create(&k, nullptr) || k > 502) { fprintf(stderr, "no place for our thread variables: %lu\n", k); return false; }
        if (k < 500) made[n++] = k;
        if (k == 502) { while (n) pthread_key_delete(made[--n]); break; }
    }
    struct sigaction a = {};
    a.sa_sigaction = fault;
    a.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGBUS, &a, nullptr);
    sigaction(SIGSEGV, &a, nullptr);
    sigaction(SIGILL, &a, nullptr);
    sigaction(SIGTRAP, &a, nullptr);
    pieces::say = [](const char *line) { if (getenv("VALVE_SAY") || strncmp(line, "no piece", 8)) fprintf(stderr, "%s\n", line); };
    pieces::lost = [](uint64_t code, const uint64_t *x) { fprintf(stderr, "went to %s, which is no code\n", where(code).c_str()); stack(x); };
    if (!pieces::start(true)) { fprintf(stderr, "the library is not whole\n"); return false; }
    return true;
}
static void bindAll(size_t from = 0) {
    const std::vector<Image *> images(::images.begin() + from, ::images.end());
    for (auto *i : images) { const double t = now(); bind(i); const double u = now(); prepare(i); fprintf(stderr, "%s at %p: imports %.1f ms, cells %.1f ms\n", i->name.c_str(), i->base, (u - t) * 1000, (now() - u) * 1000); }
    finish(from);
}
#ifdef PIECES_APP
// For the app (ValveLoad.m): its libraries in the order in which they start, then what they export
extern "C" bool valve_pieces_load(const char *const *paths, int count, char **argv, char **env) {
    if (!ready()) return false;
    for (int i = 0; i < count; i++) map(paths[i]);
    bindAll();
    for (auto *i : images) initialise(i, 1, argv, env);
    const auto c = pieces::counts();
    fprintf(stderr, "pieces: %llu words, %llu go the slower way\n", c.code, c.chains);
    return true;
}
// Later: others that find each other before those, with names of the app's
extern "C" bool valve_pieces_more(const char *const *paths, const char *const *as, int count, char **env) {
    static int group;
    const size_t from = images.size();
    group++;
    for (int i = 0; i < count; i++) map(paths[i], as[i], group);
    bindAll(from);
    char *args[] = {const_cast<char *>("steam_osx"), nullptr};
    for (size_t i = from; i < images.size(); i++) initialise(images[i], 1, args, env);
    return true;
}
static Image *called(const char *library) {
    for (auto *i : images) if (i->as == library) return i;
    return imageNamed(library);
}
extern "C" void *valve_pieces_entry(const char *program) { Image *i = called(program); return i && i->entry ? reinterpret_cast<void *>(way(uint64_t(i->base) + i->entry)) : nullptr; }
extern "C" void *valve_pieces_segment(const char *library, const char *segment, unsigned long *size) {
    uint64_t low = ~0ull, high = 0;
    Image *i = called(library);
    if (i) for (auto &s : i->sections) if (s.segment == segment) low = std::min(low, s.at), high = std::max(high, s.at + s.size);
    *size = high ? high - low : 0;
    return high ? i->base + low : nullptr;
}
extern "C" void *valve_pieces_at(const char *library, uint64_t offset) {
    Image *i = imageNamed(library);
    return i ? reinterpret_cast<void *>(way(uint64_t(i->base) + offset)) : nullptr;
}
// A function that one of the client's objects points to, as something the app can call
extern "C" void *valve_pieces_function(void *f) { return reinterpret_cast<void *>(way(uint64_t(f))); }
extern "C" void *valve_pieces_symbol(const char *library, const char *name) {
    Image *i = called(library);
    return i ? reinterpret_cast<void *>(way(exported(i, (std::string("_") + name).c_str()), i->group ? kObject : 0)) : nullptr;
}
#ifndef PIECES_NO_TEST // the program around a client for tests
#define main valve_main
extern "C"
#endif
#endif
#ifndef PIECES_NO_TEST
int main(int argc, char **argv, char **env) {
    if (!ready()) return 1;
    int n = 1;
    for (; n < argc && strcmp(argv[n], "--"); n++) map(argv[n]);
    bindAll();
    if (const char *at = getenv("VALVE_ERRORS")) if (Image *i = imageNamed("steamclient.dylib")) { // OpenSSL's ERR_set_debug, whose place changes with every client
        auto *w = reinterpret_cast<uint32_t *>(i->base + strtoull(at, nullptr, 16));
        w[0] = 0x58000050, w[1] = 0xd61f0200; // ldr x16, the next word but one; br x16
        const uint64_t to = uint64_t(+[](const char *file, int line, const char *name) { fprintf(stderr, "OpenSSL: %s:%d %s\n", file, line, name ? name : ""); });
        memcpy(w + 2, &to, 8);
        pieces::changed(w, 16);
        if (const char *second = strchr(at, ',')) { // ERR_set_error
            w = reinterpret_cast<uint32_t *>(i->base + strtoull(second + 1, nullptr, 16));
            w[0] = 0x58000050, w[1] = 0xd61f0200;
            const uint64_t too = uint64_t(+[](int library, int reason, const char *format, va_list more) { char t[400] = ""; if (format) vsnprintf(t, sizeof t, format, more); fprintf(stderr, "OpenSSL:   library %d reason %d %s%c", library, reason, t, 10); });
            memcpy(w + 2, &too, 8);
            pieces::changed(w, 16);
        }
    }
    for (auto *i : images) initialise(i, 1, argv, env);
    const int r = test(argc - n - (n < argc), argv + n + (n < argc));
    rusage u; getrusage(RUSAGE_SELF, &u);
    printf("processor time %.0f ms\n", (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1e3 + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e3);
    const auto c = pieces::counts();
    fprintf(stderr, "%llu words, %llu went the slower way, %llu begin a sequence\ncallbacks:\n", c.code, c.chains, c.sequences);
    for (auto &[who, k] : callbacks) fprintf(stderr, "  %6d %s\n", k, who.c_str());
    fflush(nullptr);
    _exit(r);
}
#endif
