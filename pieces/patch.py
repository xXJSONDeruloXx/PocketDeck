"""Makes FEX run its code with the ready-made pieces: patch.py <FEX source> [untouched FEX source]. Changes nothing until pieces::start is called with a library, but FEX uses two registers less."""
import pathlib
import shutil
import sys

root = pathlib.Path(sys.argv[1])
from_ = pathlib.Path(sys.argv[-1])
here = pathlib.Path(__file__).parent
core = "FEXCore/Source/Interface/Core/"
INCLUDE = '#include "Interface/Core/Pieces/pieces.h"\n'


def edit(name, pairs, include=False):
    path = root / name
    text = (from_ / name).read_text()
    if "PIECES" in text or "pieces::" in text:
        return
    for a, b, n in pairs:
        if text.count(a) != n:
            raise SystemExit("%s: %d times, not %d: %s" % (name, text.count(a), n, a))
        text = text.replace(a, b)
    if include:
        at = text.index("#include")
        text = text[:at] + INCLUDE + text[at:]
    if text != path.read_text():  # what did not change is not built again
        path.write_text(text)


out = root / core / "Pieces"
out.mkdir(exist_ok=True)
for name in ("pieces.h", "pieces.cpp", "simulate.cpp"):
    if (here / name).exists() and (not (out / name).exists() or (out / name).read_bytes() != (here / name).read_bytes()):
        shutil.copyfile(here / name, out / name)

R = "ARMEmitter::Reg::r%d"
X = "ARMEmitter::XReg::x%d"
listed = lambda regs: ", ".join(R % r for r in regs)
# ARM64EC: the return stack that would need x17 is not in use on iOS, and AF moves from x24 to x14. PIECES_EC_REGISTERS gives any other build these registers, for tests.
OTHER = "#if !defined(ARCHITECTURE_arm64ec) && !defined(PIECES_EC_REGISTERS)\n"
edit(core + "ArchHelpers/Arm64Emitter.h", [
    ("#ifndef ARCHITECTURE_arm64ec\n", OTHER, 1),
    ("constexpr auto REG_AF = ARMEmitter::Reg::r24;\n", "constexpr auto REG_AF = ARMEmitter::Reg::r14; // PIECES: x17 and x24 belong to pieces.cpp\n", 1),
    ("constexpr auto EC_ENTRY_CPUAREA_REG = ARMEmitter::XReg::x17;\n", "constexpr auto EC_ENTRY_CPUAREA_REG = ARMEmitter::XReg::x16; // pieces_enter_ec has it there\n", 1),
    ("#elif defined(FEX_CALLRET_STACK_UNUSED)\n", "#elif defined(FEX_CALLRET_STACK_UNUSED) || defined(PIECES_EC_REGISTERS)\n", 1),
])
edit(core + "ArchHelpers/Arm64Emitter.cpp", [
    ("namespace x64 {\n#ifndef ARCHITECTURE_arm64ec\n", "namespace x64 {\n" + OTHER, 1),
    ("    ARMEmitter::Reg::r6, ARMEmitter::Reg::r7, ARMEmitter::Reg::r14, ARMEmitter::Reg::r15, ARMEmitter::Reg::r16, ARMEmitter::Reg::r30,\n  };\n",
     "    %s,\n  };\n" % listed((6, 7, 15, 16, 30)), 1),
    ("  constexpr std::array<ARMEmitter::Register, 6> RA = {\n    ARMEmitter::Reg::r6,", "  constexpr std::array<ARMEmitter::Register, 5> RA = {\n    ARMEmitter::Reg::r6,", 1),
    ("""  constexpr std::array<ARMEmitter::Register, 5> PreserveAll_Dynamic = {ARMEmitter::Reg::r6, ARMEmitter::Reg::r7, ARMEmitter::Reg::r16,
                                                                       ARMEmitter::Reg::r17, ARMEmitter::Reg::r30};
""", "  constexpr std::array<ARMEmitter::Register, 4> PreserveAll_Dynamic = {%s};\n" % listed((6, 7, 16, 30)), 1),
    ("""  constexpr std::array<ARMEmitter::Register, 7> NotPreserved_Dynamic = {ARMEmitter::Reg::r6,  ARMEmitter::Reg::r7,  ARMEmitter::Reg::r14,
                                                                        ARMEmitter::Reg::r15, ARMEmitter::Reg::r16, ARMEmitter::Reg::r17,
                                                                        ARMEmitter::Reg::r30};

  constexpr unsigned RAPairs = 4;
""", "  constexpr std::array<ARMEmitter::Register, 5> NotPreserved_Dynamic = RA;\n\n  constexpr unsigned RAPairs = 2;\n", 1),
    ("""  constexpr std::array<ARMEmitter::Register, 7> RA = {
    // All these callee saved
    ARMEmitter::Reg::r20, ARMEmitter::Reg::r21, ARMEmitter::Reg::r22, ARMEmitter::Reg::r23,
    ARMEmitter::Reg::r24, ARMEmitter::Reg::r30, ARMEmitter::Reg::r18,
  };

  constexpr unsigned RAPairs = 4;
""", """  // PIECES: x23 and x24 belong to pieces.cpp
  constexpr std::array<ARMEmitter::Register, 4> RA = {%s};

  constexpr unsigned RAPairs = 2;
""" % listed((20, 21, 22, 30)), 1),
    ("""  constexpr std::array<ARMEmitter::Register, 14> RA = {
    // All these callee saved
    ARMEmitter::Reg::r20,
    ARMEmitter::Reg::r21,
    ARMEmitter::Reg::r22,
    ARMEmitter::Reg::r23,

    // Registers only available on 32-bit
    // All these are caller saved (except for r19).
    ARMEmitter::Reg::r12,
    ARMEmitter::Reg::r13,
    ARMEmitter::Reg::r14,
    ARMEmitter::Reg::r15,
    ARMEmitter::Reg::r16,
    ARMEmitter::Reg::r17,
    ARMEmitter::Reg::r29,
    ARMEmitter::Reg::r30,
""", """  // PIECES: x17 and x29 belong to pieces.cpp
  constexpr std::array<ARMEmitter::Register, 12> RA = {
    %s,
""" % listed((20, 21, 22, 23, 12, 13, 14, 15, 16, 30)), 1),
    ("  constexpr unsigned RAPairs = 10;\n", "  constexpr unsigned RAPairs = 8;\n", 1),
    # What saves them all has the ones of pieces.cpp already, whose values may not come from a stack.
    ("    {%s, %s},\n    {%s, %s},\n    {%s, %s},\n    {%s, %s},\n  }};\n" % tuple(X % r for r in (23, 24, 25, 26, 27, 28, 29, 30)),
     "    {%s, %s},\n    {%s, %s},\n    {ARMEmitter::XReg::zr, %s},\n  }};\n" % tuple(X % r for r in (25, 26, 27, 28, 30)), 1),
    ("    {%s, %s},\n    {%s, %s},\n    {%s, %s},\n    {%s, %s},\n" % tuple(X % r for r in (29, 30, 27, 28, 25, 26, 23, 24)),
     "    {ARMEmitter::XReg::zr, %s},\n    {%s, %s},\n    {%s, %s},\n" % tuple(X % r for r in (30, 27, 28, 25, 26)), 1),
    ("std::pair<ARMEmitter::XRegister, ARMEmitter::XRegister>, 6> CalleeSaved", "std::pair<ARMEmitter::XRegister, ARMEmitter::XRegister>, 5> CalleeSaved", 2),
])
edit(core + "CPUBackend.cpp", [
    ("\n    Ptr = static_cast<uint8_t*>(FEXCore::Allocator::VirtualAlloc(Size, true));\n", "\n    Ptr = static_cast<uint8_t*>(pieces::active() ? pieces::allocate(Size) : FEXCore::Allocator::VirtualAlloc(Size, true));\n", 1),
    ("      Ptr = static_cast<uint8_t*>(FEXCore::Allocator::VirtualAlloc(Size, true));\n", "      Ptr = static_cast<uint8_t*>(pieces::active() ? pieces::allocate(Size) : FEXCore::Allocator::VirtualAlloc(Size, true));\n", 1),
    ("AllocateNew(INITIAL_CODE_SIZE);", "AllocateNew(pieces::active() ? pieces::kBuffer : INITIAL_CODE_SIZE);", 2),
    ("return AllocateNew(NewCodeBufferSize);", "return AllocateNew(pieces::active() ? pieces::kBuffer : NewCodeBufferSize);", 1),
    ("    FEXCore::Allocator::VirtualFree(Ptr, AllocatedSize);\n", "    pieces::active() ? pieces::release(Ptr, AllocatedSize) : (void)FEXCore::Allocator::VirtualFree(Ptr, AllocatedSize);\n", 1),
], True)
edit(core + "Dispatcher/Dispatcher.cpp", [
    ("  : Arm64Emitter(ctx, FEXCore::Allocator::VirtualAlloc(MAX_DISPATCHER_CODE_SIZE, true), MAX_DISPATCHER_CODE_SIZE)\n",
     "  : Arm64Emitter(ctx, pieces::active() ? pieces::allocate(MAX_DISPATCHER_CODE_SIZE) : FEXCore::Allocator::VirtualAlloc(MAX_DISPATCHER_CODE_SIZE, true), MAX_DISPATCHER_CODE_SIZE)\n", 1),
    ("    FEXCore::Allocator::VirtualFree(GetBufferBase(), BufferSize);\n", "    pieces::active() ? pieces::release(GetBufferBase(), BufferSize) : (void)FEXCore::Allocator::VirtualFree(GetBufferBase(), BufferSize);\n", 1),
    ("  // sys_icache_invalidate is from libkern (Apple-native only). When cross-\n", "  pieces::changed(GetBufferBase(), End - reinterpret_cast<uint64_t>(GetBufferBase()));\n  // sys_icache_invalidate is from libkern (Apple-native only). When cross-\n", 1),
], True)
edit(core + "Dispatcher/Dispatcher.h", [
    ("    DispatchPtr(Frame, false);\n", "    pieces::active() ? pieces::enter(reinterpret_cast<uint64_t>(DispatchPtr), reinterpret_cast<uint64_t>(Frame), 0) : DispatchPtr(Frame, false);\n", 1),
    ("    CallbackPtr(Frame, RIP);\n", "    pieces::active() ? pieces::enter(reinterpret_cast<uint64_t>(CallbackPtr), reinterpret_cast<uint64_t>(Frame), RIP) : CallbackPtr(Frame, RIP);\n", 1),
], True)
path = root / core / "JIT/JIT.cpp"
text = (from_ / core / "JIT/JIT.cpp").read_text()
if "pieces::" not in text:
    for what, n in (("CallerAddress", 2), ("JumpThunkStartAddress", 2)):
        a = "#ifdef __APPLE__\n  __builtin___clear_cache(reinterpret_cast<char*>(FEXCore::DualMap::WriteAddr(reinterpret_cast<uint8_t*>(%s))),\n" % what
        b = a.replace("  __builtin", "    __builtin")
        found = text.count(a) + text.count(b)
        if found != n:
            raise SystemExit("JIT.cpp: %d of %s" % (found, what))
        for s in (a, b):
            text = text.replace(s, "  pieces::changed(reinterpret_cast<void*>(%s), 4);\n" % what + s)
    a = "  /* perf-silenced */ // LogMan::Msg::IFmt(\"[iOS] Arm64JIT: CompileCode done, returning\");\n"
    a = a if text.count(a) == 1 else "  DebugData->HostCodeSize = CodeData.Size;\n"
    if text.count(a) != 1:
        raise SystemExit("JIT.cpp: the end of CompileCode")
    text = text.replace(a, "  pieces::changed(CodeBegin, CodeOnlySize);\n" + a)
    at = text.index("#include")
    text = text[:at] + INCLUDE + text[at:]
    if text != path.read_text():
        path.write_text(text)
edit("FEXCore/Source/Utils/ArchHelpers/Arm64.cpp", [
    ("static void ClearICache(void* Begin, std::size_t Length) {\n", "static void ClearICache(void* Begin, std::size_t Length) {\n  pieces::changed(Begin, Length);\n", 1),
], True)
edit("FEXCore/Source/CMakeLists.txt", [("  Interface/Core/JIT/JIT.cpp\n", "  Interface/Core/JIT/JIT.cpp\n  Interface/Core/Pieces/pieces.cpp # PIECES\n  Interface/Core/Pieces/library$<$<STREQUAL:${MINGW_TRIPLE},arm64ec-w64-mingw32>:64>.S\n", 1)])
print("FEX runs its code with pieces")
