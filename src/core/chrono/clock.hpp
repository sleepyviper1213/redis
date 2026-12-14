#pragma once

#include <chrono>
#include <concepts>
#include <type_traits>

namespace redis {

/**
 * \brief A std::chrono clock: the standard Cpp17Clock requirements (ADR-0013).
 *
 * Spells out std::chrono::is_clock_v, which libc++ does not ship yet; once it
 * does, this becomes `std::chrono::is_clock_v<C>`.
 */
template <class C>
concept Clock = requires {
	typename C::rep;
	typename C::period;
	typename C::duration;
	typename C::time_point;
	{ C::is_steady } -> std::convertible_to<bool>;
	{ C::now() } -> std::same_as<typename C::time_point>;
};

/// A clock that never goes back: what an elapsed time must be measured on.
template <class C>
concept MonotonicClock = Clock<C> && C::is_steady;

namespace detail {
template <class D>
inline constexpr bool is_chrono_duration = false;

template <class Rep, class Period>
inline constexpr bool is_chrono_duration<std::chrono::duration<Rep, Period>> =
	true;
} // namespace detail

/// A std::chrono::duration: what a timer may report a span in.
template <class D>
concept ChronoDuration = detail::is_chrono_duration<std::remove_cv_t<D>>;

} // namespace redis
