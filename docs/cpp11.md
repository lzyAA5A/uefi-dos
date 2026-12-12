# C++11 on UEFI-DOS

A real C++11 target, not a subset of C pretending to be C++.  `CPP11.EXE` is a
freestanding C++ program: no CRT, no libstdc++, no exceptions, no libgcc — it is
linked with `-nostdlib` and talks to UEFI-DOS only through the native SDK.

    RUN64 CPP11.EXE          (64-bit kernel)
    RUN64 TOOLS\CPP11.EXE    (on the USB stick)

prints the matrix below as `[ok]` / `[fail]` lines and exits 0 only when every
group passed.  Current status on real hardware: **19 ok, 0 failed**.

## What is supported

| Group | What the demo proves |
| --- | --- |
| classes | constructors, copy constructors, destructors, `operator+=`, RAII scope exit |
| polymorphism | abstract base class (pure virtual), virtual dispatch, `override`, virtual dtor |
| templates | class templates, function templates, **variadic** templates (`sizeof...(A)`), member templates |
| `constexpr` | compile-time function evaluation (`constexpr int g_sq = square(7);`) |
| lambdas | capture by value, generic use as a comparator, closure call |
| `auto` / `nullptr` / range-`for` | all three, including `for (auto x : arr)` |
| move semantics | move constructor, move assignment, `std::move`, moved-from state (`nullptr`) |
| `std::vector` | `reserve` / `push_back` / `emplace_back` / `erase` / copy / `operator==` |
| `std::string` | `append` / `+=` / `find` / `substr` / concatenation / `compare` / all six relations |
| smart pointers | `std::unique_ptr`, `std::make_unique`, `std::shared_ptr`, `std::make_shared`, `use_count` |
| `std::array` | `fill`, indexing, iteration, `size`/`back` |
| `std::initializer_list` | braced initialization of containers (`{ "alpha", "beta" }`) |
| `type_traits` | `is_same`, `is_integral`, `is_pointer`, `remove_reference`, `enable_if`, `conditional`, `decay` |
| `static_assert` | compile-time assertions, with messages |
| `enum class` | fixed underlying type (`: unsigned char`), no implicit conversion |
| user-defined literals | `4_kib`, `21_twice` |
| static init | global constructors run **before** `uefidos_main` (loader walks `.ctors`), static destructors run at `uefidos::cxx11::end()` |
| function-local statics | guard variables (`__cxa_guard_acquire/release`), `-fno-threadsafe-statics` |
| `numeric_limits` / `pair` / `swap` | integer and float limits, `make_pair`, `std::swap` |
| operator overloading | on standard containers (`"x" + s`, `s == "ab"`) |
| `std::map` | ordered insert / `find` / `erase` / `operator[]` / in-order iteration / independent copy |
| `std::function` | lambda, capturing lambda, **heap** target, function pointer, move, assign, empty check |
| `std::tuple` | `get<I>` (including a repeated type), `make_tuple`, `tuple_size`, `tuple_element` |
| `<cstring>` | `memcpy` / `memmove` (overlapping) / `memset` / `memcmp` / `strlen` / `strcpy` / `strncpy` / `strcat` / `strcmp` / `strncmp` / `strchr` / `strrchr` / `strstr` |
| allocator | 4 MB arena, `new`/`delete`/`new[]`/`delete[]`, **0 bytes leaked** after a 8 KB vector is destroyed |
| `std::algorithm` | `sort` (with and without a comparator), `find`, `count`, `copy`, `fill`, `min`/`max`, `min_element`/`max_element`, `reverse`, `lower_bound` |
| `std::pair`, `std::index_sequence` | `make_pair`, integer sequences |

Also supported because they come free with the language: `noexcept`,
`decltype`, trailing return types, alias templates (`enable_if_t`), rvalue
references, `default`/`delete`d members, delegating constructors, default member
initializers, scoped enums, `long long`, `alignof`, raw string literals,
attributes, thread-local *storage class* (single thread), and nested namespaces.

## What is deliberately not there

| Missing | Why | What to do instead |
| --- | --- | --- |
| exceptions (`try`/`throw`/`catch`) | x86-64 Windows exceptions need SEH tables and `kernel32` unwinding, which UEFI does not have; a real unwinder would be a project of its own | compile with `-fno-exceptions`; use return codes (`dosapi` returns `u16` status) |
| RTTI (`typeid`, `dynamic_cast`) | needs `type_info` vtables and a runtime; not worth the image size here | `-fno-rtti`; add a virtual `id()`/`kind()` returning an enum |
| `std::iostream` / `std::cout` | a locale-aware stream library is huge | `uefidos::cxx11::puts()` / `putu()` / `putx()` (header `uefidos/cxx.h`), or `rt_*` from `uefidos/runtime.h` |
| `std::unordered_map` / `std::set` / `std::multimap` | a hash table and a second tree would double the container code; `std::map` already covers ordered lookup | a sorted `std::vector` is still the cheaper answer for a few hundred keys |
| `std::bind` and placeholders | a type zoo for a feature the SDK's own code never needed | write a lambda, or a small functor |
| `std::thread`, `<atomic>`, `<mutex>` | the DOS world is single-threaded; UEFI has no preemption for us | cooperative code, or `INT 1Ch`/`INT 8` hooks in 16-bit code |
| `std::regex`, `std::chrono`, `<random>`, `<locale>` | big, and the DOS clock is 55 ms ticks | `svc->get_ticks()`, `svc->get_time()`, hand-rolled PRNG |

The two rows that matter in practice are exceptions and RTTI: both are compiler
features, both are off, and **code that needs them will not build**.  Everything
else above is a library gap with a one-line workaround.

## Building a C++11 app

```powershell
# from the repo root; GXX = C:\msys64\mingw64\bin\g++.exe
& $Gxx -O2 -std=c++11 -ffreestanding -Wall -Wextra `
    -fno-exceptions -fno-rtti -fno-threadsafe-statics `
    -fno-builtin -fno-stack-protector `
    -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-ident -fno-pic `
    -nostdinc++ -Isdk/include/cxx11 -Isdk/include `
    -m64 -nostdlib `
    -Wl,--subsystem,10 -Wl,-e,uefidos_main -Wl,--unique=.ctors `
    -Wl,--enable-reloc-section -Wl,--no-insert-timestamp `
    -o MYAPP.EXE myapp.cpp sdk/cxx/runtime.cpp
```

`sdk/build_sdk.ps1` runs exactly this for `CPP11.EXE` (`-m64`) and
`CPP1132.EXE` (`-m32`, for the IA32 firmware build).

Flag by flag, the ones that are not obvious:

- `-Wl,--unique=.ctors` — **required**.  g++ puts every static initialiser
  pointer into a `.ctors` section; without `--unique` ld folds that section into
  `.bss` and the loader has nothing to walk, so global objects stay
  unconstructed (the demo then reports `[fail] global object constructor`).
- `-nostdinc++` — makes `sdk/include/cxx11` the only place standard headers come
  from, so a stray `#include <map>` fails at compile time instead of silently
  pulling in libstdc++ and then failing at link.
- `-fno-threadsafe-statics` — no `__cxa_guard_acquire` calls with atomics (they
  are provided anyway, but serialised static init is pointless single-threaded).
- `sdk/cxx/runtime.cpp` — must be linked in.  It supplies `operator new/delete`,
  `memcpy/memset/memmove/memcmp/strlen` (gcc emits those even freestanding),
  `atexit`/`__cxa_atexit`/`__cxa_finalize`, `__cxa_guard_*`,
  `__cxa_pure_virtual`, and the arena allocator.

## The runtime, in one page

- **Heap**: a 4 MB static arena in `.bss` (`UEFIDOS_CXX_HEAP` overrides), first
  fit, 32-byte block header, payload 16-byte aligned (gcc's `-O2` struct copies
  use 16-byte-aligned SSE moves — an 8-mod-16 payload faults).  No coalescing of
  non-adjacent blocks, no `realloc`; `std::vector` grows by doubling.
- **Out of memory**: with no exceptions there is nothing to throw.  `new`
  reports through `cxx_set_oom_handler()` (the SDK hooks it to a console
  message) and then halts rather than returning a null pointer into user code;
  `new (std::nothrow)` returns `nullptr` for callers that check.
- **Static init**: the loader runs `.ctors` in order before `uefidos_main`;
  `uefidos::cxx11::end(code)` runs `__cxa_finalize(0)` for the destructors, then
  returns `code` so `return uefidos::cxx11::end(0);` reads naturally.
- **Console**: `uefidos::cxx11::puts()/putc()/puti()/putu()/putx()/newline()`
  from `uefidos/cxx.h`; `puts()` accepts `std::string` (anything with `c_str()`).

## Loader requirements (why 1.17.0 needed a kernel change)

Two defects in `src/api/native.c` had to be fixed before any C++ image could run:

1. **`.ctors` was never executed** — the loader mapped the image and called the
   entry point, so static constructors did not exist.  It now walks a `.ctors`
   PE section of 8-byte function pointers (skipping leading/trailing sentinels)
   before the entry point.
2. **`.bss` was filled with file bytes** — the section copy used
   `n = raw_size ? raw_size : vsize`, so a section with `raw_size == 0` (that is
   exactly what `.bss` is) copied `vsize` bytes *from file offset 0* over the
   zeroed region: PE headers and the first bytes of `.text` landed on every
   uninitialised global.  Harmless while `.bss` held only pre-initialised
   scalars; fatal the moment the C++ arena (4 MB of zeroed memory) lived there.
   The copy now skips file-less sections entirely.

Both fixes are visible from the C side too: the SDK's C examples were
regression-tested (`HELLO64`, `FILET64`, `BENCH64`) and `--itest` still reports
96 passed / 0 failed.

## Debugging a crashing C++ image

A native app runs in the firmware's own process, so a fault takes UEFI-DOS with
it.  Host builds (`build\hosttest.exe`) install a vectored exception handler
that prints the faulting RIP, its RVA inside the image, the fault address and
`rax`/`rcx`/`rdx` through the **unbuffered** serial path — the console buffer
would be lost with the process.  Then:

    C:\msys64\mingw64\bin\objdump.exe -d build\sdk\MYAPP.EXE     # find the RVA

That is how the `.bss` bug above was found (`rax` held the bytes of the
instruction at `.text`+0x3a8, i.e. the allocator's own code had been copied into
its head pointer).

## See also

- `docs/sdk.md` — the C side of the same SDK (service table, files, console)
- `sdk/examples/cpp11.cpp` — the demo, and the commented reference for each group
- `sdk/examples/bench.c` — a C benchmark that does 64-bit arithmetic the same way
