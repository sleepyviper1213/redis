#pragma once

#include "clock.hpp"
#include "core/utils/saturating.hpp"

#include <chrono>
#include <ratio>

namespace redis::detail {

/// Which way a duration goes when the target unit cannot hold it exactly.
enum class DurationRounding : bool { Down, Up };

/**
 * \brief \p d in the duration \p To, clamped to the range of \p To instead of
 * overflowing.
 */
template <IntegralDuration To, DurationRounding Rounding, IntegralDuration From>
[[nodiscard]]
constexpr To saturating_duration_cast(From d) noexcept {
	using Ratio = std::ratio_divide<typename From::period, typename To::period>;
	if constexpr (Ratio::den == 1) {
		// To is as fine or finer: scale up, which is where overflow lives.
		using Rep = To::rep;
		return To(mul_sat(saturate_cast<Rep>(d.count()),
						  static_cast<Rep>(Ratio::num)));
	} else {
		static_assert(Ratio::num == 1, "periods must divide one another");
		// To is coarser: dividing cannot overflow.
		if constexpr (Rounding == DurationRounding::Up)
			return std::chrono::ceil<To>(d);
		else return std::chrono::floor<To>(d);
	}
}

} // namespace redis::detail
