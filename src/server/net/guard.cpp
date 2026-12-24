#include "guard.hpp"

#include "core/error/failed.hpp"
#include "server/log_channels.hpp"
#include "server/net/net_limits.hpp"

#include <spdlog/logger.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <string_view>

namespace redis {
namespace {
spdlog::logger &log() { return logging::logger_for(logging::channel::net); }

/// The counter of \p violation among \p counts, one per Violation.
template <typename Counts>
auto &counter_of(Counts &counts, Violation violation) noexcept {
	return *std::next(counts.begin(), static_cast<std::ptrdiff_t>(violation));
}

size_t limit_of(const NetLimits &limits, Violation violation) noexcept {
	switch (violation) {
	case Violation::TooManyClients: return limits.max_clients;
	case Violation::QueryBufferFull: return limits.max_query_buffer;
	case Violation::OutputBufferFull: return limits.max_output_buffer;
	case Violation::IdleTimeout:
		return static_cast<size_t>(limits.idle_timeout.count());
	case Violation::RequestTimeout:
		return static_cast<size_t>(limits.request_timeout.count());
	case Violation::Count_: break;
	}
	return 0;
}
} // namespace

std::string_view format_as(Violation violation) noexcept {
	switch (violation) {
	case Violation::TooManyClients: return "too many clients";
	case Violation::QueryBufferFull: return "query buffer limit exceeded";
	case Violation::OutputBufferFull: return "output buffer limit exceeded";
	case Violation::IdleTimeout: return "idle timeout";
	case Violation::RequestTimeout: return "request timeout";
	case Violation::Count_: break;
	}
	return "unknown";
}

NetGuard::NetGuard(NetLimits limits) noexcept : limits_(limits) {}

std::expected<NetGuard::Ticket, Violation> NetGuard::admit() noexcept {
	// Count first, undo on refusal: two threads racing for the last slot cannot
	// both get it.
	if (clients_.fetch_add(1, std::memory_order_relaxed) >=
		limits_.max_clients) {
		clients_.fetch_sub(1, std::memory_order_relaxed);
		REDIS_FAILED(Violation::TooManyClients);
	}
	admitted_.fetch_add(1, std::memory_order_relaxed);
	return Ticket{this};
}

std::expected<void, Violation>
NetGuard::check_input(size_t pending) const noexcept {
	if (pending > limits_.max_query_buffer)
		REDIS_FAILED(Violation::QueryBufferFull);
	return {};
}

std::expected<void, Violation>
NetGuard::check_output(size_t replies) const noexcept {
	if (replies > limits_.max_output_buffer)
		REDIS_FAILED(Violation::OutputBufferFull);
	return {};
}

const NetLimits &NetGuard::limits() const noexcept { return limits_; }

void NetGuard::record(Violation violation, std::string_view peer,
					  size_t observed) noexcept {
	counter_of(counts_, violation).fetch_add(1, std::memory_order_relaxed);
	log().warn("Closing {}: {} ({} against a limit of {})",
			   peer,
			   violation,
			   observed,
			   limit_of(limits_, violation));
}

uint64_t NetGuard::count(Violation violation) const noexcept {
	return counter_of(counts_, violation).load(std::memory_order_relaxed);
}

uint64_t NetGuard::admitted() const noexcept {
	return admitted_.load(std::memory_order_relaxed);
}

size_t NetGuard::clients() const noexcept {
	return clients_.load(std::memory_order_relaxed);
}

} // namespace redis
