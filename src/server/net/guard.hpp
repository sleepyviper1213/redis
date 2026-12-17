#pragma once

#include "net_limits.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

namespace redis {

/// Why a connection was refused or closed by the network guard.
enum class Violation : uint8_t {
	TooManyClients,
	QueryBufferFull,
	OutputBufferFull,
	IdleTimeout,
	RequestTimeout,
	Count_, ///< Number of kinds; not a violation.
};

[[nodiscard("dropping the violation name wastes the call")]]
std::string_view format_as(Violation violation) noexcept;

/**
 * \brief The admission-control layer between the network and the session logic.
 *
 * Sessions ask it, and only it, whether a connection may exist and whether its
 * buffers are within bounds. Every refusal is a Violation, reported through
 * the one place that logs and counts it (record()). The checks are pure and
 * return before any command runs, so a rejected batch never leaves partial
 * effects behind.
 *
 * One per server, shared by all sessions and I/O threads.
 */
class NetGuard {
public:
	/// Proof of admission: only admit() makes one. Movable, and gives the
	/// client slot back when the last holder lets go (a moved-from ticket
	/// holds nothing).
	class [[nodiscard("a dropped ticket gives the client slot back at once")]]
	Ticket {
	private:
		friend class NetGuard;

		struct SlotReleaser {
			void operator()(NetGuard *owner) const noexcept {
				owner->clients_.fetch_sub(1, std::memory_order_relaxed);
			}
		};

		explicit Ticket(NetGuard *owner) noexcept : owner_(owner) {}

		std::unique_ptr<NetGuard, SlotReleaser> owner_;
	};

	explicit NetGuard(NetLimits limits = {}) noexcept;

	NetGuard(const NetGuard &)            = delete;
	NetGuard &operator=(const NetGuard &) = delete;

	/// A slot for one more client, or TooManyClients.
	[[nodiscard("dropping the ticket gives the client slot back at once")]]
	std::expected<Ticket, Violation> admit() noexcept;

	/// Whether \p pending buffered, unparsed bytes are within the limit.
	[[nodiscard("the error is the only sign the query buffer is too big")]]
	std::expected<void, Violation> check_input(size_t pending) const noexcept;

	/// Whether \p replies bytes of unsent replies are within the limit.
	[[nodiscard("the error is the only sign replies are over the limit")]]
	std::expected<void, Violation> check_output(size_t replies) const noexcept;

	[[nodiscard("dropping the configured limits wastes the call")]]
	const NetLimits &limits() const noexcept;

	/// Log and count a violation by the client \p peer. \p observed is the
	/// measured value that exceeded the limit (0 when there is none).
	void record(Violation violation, std::string_view peer,
				size_t observed) noexcept;

	/// How many times \p violation has been recorded.
	[[nodiscard("dropping the violation count wastes the call")]]
	uint64_t count(Violation violation) const noexcept;

	/// Connections admitted since the server started.
	[[nodiscard("dropping the count of connections admitted wastes the call")]]
	uint64_t admitted() const noexcept;

	/// Clients currently admitted.
	[[nodiscard("dropping the client count wastes the call")]]
	size_t clients() const noexcept;

private:
	NetLimits limits_;
	std::atomic<size_t> clients_{0};
	std::atomic<uint64_t> admitted_{0};
	std::array<std::atomic<uint64_t>, static_cast<size_t>(Violation::Count_)>
		counts_{};
};

} // namespace redis
