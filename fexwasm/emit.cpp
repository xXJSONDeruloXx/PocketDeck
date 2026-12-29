#include "emit.h"
#include "x87.h"
#include "Interface/IR/RegisterAllocationData.h"
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/X86Enums.h>
#include <array>
#include <cstddef>
#include <functional>

using namespace wasm;
using namespace FEXCore::IR;
using State = FEXCore::Core::CPUState;

namespace fexwasm {
static_assert(sizeof(State) <= kExtra);
constexpr uint32_t kThrough = ~0u; // Reloc::Function: the lookup for calls
constexpr uint32_t kNZCV = offsetof(State, flags) + FEXCore::X86State::RFLAG_NZCV_LOC;
constexpr uint32_t extra(size_t field) { return kExtra + uint32_t(field); }
#define EXTRA(f) extra(offsetof(Extra, f))

struct Code : Bytes {
    std::vector<Reloc> relocs;
    void fn(uint8_t op, bool import, uint32_t id) {
        u8(op);
        relocs.push_back({size(), import ? Reloc::Import : Reloc::Function, id});
        for (int i = 0; i < 4; i++) u8(0x80);
        u8(0);
    }
    static unsigned jumpSize(bool is64) { return is64 ? 11 : 6; } // of the argument
    void jump(uint32_t ordinal, bool is64, uint8_t how = ReturnCall) {
        relocs.push_back({size(), Reloc::Jump, ordinal});
        for (unsigned i = 0; i < jumpSize(is64); i++) u8(0);
        u8(how);
        for (int i = 0; i < 5; i++) u8(0);
    }
};

// Shared by region bodies and the small dispatch functions: parameters 0..regs-1 are the integer registers.
struct Frame {
    Code &c;
    bool is64;
    unsigned regs() const { return is64 ? 16 : 8; }
    unsigned pf() const { return regs(); }
    unsigned af() const { return regs() + 1; }
    unsigned nzcv() const { return regs() + 2; }
    unsigned params() const { return regs() + 3; }
    void get(uint32_t l) { c.u8(LocalGet); c.uleb(l); }
    void set(uint32_t l) { c.u8(LocalSet); c.uleb(l); }
    void tee(uint32_t l) { c.u8(LocalTee); c.uleb(l); }
    void op(uint8_t o) { c.u8(o); }
    void state() { c.u8(GlobalGet); c.uleb(0); }
    void i32(uint32_t v) { c.u8(I32Const); c.sleb(int32_t(v)); }
    void i64(uint64_t v) { c.u8(I64Const); c.sleb(int64_t(v)); }
    void mem(uint8_t o, uint32_t offset) { c.u8(o); c.uleb(0); c.uleb(offset); }
    void spillInts() {
        for (unsigned i = 0; i < regs(); i++) {
            state();
            get(i);
            if (!is64) op(I64ExtendI32U);
            mem(I64Store, offsetof(State, gregs) + i * 8);
        }
        state(); get(pf()); mem(I32Store, offsetof(State, pf_raw));
        state(); get(af()); mem(I32Store, offsetof(State, af_raw));
    }
    void loadInts() {
        for (unsigned i = 0; i < regs(); i++) {
            state();
            mem(is64 ? I64Load : I32Load, offsetof(State, gregs) + i * 8);
        }
        state(); mem(I32Load, offsetof(State, pf_raw));
        state(); mem(I32Load, offsetof(State, af_raw));
        state(); mem(I32Load, kNZCV);
    }
    void reason(uint32_t r) { state(); i32(r); mem(I32Store, EXTRA(reason)); }
};

// bare: local of the float in lane 0, of wide bytes, if known; rest: a vector with the other lanes. A chain of scalar operations then needs no vectors.
struct Val { uint8_t t = None; uint32_t l = 0; bool k = false; uint64_t c = 0; uint8_t wide = 0; uint32_t bare = 0, rest = 0; };
enum { N, Z, C, V };
struct Flag {
    enum Kind { Loc, Const, Sign, Zero, GeU, CarryAdd, SubV, AddV, Bit, FLt, FEq, FNlt, FUno } k = Loc;
    Val a, b, r;
    uint8_t bits = 32; // operand width, or the bit number for Bit
    bool inv = false;
};

class Emitter {
public:
    Emitter(Module &m, uint64_t pc, const IRListView &ir, const Checks &checks) : m(m), ir(ir), checks(checks), f{c, m.opt.is64}, pc(pc), is64(m.opt.is64) {}
    bool run(Bytes &out, std::vector<Reloc> &relocs);

    Module &m;
    const IRListView &ir;
    const Checks &checks;
    Code c;
    Frame f;
    uint64_t pc;
    bool is64;
    std::vector<Val> vals;
    struct X87 { uint32_t d = 0; bool full = false; }; // d: local of the double, full: the 80-bit local always has the value
    std::unordered_map<uint32_t, X87> x87;
    uint32_t precise = 0; // local that tells whether x87 rounds like a double, 0 if not known in this block
    std::vector<std::pair<uint32_t, uint8_t>> decl;
    uint32_t locals = 0;
    uint32_t fl[4] = {}, pcLocal = 0, xl[16] = {};
    uint32_t xmmUsed = 0, xmmStored = 0;
    Val xv[16]; // what the vector registers hold, as far as this block knows
    bool looped = false;
    Flag cur[4];
    std::map<uint32_t, unsigned> order; // CodeBlock node -> position
    std::vector<std::pair<uint64_t, unsigned>> returns; // address and position of the blocks that calls return to
    unsigned blocks = 0, here = 0, nest = 0;
    // The open labels, outermost first: a block's position for the label that ends where it begins, ~position for the loop that begins with it, or one of these.
    static constexpr int kLeave = 1 << 30, kDispatch = kLeave + 1;
    std::vector<int> labels;
    std::vector<int> loopEnd; // the last block of the loop that begins with this one, -1 for none. Loops that are entered in the middle have none: they go through the dispatcher.
    std::vector<int> level;        // the innermost loop around each block, by its first block, which is not in its own; -1 for none
    void label(int l) { for (size_t i = labels.size(); i--;) if (labels[i] == l) { c.uleb(labels.size() - 1 - i + nest); return; } fail("a jump without a label"); c.uleb(0); }
    void label(int l, unsigned inside) { nest += inside; label(l); nest -= inside; }
    void open(int l) { op(l < 0 ? Loop : Block); c.u8(0x40); labels.push_back(l); }
    void openLevel(int loop, unsigned first, unsigned last) { for (unsigned b = last + 1; b-- > first;) if (level[b] == loop) open(int(b)); }
    void close() { op(End); labels.pop_back(); }
    void findLoops(const std::vector<std::pair<unsigned, unsigned>> &jumps);
    bool ended = false, leaves = false;
    bool ordered = false; // no guest memory access since the last fence

    // Locals and constants.
    // Those of a block are free again after it: no value lives longer, and low numbers make smaller code.
    struct Pool { std::vector<uint32_t> all; size_t used = 0; } pool[5];
    uint32_t local(uint8_t t) {
        Pool &p = pool[I32 - t];
        if (p.used < p.all.size()) return p.all[p.used++];
        p.used++;
        p.all.push_back(locals);
        if (decl.empty() || decl.back().second != t) decl.push_back({0, t});
        decl.back().first++;
        return locals++;
    }
    std::string fail(const char *what) {
        if (m.error.empty()) m.error = what;
        return {};
    }
    void op(uint8_t o) { c.u8(o); }
    void simd(uint32_t o) { c.u8(0xfd); c.uleb(o); }
    void lane(uint32_t o, uint8_t l) { simd(o); c.u8(l); }
    void smem(uint32_t o, uint32_t offset = 0) { simd(o); c.uleb(0); c.uleb(offset); }
    void sat(uint32_t o) { c.u8(0xfc); c.uleb(o); }
    void get(uint32_t l) { f.get(l); }
    void set(uint32_t l) { f.set(l); }
    void tee(uint32_t l) { f.tee(l); }
    void i32(uint32_t v) { f.i32(v); }
    void i64(uint64_t v) { f.i64(v); }
    void imm(bool w, uint64_t v) { w ? i64(v) : i32(uint32_t(v)); }
    void v128(uint64_t lo, uint64_t hi) {
        simd(12);
        for (int i = 0; i < 8; i++) c.u8(uint8_t(lo >> (8 * i)));
        for (int i = 0; i < 8; i++) c.u8(uint8_t(hi >> (8 * i)));
    }
    void shuffle(const std::array<uint8_t, 16> &s) { simd(13); for (auto b : s) c.u8(b); }
    void call(const char *name, std::vector<uint8_t> params, std::vector<uint8_t> results) {
        ordered = false;
        c.fn(Call, true, m.import(name, {std::move(params), std::move(results)}));
    }

    // Operands.
    Val val(OrderedNodeWrapper a) {
        const auto *o = ir.GetOp<IROp_Header>(a);
        if (o->Op == OP_INLINECONSTANT) return {I64, 0, true, uint64_t(o->C<IROp_InlineConstant>()->Constant)};
        if (o->Op == OP_INLINEENTRYPOINTOFFSET) {
            auto e = o->C<IROp_InlineEntrypointOffset>();
            uint64_t v = pc + e->Offset;
            return {I64, 0, true, o->Size == OpSize::i64Bit ? v : uint32_t(v)};
        }
        if (!x87.empty()) wide(a.ID().Value);
        return vals[a.ID().Value];
    }
    bool constant(OrderedNodeWrapper a, uint64_t &k) { auto v = val(a); k = v.c; return v.k; }
    void push(const Val &v, bool w) {
        if (v.k) return imm(w, v.c);
        if (v.t == None) { fail("use of an undefined value"); return imm(w, 0); }
        get(v.l);
        if (w && v.t == I32) op(I64ExtendI32U);
        if (!w && v.t == I64) op(I32WrapI64);
    }
    void g(OrderedNodeWrapper a, bool w) { push(val(a), w); }
    void g32(OrderedNodeWrapper a) { g(a, false); }
    void g64(OrderedNodeWrapper a) { g(a, true); }
    void vec(OrderedNodeWrapper a) {
        auto v = val(a);
        if (v.t != V128) { fail("expected a vector"); return v128(0, 0); }
        get(v.l);
    }
    uint32_t bare(OrderedNodeWrapper a, bool w) { // lane 0 as a float
        auto v = val(a);
        if (v.t != V128) { fail("expected a vector"); return local(w ? F64 : F32); }
        if (v.wide == (w ? 8 : 4)) return v.bare;
        const auto l = local(w ? F64 : F32);
        get(v.l); lane(w ? 33 : 31, 0); set(l);
        auto &to = vals[a.ID().Value];
        to.wide = w ? 8 : 4; to.bare = l; to.rest = v.l;
        return l;
    }
    // The float on the stack in lane 0 of a vector.
    void defBare(uint32_t id, bool w, const Val &from) {
        const uint32_t rest = from.wide == (w ? 8 : 4) ? from.rest : from.l, l = local(w ? F64 : F32);
        set(l);
        get(rest); get(l); lane(w ? 34 : 32, 0); def(id, V128);
        vals[id].wide = w ? 8 : 4; vals[id].bare = l; vals[id].rest = rest;
    }
    uint32_t cached(OrderedNodeWrapper a, bool w) { // operand in a local of the wanted width
        auto v = val(a);
        if (!v.k && v.t == (w ? I64 : I32)) return v.l;
        auto l = local(w ? I64 : I32);
        push(v, w);
        set(l);
        return l;
    }
    void def(uint32_t id, uint8_t t) { vals[id] = {t, local(t)}; set(vals[id].l); }
    void def(OrderedNodeWrapper a, uint8_t t) { def(a.ID().Value, t); }
    // Writes an operand that may already hold a value (address registers are updated in place).
    void assign(OrderedNodeWrapper a, uint8_t t) {
        auto &v = vals[a.ID().Value];
        if (v.t == None || v.k) return def(a, t);
        if (v.t == I64 && t == I32) op(I64ExtendI32U);
        if (v.t == I32 && t == I64) op(I32WrapI64);
        set(v.l);
    }

    // Flags are kept as expressions over values until something needs them.
    void sub(const Val &a, const Val &b, const Val &r, uint8_t bits) {
        cur[N] = {Flag::Sign, {}, {}, r, bits};
        cur[Z] = {Flag::Zero, {}, {}, r, bits};
        cur[C] = {Flag::GeU, a, b, r, bits};
        cur[V] = {Flag::SubV, a, b, r, bits};
    }
    void konst(int i, bool v) { cur[i] = {Flag::Const}; cur[i].inv = v; }
    void logic(const Val &r, uint8_t bits) {
        cur[N] = {Flag::Sign, {}, {}, r, bits};
        cur[Z] = {Flag::Zero, {}, {}, r, bits};
        konst(C, false);
        konst(V, false);
    }
    void eval(int i) {
        const Flag &x = cur[i];
        const bool w = x.bits == 64;
        switch (x.k) {
        case Flag::Loc: get(fl[i]); break;
        case Flag::Const: return i32(x.inv);
        case Flag::Sign:
            push(x.r, w);
            if (w) { i64(63); op(I64ShrU); op(I32WrapI64); }
            else { i32(x.bits - 1); op(I32ShrU); if (x.bits != 32) { i32(1); op(I32And); } }
            break;
        case Flag::Zero:
            push(x.r, w);
            if (x.bits < 32) { i32((1u << x.bits) - 1); op(I32And); }
            op(w ? I64Eqz : I32Eqz);
            break;
        case Flag::GeU: push(x.a, w); push(x.b, w); op(w ? I64GeU : I32GeU); break;
        case Flag::CarryAdd: push(x.r, w); push(x.a, w); op(w ? I64LtU : I32LtU); break;
        case Flag::SubV: case Flag::AddV: {
            const uint8_t xr = w ? I64Xor : I32Xor;
            push(x.a, w); push(x.k == Flag::SubV ? x.b : x.r, w); op(xr);
            push(x.k == Flag::SubV ? x.a : x.b, w); push(x.r, w); op(xr);
            op(w ? I64And : I32And);
            if (w) { i64(63); op(I64ShrU); op(I32WrapI64); } else { i32(31); op(I32ShrU); }
            break;
        }
        case Flag::Bit: {
            const bool wide = x.bits >= 32;
            push(x.a, wide); imm(wide, x.bits); op(wide ? I64ShrU : I32ShrU);
            if (wide) op(I32WrapI64);
            i32(1); op(I32And);
            break;
        }
        case Flag::FLt: case Flag::FEq: case Flag::FNlt: case Flag::FUno: {
            const uint8_t fop = x.k == Flag::FEq ? (w ? F64Eq : F32Eq) : (w ? F64Lt : F32Lt);
            const uint32_t ex = w ? 33 : 31;
            if (x.k == Flag::FUno) {
                for (auto *s : {&x.a, &x.b}) {
                    for (int i = 0; i < 2; i++) { if (s->wide == (w ? 8 : 4)) get(s->bare); else { get(s->l); lane(ex, 0); } }
                    op(w ? F64Ne : F32Ne);
                }
                op(I32Or);
            } else {
                for (auto *s : {&x.a, &x.b}) { if (s->wide == (w ? 8 : 4)) get(s->bare); else { get(s->l); lane(ex, 0); } }
                op(fop);
                if (x.k == Flag::FNlt) op(I32Eqz);
            }
            break;
        }
        }
        if (x.inv) op(I32Eqz);
    }
    void keep(int i) { eval(i); set(fl[i]); cur[i] = {}; } // moves a flag into its local
    void flush() { for (int i = 0; i < 4; i++) if (cur[i].k != Flag::Loc || cur[i].inv) keep(i); }
    void pack() {
        bool any = false;
        for (int i = 0; i < 4; i++) {
            if (cur[i].k == Flag::Const && !cur[i].inv) continue;
            eval(i); i32(31 - i); op(I32Shl);
            if (any) op(I32Or);
            any = true;
        }
        if (!any) i32(0);
    }
    static bool same(const Val &a, const Val &b) { return a.k == b.k && a.t == b.t && a.l == b.l && a.c == b.c; }
    void cond(CondClass cc) { // leaves 0 or 1
        const auto &s = cur[C];
        const bool cmp = s.k == Flag::GeU && !s.inv && cur[V].k == Flag::SubV && cur[Z].k == Flag::Zero &&
                         cur[N].k == Flag::Sign && same(cur[Z].r, s.r) && same(cur[N].r, s.r) && same(cur[V].r, s.r);
        if (cmp) {
            const bool w = s.bits == 64;
            uint8_t o = 0;
            switch (cc) {
            case CondClass::EQ: o = I32Eq; break;
            case CondClass::NEQ: o = I32Ne; break;
            case CondClass::UGE: o = I32GeU; break;
            case CondClass::ULT: o = I32LtU; break;
            case CondClass::UGT: o = I32GtU; break;
            case CondClass::ULE: o = I32LeU; break;
            case CondClass::SGE: case CondClass::FGE: o = I32GeS; break;
            case CondClass::SLT: case CondClass::FLU: o = I32LtS; break;
            case CondClass::SGT: case CondClass::FGT: o = I32GtS; break;
            case CondClass::SLE: case CondClass::FLEU: o = I32LeS; break;
            default: break;
            }
            if (o) { push(s.a, w); push(s.b, w); op(w ? uint8_t(o - I32Eq + I64Eq) : o); return; }
        }
        auto nv = [&] { eval(N); eval(V); op(I32Xor); };
        switch (cc) {
        case CondClass::EQ: eval(Z); break;
        case CondClass::NEQ: eval(Z); op(I32Eqz); break;
        case CondClass::UGE: eval(C); break;
        case CondClass::ULT: eval(C); op(I32Eqz); break;
        case CondClass::MI: eval(N); break;
        case CondClass::PL: eval(N); op(I32Eqz); break;
        case CondClass::VS: case CondClass::FU: eval(V); break;
        case CondClass::VC: case CondClass::FNU: eval(V); op(I32Eqz); break;
        case CondClass::UGT: eval(C); eval(Z); op(I32Eqz); op(I32And); break;
        case CondClass::ULE: eval(C); op(I32Eqz); eval(Z); op(I32Or); break;
        case CondClass::SGE: case CondClass::FGE: nv(); op(I32Eqz); break;
        case CondClass::SLT: case CondClass::FLU: nv(); break;
        case CondClass::SGT: case CondClass::FGT: nv(); eval(Z); op(I32Or); op(I32Eqz); break;
        case CondClass::SLE: case CondClass::FLEU: nv(); eval(Z); op(I32Or); break;
        case CondClass::AL: i32(1); break;
        default: fail("condition"); i32(0);
        }
    }
    void compare(CondClass cc, OrderedNodeWrapper a, OrderedNodeWrapper b, OpSize size) {
        const bool w = size == OpSize::i64Bit;
        if (GetRegClass(ir.GetOp<IROp_Header>(a)->Op) == RegClass::FPR || val(a).t == V128) {
            Flag save[4]; std::copy(cur, cur + 4, save);
            fcmp(a, b, w);
            cond(cc);
            std::copy(save, save + 4, cur);
            return;
        }
        if (cc == CondClass::TSTZ || cc == CondClass::TSTNZ) {
            uint64_t k = val(b).c;
            g(a, k >= 32); imm(k >= 32, uint64_t(1) << k); op(k >= 32 ? I64And : I32And);
            if (k >= 32) { op(I64Eqz); if (cc == CondClass::TSTNZ) op(I32Eqz); }
            else { op(I32Eqz); if (cc == CondClass::TSTNZ) op(I32Eqz); }
            return;
        }
        uint8_t o = I32Eq;
        switch (cc) {
        case CondClass::EQ: o = I32Eq; break;
        case CondClass::NEQ: o = I32Ne; break;
        case CondClass::UGE: o = I32GeU; break;
        case CondClass::ULT: o = I32LtU; break;
        case CondClass::UGT: o = I32GtU; break;
        case CondClass::ULE: o = I32LeU; break;
        case CondClass::SGE: o = I32GeS; break;
        case CondClass::SLT: o = I32LtS; break;
        case CondClass::SGT: o = I32GtS; break;
        case CondClass::SLE: o = I32LeS; break;
        case CondClass::MI: g(a, w); g(b, w); op(w ? I64Sub : I32Sub); imm(w, 0); op(w ? I64LtS : I32LtS); return;
        case CondClass::PL: g(a, w); g(b, w); op(w ? I64Sub : I32Sub); imm(w, 0); op(w ? I64GeS : I32GeS); return;
        default: fail("comparison");
        }
        g(a, w); g(b, w); op(w ? uint8_t(o - I32Eq + I64Eq) : o);
    }
    void fcmp(OrderedNodeWrapper a, OrderedNodeWrapper b, bool w) {
        Val x = val(a), y = val(b);
        const uint8_t bits = w ? 64 : 32;
        cur[N] = {Flag::FLt, x, y, {}, bits};
        cur[Z] = {Flag::FEq, x, y, {}, bits};
        cur[C] = {Flag::FNlt, x, y, {}, bits};
        cur[V] = {Flag::FUno, x, y, {}, bits};
    }

    // Memory.
    void address(OrderedNodeWrapper a, OrderedNodeWrapper off, MemOffsetType, uint8_t scale) {
        g32(a);
        if (off.IsInvalid()) return;
        uint64_t k;
        if (constant(off, k)) { if (k) { i32(uint32_t(k)); op(I32Add); } return; }
        g32(off);
        if (scale > 1) { i32(__builtin_ctz(scale)); op(I32Shl); }
        op(I32Add);
    }
    void fence() { if (!ordered && !walks[here]) { c.u8(0xfe); c.u8(3); c.u8(0); } ordered = true; }
    void load(unsigned size, bool fpr, uint32_t offset = 0) { // address on the stack
        ordered = false;
        if (fpr) {
            switch (size) {
            case 1: case 2: f.mem(size == 1 ? I32Load8U : I32Load16U, offset); { auto t = local(I32); set(t); v128(0, 0); get(t); lane(28, 0); } break;
            case 4: smem(92, offset); break;
            case 8: smem(93, offset); break;
            case 16: smem(0, offset); break;
            case 10: {
                auto t = local(I32); set(t);
                get(t); smem(93, offset); get(t); f.mem(I32Load16U, offset + 8); lane(26, 4);
                break;
            }
            default: fail("vector load size");
            }
            return;
        }
        switch (size) {
        case 1: f.mem(I32Load8U, offset); break;
        case 2: f.mem(I32Load16U, offset); break;
        case 4: f.mem(I32Load, offset); break;
        case 8: f.mem(I64Load, offset); break;
        default: fail("load size");
        }
    }
    void raw(unsigned size, bool fpr, uint32_t offset = 0) { // address and value on the stack
        ordered = false;
        if (fpr) {
            switch (size) {
            case 1: smem(88, offset); c.u8(0); break;
            case 2: smem(89, offset); c.u8(0); break;
            case 4: smem(90, offset); c.u8(0); break;
            case 8: smem(91, offset); c.u8(0); break;
            case 16: smem(11, offset); break;
            default: fail("vector store size");
            }
            return;
        }
        switch (size) {
        case 1: f.mem(I32Store8, offset); break;
        case 2: f.mem(I32Store16, offset); break;
        case 4: f.mem(I32Store, offset); break;
        case 8: f.mem(I64Store, offset); break;
        default: fail("store size");
        }
    }
    // Tells the runtime before a clean 16 KB unit changes. That holds until the thread leaves guest code, so a block's stores near each other need one check.
    void check(uint32_t addr, int32_t low, int32_t high) { // from low to high behind the address, at most a unit
        if (!m.opt.storeMap) return;
        const auto at = [&](int32_t n) { get(addr); if (n) { i32(uint32_t(n)); op(I32Add); } };
        const auto state = [&](int32_t n) { at(n); i32(14); op(I32ShrU); i32(m.opt.storeMap); op(I32Add); f.mem(I32Load8U, 0); }; // WebKit is slow with an offset this large
        state(low);
        if (high - low > 1) { state(high - 1); op(I32Or); }
        op(If); c.u8(0x40);
        at(low); i32(uint32_t(high - low)); call("dirty", {I32, I32}, {});
        op(End);
    }
    struct Near { bool first; int32_t low, high; }; // what the first store of a group checks, from its address
    std::unordered_map<uint32_t, Near> stores; // of this block, by node
    const Near *group = nullptr;
    void plan(Ref block);
    // Follows registers and constants through a block.
    struct Place { uint64_t root; int64_t at; }; // the value of a register when the block began, a number or another value, and what was added to it
    static constexpr uint64_t kRegister = 1ull << 32, kNumber = 2ull << 32;
    struct Follow {
        const Emitter &e;
        std::unordered_map<uint32_t, Place> known;
        std::unordered_map<uint64_t, std::pair<Place, Place>> sums; // values that are the sum of two others
        Place registers[32];
        explicit Follow(const Emitter &e) : e(e) { for (unsigned i = 0; i < 32; i++) registers[i] = {kRegister + i, 0}; }
        bool number(OrderedNodeWrapper a, int64_t &v) const;
        Place of(OrderedNodeWrapper a) const;
        void step(Ref node, const IROp_Header *h);
    };
    // Blocks that jump to themselves and whose memory accesses all move on each time, as in a copy written as a loop. FEX does not order the accesses of
    // rep movs among each other either, and a barrier for each byte is slow. The loop is ordered as a whole, by fences where it is entered and left.
    std::vector<bool> walks;
    bool walking(Ref block) const;
    void barrier() { c.u8(0xfe); c.u8(3); c.u8(0); }
    // Stores a value; the address is on the stack.
    bool toState(OrderedNodeWrapper addr) const { return ir.GetOp<IROp_Header>(addr)->Op == OP_FORMCONTEXTADDRESS; } // the CPU state is no guest memory
    void store(unsigned size, const Val &v, uint32_t offset = 0, bool own = false) {
        const bool fpr = v.t == V128;
        if (group && !group->first) own = true;
        if ((m.opt.storeMap && !own) || size == 10) {
            auto a = local(I32);
            if (offset) { i32(offset); op(I32Add); offset = 0; }
            set(a);
            if (!own) group ? check(a, group->low, group->high) : check(a, 0, size);
            if (size == 10) {
                get(a); get(v.l); raw(8, true);
                get(a); get(v.l); smem(89, 8); c.u8(4);
                return;
            }
            get(a);
        }
        if (fpr && v.wide == size) {
            get(v.bare); f.mem(size == 8 ? F64Store : F32Store, offset);
            ordered = false;
            return;
        }
        if (fpr) get(v.l); else push(v, size == 8);
        raw(size, fpr, offset);
    }
    void atomic(uint8_t o, unsigned size) {
        ordered = false;
        c.u8(0xfe); c.u8(o); c.uleb(__builtin_ctz(size)); c.uleb(0);
    }
    // Locked operations trap on unaligned addresses in WebAssembly, so those go to a helper.
    void rmw(Ref node, const IROp_Header *h, uint8_t base, int kind, OrderedNodeWrapper addr, std::vector<Val> args) {
        const unsigned size = OpSizeToSize(h->Size);
        const bool w = size == 8;
        const uint8_t t = w ? I64 : I32;
        const uint8_t code = base + (size == 4 ? 0 : size == 8 ? 1 : size == 1 ? 2 : 3);
        auto a = local(I32);
        g32(addr); set(a);
        check(a, 0, size);
        auto r = local(t);
        auto value = [&](const Val &v) {
            push(v, w);
            if (size < 4) { i32((1u << (size * 8)) - 1); op(I32And); }
        };
        if (size > 1) {
            get(a); i32(size - 1); op(I32And); op(If); c.u8(0x40);
            get(a); push(args[0], true);
            if (args.size() > 1) push(args[1], true); else i64(0);
            i32(kind); i32(size);
            call("unaligned", {I32, I64, I64, I32, I32}, {I64});
            if (!w) op(I32WrapI64);
            set(r);
            op(Else);
        }
        get(a);
        for (auto &v : args) value(v);
        atomic(code, size);
        set(r);
        if (size > 1) op(End);
        if (node) { get(r); def(ir.GetID(node).Value, t); }
    }

    // Vector building blocks.
    static int e(unsigned size) { return size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3; }
    void z64() { v128(~0ull, 0); simd(78); } // clears the upper half
    void done(Ref node, unsigned reg) { if (reg == 8) z64(); def(ir.GetID(node).Value, V128); }
    void splatInt(unsigned size) { simd(15 + e(size)); }
    void neg(unsigned size) { static const uint8_t o[] = {97, 129, 161, 193}; c.u8(0xfd); c.uleb(o[e(size)]); }
    void extract(unsigned size, uint8_t l) { // unsigned lane as i32, or i64
        static const uint8_t o[] = {22, 25, 27, 29};
        lane(o[e(size)], l);
    }
    void insert(unsigned size, uint8_t l) {
        static const uint8_t o[] = {23, 26, 28, 30};
        lane(o[e(size)], l);
    }
    uint32_t held(uint8_t t) { auto l = local(t); set(l); return l; }
    void fconst(bool w, double v) {
        if (w) { uint64_t u; memcpy(&u, &v, 8); c.u8(0x44); for (int i = 0; i < 8; i++) c.u8(uint8_t(u >> 8 * i)); }
        else { float s = float(v); uint32_t u; memcpy(&u, &s, 4); c.u8(0x43); for (int i = 0; i < 4; i++) c.u8(uint8_t(u >> 8 * i)); }
    }
    void inRange() { // whether a double is a normal number
        op(I64ReinterpretF64); i64(1); op(I64Shl); i64(1ull << 53); op(I64Sub); i64(0x7feull << 53); op(I64LtU);
    }
    void roundVec(bool w, RoundMode mode) { // vector on the stack
        static const uint8_t s[] = {106, 104, 103, 105}, d[] = {148, 117, 116, 122};
        if (mode != RoundMode::Host) return simd((w ? d : s)[int(mode)]);
        auto t = held(V128);
        f.state(); f.mem(I32Load, EXTRA(rounding)); i32(3); op(I32And);
        op(If); c.u8(V128);
        get(t); f.state(); f.mem(I32Load, EXTRA(rounding)); i32(3); op(I32And); call(w ? "round64" : "round32", {V128, I32}, {V128});
        op(Else);
        get(t); simd((w ? d : s)[0]);
        op(End);
    }
    // Applies the shift in a scalar i32 with ARM's or x86's out-of-range rule: too large gives 0 or the sign.
    void shiftBy(uint32_t v, uint32_t amount, unsigned size, int kind) { // kind 0 shl, 1 shr_u, 2 shr_s
        static const uint8_t o[4][3] = {{107, 109, 108}, {139, 141, 140}, {171, 173, 172}, {203, 205, 204}};
        const unsigned bits = size * 8;
        get(v); get(amount);
        if (kind == 2) { i32(bits - 1); get(amount); i32(bits - 1); op(I32LtU); op(SelectOp); simd(o[e(size)][2]); return; }
        simd(o[e(size)][kind]);
        v128(0, 0); get(amount); i32(bits); op(I32LtU); op(SelectOp);
    }
    void shiftImm(OrderedNodeWrapper v, unsigned amount, unsigned size, int kind) {
        static const uint8_t o[4][3] = {{107, 109, 108}, {139, 141, 140}, {171, 173, 172}, {203, 205, 204}};
        const unsigned bits = size * 8;
        if (amount >= bits) { if (kind != 2) return v128(0, 0); amount = bits - 1; }
        vec(v);
        if (amount) { i32(amount); simd(o[e(size)][kind]); }
    }
    void perLane(unsigned reg, unsigned size, const std::function<void(uint8_t)> &fn) { // slow path for rare shapes
        auto r = local(V128);
        v128(0, 0); set(r);
        for (unsigned i = 0; i < reg / size; i++) { get(r); fn(uint8_t(i)); insert(size, uint8_t(i)); set(r); }
        get(r);
    }

    // Control flow.
    void loadXmm() {
        for (int i = 0; i < 16; i++) if (xmmUsed >> i & 1) { f.state(); smem(0, offsetof(State, xmm) + i * 16); set(xl[i]); }
    }
    void loadFlags() {
        for (int i = 0; i < 4; i++) { get(f.nzcv()); i32(31 - i); op(I32ShrU); if (i) { i32(1); op(I32And); } set(fl[i]); }
    }
    void saveXmm() {
        for (int i = 0; i < 16; i++) if (xmmStored >> i & 1) { f.state(); get(xl[i]); smem(11, offsetof(State, xmm) + i * 16); }
    }
    // To the one place at the end of the function that saves the registers. inside: blocks around this one that nest does not count.
    void leave(uint32_t reason, unsigned inside = 0) {
        pack(); set(f.nzcv());
        i32(reason); set(pcLocal);
        op(Br); label(kLeave, inside);
        ended = leaves = true;
    }
    void leaving() {
        saveXmm();
        f.spillInts();
        f.state(); get(f.nzcv()); f.mem(I32Store, kNZCV);
        f.state(); get(pcLocal); f.mem(I32Store, EXTRA(reason));
    }
    void rip(const Val &v) {
        f.state(); push(v, true); f.mem(I64Store, offsetof(State, rip));
    }
    bool stale = false; // the next exit reports changed code
    // A call whose return address is a block of this region. The callee leaves the registers in the state, as every exit does, and tells where to go on.
    // When that is not here, this function returns too, down to the one that waits for the address or to enter().
    void callAndGoOn(const Val &v, bool direct, uint32_t ordinal, uint64_t back, unsigned block) {
        const uint32_t depth = local(I32), flags = local(I32);
        pack(); set(flags);
        f.state(); f.mem(I32Load, EXTRA(depth)); tee(depth); i32(kDepth); op(I32LtU);
        op(If); c.u8(0x40);
        f.state(); get(depth); i32(1); op(I32Add); f.mem(I32Store, EXTRA(depth));
        for (unsigned i = 0; i < f.regs() + 2; i++) get(i);
        get(flags);
        if (direct) c.jump(ordinal, is64, Call);
        else { push(v, is64); c.fn(Call, false, kThrough); }
        f.state(); get(depth); f.mem(I32Store, EXTRA(depth));
        f.state(); f.mem(I32Load, EXTRA(reason)); f.state(); f.mem(I32Load, EXTRA(poll)); op(I32Or);
        f.state(); f.mem(I64Load, offsetof(State, rip)); i64(back); op(I64Ne); op(I32Or);
        op(If); c.u8(0x40); op(Return); op(End);
        f.loadInts();
        for (unsigned i = f.params(); i--;) set(i);
        loadXmm();
        loadFlags();
        i32(block); set(pcLocal);
        op(Br); label(kDispatch, 1);
        op(End);
        for (unsigned i = 0; i < f.regs() + 2; i++) get(i);
        get(flags);
    }
    void exitTo(const IROp_ExitFunction *exit) {
        const auto to = exit->NewRIP;
        Val v = val(to);
        if (stale) { stale = false; rip(v); return leave(Stale); }
        if (exit->Hint == BranchHint::Return) { rip(v); return leave(Continue); }
        const bool direct = v.k;
        uint32_t ordinal = direct ? m.target(is64 ? v.c : uint32_t(v.c)) : 0;
        if (direct && ordinal <= m.index[pc]) { // a possible loop: let the runtime in when it asks
            f.state(); f.mem(I32Load, EXTRA(poll));
            op(If); c.u8(0x40);
            rip(v);
            leave(Continue, 1);
            op(End);
        }
        saveXmm();
        const auto here = [&] {
            uint64_t back;
            if (exit->Hint != BranchHint::Call || exit->CallReturnAddress.IsInvalid() || !constant(exit->CallReturnAddress, back)) return false;
            if (!is64) back = uint32_t(back);
            for (auto [at, block] : returns) if (at == back) { callAndGoOn(v, direct, ordinal, back, block); return true; }
            return false;
        };
        if (!here()) {
            for (unsigned i = 0; i < f.regs() + 2; i++) get(i);
            pack();
        }
        if (direct) c.jump(ordinal, is64);
        else { push(v, is64); c.fn(ReturnCall, false, 0); }
        ended = true;
    }
    uint64_t start(const IROp_CodeBlock *b) const { // a block may be before the region's entry
        const uint64_t at = pc + int64_t(int32_t(b->GuestEntryOffset));
        return is64 ? at : uint32_t(at);
    }
    void jump(OrderedNodeWrapper block) {
        unsigned to = order.at(block.ID().Value);
        if (to != here && (walks[to] || walks[here])) barrier();
        if (to > here) { op(Br); label(int(to)); return; }
        const int back = loopEnd[to] >= int(here) ? ~int(to) : kDispatch;
        if (back == kDispatch) { i32(to); set(pcLocal); }
        const auto *b = ir.GetOp<IROp_CodeBlock>(block);
        if (!b->GuestEntryOffset && !b->EntryPoint && to) { // FEX's own loop inside one instruction: it ends, and has no address to go on from
            op(Br); label(back);
            return;
        }
        // A loop inside the region polls too.
        f.state(); f.mem(I32Load, EXTRA(poll)); op(I32Eqz); op(BrIf); label(back);
        Val at; at.k = true; at.t = I64;
        at.c = start(b);
        rip(at);
        Flag save[4]; std::copy(cur, cur + 4, save);
        leave(Continue);
        std::copy(save, save + 4, cur);
    }

    void leaveAt(uint64_t at, uint32_t reason) { // with the condition on the stack
        op(If); c.u8(0x40);
        rip({I64, 0, true, at});
        leave(reason, 1);
        op(End);
        ended = false;
    }
    void begin(const IROp_CodeBlock *b) { // a guest block, whose code may have changed
        if (here && !b->GuestEntryOffset && !b->EntryPoint) return;
        const uint64_t at = start(b);
        if (checks.count) {
            m.counts = true;
            op(GlobalGet); c.uleb(2); i32(1); op(I32Add); op(GlobalSet); c.uleb(2);
            op(GlobalGet); c.uleb(2); i32(m.opt.warm); op(I32GtU);
            leaveAt(at, Warm);
        }
        const auto it = checks.blocks.find(at);
        if (it == checks.blocks.end()) return;
        const auto &bytes = it->second;
        const auto want = [&](size_t from, unsigned n) { uint64_t v = 0; memcpy(&v, bytes.data() + from, n); return v; };
        const size_t n = bytes.size();
        if (n >= 16) {
            for (size_t i = 0;; i += 16) {
                const size_t from = std::min(i, n - 16); // the last one overlaps
                i32(uint32_t(at)); smem(0, uint32_t(from)); v128(want(from, 8), want(from + 8, 8)); simd(81);
                if (i) simd(80);
                if (from + 16 == n) break;
            }
            simd(83);
        } else {
            size_t from = 0;
            for (unsigned part : {8, 4, 2, 1}) {
                if (!(n & part)) continue;
                i32(uint32_t(at)); load(part, false, uint32_t(from)); imm(part == 8, want(from, part)); op(part == 8 ? I64Ne : I32Ne);
                if (from) op(I32Or);
                from += part;
            }
        }
        leaveAt(at, Stale);
    }

    void visit(Ref node, const IROp_Header *h);
    bool scalarOps(Ref node, const IROp_Header *h);
    bool memoryOps(Ref node, const IROp_Header *h);
    bool vectorOps(Ref node, const IROp_Header *h);
    bool helperOps(Ref node, const IROp_Header *h);
    bool x87Ops(Ref node, const IROp_Header *h);
    void wide(uint32_t id);
    uint32_t dbl(OrderedNodeWrapper a);
    void both(OrderedNodeWrapper a);
    void usual();
    void contextChanged(uint32_t offset, uint32_t size);
    void scan();
};

#include "ops_scalar.inc"
#include "ops_memory.inc"
#include "ops_vector.inc"
#include "ops_x87.inc"

void Emitter::visit(Ref node, const IROp_Header *h) {
    if (x87Ops(node, h) || scalarOps(node, h) || memoryOps(node, h) || vectorOps(node, h) || helperOps(node, h)) return;
    fail(std::string(GetName(h->Op)).c_str());
}

// Which loops can be loops of WebAssembly: those entered at their first block only.
void Emitter::findLoops(const std::vector<std::pair<unsigned, unsigned>> &jumps) {
    std::vector<int> last(blocks, -1);
    for (auto [from, to] : jumps) if (to <= from) last[to] = std::max(last[to], int(from));
    for (bool again = true; again;) { // one that begins in another ends in it
        again = false;
        for (unsigned a = 0; a < blocks; a++) for (int b = int(a) + 1; b <= last[a]; b++) if (last[b] > last[a]) { last[a] = last[b]; again = true; }
    }
    std::vector<bool> dispatched(blocks); // blocks that the dispatcher goes to
    for (auto [at, block] : returns) dispatched[block] = true;
    for (bool again = true; again;) {
        again = false;
        for (unsigned a = 0; a < blocks; a++) {
            if (last[a] < 0) continue;
            const auto inside = [&](unsigned b) { return b > a && int(b) <= last[a]; };
            bool good = std::none_of(jumps.begin(), jumps.end(), [&](auto j) { return inside(j.second) && !inside(j.first) && j.first != a; });
            for (unsigned b = a + 1; good && int(b) <= last[a]; b++) good = !dispatched[b];
            if (!good) { last[a] = -1; dispatched[a] = again = true; }
        }
    }
    loopEnd = last;
    level.assign(blocks, -1);
    for (unsigned a = 0; a < blocks; a++) { // inner ones come later and win
        if (last[a] < 0) continue;
        for (int b = int(a) + 1; b <= last[a]; b++) level[b] = int(a);
    }
}

void Emitter::scan() {
    std::vector<std::pair<unsigned, uint32_t>> goes;
    for (auto [block, header] : ir.GetBlocks()) {
        const auto *b = header->C<IROp_CodeBlock>();
        if (blocks && b->EntryPoint) returns.emplace_back(start(b), blocks);
        order[ir.GetID(block).Value] = blocks++;
        for (auto [node, h] : ir.GetCode(block)) {
            if (h->Op == OP_JUMP || h->Op == OP_CONDJUMP) looped = true;
            if (h->Op == OP_JUMP) goes.emplace_back(blocks - 1, h->C<IROp_Jump>()->TargetBlock.ID().Value);
            else if (h->Op == OP_CONDJUMP) for (auto to : {h->C<IROp_CondJump>()->TrueBlock, h->C<IROp_CondJump>()->FalseBlock}) goes.emplace_back(blocks - 1, to.ID().Value);
            if (h->Op == OP_LOADREGISTER) {
                auto o = h->C<IROp_LoadRegister>();
                if (o->Class == RegClass::FPR) xmmUsed |= 1u << o->Reg;
            } else if (h->Op == OP_STOREREGISTER) {
                PhysicalRegister r(node);
                if (r.AsRegClass() == RegClass::FPRFixed) xmmStored |= 1u << r.Reg;
            }
        }
    }
    xmmUsed |= xmmStored;
    looped |= blocks > 1;
    std::vector<std::pair<unsigned, unsigned>> jumps;
    for (auto [from, to] : goes) jumps.emplace_back(from, order.at(to));
    findLoops(jumps);
    for (auto [block, header] : ir.GetBlocks()) walks.push_back(!walks.empty() && !header->C<IROp_CodeBlock>()->EntryPoint && walking(block));
}

bool Emitter::Follow::number(OrderedNodeWrapper a, int64_t &v) const {
    if (a.IsInvalid()) { v = 0; return true; }
    const auto *o = e.ir.GetOp<IROp_Header>(a);
    if (o->Op == OP_INLINECONSTANT) v = int64_t(o->C<IROp_InlineConstant>()->Constant);
    else if (o->Op == OP_CONSTANT) v = int64_t(o->C<IROp_Constant>()->Constant);
    else return false;
    if (!e.is64) v = int32_t(v);
    return true;
}
Emitter::Place Emitter::Follow::of(OrderedNodeWrapper a) const {
    int64_t v;
    if (number(a, v)) return {kNumber, v};
    const auto it = known.find(a.ID().Value);
    return it != known.end() ? it->second : Place{a.ID().Value, 0};
}
void Emitter::Follow::step(Ref node, const IROp_Header *h) {
    const uint32_t id = e.ir.GetID(node).Value;
    int64_t v;
    switch (h->Op) {
    case OP_LOADREGISTER: { auto o = h->C<IROp_LoadRegister>(); if (o->Class == RegClass::GPR && o->Reg < e.f.regs()) known[id] = registers[o->Reg]; break; }
    case OP_STOREREGISTER: { PhysicalRegister r(node); if (r.AsRegClass() == RegClass::GPRFixed && r.Reg < e.f.regs()) registers[r.Reg] = of(h->Args[0]); break; }
    case OP_COPY: case OP_RMWHANDLE: known[id] = of(h->Args[0]); break;
    case OP_ADD: case OP_ADDWITHFLAGS: case OP_SUB: case OP_SUBWITHFLAGS:
        if (OpSizeToSize(h->Size) != (e.is64 ? 8 : 4)) break;
        if (h->Op == OP_ADD && !number(h->Args[1], v)) sums[id] = {of(h->Args[0]), of(h->Args[1])};
        else if (number(h->Args[1], v)) { const Place p = of(h->Args[0]); known[id] = {p.root, p.at + (h->Op == OP_ADD || h->Op == OP_ADDWITHFLAGS ? v : -v)}; }
        break;
    case OP_ADDSHIFT: sums[id] = {of(h->Args[0]), of(h->Args[1])}; break;
    case OP_PUSH: { auto o = h->C<IROp_Push>(); const Place p = of(o->Addr); known[id] = {p.root, p.at - OpSizeToSize(o->ValueSize)}; break; }
    case OP_POP: { auto o = h->C<IROp_Pop>(); const Place p = of(o->InoutAddr); known[o->InoutAddr.ID().Value] = {p.root, p.at + OpSizeToSize(o->Size)}; break; }
    default: break;
    }
}

bool Emitter::walking(Ref block) const {
    Follow follow(*this);
    std::vector<std::pair<Place, Place>> accesses; // address and offset
    bool again = false;
    for (auto [node, h] : ir.GetCode(block)) {
        follow.step(node, h);
        switch (h->Op) {
        case OP_LOADMEMTSO: { auto o = h->C<IROp_LoadMem>(); accesses.emplace_back(follow.of(o->Addr), follow.of(o->Offset)); break; }
        case OP_STOREMEMTSO: { auto o = h->C<IROp_StoreMem>(); accesses.emplace_back(follow.of(o->Addr), follow.of(o->Offset)); break; }
        case OP_CONDJUMP: { auto o = h->C<IROp_CondJump>(); again = o->TrueBlock.ID() == ir.GetID(block) || o->FalseBlock.ID() == ir.GetID(block); break; }
        case OP_FENCE: case OP_CAS: case OP_CASPAIR: case OP_ATOMICSWAP: case OP_ATOMICFETCHADD: case OP_ATOMICFETCHSUB: case OP_ATOMICFETCHAND: case OP_ATOMICFETCHOR:
        case OP_ATOMICFETCHXOR: case OP_ATOMICFETCHCLR: case OP_ATOMICFETCHNEG: case OP_SYSCALL: case OP_THUNK: case OP_BREAK: return false;
        default: break;
        }
    }
    if (!again || accesses.empty()) return false;
    // Of two parts one has to move: a loop that waits for another thread reads the same place.
    const std::function<bool(const Place &)> moves = [&](const Place &p) {
        if (const auto sum = follow.sums.find(p.root); sum != follow.sums.end()) return moves(sum->second.first) != moves(sum->second.second);
        if (p.root < kRegister || p.root >= kNumber) return false;
        const Place &end = follow.registers[p.root - kRegister];
        return end.root == p.root && end.at;
    };
    return std::all_of(accesses.begin(), accesses.end(), [&](const auto &a) { return moves(a.first) != moves(a.second); });
}

// Sees which stores of a block are near each other.
void Emitter::plan(Ref block) {
    stores.clear();
    if (!m.opt.storeMap) return;
    struct Group { uint64_t root; int64_t low, high, from; uint32_t first; };
    std::vector<Group> groups;
    Follow follow(*this);
    const auto store = [&](uint32_t id, Place p, unsigned size) {
        for (auto &g : groups) {
            const int64_t low = std::min(g.low, p.at), high = std::max(g.high, p.at + size);
            if (g.root != p.root || high - low > 16384) continue;
            g.low = low; g.high = high;
            stores[id] = {};
            return;
        }
        groups.push_back({p.root, p.at, p.at + size, p.at, id});
        stores[id] = {true};
    };
    for (auto [node, h] : ir.GetCode(block)) {
        const uint32_t id = ir.GetID(node).Value;
        const unsigned size = OpSizeToSize(h->Size);
        int64_t v;
        follow.step(node, h);
        switch (h->Op) {
        case OP_PUSH: store(id, follow.known[id], OpSizeToSize(h->C<IROp_Push>()->ValueSize)); break;
        case OP_STOREMEM: case OP_STOREMEMTSO: {
            auto o = h->C<IROp_StoreMem>();
            if (toState(o->Addr) || !follow.number(o->Offset, v)) break;
            const Place p = follow.of(o->Addr);
            store(id, {p.root, p.at + v}, size);
            break;
        }
        default: break;
        }
    }
    for (auto &g : groups) stores[g.first] = {true, int32_t(g.low - g.from), int32_t(g.high - g.from)};
}

bool Emitter::run(Bytes &out, std::vector<Reloc> &relocs) {
    vals.resize(ir.GetSSACount());
    pcLocal = f.params(); // the last parameter: the block to begin with
    locals = f.params() + 1;
    scan();
    for (auto &l : fl) l = local(I32);
    for (int i = 0; i < 16; i++) if (xmmUsed >> i & 1) xl[i] = local(V128);
    loadXmm();
    loadFlags();
    open(kLeave);
    if (looped) {
        op(Loop); c.u8(0x40); labels.push_back(kDispatch);
        openLevel(-1, 0, blocks - 1);
        get(pcLocal); op(BrTable); c.uleb(blocks - 1);
        for (unsigned i = 0; i < blocks; i++) label(level[i] < 0 ? int(i) : 0); // nothing goes to the middle of a loop
    }
    for (auto &p : pool) p = {};
    for (auto [block, header] : ir.GetBlocks()) {
        for (auto &p : pool) p.used = 0;
        if (looped) {
            while (labels.back() < 0 && loopEnd[~labels.back()] < int(here)) close();
            close(); // the label of this block
            if (loopEnd[here] >= 0) { open(~int(here)); openLevel(int(here), here + 1, unsigned(loopEnd[here])); }
        }
        std::fill(vals.begin(), vals.end(), Val{});
        x87.clear();
        for (auto &x : xv) x = {};
        for (auto &x : cur) x = {};
        ended = ordered = false;
        precise = 0;
        begin(header->C<IROp_CodeBlock>());
        plan(block);
        for (auto [node, h] : ir.GetCode(block)) {
            if (ended) break;
            const auto n = stores.find(ir.GetID(node).Value);
            group = n == stores.end() ? nullptr : &n->second;
            visit(node, h);
            if (!m.error.empty()) {
                m.error += " at " + std::string(GetName(h->Op));
                return false;
            }
        }
        if (!ended) op(Unreachable);
        here++;
    }
    while (labels.size() > 1) { close(); op(Unreachable); }
    close();
    if (leaves) leaving(); else op(Unreachable);
    op(End);
    Bytes body;
    body.uleb(decl.size());
    for (auto [n, t] : decl) { body.uleb(n); body.u8(t); }
    const size_t shift = body.size();
    body.append(c);
    out = std::move(body);
    relocs = std::move(c.relocs);
    for (auto &r : relocs) r.at += shift;
    return true;
}

uint32_t Module::type(const FuncType &t) {
    for (size_t i = 0; i < types.size(); i++) if (types[i] == t) return uint32_t(i);
    types.push_back(t);
    return uint32_t(types.size() - 1);
}
uint32_t Module::import(const std::string &name, const FuncType &t) {
    for (size_t i = 0; i < imports.size(); i++) if (imports[i].first == name) return uint32_t(i);
    imports.push_back({name, type(t)});
    return uint32_t(imports.size() - 1);
}
FuncType Module::blockType() const {
    FuncType t;
    t.params.assign(opt.is64 ? 16 : 8, opt.is64 ? I64 : I32);
    t.params.insert(t.params.end(), {I32, I32, I32, I32});
    return t;
}
uint32_t Module::target(uint64_t pc) {
    auto [it, added] = index.try_emplace(pc, uint32_t(pcs.size() + 1));
    if (added) pcs.push_back(pc);
    return it->second;
}
bool Module::next(uint64_t &pc, const std::function<bool(uint64_t)> &elsewhere) {
    while (cursor && cursor < pcs.size() && (ways.contains(pcs[cursor]) || (elsewhere && elsewhere(pcs[cursor])))) cursor++;
    if (cursor >= pcs.size()) return false;
    pc = pcs[cursor];
    return true;
}

static void enterWay(Frame &f, uint32_t type, const std::function<void()> &way, uint8_t how) { // the registers are on the stack
    way(); f.i32(kSlotBits); f.op(I32ShrU);
    way(); f.i32((1u << kSlotBits) - 1); f.op(I32And);
    f.op(how); f.c.uleb(type); f.c.uleb(0);
}
// Leaves the entry of the lookup table for a pc in a local, and whether it is that pc's on the stack.
static void find(Frame &f, const std::function<void()> &pc, uint32_t entry) {
    f.state(); f.mem(I32Load, EXTRA(lookup));
    pc(); pc(); f.i32(kLookupBits); f.op(I32ShrU); f.op(I32Xor); f.i32((1u << kLookupBits) - 1); f.op(I32And);
    f.i32(3); f.op(I32Shl); f.op(I32Add);
    f.mem(I64Load, 0); f.tee(entry); f.op(I32WrapI64); pc(); f.op(I32Eq);
    f.get(entry); f.i64(32); f.op(I64ShrU); f.op(I64Eqz); f.op(I32Eqz); f.op(I32And);
}
// Looks the target up; without a translation it stores the registers and returns to the runtime. how: CallIndirect for calls, which WebKit does faster than a jump.
static void lookup(Code &c, bool is64, uint32_t type, uint8_t how) {
    Frame f{c, is64};
    const uint32_t to = f.params(), entry = to + 1;
    auto pc = [&] { f.get(to); if (is64) f.op(I32WrapI64); };
    c.uleb(1); c.uleb(1); c.u8(I64);
    f.state(); f.mem(I32Load, EXTRA(poll)); f.op(I32Eqz);
    f.op(If); c.u8(0x40);
    find(f, pc, entry);
    f.op(If); c.u8(0x40);
    for (unsigned i = 0; i < f.params(); i++) f.get(i);
    enterWay(f, type, [&] { f.get(entry); f.i64(32); f.op(I64ShrU); f.op(I32WrapI64); }, how);
    if (how == CallIndirect) f.op(Return);
    f.op(End);
    f.op(End);
    f.spillInts();
    f.state(); f.get(f.nzcv()); f.mem(I32Store, kNZCV);
    f.state(); f.get(to); if (!is64) f.op(I64ExtendI32U); f.mem(I64Store, offsetof(State, rip));
    f.reason(Continue);
    f.op(End);
}

void Module::add(uint64_t pc, const IRListView &ir, const Checks &checks) {
    Emitter e(*this, pc, ir, checks);
    Body b;
    if (!e.run(b.code, b.relocs)) return;
    if (e.blocks >> (32 - kSlotBits)) { error = "too many blocks"; return; }
    const auto way = [&](uint64_t to, uint32_t block) { if (ways.try_emplace(to, Entry{uint32_t(cursor + 1), block}).second) done.push_back(to); };
    way(pc, 0);
    for (auto [to, block] : e.returns) way(to, block);
    bodies[cursor++] = std::move(b);
}

std::vector<uint8_t> Module::finish() {
    FuncType with = blockType();
    const uint32_t inner = type(with);
    with.params.back() = opt.is64 ? I64 : I32;
    const uint32_t indirect = type(with);
    const FuncType enterType{{I32}, {}};
    const uint32_t enter = type(enterType);
    std::vector<Body> all(1);
    {
        Code c;
        lookup(c, opt.is64, inner, ReturnCallIndirect);
        all[0].code = c;
    }
    std::map<uint32_t, uint32_t> number; // ordinal -> function
    for (auto &[i, b] : bodies) {
        number[uint32_t(i + 1)] = uint32_t(all.size());
        all.push_back(std::move(b));
    }
    const uint32_t made = uint32_t(all.size() - 1);
    Bytes out;
    for (uint64_t to : done) {
        const uint32_t v = (number[ways[to].ordinal] - 1) | ways[to].block << kSlotBits;
        for (int i = 0; i < 4; i++) out.u8(uint8_t(v >> 8 * i));
    }
    const uint32_t through = uint32_t(all.size());
    {
        Code c;
        lookup(c, opt.is64, inner, CallIndirect);
        all.emplace_back().code = c;
    }
    { // the way in from JavaScript
        Code c;
        Frame f{c, opt.is64};
        c.uleb(1); c.uleb(1); c.u8(I64);
        f.op(Loop); c.u8(0x40);
        f.state(); f.i32(0); f.mem(I32Store, EXTRA(depth));
        f.loadInts();
        enterWay(f, inner, [&] { f.get(0); }, CallIndirect);
        // A return that no caller waited for comes back here, for example after a system call. Go on when its target is known.
        f.state(); f.mem(I32Load, EXTRA(reason)); f.state(); f.mem(I32Load, EXTRA(poll)); f.op(I32Or); f.op(I32Eqz);
        f.op(If); c.u8(0x40);
        find(f, [&] { f.state(); f.mem(I32Load, offsetof(State, rip)); }, 1);
        f.op(If); c.u8(0x40);
        f.get(1); f.i64(32); f.op(I64ShrU); f.op(I32WrapI64); f.set(0);
        f.op(Br); c.uleb(2);
        f.op(End);
        f.op(End);
        f.op(End);
        f.op(End);
        Body b;
        b.code = c;
        all.push_back(std::move(b));
    }

    for (int b : {0, 0x61, 0x73, 0x6d, 1, 0, 0, 0}) out.u8(b);
    Bytes s;
    s.uleb(types.size());
    for (auto &t : types) {
        s.u8(0x60);
        s.uleb(t.params.size()); for (auto p : t.params) s.u8(p);
        s.uleb(t.results.size()); for (auto p : t.results) s.u8(p);
    }
    out.section(1, s);
    s.clear();
    s.uleb(imports.size() + 4);
    auto import = [&](const char *name, uint8_t kind) { s.name("e"); s.name(name); s.u8(kind); };
    import("m", 2); s.u8(3); s.uleb(65536); s.uleb(65536); // shared
    import("t", 1); s.u8(0x70); s.u8(0); s.uleb(1);
    import("s", 3); s.u8(I32); s.u8(0);
    import("b", 3); s.u8(I32); s.u8(0); // first table slot
    for (auto &[name, t] : imports) { s.name("h"); s.name(name); s.u8(0); s.uleb(t); }
    out.section(2, s);
    s.clear();
    s.uleb(all.size());
    s.uleb(indirect);
    for (size_t i = 0; i < made; i++) s.uleb(inner);
    s.uleb(indirect);
    s.uleb(enter);
    out.section(3, s);
    if (counts) {
        s.clear();
        s.uleb(1); s.u8(I32); s.u8(1); s.u8(I32Const); s.sleb(0); s.u8(End);
        out.section(6, s);
    }
    const uint32_t first = uint32_t(imports.size());
    s.clear();
    s.uleb(1); s.name("enter"); s.u8(0); s.uleb(first + all.size() - 1);
    out.section(7, s);
    s.clear();
    s.uleb(1); s.uleb(0); s.u8(GlobalGet); s.uleb(1); s.u8(End);
    s.uleb(made);
    for (size_t i = 0; i < made; i++) s.uleb(first + 1 + i);
    out.section(9, s);
    s.clear();
    s.uleb(all.size());
    for (auto &b : all) {
        for (auto &r : b.relocs) {
            const auto put = [&](size_t at, int64_t v, int n) { for (int i = 0; i < n; i++, v >>= 7) b.code[at + i] = uint8_t((v & 127) | (i < n - 1 ? 128 : 0)); };
            if (r.kind != Reloc::Jump) { put(r.at, r.kind == Reloc::Import ? r.id : first + (r.id == kThrough ? through : r.id), 5); continue; }
            const auto it = ways.find(pcs[r.id - 1]);
            const bool here = it != ways.end(), wide = opt.is64 && !here;
            b.code[r.at] = wide ? I64Const : I32Const;
            put(r.at + 1, here ? it->second.block : wide ? int64_t(pcs[r.id - 1]) : int32_t(pcs[r.id - 1]), wide ? 10 : 5);
            if (opt.is64 && here) for (int i = 6; i < 11; i++) b.code[r.at + i] = Nop;
            const size_t how = r.at + Code::jumpSize(opt.is64);
            put(how + 1, first + (here ? number[it->second.ordinal] : b.code[how] == Call ? through : 0), 5);
        }
        s.uleb(b.code.size());
        s.append(b.code);
    }
    out.section(10, s);
    return out;
}
}
