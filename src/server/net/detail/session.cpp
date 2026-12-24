#include "session.hpp"

#include "admission.hpp"
#include "asio_context.hpp"
#include "core/error/verify.hpp"
#include "core/stdexec_ext/supervise.hpp"
#include "core/stdexec_ext/task.hpp"
#include "core/stdexec_ext/watchdog/time_limited.hpp"
#include "core/utils/scope_guard.hpp"
#include "server/log_channels.hpp"
#include "server/net/net_error.hpp"
#include "server/services.hpp"
#include "timer_scheduler.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <exec/asio/use_sender.hpp>
#include <exec/variant_sender.hpp>
#include <fmt/format.h>
#include <spdlog/logger.h>
#include <stdexec/execution.hpp>

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using boost::asio::ip::tcp;

namespace redis::detail {
namespace {
spdlog::logger &log() { return logging::logger_for(logging::channel::net); }

// Process-wide trace counters, shared by every session on every strand:
// mutable by nature, and atomic, so safe to share.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
/// Numbers the sessions, never reusing one (DX-113).
std::atomic<std::uint64_t> sessions_created{0};
/// Sessions created and not yet destroyed (moved-from ones excluded).
std::atomic<std::size_t> sessions_live{0};

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

/// "s<N> address:port": who a session's lines are about.
std::string session_label(const tcp::socket &socket) {
	return fmt::format("s{} {}", ++sessions_created, peer_name(socket));
}

/**
 * \p sender if \p condition holds, otherwise a sender that completes at once
 * with nothing. let_value needs one sender type from all its branches, so the
 * two are made one. The unused sender is only built, never started.
 *
 * \tparam Sender The type of the sender to run conditionally (a
 *         stdexec::sender). It sends nothing, so that both alternatives
 *         complete the same way.
 * \return A sender; its type is deduced, a variant_sender of \p Sender and
 *         just().
 */
template <stdexec::sender Sender>
stdexec::sender auto run_if(bool condition, Sender sender) {
	using Skip   = decltype(stdexec::just());
	using Result = exec::variant_sender<Sender, Skip>;
	if (condition) return Result(std::move(sender));
	return Result(stdexec::just());
}

/**
 * \p work within \p limit, timed on \p timer: stdexec_ext::time_limited(),
 * whose contract this is, or \p work itself when there is no limit (\p limit is
 * zero, which is how the guard says "off"). Both the idle limit (the read)
 * and the request limit (executing and writing) are this race.
 *
 * The aliases exist because the two cases are different sender types and
 * variant_sender needs both named.
 *
 * \tparam Work The type of the sender raced against the clock, completing
 *         with one value.
 * \tparam OnExpiry What runs when the time runs out, returning a value of the
 *         type \p Work sends; see time_limited() for when it runs.
 * \return A sender; its type is deduced, a variant_sender of \p Work and the
 *         time limit.
 */
template <stdexec::sender Work, std::invocable OnExpiry>
stdexec::sender auto with_time_limit(Work work, TimerScheduler timer,
									 std::chrono::seconds limit,
									 OnExpiry on_expiry) {
	using Limited = decltype(stdexec_ext::time_limited(
		std::move(work), timer, limit, std::move(on_expiry)));
	using Result  = exec::variant_sender<Work, Limited>;
	if (limit == std::chrono::seconds::zero()) return Result(std::move(work));
	return Result(stdexec_ext::time_limited(
		std::move(work), timer, limit, std::move(on_expiry)));
}
} // namespace

SessionTrace::SessionTrace(std::string label) : label_(std::move(label)) {
	const size_t live = ++sessions_live;
	log().trace("{} created at {}, {} live", label_, fmt::ptr(this), live);
}

SessionTrace::SessionTrace(SessionTrace &&other) noexcept
	: label_(std::move(other.label_)),
	  is_live_(std::exchange(other.is_live_, false)) {
	log().trace(
		"{} moved from {} to {}", label_, fmt::ptr(&other), fmt::ptr(this));
}

SessionTrace::~SessionTrace() {
	if (!is_live_) return;
	const size_t live = --sessions_live;
	log().trace("{} destroyed at {}, {} live", label_, fmt::ptr(this), live);
}

size_t SessionTrace::live() noexcept { return sessions_live.load(); }

Session::Session(tcp::socket socket, std::shared_ptr<Services> services,
				 NetGuard::Ticket ticket)
	: trace_(session_label(socket)),
	  socket_(std::move(socket)),
	  strand_(std::make_unique<AsioContext>(socket_.get_executor())),
	  idle_timer_(socket_.get_executor()),
	  request_timer_(socket_.get_executor()),
	  services_(std::move(services)),
	  ticket_(std::move(ticket)),
	  conversation_(
		  Conversation::Parts{.guard       = services_->guard,
							  .handler     = services_->handler,
							  .ctx         = services_->ctx,
							  .is_threaded = services_->keyspace.is_threaded()},
		  trace_.label()) {
	// Needed for the immediate write_some in write(), and for read_some where
	// read_available() is used; async operations are unaffected.
	boost::system::error_code ignored;
	socket_.non_blocking(true, ignored);
	log().debug("Accepted from {}", conversation_.peer());
}

void Session::fail_io(ConnectionKind kind, const std::exception_ptr &error) {
	conversation_.end_keeping_replies();
	const ConnectionError failure = connection_error(kind, error);
	switch (report_for(failure, socket_.is_open())) {
	case IoFailureReport::ClientLeft:
		log().debug("{} disconnected normally", conversation_.peer());
		break;
	// The server closed the socket itself (the request limit ran out, or it
	// is shutting down), and what was pending on it failed with it: already
	// accounted for, not news.
	case IoFailureReport::AfterServerClose:
		log().debug("{} from {} after the server closed the socket",
					failure,
					conversation_.peer());
		break;
	case IoFailureReport::Failure: log_error(failure); break;
	}
}

boost::asio::const_buffer Session::replies_buffer() const noexcept {
	const std::string_view replies = conversation_.unsent_replies();
	return {replies.data(), replies.size()};
}

#ifndef BOOST_ASIO_HAS_EPOLL
Session::Outcome Session::read_available() {
	boost::system::error_code ec;
	const std::span<char> room = conversation_.read_buffer();
	const size_t n =
		socket_.read_some(boost::asio::buffer(room.data(), room.size()), ec);
	if (ec == boost::asio::error::would_block ||
		ec == boost::asio::error::try_again)
		return Outcome{.bytes = 0, .is_idle = false};
	if (ec) throw boost::system::system_error(ec);
	return Outcome{.bytes = n, .is_idle = false};
}
#endif

void Session::give_up_waiting_for_response(std::chrono::seconds limit) {
	conversation_.count_request_timeout(limit);
	log().debug("Request from {} not answered within {}s: closing",
				conversation_.peer(),
				limit.count());
	boost::system::error_code ignored;
	socket_.close(ignored);
}

stdexec::sender auto Session::receive() {
#ifdef BOOST_ASIO_HAS_EPOLL
	// One operation, read in place. By default Asio would first try a
	// speculative recv that, on a request/response connection, almost always
	// finds nothing yet: a wasted syscall per request (v1 measured it at about
	// a quarter of the server's time at one client). io_config() sets
	// reactor.reset_edge_on_partial_read, which makes a read that filled less
	// than its buffer count as having drained the socket, and then Asio does
	// not speculate: the operation starts with no syscall at all. Waiting with
	// async_wait and reading afterwards avoids the recv too, but costs an
	// epoll_ctl per request (3 to 6 % of the server's CPU in the Profile run;
	// see docs/features/connection/io_uring_experiment.md).
	const std::span<char> room = conversation_.read_buffer();
	return socket_.async_read_some(
			   boost::asio::buffer(room.data(), room.size()),
			   exec::asio::use_sender) |
		   stdexec::then(
			   [](size_t n) { return Outcome{.bytes = n, .is_idle = false}; });
#else
	// Wait for readability, then read in place. async_read_some would first
	// try a speculative recv that, on a request/response connection, almost
	// always finds nothing yet: a wasted syscall per request. On Linux v1
	// measured it at about a quarter of the server's time at one client. On
	// macOS (kqueue) an A/B of the two reads, MacBook Air M1, BEN-001 section
	// 3.5, put it at about 1.8 microseconds per request: 5 % of the throughput
	// at one client and 29 % with 50 clients, so this wait stays.
	return socket_.async_wait(boost::asio::socket_base::wait_read,
							  exec::asio::use_sender) |
		   stdexec::then([this] { return read_available(); });
#endif
}

stdexec::sender auto Session::read() {
	stdexec::sender auto bytes =
		receive() | stdexec::let_error([this](const std::exception_ptr &error) {
			fail_io(ConnectionKind::ReadFailed, error);
			return stdexec::just(
				Outcome{.bytes = std::nullopt, .is_idle = false});
		});

	const auto idle = services_->guard.limits().idle_timeout;
	// Acting on the result after the race, not inside its branches, keeps what
	// each branch does to just reporting.
	return with_time_limit(
			   std::move(bytes),
			   TimerScheduler(*strand_, idle_timer_),
			   idle,
			   [] { return Outcome{.bytes = std::nullopt, .is_idle = true}; }) |
		   stdexec::then([this, idle](Outcome result) {
			   if (result.is_idle) {
				   log().trace(
					   "{} idle for {}s", conversation_.peer(), idle.count());
				   conversation_.count_idle_timeout_and_end(idle);
			   } else if (result.bytes) {
				   log().trace(
					   "{} read {} bytes", conversation_.peer(), *result.bytes);
			   } else {
				   log().trace("{} read ended the session",
							   conversation_.peer());
			   }
			   return result.bytes;
		   });
}

stdexec::sender auto Session::execute() {
	// On the executor's thread and back on this strand afterwards, or right
	// here if there is no such thread.
	// The thread id on each line shows the hop (DX-112).
	return services_->keyspace.run_on(
			   [this] {
				   log().trace("{} batch running at {}",
							   conversation_.peer(),
							   fmt::ptr(this));
				   conversation_.execute_ingested_requests();
				   log().trace("{} batch ran, {} reply bytes",
							   conversation_.peer(),
							   conversation_.unsent_replies().size());
			   },
			   strand_->get_scheduler()) |
		   stdexec::then([this] {
			   log().trace("{} back on its strand", conversation_.peer());
		   }) |
		   stdexec::let_error([this](const std::exception_ptr &error) {
			   fail_io(ConnectionKind::ExecuteFailed, error);
			   // Whatever replies the batch got to are incomplete: drop them
			   // with the client rather than send half an answer.
			   conversation_.drop_replies_and_end();
			   return stdexec::just();
		   });
}

void Session::send_at_once() {
	boost::system::error_code ec;
	sent_ = socket_.write_some(replies_buffer(), ec);
	REDIS_VERIFY(sent_ <= conversation_.unsent_replies().size(),
				 "the socket took more than it was given");
	// The socket is full for the moment: send it all asynchronously.
	if (ec == boost::asio::error::would_block ||
		ec == boost::asio::error::try_again) {
		sent_ = 0;
		log().trace("{} socket full, {} bytes to send asynchronously",
					conversation_.peer(),
					conversation_.unsent_replies().size());
		return;
	}
	if (ec) throw boost::system::system_error(ec);
	log().trace("{} sent {} of {} bytes at once",
				conversation_.peer(),
				sent_,
				conversation_.unsent_replies().size());
}

stdexec::sender auto Session::write() {
	// Send what the socket takes at once: most replies fit, and then there is
	// no asynchronous write to start and no completion to wait for. Only the
	// rest, if any, goes through async_write.
	return stdexec::just() | stdexec::then([this] { send_at_once(); }) |
		   stdexec::let_value([this] {
			   return run_if(sent_ < conversation_.unsent_replies().size(),
							 boost::asio::async_write(socket_,
													  replies_buffer() + sent_,
													  exec::asio::use_sender) |
								 stdexec::then([](size_t) {}));
		   }) |
		   stdexec::then([this] {
			   log().trace("{} replies sent, {} bytes",
						   conversation_.peer(),
						   conversation_.unsent_replies().size());
			   conversation_.discard_sent_replies();
		   }) |
		   stdexec::let_error([this](const std::exception_ptr &error) {
			   fail_io(ConnectionKind::WriteFailed, error);
			   return stdexec::just();
		   });
}

stdexec::sender auto Session::respond() {
	stdexec::sender auto answering =
		execute() | stdexec::let_value([this] {
			// A client whose request is still incomplete gets no reply.
			return run_if(!conversation_.unsent_replies().empty(), write());
		}) |
		stdexec::then([] { return false; }); // the limit did not run out

	const auto limit   = services_->guard.limits().request_timeout;
	const auto give_up = [this, limit] {
		give_up_waiting_for_response(limit);
		return true;
	};
	return with_time_limit(std::move(answering),
						   TimerScheduler(*strand_, request_timer_),
						   limit,
						   give_up) |
		   stdexec::then([this](bool is_timed_out) {
			   if (!is_timed_out) return;
			   log().trace("{} replies dropped: the request limit ran out",
						   conversation_.peer());
			   conversation_.drop_replies_and_end();
		   });
}

stdexec::sender auto Session::round_chain() {
	using stdexec::just;

	// `this` every round: a lambda's captured `this` that is not the address
	// run() started at is a session that moved under its own chain (DX-114).
	++rounds_;
	log().trace("{} round {} at {}: waiting to read",
				conversation_.peer(),
				rounds_,
				fmt::ptr(this));
	return read() | stdexec::let_value([this](std::optional<size_t> bytes) {
			   const bool has_requests =
				   bytes && conversation_.ingest_read_bytes(*bytes);
			   if (bytes)
				   log().trace("{} ingested {} bytes: {}",
							   conversation_.peer(),
							   *bytes,
							   has_requests ? "requests to execute"
											: "nothing to execute yet");
			   return run_if(has_requests, respond());
		   }) |
		   stdexec::let_error([this](const std::exception_ptr &error) {
			   fail_io(ConnectionKind::ConnectionFailed, error);
			   return just();
		   }) |
		   stdexec::then([this] { return conversation_.is_over(); });
}

void Session::trace_ended(bool is_finished) const noexcept {
	try {
		log().trace("{} {} after {} rounds, {} commands",
					conversation_.peer(),
					is_finished ? "over" : "stopped",
					rounds_,
					conversation_.commands_seen());
	} catch (...) {} // NOLINT(bugprone-empty-catch): from a destructor
}

// NOLINTBEGIN(readability-static-accessed-through-instance): false positive;
// clang-tidy reads the coroutine's co_await machinery as static member access.
// A coroutine for the loop only, as accept_loop() is: its frame is allocated
// once per session, and each round's operation state lives in it, so a round
// costs no allocation. It also ends the deduced sender types here: what is
// built on run() sees one InlineTask, not the tree of senders inside a round.
stdexec_ext::InlineTask<void> Session::run() {
	const stdexec::inplace_stop_token stop =
		co_await stdexec::read_env(stdexec::get_stop_token);
	// Here, where the session no longer moves.
	log().trace("{} run at {}, stop {}",
				conversation_.peer(),
				fmt::ptr(this),
				stop.stop_possible() ? "armed" : "not possible");
	close_on_stop_.arm(socket_, stop, conversation_.peer());
	// A stop does not reach the end of the loop: the coroutine completes as
	// stopped and its frame unwinds. The guard traces the end either way.
	bool is_finished     = false;
	const auto trace_end = [this, &is_finished]() noexcept {
		trace_ended(is_finished);
	};
	const ScopeGuard ended{trace_end};
	while (!co_await round_chain()) {}
	is_finished = true;
}

// NOLINTEND(readability-static-accessed-through-instance)

SessionSender Session::serve(tcp::socket socket,
							 std::shared_ptr<Services> services) {
	auto ticket = services->guard.admit();
	if (!ticket) {
		reject_over_capacity(socket, services->guard);
		return stdexec::just();
	}
	stdexec::sender auto serving =
		stdexec::just(Session(
			std::move(socket), std::move(services), std::move(*ticket))) |
		stdexec::let_value([](Session &session) { return session.run(); });
	// One client's failure is that client's alone. The chain's only failures
	// are the ones round() did not already turn into "the session is over":
	// log them and finish normally.
	return stdexec_ext::supervised<stdexec_ext::FailPolicy::Isolate>(
		std::move(serving), [](const std::exception_ptr &e) noexcept {
			log_error(connection_error(ConnectionKind::SessionFailed, e));
		});
}

} // namespace redis::detail
