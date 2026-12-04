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
are declared in [vcpkg.json](vcpkg.json) and installed by the configure step.

```sh
git clone https://github.com/sleepyviper1213/redis.git && cd redis

# Configure, build and run the unit tests in one step
# (macOS: use the aarch64-apple-darwin-llvm prefix instead of x86_64-linux-gnu-gcc)
cmake --workflow --preset x86_64-linux-gnu-gcc-relwithdebinfo

# Integration tests: start a server and drive it through hiredis
scripts/test_server.sh x86_64-linux-gnu-gcc-relwithdebinfo

# Run the server
scripts/run.sh x86_64-linux-gnu-gcc-release -- --port 6379 --dump ./dump.snap
```


## Presets

`cmake --list-presets=all` shows every configuration. The ones CI runs:

| Preset                   | What it checks |
|--------------------------|----------------|
| `x86_64-linux-gnu-gcc-relwithdebinfo`        | Default development build (ASan + UBSan): GCC, unit + integration tests |
| `x86_64-linux-gnu-gcc-release`      | Optimised build with LTO |
| `x86_64-linux-gnu-clang-relwithdebinfo`      | Clang build, same role |
| `x86_64-linux-gnu-gcc-asan`         | AddressSanitizer + UndefinedBehaviorSanitizer |
| `x86_64-linux-gnu-gcc-tsan`         | ThreadSanitizer |
| `aarch64-apple-darwin-llvm-relwithdebinfo` | macOS build with Homebrew LLVM, unit + integration tests |
| `x86_64-linux-gnu-clang-analysis`   | clang-tidy and cppcheck over every file |

## Build safety defaults

For a top-level build, the CMake options default to:

| Option | Default | Effect |
|--------|---------|--------|
| `REDIS_SANITIZER` | `AUTO` | GCC/Clang outside Windows: if a link probe shows ASan and UBSan working, Debug and RelWithDebInfo build with ASan+UBSan. Release is never instrumented. `Address`, `Thread`, `Undefined` and `Realtime` register configurations of their own and can follow `AUTO` in a list (`AUTO;Thread`); there is no MSan. `OFF` turns all of it off |
| `REDIS_HARDENING` | `ON` | Release included: `_FORTIFY_SOURCE` (3 on GCC 12+/Clang 16+, not in Debug or sanitizer configurations), `_GLIBCXX_ASSERTIONS` or `_LIBCPP_HARDENING_MODE`, stack protector and clash protection, CET; MSVC gets `/sdl /GS /guard:cf` and linker flags |
| `REDIS_HARDENING_UBSAN_TRAP` | `ON` | UBSan in trap mode on configurations that run no sanitizer |
| `REDIS_ENABLE_IPO` | `ON` | LTO for Release and RelWithDebInfo, when `check_ipo_supported` passes |
| `REDIS_BUILD_FUZZERS` | `OFF` | Clang only; instruments the whole tree, so it is never automatic |

The presets leave `REDIS_SANITIZER` at `AUTO`, except where they set it: the shared trees list `AUTO` plus their families (`AUTO;Thread;...`), the ASan trees say `Address`, and the coverage and analysis presets say `OFF`.

## Profiling

`RelWithDebInfo` is the default development and CI configuration, and it carries
ASan and UBSan, so it is the wrong build to profile: the sanitizer runtime
dominates the samples. To profile, turn the sanitizers off and build again:

```sh
cmake --preset x86_64-linux-gnu-gcc -DREDIS_SANITIZER=OFF \
      -DCMAKE_CXX_FLAGS=-fno-omit-frame-pointer
cmake --build --preset x86_64-linux-gnu-gcc-relwithdebinfo --target redis_server
scripts/profile_server_linux.sh x86_64-linux-gnu-gcc-relwithdebinfo
```

`profile.yml` does the same. Benchmarks use Release, which is never instrumented.
