# FEX to WebAssembly

Runs x86 and x86-64 code in WebKit, for the mode that works without a JIT unlock. FEX's own decoder and IR passes do the translation; this folder replaces only its last step, the ARM64 code generator.

| File | Purpose |
| --- | --- |
| `translate.cpp` | keeps one FEX context and turns a guest address into a WebAssembly module of linked blocks |
| `emit.cpp`, `ops_*.inc` | FEX IR to WebAssembly |
| `helpers.cpp` | x87, string compares and other long operations, built from FEX's fallback code |
| `runtime.cpp`, `sync.h`, `worker.mjs` | keep native memory and the web's equal and pass control between them, see `RUNTIME.md` |
| `wine/` | the connection to Wine and FEX's WoW64 module in the app; `make.sh` builds it |
| `test/run.mjs` | runs FEX's own assembly tests through all of it |
| `test/x87_random.py` | compares the x87 results of two builds in random programs |
| `test/random32.py` | compares random 32-bit programs with the PC's own CPU |
| `test/session.*` | threads that change shared memory on both sides, on a PC |
| `test/guest.c`, `draw.c`, `text.c`, `x87.c`, `swap.c` | Windows programs for the app: the CPU and memory, Direct3D 11, GDI, the speed of x87 code, and large blocks of memory |

Guest addresses are WebAssembly addresses. Guest registers are function parameters, a jump to a known block is a direct tail call, and flags are computed only where something reads them.

## In the app

This part has no packaged build yet. It needs the Docker volumes of a finished `wine/make.sh`, and it replaces files of the Windows part that the app downloaded, so keep copies of those.

1. `bash fexwasm/wine/make.sh <checkout> patch ntdll fex host dxmt link` builds Wine's files, FEX's module and `libwindows.dylib` into `fexwasm/wine/out`.
2. `fexwasm/helpers.py`, as below, builds `helpers.wasm` and `helpers-worker.wasm`. Build them again when `helpers.cpp` or `sync.h` changes.
3. `python fexwasm/wine/signed.py <out> <files>` prepares the files that `wine/arm64.txt` lists and `libwow64fex.dll`, and collects their code in `code.dylib`. Do the same with the `aarch64-windows` folder of the ARM64 Proton, and name that library `proton.dylib`.
4. Sign `code.dylib`, `proton.dylib` and `libwindows.dylib` with the certificate and application identifier of the installed app.
5. Under `Documents/windows` on the phone go `libwindows.dylib`, `windows.state`, the prepared files with `code.dylib` in `aarch64-windows`, Proton's with `proton.dylib` in `prepared/lib/wine/aarch64-windows`, and in `web` the files of `wine/web`, `worker.mjs` and both helpers.

## Testing on a PC

This needs Linux (or WSL) with clang 18, wasi-libc, nasm, Node 24 and a FEX build from the Wine source tree with the 32-bit window enabled.

```sh
bash fexwasm/build.sh <fex source> <fex build> <out>
python3 fexwasm/helpers.py <fex source> <fex build> <helpers out>
node fexwasm/test/run.mjs <out>/host <helpers out>/helpers.wasm <fex source>
```

`--filter <regex>` picks tests, `--tracked` also checks that every store is announced to the runtime, `--checked` treats the code as writable, with `--warm <n>` for the number of blocks before its instructions are no longer compared one by one, and `--single` turns off multiblock. A full run takes about 3 seconds. Tests that need AVX, AES, SHA or Linux system calls are left out.
