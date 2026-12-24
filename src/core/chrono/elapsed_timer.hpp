#pragma once

#include "clock.hpp"

#include <chrono>

namespace redis {

/**
 * \brief Time elapsed since a start point; the twin of BasicDeadlineTimer,
 * which is when something must be done by (ADR-0018).
 *
 * Returns std::chrono durations, never integers. For a timeout, compare:
 * `timer.elapsed() >= timeout`.
 *
 * \tparam C A steady clock. steady_clock by default; TickClock for short spans
 * on the hot path, where steady_clock is costly on macOS.
 */
template <MonotonicClock C = std::chrono::steady_clock>
class BasicElapsedTimer {
public:
	/// The clock the timer reads.
	using clock = C;
	/// The clock's duration type.
	using duration = C::duration;
	/// The clock's time point type.
	using time_point = C::time_point;

	/// Starts the timer now.
	BasicElapsedTimer() noexcept : started_at_(C::now()) {}

	/// When the timer was last started.
	[[nodiscard]]
	time_point started_at() const noexcept {
		return started_at_;
	}

	/// Time from the start to \p now, in \p To: the clock's own duration by
	/// default, exact; a coarser \p To truncates, so seconds are whole seconds.
	template <ChronoDuration To = duration>
	[[nodiscard]]
	To elapsed(time_point now) const noexcept {
		return std::chrono::duration_cast<To>(now - started_at_);
	}

	/// Time since the start, in \p To.
	template <ChronoDuration To = duration>
	[[nodiscard]]
	To elapsed() const noexcept {
		return elapsed<To>(C::now());
	}

	/// Starts the timer again. \return the time since the previous start,
	/// exact, so that laps add up to the whole.
	duration restart() noexcept {
		const auto now = C::now();
		const auto lap = elapsed(now);
		started_at_    = now;
		return lap;
	}

private:
	time_point started_at_;
};

using ElapsedTimer = BasicElapsedTimer<>;

} // namespace redis
