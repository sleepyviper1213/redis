#pragma once

#include "clock.hpp"
#include "core/utils/saturating.hpp"
#include "saturating_duration.hpp"
#include "wall_clock.hpp"

#include <chrono>
#include <concepts>

namespace redis {

/**
 * \brief A deadline on the clock \p C: when something must be done by, as its
 * twin BasicElapsedTimer is how long something has run (ADR-0018).
 *
 * Takes and returns the clock's time points and std::chrono durations, never
 * integers. The queries read the clock, or answer for a \p now the caller has:
 * use that to ask more than once, or about many deadlines, and get answers that
 * agree.
 *
 * \tparam C Any std::chrono clock. steady_clock by default; WallClock for
 * deadlines that are Unix times (DeadlineTimer).
 */
template <Clock C = std::chrono::steady_clock>
class [[nodiscard("a deadline that is dropped is never checked")]]
BasicDeadlineTimer {
public:
	/// The clock the deadline is on.
	using clock = C;
	/// The clock's duration type.
	using duration = C::duration;
	/// The clock's time point type.
	using time_point = C::time_point;

	static_assert(IntegralDuration<duration>,
				  "saturation needs a clock that counts in integers");

	/// A deadline at \p deadline.
	static constexpr BasicDeadlineTimer at(time_point deadline) noexcept {
		return BasicDeadlineTimer(deadline);
	}

	/// A deadline \p from_now after now; negative is in the past. Rounds up to
	/// the clock's tick, so a timeout is never cut short, and saturates: too
	/// far ahead is never().
	template <IntegralDuration D>
	static BasicDeadlineTimer after(D from_now) noexcept {
		const auto by =
			detail::saturating_duration_cast<duration,
											 detail::DurationRounding::Up>(
				from_now);
		return BasicDeadlineTimer(time_point(duration(
			add_sat(C::now().time_since_epoch().count(), by.count()))));
	}

	/// A deadline that does not pass.
	static constexpr BasicDeadlineTimer never() noexcept {
		return BasicDeadlineTimer(time_point::max());
	}

	/// The instant the deadline falls on.
	[[nodiscard]]
	constexpr time_point deadline() const noexcept {
		return deadline_;
	}

	/// The deadline as the time since the Unix epoch, to write out.
	[[nodiscard]]
	constexpr duration since_unix_epoch() const noexcept
		requires std::same_as<C, WallClock>
	{
		return deadline_.time_since_epoch();
	}

	/// Whether this is never().
	[[nodiscard]]
	constexpr bool is_never() const noexcept {
		return deadline_ == time_point::max();
	}

	/// Whether the deadline has passed at \p now: \p now is at or after it.
	[[nodiscard]]
	constexpr bool has_expired(time_point now) const noexcept {
		return now >= deadline_;
	}

	/// Whether the deadline has passed.
	[[nodiscard]]
	bool has_expired() const noexcept {
		return has_expired(C::now());
	}

	/// Time left at \p now: zero exactly when has_expired(now).
	[[nodiscard]]
	constexpr duration remaining(time_point now) const noexcept {
		if (has_expired(now)) return duration::zero();
		return duration(sub_sat(deadline_.time_since_epoch().count(),
								now.time_since_epoch().count()));
	}

	/// Time left; zero once the deadline has passed.
	[[nodiscard]]
	duration remaining() const noexcept {
		return remaining(C::now());
	}

	/// Ordered by the instant, earliest first.
	friend constexpr auto operator<=>(const BasicDeadlineTimer &,
									  const BasicDeadlineTimer &) = default;

private:
	explicit constexpr BasicDeadlineTimer(time_point deadline) noexcept
		: deadline_(deadline) {}

	time_point deadline_;
};

/// Key expiry: deadlines that are Unix times, on the wall clock.
using DeadlineTimer = BasicDeadlineTimer<WallClock>;

} // namespace redis
