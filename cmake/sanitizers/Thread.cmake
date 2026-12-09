include_guard(GLOBAL)

# ThreadSanitizer build configuration (mirrors RelWithDebInfo + TSan). Separate
# from AddressSanitizer because ASan and TSan cannot coexist in one binary. TSan's
# runtime exists only for Clang/AppleClang/GCC on macOS/Linux; MSVC and MinGW have
# none, so the config is uninstrumented on Windows and only the macOS and Linux
# toolchains get *-tsan presets.

_redis_register_sanitizer_config(ThreadSanitizer)

if(WIN32)
    _redis_sanitizer_uninstrumented(ThreadSanitizer
        "Windows has no ThreadSanitizer runtime for MSVC or MinGW")
else()
    _redis_add_sanitizer_flags(ThreadSanitizer
        -fsanitize=thread -fno-omit-frame-pointer -g)
    # TSan gives every instrumented function an unwind cleanup (to pop its
    # shadow stack frame); a function with no personality of its own gets
    # __gcc_personality_v0. With Homebrew LLVM on macOS only libSystem provides
    # that, and it calls libSystem's _Unwind_GetIP on a context made by
    # Homebrew's libunwind (see cmake/toolchains/homebrew-llvm.cmake): a pointer
    # authentication trap (SIGTRAP) on the first exception thrown through such
    # a frame. Without the cleanups, TSan's shadow stack can keep stale frames
    # after an exception; reports stay correct otherwise.
    if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(
            "$<$<CONFIG:ThreadSanitizer>:SHELL:-mllvm -tsan-handle-cxx-exceptions=0>")
    endif()
    # Experiment (TC-302 under TSan): hardening used to add this to every
    # configuration but Release; the presets now switch hardening off, and the
    # stack-overflow crash test has failed under clang's TSan since (no report;
    # a hang on macOS). If the test passes with it, the probes were what let the
    # overflow reach the guard page; keep it here, not in the hardened set.
    add_compile_options("$<$<CONFIG:ThreadSanitizer>:-fstack-clash-protection>")
    message(STATUS "sanitizers: ThreadSanitizer instruments with TSan")
endif()
