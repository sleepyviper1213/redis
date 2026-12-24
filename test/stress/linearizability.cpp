#include "linearizability.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lin {

std::vector<ValueId> check(const std::vector<ValueId> &before,
						   const Segment &segment) {
	const auto &clients = segment.clients;
	const std::size_t n = clients.size();

	// A state is packed into one word: four bits of progress per client, then
	// a local index for the value. Every value the key can hold during the
	// segment gets the next free index; a value seen again keeps its first one.
	// state() reads them back.
	std::unordered_map<ValueId, std::uint64_t> local;
	const auto add_local_index = [&local](ValueId v) {
		local.try_emplace(v, local.size());
	};
	add_local_index(ABSENT);
	for (const ValueId v : before) add_local_index(v);
	for (const auto &ops : clients)
		for (const Op &op : ops)
			if (op.kind == OpKind::Set) add_local_index(op.value);

	std::vector<std::size_t> pos(n, 0);
	const auto state = [&](ValueId value) {
		std::uint64_t key = 0;
		for (const std::size_t p : pos) key = (key << 4) | p;
		return (key << 16) | local.at(value);
	};

	std::unordered_set<std::uint64_t> seen;
	std::vector<ValueId> after;

	// Real time: no other client's pending request may have completed before
	// client c's next one was sent. A client's later requests complete after
	// its next one, so the next one is all there is to check.
	const auto enabled = [&](std::size_t c) {
		const Op &op = clients[c][pos[c]];
		for (std::size_t other = 0; other < n; ++other)
			if (other != c && pos[other] < clients[other].size() &&
				clients[other][pos[other]].completed < op.sent)
				return false;
		return true;
	};

	// A request that leaves the value as it is and whose reply matches it: a
	// GET of the current value, or a DEL that removed nothing from an absent
	// key.
	const auto reads = [](const Op &op, ValueId value) {
		return (op.kind == OpKind::Get && op.value == value) ||
			   (op.kind == OpKind::Del && !op.removed && value == ABSENT);
	};

	// Depth first over the orders; returns nothing, fills `after`. The depth is
	// at most the segment's request count, a few dozen.
	// NOLINTNEXTLINE(misc-no-recursion): depth bounded by the segment's requests
	const auto search = [&](auto &self, ValueId value) -> void {
		if (!seen.insert(state(value)).second) return;

		// An enabled read that matches goes first, with no other branch: if
		// any order completes from here, the same order with that read moved
		// to the front does too. The read changes nothing; every request it
		// overtakes was pending, and none of those completed before it was
		// sent (it is enabled); and overtaking only removes constraints from
		// the requests it passes. This is what keeps the search small: reads
		// never branch.
		for (std::size_t c = 0; c < n; ++c)
			if (pos[c] < clients[c].size() &&
				reads(clients[c][pos[c]], value) && enabled(c)) {
				++pos[c];
				self(self, value);
				--pos[c];
				return;
			}

		bool finished = true;
		for (std::size_t c = 0; c < n; ++c) {
			if (pos[c] == clients[c].size()) continue;
			finished     = false;
			const Op &op = clients[c][pos[c]];
			if (!enabled(c)) continue;

			ValueId next = value;
			switch (op.kind) {
			case OpKind::Set: next = op.value; break;
			case OpKind::Del:
				if (op.removed != (value != ABSENT)) continue;
				next = ABSENT;
				break;
			case OpKind::Get:
				if (op.value != value) continue;
				break;
			}
			++pos[c];
			self(self, next);
			--pos[c];
		}
		if (finished) after.push_back(value);
	};

	for (const ValueId v : before) search(search, v);
	std::ranges::sort(after);
	const auto [first_duplicate, end] = std::ranges::unique(after);
	after.erase(first_duplicate, end);
	return after;
}

} // namespace lin
