#include "core/stdexec_ext/every.hpp"

#include "support/wait.hpp"

#include <catch2/catch_test_macros.hpp>
#include <exec/timed_scheduler.hpp>
#include <exec/timed_thread_scheduler.hpp>
#include <exec/when_any.hpp>
#include <stdexec/execution.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using namespace redis::stdexec_ext;
using std::chrono::hours;
using std::chrono::milliseconds;
namespace ex = stdexec;

SCENARIO("every() calls its step each period until it is stopped", "[every]") {
	exec::timed_thread_context context;
	const auto scheduler = context.get_scheduler();
	std::atomic<int> steps{0};
	const auto step = [&steps]() noexcept { ++steps; };

	GIVEN("a loop raced against the wait for its third step") {
		// The wait wins the race, which stops the loop: the only way it ends.
		// On a thread of its own, as it blocks.
		exec::timed_thread_context waiting;
		const auto third_step =
			ex::schedule(waiting.get_scheduler()) | ex::then([&steps] {
				(void)redis::test::wait_for([&steps] { return steps >= 3; });
			});
		ex::sync_wait(exec::when_any(every(scheduler, milliseconds{1}, step),
									 third_step));
		THEN("the step ran each period, and runs no more") {
			const int seen = steps;
			CHECK(seen >= 3);
			std::this_thread::sleep_for(milliseconds{10});
			CHECK(steps == seen);
		}
	}

	GIVEN("a loop whose first period is longer than the race") {
		ex::sync_wait(
			exec::when_any(every(scheduler, hours{1}, step),
						   exec::schedule_after(scheduler, milliseconds{1})));
		THEN("the step never ran: the first call waits a period") {
			CHECK(steps == 0);
		}
	}
}
