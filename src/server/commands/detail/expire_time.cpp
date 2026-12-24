#include "expire_time.hpp"

#include "core/chrono/deadline_timer.hpp"
#include "core/chrono/wall_clock.hpp"
#include "core/utils/checked.hpp"

#include <chrono>
#include <cstdint>
#include <optional>

namespace redis::detail {

std::optional<DeadlineTimer> expire_time(int64_t amount, ExpireUnit unit,
										 ExpireBase base) noexcept {
	constexpr int64_t MS_PER_S = 1000;
	Checked<int64_t> millis    = amount;
	if (unit == ExpireUnit::Seconds) millis *= MS_PER_S;
	if (base == ExpireBase::Relative)
		millis += WallClock::now().time_since_epoch().count();
	if (millis.has_overflow()) return std::nullopt;
	return DeadlineTimer::at(
		UnixTime{std::chrono::milliseconds{millis.value()}});
}

} // namespace redis::detail
