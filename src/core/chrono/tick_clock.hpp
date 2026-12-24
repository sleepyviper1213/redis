#pragma once

#include "clock.hpp"
#include "core/config.hpp"

#include <chrono>

namespace redis {

/**
 * \brief A monotonic clock cheap enough to read twice per command.
 *
 * For timing short spans on the hot path (per-command stats). On macOS,
 * std::chrono::steady_clock goes through clock_gettime and
 * mach_continuous_time, which also counts time asleep and costs several times
 * a plain counter read; this reads mach_absolute_time instead. Elsewhere it is
 * steady_clock, which is already cheap (vDSO on Linux, QPC on Windows).
 *
 * Do not use it for deadlines or anything that must keep counting while the
 * machine sleeps: on macOS it stops then.
 */
struct TickClock {
	/// Tick length type, as std::chrono clocks require.
	using duration = std::chrono::nanoseconds;
	/// Count type of duration.
	using rep = duration::rep;
	/// Ratio of one tick to a second.
	using period = duration::period;
	/// A point in time on this clock.
	using time_point = std::chrono::time_point<TickClock>;

	/// Monotonic: never goes backwards.
	static constexpr bool is_steady = true;

	/// The current tick. Does not block.
	[[nodiscard]]
	static time_point now() noexcept REDIS_NONBLOCKING;
};

static_assert(MonotonicClock<TickClock>);

} // namespace redis
