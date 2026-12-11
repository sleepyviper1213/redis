include_guard(GLOBAL)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------

option(REDIS_BUILD_TESTS "Build unit and integration tests" ${PROJECT_IS_TOP_LEVEL})
option(REDIS_INSTALL "Generate the install target" ${PROJECT_IS_TOP_LEVEL})
option(REDIS_ENABLE_CCACHE
       "Use ccache as the compiler launcher when found" ${PROJECT_IS_TOP_LEVEL})
option(REDIS_ENABLE_IPO
       "Enable IPO/LTO on the Release configuration (still gated by check_ipo_supported)"
       ${PROJECT_IS_TOP_LEVEL})
option(REDIS_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
# The environment can set it too: a workflow preset takes no -D flag, which is
# how CI turns it on (REDIS_WARNINGS_AS_ERRORS=ON in the workflow's env). It
# wins over the preset's value.
if(DEFINED ENV{REDIS_WARNINGS_AS_ERRORS})
    set(REDIS_WARNINGS_AS_ERRORS "$ENV{REDIS_WARNINGS_AS_ERRORS}")
endif()
option(REDIS_ENABLE_COVERAGE "Instrument for coverage reporting" OFF)
option(REDIS_ENABLE_CLANG_TIDY "Run clang-tidy only" OFF)
option(REDIS_ENABLE_CPPCHECK "Run cppcheck only" OFF)
option(REDIS_USE_JEMALLOC
       "Allocate the keyspace with jemalloc (Linux and macOS; needs the vcpkg feature jemalloc)" OFF)
option(REDIS_BUILD_FUZZERS
       "Link test/fuzz with libFuzzer and instrument the code for it and UBSan (Clang only; see cmake/Fuzzing.cmake)" OFF)
option(REDIS_WARN_UNSAFE_BUFFERS
       "Enable Clang -Wunsafe-buffer-usage (noisy; never promoted to error)" OFF)
option(REDIS_FRAME_POINTERS
       "Keep frame pointers in every configuration, so a crash report's stack trace is complete (DX-85; off until a benchmark run measures the cost)" OFF)

# The sanitizer configurations keep frame pointers already (cmake/sanitizers/).
if(REDIS_FRAME_POINTERS AND NOT MSVC)
    add_compile_options(-fno-omit-frame-pointer)
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-mno-omit-leaf-frame-pointer REDIS_HAS_LEAF_FRAME_POINTER)
    if(REDIS_HAS_LEAF_FRAME_POINTER)
        add_compile_options(-mno-omit-leaf-frame-pointer)
    endif()
endif()

# ON / fast    → enable with libc++ fast mode (recommended default)
#
# Hardening applies to every configuration of the tree. It measured 40-50 %
# slower on GCC's pipelined and random-key benchmarks, so the presets of the
# trees that hold the benchmarked Release set it OFF.
#
# Hardening does NOT undefine NDEBUG: a raw assert() stays compiled out of a
# configuration that defines it. The checks that remain come from the standard
# library (_GLIBCXX_ASSERTIONS, _LIBCPP_HARDENING_MODE), _FORTIFY_SOURCE and the
# compiler and linker flags. See Hardening.cmake.
set(REDIS_HARDENING
    "ON"
    CACHE STRING "Hardening level: OFF | ON | none | fast | extensive | debug")
set_property(CACHE REDIS_HARDENING PROPERTY STRINGS OFF ON none fast extensive debug)

option(REDIS_HARDENING_UBSAN_TRAP
       "Layer UBSan in trap mode over configurations that run no full sanitizer (Clang/GCC)"
       ${PROJECT_IS_TOP_LEVEL})

# AUTO builds Debug and RelWithDebInfo with ASan+UBSan, for top-level GCC/Clang
# builds when a link probe shows them working (cmake/sanitizers/Auto.cmake).
# OFF turns it off, for profiling. The other values register configurations of
# their own and can follow AUTO in a list (AUTO;Thread). TSan cannot share a
# binary with ASan. LSan comes with ASan on Linux; MSan is not offered (it needs
# an instrumented standard library).
set(REDIS_SANITIZER
    "AUTO"
    CACHE STRING
          "Which sanitizer configs to register (one or more, ';'-separated): AUTO | OFF | Address | Thread | Undefined | Realtime")
set_property(CACHE REDIS_SANITIZER PROPERTY STRINGS AUTO OFF Address Thread Undefined Realtime)

# ---------------------------------------------------------------------------
# Language / visibility / build type
# ---------------------------------------------------------------------------

if(PROJECT_IS_TOP_LEVEL
   AND NOT CMAKE_CONFIGURATION_TYPES
   AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE
        Release
        CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_BUILD_TYPE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release
                                                 RelWithDebInfo MinSizeRel)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# GNU extensions stay on: the REDIS_TRY/REDIS_TRY_VALUE error-propagation macros in
# core/error/try.hpp are built on statement-expressions ({ ... }).
set(CMAKE_CXX_EXTENSIONS ON)

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
    set(CMAKE_COLOR_DIAGNOSTICS ON)
endif()

# Prevent in-source builds
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(
        FATAL_ERROR
            "
        In-source builds are strictly prohibited!
        Please clear the generated files (e.g., CMakeCache.txt) and use an out-of-source build:
        cmake -S . -B build
    ")
endif()

include(${CMAKE_CURRENT_LIST_DIR}/CCache.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/InterProceduralOptimisation.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Sanitizers.cmake)

if(REDIS_HARDENING_UBSAN_TRAP AND REDIS_SANITIZER)
    message(
        STATUS
            "UBSan trap flags apply to the configurations that run no sanitizer; "
            "the sanitizer configurations carry full UBSan instead.")
endif()

include(${CMAKE_CURRENT_LIST_DIR}/StaticAnalyzers.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Warnings.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Hardening.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Coverage.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Fuzzing.cmake)

if(REDIS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()

if(REDIS_INSTALL)
    include(cmake/Install.cmake)
endif()
