#pragma once
/**
 * \file
 * Waiting in a test: for an event, never for a guessed time (DX-117).
 */
#include "core/chrono/deadline_timer.hpp"

#include <chrono>
#include <thread>

namespace redis::test {

/// Poll \p done every 20 ms until it is true or \p timeout passes; false if it
/// never was. For what another thread, process or the server changes.
/// \tparam Done The type of the condition, called without arguments.
template <typename Done>
bool wait_for(Done done,
			  std::chrono::milliseconds timeout = std::chrono::seconds{10}) {
	const auto end = std::chrono::steady_clock::now() + timeout;
	while (std::chrono::steady_clock::now() < end) {
		if (done()) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds{20});
	}
	return done();
}

/// Returns once \p deadline has passed, and no sooner. A slow machine only
/// returns later, so this alone cannot make a test fail.
void wait_until_expired(DeadlineTimer deadline);

} // namespace redis::test
