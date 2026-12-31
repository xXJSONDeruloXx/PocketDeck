// Vector operations. Values are 128-bit; a shorter register size clears the rest, as on ARM.
using Lanes = std::array<uint8_t, 16>;
static Lanes lanes(unsigned size, const std::function<unsigned(unsigned)> &from) { // element i comes from element from(i) of a:b
    Lanes s;
    for (unsigned i = 0; i < 16; i++) s[i] = uint8_t(from(i / size) * size + i % size) & 31;
    return s;
}

bool Emitter::vectorOps(Ref node, const IROp_Header *h) {
    const uint32_t id = ir.GetID(node).Value;
    const unsigned reg = OpSizeToSize(h->Size), size = OpSizeToSize(h->ElementSize);
    const bool w = size == 8;
    const int k = e(size);
    const unsigned count = size ? reg / size : 0;
    auto a = [&](int i) { return h->Args[i]; };
    auto finish = [&] {
        if (reg == 8) z64();
        else if (reg < 8) { v128((1ull << (reg * 8)) - 1, 0); simd(78); }
        def(id, V128);
        return true;
    };
    auto full = [&] { def(id, V128); return true; }; // widening fills the register whatever the size
    auto one = [&](uint32_t code) { vec(a(0)); simd(code); return finish(); };
    auto two = [&](uint32_t code) { vec(a(0)); vec(a(1)); simd(code); return finish(); };
    auto fp = [&](uint32_t s, uint32_t d) { return two(w ? d : s); };
    // Puts lane 0 of the vector on the stack into the vector below it.
    auto lane0 = [&](unsigned n) { lane(n == 8 ? 33 : 31, 0); lane(n == 8 ? 34 : 32, 0); return finish(); };
    auto bareDone = [&] { // the float on the stack goes into the first operand
        if (reg == 16) { defBare(id, w, val(a(0))); return true; }
        const auto x = held(w ? F64 : F32);
        vec(a(0)); get(x); lane(w ? 34 : 32, 0);
        return finish();
    };
    auto scalar = [&](uint32_t s, uint32_t d, bool swapped = false) {
        vec(a(0)); vec(a(swapped)); vec(a(!swapped)); simd(w ? d : s);
        return lane0(size);
    };
    auto bareOp = [&](uint8_t d, uint8_t s) {
        const auto x = bare(a(0), w), y = bare(a(1), w);
        get(x); get(y); op(w ? d : s);
        return bareDone();
    };
    auto mix = [&](OrderedNodeWrapper x, OrderedNodeWrapper y, const Lanes &s) { vec(x); vec(y); shuffle(s); return finish(); };
    auto half = [&](OrderedNodeWrapper v) { vec(v); vec(v); shuffle(lanes(8, [](unsigned) { return 1; })); };
    auto fcmpv = [&](FloatCompareOp o, OrderedNodeWrapper x, OrderedNodeWrapper y) {
        auto cmp = [&](OrderedNodeWrapper p, OrderedNodeWrapper q, uint32_t n) { vec(p); vec(q); simd((w ? 71 : 65) + n); };
        switch (o) {
        case FloatCompareOp::EQ: cmp(x, y, 0); break;
        case FloatCompareOp::NEQ: cmp(x, y, 1); break;
        case FloatCompareOp::LT: cmp(x, y, 2); break;
        case FloatCompareOp::LE: cmp(x, y, 4); break;
        case FloatCompareOp::UNO: cmp(x, x, 1); cmp(y, y, 1); simd(80); break;
        case FloatCompareOp::ORD: cmp(x, x, 0); cmp(y, y, 0); simd(78); break;
        }
    };
    static const uint8_t mulLowS[] = {156, 188, 220}, mulHighS[] = {157, 189, 221}, mulLowU[] = {158, 190, 222}, mulHighU[] = {159, 191, 223};
    static const uint8_t extLowS[] = {135, 167, 199}, extHighS[] = {136, 168, 200}, extLowU[] = {137, 169, 201}, extHighU[] = {138, 170, 202};
    static const uint8_t shl[] = {107, 139, 171, 203};
    auto variable = [&](int kind) { // per-lane shift amounts
        auto v = local(V128), n = local(V128);
        vec(a(0)); set(v); vec(a(1)); set(n);
        const unsigned bits = size * 8;
        const uint8_t t = w ? I64 : I32;
        perLane(reg, size, [&](uint8_t l) {
            get(v); extract(size, l);
            if (kind == 2 && size == 1) op(I32Extend8S);
            if (kind == 2 && size == 2) op(I32Extend16S);
            get(n); extract(size, l);
            auto s = held(t);
            auto x = held(t);
            get(x);
            if (kind == 2) { imm(w, bits - 1); get(s); imm(w, bits); get(s); op(w ? I64GtU : I32GtU); op(I32Eqz); op(SelectOp); }
            else get(s);
            op(kind == 0 ? (w ? I64Shl : I32Shl) : kind == 1 ? (w ? I64ShrU : I32ShrU) : (w ? I64ShrS : I32ShrS));
            if (kind != 2) { imm(w, 0); get(s); imm(w, bits); op(w ? I64LtU : I32LtU); op(SelectOp); }
        });
        return finish();
    };
    auto across = [&](uint32_t code) { // folds neighbours into element 0, the order that matters for floats
        vec(a(0));
        for (unsigned n = size; n < reg; n *= 2) {
            auto x = held(V128);
            Lanes s;
            for (unsigned i = 0; i < 16; i++) s[i] = uint8_t((i + n) & 15);
            get(x); get(x); get(x); shuffle(s); simd(code);
        }
        v128(size == 8 ? ~0ull : (1ull << (size * 8)) - 1, 0); simd(78); def(id, V128);
        return true;
    };
    auto toFloat = [&](unsigned dest, unsigned src) { // integer on the stack
        op(dest == 8 ? (src == 8 ? F64ConvertI64S : F64ConvertI32S) : (src == 8 ? F32ConvertI64S : F32ConvertI32S));
    };
    auto single = [&](unsigned n) {
        const auto x = held(n == 8 ? F64 : F32);
        v128(0, 0);
        const Val zero{V128, held(V128)};
        get(x); defBare(id, n == 8, zero);
        return true;
    };

    switch (h->Op) {
    case OP_VMOV: vec(a(0)); return finish();
    case OP_VECTORIMM: {
        auto o = h->C<IROp_VectorImm>();
        uint64_t v = 0;
        if (w) { for (int i = 0; i < 8; i++) if (o->Immediate >> i & 1) v |= 0xffull << (i * 8); }
        else for (unsigned i = 0; i < 64; i += size * 8) v |= (uint64_t(o->Immediate) << o->ShiftAmount & ((1ull << (size * 8)) - 1)) << i;
        v128(v, v);
        return finish();
    }
    case OP_LOADNAMEDVECTORCONSTANT: {
        auto p = m.opt.constants(h->C<IROp_LoadNamedVectorConstant>()->Constant);
        p ? v128(p[0], p[1]) : v128(0, 0);
        return finish();
    }
    case OP_LOADNAMEDVECTORINDEXEDCONSTANT: {
        auto o = h->C<IROp_LoadNamedVectorIndexedConstant>();
        uint64_t p[2];
        memcpy(p, m.opt.indexed(o->Constant) + o->Index, 16);
        v128(p[0], p[1]);
        return finish();
    }
    // Bits.
    case OP_VAND: return two(78);
    case OP_VANDN: return two(79);
    case OP_VOR: return two(80);
    case OP_VXOR: return two(81);
    case OP_VORN: vec(a(0)); vec(a(1)); simd(77); simd(80); return finish();
    case OP_VNOT: return one(77);
    case OP_VBSL: vec(a(1)); vec(a(2)); vec(a(0)); simd(82); return finish();
    // Integers.
    case OP_VADD: { static const uint8_t o[] = {110, 142, 174, 206}; return two(o[k]); }
    case OP_VSUB: { static const uint8_t o[] = {113, 145, 177, 209}; return two(o[k]); }
    case OP_VUQADD: if (size > 2) return false; return two(size == 1 ? 112 : 144);
    case OP_VUQSUB: if (size > 2) return false; return two(size == 1 ? 115 : 147);
    case OP_VSQADD: if (size > 2) return false; return two(size == 1 ? 111 : 143);
    case OP_VSQSUB: if (size > 2) return false; return two(size == 1 ? 114 : 146);
    case OP_VURAVG: if (size > 2) return false; return two(size == 1 ? 123 : 155);
    case OP_VUMIN: case OP_VUMAX: case OP_VSMIN: case OP_VSMAX: {
        static const uint8_t o[4][3] = {{119, 151, 183}, {121, 153, 185}, {118, 150, 182}, {120, 152, 184}};
        if (w) return false;
        return two(o[h->Op == OP_VUMIN ? 0 : h->Op == OP_VUMAX ? 1 : h->Op == OP_VSMIN ? 2 : 3][k]);
    }
    case OP_VNEG: { static const uint8_t o[] = {97, 129, 161, 193}; return one(o[k]); }
    case OP_VABS: { static const uint8_t o[] = {96, 128, 160, 192}; return one(o[k]); }
    case OP_VPOPCOUNT: if (size != 1) return false; return one(98);
    case OP_VCMPEQ: { static const uint8_t o[] = {35, 45, 55, 214}; return two(o[k]); }
    case OP_VCMPGT: { static const uint8_t o[] = {39, 49, 59, 217}; return two(o[k]); }
    case OP_VCMPEQZ: case OP_VCMPGTZ: case OP_VCMPLTZ: {
        static const uint8_t o[3][4] = {{35, 45, 55, 214}, {39, 49, 59, 217}, {37, 47, 57, 216}};
        vec(a(0)); v128(0, 0); simd(o[h->Op == OP_VCMPEQZ ? 0 : h->Op == OP_VCMPGTZ ? 1 : 2][k]);
        return finish();
    }
    case OP_VMUL:
        if (size == 1) {
            vec(a(0)); vec(a(1)); simd(mulLowU[0]); vec(a(0)); vec(a(1)); simd(mulHighU[0]);
            shuffle(lanes(1, [](unsigned i) { return i * 2; }));
            return finish();
        }
        return two(size == 2 ? 149 : size == 4 ? 181 : 213);
    case OP_VUMULL: case OP_VSMULL: case OP_VUMULL2: case OP_VSMULL2: {
        const auto *o = h->Op == OP_VUMULL ? mulLowU : h->Op == OP_VSMULL ? mulLowS : h->Op == OP_VUMULL2 ? mulHighU : mulHighS;
        vec(a(0)); vec(a(1)); simd(o[k - 1]);
        return full();
    }
    case OP_VUMULH: case OP_VSMULH: {
        if (w) return false;
        const bool u = h->Op == OP_VUMULH;
        vec(a(0)); vec(a(1)); simd((u ? mulLowU : mulLowS)[k]); vec(a(0)); vec(a(1)); simd((u ? mulHighU : mulHighS)[k]);
        shuffle(lanes(size, [](unsigned i) { return i * 2 + 1; }));
        return finish();
    }
    case OP_VUABDL: case OP_VUABDL2: {
        static const uint8_t mx[] = {121, 153, 185}, mn[] = {119, 151, 183}, sub[] = {113, 145, 177};
        vec(a(0)); vec(a(1)); simd(mx[k - 1]); vec(a(0)); vec(a(1)); simd(mn[k - 1]); simd(sub[k - 1]);
        simd((h->Op == OP_VUABDL ? extLowU : extHighU)[k - 1]);
        return full();
    }
    case OP_VADDP: {
        static const uint8_t add[] = {110, 142, 174, 206};
        const unsigned n = (reg == 8 ? 8 : 16) / size; // FEX passes smaller sizes for a full register
        for (unsigned odd = 0; odd < 2; odd++) {
            vec(a(0)); vec(a(1));
            shuffle(lanes(size, [&](unsigned i) { i %= n; return i < n / 2 ? i * 2 + odd : (i - n / 2) * 2 + odd + 16 / size; }));
        }
        simd(add[k]);
        return reg == 8 ? finish() : full();
    }
    case OP_VADDV: { static const uint8_t add[] = {110, 142, 174, 206}; return across(add[k]); }
    case OP_VUMINV: { static const uint8_t mn[] = {119, 151, 183}; return across(mn[k]); }
    case OP_VUMAXV: { static const uint8_t mx[] = {121, 153, 185}; return across(mx[k]); }
    // Shifts.
    case OP_VSHLI: shiftImm(a(0), h->C<IROp_VShlI>()->BitShift, size, 0); return finish();
    case OP_VUSHRI: shiftImm(a(0), h->C<IROp_VUShrI>()->BitShift, size, 1); return finish();
    case OP_VSSHRI: shiftImm(a(0), h->C<IROp_VSShrI>()->BitShift, size, 2); return finish();
    case OP_VUSHRAI: {
        static const uint8_t add[] = {110, 142, 174, 206};
        vec(a(0)); shiftImm(a(1), h->C<IROp_VUShraI>()->BitShift, size, 1); simd(add[k]);
        return finish();
    }
    case OP_VSRSHR: {
        static const uint8_t add[] = {110, 142, 174, 206};
        const unsigned n = h->C<IROp_VSRSHR>()->BitShift;
        shiftImm(a(0), n, size, 2);
        shiftImm(a(0), n - 1, size, 1); imm(w, 1); splatInt(size); simd(78); simd(add[k]);
        return finish();
    }
    case OP_VSQSHL: { // lanes that do not survive the way back saturate
        static const uint8_t eq[] = {35, 45, 55, 214}, shrS[] = {108, 140, 172, 204};
        const unsigned n = h->C<IROp_VSQSHL>()->BitShift;
        shiftImm(a(0), n, size, 0);
        auto x = held(V128);
        get(x);
        shiftImm(a(0), size * 8 - 1, size, 2); imm(w, ~0ull >> (65 - (w ? 64 : size * 8))); splatInt(size); simd(81);
        get(x); i32(n); simd(shrS[k]); vec(a(0)); simd(eq[k]);
        simd(82);
        return finish();
    }
    case OP_VUSHL: return variable(0);
    case OP_VUSHR: return variable(1);
    case OP_VSSHR: return variable(2);
    case OP_VUSHLS: case OP_VUSHRS: case OP_VSSHRS: case OP_VUSHLSWIDE: case OP_VUSHRSWIDE: case OP_VSSHRSWIDE: {
        const bool wide = h->Op == OP_VUSHLSWIDE || h->Op == OP_VUSHRSWIDE || h->Op == OP_VSSHRSWIDE || w;
        const int kind = h->Op == OP_VUSHLS || h->Op == OP_VUSHLSWIDE ? 0 : h->Op == OP_VUSHRS || h->Op == OP_VUSHRSWIDE ? 1 : 2;
        vec(a(1));
        if (wide) {
            lane(29, 0);
            auto n = held(I64);
            get(n); i64(255); get(n); i64(255); op(I64LtU); op(SelectOp); op(I32WrapI64);
        } else extract(size, 0);
        auto n = held(I32);
        vec(a(0));
        auto v = held(V128);
        shiftBy(v, n, size, kind);
        return finish();
    }
    // Widening and narrowing. The element size is the one of the result.
    case OP_VSXTL: vec(a(0)); simd(extLowS[k - 1]); return full();
    case OP_VSXTL2: vec(a(0)); simd(extHighS[k - 1]); return full();
    case OP_VUXTL: vec(a(0)); simd(extLowU[k - 1]); return full();
    case OP_VUXTL2: vec(a(0)); simd(extHighU[k - 1]); return full();
    case OP_VSSHLL: case OP_VSSHLL2: {
        const unsigned n = h->Op == OP_VSSHLL ? h->C<IROp_VSSHLL>()->BitShift : h->C<IROp_VSSHLL2>()->BitShift;
        vec(a(0)); simd((h->Op == OP_VSSHLL ? extLowS : extHighS)[k - 1]);
        if (n) { i32(n); simd(shl[k]); }
        return full();
    }
    case OP_VUSHRNI:
        shiftImm(a(0), h->C<IROp_VUShrNI>()->BitShift, size * 2, 1); v128(0, 0);
        shuffle(lanes(size, [&](unsigned i) { return i < 8 / size ? i * 2 : 16 / size; }));
        return finish();
    case OP_VUSHRNI2:
        vec(a(0)); shiftImm(a(1), h->C<IROp_VUShrNI2>()->BitShift, size * 2, 1);
        shuffle(lanes(size, [&](unsigned i) { return i < 8 / size ? i : 16 / size + (i - 8 / size) * 2; }));
        return finish();
    case OP_VSQXTN: case OP_VSQXTUN: case OP_VSQXTN2: case OP_VSQXTUN2: case OP_VSQXTNPAIR: case OP_VSQXTUNPAIR: {
        if (size > 2) return false;
        const bool u = h->Op == OP_VSQXTUN || h->Op == OP_VSQXTUN2 || h->Op == OP_VSQXTUNPAIR;
        const uint32_t narrow = (size == 1 ? 101 : 133) + u;
        if (h->Op == OP_VSQXTN || h->Op == OP_VSQXTUN) { vec(a(0)); v128(0, 0); simd(narrow); return finish(); }
        if (h->Op == OP_VSQXTNPAIR || h->Op == OP_VSQXTUNPAIR) {
            if (reg == 8) { vec(a(0)); vec(a(1)); shuffle(lanes(8, [](unsigned i) { return i * 2; })); v128(0, 0); }
            else { vec(a(0)); vec(a(1)); }
            simd(narrow);
            return finish();
        }
        vec(a(0)); vec(a(1)); v128(0, 0); simd(narrow);
        if (reg == 8) shuffle(lanes(4, [](unsigned i) { return i == 1 ? 4 : i; }));
        else shuffle(lanes(8, [](unsigned i) { return i * 2; }));
        return finish();
    }
    // Moving elements.
    case OP_VZIP: return mix(a(0), a(1), lanes(size, [&](unsigned i) { return i / 2 + (i & 1) * 16 / size; }));
    case OP_VZIP2: return mix(a(0), a(1), lanes(size, [&](unsigned i) { return (count / 2 + i / 2) % (16 / size) + (i & 1) * 16 / size; }));
    case OP_VUNZIP: case OP_VUNZIP2: {
        const unsigned odd = h->Op == OP_VUNZIP2;
        return mix(a(0), a(1), lanes(size, [&](unsigned i) { i %= count; return i < count / 2 ? i * 2 + odd : (i - count / 2) * 2 + odd + 16 / size; }));
    }
    case OP_VTRN: return mix(a(0), a(1), lanes(size, [&](unsigned i) { return (i & ~1u) + (i & 1) * 16 / size; }));
    case OP_VTRN2: return mix(a(0), a(1), lanes(size, [&](unsigned i) { return (i | 1) + (i & 1) * 16 / size; }));
    case OP_VREV32: return mix(a(0), a(0), lanes(size, [&](unsigned i) { return i ^ (4 / size - 1); }));
    case OP_VREV64: return mix(a(0), a(0), lanes(size, [&](unsigned i) { return i ^ (8 / size - 1); }));
    case OP_VDUPELEMENT: { const unsigned n = h->C<IROp_VDupElement>()->Index; return mix(a(0), a(0), lanes(size, [&](unsigned) { return n; })); }
    case OP_VINSELEMENT: {
        auto o = h->C<IROp_VInsElement>();
        if (size >= 4 && reg == 16 && !o->DestIdx && !o->SrcIdx && val(o->SrcVector).wide == size) { get(val(o->SrcVector).bare); defBare(id, w, val(o->DestVector)); return true; }
        return mix(o->DestVector, o->SrcVector, lanes(size, [&](unsigned i) { return i == o->DestIdx ? 16 / size + o->SrcIdx : i; }));
    }
    case OP_VEXTR: {
        auto o = h->C<IROp_VExtr>();
        unsigned n = o->Index * size;
        auto low = o->VectorUpper, high = o->VectorLower;
        const bool past = o->Index >= reg;
        if (past) { low = high; n = (o->Index - reg) * size; }
        vec(low); if (past) v128(0, 0); else vec(high);
        Lanes s;
        for (unsigned i = 0; i < 16; i++) s[i] = uint8_t(i + n < reg ? i + n : 16 + (i + n - reg) % 16);
        shuffle(s);
        return finish();
    }
    case OP_VTBL1: vec(a(0)); vec(a(1)); simd(14); return finish();
    case OP_VTBL2: vec(a(0)); vec(a(2)); simd(14); vec(a(1)); vec(a(2)); i32(16); simd(15); simd(113); simd(14); simd(80); return finish();
    case OP_VTBX1: vec(a(1)); vec(a(2)); simd(14); vec(a(0)); vec(a(2)); i32(16); simd(15); simd(38); simd(82); return finish();
    case OP_VINSGPR: { auto o = h->C<IROp_VInsGPR>(); vec(o->DestVector); g(o->Src, w); insert(size, o->DestIdx); return finish(); }
    case OP_VCASTFROMGPR: v128(0, 0); g(a(0), w); insert(size, 0); def(id, V128); return true;
    case OP_VDUPFROMGPR: g(a(0), w); splatInt(size); return finish();
    case OP_VLOADTWOGPRS: g64(a(0)); simd(18); g64(a(1)); lane(30, 1); def(id, V128); return true;
    case OP_VEXTRACTTOGPR: vec(a(0)); extract(size, h->C<IROp_VExtractToGPR>()->Index); def(id, w ? I64 : I32); return true;
    // Floating point.
    case OP_VFADD: return fp(228, 240);
    case OP_VFSUB: return fp(229, 241);
    case OP_VFMUL: return fp(230, 242);
    case OP_VFDIV: return fp(231, 243);
    case OP_VFMIN: vec(a(1)); vec(a(0)); simd(w ? 246 : 234); return finish(); // x86 returns the second operand for NaN and equal zeros
    case OP_VFMAX: vec(a(1)); vec(a(0)); simd(w ? 247 : 235); return finish();
    case OP_VFABS: return one(w ? 236 : 224);
    case OP_VFNEG: return one(w ? 237 : 225);
    case OP_VFSQRT: return one(w ? 239 : 227);
    case OP_VFRECP: case OP_VFRECPPRECISION: case OP_VFRSQRT: case OP_VFRSQRTPRECISION:
        fconst(w, 1); simd(w ? 20 : 19); vec(a(0));
        if (h->Op == OP_VFRSQRT || h->Op == OP_VFRSQRTPRECISION) simd(w ? 239 : 227);
        simd(w ? 243 : 231);
        return finish();
    case OP_VFADDP:
        for (unsigned odd = 0; odd < 2; odd++) {
            vec(a(0)); vec(a(1));
            shuffle(lanes(size, [&](unsigned i) { i %= count; return i < count / 2 ? i * 2 + odd : (i - count / 2) * 2 + odd + 16 / size; }));
        }
        simd(w ? 240 : 228);
        return finish();
    case OP_VFADDV: return across(w ? 240 : 228);
    case OP_VFCOPYSIGN: {
        const uint64_t s = w ? 1ull << 63 : 0x8000000080000000;
        vec(a(1)); vec(a(0)); v128(s, s); simd(82);
        return finish();
    }
    case OP_VFCMPEQ: fcmpv(FloatCompareOp::EQ, a(0), a(1)); return finish();
    case OP_VFCMPNEQ: fcmpv(FloatCompareOp::NEQ, a(0), a(1)); return finish();
    case OP_VFCMPLT: fcmpv(FloatCompareOp::LT, a(0), a(1)); return finish();
    case OP_VFCMPLE: fcmpv(FloatCompareOp::LE, a(0), a(1)); return finish();
    case OP_VFCMPGT: fcmpv(FloatCompareOp::LT, a(1), a(0)); return finish();
    case OP_VFCMPORD: fcmpv(FloatCompareOp::ORD, a(0), a(1)); return finish();
    case OP_VFCMPUNO: fcmpv(FloatCompareOp::UNO, a(0), a(1)); return finish();
    case OP_VFADDSCALARINSERT: return bareOp(F64Add, F32Add);
    case OP_VFSUBSCALARINSERT: return bareOp(F64Sub, F32Sub);
    case OP_VFMULSCALARINSERT: return bareOp(F64Mul, F32Mul);
    case OP_VFDIVSCALARINSERT: return bareOp(F64Div, F32Div);
    case OP_VFMINSCALARINSERT: return scalar(234, 246, true);
    case OP_VFMAXSCALARINSERT: return scalar(235, 247, true);
    case OP_VFSQRTSCALARINSERT: get(bare(a(1), w)); op(w ? F64Sqrt : F32Sqrt); return bareDone();
    case OP_VFRSQRTSCALARINSERT: vec(a(0)); fconst(w, 1); simd(w ? 20 : 19); vec(a(1)); simd(w ? 239 : 227); simd(w ? 243 : 231); return lane0(size);
    case OP_VFRECPSCALARINSERT: vec(a(0)); fconst(w, 1); simd(w ? 20 : 19); vec(a(1)); simd(w ? 243 : 231); return lane0(size);
    case OP_VFCMPSCALARINSERT: vec(a(0)); fcmpv(h->C<IROp_VFCMPScalarInsert>()->Op, a(0), a(1)); return lane0(size);
    case OP_VFTOISCALARINSERT: vec(a(0)); vec(a(1)); roundVec(w, h->C<IROp_VFToIScalarInsert>()->Round); return lane0(size);
    // Conversions.
    case OP_VFTOFSCALARINSERT: get(bare(a(1), !w)); op(w ? F64Promote : F32Demote); return bareDone();
    case OP_VSTOFVECTORINSERT: {
        auto o = h->C<IROp_VSToFVectorInsert>();
        const unsigned src = OpSizeToSize(o->SrcElementSize);
        vec(a(0)); vec(a(1));
        if (o->HasTwoElements) { simd(250); lane(29, 0); lane(30, 0); return finish(); }
        extract(src, 0); toFloat(size, src); lane(w ? 34 : 32, 0);
        return finish();
    }
    case OP_VSTOFGPRINSERT: {
        auto o = h->C<IROp_VSToFGPRInsert>();
        const unsigned src = OpSizeToSize(o->SrcElementSize);
        g(o->Src, src == 8); toFloat(size, src);
        return bareDone();
    }
    case OP_FLOAT_FROMGPR_S: {
        const unsigned src = OpSizeToSize(h->C<IROp_Float_FromGPR_S>()->SrcElementSize);
        g(a(0), src == 8); toFloat(size ? size : reg, src);
        return single(size ? size : reg);
    }
    case OP_FLOAT_FTOF: {
        const unsigned src = OpSizeToSize(h->C<IROp_Float_FToF>()->SrcElementSize), dest = size ? size : reg;
        get(bare(a(0), src == 8)); op(dest == 8 ? F64Promote : F32Demote);
        return single(dest);
    }
    case OP_FLOAT_TOGPR_ZS: case OP_FLOAT_TOGPR_S: {
        const unsigned src = OpSizeToSize(h->C<IROp_Float_ToGPR_ZS>()->SrcElementSize), dest = reg;
        if (h->Op == OP_FLOAT_TOGPR_S) { vec(a(0)); roundVec(src == 8, RoundMode::Host); lane(src == 8 ? 33 : 31, 0); }
        else get(bare(a(0), src == 8));
        sat((dest == 8 ? 4 : 0) + (src == 8 ? 2 : 0)); def(id, dest == 8 ? I64 : I32);
        return true;
    }
    case OP_VECTOR_STOF:
        if (!w) return one(250);
        vec(a(0)); lane(29, 0); op(F64ConvertI64S); simd(20); vec(a(0)); lane(29, 1); op(F64ConvertI64S); lane(34, 1);
        return finish();
    case OP_VECTOR_FTOS: case OP_VECTOR_FTOZS: {
        vec(a(0));
        if (h->Op == OP_VECTOR_FTOS) roundVec(w, RoundMode::Host);
        if (!w) { simd(248); return finish(); }
        auto v = held(V128);
        get(v); lane(33, 0); sat(6); simd(18); get(v); lane(33, 1); sat(6); lane(30, 1);
        return finish();
    }
    case OP_VECTOR_FTOF: return one(w ? 95 : 94);
    case OP_VFCVTL2: half(a(0)); simd(95); return finish();
    case OP_VFCVTN2: vec(a(0)); vec(a(1)); simd(94); shuffle(lanes(8, [](unsigned i) { return i * 2; })); return finish();
    case OP_VECTOR_FTOI: vec(a(0)); roundVec(w, h->C<IROp_Vector_FToI>()->Round); return finish();
    case OP_VECTOR_F64TOI32: vec(a(0)); roundVec(true, h->C<IROp_Vector_F64ToI32>()->Round); simd(252); def(id, V128); return true;
    default: return false;
    }
}

// Operations that call helpers.wasm, by the name FEX gives them.
bool Emitter::helperOps(Ref node, const IROp_Header *h) {
    const uint32_t id = ir.GetID(node).Value;
    const unsigned size = OpSizeToSize(h->Size);
    std::string name(GetName(h->Op));
    auto pair = [&](OrderedNodeWrapper x, OrderedNodeWrapper y) {
        f.state(); smem(93, EXTRA(scratch)); def(x, V128);
        f.state(); smem(93, EXTRA(scratch) + 16); def(y, V128);
    };
    switch (h->Op) {
    case OP_VAESIMC: case OP_VSHA1H: vec(h->Args[0]); call(name.c_str(), {V128}, {V128}); def(id, V128); return true;
    case OP_VAESENC: case OP_VAESENCLAST: case OP_VAESDEC: case OP_VAESDECLAST: case OP_VSHA1SU1: case OP_VSHA256U0: case OP_VSHA256U1:
        vec(h->Args[0]); vec(h->Args[1]); call(name.c_str(), {V128, V128}, {V128}); def(id, V128);
        return true;
    case OP_VSHA1C: case OP_VSHA1M: case OP_VSHA1P: case OP_VSHA256H: case OP_VSHA256H2:
        for (int i = 0; i < 3; i++) vec(h->Args[i]);
        call(name.c_str(), {V128, V128, V128}, {V128}); def(id, V128);
        return true;
    case OP_VAESKEYGENASSIST: vec(h->Args[0]); i32(h->C<IROp_VAESKeyGenAssist>()->RCON); call(name.c_str(), {V128, I32}, {V128}); def(id, V128); return true;
    case OP_PCLMUL: vec(h->Args[0]); vec(h->Args[1]); i32(h->C<IROp_PCLMUL>()->Selector); call(name.c_str(), {V128, V128, I32}, {V128}); def(id, V128); return true;
    case OP_CRC32: {
        auto o = h->C<IROp_CRC32>();
        g32(o->Src1); g64(o->Src2); i32(OpSizeToSize(o->SrcSize)); call(name.c_str(), {I32, I64, I32}, {I32}); def(id, I32);
        return true;
    }
    case OP_VPCMPESTRX: {
        auto o = h->C<IROp_VPCMPESTRX>();
        g64(o->RAX); g64(o->RDX); vec(o->LHS); vec(o->RHS); i32(o->Control); call(name.c_str(), {I64, I64, V128, V128, I32}, {I32}); def(id, I32);
        return true;
    }
    case OP_VPCMPISTRX: {
        auto o = h->C<IROp_VPCMPISTRX>();
        vec(o->LHS); vec(o->RHS); i32(o->Control); call(name.c_str(), {V128, V128, I32}, {I32}); def(id, I32);
        return true;
    }
    case OP_F64SIN: case OP_F64COS: case OP_F64TAN: case OP_F64F2XM1:
    case OP_F80ROUND: case OP_F80F2XM1: case OP_F80TAN: case OP_F80SQRT: case OP_F80SIN: case OP_F80COS:
    case OP_F80XTRACT_EXP: case OP_F80XTRACT_SIG: case OP_F80BCDSTORE: case OP_F80BCDLOAD:
        f.state(); vec(h->Args[0]); call(name.c_str(), {I32, V128}, {V128}); def(id, V128);
        return true;
    case OP_F64ATAN: case OP_F64FPREM: case OP_F64FPREM1: case OP_F64FYL2X: case OP_F64FYL2XP1: case OP_F64SCALE:
    case OP_F80ADD: case OP_F80SUB: case OP_F80MUL: case OP_F80DIV: case OP_F80FYL2X: case OP_F80FYL2XP1:
    case OP_F80ATAN: case OP_F80FPREM1: case OP_F80FPREM: case OP_F80SCALE:
        f.state(); vec(h->Args[0]); vec(h->Args[1]); call(name.c_str(), {I32, V128, V128}, {V128}); def(id, V128);
        return true;
    case OP_F64SINCOS: {
        auto o = h->C<IROp_F64SINCOS>();
        f.state(); vec(o->Src); call(name.c_str(), {I32, V128}, {}); pair(o->OutSin, o->OutCos);
        return true;
    }
    case OP_F80SINCOS: {
        auto o = h->C<IROp_F80SINCOS>();
        f.state(); vec(o->X80Src); call(name.c_str(), {I32, V128}, {});
        f.state(); smem(0, EXTRA(scratch)); def(o->OutSin, V128);
        f.state(); smem(0, EXTRA(scratch) + 16); def(o->OutCos, V128);
        return true;
    }
    case OP_F80CMP: f.state(); vec(h->Args[0]); vec(h->Args[1]); call(name.c_str(), {I32, V128, V128}, {I32}); def(id, I32); return true;
    case OP_F80CVT: f.state(); vec(h->Args[0]); i32(size); call(name.c_str(), {I32, V128, I32}, {V128}); def(id, V128); return true;
    case OP_F80CVTTO: f.state(); vec(h->Args[0]); i32(OpSizeToSize(h->C<IROp_F80CVTTo>()->SrcSize)); call(name.c_str(), {I32, V128, I32}, {V128}); def(id, V128); return true;
    case OP_F80CVTINT:
        f.state(); vec(h->Args[0]); i32(size); i32(h->C<IROp_F80CVTInt>()->Truncate); call(name.c_str(), {I32, V128, I32, I32}, {I64});
        if (size != 8) op(I32WrapI64);
        def(id, size == 8 ? I64 : I32);
        return true;
    case OP_F80CVTTOINT: f.state(); g32(h->Args[0]); i32(OpSizeToSize(h->C<IROp_F80CVTToInt>()->SrcSize)); call(name.c_str(), {I32, I32, I32}, {V128}); def(id, V128); return true;
    default: return false;
    }
}
