include_guard(GLOBAL)
include(CheckCXXCompilerFlag)

# Compiler warning sets. Clang and GCC are *not* interchangeable: do not inherit
# Clang-only flags into the GNU list.
#
# C++-only flags are wrapped in COMPILE_LANGUAGE:CXX so a C translation unit
# in the same target never sees -Wnon-virtual-dtor / -Wsuggest-override.

set(REDIS_WARNINGS_MSVC
    /W4
    /permissive-
    # Headers from vcpkg are external (CMake passes imported targets as
    # /external:I); say nothing about them. GCC and Clang get the same from -isystem.
    /external:W0
    /utf-8
    /Zc:__cplusplus
    /Zc:preprocessor
    /w14062
    /w14242
    /w14254
    /w14263
    /w14265
    /w14287
    /w14289
    /w14296
    /w14311
    /w14545
    /w14546
    /w14547
    /w14549
    /w14555
    /w14619
    /w14640
    /w14826
    /w14905
    /w14906
    /w14928)

set(REDIS_WARNINGS_COMMON
    -Wall
    -Wextra
    -Wpedantic
    -Wsign-conversion
    -Wold-style-cast
    -Wcast-qual
    -Wundef
    -Wconversion
    -Wshadow
    -Wcast-align
    -Wdouble-promotion
    -Wformat=2
    -Wimplicit-fallthrough
    -Wnon-virtual-dtor
    -Woverloaded-virtual
    -Wunused)

# -Wnull-dereference is Clang-only here (set in set_warnings). GCC derives it
# from the optimiser after inlining and reports stdexec's __run_loop.hpp through
# every test that runs a sender; -isystem does not silence it there.
set(REDIS_WARNINGS_GNU_EXTRA
    -Wduplicated-branches
    -Wduplicated-cond
    -Wlogical-op
    -Wmisleading-indentation
    -Wsuggest-override
    -Wno-interference-size
    # GCC inlines stdexec's coroutine-frame operator new/delete into our
    # coroutines and reports them as mismatched; they pair at runtime.
    -Wno-mismatched-new-delete
    # Boost.Asio uses atomic_thread_fence, which ThreadSanitizer cannot model.
    -Wno-tsan)

# ---------------------------------------------------------------------------
# Probe: treat "unused argument" as failure on Clang; -Werror on GCC
# ---------------------------------------------------------------------------
function(_redis_warning_flag_supported flag out_var)
    string(MAKE_C_IDENTIFIER "REDIS_HAS_WFLAG_${flag}" _cachevar)
    string(TOUPPER "${_cachevar}" _cachevar)
    if(NOT DEFINED ${_cachevar})
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            set(CMAKE_REQUIRED_FLAGS "-Werror=unused-command-line-argument")
        elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            set(CMAKE_REQUIRED_FLAGS "-Werror")
        endif()
        check_cxx_compiler_flag("${flag}" ${_cachevar})
    endif()
    set(${out_var}
        ${${_cachevar}}
        PARENT_SCOPE)
endfunction()

function(_redis_add_cxx_options target visibility)
    foreach(_flag IN LISTS ARGN)
        target_compile_options(${target} ${visibility}
                               "$<$<COMPILE_LANGUAGE:CXX>:${_flag}>")
    endforeach()
endfunction()

function(set_warnings target)
    if(NOT TARGET ${target})
        message(FATAL_ERROR "set_warnings: '${target}' is not a CMake target")
    endif()

    get_target_property(_rd_target_type ${target} TYPE)
    if(_rd_target_type STREQUAL "INTERFACE_LIBRARY")
        return()
    endif()

    # if(MSVC) is true for clang-cl as well — that frontend wants MSVC flags.
    if(MSVC)
        set(_rd_warnings ${REDIS_WARNINGS_MSVC})
        # clang-cl takes clang's -W flags next to the MSVC ones. Checks
        # [[clang::nonblocking]] / [[clang::nonallocating]]; off by default.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            # clang-cl's preprocessor is already conforming and ignores this
            # one with "argument unused during compilation".
            list(REMOVE_ITEM _rd_warnings /Zc:preprocessor)
            _redis_warning_flag_supported(-Werror=function-effects
                                          _has_effects_cl)
            if(_has_effects_cl)
                list(APPEND _rd_warnings -Wfunction-effects
                                         -Werror=function-effects)
            endif()
        endif()
        if(REDIS_WARNINGS_AS_ERRORS)
            list(APPEND _rd_warnings /WX)
        endif()
        _redis_add_cxx_options(${target} PRIVATE ${_rd_warnings})
        # C4996 on the CRT's "unsafe" functions demands _dupenv_s and friends,
        # which exist only here; std::getenv is the portable spelling and every
        # call site checks the null it returns. Narrower than /wd4996, which
        # would also silence [[deprecated]] on our own declarations.
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
        return()
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(_rd_warnings ${REDIS_WARNINGS_COMMON} -Wnull-dereference)

        _redis_warning_flag_supported(-Wsuggest-override _has_suggest)
        if(_has_suggest)
            list(APPEND _rd_warnings -Wsuggest-override)
        endif()

        if(REDIS_WARN_UNSAFE_BUFFERS)
            _redis_warning_flag_supported(-Wunsafe-buffer-usage _has_ubu)
            if(_has_ubu)
                list(APPEND _rd_warnings -Wunsafe-buffer-usage)
                # Never promote this to -Werror: it fires on most pointer
                # arithmetic and is an adoption aid, not a CI gate.
                list(APPEND _rd_warnings -Wno-error=unsafe-buffer-usage)
            endif()
            _redis_warning_flag_supported(-fsafe-buffer-usage-suggestions
                                               _has_sbus)
            if(_has_sbus)
                list(APPEND _rd_warnings -fsafe-buffer-usage-suggestions)
            endif()
        endif()

        # Checks [[clang::nonblocking]] / [[clang::nonallocating]] (clang 20+);
        # off by default. A broken real-time promise is never a warning.
        _redis_warning_flag_supported(-Werror=function-effects _has_effects)
        if(_has_effects)
            list(APPEND _rd_warnings -Wfunction-effects
                                     -Werror=function-effects)
        endif()

        _redis_warning_flag_supported(-Werror=dangling _has_dangling)
        if(_has_dangling)
            list(APPEND _rd_warnings -Werror=dangling)
        endif()

        if(REDIS_WARNINGS_AS_ERRORS)
            list(APPEND _rd_warnings -Werror)
        endif()
        _redis_add_cxx_options(${target} PRIVATE ${_rd_warnings})
        return()
    endif()

    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(_rd_warnings ${REDIS_WARNINGS_COMMON}
                         ${REDIS_WARNINGS_GNU_EXTRA})
        if(REDIS_WARNINGS_AS_ERRORS)
            list(APPEND _rd_warnings -Werror)
            # Produced by the -O2 optimiser after inlining, so it carries a
            # header's location rather than a variable's and escapes the
            # -isystem suppression Boost and stdexec are included with. Reported,
            # never a gate - same rule as -Wunsafe-buffer-usage above.
            list(APPEND _rd_warnings -Wno-error=maybe-uninitialized)
        endif()
        _redis_add_cxx_options(${target} PRIVATE ${_rd_warnings})
        return()
    endif()

    message(
        AUTHOR_WARNING
            "No warning set for CXX compiler '${CMAKE_CXX_COMPILER_ID}'")
endfunction()
