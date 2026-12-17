#pragma once

#include "clock.hpp"

#include <fmt/base.h>

#include <chrono>
#include <cstdint>

namespace redis {
/**
 * \brief Measures time elapsed since a start point.
 *
 * API modelled after QElapsedTimer; the counterpart of BasicDeadlineTimer,
 * which is when something must be done by, on the same choice of clock
 * (ADR-0013).
 *
 * \tparam Clock A steady clock. steady_clock by default; TickClock for short
 * spans on the hot path, where steady_clock is costly on macOS.
 */
template <MonotonicClock Clock = std::chrono::steady_clock>
class BasicElapsedTimer {
public:
	using clock    = Clock;
	using Duration = Clock::duration;

	/// Starts the timer now.
	BasicElapsedTimer() noexcept : start_(Clock::now()) {}

	/// Restarts the timer from now.
	void start() noexcept { start_ = Clock::now(); }

	/// Restarts the timer and returns the milliseconds elapsed since the
	/// previous start (like QElapsedTimer::restart()).
	[[nodiscard("the time before the restart is lost; use start()")]]
	std::chrono::milliseconds restart() noexcept {
		const auto now = Clock::now();
		const auto ms =
			std::chrono::duration_cast<std::chrono::milliseconds>(now - start_);
		start_ = now;
		return ms;
	}

	/// When the timer was last started.
	[[nodiscard("ignoring when the timer was started wastes the call")]]
	Clock::time_point started() const noexcept {
		return start_;
	}

	/// Time since start or the last restart(), in \p To: the clock's own
	/// duration by default, exact; a coarser \p To truncates (duration_cast),
	/// so seconds are whole seconds rounded down.
	template <ChronoDuration To = Duration>
	[[nodiscard("dropping the time elapsed wastes the call")]]
	To duration_elapsed() const noexcept {
		return std::chrono::duration_cast<To>(Clock::now() - start_);
	}

	[[nodiscard("dropping the nanoseconds elapsed wastes the call")]]
	int64_t nsecs_elapsed() const noexcept {
		return duration_elapsed<std::chrono::nanoseconds>().count();
	}

	/// True if at least \p timeout has elapsed since start or last restart().
	/// An exact integer compare in the clock's own unit; any coarser integer
	/// duration converts to it implicitly.
	[[nodiscard("ignoring whether the timeout has elapsed wastes the call")]]
	bool has_expired(Duration timeout) const noexcept {
		return duration_elapsed() >= timeout;
	}

private:
	Clock::time_point start_;
};

using ElapsedTimer = BasicElapsedTimer<>;
} // namespace redis

template <typename T>
struct fmt::formatter<redis::BasicElapsedTimer<T>> : fmt::formatter<double> {
	auto format(const redis::BasicElapsedTimer<T> &sw,
				format_context &ctx) const -> format_context::iterator {
		return formatter<double>::format(sw.duration_elapsed().count(), ctx);
	}
};