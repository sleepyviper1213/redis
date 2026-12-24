#pragma once
#include "core/chrono/deadline_timer.hpp"


#include <cstdint>
#include <optional>

namespace redis::detail {

/// Whether an expiry argument counts seconds or milliseconds, and from when.
enum class ExpireUnit : bool { Seconds, Milliseconds };
enum class ExpireBase : bool { Relative, Absolute };

/**
 * \brief The deadline an EXPIRE / SET expiry argument names, or std::nullopt if
 * the arithmetic overflows - Redis's "invalid expire time".
 *
 * Redis's rule: seconds are scaled to milliseconds, and a relative amount is
 * added to the current time, both without overflowing an int64. (DeadlineTimer
 * itself saturates; the commands reject instead, so a client is told rather
 * than silently given a key that never expires.)
 */
[[nodiscard("nullopt is the only sign the deadline overflowed")]]
std::optional<DeadlineTimer> expire_time(int64_t amount, ExpireUnit unit,
												ExpireBase base) noexcept;

} // namespace redis::detail
