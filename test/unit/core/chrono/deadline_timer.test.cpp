#include "core/chrono/deadline_timer.hpp"

#include "core/chrono/tick_clock.hpp"
#include "core/chrono/wall_clock.hpp"

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <concepts>
#include <cstdint>
#include <thread>
#include <type_traits>

using namespace redis;
using std::chrono::microseconds;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {
template <class Timer, class T>
concept CanBeAt = requires(T t) { Timer::at(t); };
template <class Timer, class T>
concept CanBeAfter = requires(T t) { Timer::after(t); };
template <class Timer, class T>
concept CanAskAt = requires(const Timer &timer, T t) {
	timer.has_expired(t);
	timer.remaining(t);
};

template <class Timer>
concept HasUnixTime =
	requires(const Timer &timer) { timer.since_unix_epoch(); };

using SteadyDeadline = BasicDeadlineTimer<std::chrono::steady_clock>;
constexpr auto NOON  = UnixTime{seconds{1'700'000'000}};
} // namespace

TEST_CASE("TC-386: a deadline takes no integer and no other clock's instant",
		  "[core][deadline_timer]") {
	// Neither a number nor a span is an instant: at() or after() says which.
	STATIC_REQUIRE_FALSE(
		std::is_constructible_v<DeadlineTimer, WallClock::rep>);
	STATIC_REQUIRE_FALSE(
		std::is_constructible_v<DeadlineTimer, WallClock::duration>);
	STATIC_REQUIRE_FALSE(
		std::equality_comparable_with<DeadlineTimer, SteadyDeadline>);
	STATIC_REQUIRE(CanBeAt<DeadlineTimer, WallClock::time_point>);
	STATIC_REQUIRE_FALSE(CanBeAt<DeadlineTimer, int64_t>);
	STATIC_REQUIRE_FALSE(CanBeAt<DeadlineTimer, std::chrono::milliseconds>);
	STATIC_REQUIRE_FALSE(
		CanBeAt<DeadlineTimer, std::chrono::steady_clock::time_point>);
	STATIC_REQUIRE(CanBeAfter<DeadlineTimer, std::chrono::nanoseconds>);
	STATIC_REQUIRE_FALSE(CanBeAfter<DeadlineTimer, int64_t>);
	STATIC_REQUIRE_FALSE(
		CanBeAfter<DeadlineTimer, std::chrono::duration<double>>);
	// A Unix time means something only on the wall clock.
	STATIC_REQUIRE(HasUnixTime<DeadlineTimer>);
	STATIC_REQUIRE_FALSE(HasUnixTime<SteadyDeadline>);
	STATIC_REQUIRE(CanAskAt<DeadlineTimer, WallClock::time_point>);
	STATIC_REQUIRE_FALSE(CanAskAt<DeadlineTimer, int64_t>);
	STATIC_REQUIRE_FALSE(CanAskAt<SteadyDeadline, WallClock::time_point>);
}

TEST_CASE("A deadline is an instant and nothing more",
		  "[core][deadline_timer]") {
	// The keyspace stores each key's deadline in both of its expiry indexes.
	STATIC_REQUIRE(sizeof(DeadlineTimer) == sizeof(WallClock::time_point));
	STATIC_REQUIRE(std::is_trivially_copyable_v<DeadlineTimer>);
	// The sweep keeps them in order.
	STATIC_REQUIRE(std::totally_ordered<DeadlineTimer>);
	// "No deadline" is std::nullopt or never(), not a default value.
	STATIC_REQUIRE_FALSE(std::is_default_constructible_v<DeadlineTimer>);
}

SCENARIO("TC-123: DeadlineTimer saturates instead of overflowing",
		 "[core][deadline_timer]") {
	THEN("a huge relative deadline never passes") {
		CHECK(DeadlineTimer::after(std::chrono::seconds::max()).is_never());
		CHECK(
			DeadlineTimer::after(std::chrono::milliseconds::max()).is_never());
	}
	THEN("a huge negative deadline is long past, not wrapped") {
		const auto past = DeadlineTimer::after(std::chrono::seconds::min());
		CHECK(past.has_expired());
		CHECK(past.remaining() == milliseconds{0});
	}
	THEN("the time left is clamped, however far apart the instants are") {
		CHECK(DeadlineTimer::never().remaining(WallClock::time_point::min()) ==
			  WallClock::duration::max());
		CHECK(DeadlineTimer::at(WallClock::time_point::min())
				  .remaining(WallClock::time_point::max()) == milliseconds{0});
	}
}

TEMPLATE_TEST_CASE("TC-326: a deadline saturates on any clock",
				   "[core][deadline_timer]", std::chrono::steady_clock,
				   TickClock, WallClock) {
	using Timer = BasicDeadlineTimer<TestType>;

	SECTION("the largest duration from now never passes") {
		CHECK(Timer::after(std::chrono::hours::max()).is_never());
	}

	SECTION("the most negative duration is long past, not wrapped") {
		const auto past = Timer::after(std::chrono::hours::min());
		CHECK(past.has_expired());
		CHECK(past.remaining() == Timer::duration::zero());
	}

	SECTION("never() has all the time the clock has left") {
		const auto now = TestType::now();
		CHECK_FALSE(Timer::never().has_expired(now));
		CHECK(Timer::never().remaining(now) ==
			  Timer::duration::max() - now.time_since_epoch());
	}
}

SCENARIO("TC-384: a deadline passes at its instant, not before",
		 "[core][deadline_timer]") {
	const auto timer = DeadlineTimer::at(NOON);

	THEN("a millisecond before, there is a millisecond left") {
		CHECK_FALSE(timer.has_expired(NOON - milliseconds{1}));
		CHECK(timer.remaining(NOON - milliseconds{1}) == milliseconds{1});
	}
	THEN("at the instant it has expired, with nothing left") {
		CHECK(timer.has_expired(NOON));
		CHECK(timer.remaining(NOON) == milliseconds{0});
	}
	THEN("after it, nothing is left either") {
		CHECK(timer.has_expired(NOON + milliseconds{1}));
		CHECK(timer.remaining(NOON + milliseconds{1}) == milliseconds{0});
	}
	THEN("an earlier deadline orders first") {
		CHECK(DeadlineTimer::at(NOON - milliseconds{1}) < timer);
		CHECK(DeadlineTimer::at(NOON) == timer);
		CHECK(timer < DeadlineTimer::never());
	}
}

SCENARIO("TC-385: a timeout rounds up to the clock's tick",
		 "[core][deadline_timer]") {
	// The clock's reading before the call, so each bound holds however long
	// the call takes.
	const auto before = WallClock::now();

	THEN("a part of a millisecond counts as a whole one") {
		CHECK(DeadlineTimer::after(microseconds{900}).deadline() >=
			  before + milliseconds{1});
		CHECK(DeadlineTimer::after(microseconds{1500}).deadline() >=
			  before + milliseconds{2});
	}
}

// Waits on the real clock: excluded under the sanitizers (DX-93).
SCENARIO("TC-333: a wall-clock deadline expires on the real clock",
		 "[core][deadline_timer][timing]") {
	const auto timer = DeadlineTimer::after(milliseconds{50});
	CHECK(timer.remaining() <= milliseconds{50});
	CHECK_FALSE(timer.has_expired());

	std::this_thread::sleep_for(milliseconds{300});
	CHECK(timer.has_expired());
	CHECK(timer.remaining() == milliseconds{0});
}
