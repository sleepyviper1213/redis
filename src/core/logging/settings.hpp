#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// Configuration vocabulary - data only, no behaviour.
//
// Deliberately free of <spdlog/spdlog.h>: a translation unit that merely
// *describes* how the process should log (main, a test fixture) has no reason
// to compile the whole logging library to do it. Only code that actually emits
// messages needs that, and it gets it from core/logging.hpp.
namespace redis::logging {

/// @brief How the process should log.
struct settings {
	/// The default for async_queue.
	static constexpr std::size_t DEFAULT_ASYNC_QUEUE = 8192;

	/// spdlog level name: trace | debug | info | warn | error | critical | off.
	/// An unrecognised name falls back to info with a warning rather than
	/// silently disabling logging.
	std::string level = "info";

	/// Logs always go to stderr; when this is non-empty they also go here.
	/// Empty disables the file sink.
	std::filesystem::path log_file = "redis_server.log";

	/// The name of the default logger.
	std::string logger_name = "redis";

	/// Named sub-loggers, one clone of the default logger each, reached by
	/// position with logger_at(). The program says what they are for.
	/// @see channels.hpp
	std::vector<std::string> channels;

	/**
	 * @brief Emit one JSON object per line instead of the human-readable
	 *        pattern, for a log a machine ingests rather than a terminal
	 *        someone reads.
	 *
	 * Only chooses which @c spdlog::formatter the logger installs at @c init,
	 * so it is a one-time setup decision, not a per-call branch. Every field
	 * is escaped, including the message, so a payload containing a quote or a
	 * newline (a client's key, say) cannot break its line into two.
	 */
	bool is_structured = false;

	/**
	 * @brief Ring buffer of recent messages held back for @c dump_backtrace.
	 *        0 disables it.
	 *
	 * With this on, messages @em below the active level are still formatted
	 * and stored, so a later @c dump_backtrace can print the run-up to a
	 * failure at a detail the log itself never carried. That is also the cost:
	 * every sub-level call stops being nearly free and does real work. Useful
	 * on a cold path where the last N steps before an error matter.
	 */
	std::size_t backtrace = 0;

	/**
	 * @brief Hand each line to a background thread instead of formatting the
	 *        pattern and writing the sinks on the thread that logged it.
	 *
	 * The server runs every client on one event-loop thread, so a synchronous
	 * sink write is latency every connected client waits for. Asynchronously,
	 * that thread pays a formatted-buffer move and one enqueue.
	 *
	 * @note What this does @em not move is the message payload. spdlog formats
	 *       the caller's arguments before the queue - it has to, since they are
	 *       references that would dangle - so keeping the payload cheap is
	 *       still the caller's job.
	 *
	 * @warning A crash loses whatever is still queued. @c shutdown drains it,
	 * so an orderly exit loses nothing. Set this false to get synchronous
	 * behaviour back while debugging something that kills the process.
	 */
	bool is_async = true;

	/**
	 * @brief Lines the async queue holds before the overflow policy applies.
	 *
	 * When it fills, the oldest queued line is dropped rather than blocking
	 * the event loop: the queue fills when the server is busiest, and blocking
	 * there would stall every client on a diagnostic.
	 */
	std::size_t async_queue = DEFAULT_ASYNC_QUEUE;
};

} // namespace redis::logging
