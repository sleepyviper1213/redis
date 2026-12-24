#include "accept_loop.hpp"

#include "core/stdexec_ext/retry.hpp"
#include "core/stdexec_ext/task.hpp"
#include "server/net/net_error.hpp"

#include <stdexec/execution.hpp>

#include <cstddef>
#include <exception>

namespace redis::detail {

namespace {

/// Logs what a failed accept said, whatever was thrown: a failure to log must
/// not end the loop.
void log_accept_failure(const std::exception_ptr &error) {
	log_error(connection_error(ConnectionKind::AcceptFailed, error));
}

} // namespace

// A coroutine for the loop only: it runs once per accept or failure, not per
// request, so its frame is not on the request path. Sessions stay sender
// chains. The source is the listener, which awaits the loop and so outlives
// it. stdexec::task's promise has static members, which the coroutine's own
// machinery reaches through the promise object.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters,readability-static-accessed-through-instance): see above
stdexec_ext::InlineTask<void> accept_loop(AcceptSource &source) {
	stdexec_ext::AttemptFunc auto accept_one = [&source] {
		return source.attempt();
	};

	// The only place the loop asks whether the acceptor is open, once per
	// failure. Closing it (stop()) fails the accept that is pending, so every
	// way the loop ends comes through here:
	//   * closed: give up without a word, which is not a failure to report;
	//   * open: a transient failure (e.g. EMFILE when out of descriptors) must
	//     not kill the loop, and the failed socket is unusable: log, wait, try
	//     again, each wait longer than the last up to the cap (DX-89). The wait
	//     itself says whether the acceptor is still open when it is over.
	// Not retry_policy::exponential_backoff(): this policy also logs, and gives
	// up on the acceptor closing rather than on a count.
	stdexec_ext::RetryFunc auto after_failure =
		[&source](size_t failures, const std::exception_ptr &error) {
			if (!source.is_open()) return AcceptPause(stdexec::just(false));
			log_accept_failure(error);
			return source.pause(stdexec_ext::retry_policy::backoff_delay(
				ACCEPT_BACKOFF_INITIAL, ACCEPT_BACKOFF_CAP, failures));
		};

	// retry() completes after one client is accepted, and starts again; it
	// gives up only through after_failure, that is, once the acceptor is
	// closed. Every other error is retried, so nothing else reaches the catch.
	try {
		// NOLINTNEXTLINE(readability-static-accessed-through-instance): the promise's statics, reached by co_await
		for (;;) co_await stdexec_ext::retry(accept_one, after_failure);
	} catch (...) { co_return; }
}

} // namespace redis::detail
