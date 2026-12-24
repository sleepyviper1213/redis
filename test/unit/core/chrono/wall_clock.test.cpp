#include "core/chrono/wall_clock.hpp"

#include "core/chrono/deadline_timer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <type_traits>

using namespace redis;
using std::chrono::milliseconds;
using std::chrono::nanoseconds;
using std::chrono::seconds;

namespace {
template <class T>
concept CanBeFromSys = requires(T t) { WallClock::from_sys(t); };
} // namespace

TEST_CASE("TC-386: WallClock takes only a system clock's instant",
		  "[core][wall_clock]") {
	// A time point brings its epoch along, so another clock's is
	// refused, as are a span and a number.
	STATIC_REQUIRE(CanBeFromSys<std::chrono::system_clock::time_point>);
	STATIC_REQUIRE(CanBeFromSys<std::chrono::sys_seconds>);
	STATIC_REQUIRE_FALSE(CanBeFromSys<std::chrono::steady_clock::time_point>);
	STATIC_REQUIRE_FALSE(CanBeFromSys<std::chrono::file_clock::time_point>);
	STATIC_REQUIRE_FALSE(CanBeFromSys<std::chrono::nanoseconds>);
	STATIC_REQUIRE_FALSE(CanBeFromSys<int64_t>);
	// Nor does a span or a number turn into a Unix time by itself.
	STATIC_REQUIRE_FALSE(std::is_convertible_v<WallClock::duration, UnixTime>);
	STATIC_REQUIRE_FALSE(std::is_constructible_v<UnixTime, WallClock::rep>);
}

SCENARIO("TC-327: WallClock keeps Unix times in milliseconds",
		 "[core][wall_clock]") {
	THEN("a Unix time goes in and comes out the same") {
		const UnixTime instant{milliseconds{1'700'000'000'050}};
		CHECK(instant.time_since_epoch() == milliseconds{1'700'000'000'050});
		CHECK(DeadlineTimer::at(instant).deadline() == instant);
		CHECK(DeadlineTimer::at(instant).since_unix_epoch() ==
			  milliseconds{1'700'000'000'050});
	}
	THEN("a coarser unit is exact") {
		CHECK(WallClock::from_sys(std::chrono::sys_seconds{seconds{100}}) ==
			  UnixTime{milliseconds{100'000}});
	}
	THEN("a finer unit rounds down, also before the epoch") {
		using Fine = std::chrono::sys_time<std::chrono::nanoseconds>;
		CHECK(WallClock::from_sys(Fine{nanoseconds{1'999'999}}) ==
			  UnixTime{milliseconds{1}});
		CHECK(WallClock::from_sys(Fine{nanoseconds{-1}}) ==
			  UnixTime{milliseconds{-1}});
	}
	THEN("what does not fit saturates instead of overflowing") {
		CHECK(WallClock::from_sys(std::chrono::sys_seconds::max()) ==
			  UnixTime::max());
		CHECK(WallClock::from_sys(std::chrono::sys_seconds::min()) ==
			  UnixTime::min());
	}
}
