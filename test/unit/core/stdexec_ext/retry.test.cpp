#include "core/stdexec_ext/retry.hpp"

#include "core/chrono/elapsed_timer.hpp"
#include "core/stdexec_ext/watchdog/fail_after.hpp"
#include "core/stdexec_ext/watchdog/time_limited.hpp"

#include <catch2/catch_test_macros.hpp>
#include <exec/timed_scheduler.hpp>
#include <exec/timed_thread_scheduler.hpp>
#include <exec/variant_sender.hpp>
#include <stdexec/execution.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <random>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace redis::stdexec_ext;
using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;
namespace ex = stdexec;

namespace {
/// An attempt that throws until it has been tried \p succeed_on times.
AttemptFunc auto flaky(int &calls, int succeed_on) {
	return [&calls, succeed_on] {
		return ex::just() | ex::then([&calls, succeed_on] {
				   if (++calls < succeed_on) throw std::runtime_error("flaky");
				   return 42;
			   });
	};
}

/// An attempt that asks \p stop for a stop and then fails anyway: work that
/// ignores its stop token, so the stop is seen only after it has failed.
AttemptFunc auto fails_while_stopping(int &calls,
									  stdexec::inplace_stop_source &stop) {
	return [&calls, &stop] {
		return ex::just() | ex::then([&calls, &stop]() -> int {
				   ++calls;
				   stop.request_stop();
				   throw std::runtime_error("failed while stopping");
			   });
	};
}

/// The answer a slow attempt sends: a named type, so that the attempt built
/// in hangs_once() and the one named in its variant are the same type.
struct Answer {
	int operator()() const noexcept { return 42; }
};

/**
 * The hang of hangs_once(): an hour's wait that a stop ends. A function that
 * takes the scheduler as const&, so that every use builds the same type:
 * schedule_after()'s sender depends on how the scheduler is passed, and a
 * capture named in a decltype is not const where the same name in the
 * lambda's body is.
 */
auto hang(const exec::timed_thread_scheduler &scheduler) {
	return exec::schedule_after(scheduler, hours{1}) | ex::then(Answer{});
}

/**
 * An attempt that hangs on its first try (see hang()) and answers 42 at once
 * on every later one, each try failed after \p limit.
 */
AttemptFunc auto hangs_once(int &calls, exec::timed_thread_scheduler scheduler,
							std::chrono::milliseconds limit) {
	return [&calls, scheduler, limit] {
		using Hang    = decltype(hang(scheduler));
		using Quick   = decltype(ex::just(42));
		using Attempt = exec::variant_sender<Hang, Quick>;

		Attempt attempt =
			++calls == 1 ? Attempt(hang(scheduler)) : Attempt(ex::just(42));
		return std::move(attempt) | fail_after(scheduler, limit);
	};
}

/// The error code \p error holds, if it is a std::system_error; none else.
std::error_code code_of(const std::exception_ptr &error) {
	try {
		std::rethrow_exception(error);
	} catch (const std::system_error &e) { return e.code(); } catch (...) {
		return {};
	}
}
} // namespace

SCENARIO("A failed sender is tried again", "[retry]") {
	GIVEN("an attempt that succeeds on its third try") {
		int calls = 0;

		WHEN("the policy allows enough attempts") {
			auto result = ex::sync_wait(
				retry(flaky(calls, 3), retry_policy::immediately(5)));

			THEN("it completes with the successful attempt's value") {
				REQUIRE(result.has_value());
				CHECK(std::get<0>(result.value()) == 42);
				CHECK(calls == 3);
			}
		}

		WHEN("the policy allows only two attempts") {
			THEN("it completes with the last error, after exactly two tries") {
				CHECK_THROWS_AS(
					ex::sync_wait(
						retry(flaky(calls, 3), retry_policy::immediately(2))),
					std::runtime_error);
				CHECK(calls == 2);
			}
		}
	}

	GIVEN("an attempt that succeeds at once") {
		int calls = 0;
		auto result =
			ex::sync_wait(retry(flaky(calls, 1), retry_policy::immediately(3)));

		THEN("it is tried once and the policy is never asked") {
			REQUIRE(result.has_value());
			CHECK(std::get<0>(result.value()) == 42);
			CHECK(calls == 1);
		}
	}

	GIVEN("an attempt with no value") {
		int calls             = 0;
		AttemptFunc auto make = [&calls] {
			return ex::just() | ex::then([&calls] {
					   if (++calls < 2) throw std::runtime_error("flaky");
				   });
		};
		auto result = ex::sync_wait(retry(make, retry_policy::immediately(3)));

		THEN("retry completes with no value either") {
			REQUIRE(result.has_value());
			CHECK(calls == 2);
		}
	}
}

SCENARIO("The policy sees every failure", "[retry]") {
	GIVEN("a policy that records what it is told") {
		int calls = 0;
		std::vector<size_t> failures;
		std::vector<std::string> reasons;
		RetryFunc auto policy = [&](size_t count,
									const std::exception_ptr &error) {
			failures.push_back(count);
			try {
				std::rethrow_exception(error);
			} catch (const std::exception &e) {
				reasons.emplace_back(e.what());
			}
			return ex::just(true);
		};

		WHEN("the attempt fails twice before succeeding") {
			auto result = ex::sync_wait(retry(flaky(calls, 3), policy));

			THEN("it hears of each failure, counted from one, with its error") {
				REQUIRE(result.has_value());
				CHECK(failures == std::vector<size_t>{1, 2});
				CHECK(reasons == std::vector<std::string>{"flaky", "flaky"});
			}
		}
	}

	GIVEN("an attempt that fails with an error code rather than an exception") {
		int calls             = 0;
		AttemptFunc auto make = [&calls] {
			++calls;
			return ex::just_error(
				std::make_error_code(std::errc::connection_refused));
		};

		THEN("the policy and the final error still see an exception") {
			CHECK_THROWS_AS(
				ex::sync_wait(retry(make, retry_policy::immediately(2))),
				std::system_error);
			CHECK(calls == 2);
		}
	}
}

SCENARIO("A retry that cannot overflow the stack", "[retry]") {
	GIVEN("an attempt that fails immediately, many times in a row") {
		const auto error = std::make_exception_ptr(std::runtime_error("down"));
		size_t calls     = 0;
		AttemptFunc auto make = [&] {
			++calls;
			return ex::just_error(error);
		};
		constexpr size_t ATTEMPTS = 100'000;

		THEN("it gives up cleanly after the last one") {
			CHECK_THROWS_AS(
				ex::sync_wait(retry(make, retry_policy::immediately(ATTEMPTS))),
				std::runtime_error);
			CHECK(calls == ATTEMPTS);
		}
	}
}

SCENARIO("A stop is never retried", "[retry]") {
	GIVEN("a policy whose wait is stopped") {
		int calls             = 0;
		RetryFunc auto policy = [](size_t, const std::exception_ptr &) {
			return ex::just_stopped() | ex::then([] { return true; });
		};

		THEN("the retry is stopped, with no further attempt") {
			auto result = ex::sync_wait(retry(flaky(calls, 3), policy));
			CHECK_FALSE(result.has_value());
			CHECK(calls == 1);
		}
	}

	GIVEN("an attempt that is itself stopped") {
		int calls             = 0;
		AttemptFunc auto make = [&calls] {
			++calls;
			return ex::just_stopped() | ex::then([] { return 1; });
		};

		THEN("it is not tried again") {
			auto result =
				ex::sync_wait(retry(make, retry_policy::immediately(5)));
			CHECK_FALSE(result.has_value());
			CHECK(calls == 1);
		}
	}
}

SCENARIO("The backoff delay grows to its cap", "[retry]") {
	using retry_policy::backoff_delay;

	GIVEN("an initial delay of 100 ms and a cap of 1 s") {
		THEN("it doubles after each failure until it reaches the cap") {
			STATIC_CHECK(backoff_delay(milliseconds{100}, seconds{1}, 1) ==
						 milliseconds{100});
			STATIC_CHECK(backoff_delay(milliseconds{100}, seconds{1}, 2) ==
						 milliseconds{200});
			STATIC_CHECK(backoff_delay(milliseconds{100}, seconds{1}, 3) ==
						 milliseconds{400});
			STATIC_CHECK(backoff_delay(milliseconds{100}, seconds{1}, 4) ==
						 milliseconds{800});
			STATIC_CHECK(backoff_delay(milliseconds{100}, seconds{1}, 5) ==
						 seconds{1});
		}

		THEN("it stays at the cap however many failures there were") {
			CHECK(backoff_delay(milliseconds{100}, seconds{1}, 1000) ==
				  seconds{1});
			CHECK(backoff_delay(milliseconds{100}, seconds{1}, SIZE_MAX) ==
				  seconds{1});
		}
	}

	GIVEN("an initial delay above the cap") {
		THEN("the first wait is the cap") {
			STATIC_CHECK(backoff_delay(seconds{5}, seconds{1}, 1) ==
						 seconds{1});
		}
	}

	GIVEN("no initial delay") {
		THEN("there is never a wait") {
			STATIC_CHECK(backoff_delay(milliseconds{0}, seconds{1}, 1) ==
						 milliseconds{0});
			CHECK(backoff_delay(milliseconds{0}, seconds{1}, 1000) ==
				  milliseconds{0});
		}
	}
}

SCENARIO("A retry with backoff waits longer after each failure", "[retry]") {
	exec::timed_thread_context context;
	auto scheduler = context.get_scheduler();

	GIVEN("an attempt that succeeds on its third try") {
		int calls = 0;

		WHEN("it is retried with backoff") {
			const redis::ElapsedTimer timer;
			auto result = ex::sync_wait(
				retry(flaky(calls, 3),
					  retry_policy::exponential_backoff(
						  scheduler, 5, milliseconds{20}, seconds{1})));
			const auto elapsed = timer.elapsed<std::chrono::milliseconds>();

			THEN("it completes with the value, after waiting 20 then 40 ms") {
				REQUIRE(result.has_value());
				CHECK(std::get<0>(result.value()) == 42);
				CHECK(calls == 3);
				CHECK(elapsed >= milliseconds{60});
			}
		}
	}

	GIVEN("an attempt that always fails, and a long initial delay") {
		int calls = 0;

		WHEN("only one attempt is allowed") {
			const redis::ElapsedTimer timer;
			CHECK_THROWS_AS(ex::sync_wait(retry(
								flaky(calls, 1000),
								retry_policy::exponential_backoff(
									scheduler, 1, seconds{10}, seconds{10}))),
							std::runtime_error);
			const auto elapsed = timer.elapsed<std::chrono::milliseconds>();

			THEN("it gives up after that attempt, without waiting") {
				CHECK(calls == 1);
				CHECK(elapsed < seconds{5});
			}
		}
	}

	GIVEN("an attempt that always fails, and a long wait between attempts") {
		int calls = 0;

		WHEN("a time limit stops the retry during its first wait") {
			const redis::ElapsedTimer timer;
			auto result = ex::sync_wait(
				time_limited(retry(flaky(calls, 1000),
								   retry_policy::exponential_backoff(
									   scheduler, 5, seconds{10}, seconds{10})),
							 scheduler,
							 milliseconds{100},
							 [] { return -1; }));
			const auto elapsed = timer.elapsed<std::chrono::milliseconds>();

			THEN("the wait ends at once, with no further attempt") {
				REQUIRE(result.has_value());
				CHECK(std::get<0>(result.value()) == -1);
				CHECK(calls == 1);
				CHECK(elapsed < seconds{5});
			}
		}
	}
}

SCENARIO("A stop during an attempt that ignores it ends the retry", "[retry]") {
	GIVEN("an attempt that is stopped while it runs, and fails anyway") {
		ex::inplace_stop_source stop;
		int calls      = 0;
		const auto env = ex::prop{ex::get_stop_token, stop.get_token()};

		WHEN("the policy would try again at once") {
			auto result = ex::sync_wait(retry(fails_while_stopping(calls, stop),
											  retry_policy::immediately(3)) |
										ex::write_env(env));

			THEN("the retry is stopped, with no further attempt") {
				CHECK_FALSE(result.has_value());
				CHECK(calls == 1);
			}
		}

		WHEN("the policy would wait a long time first") {
			exec::timed_thread_context context;

			const redis::ElapsedTimer timer;
			auto result = ex::sync_wait(
				retry(
					fails_while_stopping(calls, stop),
					retry_policy::exponential_backoff(
						context.get_scheduler(), 3, seconds{10}, seconds{10})) |
				ex::write_env(env));
			const auto elapsed = timer.elapsed<std::chrono::milliseconds>();

			THEN("the wait ends at once, with no further attempt") {
				CHECK_FALSE(result.has_value());
				CHECK(calls == 1);
				CHECK(elapsed < seconds{5});
			}
		}
	}
}

SCENARIO("A retry with jittered backoff waits what the jitter source chooses",
		 "[retry]") {
	exec::timed_thread_context context;

	GIVEN("an attempt that fails twice, and a jitter source that keeps a "
		  "ten-thousandth") {
		int calls = 0;
		std::vector<std::chrono::milliseconds> asked;
		const auto ten_thousandth = [&asked](std::chrono::milliseconds upper) {
			asked.push_back(upper);
			return upper / 10000;
		};

		WHEN("it is retried with a backoff of 40 s, doubling") {
			const redis::ElapsedTimer timer;
			auto result = ex::sync_wait(
				retry(flaky(calls, 3),
					  retry_policy::exponential_backoff(context.get_scheduler(),
														5,
														milliseconds{40000},
														milliseconds{100'000},
														ten_thousandth)));
			const auto elapsed = timer.elapsed<std::chrono::milliseconds>();

			THEN("the jitter is asked about every wait, the first included") {
				REQUIRE(result.has_value());
				CHECK(calls == 3);
				CHECK(asked == std::vector<std::chrono::milliseconds>{
								   seconds{40}, seconds{80}});
			}

			THEN("the retry waits what it chose, not the whole delays") {
				// 4 + 8 ms, where the whole delays are two minutes.
				CHECK(elapsed >= milliseconds{12});
				CHECK(elapsed < seconds{30});
			}
		}
	}
}

SCENARIO("Full jitter draws from zero to the backoff delay", "[retry]") {
	GIVEN("full jitter over a seeded engine") {
		// A fixed seed keeps the draws, and so the test, reproducible.
		// NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp)
		const auto jitter = retry_policy::full_jitter(std::mt19937_64{42});

		WHEN("it draws many waits for a delay of 100 ms") {
			constexpr int DRAWS = 10000;
			int outside         = 0;
			int lowest_tenth    = 0;
			int highest_tenth   = 0;
			for (int i = 0; i < DRAWS; ++i) {
				const std::chrono::milliseconds wait =
					jitter(milliseconds{100});
				if (wait < milliseconds{0} || wait > milliseconds{100})
					++outside;
				if (wait < milliseconds{10}) ++lowest_tenth;
				if (wait > milliseconds{90}) ++highest_tenth;
			}

			THEN("every wait is within the delay, spread across all of it") {
				CHECK(outside == 0);
				CHECK(lowest_tenth > 0);
				CHECK(highest_tenth > 0);
			}
		}

		THEN("no delay draws no wait") {
			CHECK(jitter(milliseconds{0}) == milliseconds{0});
		}
	}
}

SCENARIO("A hung attempt fails after its limit and is retried", "[retry]") {
	exec::timed_thread_context context;
	const auto scheduler = context.get_scheduler();

	GIVEN(
		"an attempt that hangs on its first try, each try limited to 100 ms") {
		int calls = 0;
		std::vector<std::error_code> seen;
		const RetryFunc auto backoff = retry_policy::exponential_backoff(
			scheduler, 3, milliseconds{10}, seconds{1});
		const RetryFunc auto policy =
			[&seen, backoff](size_t failures, const std::exception_ptr &error) {
				seen.push_back(code_of(error));
				return backoff(failures, error);
			};

		WHEN("it is retried under backoff") {
			const redis::ElapsedTimer timer;
			auto result = ex::sync_wait(
				retry(hangs_once(calls, scheduler, milliseconds{100}), policy));

			THEN("the second try answers, after the first timed out") {
				REQUIRE(result.has_value());
				CHECK(std::get<0>(result.value()) == 42);
				CHECK(calls == 2);
				REQUIRE(seen.size() == 1);
				CHECK(seen[0] == std::errc::timed_out);
				CHECK(timer.elapsed() < seconds{5});
			}
		}
	}
}
