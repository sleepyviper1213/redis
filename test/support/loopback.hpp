#pragma once
/**
 * \file
 * Support for the network tests: an io_context that runs while it lives, a
 * client of the server under test over a real loopback connection, and a wait
 * with a deadline. Every wait here has one, so a server that stops answering
 * fails the test instead of hanging the run.
 */

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <stdexec/execution.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace redis::test {

inline constexpr std::string_view PING = "*1\r\n$4\r\nPING\r\n";
inline constexpr std::string_view PONG = "+PONG\r\n";

/**
 * \brief An io_context run by threads of its own for as long as this lives.
 *
 * Destroying it lets the threads return once the context runs out of work,
 * then joins them, so whatever runs on the context must be finished or
 * stopped by then.
 */
class RunningContext {
public:
	explicit RunningContext(unsigned threads = 1);

	RunningContext(const RunningContext &)            = delete;
	RunningContext &operator=(const RunningContext &) = delete;

	~RunningContext(); // threads_ join as they go

	/**
	 * \brief Let the threads return once the context runs out of work, and
	 * wait for them. Everything already posted runs first.
	 *
	 * For objects declared after this one, and so destroyed before it, that
	 * posted work to the context: joining first means none of it still runs
	 * while they are destroyed. Hangs if something never stops; afterwards
	 * nothing runs the context.
	 */
	void join();

	[[nodiscard]]
	boost::asio::io_context &io() noexcept {
		return io_;
	}

	[[nodiscard]]
	boost::asio::any_io_executor executor() noexcept {
		return io_.get_executor();
	}

private:
	boost::asio::io_context io_;
	boost::asio::executor_work_guard<boost::asio::io_context::executor_type>
		work_;
	std::vector<std::jthread> threads_;
};

/// How a client's wait for the server ended.
enum class Heard : std::uint8_t { Data, Closed, Silence };

/**
 * \brief A client of the server under test, on 127.0.0.1.
 *
 * Sends block; every read has a deadline. Its handlers run on the io_context
 * it was made with, which must be running (a RunningContext).
 */
class Client {
public:
	/// Connects to \p port; throws if the connection is refused.
	Client(boost::asio::io_context &io, boost::asio::ip::port_type port);

	void send(std::string_view bytes);

	/// Waits up to \p limit for the server to send something (into \p data)
	/// or hang up.
	Heard listen(std::chrono::milliseconds limit, std::string &data);

	/// Reads until \p total bytes have arrived or \p limit passes; returns
	/// whatever arrived.
	std::string read_exactly(size_t total, std::chrono::milliseconds limit);

	/// Sends a PING; true if the PONG comes back within a generous deadline.
	bool is_ping_answered();

	/// True if the server hangs up within \p limit; whatever it still sends
	/// before that is skipped.
	bool hangs_up_within(std::chrono::milliseconds limit);

	void close();

private:
	boost::asio::ip::tcp::socket socket_;
};

/// Ends the run with a message naming \p what: it did not finish within
/// \p limit. For require_finishes_within().
[[noreturn]] void end_run_unfinished(std::string_view what,
									 std::chrono::milliseconds limit);

/**
 * \brief Waits up to \p limit for \p sender to complete; \p what names it in
 * the message if it does not.
 *
 * A sender still running when the deadline passes belongs to state the test
 * is about to destroy, so it can be neither abandoned nor waited for: the run
 * ends here, with the message, a hang turned into a fast, loud failure.
 *
 * \tparam Sender The type of the awaited sender (a stdexec::sender), which
 *         sends nothing and cannot fail: drained() and the like.
 */
template <stdexec::sender Sender>
void require_finishes_within(Sender sender, std::chrono::milliseconds limit,
							 std::string_view what) {
	std::promise<void> done;
	auto finished = done.get_future();
	const std::jthread waiter([&done, sender = std::move(sender)]() mutable {
		stdexec::sync_wait(std::move(sender));
		done.set_value();
	});
	if (finished.wait_for(limit) == std::future_status::ready) return;
	end_run_unfinished(what, limit);
}

} // namespace redis::test
