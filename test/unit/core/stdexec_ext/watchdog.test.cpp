#include "core/stdexec_ext/watchdog.hpp"

#include "core/chrono/elapsed_timer.hpp"
#include "support/wait.hpp"

#include <catch2/catch_test_macros.hpp>
#include <exec/timed_scheduler.hpp>
#include <exec/timed_thread_scheduler.hpp>
#include <exec/when_any.hpp>
#include <stdexec/execution.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

using namespace redis::stdexec_ext;
using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;
namespace ex = stdexec;

namespace {
/// Work that takes \p d, timed on \p scheduler: it waits, as a slow
/// operation would, and a stop request ends the wait.
auto slow(exec::timed_thread_scheduler scheduler, std::chrono::milliseconds d) {
	return exec::schedule_after(scheduler, d) | ex::then([] { return 42; });
}

/// Work on \p scheduler that goes on until there are \p count \p reports of
/// it, and a little longer in case there is one too many. It outlives what it
/// waits for however slow the machine is, where work of a fixed length can end
/// before the watch had its turn.
auto until_reported(exec::timed_thread_scheduler scheduler,
					const std::atomic<int> &reports, int count) {
	return ex::schedule(scheduler) | ex::then([&reports, count] {
			   (void)redis::test::wait_for(
				   [&reports, count] { return reports >= count; });
			   std::this_thread::sleep_for(milliseconds{20});
			   return 42;
		   });
}

/// What the heartbeat tests describe work with: a name and a size, as the
/// server describes a command.
struct Job {
	std::string_view name;
	std::size_t size = 0;
};

using Clock = std::chrono::steady_clock;
} // namespace

SCENARIO("watched() reports work still running past the threshold",
		 "[watchdog][watched]") {
	// One thread for the work, one for the watch: the watch must not share
	// the work's thread.
	exec::timed_thread_context work_context;
	exec::timed_thread_context watch_context;
	const auto work_on  = work_context.get_scheduler();
	const auto watch_on = watch_context.get_scheduler();

	std::atomic<int> reports{0};
	std::atomic<std::chrono::steady_clock::rep> last{0};
	const auto on_stall =
		[&](std::chrono::steady_clock::duration ran) noexcept {
			last = ran.count();
			++reports;
		};

	GIVEN("work that finishes before the threshold") {
		const auto [value] =
			ex::sync_wait(watched<ReportPolicy::Once>(
							  ex::just(7), watch_on, hours{1}, on_stall))
				.value();
		THEN("its value comes through, at once and unreported") {
			CHECK(value == 7);
			CHECK(reports == 0);
		}
	}

	GIVEN("work that runs past the threshold, under Once") {
		const auto [value] =
			ex::sync_wait(
				watched<ReportPolicy::Once>(until_reported(work_on, reports, 1),
											watch_on,
											milliseconds{5},
											on_stall))
				.value();
		THEN("it is reported once, with how long it had run, and completes") {
			CHECK(value == 42);
			CHECK(reports == 1);
			CHECK(std::chrono::steady_clock::duration(last.load()) >=
				  milliseconds{5});
		}
	}

	GIVEN("work that runs past the threshold, under EveryPeriod") {
		ex::sync_wait(watched<ReportPolicy::EveryPeriod>(
			until_reported(work_on, reports, 2),
			watch_on,
			milliseconds{5},
			on_stall));
		THEN("it is reported again while it keeps running") {
			CHECK(reports > 1);
		}
	}

	GIVEN("work that fails") {
		const auto failing = ex::just() | ex::then([]() -> int {
								 throw std::runtime_error("boom");
							 });
		THEN("the error comes through, unreported") {
			CHECK_THROWS_AS(ex::sync_wait(watched<ReportPolicy::Once>(
								failing, watch_on, hours{1}, on_stall)),
							std::runtime_error);
			CHECK(reports == 0);
		}
	}

	GIVEN("work stopped from outside before it finishes") {
		// The other side wins the race, which stops the watched work.
		ex::sync_wait(
			exec::when_any(watched<ReportPolicy::Once>(slow(work_on, hours{1}) |
														   ex::then([](int) {}),
													   watch_on,
													   hours{1},
													   on_stall),
						   exec::schedule_after(work_on, milliseconds{5})));
		THEN("the stop reaches the work, and nothing is reported") {
			CHECK(reports == 0);
		}
	}

	GIVEN("the adaptor form") {
		const auto [value] =
			ex::sync_wait(until_reported(work_on, reports, 1) |
						  watched<ReportPolicy::Once>(
							  watch_on, milliseconds{5}, on_stall))
				.value();
		THEN("it is the same watch") {
			CHECK(value == 42);
			CHECK(reports == 1);
		}
	}
}

SCENARIO("time_limited() abandons work that runs past its limit",
		 "[watchdog][time_limited]") {
	exec::timed_thread_context work_context;
	exec::timed_thread_context timer_context;
	const auto work_on  = work_context.get_scheduler();
	const auto timer_on = timer_context.get_scheduler();

	std::atomic<int> expiries{0};
	const auto on_expiry = [&expiries] {
		++expiries;
		return -1;
	};

	GIVEN("work that finishes within the limit") {
		const auto [value] =
			ex::sync_wait(time_limited(slow(work_on, milliseconds{1}),
									   timer_on,
									   hours{1},
									   on_expiry))
				.value();
		THEN("its value comes through, and the limit never ran out") {
			CHECK(value == 42);
			CHECK(expiries == 0);
		}
	}

	GIVEN("work that would run past the limit") {
		const redis::ElapsedTimer timer;
		const auto [value] = ex::sync_wait(time_limited(slow(work_on, hours{1}),
														timer_on,
														milliseconds{10},
														on_expiry))
								 .value();
		THEN("it is cancelled at the limit, ending with on_expiry's value") {
			CHECK(value == -1);
			CHECK(expiries == 1);
			// The limit is 10ms; this only rules out waiting for the work.
			CHECK(timer.elapsed() < seconds{30});
		}
	}

	GIVEN("work that fails within the limit") {
		const auto failing = ex::just() | ex::then([]() -> int {
								 throw std::runtime_error("boom");
							 });
		THEN("the error comes through") {
			CHECK_THROWS_AS(ex::sync_wait(time_limited(
								failing, timer_on, hours{1}, on_expiry)),
							std::runtime_error);
			CHECK(expiries == 0);
		}
	}

	GIVEN("the adaptor form") {
		const auto [value] =
			ex::sync_wait(slow(work_on, hours{1}) |
						  time_limited(timer_on, milliseconds{10}, on_expiry))
				.value();
		THEN("it is the same race") {
			CHECK(value == -1);
			CHECK(expiries == 1);
		}
	}
}

namespace {
/// How a fail_after() race ended, for a test to look at: with a value, with
/// an error code, or with an exception.
struct Ending {
	int value = 0;
	std::error_code code;
	bool threw = false;
};

/// Turns a race's value into an Ending.
struct EndedWithValue {
	Ending operator()(int value) const {
		return {.value = value, .code = {}, .threw = false};
	}
};

/// Turns a race's error into an Ending, telling an error code from an
/// exception.
struct EndedWithError {
	Ending operator()(std::error_code code) const {
		return {.value = 0, .code = code, .threw = false};
	}

	Ending operator()(const std::exception_ptr & /*error*/) const {
		return {.value = 0, .code = {}, .threw = true};
	}
};

/// How \p race ended, waiting for it.
template <class Race>
Ending ending_of(Race &&race) {
	auto [ending] =
		ex::sync_wait(std::forward<Race>(race) | ex::then(EndedWithValue{}) |
					  ex::upon_error(EndedWithError{}))
			.value();
	return ending;
}

/// Blocks until \p flag is set: work that a stop request cannot end.
void spin_until(const std::atomic<bool> &flag) {
	while (!flag) std::this_thread::sleep_for(milliseconds{1});
}
} // namespace

SCENARIO("fail_after() fails work that runs past its limit",
		 "[watchdog][fail_after]") {
	exec::timed_thread_context work_context;
	exec::timed_thread_context timer_context;
	const auto work_on  = work_context.get_scheduler();
	const auto timer_on = timer_context.get_scheduler();

	GIVEN("work that would run past the limit, and ends when stopped") {
		std::atomic<bool> stopped{false};
		const auto work =
			slow(work_on, seconds{10}) | ex::let_stopped([&stopped] {
				stopped = true;
				return ex::just_stopped();
			});

		const redis::ElapsedTimer timer;
		const Ending ending =
			ending_of(work | fail_after(timer_on, milliseconds{100}));

		THEN("it fails with timed_out, an error code, once the work stopped") {
			CHECK(ending.code == std::errc::timed_out);
			CHECK_FALSE(ending.threw);
			CHECK(stopped);
			CHECK(timer.elapsed() < seconds{5});
		}
	}

	GIVEN("work that answers within the limit") {
		const redis::ElapsedTimer timer;
		const Ending ending =
			ending_of(ex::just(42) | fail_after(timer_on, seconds{10}));

		THEN("its value comes through, without waiting out the limit") {
			CHECK(ending.value == 42);
			CHECK_FALSE(ending.code);
			CHECK(timer.elapsed() < seconds{5});
		}
	}

	GIVEN("work that fails within the limit") {
		const redis::ElapsedTimer timer;
		const Ending ending = ending_of(ex::just_error(std::make_error_code(
											std::errc::connection_refused)) |
										fail_after(timer_on, seconds{10}));

		THEN("its error comes through, not timed_out") {
			CHECK(ending.code == std::errc::connection_refused);
			CHECK(timer.elapsed() < seconds{5});
		}
	}

	GIVEN("work that a stop cannot end, and an on_expiry that forces it") {
		std::atomic<bool> released{false};
		std::atomic<bool> work_ended{false};
		std::atomic<bool> forced_while_running{false};
		std::atomic<int> expiries{0};

		const auto work  = ex::schedule(work_on) | ex::then([&] {
							  spin_until(released);
							  work_ended = true;
							  return 42;
						   });
		const auto force = [&] {
			++expiries;
			forced_while_running = !work_ended;
			released             = true;
		};

		const redis::ElapsedTimer timer;
		const Ending ending =
			ending_of(fail_after(work, timer_on, milliseconds{100}, force));

		THEN("on_expiry runs once, at the limit, while the work still runs") {
			CHECK(expiries == 1);
			CHECK(forced_while_running);
			CHECK(timer.elapsed() >= milliseconds{100});
		}

		THEN("the race fails with timed_out") {
			CHECK(ending.code == std::errc::timed_out);
		}
	}
}

SCENARIO("fail_after() decides for the timeout before it forces the work",
		 "[watchdog][fail_after]") {
	// TC-374. on_expiry used to run before the timeout was produced, so work
	// it released could finish first and the race answered with its value.
	exec::timed_thread_context work_context;
	exec::timed_thread_context timer_context;
	const auto work_on  = work_context.get_scheduler();
	const auto timer_on = timer_context.get_scheduler();

	GIVEN("forced work that has ended by the time on_expiry returns") {
		std::atomic<bool> released{false};
		std::atomic<bool> work_ended{false};

		const auto work = ex::schedule(work_on) | ex::then([&] {
							  spin_until(released);
							  work_ended = true;
							  return 42;
						  });
		// The worst order for the timeout: the work's value is ready before
		// on_expiry is done.
		const auto force = [&] {
			released = true;
			spin_until(work_ended);
		};

		const Ending ending =
			ending_of(fail_after(work, timer_on, milliseconds{50}, force));

		THEN("the race still fails with timed_out") {
			CHECK(ending.code == std::errc::timed_out);
			CHECK(ending.value == 0);
			CHECK(work_ended);
		}
	}

	GIVEN("a race stopped from outside before the limit") {
		std::atomic<int> expiries{0};
		const auto count = [&] { ++expiries; };
		ex::inplace_stop_source stop;

		const std::jthread stopper([&stop] {
			std::this_thread::sleep_for(milliseconds{20});
			stop.request_stop();
		});
		const auto result = ex::sync_wait(
			fail_after(
				slow(work_on, seconds{10}), timer_on, seconds{10}, count) |
			ex::write_env(ex::prop{ex::get_stop_token, stop.get_token()}));

		THEN("it ends stopped, and on_expiry does not run") {
			CHECK_FALSE(result.has_value());
			CHECK(expiries == 0);
		}
	}
}

SCENARIO("escalate() reports slow work, then abandons it",
		 "[watchdog][escalate]") {
	exec::timed_thread_context work_context;
	exec::timed_thread_context watch_context;
	const auto work_on  = work_context.get_scheduler();
	const auto watch_on = watch_context.get_scheduler();

	std::atomic<int> reports{0};
	std::atomic<int> expiries{0};
	const auto on_stall =
		[&reports](std::chrono::steady_clock::duration) noexcept { ++reports; };
	const auto on_expiry = [&expiries] {
		++expiries;
		return -1;
	};
	const Escalation<std::chrono::milliseconds> limits{
		.report_after = milliseconds{5}, .cancel_after = milliseconds{500}};

	GIVEN("work that ends between the two limits") {
		// The second limit is longer than the work waits for its report.
		const Escalation<std::chrono::milliseconds> patient{
			.report_after = milliseconds{5}, .cancel_after = seconds{60}};
		const auto [value] =
			ex::sync_wait(escalate<ReportPolicy::Once>(
							  until_reported(work_on, reports, 1),
							  watch_on,
							  patient,
							  on_stall,
							  on_expiry))
				.value();
		THEN("it is reported, and finishes") {
			CHECK(value == 42);
			CHECK(reports == 1);
			CHECK(expiries == 0);
		}
	}

	GIVEN("work that runs past both") {
		const auto [value] =
			ex::sync_wait(slow(work_on, hours{1}) |
						  escalate<ReportPolicy::Once>(
							  watch_on, limits, on_stall, on_expiry))
				.value();
		THEN("it is reported, then abandoned") {
			CHECK(value == -1);
			CHECK(reports == 1);
			CHECK(expiries == 1);
		}
	}

	GIVEN("work that ends before either") {
		const auto [value] =
			ex::sync_wait(
				escalate<ReportPolicy::Once>(
					ex::just(7), watch_on, limits, on_stall, on_expiry))
				.value();
		THEN("nothing happens to it") {
			CHECK(value == 7);
			CHECK(reports == 0);
			CHECK(expiries == 0);
		}
	}
}

SCENARIO("A heartbeat slot says what work is running, consistently",
		 "[watchdog][heartbeat]") {
	HeartbeatSlot<Job, Clock> slot;
	const auto t0 = Clock::now();

	GIVEN("a slot that has never beaten") {
		THEN("it reads as idle") { CHECK_FALSE(slot.read()); }
	}

	GIVEN("work that has started") {
		slot.beat({.name = "SORT", .size = 3}, t0);
		THEN("it reads back whole, with when it started") {
			const auto beat = slot.read();
			REQUIRE(beat);
			CHECK(beat.value().subject.name == "SORT");
			CHECK(beat.value().subject.size == 3);
			CHECK(beat.value().started == t0);
		}
		WHEN("it ends") {
			slot.rest();
			THEN("the slot reads as idle again") { CHECK_FALSE(slot.read()); }
		}
	}

	GIVEN("two pieces of work, one after the other") {
		slot.beat({.name = "A", .size = 1}, t0);
		const auto first = slot.read();
		slot.rest();
		slot.beat({.name = "B", .size = 2}, t0);
		const auto second = slot.read();
		THEN("their generations tell them apart, in order") {
			REQUIRE(first);
			REQUIRE(second);
			CHECK(second.value().generation > first.value().generation);
		}
	}

	GIVEN("a reader while the writer beats as fast as it can") {
		// Each name goes with its own size: a read that mixed two beats would
		// pair a name with the other's size.
		constexpr std::string_view LONG  = "ZRANGEBYSCORE";
		constexpr std::string_view SHORT = "GET";
		std::atomic<bool> done{false};
		std::thread writer([&] {
			for (int i = 0; i < 200'000; ++i) {
				const auto name = i % 2 == 0 ? LONG : SHORT;
				slot.beat({.name = name, .size = name.size()}, t0);
				slot.rest();
			}
			done = true;
		});
		int mixed = 0;
		while (!done) {
			if (const auto beat = slot.read())
				if (beat->subject.name.size() != beat->subject.size) ++mixed;
		}
		writer.join();
		THEN("no read mixes two beats") { CHECK(mixed == 0); }
	}
}

// The detector is judged at times the test chooses, so these need neither a
// thread nor real time to pass.
SCENARIO("A stall detector reports work past its threshold",
		 "[watchdog][heartbeat]") {
	HeartbeatSlot<Job, Clock> slot;
	const auto t0 = Clock::now();

	GIVEN("ReportPolicy::Once") {
		StallDetector<Job, Clock> detector(
			slot, ReportPolicy::Once, milliseconds{50});
		slot.beat({.name = "KEYS", .size = 2}, t0);
		THEN("it is not reported before the threshold") {
			CHECK_FALSE(detector.check(t0 + milliseconds{10}));
		}
		THEN("it is reported once past it, with how long it ran") {
			const auto stall = detector.check(t0 + milliseconds{60});
			REQUIRE(stall);
			CHECK(stall.value().subject.name == "KEYS");
			CHECK(stall.value().running == milliseconds{60});
			CHECK_FALSE(detector.check(t0 + seconds{1}));
		}
		THEN("the next piece of work is reported too") {
			REQUIRE(detector.check(t0 + milliseconds{60}));
			slot.beat({.name = "SORT", .size = 2}, t0 + milliseconds{100});
			const auto stall = detector.check(t0 + milliseconds{200});
			REQUIRE(stall);
			CHECK(stall.value().subject.name == "SORT");
		}
	}

	GIVEN("ReportPolicy::EveryPeriod") {
		StallDetector<Job, Clock> detector(
			slot, ReportPolicy::EveryPeriod, milliseconds{50});
		slot.beat({.name = "KEYS", .size = 2}, t0);
		THEN("it is reported at every look past the threshold") {
			const auto first  = detector.check(t0 + milliseconds{60});
			const auto second = detector.check(t0 + milliseconds{160});
			REQUIRE(first);
			REQUIRE(second);
			CHECK(second.value().running == milliseconds{160});
		}
	}
}

SCENARIO("monitor() reports work stuck past its threshold",
		 "[watchdog][heartbeat]") {
	exec::timed_thread_context watch_context;
	exec::timed_thread_context timer_context;
	HeartbeatSlot<Job, Clock> slot;
	std::atomic<int> reports{0};
	const auto on_stall = [&reports](const Stall<Job, Clock> &) noexcept {
		++reports;
	};

	GIVEN("work that started long ago, under Once") {
		slot.beat({.name = "DEBUG", .size = 2}, Clock::now() - seconds{1});
		WHEN("the monitor runs until it has reported, then is stopped") {
			// The other side wins the race, which stops the monitor.
			ex::sync_wait(exec::when_any(
				monitor(slot,
						watch_context.get_scheduler(),
						milliseconds{1},
						ReportPolicy::Once,
						std::chrono::milliseconds(1),
						on_stall),
				until_reported(timer_context.get_scheduler(), reports, 1) |
					ex::then([](int) {})));
			THEN("it was reported once") { CHECK(reports == 1); }
		}
	}

	GIVEN("no work running") {
		ex::sync_wait(
			exec::when_any(monitor(slot,
								   watch_context.get_scheduler(),
								   milliseconds{1},
								   ReportPolicy::EveryPeriod,
								   std::chrono::milliseconds(1),
								   on_stall),
						   exec::schedule_after(timer_context.get_scheduler(),
												milliseconds{20})));
		THEN("nothing is reported") { CHECK(reports == 0); }
	}
}
