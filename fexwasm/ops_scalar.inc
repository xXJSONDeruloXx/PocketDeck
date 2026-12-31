// Integer, flag and branch operations.
bool Emitter::scalarOps(Ref node, const IROp_Header *h) {
    const uint32_t id = ir.GetID(node).Value;
    const unsigned size = OpSizeToSize(h->Size);
    const bool w = size == 8;
    const uint8_t t = w ? I64 : I32;
    const uint8_t bits = w ? 64 : 32;
    auto wide = [&](uint8_t o32) { op(w ? uint8_t(o32 - I32Add + I64Add) : o32); }; // I32Clz..I32Rotr
    auto two = [&](uint8_t code) { g(h->Args[0], w); g(h->Args[1], w); wide(code); def(id, t); return true; };
    auto shifted = [&](OrderedNodeWrapper a, ShiftType s, unsigned n) {
        g(a, w);
        if (!n) return;
        imm(w, n);
        wide(s == ShiftType::LSL ? I32Shl : s == ShiftType::LSR ? I32ShrU : s == ShiftType::ASR ? I32ShrS : I32Rotr);
    };
    auto withShift = [&](auto *o, uint8_t code, bool invert) {
        g(o->Src1, w);
        shifted(o->Src2, o->Shift, o->ShiftAmount);
        if (invert) { imm(w, ~0ull); wide(I32Xor); }
        wide(code);
        def(id, t);
        return true;
    };
    auto mask = [&](unsigned n) { return n >= 64 ? ~0ull : (1ull << n) - 1; };
    // a + b + carry, with b inverted for a subtraction.
    auto adc = [&](bool invert, bool setFlags, bool result) {
        auto x = cached(h->Args[0], w);
        g(h->Args[1], w);
        if (invert) { imm(w, ~0ull); wide(I32Xor); }
        auto y = held(t);
        get(x); get(y); wide(I32Add); eval(C); if (w) op(I64ExtendI32U); wide(I32Add);
        auto r = held(t);
        if (setFlags) {
            get(x); get(y); wide(I32And); get(x); get(y); wide(I32Or); get(r); imm(w, ~0ull); wide(I32Xor); wide(I32And); wide(I32Or);
            imm(w, bits - 1); wide(I32ShrU); if (w) op(I32WrapI64);
            set(fl[C]); cur[C] = {};
            cur[V] = {Flag::AddV, {t, x}, {t, y}, {t, r}, bits};
            cur[N] = {Flag::Sign, {}, {}, {t, r}, bits};
            cur[Z] = {Flag::Zero, {}, {}, {t, r}, bits};
        }
        if (result) { get(r); def(id, t); }
        return true;
    };
    // Small operands move to the top of the register, where the flags of a 32-bit operation are theirs.
    auto small = [&](OrderedNodeWrapper a) {
        Val v = val(a);
        if (size >= 4) return v;
        const unsigned n = 32 - size * 8;
        if (v.k) return Val{I64, 0, true, uint32_t(v.c << n)};
        push(v, false); i32(n); op(I32Shl);
        return Val{I32, held(I32)};
    };
    auto addFlags = [&](OrderedNodeWrapper a, OrderedNodeWrapper b, bool result) {
        Val x = small(a), y = small(b);
        push(x, w); push(y, w); wide(I32Add);
        auto r = held(t);
        if (result) vals[id] = {t, r};
        cur[N] = {Flag::Sign, {}, {}, {t, r}, bits};
        cur[Z] = {Flag::Zero, {}, {}, {t, r}, bits};
        cur[C] = {Flag::CarryAdd, x, y, {t, r}, bits};
        cur[V] = {Flag::AddV, x, y, {t, r}, bits};
    };
    auto subFlags = [&](OrderedNodeWrapper a, OrderedNodeWrapper b, bool result) {
        Val x = small(a), y = small(b);
        push(x, w); push(y, w); wide(I32Sub);
        auto r = held(t);
        if (result) vals[id] = {t, r};
        sub(x, y, {t, r}, bits);
    };
    auto condFlags = [&](CondClass cc, uint8_t other, auto setNew) {
        cond(cc);
        auto k = held(I32);
        setNew();
        uint32_t n[4];
        for (int i = 0; i < 4; i++) { eval(i); i32(other >> (3 - i) & 1); get(k); op(SelectOp); n[i] = held(I32); }
        for (int i = 0; i < 4; i++) { get(n[i]); set(fl[i]); cur[i] = {}; }
    };
    auto rev = [&](bool q, bool everyBit) { // value on the stack
        auto swap = [&](uint64_t m, unsigned n) {
            auto v = held(q ? I64 : I32);
            const uint8_t an = q ? I64And : I32And;
            get(v); imm(q, n); op(q ? I64ShrU : I32ShrU); imm(q, m); op(an);
            get(v); imm(q, m); op(an); imm(q, n); op(q ? I64Shl : I32Shl); op(q ? I64Or : I32Or);
        };
        if (everyBit) { swap(0x5555555555555555, 1); swap(0x3333333333333333, 2); swap(0x0f0f0f0f0f0f0f0f, 4); }
        swap(0x00ff00ff00ff00ff, 8);
        if (q) { swap(0x0000ffff0000ffff, 16); i64(32); op(I64Rotl); }
        else { i32(16); op(I32Rotl); }
    };

    switch (h->Op) {
    case OP_DUMMY: case OP_IRHEADER: case OP_CODEBLOCK: case OP_BEGINBLOCK: case OP_ENDBLOCK: case OP_INVALIDATEFLAGS:
    case OP_GUESTOPCODE: case OP_INLINECONSTANT: case OP_INLINEENTRYPOINTOFFSET: case OP_ALLOCATEGPR: case OP_ALLOCATEFPR:
    case OP_ALLOCATEGPRAFTER: case OP_YIELD: case OP_WFET: case OP_PREFETCH: case OP_CACHELINECLEAN:
    case OP_TELEMETRYSETVALUE:
        return true;
    case OP_FENCE: fence(); return true;
    case OP_CONSTANT: vals[id] = {I64, 0, true, uint64_t(h->C<IROp_Constant>()->Constant)}; return true;
    case OP_ENTRYPOINTOFFSET: {
        uint64_t v = pc + h->C<IROp_EntrypointOffset>()->Offset;
        vals[id] = {I64, 0, true, w ? v : uint32_t(v)};
        return true;
    }
    case OP_COPY: case OP_RMWHANDLE: {
        Val v = val(h->Args[0]);
        if (v.t == V128) { get(v.l); def(id, V128); return true; }
        const uint8_t vt = v.k ? (is64 ? I64 : I32) : v.t;
        push(v, vt == I64);
        def(id, vt);
        return true;
    }
    // Registers.
    case OP_LOADREGISTER: {
        auto o = h->C<IROp_LoadRegister>();
        if (o->Class == RegClass::FPR) {
            const Val was = xv[o->Reg];
            get(xl[o->Reg]); def(id, V128);
            vals[id].wide = was.wide; vals[id].bare = was.bare; vals[id].rest = was.rest;
            return true;
        }
        get(o->Reg);
        def(id, is64 && o->Reg < f.regs() ? I64 : I32);
        return true;
    }
    case OP_STOREREGISTER: {
        PhysicalRegister r(node);
        auto value = h->Args[0];
        if (r.AsRegClass() == RegClass::FPRFixed) { vec(value); set(xl[r.Reg]); xv[r.Reg] = val(value); }
        else { g(value, is64); set(r.Reg); }
        return true;
    }
    case OP_LOADPF: get(f.pf()); def(id, I32); return true;
    case OP_LOADAF: get(f.af()); def(id, I32); return true;
    case OP_STOREPF: g32(h->Args[0]); set(f.pf()); return true;
    case OP_STOREAF: g32(h->Args[0]); set(f.af()); return true;
    // Arithmetic.
    case OP_ADD: return two(I32Add);
    case OP_SUB: return two(I32Sub);
    case OP_OR: return two(I32Or);
    case OP_XOR: return two(I32Xor);
    case OP_AND: return two(I32And);
    case OP_MUL: case OP_UMUL: return two(I32Mul);
    case OP_LSHL: return two(I32Shl);
    case OP_LSHR: return two(I32ShrU);
    case OP_ASHR: return two(I32ShrS);
    case OP_ROR: return two(I32Rotr);
    case OP_ANDN: g(h->Args[0], w); g(h->Args[1], w); imm(w, ~0ull); wide(I32Xor); wide(I32And); def(id, t); return true;
    case OP_ADDSHIFT: return withShift(h->C<IROp_AddShift>(), I32Add, false);
    case OP_SUBSHIFT: return withShift(h->C<IROp_SubShift>(), I32Sub, false);
    case OP_XORSHIFT: return withShift(h->C<IROp_XorShift>(), I32Xor, false);
    case OP_XORNSHIFT: return withShift(h->C<IROp_XornShift>(), I32Xor, true);
    case OP_ANDSHIFT: return withShift(h->C<IROp_AndShift>(), I32And, false);
    case OP_ORLSHL: { auto o = h->C<IROp_Orlshl>(); g(o->Src1, w); shifted(o->Src2, ShiftType::LSL, o->BitShift); wide(I32Or); def(id, t); return true; }
    case OP_ORLSHR: { auto o = h->C<IROp_Orlshr>(); g(o->Src1, w); shifted(o->Src2, ShiftType::LSR, o->BitShift); wide(I32Or); def(id, t); return true; }
    case OP_ORNROR: {
        auto o = h->C<IROp_Ornror>();
        g(o->Src1, w); shifted(o->Src2, ShiftType::ROR, o->BitShift); imm(w, ~0ull); wide(I32Xor); wide(I32Or); def(id, t);
        return true;
    }
    case OP_NEG: {
        auto o = h->C<IROp_Neg>();
        imm(w, 0); g(o->Src, w); wide(I32Sub);
        if (o->Cond != CondClass::AL) { g(o->Src, w); cond(o->Cond); op(SelectOp); }
        def(id, t);
        return true;
    }
    case OP_NOT: g(h->Args[0], w); imm(w, ~0ull); wide(I32Xor); def(id, t); return true;
    case OP_POPCOUNT:
        g(h->Args[0], w);
        if (size < 4) { i32(uint32_t(mask(size * 8))); op(I32And); }
        op(w ? I64Popcnt : I32Popcnt); def(id, t);
        return true;
    case OP_FINDLSB: case OP_FINDTRAILINGZEROES:
        g(h->Args[0], w);
        if (size < 4) { i32(1u << (size * 8)); op(I32Or); }
        op(w ? I64Ctz : I32Ctz); def(id, t);
        return true;
    case OP_FINDMSB:
        imm(w, bits - 1); g(h->Args[0], w);
        if (size < 4) { i32(uint32_t(mask(size * 8))); op(I32And); }
        op(w ? I64Clz : I32Clz); wide(I32Sub); def(id, t);
        return true;
    case OP_COUNTLEADINGZEROES:
        g(h->Args[0], w);
        if (size < 4) { i32(32 - size * 8); op(I32Shl); i32(1u << (31 - size * 8)); op(I32Or); }
        op(w ? I64Clz : I32Clz); def(id, t);
        return true;
    case OP_REV:
        g(h->Args[0], w);
        rev(w, false);
        if (size == 2) { i32(16); op(I32ShrU); }
        def(id, t);
        return true;
    case OP_RBIT: g(h->Args[0], w); rev(w, true); def(id, t); return true;
    case OP_ADC: return adc(false, false, true);
    case OP_SBB: return adc(true, false, true);
    case OP_ADCWITHFLAGS: return adc(false, true, true);
    case OP_SBBWITHFLAGS: return adc(true, true, true);
    case OP_ADCNZCV: return adc(false, true, false);
    case OP_SBBNZCV: return adc(true, true, false);
    case OP_ADCZERO: case OP_ADCZEROWITHFLAGS: { // adds the inverted carry, as FEX's ARM backend does
        auto x = cached(h->Args[0], w);
        eval(C); op(I32Eqz); if (w) op(I64ExtendI32U);
        auto y = held(t);
        get(x); get(y); wide(I32Add);
        def(id, t);
        if (h->Op == OP_ADCZEROWITHFLAGS) {
            Val r = vals[id];
            cur[N] = {Flag::Sign, {}, {}, r, bits};
            cur[Z] = {Flag::Zero, {}, {}, r, bits};
            cur[C] = {Flag::CarryAdd, {t, x}, {t, y}, r, bits};
            cur[V] = {Flag::AddV, {t, x}, {t, y}, r, bits};
        }
        return true;
    }
    // Flags.
    case OP_ADDWITHFLAGS: addFlags(h->Args[0], h->Args[1], true); return true;
    case OP_ADDNZCV: addFlags(h->Args[0], h->Args[1], false); return true;
    case OP_SUBWITHFLAGS: subFlags(h->Args[0], h->Args[1], true); return true;
    case OP_SUBNZCV: subFlags(h->Args[0], h->Args[1], false); return true;
    case OP_ANDWITHFLAGS: case OP_TESTNZ: case OP_TESTZ: {
        g(h->Args[0], w);
        if (h->Args[0].ID() != h->Args[1].ID()) { g(h->Args[1], w); wide(I32And); }
        auto r = held(t);
        if (h->Op == OP_ANDWITHFLAGS) vals[id] = {t, r};
        logic({t, r}, uint8_t(size * 8));
        return true;
    }
    case OP_SETSMALLNZV: {
        Val v = {I32, cached(h->Args[0], false)};
        const uint8_t n = uint8_t(size * 8);
        cur[N] = {Flag::Sign, {}, {}, v, n};
        cur[Z] = {Flag::Zero, {}, {}, v, n};
        get(v.l); get(v.l); i32(1); op(I32ShrU); op(I32Xor); i32(n - 1); op(I32ShrU); i32(1); op(I32And);
        set(fl[V]); cur[V] = {};
        return true;
    }
    case OP_CARRYINVERT: cur[C].inv = !cur[C].inv; return true;
    case OP_AXFLAG:
        eval(Z); eval(V); op(I32Or); eval(C); eval(V); op(I32Eqz); op(I32And);
        set(fl[C]); set(fl[Z]);
        cur[C] = cur[Z] = {};
        konst(N, false); konst(V, false);
        return true;
    case OP_RMIFNZCV: {
        auto o = h->C<IROp_RmifNZCV>();
        Val v = val(o->Src);
        for (int i = 0; i < 4; i++) if (o->Mask >> (3 - i) & 1) {
            const unsigned bit = (o->Rotate + 3 - i) & 63;
            if (v.k) konst(i, v.c >> bit & 1);
            else if (v.t == I32 && bit >= 32) konst(i, false);
            else cur[i] = {Flag::Bit, v, {}, {}, uint8_t(bit)};
        }
        return true;
    }
    case OP_LOADNZCV: pack(); def(id, I32); return true;
    case OP_STORENZCV: {
        Val v = val(h->Args[0]);
        for (int i = 0; i < 4; i++) {
            if (v.k) konst(i, v.c >> (31 - i) & 1);
            else cur[i] = {Flag::Bit, v, {}, {}, uint8_t(31 - i)};
        }
        return true;
    }
    case OP_CONDADDNZCV: { auto o = h->C<IROp_CondAddNZCV>(); condFlags(o->Cond, o->FalseNZCV, [&] { addFlags(o->Src1, o->Src2, false); }); return true; }
    case OP_CONDSUBNZCV: { auto o = h->C<IROp_CondSubNZCV>(); condFlags(o->Cond, o->FalseNZCV, [&] { subFlags(o->Src1, o->Src2, false); }); return true; }
    case OP_CMPPAIRZ:
        g(h->Args[0], w); g(h->Args[2], w); op(w ? I64Eq : I32Eq);
        g(h->Args[1], w); g(h->Args[3], w); op(w ? I64Eq : I32Eq); op(I32And);
        set(fl[Z]); cur[Z] = {};
        return true;
    case OP_FCMP: { auto o = h->C<IROp_FCmp>(); fcmp(o->Scalar1, o->Scalar2, o->ElementSize == OpSize::i64Bit); return true; }
    case OP_PARITY: {
        auto o = h->C<IROp_Parity>();
        g32(o->Raw);
        for (int s : {4, 2, 1}) { auto x = held(I32); get(x); get(x); i32(s); op(I32ShrU); op(I32Xor); }
        if (o->Invert) { i32(~0u); op(I32Xor); }
        if (o->Mask) { i32(1); op(I32And); }
        def(id, I32);
        return true;
    }
    case OP_SHIFTFLAGS: {
        auto o = h->C<IROp_ShiftFlags>();
        const unsigned n = OpSizeToSize(o->Size) * 8;
        const bool q = n == 64;
        const uint8_t qt = q ? I64 : I32;
        flush();
        auto r = cached(o->Result, q), a = cached(o->Src1, q), s = cached(o->Src2, false);
        g32(o->PFInput);
        def(id, I32);
        const uint32_t parity = vals[id].l;
        auto x = [&](uint8_t o32) { op(q ? uint8_t(o32 - I32Add + I64Add) : o32); };
        get(s); i32(q ? 63 : 31); op(I32And);
        auto count = held(I32);
        get(count); op(If); c.u8(0x40);
        get(r); if (q) op(I32WrapI64); set(parity);
        logic({qt, r}, uint8_t(n));
        eval(N); set(fl[N]); eval(Z); set(fl[Z]);
        if (o->Shift == ShiftType::LSL) {
            if (n >= 32) { get(a); imm(q, 0); get(count); if (q) op(I64ExtendI32U); x(I32Sub); x(I32ShrU); if (q) op(I32WrapI64); }
            else { get(r); i32(n); op(I32ShrU); }
        } else { get(a); get(count); i32(1); op(I32Sub); if (q) op(I64ExtendI32U); x(I32ShrU); if (q) op(I32WrapI64); }
        if (o->InvertCF) { i32(~0u); op(I32Xor); }
        i32(1); op(I32And); set(fl[C]);
        if (o->Shift != ShiftType::ASR) { get(a); get(r); x(I32Xor); imm(q, n - 1); x(I32ShrU); if (q) op(I32WrapI64); i32(1); op(I32And); }
        else i32(0);
        set(fl[V]);
        op(End);
        for (auto &y : cur) y = {};
        return true;
    }
    case OP_ROTATEFLAGS: {
        auto o = h->C<IROp_RotateFlags>();
        const unsigned n = OpSizeToSize(o->Size) * 8;
        const bool q = n == 64;
        flush();
        auto r = cached(o->Result, q);
        g(o->Shift, q); if (q) { op(I64Eqz); op(I32Eqz); }
        op(If); c.u8(0x40);
        auto bit = [&](unsigned b) { get(r); imm(q, b); op(q ? I64ShrU : I32ShrU); if (q) op(I32WrapI64); i32(1); op(I32And); };
        bit(o->Left ? 0 : n - 1); op(I32Eqz); set(fl[C]); // the carry is kept inverted here
        bit(o->Left ? 0 : n - 2); bit(n - 1); op(I32Xor); set(fl[V]);
        op(End);
        return true;
    }
    // Wide multiplication and division.
    case OP_UMULL: g32(h->Args[0]); op(I64ExtendI32U); g32(h->Args[1]); op(I64ExtendI32U); op(I64Mul); def(id, I64); return true;
    case OP_SMULL: g32(h->Args[0]); op(I64ExtendI32S); g32(h->Args[1]); op(I64ExtendI32S); op(I64Mul); def(id, I64); return true;
    case OP_MULH: case OP_UMULH: {
        const bool s = h->Op == OP_MULH;
        if (w) { g64(h->Args[0]); g64(h->Args[1]); call(s ? "mulhs" : "mulhu", {I64, I64}, {I64}); def(id, I64); return true; }
        for (int i = 0; i < 2; i++) { g32(h->Args[i]); op(s ? I64ExtendI32S : I64ExtendI32U); }
        op(I64Mul); i64(32); op(I64ShrU); op(I32WrapI64); def(id, I32);
        return true;
    }
    case OP_DIV: case OP_UDIV: {
        const bool s = h->Op == OP_DIV;
        auto o = h->C<IROp_Div>(); // both have the same operands
        const bool upper = !o->Upper.IsInvalid();
        if (upper && size == 8) {
            f.state(); g64(o->Lower); g64(o->Upper); g64(o->Divisor); call(s ? "div128" : "udiv128", {I32, I64, I64, I64}, {});
            f.state(); f.mem(I64Load, EXTRA(scratch)); def(o->OutQuotient, I64);
            f.state(); f.mem(I64Load, EXTRA(scratch) + 8); def(o->OutRemainder, I64);
            return true;
        }
        const bool q = size == 8 || (upper && size == 4);
        const uint8_t qt = q ? I64 : I32;
        auto narrow = [&](OrderedNodeWrapper a) {
            if (q && size == 4) { g32(a); return op(s ? I64ExtendI32S : I64ExtendI32U); }
            g(a, q);
            if (size == 1) { if (s) op(I32Extend8S); else { i32(255); op(I32And); } }
            if (size == 2) { if (s) op(I32Extend16S); else { i32(65535); op(I32And); } }
        };
        if (!upper) narrow(o->Lower);
        else if (size == 4) { g32(o->Lower); op(I64ExtendI32U); g32(o->Upper); op(I64ExtendI32U); i64(32); op(I64Shl); op(I64Or); }
        else { g32(o->Lower); i32(65535); op(I32And); g32(o->Upper); i32(16); op(I32Shl); op(I32Or); }
        auto a = held(qt);
        narrow(o->Divisor);
        auto b = held(qt);
        auto x = [&](uint8_t o32) { op(q ? uint8_t(o32 - I32Add + I64Add) : o32); };
        // ARM gives 0 for a zero divisor and wraps the overflow; WebAssembly would trap.
        get(b); op(q ? I64Eqz : I32Eqz); op(If); c.u8(qt); imm(q, 0); op(Else);
        if (s) { get(b); imm(q, ~0ull); op(q ? I64Eq : I32Eq); op(If); c.u8(qt); imm(q, 0); get(a); x(I32Sub); op(Else); }
        get(a); get(b); x(s ? I32DivS : I32DivU);
        if (s) op(End);
        op(End);
        auto quot = held(qt);
        get(a); get(quot); get(b); x(I32Mul); x(I32Sub);
        auto rem = held(qt);
        auto out = [&](OrderedNodeWrapper to, uint32_t l) {
            get(l);
            if (q && size == 4) op(I32WrapI64);
            def(to, size == 8 ? I64 : I32);
        };
        out(o->OutQuotient, quot);
        out(o->OutRemainder, rem);
        return true;
    }
    // Bit fields.
    case OP_BFI: case OP_BFXIL: {
        auto o = h->C<IROp_Bfi>(); // both have the same operands
        const uint64_t m = mask(o->Width);
        const bool ins = h->Op == OP_BFI;
        g(o->Dest, w); imm(w, ~(ins ? m << o->lsb : m)); wide(I32And);
        g(o->Src, w);
        if (o->lsb && !ins) { imm(w, o->lsb); wide(I32ShrU); }
        imm(w, m); wide(I32And);
        if (o->lsb && ins) { imm(w, o->lsb); wide(I32Shl); }
        wide(I32Or);
        if (size < 4) { i32(uint32_t(mask(size * 8))); op(I32And); }
        def(id, t);
        return true;
    }
    case OP_BFE: {
        auto o = h->C<IROp_Bfe>();
        const bool q = w || o->lsb + o->Width > 32;
        g(o->Src, q); if (o->lsb) { imm(q, o->lsb); op(q ? I64ShrU : I32ShrU); }
        if (o->Width < (q ? 64 : 32)) { imm(q, mask(o->Width)); op(q ? I64And : I32And); }
        def(id, q ? I64 : I32);
        return true;
    }
    case OP_SBFE: {
        auto o = h->C<IROp_Sbfe>();
        g(o->Src, w); imm(w, bits - o->lsb - o->Width); wide(I32Shl); imm(w, bits - o->Width); wide(I32ShrS); def(id, t);
        return true;
    }
    case OP_EXTR: {
        auto o = h->C<IROp_Extr>();
        if (!o->LSB) { g(o->Lower, w); def(id, t); return true; }
        g(o->Lower, w); imm(w, o->LSB); wide(I32ShrU); g(o->Upper, w); imm(w, bits - o->LSB); wide(I32Shl); wide(I32Or); def(id, t);
        return true;
    }
    case OP_MASKGENERATEFROMBITWIDTH: {
        auto n = cached(h->Args[0], true);
        i64(~0ull); i64(~0ull); get(n); op(I64Shl); i64(~0ull); op(I64Xor); get(n); op(I64Eqz); op(SelectOp); def(id, I64);
        return true;
    }
    case OP_PDEP: case OP_PEXT:
        g64(h->Args[0]); g64(h->Args[1]); call(h->Op == OP_PDEP ? "pdep" : "pext", {I64, I64}, {I64});
        if (!w) op(I32WrapI64);
        def(id, t);
        return true;
    // Selection.
    case OP_NZCVSELECT: case OP_NZCVSELECTINCREMENT: {
        auto o = h->C<IROp_NZCVSelect>();
        g(o->TrueVal, w); g(o->FalseVal, w);
        if (h->Op == OP_NZCVSELECTINCREMENT) { imm(w, 1); wide(I32Add); }
        cond(o->Cond); op(SelectOp); def(id, t);
        return true;
    }
    case OP_NZCVSELECTV: {
        auto o = h->C<IROp_NZCVSelectV>();
        vec(o->TrueVal); vec(o->FalseVal); cond(o->Cond); op(SelectOp); done(node, size);
        return true;
    }
    case OP_SELECT: {
        auto o = h->C<IROp_Select>();
        g(o->TrueVal, w); g(o->FalseVal, w); compare(o->Cond, o->Cmp1, o->Cmp2, o->CompareSize); op(SelectOp); def(id, t);
        return true;
    }
    // Leaving the block.
    case OP_JUMP: flush(); jump(h->Args[0]); ended = true; return true;
    case OP_CONDJUMP: {
        auto o = h->C<IROp_CondJump>();
        if (o->FromNZCV) cond(o->Cond); else compare(o->Cond, o->Cmp1, o->Cmp2, o->CompareSize);
        auto k = held(I32);
        flush();
        get(k); op(If); c.u8(0x40); nest++;
        jump(o->TrueBlock);
        nest--; op(End);
        jump(o->FalseBlock);
        ended = true;
        return true;
    }
    case OP_THREADREMOVECODEENTRY: stale = true; return true;
    case OP_VALIDATECODE: {
        auto o = h->C<IROp_ValidateCode>();
        const uint8_t *old = o->CodeOriginal.data();
        g32(o->Address);
        auto a = held(I32);
        i32(0);
        for (unsigned at = 0, n; at < o->CodeLength; at += n) {
            n = o->CodeLength - at >= 4 ? 4 : o->CodeLength - at >= 2 ? 2 : 1;
            uint32_t v = 0;
            memcpy(&v, old + at, n);
            get(a); load(n, false, at); i32(v); op(I32Xor); op(I32Or);
        }
        op(I32Eqz); op(I32Eqz); op(I64ExtendI32U); def(id, I64);
        return true;
    }
    case OP_EXITFUNCTION: exitTo(h->C<IROp_ExitFunction>()); return true;
    case OP_SYSCALL: leave(Syscall); return true;
    case OP_BREAK: {
        auto o = h->C<IROp_Break>();
        f.state(); i32(o->Reason.Signal | o->Reason.TrapNumber << 8 | o->Reason.si_code << 16); f.mem(I32Store, EXTRA(trap));
        f.state(); i32(o->Reason.ErrorRegister); f.mem(I32Store, EXTRA(error));
        leave(Break);
        return true;
    }
    case OP_CALLBACKRETURN: case OP_THUNK: leave(Unsupported); return true;
    case OP_CPUID: case OP_XGETBV: {
        const bool x = h->Op == OP_XGETBV;
        f.state(); i32(EXTRA(scratch)); op(I32Add);
        if (x) { g32(h->C<IROp_XGetBV>()->Function); call("xgetbv", {I32, I32}, {}); }
        else { auto o = h->C<IROp_CPUID>(); g32(o->Function); g32(o->Leaf); call("cpuid", {I32, I32, I32}, {}); }
        auto out = [&](OrderedNodeWrapper a, int i) { f.state(); f.mem(I32Load, EXTRA(scratch) + i * 4); def(a, I32); };
        if (x) { auto o = h->C<IROp_XGetBV>(); out(o->OutEAX, 0); out(o->OutEDX, 1); }
        else { auto o = h->C<IROp_CPUID>(); out(o->OutEAX, 0); out(o->OutEBX, 1); out(o->OutECX, 2); out(o->OutEDX, 3); }
        return true;
    }
    case OP_CYCLECOUNTER: call("cycles", {}, {I64}); def(id, I64); return true;
    case OP_PROCESSORID: vals[id] = {I64, 0, true, 0}; return true;
    case OP_RDRAND: call("random", {}, {I64}); def(id, I64); for (int i = 0; i < 4; i++) konst(i, false); return true;
    case OP_GETROUNDINGMODE: f.state(); f.mem(I32Load, EXTRA(rounding)); def(id, I32); return true;
    case OP_SETROUNDINGMODE: f.state(); g32(h->C<IROp_SetRoundingMode>()->RoundMode); f.mem(I32Store, EXTRA(rounding)); return true;
    case OP_PUSHROUNDINGMODE:
        f.state(); f.mem(I32Load, EXTRA(rounding)); def(id, I32);
        f.state(); get(vals[id].l); i32(~3u); op(I32And); i32(h->C<IROp_PushRoundingMode>()->RoundMode); op(I32Or); f.mem(I32Store, EXTRA(rounding));
        return true;
    case OP_POPROUNDINGMODE: f.state(); g32(h->Args[0]); f.mem(I32Store, EXTRA(rounding)); return true;
    default: return false;
    }
}
