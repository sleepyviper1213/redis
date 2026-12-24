# Building for developers

The README has the three-command quick start. This page is for developers:
platforms, toolchains, presets and the safety defaults.

## Requirements and platforms

Requires Linux or macOS (on Windows, use WSL), CMake 3.28+ with Ninja, and
[vcpkg](https://learn.microsoft.com/vcpkg/get_started/get-started) with
`VCPKG_ROOT` pointing at its checkout. GNU statement expressions are used, so
the compiler must be GCC or Clang:

| Platform    | Compiler | Preset prefix |
|-------------|----------|---------------|
| Linux       | GCC 14+  | `x86_64-linux-gnu-gcc` |
| Linux       | Clang 18+ | `x86_64-linux-gnu-clang` |
| macOS (Apple Silicon) | Homebrew LLVM (`brew install llvm ninja`) | `aarch64-apple-darwin-llvm` |

On macOS the presets use Homebrew's LLVM and libc++ rather than AppleClang,
whose standard library lags behind on C++23. Every vcpkg dependency is built
with the same toolchain (see
[cmake/toolchains/homebrew-llvm.cmake](../cmake/toolchains/homebrew-llvm.cmake));
set `HOMEBREW_LLVM_PREFIX` if LLVM is not at `/opt/homebrew/opt/llvm`.

Dependencies (Boost.Asio, spdlog, fmt, CLI11, reflect-cpp, Catch2, hiredis, ...)
are declared in [vcpkg.json](../vcpkg.json) and installed by the configure step.

```sh
git clone https://github.com/sleepyviper1213/redis.git && cd redis

# Configure, build and run the unit tests in one step
# (macOS: use the aarch64-apple-darwin-llvm prefix instead of x86_64-linux-gnu-gcc)
cmake --workflow --preset x86_64-linux-gnu-gcc-relwithdebinfo

# Integration tests: start a server and drive it through hiredis
scripts/test/test_server.sh x86_64-linux-gnu-gcc-relwithdebinfo

# Run the server
scripts/dev/run.sh x86_64-linux-gnu-gcc-release -- --port 6379 --dump ./dump.snap
```


## Presets

Two trees per toolchain. The **development tree** (`x86_64-linux-gnu-gcc-asan`,
`-clang-asan`, `aarch64-apple-darwin-llvm-asan`) holds Debug and RelWithDebInfo,
built with ASan and UBSan, and its vcpkg dependencies are built with ASan too:
instrumented code and uninstrumented dependencies do not mix (Abseil's poisoning,
libstdc++ string annotations, linker errors). Release, TSan, UBSan and RTSan
cannot link ASan-built dependencies, so they live in the **plain tree**
(`x86_64-linux-gnu-gcc`, ...), whose dependencies are not instrumented. The
workflow presets pick the right tree: `-debug` and `-relwithdebinfo` use the
development tree; `-release`, `-tsan`, `-ubsan` and `-rtsan` the plain one.

`cmake --list-presets=all` shows every configuration. The ones CI runs:

| Preset                   | What it checks |
|--------------------------|----------------|
| `x86_64-linux-gnu-gcc-relwithdebinfo`        | Default development build (ASan + UBSan): GCC, unit + integration tests |
| `x86_64-linux-gnu-gcc-release`      | Optimised build with LTO |
| `x86_64-linux-gnu-clang-relwithdebinfo`      | Clang build, same role |
| `x86_64-linux-gnu-gcc-tsan`         | ThreadSanitizer |
| `aarch64-apple-darwin-llvm-relwithdebinfo` | macOS build with Homebrew LLVM, unit + integration tests |
| `x86_64-linux-gnu-clang-analysis`   | clang-tidy and cppcheck over every file |

## Build safety defaults

For a top-level build, the CMake options default to:

| Option | Default | Effect |
|--------|---------|--------|
| `REDIS_SANITIZER` | `AUTO` | GCC/Clang outside Windows: if a link probe shows ASan and UBSan working, Debug and RelWithDebInfo build with ASan+UBSan. Release is never instrumented. `Address`, `Thread`, `Undefined` and `Realtime` register configurations of their own and can follow `AUTO` in a list (`AUTO;Thread`); there is no MSan. `OFF` turns all of it off |
| `REDIS_HARDENING` | `ON` | Every configuration of the tree, so a tree that holds Release and is benchmarked sets `OFF` in its preset (hardening cost GCC 40-50 % of pipelined and random-key throughput on CI runners): `_FORTIFY_SOURCE` (3 on GCC 12+/Clang 16+, not in Debug or sanitizer configurations), `_GLIBCXX_ASSERTIONS` or `_LIBCPP_HARDENING_MODE`, stack protector and clash protection, CET; MSVC gets `/sdl /GS /guard:cf` and linker flags |
| `REDIS_HARDENING_UBSAN_TRAP` | `ON` | UBSan in trap mode on configurations that run no sanitizer |
| `REDIS_ENABLE_IPO` | `ON` | LTO for Release only (RelWithDebInfo is the instrumented development build), when `check_ipo_supported` passes |
| `REDIS_BUILD_FUZZERS` | `OFF` | Clang only; instruments the whole tree, so it is never automatic |

The development trees set `REDIS_SANITIZER=AUTO`; the plain trees list their own families (`Thread;Undefined`, plus `Realtime` on Clang and macOS); the fuzz tree says `Address`; the coverage, analysis and jemalloc presets say `OFF`.

## Static analysis

The `x86_64-linux-gnu-clang-analysis` preset runs clang-tidy (`.clang-tidy`,
with `test/.clang-tidy` layered over it for tests) and cppcheck as compiler
launchers, so building the tree is analysing it. The target is a clean log:
every warning is either fixed or covered by one of the rules below.

Checks turned off, and why:

| Check | Where | Why |
|-------|-------|-----|
| `cppcoreguidelines-pro-bounds-avoid-unchecked-container-access` | everywhere | `REDIS_HARDENING` is on by default, so `_GLIBCXX_ASSERTIONS` or libc++ hardening bounds-checks every `operator[]` in every tested tree. The suggested replacements (`.at()`, `gsl::at`) throw, which the error policy keeps for crashes only |
| `cppcoreguidelines-avoid-magic-numbers`, `readability-magic-numbers` | tests | A test's literals are its specification: `CHECK(len == 7)` reads better than a constant defined elsewhere. Source code names its constants |

Options set for tests: `bugprone-unchecked-optional-access.IgnoreValueCalls`,
so a test reads an optional with `.value()` after checking it with `REQUIRE`
(Catch2's macros hide the check from the analyser; a wrong `.value()` throws
and fails the test).

`misc-include-cleaner` ignores Boost and CTRE headers (`IgnoreHeaders`): neither marks
IWYU exports, so the check can only name their internal headers.

Durations are spelled with their types (`std::chrono::milliseconds{50}`), not
chrono literals (`50ms`): `misc-include-cleaner` knows no header that provides
the literal operators, so a literal is always reported and `<chrono>` then
counts as unused.

A warning that the code is right to trigger (a union in the object
representation, pointer arithmetic inside the dynamic string, a C API that
takes varargs) is silenced at that spot with `// NOLINT(check): reason`, or
`NOLINTBEGIN`/`NOLINTEND` around a block, never by turning the check off.

To run clang-tidy on Windows against the MinGW tree:

```powershell
clang-tidy -p build/x86_64-w64-mingw32-gcc --extra-arg=--target=x86_64-w64-windows-gnu `
    --extra-arg=-Wno-unknown-warning-option --extra-arg=-Wno-unused-command-line-argument `
    --extra-arg=-fsized-deallocation --removed-arg=-fconcepts-diagnostics-depth=10 <file.cpp>
```

Linux-only files (`*_posix.cpp`, `*_linux.cpp`) are checked by CI only.

## Profiling

RelWithDebInfo in the development tree carries ASan and UBSan, so it is the wrong
build to profile: the sanitizer runtime dominates the samples. The plain tree has
an uninstrumented RelWithDebInfo, and the `-profile` name selects it:

```sh
cmake --preset x86_64-linux-gnu-gcc -DCMAKE_CXX_FLAGS=-fno-omit-frame-pointer
cmake --build build/x86_64-linux-gnu-gcc --config RelWithDebInfo --target redis_server
scripts/profile/profile_server_linux.sh x86_64-linux-gnu-gcc-profile
```

On macOS the `-profile` workflow preset does the configure and build:

```sh
cmake --workflow --preset aarch64-apple-darwin-llvm-profile
scripts/profile/profile_server.sh aarch64-apple-darwin-llvm-profile clients
```

`EXPORT_DIR=results` makes `profile_server.sh` (and `bench_server.sh`) keep the run in `results/<name>-<preset>-<UTC time>/`: the call trees or the report, and `meta.txt` with the chip, OS, commit, binary checksum and knobs. `profile.yml` does the same on Linux. Benchmarks use Release, never instrumented.
