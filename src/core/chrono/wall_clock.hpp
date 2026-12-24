#pragma once

#include "clock.hpp"
#include "saturating_duration.hpp"

#include <chrono>
#include <concepts>

namespace redis {

/**
 * \brief The wall clock as a std::chrono clock (ADR-0018).
 *
 * Its time points are std::chrono::sys_time in milliseconds: POSIX time, what
 * Redis clients and files exchange (EXPIREAT, PXAT, snapshot deadlines).
 * UnixTime is the way in from such a number, time_since_epoch() the way out.
 *
 * Not monotonic: it follows the system time when it is set.
 *
 * \warning Compare its time points with each other, never with a raw
 * std::chrono::system_clock::now(): that converts to a finer unit, which
 * overflows for a deadline near the end of the range.
 */
struct WallClock {
	/// Tick length type, as std::chrono clocks require.
	using duration = std::chrono::milliseconds;
	/// Count type of duration.
	using rep = duration::rep;
	/// Ratio of one tick to a second.
	using period = duration::period;
	/// A Unix time in milliseconds.
	using time_point = std::chrono::sys_time<duration>;

	/// Not monotonic: follows the system time when it is set.
	static constexpr bool is_steady = false;

	/// The current Unix time, rounded down to the millisecond.
	[[nodiscard]]
	static time_point now() noexcept {
		return from_sys(std::chrono::system_clock::now());
	}

	/// \p instant rounded down to the millisecond; saturating. Takes a system
	/// clock's time point only: another clock counts from another epoch.
	template <IntegralDuration D>
	[[nodiscard]]
	static constexpr time_point
	from_sys(std::chrono::sys_time<D> instant) noexcept {
		return time_point(
			detail::saturating_duration_cast<duration,
											 detail::DurationRounding::Down>(
				instant.time_since_epoch()));
	}
};

/**
 * \brief An instant given as a Unix time: `UnixTime{milliseconds{n}}`.
 *
 * For a number from a client or a file, whose epoch no type records. Naming the
 * type is the claim that it counts from 1970: a bare duration does not convert,
 * so "in ten seconds" cannot pass for "at Unix time 10". Give it milliseconds;
 * from_sys() is for a coarser unit that might not fit.
 */
using UnixTime = WallClock::time_point;

static_assert(Clock<WallClock>);
static_assert(!MonotonicClock<WallClock>,
			  "the wall clock can be set back: never measure a span on it");
static_assert(std::same_as<WallClock::time_point,
						   std::chrono::sys_time<std::chrono::milliseconds>>,
			  "Unix milliseconds, as clients and files exchange them");

} // namespace redis
