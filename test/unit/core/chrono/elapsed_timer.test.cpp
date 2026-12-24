#include "core/chrono/elapsed_timer.hpp"

#include "core/chrono/clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <type_traits>

namespace {
/// A steady clock the test moves by hand.
struct FakeClock {
	using duration   = std::chrono::nanoseconds;
	using rep        = duration::rep;
	using period     = duration::period;
	using time_point = std::chrono::time_point<FakeClock>;

	static constexpr bool is_steady = true;

	// A duration, not a time_point: its value-initialisation calls no
	// constructor, so the static cannot throw.
	static inline duration since_epoch{};

	static time_point now() noexcept { return time_point{since_epoch}; }
};

using Timer = redis::BasicElapsedTimer<FakeClock>;

template <typename To>
concept CanAskFor =
	requires(const Timer &timer) { timer.template elapsed<To>(); };

template <typename T>
concept CanAskAt = requires(const Timer &timer, T t) { timer.elapsed(t); };
} // namespace

TEST_CASE("TC-386: an elapsed timer takes and gives no integer",
		  "[elapsed_timer]") {
	STATIC_REQUIRE(redis::ChronoDuration<std::chrono::seconds>);
	STATIC_REQUIRE(redis::ChronoDuration<const std::chrono::milliseconds>);
	STATIC_REQUIRE_FALSE(redis::ChronoDuration<int>);
	STATIC_REQUIRE(CanAskFor<std::chrono::seconds>);
	STATIC_REQUIRE_FALSE(CanAskFor<int>);
	// An instant of the same clock, not a number.
	STATIC_REQUIRE(CanAskAt<FakeClock::time_point>);
	STATIC_REQUIRE_FALSE(CanAskAt<int>);
	STATIC_REQUIRE_FALSE(CanAskAt<std::chrono::steady_clock::time_point>);
	STATIC_REQUIRE(
		std::is_same_v<decltype(Timer{}.elapsed()), FakeClock::duration>);
}

TEST_CASE("An elapsed timer is its start and nothing more", "[elapsed_timer]") {
	using redis::ElapsedTimer;
	STATIC_REQUIRE(sizeof(ElapsedTimer) == sizeof(ElapsedTimer::time_point));
	STATIC_REQUIRE(std::is_trivially_copyable_v<ElapsedTimer>);
}

SCENARIO("An elapsed timer reports the time in the unit asked for",
		 "[elapsed_timer]") {
	GIVEN("a timer started 2.7 seconds ago") {
		FakeClock::since_epoch = {};
		const Timer timer;
		FakeClock::since_epoch += std::chrono::milliseconds{2700};

		THEN("by default it is exact, in the clock's own duration") {
			CHECK(timer.elapsed() == std::chrono::milliseconds{2700});
		}

		THEN("a coarser unit is truncated") {
			CHECK(timer.elapsed<std::chrono::seconds>() ==
				  std::chrono::seconds{2});
			CHECK(timer.elapsed<std::chrono::milliseconds>() ==
				  std::chrono::milliseconds{2700});
		}

		THEN("a floating-point unit keeps the fraction") {
			CHECK(timer.elapsed<std::chrono::duration<double>>().count() ==
				  2.7);
		}
	}
}

SCENARIO("Laps of an elapsed timer add up to the whole", "[elapsed_timer]") {
	GIVEN("a timer restarted at uneven times, off the millisecond") {
		FakeClock::since_epoch = {};
		const auto begin       = FakeClock::now();
		Timer timer;
		Timer::duration total{};
		for (const auto step : {std::chrono::nanoseconds{1'999'999},
								std::chrono::nanoseconds{1},
								std::chrono::nanoseconds{700'000'003}}) {
			FakeClock::since_epoch += step;
			total += timer.restart();
		}

		THEN("nothing is lost to rounding, and a late reading adds no drift") {
			CHECK(total == FakeClock::now() - begin);
			CHECK(timer.started_at() == FakeClock::now());
			CHECK(timer.elapsed() == Timer::duration::zero());
		}
	}
}
