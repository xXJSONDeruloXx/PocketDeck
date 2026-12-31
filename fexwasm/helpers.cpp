// Operations too long to emit inline. FEX's own fallback code does the x87 and string ones.
#include "Interface/Core/Interpreter/Fallbacks/F80Fallbacks.h"
#include "Interface/Core/Interpreter/Fallbacks/VectorFallbacks.h"
#include "sync.h"
#include "x87.h"
#include <cmath>
#include <wasm_simd128.h>

using namespace FEXCore;
using Frame = Core::CpuStateFrame;
using Vec = VectorRegType;
#define EXPORT(name) extern "C" __attribute__((export_name(name)))
#define OP(name) CPU::OpHandlers<IR::OP_##name>
// The emitter's Extra fields, behind the CPU state.
static uint32_t *scratch(Frame *f) { return reinterpret_cast<uint32_t *>(f) + 768 + 8; }

// This side of the memory, see RUNTIME.md. All workers share these variables.
static uint8_t map[fexwasm::kUnits];
// Sleeps after a short time: with more workers than cores, one that has the lock may not be running.
struct Mutex {
    int32_t state; // 1 taken, 2 taken and others may sleep
    void lock() {
        for (int i = 0; i < 100; i++) {
            int32_t none = 0;
            if (__atomic_load_n(&state, __ATOMIC_RELAXED) == 0 && __atomic_compare_exchange_n(&state, &none, 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
        }
        while (__atomic_exchange_n(&state, 2, __ATOMIC_SEQ_CST)) __builtin_wasm_memory_atomic_wait32(&state, 2, -1);
    }
    void unlock() { if (__atomic_exchange_n(&state, 0, __ATOMIC_SEQ_CST) == 2) __builtin_wasm_memory_atomic_notify(&state, 1); }
};
struct Web {
    static constexpr uint32_t kSlots = fexwasm::kTwinSlots, kQuiet = 3, kMark = 1; // watching again costs about as much as two comparisons
    uint32_t epoch, running[fexwasm::kMostThreads];
    Mutex mutex;
    void lock() { mutex.lock(); }
    void unlock() { mutex.unlock(); }
    uint8_t *at(uint32_t unit) { return reinterpret_cast<uint8_t *>(unit << fexwasm::kUnitBits); }
    uint8_t *twin(uint32_t slot) { return reinterpret_cast<uint8_t *>(fexwasm::kTwins + (slot << fexwasm::kUnitBits)); }
    void watch(uint32_t unit) { __atomic_store_n(&map[unit], 1, __ATOMIC_SEQ_CST); }
    void unwatch(uint32_t unit) { __atomic_store_n(&map[unit], 0, __ATOMIC_SEQ_CST); }
    uint32_t mark() { return __atomic_add_fetch(&epoch, 1, __ATOMIC_SEQ_CST); }
    uint32_t finished() { // a worker may still run code that tested the state byte before
        const uint32_t now = __atomic_load_n(&epoch, __ATOMIC_SEQ_CST);
        uint32_t least = now;
        for (uint32_t t = 0; t < fexwasm::kMostThreads; t++) {
            const uint32_t e = __atomic_load_n(&running[t], __ATOMIC_SEQ_CST);
            if (!e || e == now) continue;
            __atomic_store_n(reinterpret_cast<uint32_t *>(fexwasm::kThreads + t * fexwasm::kThreadSize) + 768 + 1, 1, __ATOMIC_SEQ_CST); // Extra::poll: a loop may never end
            if (int32_t(e - least) < 0) least = e;
        }
        return least;
    }
    void told(uint32_t) {}
    uint8_t *into(uint32_t unit) { return at(unit); }
    bool pinned(uint32_t) { return false; }
    uint32_t fresh(uint8_t *, uint32_t, bool &) { return 0; }
    void pause(uint32_t spins, uint32_t *batch, uint32_t seen) { if (spins > 100) __builtin_wasm_memory_atomic_wait32(reinterpret_cast<int32_t *>(batch), int32_t(seen), -1); }
    void wake(uint32_t *batch) { __builtin_wasm_memory_atomic_notify(reinterpret_cast<int32_t *>(batch), ~0u); }
};
static fexwasm::Sync<Web> web;
EXPORT("map") uint32_t mapAt() { return uint32_t(map); }
EXPORT("watchAll") void watchAll() { memset(&web, 0, sizeof web); web.epoch = web.marked = 1; memset(map, 1, fexwasm::kGuestUnits); }
EXPORT("state") uint32_t stateAt() { // for the trace: the lock, batches made and applied, the time stamp, and that of each worker in guest code
    static uint32_t now[4 + fexwasm::kMostThreads];
    now[0] = web.mutex.state; now[1] = web.issued; now[2] = web.applied; now[3] = web.epoch;
    memcpy(now + 4, web.running, sizeof web.running);
    return uint32_t(now);
}
EXPORT("begin") void begin(uint32_t thread) { __atomic_store_n(&web.running[thread], __atomic_load_n(&web.epoch, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST); }
EXPORT("end") void end(uint32_t thread) { __atomic_store_n(&web.running[thread], 0, __ATOMIC_SEQ_CST); }
EXPORT("checksum") uint32_t checksum(const uint8_t *p, uint32_t size, uint32_t h) { return fexwasm::checksum(p, size, h); }
EXPORT("collect") void collect(uint8_t *out, uint32_t *result) {
    auto b = web.collect(out, fexwasm::kRoom);
    result[0] = b.length; result[1] = b.ticket; result[2] = b.after; result[3] = b.more;
    memcpy(result + 4, &web.work, sizeof web.work);
}
EXPORT("apply") void apply(const uint8_t *in, uint32_t length, uint32_t ticket, uint32_t after) { web.apply(in, length, ticket, after); }
EXPORT("dirty") void dirty(uint32_t a, uint32_t n) {
    for (uint32_t u = a >> fexwasm::kUnitBits, last = (a + n - 1) >> fexwasm::kUnitBits; u <= last; u++)
        if (__atomic_load_n(&map[u], __ATOMIC_SEQ_CST) && !web.touch(u)) __builtin_trap(); // more than 112 MB written between crossings
}
static void touch(uint32_t a, uint32_t n) {
    if (!n) return;
    for (uint32_t u = a >> fexwasm::kUnitBits, last = (a + n - 1) >> fexwasm::kUnitBits; u <= last; u++) if (map[u]) dirty(u << fexwasm::kUnitBits, 1);
}

static uint16_t fcw(Frame *f) { return f->State.FCW; }
static Vec scalar(double d) { return Vec(wasm_f64x2_make(d, 0)); }
static double f64(Vec v) { return wasm_f64x2_extract_lane(v128_t(v), 0); }

#define F80_1(name, op) EXPORT(name) Vec op##_(Frame *f, Vec a) { return OP(op)::handle(fcw(f), a, f); }
#define F80_2(name, op) EXPORT(name) Vec op##_(Frame *f, Vec a, Vec b) { return OP(op)::handle(fcw(f), a, b, f); }
#define F64_1(name, op) EXPORT(name) Vec op##_(Frame *f, Vec a) { return scalar(OP(op)::handle(f64(a), f)); }
#define F64_2(name, op) EXPORT(name) Vec op##_(Frame *f, Vec a, Vec b) { return scalar(OP(op)::handle(f64(a), f64(b), f)); }
F80_1("F80Round", F80ROUND) F80_1("F80F2XM1", F80F2XM1) F80_1("F80TAN", F80TAN) F80_1("F80SQRT", F80SQRT)
F80_1("F80SIN", F80SIN) F80_1("F80COS", F80COS) F80_1("F80XTRACT_EXP", F80XTRACT_EXP) F80_1("F80XTRACT_SIG", F80XTRACT_SIG)
F80_1("F80BCDStore", F80BCDSTORE) F80_1("F80BCDLoad", F80BCDLOAD)
F80_2("F80Add", F80ADD) F80_2("F80Sub", F80SUB) F80_2("F80Mul", F80MUL) F80_2("F80Div", F80DIV)
F80_2("F80FYL2X", F80FYL2X) F80_2("F80FYL2XP1", F80FYL2XP1) F80_2("F80ATAN", F80ATAN)
F80_2("F80FPREM1", F80FPREM1) F80_2("F80FPREM", F80FPREM) F80_2("F80SCALE", F80SCALE)
F64_1("F64SIN", F64SIN) F64_1("F64COS", F64COS) F64_1("F64TAN", F64TAN) 
F64_2("F64ATAN", F64ATAN) F64_2("F64FPREM", F64FPREM) F64_2("F64FPREM1", F64FPREM1)
F64_2("F64FYL2X", F64FYL2X) F64_2("F64FYL2XP1", F64FYL2XP1) F64_2("F64SCALE", F64SCALE)

// The same with a double that is NaN when only the 80-bit form has the value. They answer in that way too: a double and 1 in the last lane, or 80 bits.
static Vec wide(double d) {
    const uint64_t b = __builtin_bit_cast(uint64_t, d);
    const uint32_t e = b >> 52 & 0x7ff, sign = uint32_t(b >> 63) << 15;
    if (e - 1 < 0x7fe) return Vec(wasm_i64x2_make(b << 11 | 1ull << 63, sign | (e + 15360)));
    if (!(b << 1)) return Vec(wasm_i64x2_make(0, sign));
    softfloat_state s = CPU::SoftFloatStateFromFCW(0x37f);
    return X80SoftFloat(&s, d);
}
static double exact(Vec v) { return fexwasm::exactDouble(wasm_i64x2_extract_lane(v128_t(v), 0), wasm_u16x8_extract_lane(v128_t(v), 4)); }
static Vec known(double d) { return Vec(wasm_i32x4_replace_lane(wasm_f64x2_make(d, 0), 3, 1)); }
static Vec answer(Vec v) { const double d = exact(v); return d == d ? known(d) : v; }
static Vec wide(double d, Vec v) { return d == d ? wide(d) : v; }
static bool normal(double d, double least, double most) { return fabs(d) >= least && fabs(d) <= most; }

enum { Add, Sub, Mul, Div };
template <int op> static double plain(double a, double b) { return op == Add ? a + b : op == Sub ? a - b : op == Mul ? a * b : a / b; }
template <int op> static bool quick(Frame *f, double a, double b, double &r) {
    if (!(a - a == 0) || !(b - b == 0) || (op == Div && b == 0) || (fcw(f) >> 10 & 3)) return false;
    r = plain<op>(a, b);
    const int precision = fcw(f) >> 8 & 3;
    if (r == 0) return op < Mul || a == 0 || (op == Mul && b == 0);
    if (precision == 0) { // rounding twice is right unless the first one ended half way
        const uint64_t b = __builtin_bit_cast(uint64_t, r);
        if ((b & 0x1fffffff) == 0x10000000 || !normal(r, __FLT_MIN__, __FLT_MAX__)) return false;
        r = float(r);
        return fabs(r) <= __FLT_MAX__;
    }
    if (op < Mul ? !(fabs(r) <= __DBL_MAX__) : !normal(r, __DBL_MIN__, __DBL_MAX__)) return false;
    if (precision == 2) return true;
    if (precision != 3) return false;
    // 64 bits: only an exact result is the same.
    if (op < Mul) {
        const double y = op == Add ? b : -b, z = r - a;
        return (a - (r - z)) + (y - z) == 0;
    }
    if (op == Mul) {
        const uint64_t x = __builtin_bit_cast(uint64_t, a) | 1ull << 52, y = __builtin_bit_cast(uint64_t, b) | 1ull << 52;
        return normal(a, __DBL_MIN__, __DBL_MAX__) && normal(b, __DBL_MIN__, __DBL_MAX__) && __builtin_ctzll(x) + __builtin_ctzll(y) >= 53;
    }
    return false;
}
#define F80_D(name, op, full) EXPORT(name) Vec name_##op(Frame *f, double a, Vec x, double b, Vec y) { \
    double r; \
    return quick<op>(f, a, b, r) ? known(r) : answer(full(f, wide(a, x), wide(b, y))); }
F80_D("F80AddD", Add, F80ADD_) F80_D("F80SubD", Sub, F80SUB_) F80_D("F80MulD", Mul, F80MUL_) F80_D("F80DivD", Div, F80DIV_)
EXPORT("F80FromD") Vec fromD(double d) { return wide(d); }
EXPORT("F80ToD") double toD(Vec v) { return exact(v); }
EXPORT("F80SQRTD") Vec sqrtD(Frame *f, double a, Vec x) { return answer(F80SQRT_(f, wide(a, x))); }
EXPORT("F80RoundD") Vec roundD(Frame *f, double a, Vec x) { return answer(F80ROUND_(f, wide(a, x))); }

// exp2(x) - 1 loses the low bits.
EXPORT("F64F2XM1") Vec f2xm1(Frame *, Vec a) { return scalar(expm1(f64(a) * M_LN2)); }
EXPORT("F64SINCOS") void f64sincos(Frame *f, Vec a) { auto r = OP(F64SINCOS)::handle(f64(a), f); memcpy(scratch(f), &r.val[0], 8); memcpy(scratch(f) + 4, &r.val[1], 8); }
EXPORT("F80SINCOS") void f80sincos(Frame *f, Vec a) { auto r = OP(F80SINCOS)::handle(fcw(f), a, f); memcpy(scratch(f), &r, 32); }
EXPORT("F80Cmp") uint32_t f80cmp(Frame *f, Vec a, Vec b) { return uint32_t(OP(F80CMP)::handle(fcw(f), a, b, f)); }
EXPORT("F80CVT") Vec f80cvt(Frame *f, Vec a, uint32_t size) {
    if (size == 4) return Vec(wasm_f32x4_make(OP(F80CVT)::handle4(fcw(f), a, f), 0, 0, 0));
    return scalar(OP(F80CVT)::handle8(fcw(f), a, f));
}
EXPORT("F80CVTD") Vec cvtD(Frame *f, double a, Vec x, uint32_t size) {
    if (a == a && !(fcw(f) >> 10 & 3)) return size == 4 ? Vec(wasm_f32x4_make(float(a), 0, 0, 0)) : scalar(a);
    return f80cvt(f, wide(a, x), size);
}
EXPORT("F80CmpD") uint32_t cmpD(Frame *f, double a, Vec x, double b, Vec y) { return f80cmp(f, wide(a, x), wide(b, y)); }
EXPORT("F80CVTTo") Vec f80cvtto(Frame *f, Vec a, uint32_t size) {
    return size == 4 ? OP(F80CVTTO)::handle4(fcw(f), wasm_f32x4_extract_lane(v128_t(a), 0), f) : OP(F80CVTTO)::handle8(fcw(f), f64(a), f);
}
EXPORT("F80CVTInt") uint64_t f80cvtint(Frame *f, Vec a, uint32_t size, uint32_t truncate) {
    using H = OP(F80CVTINT);
    if (size == 2) return uint16_t(truncate ? H::handle2t(fcw(f), a, f) : H::handle2(fcw(f), a, f));
    if (size == 4) return uint32_t(truncate ? H::handle4t(fcw(f), a, f) : H::handle4(fcw(f), a, f));
    return truncate ? H::handle8t(fcw(f), a, f) : H::handle8(fcw(f), a, f);
}
EXPORT("F80CVTIntD") uint64_t cvtIntD(Frame *f, double a, Vec x, uint32_t size, uint32_t truncate) {
    const uint32_t mode = truncate ? 3 : fcw(f) >> 10 & 3;
    const double r = mode == 0 ? __builtin_nearbyint(a) : mode == 1 ? floor(a) : mode == 2 ? ceil(a) : trunc(a);
    if (size == 2 && r >= -32768 && r <= 32767) return uint16_t(int32_t(r));
    if (size == 4 && r >= -2147483648.0 && r <= 2147483647.0) return uint32_t(int32_t(r));
    if (size == 8 && r >= -0x1p63 && r < 0x1p63) return uint64_t(int64_t(r));
    return f80cvtint(f, wide(a, x), size, truncate);
}
EXPORT("F80CVTToInt") Vec f80cvttoint(Frame *f, uint32_t v, uint32_t size) {
    return size == 2 ? OP(F80CVTTOINT)::handle2(fcw(f), int16_t(v), f) : OP(F80CVTTOINT)::handle4(fcw(f), int32_t(v), f);
}
EXPORT("VPCMPESTRX") uint32_t estr(uint64_t a, uint64_t d, Vec l, Vec r, uint32_t c) { return OP(VPCMPESTRX)::handle(a, d, l, r, uint16_t(c)); }
EXPORT("VPCMPISTRX") uint32_t istr(Vec l, Vec r, uint32_t c) { return OP(VPCMPISTRX)::handle(l, r, uint16_t(c)); }

EXPORT("mulhu") uint64_t mulhu(uint64_t a, uint64_t b) { return uint64_t((unsigned __int128)a * b >> 64); }
EXPORT("mulhs") uint64_t mulhs(int64_t a, int64_t b) { return uint64_t((__int128)a * b >> 64); }
static void wide(Frame *f, uint64_t q, uint64_t r) { memcpy(scratch(f), &q, 8); memcpy(scratch(f) + 2, &r, 8); }
EXPORT("udiv128") void udiv128(Frame *f, uint64_t lo, uint64_t hi, uint64_t d) {
    if (!d) return wide(f, 0, lo);
    auto n = (unsigned __int128)hi << 64 | lo;
    wide(f, uint64_t(n / d), uint64_t(n % d));
}
EXPORT("div128") void div128(Frame *f, uint64_t lo, uint64_t hi, int64_t d) {
    if (!d) return wide(f, 0, lo);
    auto n = __int128((unsigned __int128)hi << 64 | lo);
    wide(f, uint64_t(n / d), uint64_t(n % d));
}
EXPORT("pdep") uint64_t pdep(uint64_t v, uint64_t m) { uint64_t r = 0; for (; m; m &= m - 1, v >>= 1) if (v & 1) r |= m & -m; return r; }
EXPORT("pext") uint64_t pext(uint64_t v, uint64_t m) { uint64_t r = 0, b = 1; for (; m; m &= m - 1, b <<= 1) if (v & m & -m) r |= b; return r; }
EXPORT("CRC32") uint32_t crc32(uint32_t c, uint64_t v, uint32_t size) {
    for (uint32_t i = 0; i < size * 8; i++, v >>= 1) c = c >> 1 ^ (0x82f63b78 & -((c ^ uint32_t(v)) & 1));
    return c;
}

// Rounding for the modes WebAssembly has no default for. 1 down, 2 up, 3 to zero.
EXPORT("round32") v128_t round32(v128_t v, uint32_t mode) { return mode == 1 ? wasm_f32x4_floor(v) : mode == 2 ? wasm_f32x4_ceil(v) : wasm_f32x4_trunc(v); }
EXPORT("round64") v128_t round64(v128_t v, uint32_t mode) { return mode == 1 ? wasm_f64x2_floor(v) : mode == 2 ? wasm_f64x2_ceil(v) : wasm_f64x2_trunc(v); }

// Locked operations that WebAssembly cannot do: unaligned ones take a lock, which other
// threads' aligned operations do not see. x86 programs keep locked data aligned.
static Mutex bus;
static void enter() { bus.lock(); }
static void leave() { bus.unlock(); }
template <class T> static uint64_t rmw(uint32_t address, uint64_t a, uint64_t b, uint32_t kind) {
    auto next = [&](T old) -> T {
        switch (kind) {
        case 0: return old == T(a) ? T(b) : old;
        case 1: return T(a);
        case 2: return T(old + T(a));
        case 3: return T(old - T(a));
        case 4: return T(old & T(a));
        case 5: return T(old | T(a));
        case 6: return T(old ^ T(a));
        default: return T(-old);
        }
    };
    T old;
    if (address % sizeof(T) == 0) {
        auto p = reinterpret_cast<T *>(address);
        old = __atomic_load_n(p, __ATOMIC_SEQ_CST);
        while (!__atomic_compare_exchange_n(p, &old, next(old), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
        return old;
    }
    enter();
    memcpy(&old, reinterpret_cast<void *>(address), sizeof(T));
    T v = next(old);
    memcpy(reinterpret_cast<void *>(address), &v, sizeof(T));
    leave();
    return old;
}
EXPORT("unaligned") uint64_t unaligned(uint32_t address, uint64_t a, uint64_t b, uint32_t kind, uint32_t size) {
    return size == 8 ? rmw<uint64_t>(address, a, b, kind) : size == 4 ? rmw<uint32_t>(address, a, b, kind) :
           size == 2 ? rmw<uint16_t>(address, a, b, kind) : rmw<uint8_t>(address, a, b, kind);
}
EXPORT("cas16") void cas16(Frame *f, uint64_t *p, uint64_t el, uint64_t eh, uint64_t dl, uint64_t dh) {
    enter();
    uint64_t lo = p[0], hi = p[1];
    if (lo == el && hi == eh) { p[0] = dl; p[1] = dh; }
    leave();
    wide(f, lo, hi);
}

EXPORT("stos") void stos(uint32_t to, uint64_t value, uint32_t count, uint32_t size, int32_t direction) {
    if (!count) return;
    const uint32_t bytes = count * size, start = direction > 0 ? to : to - bytes + size;
    touch(start, bytes);
    auto p = reinterpret_cast<uint8_t *>(start);
    if (size == 1) { __builtin_memset(p, int(value), bytes); return; }
    for (uint32_t i = 0; i < bytes; i += size) memcpy(p + i, &value, size);
}
EXPORT("movs") void movs(uint32_t to, uint32_t from, uint32_t count, uint32_t size, int32_t direction) {
    if (!count) return;
    const uint32_t bytes = count * size;
    touch(direction > 0 ? to : to - bytes + size, bytes);
    // An overlap in the direction of the copy repeats what was just written.
    if (direction > 0 ? to - from >= bytes : from - to >= bytes) {
        const uint32_t back = direction > 0 ? 0 : bytes - size;
        __builtin_memmove(reinterpret_cast<void *>(to - back), reinterpret_cast<void *>(from - back), bytes);
        return;
    }
    for (; count; count--, to += direction * int32_t(size), from += direction * int32_t(size)) {
        uint64_t v;
        memcpy(&v, reinterpret_cast<void *>(from), size);
        memcpy(reinterpret_cast<void *>(to), &v, size);
    }
}
