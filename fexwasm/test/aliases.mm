// SPDX-License-Identifier: GPL-3.0-only
#import <Metal/Metal.h>
#include "../runtime.h"
#include <cassert>
#include <cstdio>
#include <algorithm>
#include <sys/mman.h>
using namespace fexwasm;
static std::recursive_mutex gate;
static void fexwasm_lock(int on){ if(on)gate.lock();else gate.unlock(); }
static std::atomic<int64_t> sharedBytes{};
static Runtime *engine;
static uint8_t *base;
static int find(void *x){return x==base;}
static void share(void *a,size_t len,bool on){
 engine->shared(uint32_t((uint8_t*)a-base),len,on);
 sharedBytes += on? int64_t(len):-int64_t(len);
}
// Build instructions in test/aliases.py
#include "aliases.inc"
int main(){@autoreleasepool{
 id<MTLDevice> dev=MTLCreateSystemDefaultDevice();
 auto queue=[dev newCommandQueue];
 assert(queue);
 Hooks h{};h.protect=[](uint32_t,bool){};h.lock=[](bool on){fexwasm_lock(on);};
 base=(uint8_t*)mmap(nullptr,kUnit*4,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
 assert(base!=MAP_FAILED);
 auto rt=std::make_unique<Runtime>(base,h);engine=rt.get();
 auto &m=rt->memory();
 for(int i=0;i<4;i++)m.state[i]=Native::Known;
 alignas(16) uint8_t wire[3*kMaxChunk];
 unsigned bad=0;
 for(int first:{0,1}){
 memset(base,0,kUnit*4);
 auto small=[dev newBufferWithBytesNoCopy:base length:kUnit options:MTLResourceStorageModeShared deallocator:nil];
 auto large=[dev newBufferWithBytesNoCopy:base length:kUnit*3 options:MTLResourceStorageModeShared deallocator:nil];
 assert(small&&large);
 fexwasm_shared(base,kUnit,1);
 if(!first)fexwasm_shared(base,3*kUnit,1);
 fexwasm_written((__bridge void*)small);
 unsigned previous=m.shared[2];
 if(first)fexwasm_shared(base,3*kUnit,1);
 fexwasm_written((__bridge void*)large);
 fexwasm_written((__bridge void*)large);
 auto cmd=[queue commandBuffer];
 auto enc=[cmd blitCommandEncoder];
 [enc fillBuffer:large range:NSMakeRange(kUnit*3-16,16) value:0x5a];
 [enc endEncoding]; [cmd commit];
 fexwasm_shared(base,kUnit,0);
 [cmd waitUntilCompleted];assert(cmd.status==MTLCommandBufferStatusCompleted&&base[kUnit*3-1]==0x5a);
 auto b=m.collect(wire,sizeof wire);
 unsigned changed=b.length?((Chunk*)wire)->unit:99;
 bad+=previous || m.shared[0]!=1||m.shared[1]!=1||m.shared[2]!=1||changed!=2;
 fexwasm_shared(base,3*kUnit,0);
 for(int i=0;i<20;i++)m.collect(wire,sizeof wire);
 printf("later=%d readonlyTail=%u changed=%u bytes=%lld live=%u\n",first,previous,changed,(long long)sharedBytes.load(),m.used-m.freeCount);
 bad+=!buffers.empty()||sharedBytes.load()!=0||m.used!=m.freeCount;
 }
 return !!bad;
}}
