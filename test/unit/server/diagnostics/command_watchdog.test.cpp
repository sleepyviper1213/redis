#include "server/diagnostics/command_watchdog.hpp"

#include "core/chrono/tick_clock.hpp"
#include "server/diagnostics/current_command.hpp"

#include <catch2/catch_test_macros.hpp>
#include <exec/timed_scheduler.hpp>
#include <exec/timed_thread_scheduler.hpp>
#include <exec/when_any.hpp>
#include <stdexec/execution.hpp>

#include <atomic>
#include <chrono>
#include <string>

using namespace redis;
using namespace redis::diagnostics;

// The detector is judged at times the test chooses, so these need neither a
// thread nor real time to pass.
SCENARIO("A command running past the threshold is reported once",
		 "[watchdog]") {
	StallDetector detector(
		command_heartbeat(), ReportPolicy::Once, std::chrono::milliseconds{50});
	const auto t0 = TickClock::now();

	GIVEN("no command running") {
		clear_current_command();
		THEN("nothing is reported, however late") {
			CHECK_FALSE(detector.check(t0 + std::chrono::hours{1}));
		}
	}

	GIVEN("a command that started at t0") {
		set_current_command("DEBUG", 2, t0);

		THEN("it is not reported before the threshold") {
			CHECK_FALSE(detector.check(t0 + std::chrono::milliseconds{10}));
		}
		WHEN("the threshold has passed") {
			const auto stall =
				detector.check(t0 + std::chrono::milliseconds{60});
			THEN("it is reported with its name, size and how long it ran") {
				REQUIRE(stall);
				CHECK(stall.value().subject.name == "DEBUG");
				CHECK(stall.value().subject.argc == 2);
				CHECK(stall.value().running == std::chrono::milliseconds{60});
			}
			AND_THEN("it is not reported again while it keeps running") {
				CHECK_FALSE(detector.check(t0 + std::chrono::seconds{1}));
			}
		}
		WHEN("it ends before the watchdog looks") {
			clear_current_command();
			THEN("nothing is reported") {
				CHECK_FALSE(detector.check(t0 + std::chrono::seconds{1}));
			}
		}
		clear_current_command();
	}

	GIVEN("one long command reported, then another") {
		set_current_command("KEYS", 2, t0);
		REQUIRE(detector.check(t0 + std::chrono::milliseconds{60}));
		set_current_command("SORT", 2, t0 + std::chrono::milliseconds{100});
		THEN("the second one is reported too") {
			const auto stall =
				detector.check(t0 + std::chrono::milliseconds{200});
			REQUIRE(stall);
			CHECK(stall.value().subject.name == "SORT");
		}
		clear_current_command();
	}
}

SCENARIO("Under EveryPeriod, a stuck command is reported at every look",
		 "[watchdog]") {
	StallDetector detector(command_heartbeat(),
						   ReportPolicy::EveryPeriod,
						   std::chrono::milliseconds{50});
	const auto t0 = TickClock::now();
	set_current_command("DEBUG", 2, t0);

	THEN("it is not reported before the threshold") {
		CHECK_FALSE(detector.check(t0 + std::chrono::milliseconds{10}));
	}
	THEN("it is reported at each look past it, with how long it has run") {
		const auto first  = detector.check(t0 + std::chrono::milliseconds{60});
		const auto second = detector.check(t0 + std::chrono::milliseconds{160});
		REQUIRE(first);
		REQUIRE(second);
		CHECK(first.value().running == std::chrono::milliseconds{60});
		CHECK(second.value().running == std::chrono::milliseconds{160});
	}
	clear_current_command();
}

SCENARIO("The watchdog reports a stalled command while it runs", "[watchdog]") {
	GIVEN("no threshold") {
		CommandWatchdog dog(ReportPolicy::Once,
							{.threshold = std::chrono::milliseconds{0}},
							[](const Stall &) noexcept {});
		THEN("it is disabled, and run() completes at once") {
			CHECK_FALSE(dog.is_enabled());
			stdexec::sync_wait(dog.run());
		}
	}

	GIVEN("a threshold, and a command that started long ago") {
		std::atomic<int> reports{0};
		std::string name;
		CommandWatchdog dog(ReportPolicy::Once,
							{.threshold = std::chrono::milliseconds{1},
							 .period    = std::chrono::milliseconds{1}},
							[&](const Stall &stall) noexcept {
								name = stall.subject.name;
								++reports;
							});
		set_current_command(
			"DEBUG", 2, TickClock::now() - std::chrono::seconds{1});

		WHEN("it runs for a while, then is stopped") {
			// The deadline wins the race, which stops the watchdog.
			exec::timed_thread_context timer;
			stdexec::sync_wait(exec::when_any(
				dog.run(),
				exec::schedule_after(timer.get_scheduler(),
									 std::chrono::milliseconds{50})));
			THEN("the command was reported once, by name") {
				CHECK(reports == 1);
				CHECK(name == "DEBUG");
			}
		}
		clear_current_command();
	}
}
