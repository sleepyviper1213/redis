#include "wait.hpp"

#include "core/chrono/deadline_timer.hpp"

#include <thread>

namespace redis::test {

void wait_until_expired(DeadlineTimer deadline) {
	// A loop, because the wall clock can be set back during the sleep.
	while (!deadline.has_expired())
		std::this_thread::sleep_for(deadline.remaining());
}

} // namespace redis::test
