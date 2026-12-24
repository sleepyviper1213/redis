#pragma once
// Linearizability of one register (a key under SET, DEL and GET), checked by
// search.
//
// The history is cut into segments at points where no request is in flight
// (the stress test makes them with a barrier), so each search is small: a
// segment is checked from every value the key could hold when it began, and
// gives every value it could hold when it ended. A segment with no possible
// end value is not linearizable.
//
// Within a segment an order is valid when it keeps
//   - each client's requests in the order it sent them (a connection executes
//     in order, pipelined or not), and
//   - real time: a request that completed before another was sent comes first.
// and every reply in it is what the register would answer at that point. The
// search walks the orders depth first, one client's next request at a time,
// and remembers every (progress, value) it has been in, so no state is
// explored twice.
//
// Times are taken by the client: the send time before sending, the completion
// time after the reply was read. Both err on the side of overlap, so a real
// ordering is never imposed that the server did not see.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lin {

/// A value a SET wrote. Every SET writes a value of its own, so a GET's reply
/// names the SET it read from.
using ValueId = std::uint64_t;
/// The key does not exist.
inline constexpr ValueId ABSENT = 0;

enum class OpKind : std::uint8_t { Set, Del, Get };

/// One request and what the server replied. A SET is assumed to have replied
/// OK (the caller checks that).
struct Op {
	OpKind kind = OpKind::Get;
	/// Set: the value written. Get: the value read (ABSENT for nil).
	ValueId value = ABSENT;
	/// Del: the reply, whether a key was removed.
	bool removed = false;
	/// Nanoseconds on one steady clock.
	std::int64_t sent      = 0;
	std::int64_t completed = 0;
};

/// The requests of one segment, per client, each client's in the order sent.
struct Segment {
	std::vector<std::vector<Op>> clients;
};

/// The most clients, and requests per client, in one segment: the search's
/// progress is packed into one word.
inline constexpr std::size_t MAX_CLIENTS = 12;
inline constexpr std::size_t MAX_OPS     = 15;

/**
 * \brief Every value the key may hold after \p segment, if it held one of
 * \p before when the segment began. Empty: no order explains the replies.
 *
 * The result is sorted. \p segment must stay within MAX_CLIENTS clients of
 * at most MAX_OPS requests each.
 */
std::vector<ValueId> check(const std::vector<ValueId> &before,
						   const Segment &segment);

} // namespace lin
