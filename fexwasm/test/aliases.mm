// SPDX-License-Identifier: GPL-3.0-only
#import <Metal/Metal.h>
#include "../runtime.h"
#include <cassert>
#include <cstdio>
#include <algorithm>
#include <sys/mman.h>
using namespace fexwasm;
static std::recursive_mutex gate;
static void fexwasm_lock(int on) {
    if (on)
        gate.lock();
    else
        gate.unlock();
}
static std::atomic<int64_t> sharedBytes{};
static Runtime *engine;
static uint8_t *base;
static int find(void *x) { return x == base; }
static void share(void *a, size_t len, bool on) {
    engine->shared(uint32_t((uint8_t *)a - base), len, on);
    sharedBytes += on ? int64_t(len) : -int64_t(len);
}
// Build instructions in test/aliases.py
#include "aliases.inc"
int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        auto queue = [dev newCommandQueue];
        assert(queue);
        NSError *error = nil;
        NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\n"
                            "kernel void shade(device uint *out [[buffer(0)]], constant uint &frame [[buffer(1)]], "
                            "uint i [[thread_position_in_grid]]) {"
                            "if (i >= 8192) out[i]=(i*0x9e3779b9u)^frame; }";
        auto library = [dev newLibraryWithSource:source options:nil error:&error];
        assert(library);
        auto pipeline = [dev newComputePipelineStateWithFunction:[library newFunctionWithName:@"shade"] error:&error];
        assert(pipeline);
        // A second native sync object stands in for the receiver. No WebKit or game.
        auto receiver = std::make_unique<uint8_t[]>(kUnit * 4);
        auto peer =
            std::make_unique<Runtime>(receiver.get(), Hooks{.lock = [](bool) {}, .protect = [](uint32_t, bool) {}});
        auto &dst = peer->memory();
        for (int i = 0; i < 4; i++)
            dst.state[i] = Native::Known;

        Hooks h{};
        h.protect = [](uint32_t, bool) {};
        h.lock = [](bool on) { fexwasm_lock(on); };
        base = (uint8_t *)mmap(nullptr, kUnit * 4, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        assert(base != MAP_FAILED);
        auto rt = std::make_unique<Runtime>(base, h);
        engine = rt.get();
        auto &m = rt->memory();
        for (int i = 0; i < 4; i++)
            m.state[i] = Native::Known;
        alignas(16) uint8_t wire[3 * kMaxChunk];
        unsigned bad = 0;
        for (int first : {0, 1})
            @autoreleasepool {
                memset(base, 0, kUnit * 4);
                memset(receiver.get(), 0, kUnit * 4);
                auto small = [dev newBufferWithBytesNoCopy:base
                                                    length:kUnit
                                                   options:MTLResourceStorageModeShared
                                               deallocator:nil];
                auto large = [dev newBufferWithBytesNoCopy:base
                                                    length:kUnit * 3
                                                   options:MTLResourceStorageModeShared
                                               deallocator:nil];
                assert(small && large);
                fexwasm_shared(base, kUnit, 1);
                if (!first)
                    fexwasm_shared(base, 3 * kUnit, 1);
                fexwasm_written((__bridge void *)small);
                unsigned previous = m.shared[2];
                if (first)
                    fexwasm_shared(base, 3 * kUnit, 1);
                fexwasm_written((__bridge void *)large);
                fexwasm_written((__bridge void *)large);
                // Verify the delayed blit and then a series of GPU writes all the way
                // through the wire format to a separate destination.
                auto blit = [queue commandBuffer];
                auto enc = [blit blitCommandEncoder];
                [enc fillBuffer:large range:NSMakeRange(kUnit * 3 - 16, 16) value:0x5a];
                [enc endEncoding];
                [blit commit];
                fexwasm_shared(base, kUnit, 0);
                [blit waitUntilCompleted];
                assert(blit.status == MTLCommandBufferStatusCompleted && base[kUnit * 3 - 1] == 0x5a);
                auto batch = m.collect(wire, sizeof wire);
                if (batch.length)
                    dst.apply(wire, batch.length, batch.ticket, batch.after);
                bad += receiver[kUnit * 3 - 1] != 0x5a || m.shared[0] != 1 || m.shared[1] != 1 || m.shared[2] != 1;
                unsigned frames = 0, mismatched = 0;
                uint32_t start = m.work.units;
                for (uint32_t frame = 1; frame <= 64; frame++)
                    @autoreleasepool {
                        auto cmd = [queue commandBuffer];
                        auto encoder = [cmd computeCommandEncoder];
                        [encoder setComputePipelineState:pipeline];
                        [encoder setBuffer:large offset:0 atIndex:0];
                        [encoder setBytes:&frame length:sizeof frame atIndex:1];
                        [encoder dispatchThreadgroups:MTLSizeMake(192, 1, 1)
                                threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
                        [encoder endEncoding];
                        [cmd commit];

                        [cmd waitUntilCompleted];
                        assert(cmd.status == MTLCommandBufferStatusCompleted);
                        auto b = m.collect(wire, sizeof wire);
                        if (b.length)
                            dst.apply(wire, b.length, b.ticket, b.after);
                        bool ok = true;
                        for (unsigned i = 0; i < 12288; i++) {
                            uint32_t expected = i < 8192 ? 0u : (i * 0x9e3779b9u) ^ frame;
                            assert(((uint32_t *)base)[i] == expected);
                            if (((uint32_t *)receiver.get())[i] != expected) {
                                ++mismatched;
                                ok = false;
                            }
                        }
                        if (ok)
                            ++frames;
                    }
                printf("later=%d tail=%u frames=%u mismatched=%u checks=%u\n", first, previous, frames, mismatched,
                       m.work.units - start);
                bad += previous || frames != 64;
                fexwasm_shared(base, 3 * kUnit, 0);
                for (int i = 0; i < 20; i++)
                    m.collect(wire, sizeof wire);
                printf("later=%d readonlyTail=%u frames=%u bytes=%lld live=%u\n", first, previous, frames,
                       (long long)sharedBytes.load(), m.used - m.freeCount);
                bad += !buffers.empty() || sharedBytes.load() != 0 || m.used != m.freeCount;
            }
        assert(munmap(base, 4 * kUnit) == 0);
        return !!bad;
    }
}
