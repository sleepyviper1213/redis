#pragma once

// The one place that detects the compiler, platform, standard library and
// sanitizers, and spells compiler-specific attributes. Everything else asks
// through these macros and never tests __GNUC__, __linux__, NDEBUG,
// __cpp_lib_* or __has_feature itself.
//
// Detection macros are always defined, to 0 or 1:
//   #if REDIS_LINUX && REDIS_X86_64
// A misspelt one would silently count as 0 in #if, so the build uses -Wundef
// to turn that into a warning (cmake/Warnings.cmake).
//
// Build options chosen in CMake (REDIS_HAS_JEMALLOC, REDIS_KEYSPACE_MAP_*,
// REDIS_SET_TABLE_*) are defined on the command line; their meaning is
// recorded at the end of this file.

// NOLINTBEGIN(cppcoreguidelines-macro-usage)
// NOLINTBEGIN(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum)
// The 0/1 detection macros are read by #if, which cannot see an enum, so they
// stay macros.

// Used only by the macros below, so each is kept for the files that expand
// them.
#include <cstdlib> // IWYU pragma: keep (REDIS_TERMINATE)
#include <utility> // IWYU pragma: keep
#include <version> // IWYU pragma: keep (__cpp_lib_* feature-test macros)

// ---- Probes, safe on compilers that lack them ------------------------------

#ifdef __has_include
#define REDIS_HAS_INCLUDE(...) __has_include(__VA_ARGS__)
#else
#define REDIS_HAS_INCLUDE(...) 0
#endif

#ifdef __has_feature
#define REDIS_HAS_FEATURE(x) __has_feature(x)
#else
#define REDIS_HAS_FEATURE(x) 0
#endif

#ifdef __has_attribute
#define REDIS_HAS_ATTRIBUTE(x) __has_attribute(x)
#else
#define REDIS_HAS_ATTRIBUTE(x) 0
#endif

#ifdef __has_cpp_attribute
#define REDIS_HAS_CPP_ATTRIBUTE(x) __has_cpp_attribute(x)
#else
#define REDIS_HAS_CPP_ATTRIBUTE(x) 0
#endif

#ifdef __has_builtin
#define REDIS_HAS_BUILTIN(x) __has_builtin(x)
#else
#define REDIS_HAS_BUILTIN(x) 0
#endif

#define REDIS_PP_STRINGIZE_(...) #__VA_ARGS__

/// A pragma usable in a macro: REDIS_PRAGMA(clang diagnostic push)
#if defined(_MSC_VER) && !defined(__clang__)
#define REDIS_PRAGMA(...) __pragma(__VA_ARGS__)
#else
#define REDIS_PRAGMA(...) _Pragma(REDIS_PP_STRINGIZE_(__VA_ARGS__))
#endif

// ---- Preprocessor helpers (C++20 __VA_OPT__) --------------------------------

#define REDIS_PP_PARENS ()
#define REDIS_PP_EXPAND(...) REDIS_PP_EXPAND4_(REDIS_PP_EXPAND4_(__VA_ARGS__))
#define REDIS_PP_EXPAND4_(...) REDIS_PP_EXPAND3_(REDIS_PP_EXPAND3_(__VA_ARGS__))
#define REDIS_PP_EXPAND3_(...) REDIS_PP_EXPAND2_(REDIS_PP_EXPAND2_(__VA_ARGS__))
// cppcheck's preprocessor cannot follow the deferred __VA_OPT__ recursion of
// REDIS_PP_FOR_EACH_ (it reports the expansion as failing here); compilers do.
// cppcheck-suppress preprocessorErrorDirective
#define REDIS_PP_EXPAND2_(...) REDIS_PP_EXPAND1_(REDIS_PP_EXPAND1_(__VA_ARGS__))
#define REDIS_PP_EXPAND1_(...) __VA_ARGS__

/// REDIS_PP_FOR_EACH(m, a, b, c) -> m(a) m(b) m(c); up to a few hundred items.
#define REDIS_PP_FOR_EACH(macro, ...)                                          \
	__VA_OPT__(REDIS_PP_EXPAND(REDIS_PP_FOR_EACH_(macro, __VA_ARGS__)))
#define REDIS_PP_FOR_EACH_(macro, first, ...)                                  \
	macro(first) __VA_OPT__(                                                   \
		REDIS_PP_FOR_EACH_AGAIN_ REDIS_PP_PARENS(macro, __VA_ARGS__))
#define REDIS_PP_FOR_EACH_AGAIN_() REDIS_PP_FOR_EACH_

// ---- Compiler --------------------------------------------------------------
// clang-cl is clang and also defines _MSC_VER; REDIS_MSVC is cl.exe only.
// *_VERSION is major*100+minor (MSVC: _MSC_VER), 0 for another compiler.

#ifdef __clang__
#define REDIS_CLANG 1
#define REDIS_CLANG_VERSION (__clang_major__ * 100 + __clang_minor__)
#else
#define REDIS_CLANG 0
#define REDIS_CLANG_VERSION 0
#endif

#if defined(__clang__) && defined(_MSC_VER)
#define REDIS_CLANG_CL 1
#else
#define REDIS_CLANG_CL 0
#endif

#if defined(__clang__) && defined(__apple_build_version__)
#define REDIS_APPLE_CLANG 1
#else
#define REDIS_APPLE_CLANG 0
#endif

#if defined(__GNUC__) && !defined(__clang__)
#define REDIS_GCC 1
#define REDIS_GCC_VERSION (__GNUC__ * 100 + __GNUC_MINOR__)
#else
#define REDIS_GCC 0
#define REDIS_GCC_VERSION 0
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define REDIS_MSVC 1
#define REDIS_MSVC_VERSION _MSC_VER
#else
#define REDIS_MSVC 0
#define REDIS_MSVC_VERSION 0
#endif

/// GCC or clang: understands GNU attributes and __attribute__.
#define REDIS_GNU_LIKE (REDIS_GCC || REDIS_CLANG)

/// The function's name for diagnostics, as the compiler spells it.
#if REDIS_GNU_LIKE
#define REDIS_PRETTY_FUNCTION __PRETTY_FUNCTION__
#elif REDIS_MSVC
#define REDIS_PRETTY_FUNCTION __FUNCSIG__
#else
#define REDIS_PRETTY_FUNCTION __func__
#endif

// ---- Operating system and architecture -------------------------------------

#ifdef _WIN32
#define REDIS_WINDOWS 1
#else
#define REDIS_WINDOWS 0
#endif

#ifdef __linux__
#define REDIS_LINUX 1
#else
#define REDIS_LINUX 0
#endif

#ifdef __APPLE__
#define REDIS_APPLE 1
#else
#define REDIS_APPLE 0
#endif

#define REDIS_POSIX (!REDIS_WINDOWS)

#if defined(__x86_64__) || defined(_M_X64)
#define REDIS_X86_64 1
#else
#define REDIS_X86_64 0
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#define REDIS_AARCH64 1
#else
#define REDIS_AARCH64 0
#endif

// ---- Build mode ------------------------------------------------------------

#ifdef NDEBUG
#define REDIS_DEBUG 0
#else
#define REDIS_DEBUG 1
#endif

// ---- Sanitizers ------------------------------------------------------------

#if defined(__SANITIZE_ADDRESS__) || REDIS_HAS_FEATURE(address_sanitizer)
#define REDIS_ASAN 1
#else
#define REDIS_ASAN 0
#endif

#if defined(__SANITIZE_THREAD__) || REDIS_HAS_FEATURE(thread_sanitizer)
#define REDIS_TSAN 1
#else
#define REDIS_TSAN 0
#endif

#if REDIS_HAS_FEATURE(memory_sanitizer)
#define REDIS_MSAN 1
#else
#define REDIS_MSAN 0
#endif

#if REDIS_HAS_FEATURE(realtime_sanitizer)
#define REDIS_RTSAN 1
#else
#define REDIS_RTSAN 0
#endif

/// A sanitizer whose runtime makes system calls of its own (shadow memory,
/// symbolizers). UBSan is not one: its runtime is silent until it reports.
#define REDIS_SANITIZER_RUNTIME                                                \
	(REDIS_ASAN || REDIS_TSAN || REDIS_MSAN || REDIS_RTSAN)

// ---- Language support ------------------------------------------------------

/// 1 when C++ exceptions are compiled out (-fno-exceptions, /EHs-c-): throw
/// and try/catch do not compile, and the standard library aborts instead of
/// throwing. GCC and clang define __cpp_exceptions (and __EXCEPTIONS) when
/// they are on; MSVC defines _CPPUNWIND.
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#define REDIS_NO_STDCPP_EXCEPTION 0
#else
#define REDIS_NO_STDCPP_EXCEPTION 1
#endif

/// try / catch / throw that still compile with exceptions off, where the try
/// body always runs, no handler does, and a throw terminates:
///   REDIS_EH_TRY { may_throw(); }
///   REDIS_EH_CATCH(const std::exception &e) { handle(e); }
///   REDIS_EH_CATCH_ALL { handle_other(); }
/// A handler written with them must also be valid when it is never entered.
#if REDIS_NO_STDCPP_EXCEPTION
#define REDIS_EH_TRY if constexpr (true)
#define REDIS_EH_CATCH(...)                                                    \
	else if constexpr (__VA_ARGS__ = ::redis::detail::catch_any_lvalue; false)
#define REDIS_EH_CATCH_ALL else if constexpr (false)
#define REDIS_EH_THROW(...) REDIS_TERMINATE()
#else
#define REDIS_EH_TRY try
#define REDIS_EH_CATCH(...) catch (__VA_ARGS__)
#define REDIS_EH_CATCH_ALL catch (...)
#define REDIS_EH_THROW(...) throw __VA_ARGS__
#endif

namespace redis::detail {
/// Stand-in exception object for a handler that is never entered.
inline constexpr struct CatchAnyLvalue {
	template <typename T>
	constexpr
	operator T &() const noexcept; // NOLINT(google-explicit-constructor)
} catch_any_lvalue{};
} // namespace redis::detail

// ---- Control flow ----------------------------------------------------------

/// Tells the compiler this point cannot be reached (undefined behaviour if it
/// is): std::unreachable where the library has it, else the builtin.
#if defined(__cpp_lib_unreachable) && __cpp_lib_unreachable >= 202'202L
#define REDIS_UNREACHABLE() ::std::unreachable()
#elif REDIS_HAS_BUILTIN(__builtin_unreachable)
#define REDIS_UNREACHABLE() __builtin_unreachable()
#elif REDIS_MSVC
#define REDIS_UNREACHABLE() __assume(false)
#else
#define REDIS_UNREACHABLE() REDIS_TERMINATE()
#endif

/// Ends the process now with SIGABRT (which the crash handler reports), without
/// unwinding or running a terminate handler.
#define REDIS_TERMINATE() ::std::abort()

// ---- Features of this build ------------------------------------------------

/// A sandbox (ADR-0014): Linux on x86-64, the only architecture whose
/// allow-list is written and tested, and not under a sanitizer runtime.
#define REDIS_HAS_SANDBOX                                                      \
	(REDIS_LINUX && REDIS_X86_64 && !REDIS_SANITIZER_RUNTIME)

#define REDIS_HAS_EXECINFO REDIS_HAS_INCLUDE(<execinfo.h>)

/// std::add_sat and friends (C++26).
#ifdef __cpp_lib_saturation_arithmetic
#define REDIS_HAS_SATURATION_ARITHMETIC 1
#else
#define REDIS_HAS_SATURATION_ARITHMETIC 0
#endif

/// Heterogeneous erase on the associative containers (C++23).
#if defined(__cpp_lib_associative_heterogeneous_erasure) &&                    \
	__cpp_lib_associative_heterogeneous_erasure >= 202'110L
#define REDIS_HAS_HETEROGENEOUS_ERASE 1
#else
#define REDIS_HAS_HETEROGENEOUS_ERASE 0
#endif

// ---- Attributes ------------------------------------------------------------

/// [[no_unique_address]], spelled the way the compiler honours it: MSVC and
/// clang-cl accept the standard spelling but ignore it, and only lay out an
/// empty member (a stateless allocator, say) in zero bytes under
/// [[msvc::no_unique_address]].
#if REDIS_HAS_CPP_ATTRIBUTE(msvc::no_unique_address)
#define REDIS_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#elif REDIS_HAS_CPP_ATTRIBUTE(no_unique_address)
#define REDIS_NO_UNIQUE_ADDRESS [[no_unique_address]]
#else
#define REDIS_NO_UNIQUE_ADDRESS
#endif

/// [[lifetimebound]]: the result refers to this parameter (or, after a member
/// function's parameter list, to the object), so the compiler warns when it
/// outlives an argument that is plainly a temporary or a local. It cannot see
/// lifetimes decided at run time, such as an operation state still running
/// after its owner is gone. clang (clang-cl too) and MSVC spell it in their
/// own namespace; GCC has no such attribute, and it is a no-op there.
#if REDIS_HAS_CPP_ATTRIBUTE(clang::lifetimebound)
#define REDIS_LIFETIMEBOUND [[clang::lifetimebound]]
#elif REDIS_HAS_CPP_ATTRIBUTE(msvc::lifetimebound)
#define REDIS_LIFETIMEBOUND [[msvc::lifetimebound]]
#else
#define REDIS_LIFETIMEBOUND
#endif

/// [[gsl::Owner]]: the type owns what it refers to, so clang's lifetime
/// analysis can warn when a pointer into one outlives it. A no-op elsewhere.
#if REDIS_HAS_CPP_ATTRIBUTE(gsl::Owner)
#define REDIS_OWNER [[gsl::Owner]]
#else
#define REDIS_OWNER
#endif

/// [[gsl::Pointer]]: the type refers to something another object owns, so
/// clang's lifetime analysis can warn when one outlives a temporary it was
/// built from. A no-op elsewhere.
#if REDIS_HAS_CPP_ATTRIBUTE(gsl::Pointer)
#define REDIS_POINTER [[gsl::Pointer]]
#else
#define REDIS_POINTER
#endif

/// `= delete("why")` (C++26) carries the explanation into the diagnostic,
/// worth having where what a caller should do instead is not obvious. Guarded
/// on the language version as well as the feature macro because Clang defines
/// __cpp_deleted_function under -std=c++23, where the syntax is still an
/// extension that -Wc++26-extensions with warnings as errors would fail. Plain
/// `= delete` before C++26.
#if defined(__cpp_deleted_function) && __cplusplus > 202'302L
#define REDIS_DELETE(reason) = delete (reason)
#else
#define REDIS_DELETE(reason) = delete
#endif

/// [[gnu::const]]: return depends only on arguments; no memory reads.
/// [[gnu::pure]]:  return depends on arguments and readable memory, no writes.
/// [[gnu::hot]]:   function is on a hot path; optimise more aggressively.
/// [[gnu::cold]]:  function is rarely called (a failure path); optimise for
///                 size and move it out of the hot code.
/// All are no-ops on compilers that do not understand GNU attributes.
#if REDIS_GNU_LIKE
#define REDIS_CONST_FN [[gnu::const]]
#define REDIS_PURE_FN [[gnu::pure]]
#define REDIS_HOT_FN [[gnu::hot]]
#define REDIS_COLD_FN [[gnu::cold]]
#else
#define REDIS_CONST_FN
#define REDIS_PURE_FN
#define REDIS_HOT_FN
#define REDIS_COLD_FN
#endif

/// Declaration-leading attributes in one list. The ones that should say why
/// are written as calls, the rest as bare names:
///   REDIS_ATTRIBUTE(
///       nodiscard("the error is the only sign it failed"), pure)
///   bool f(int);
/// Names: nodiscard("reason"), deprecated("reason"), noreturn, pure, const,
/// hot, cold. A reason is the point of the call form, so a bare nodiscard or
/// deprecated is left unexpanded and fails to compile. Every nodiscard has a
/// reason, except a pure observer, which writes `[[nodiscard]]` beside
/// REDIS_PURE_FN instead (docs/design/patterns.md).
/// Attributes that go after the declarator (lifetimebound, nonblocking) are
/// spelled on their own.
#define REDIS_ATTRIBUTE(...) REDIS_PP_FOR_EACH(REDIS_ATTR_ITEM_, __VA_ARGS__)
#define REDIS_ATTR_ITEM_(item) REDIS_ATTR_CASE_##item
#define REDIS_ATTR_CASE_nodiscard(...) [[nodiscard __VA_OPT__((__VA_ARGS__))]]
#define REDIS_ATTR_CASE_deprecated(...) [[deprecated __VA_OPT__((__VA_ARGS__))]]
#define REDIS_ATTR_CASE_pure REDIS_PURE_FN
#define REDIS_ATTR_CASE_const REDIS_CONST_FN
#define REDIS_ATTR_CASE_hot REDIS_HOT_FN
#define REDIS_ATTR_CASE_cold REDIS_COLD_FN
#define REDIS_ATTR_CASE_noreturn [[noreturn]]

/// Function effects (clang 20+): a statically checked promise about what a
/// function may do, enforced under -Wfunction-effects and, at run time, by
/// RealtimeSanitizer (-fsanitize=realtime).
/// - REDIS_NONBLOCKING: calls nothing that may block (no lock, I/O, sleep) and,
///   because clang implies it, nothing that allocates or throws.
/// - REDIS_NONALLOCATING: allocates nothing, but may still block.
/// Placed after the declarator, as clang requires for a type attribute:
///   int f() const noexcept REDIS_NONBLOCKING;
/// Callees must carry the attribute or have a visible definition clang can
/// infer it from. A call into code that is nonblocking in practice but cannot
/// say so (a vDSO clock read) is vouched for with REDIS_TRUSTED_NONBLOCKING_*.
/// No-ops elsewhere.
#if REDIS_CLANG && REDIS_HAS_CPP_ATTRIBUTE(clang::nonblocking)
#define REDIS_NONBLOCKING [[clang::nonblocking]]
#define REDIS_NONALLOCATING [[clang::nonallocating]]
#define REDIS_TRUSTED_NONBLOCKING_BEGIN                                        \
	_Pragma("clang diagnostic push")                                           \
		_Pragma("clang diagnostic ignored \"-Wfunction-effects\"")
#define REDIS_TRUSTED_NONBLOCKING_END _Pragma("clang diagnostic pop")
#else
#define REDIS_NONBLOCKING
#define REDIS_NONALLOCATING
#define REDIS_TRUSTED_NONBLOCKING_BEGIN
#define REDIS_TRUSTED_NONBLOCKING_END
#endif

/// Leave a function out of AddressSanitizer's instrumentation: the crash
/// handler, whose ASan hooks (stack bounds lookups for a noreturn call, shadow
/// checks of a stack that may be broken) would run ASan's own code on a state
/// that cannot be trusted (DX-97).
#if REDIS_GNU_LIKE
#define REDIS_NO_SANITIZE_ADDRESS __attribute__((no_sanitize_address))
#else
#define REDIS_NO_SANITIZE_ADDRESS
#endif

// ---- CMake build options (defined on the command line) ---------------------
//
//   REDIS_HAS_JEMALLOC      REDIS_USE_JEMALLOC=ON: jemalloc is the allocator
//   REDIS_KEYSPACE_MAP_ABSL / _STD   keyspace map; default boost flat map
//   REDIS_SET_TABLE_ABSL / _CONVERT / _DENSE / _STD   Set table; default
//                           segmented (see basic_value_types.hpp)

// NOLINTEND(cppcoreguidelines-macro-to-enum,modernize-macro-to-enum)
// NOLINTEND(cppcoreguidelines-macro-usage)
