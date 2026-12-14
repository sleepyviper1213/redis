#include "core/chrono/elapsed_timer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <type_traits>

using namespace std::chrono_literals;

namespace {
/// A steady clock the test moves by hand.
struct FakeClock {
	using duration   = std::chrono::nanoseconds;
	using rep        = duration::rep;
	using period     = duration::period;
	using time_point = std::chrono::time_point<FakeClock>;

	static constexpr bool is_steady = true;

	static inline time_point current{};

	static time_point now() noexcept { return current; }
};

using Timer = redis::BasicElapsedTimer<FakeClock>;

template <typename To>
concept CanAskFor =
	requires(const Timer &timer) { timer.template duration_elapsed<To>(); };
} // namespace

static_assert(redis::ChronoDuration<std::chrono::seconds>);
static_assert(redis::ChronoDuration<const std::chrono::milliseconds>);
static_assert(!redis::ChronoDuration<int>);
static_assert(CanAskFor<std::chrono::seconds>);
static_assert(!CanAskFor<int>, "only a std::chrono::duration may be asked for");
static_assert(
	std::is_same_v<decltype(Timer{}.duration_elapsed()), FakeClock::duration>);

SCENARIO("An elapsed timer reports the time in the unit asked for",
		 "[elapsed_timer]") {
	GIVEN("a timer started 2.7 seconds ago") {
		FakeClock::current = {};
		const Timer timer;
		FakeClock::current += 2700ms;

		THEN("by default it is exact, in the clock's own duration") {
			CHECK(timer.duration_elapsed() == 2700ms);
		}

		THEN("a coarser unit is truncated") {
			CHECK(timer.duration_elapsed<std::chrono::seconds>() == 2s);
			CHECK(timer.duration_elapsed<std::chrono::milliseconds>() ==
				  2700ms);
			CHECK(timer.nsecs_elapsed() == 2'700'000'000);
		}

		THEN("a floating-point unit keeps the fraction") {
			CHECK(timer.duration_elapsed<std::chrono::duration<double>>()
					  .count() == 2.7);
		}
	}
}
