#include "core/chrono/saturating_duration.hpp"

#include "core/chrono/clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>

using namespace redis;
using std::chrono::microseconds;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {
constexpr auto round_up(IntegralDuration auto d) {
	return detail::saturating_duration_cast<milliseconds,
											detail::DurationRounding::Up>(d);
}

constexpr auto round_down(IntegralDuration auto d) {
	return detail::saturating_duration_cast<milliseconds,
											detail::DurationRounding::Down>(d);
}
} // namespace

// STATIC_REQUIRE: a constant expression cannot overflow, so these also show
// that no step of the conversion does.
TEST_CASE("TC-385: a duration rounds the way it is asked to",
		  "[core][saturating_duration]") {
	SECTION("up, so that a timeout is never cut short") {
		STATIC_REQUIRE(round_up(microseconds{1}) == milliseconds{1});
		STATIC_REQUIRE(round_up(microseconds{1000}) == milliseconds{1});
		STATIC_REQUIRE(round_up(microseconds{-1}) == milliseconds{0});
	}
	SECTION("down is towards the past, not towards zero") {
		STATIC_REQUIRE(round_down(microseconds{999}) == milliseconds{0});
		STATIC_REQUIRE(round_down(microseconds{-1}) == -milliseconds{1});
	}
	SECTION("a coarser unit is exact either way") {
		STATIC_REQUIRE(round_up(seconds{2}) == milliseconds{2000});
		STATIC_REQUIRE(round_down(seconds{2}) == milliseconds{2000});
	}
}

TEST_CASE("TC-326: a duration that does not fit is clamped, not wrapped",
		  "[core][saturating_duration]") {
	STATIC_REQUIRE(round_up(std::chrono::seconds::max()) ==
				   milliseconds::max());
	STATIC_REQUIRE(round_down(std::chrono::seconds::min()) ==
				   milliseconds::min());
	STATIC_REQUIRE(round_up(std::chrono::nanoseconds::max()) ==
				   round_down(std::chrono::nanoseconds::max()) +
					   milliseconds{1});
}

TEST_CASE("TC-386: only an integral duration can be converted",
		  "[core][saturating_duration]") {
	STATIC_REQUIRE(IntegralDuration<milliseconds>);
	STATIC_REQUIRE_FALSE(IntegralDuration<std::chrono::duration<double>>);
	STATIC_REQUIRE_FALSE(IntegralDuration<int>);
}
