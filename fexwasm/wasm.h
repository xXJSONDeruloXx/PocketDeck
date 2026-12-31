// Minimal WebAssembly binary writer.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace wasm {
enum Type : uint8_t { None = 0, I32 = 0x7f, I64 = 0x7e, F32 = 0x7d, F64 = 0x7c, V128 = 0x7b };

struct Bytes : std::vector<uint8_t> {
    void u8(uint8_t v) { push_back(v); }
    void uleb(uint64_t v) {
        do {
            uint8_t b = v & 127;
            v >>= 7;
            push_back(b | (v ? 128 : 0));
        } while (v);
    }
    void sleb(int64_t v) {
        for (;;) {
            uint8_t b = v & 127;
            v >>= 7;
            if ((v == 0 && !(b & 64)) || (v == -1 && (b & 64))) return push_back(b);
            push_back(b | 128);
        }
    }
    void append(const Bytes &o) { insert(end(), o.begin(), o.end()); }
    void name(const std::string &s) {
        uleb(s.size());
        insert(end(), s.begin(), s.end());
    }
    void section(uint8_t id, const Bytes &body) {
        u8(id);
        uleb(body.size());
        append(body);
    }
};

struct FuncType {
    std::vector<uint8_t> params, results;
    bool operator==(const FuncType &) const = default;
};

enum Op : uint8_t {
    Unreachable = 0x00, Nop = 0x01, Block = 0x02, Loop = 0x03, If = 0x04, Else = 0x05, End = 0x0b, Br = 0x0c, BrIf = 0x0d,
    BrTable = 0x0e, Return = 0x0f, Call = 0x10, CallIndirect = 0x11, ReturnCall = 0x12, ReturnCallIndirect = 0x13, Drop = 0x1a, SelectOp = 0x1b,
    LocalGet = 0x20, LocalSet = 0x21, LocalTee = 0x22, GlobalGet = 0x23, GlobalSet = 0x24,
    I32Load = 0x28, I64Load = 0x29, I32Load8U = 0x2d, I32Load16U = 0x2f, I64Load8S = 0x30,
    I32Store = 0x36, I64Store = 0x37, I32Store8 = 0x3a, I32Store16 = 0x3b,
    I32Const = 0x41, I64Const = 0x42,
    I32Eqz = 0x45, I32Eq, I32Ne, I32LtS, I32LtU, I32GtS, I32GtU, I32LeS, I32LeU, I32GeS, I32GeU,
    I64Eqz = 0x50, I64Eq, I64Ne, I64LtS, I64LtU, I64GtS, I64GtU, I64LeS, I64LeU, I64GeS, I64GeU,
    F32Eq = 0x5b, F32Ne, F32Lt, F32Gt, F32Le, F32Ge, F64Eq, F64Ne, F64Lt, F64Gt, F64Le, F64Ge,
    I32Clz = 0x67, I32Ctz, I32Popcnt, I32Add, I32Sub, I32Mul, I32DivS, I32DivU, I32RemS, I32RemU,
    I32And, I32Or, I32Xor, I32Shl, I32ShrS, I32ShrU, I32Rotl, I32Rotr,
    I64Clz = 0x79, I64Ctz, I64Popcnt, I64Add, I64Sub, I64Mul, I64DivS, I64DivU, I64RemS, I64RemU,
    I64And, I64Or, I64Xor, I64Shl, I64ShrS, I64ShrU, I64Rotl, I64Rotr,
    F64Abs = 0x99, F64Neg = 0x9a, F64Sqrt = 0x9f, F64Add = 0xa0, F64Sub, F64Mul, F64Div,
    F32Sqrt = 0x91, F32Add = 0x92, F32Sub, F32Mul, F32Div,
    F32Load = 0x2a, F64Load = 0x2b, F32Store = 0x38, F64Store = 0x39,
    F32Demote = 0xb6, F64Promote = 0xbb, I64ReinterpretF64 = 0xbd, I32WrapI64 = 0xa7, I64ExtendI32S = 0xac, I64ExtendI32U = 0xad,
    F32ConvertI32S = 0xb2, F32ConvertI64S = 0xb4, F64ConvertI32S = 0xb7, F64ConvertI64S = 0xb9,
    I32Extend8S = 0xc0, I32Extend16S = 0xc1, I64Extend8S = 0xc2, I64Extend16S = 0xc3, I64Extend32S = 0xc4,
};
}
