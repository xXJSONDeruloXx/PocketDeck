// Part of FEX's Source/Windows/WOW64/Module.cpp (patch.py): runs guest code in WebKit in place of FEX's JIT when the app asks for it.
#include "fexwasm/code.h"
#include "fexwasm/emit.h"
#include "fexwasm/sync.h"
#include "fexwasm/wine/calls.h"

extern "C" NTSTATUS WINAPI NtReadVirtualMemory(HANDLE, const void*, void*, SIZE_T, SIZE_T*);
extern "C" NTSTATUS WINAPI NtRaiseException(EXCEPTION_RECORD*, CONTEXT*, BOOL);
NTSTATUS BTCpuSetContext(HANDLE Thread, HANDLE Process, void* Unk, WOW64_CONTEXT* Context);

// Room at the end of the code for the pieces that signed.py (ROOM) adds. The linker sorts sections by what follows the $.
asm(".section .text$zzz,\"xr\"\n .p2align 4\n .fill 4096, 4, 0xd4201b80\n .text");

namespace WebCpu {
static unixlib_handle_t Calls;
static uint64_t Process;
static fexwasm::Code* Code;
static uint32_t Segments; // guest address of the segment tables that translated code reads, one for each thread
constexpr uint32_t SegmentsSize = 32 * sizeof(FEXCore::Core::CPUState::gdt_segment);

static NTSTATUS Call(fexwasm::WebCpuCall Function, void* Args) {
  return WineUnixCall(Calls, Function, Args);
}

// FEXWASM_TRACE=1: what led to the first exceptions of the process.
struct Trace {
  struct Exit {
    uint32_t Reason, Rip, Eax, Esp;
  } Last[32];
  uint32_t Count {};
  static bool On() {
    static const bool Set = [] { const char* E = getenv("FEXWASM_TRACE"); return E && *E == '1'; }();
    return Set;
  }
  void Add(uint32_t Reason, const FEXCore::Core::CPUState& S) {
    Last[Count++ % 32] = {Reason, static_cast<uint32_t>(S.rip), static_cast<uint32_t>(S.gregs[0]), static_cast<uint32_t>(S.gregs[4])};
  }
  static uint32_t Word(uint32_t Address) {
    uint32_t V = 0xdeaddead;
    SIZE_T Got {};
    NtReadVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(GuestWindow::Base + Address), &V, sizeof(V), &Got);
    return V;
  }
  void Print(const FEXCore::Core::CPUState& S, const char* What) {
    static std::atomic<int> Times {};
    if (!On() || Times++ >= 4) {
      return;
    }
    IosRawReport("E [fexwasm] {} after {} exits, rip {:#x}, fs {:#x} base {:#x}", What, Count, S.rip, S.fs_idx, S.fs_cached);
    IosRawReport("E [fexwasm] eax {:#x} ecx {:#x} edx {:#x} ebx {:#x} esp {:#x} ebp {:#x} esi {:#x} edi {:#x}", S.gregs[0], S.gregs[1],
                 S.gregs[2], S.gregs[3], S.gregs[4], S.gregs[5], S.gregs[6], S.gregs[7]);
    const uint32_t Esp = S.gregs[4], Ebp = S.gregs[5];
    for (uint32_t i = 0; i < 24; i += 6) {
      IosRawReport("E [fexwasm] stack+{:#x}: {:#x} {:#x} {:#x} {:#x} {:#x} {:#x}", i * 4, Word(Esp + i * 4), Word(Esp + i * 4 + 4),
                   Word(Esp + i * 4 + 8), Word(Esp + i * 4 + 12), Word(Esp + i * 4 + 16), Word(Esp + i * 4 + 20));
    }
    const uint32_t Back = Word(Esp), Fs = S.fs_cached;
    IosRawReport("E [fexwasm] code before the return address {:#x}: {:08x} {:08x} {:08x} {:08x}, fs:c0 {:#x}, fs:18 {:#x}", Back, Word(Back - 16), Word(Back - 12),
                 Word(Back - 8), Word(Back - 4), Word(Fs + 0xc0), Word(Fs + 0x18));
    for (uint32_t i = 0, F = Ebp; i < 6 && F > 0x10000; i++, F = Word(F)) {
      IosRawReport("E [fexwasm] frame {:#x} returns to {:#x}", F, Word(F + 4));
    }
    for (uint32_t i = Count > 32 ? Count - 32 : 0; i < Count; i++) {
      const auto& E = Last[i % 32];
      IosRawReport("E [fexwasm] exit {}: reason {} rip {:#x} eax {:#x} esp {:#x}", i, E.Reason, E.Rip, E.Eax, E.Esp);
    }
    fexwasm::WebCpuDump A {Process, {static_cast<uint32_t>(S.rip)}};
    for (int i = 0; i < 8; i++) {
      A.registers[1 + i] = S.gregs[i];
    }
    Call(fexwasm::kDump, &A);
  }
};

} // namespace WebCpu
struct WebCpuThread final : fexwasm::Port {
  uint64_t Link {};
  uint32_t Index {};
  WebCpu::Trace* Trail {};
  fexwasm::Pause Pause {};
  EXCEPTION_RECORD Record; // not on the stack, which NtRaiseException overwrites from the entry context on
  fexwasm::Step run(uint8_t* State, uint32_t Size, uint32_t Rip) override {
    fexwasm::WebCpuRun A {WebCpu::Process, Link, reinterpret_cast<uint64_t>(State), Index, Size, Rip, {}, {}};
    WebCpu::Call(fexwasm::kRun, &A);
    return A.step;
  }
  fexwasm::Step answer(const uint32_t* Values, uint8_t* State, uint32_t Size) override {
    fexwasm::WebCpuRun A {WebCpu::Process, Link, reinterpret_cast<uint64_t>(State), Index, Size, 0, {}, {}};
    memcpy(A.values, Values, sizeof(A.values));
    WebCpu::Call(fexwasm::kAnswer, &A);
    return A.step;
  }
  bool install(uint32_t Unit, const uint64_t* Entries, uint32_t Count, const uint8_t* Wasm, uint32_t Size) override {
    fexwasm::WebCpuInstall A {WebCpu::Process, Link, reinterpret_cast<uint64_t>(Entries), reinterpret_cast<uint64_t>(Wasm), Index, Unit, Count, Size};
    return !WebCpu::Call(fexwasm::kInstall, &A);
  }
  void forget(const uint32_t* Units, uint32_t Count) override {
    fexwasm::WebCpuForget A {WebCpu::Process, Link, reinterpret_cast<uint64_t>(Units), Count};
    WebCpu::Call(fexwasm::kForget, &A);
  }
  bool paused() override {
    return Pause.asked;
  }
};

namespace WebCpu {
static bool Active() {
  return Code != nullptr;
}

static fexwasm::Range Query(void*, uint64_t Address) {
  const auto Info = SyscallHandler->QueryGuestExecutableRange(nullptr, Address);
  return {Info.Base, Info.Size, Info.Writable, Info.Writable};
}

static bool Engine(void*, uint64_t Address) {
  MEMORY_BASIC_INFORMATION Info;
  return !NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(GuestWindow::Base + Address), MemoryBasicInformation, &Info, sizeof(Info), nullptr) &&
         Info.Type == MEM_PRIVATE;
}

// At the end of BTCpuProcessInit
static void ProcessInit() {
  if (pieces::active()) {
    return;
  }
  const char* On = getenv("FEXWASM");
  if (!On || *On != '1') {
    return;
  }
  const char* Env = getenv("FEXWASM_CALLS");
  if (!Env || !*Env || !GuestWindow::Base) {
    IOS_WOW64_REPORT_AND_DIE("[fexwasm] asked for, but not there");
  }
  Calls = strtoull(Env, nullptr, 16);
  fexwasm::WebCpuInit A {GuestWindow::Base, 0, 0, static_cast<uint32_t>(reinterpret_cast<uint64_t>(BridgeInstrs::UnixCall))};
  if (Call(fexwasm::kInit, &A)) {
    IOS_WOW64_REPORT_AND_DIE("[fexwasm] the web page did not start");
  }
  Process = A.process;

  void* Address {};
  SIZE_T Size = fexwasm::kMostThreads * SegmentsSize;
  if (NtAllocateVirtualMemory(NtCurrentProcess(), &Address, (1U << 31) - 1, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) {
    IOS_WOW64_REPORT_AND_DIE("[fexwasm] no memory for the segment tables");
  }
  Segments = static_cast<uint32_t>(GuestWindow::ToGuest(reinterpret_cast<uint64_t>(Address)));

  fexwasm::Config Config {};
  Config.window = GuestWindow::Base;
  Config.storeMap = A.storeMap;
  Config.embedded = true;
  FEX_CONFIG_OPT(ReducedX87, X87REDUCEDPRECISION);
  Config.reducedX87 = ReducedX87();
  Code = new fexwasm::Code(Config, Query, nullptr, Engine);
  IosRawReport("E [fexwasm] guest code runs in WebKit, window {:#x}, state bytes at {:#x}", GuestWindow::Base, A.storeMap);
}

static WebCpuThread* ThreadInit() {
  auto* T = new WebCpuThread();
  fexwasm::WebCpuOpen A {Process, 0, 0, reinterpret_cast<uint64_t>(&T->Pause)};
  if (Call(fexwasm::kOpen, &A)) {
    IOS_WOW64_REPORT_AND_DIE("[fexwasm] no worker for a thread");
  }
  T->Link = A.link;
  T->Index = A.index;
  return T;
}
static void ThreadTerm(WebCpuThread* T) {
  if (T) {
    fexwasm::WebCpuOpen A {Process, T->Link, T->Index, 0};
    Call(fexwasm::kClose, &A);
    delete T->Trail;
    delete T;
  }
}

// Size 0: all of the allocation or view there, as VirtualFree and UnmapViewOfFile name it. They call before it goes, and after it, when nothing is left.
static void Forget(const void* Address, uint64_t Size) {
  if (!Active()) {
    return;
  }
  if (!Address) {
    Code->forget(0, ~0ULL);
    return;
  }
  auto Host = reinterpret_cast<uint64_t>(Address);
  if (Host < 1ULL << 32) {
    Host += GuestWindow::Base;
  }
  if (!GuestWindow::Contains(Host)) {
    return;
  }
  if (!Size) {
    MEMORY_BASIC_INFORMATION Info;
    const auto At = [&](uint64_t Where) {
      return !NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(Where), MemoryBasicInformation, &Info, sizeof(Info), nullptr) &&
             Info.State != MEM_FREE;
    };
    if (!At(Host)) {
      return;
    }
    void* const Base = Info.AllocationBase;
    uint64_t End;
    do {
      End = reinterpret_cast<uint64_t>(Info.BaseAddress) + Info.RegionSize;
    } while (At(End) && Info.AllocationBase == Base);
    Host = reinterpret_cast<uint64_t>(Base);
    Size = End - Host;
  }
  const uint64_t Low = GuestWindow::ToGuest(Host) & ~0xFFFULL;
  Code->forget(Low, Low + Size + 0x1000);
}

// Before a thread does anything but run guest code: its registers go where other threads read them, and it stops when one has asked for that meanwhile.
// True when it goes on somewhere else, after a SetThreadContext.
static bool Leave(TLS TLS, WebCpuThread* T) {
  Context::FlushCpuAreaForExit(TLS);
  T->Pause.inside = 0;
  std::atomic_signal_fence(std::memory_order::seq_cst);
  if (!T->Pause.asked) {
    return false;
  }
  T->Pause.asked = 0;
  Call(fexwasm::kPause, nullptr);
  if (!Context::ConsumeCpuAreaReset(TLS.TEB)) {
    return false;
  }
  WOW64_CONTEXT* Wow;
  RtlWow64GetCurrentCpuArea(nullptr, reinterpret_cast<void**>(&Wow), nullptr);
  Context::LoadStateFromWowContext(TLS.ThreadState(), GetWowTEB(CurrentTEB()), Wow);
  return true;
}

// In place of CTX->ExecuteThread. Leaves only by an exception, or by what a system call does.
static void Simulate(TLS TLS, WebCpuThread*& T) {
  using State = FEXCore::Core::CPUState;
  auto* Frame = TLS.ThreadState()->CurrentFrame;
  if (!T) {
    T = ThreadInit();
  }
  alignas(16) uint8_t Buffer[fexwasm::kExtra + sizeof(fexwasm::Extra)] {};
  static_assert(sizeof(State) <= fexwasm::kExtra);
  auto& Guest = *reinterpret_cast<State*>(Buffer);
  auto& Extra = *reinterpret_cast<fexwasm::Extra*>(Buffer + fexwasm::kExtra);
  if (!T->Trail) {
    T->Trail = new Trace(); // this module has no thread_local variables
  }
  Trace& Trail = *T->Trail;
  for (;;) {
    T->Pause.inside = 1;
    std::atomic_signal_fence(std::memory_order::seq_cst);
    memcpy(Buffer, &Frame->State, sizeof(State));
    const uint32_t Table = Segments + T->Index * SegmentsSize;
    void* Ours = reinterpret_cast<void*>(GuestWindow::Base + Table);
    const void* Theirs = Frame->State.segment_arrays[State::SEGMENT_ARRAY_INDEX_GDT];
    if (memcmp(Ours, Theirs, SegmentsSize)) {
      memcpy(Ours, Theirs, SegmentsSize); // the one entry in use has the thread's TEB
    }
    for (auto& Array : Guest.segment_arrays) {
      Array = reinterpret_cast<State::gdt_segment*>(static_cast<uintptr_t>(Table));
    }
    Extra = {};
    Extra.rounding = ((Guest.mxcsr >> 13) & 3) | ((Guest.mxcsr >> 13) & 4);
    const uint32_t Reason = Code->execute(*T, Buffer, sizeof(Buffer));
    memcpy(Guest.segment_arrays, Frame->State.segment_arrays, sizeof(Guest.segment_arrays));
    memcpy(&Frame->State, Buffer, sizeof(State));

    if (Trace::On()) {
      Trail.Add(Reason, Frame->State);
    }
    if (Leave(TLS, T) || Reason == fexwasm::Paused) {
      continue;
    }
    if (Reason == fexwasm::Syscall) {
      CONTEXT* const Entry = TLS.EntryContext();
      WowSyscallHandler::HandleSyscallImpl(Frame, nullptr);
      TLS.EntryContext() = Entry; // a callback has had its own
      continue;
    }

    Trail.Print(Frame->State, "exception");
    auto& Fault = Frame->SynchronousFaultData;
    Fault.FaultToTopAndGeneratedException = true;
    if (Reason == fexwasm::Break) {
      Fault.Signal = Extra.trap & 0xFF;
      Fault.TrapNo = (Extra.trap >> 8) & 0xFF;
      Fault.si_code = Extra.trap >> 16;
      Fault.err_code = Extra.error;
    } else {
      IosRawReport("E [fexwasm] cannot translate {:#x}: {}", Frame->State.rip, Code->error.c_str());
      Fault.Signal = FEXCore::Core::FAULT_SIGILL;
    }
    WOW64_CONTEXT Wow {.ContextFlags = WOW64_CONTEXT_ALL};
    Context::StoreWowContextFromState(TLS.ThreadState(), &Wow);
    auto& Record = T->Record;
    Record = {.ExceptionCode = static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION)}; // stays for a jump to where no code is
    Record = FEX::Windows::HandleGuestException(Fault, Record, Wow.Eip, Wow.Eax, Wow.Ecx);
    if (Record.ExceptionCode == EXCEPTION_SINGLE_STEP) {
      Wow.EFlags &= ~(1 << FEXCore::X86State::RFLAG_TF_RAW_LOC);
    }
    BTCpuSetContext(GetCurrentThread(), GetCurrentProcess(), nullptr, &Wow);
    Context::UnlockJITContext(TLS);
    NtRaiseException(&Record, TLS.EntryContext(), TRUE);
  }
}
} // namespace WebCpu
