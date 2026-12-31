// Build for the arm64 Apple simulator with the same register layout as the generated library.
// Include the reader once so only its VM calls see the injected failures. Run cases 1..7
// as separate processes. No system-wide memory pressure or VM hooks are needed.
#include <mach/mach.h>
#include <sys/mman.h>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>

static int failCommit, failReset;
static void *deny;
static int protectForTest(void *at, size_t bytes, int prot) {
    if (failCommit && !--failCommit) { errno = ENOMEM; return -1; }
    return mprotect(at, bytes, prot);
}
static void *mapForTest(void *at, size_t bytes, int prot, int flags, int fd, off_t off) {
    if ((flags & MAP_FIXED) && (at == deny || (failReset && !--failReset))) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return mmap(at, bytes, prot, flags, fd, off);
}
#define mprotect protectForTest
#define mmap mapForTest
#include "pieces.cpp"
#undef mmap
#undef mprotect

static int protection(uint64_t address) {
    vm_address_t region = address;
    vm_size_t length = 0;
    vm_region_basic_info_data_64_t info {};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    auto code = vm_region_64(mach_task_self(), &region, &length, VM_REGION_BASIC_INFO_64,
                            reinterpret_cast<vm_region_info_t>(&info), &count, &object);
    if (object) mach_port_deallocate(mach_task_self(), object);
    assert(code == KERN_SUCCESS && region <= address && region + length > address);
    return info.protection;
}

int main(int argc, char **argv) {
    using namespace pieces;
    assert(argc == 2 && start(true));
    const int mode = atoi(argv[1]);
    assert(mode >= 1 && mode <= 7);
    constexpr size_t bytes = 65536;
    auto *live = static_cast<uint32_t *>(allocate(bytes));
    assert(live);
    *live = 101;
    const auto at = uint64_t(live) + bytes;
    if (mode == 5 || mode == 6) deny = reinterpret_cast<void *>(at);
    if (mode == 7) deny = cellOf(at);
    if (mode <= 2 || mode == 5) {
        failCommit = mode == 1 ? 1 : 2;
        assert(!allocate(bytes));
    } else {
        auto *p = static_cast<uint32_t *>(allocate(bytes));
        assert(uint64_t(p) == at);
        p[0] = 42;
        cellOf(at)->number = 13;
        if (mode <= 4) failReset = mode - 2;
        release(p, bytes);
    }
    const int words = protection(at), cells = protection(uint64_t(cellOf(at)));
    deny = nullptr;
    auto *next = static_cast<uint32_t *>(allocate(bytes));
    assert(next);
    const bool stale = *next || cellOf(uint64_t(next))->number;
    const bool reused = uint64_t(next) == at;
    printf("failure %d %d %d %d %d\n", mode, words, cells, reused, stale);
    release(next, bytes);
    assert(*live == 101);
    release(live, bytes);
    if (stale || reused != (mode <= 4)) return 1;
    if (mode <= 4) return words || cells || unused.size() != 1 || unused.begin()->second != kArena;
    return mode == 7 ? words || !cells : !words || cells;
}
