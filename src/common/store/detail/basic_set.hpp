#pragma once

#include "core/utils/function_ref.hpp"
#include "core/utils/transparent_hash.hpp"

#include <absl/container/flat_hash_set.h>
#include <absl/hash/hash.h>
#include <ankerl/unordered_dense.h>

#include <cstddef>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>

namespace redis::detail {

/// Hashes anything that views as a string, so a set or map can be probed with a
/// string_view without building a String (transparent lookup).
struct AbslStringHash {
	using is_transparent = void;
	/// Abseil's hash mixes every bit, so unordered_dense need not mix again.
	using is_avalanching = void;

	[[nodiscard("dropping the hash of the text wastes the call")]]
	size_t operator()(std::string_view text) const noexcept {
		return absl::Hash<std::string_view>{}(text);
	}
};

/// Which table a set holds, chosen at configure time (REDIS_SET_TABLE).
enum class SetTable {
	Node,      ///< std::unordered_set: one node per member; SPOP is O(1)
	Flat,      ///< absl::flat_hash_set: no node per member; SPOP walks, O(size)
	Convert,   ///< flat until the first SPOP, then node-based for good
	Dense,     ///< members in a vector, indexed by a table: SPOP is O(1)
	Segmented, ///< Dense with the members in fixed-size segments, not one
			   ///< vector
};

/**
 * \brief The members of a set, on one of two tables.
 *
 * A flat table has no way to ask for a random occupied slot, so SPOP on it
 * walks from begin(): O(size). A node-based table picks a random bucket in
 * O(1), but costs a node per member and a cache miss more per lookup. Which
 * table a set starts on, and whether it ever changes, is \p Table; see
 * docs/features/data_types/adr/0015-set-table-converts-on-first-spop.md.
 *
 * The wrapper has the few operations the commands, the snapshot and the
 * append-only file need. Every operation on the members goes through one
 * variant dispatch, which is cheap to predict.
 *
 * The table's allocator is the string's, rebound to \p String, so a set's slots
 * and its members' characters always come from the same resource.
 *
 * \tparam String the member type (a basic_string with the keyspace's
 * allocator).
 * \tparam Table see SetTable.
 */
template <typename String, SetTable Table>
class BasicSet {
public:
	using allocator_type = typename std::allocator_traits<
		typename String::allocator_type>::template rebind_alloc<String>;
	using Flat  = absl::flat_hash_set<String, AbslStringHash, std::equal_to<>,
									  allocator_type>;
	using Nodes = std::unordered_set<String, TransparentStringHash,
									 std::equal_to<>, allocator_type>;
	/// One vector doubles, leaving up to half of it unused (counted as
	/// allocated); segments waste under one segment and never copy the whole
	/// vector.
	using Dense = std::conditional_t<
		Table == SetTable::Segmented,
		ankerl::unordered_dense::segmented_set<String, AbslStringHash,
											   std::equal_to<>, allocator_type>,
		ankerl::unordered_dense::set<String, AbslStringHash, std::equal_to<>,
									 allocator_type>>;

	BasicSet() : BasicSet(allocator_type()) {}

	explicit BasicSet(const allocator_type &alloc)
		: table_(empty_table(alloc)) {}

	BasicSet(const BasicSet &other, const allocator_type &alloc)
		: table_(copy_table(other.table_, alloc)) {}

	BasicSet(BasicSet &&other, const allocator_type &alloc)
		: table_(move_table(std::move(other.table_), alloc)) {}

	BasicSet(const BasicSet &)                = default;
	BasicSet(BasicSet &&) noexcept            = default;
	BasicSet &operator=(const BasicSet &)     = default;
	BasicSet &operator=(BasicSet &&) noexcept = default;
	~BasicSet()                               = default;

	/// Adds \p member; false if it was already in the set.
	bool add(std::string_view member) {
		// Built here, not by emplace(): emplace would give the string a
		// default-constructed allocator instead of the set's.
		return add(
			String(member, typename String::allocator_type(get_allocator())));
	}

	/// Adds \p member, moving it in; false if it was already in the set.
	bool add(String &&member) {
		return std::visit(
			[&](auto &table) { return table.insert(std::move(member)).second; },
			table_);
	}

	[[nodiscard("dropping the set allocator wastes the call")]]
	allocator_type get_allocator() const {
		return std::visit(
			[](const auto &table) -> allocator_type {
				return table.get_allocator();
			},
			table_);
	}

	[[nodiscard("ignoring whether the set holds the member wastes the call")]]
	bool contains(std::string_view member) const {
		return std::visit(
			[&](const auto &table) { return table.contains(member); },
			table_);
	}

	/// Removes \p member; the number removed, 0 or 1.
	size_t erase(std::string_view member) {
		return std::visit(
			[&](auto &table) -> size_t {
				const auto found = table.find(member);
				if (found == table.end()) return 0;
				table.erase(found);
				return 1;
			},
			table_);
	}

	[[nodiscard("dropping the count of members wastes the call")]]
	size_t size() const {
		return std::visit([](const auto &table) { return table.size(); },
						  table_);
	}

	[[nodiscard("ignoring whether the set has no members wastes the call")]]
	bool empty() const {
		return size() == 0;
	}

	/// Calls \p visitor with every member, in no defined order.
	void for_each(function_ref<void(const String &)> visitor) const {
		std::visit(
			[&](const auto &table) {
				for (const String &member : table) visitor(member);
			},
			table_);
	}

	/// Removes a uniformly random member and returns it. The set must not be
	/// empty. With SetTable::Convert the first call turns the set into a
	/// node-based one, an O(size) copy, so that every later call is O(1).
	[[nodiscard("dropping it loses the member it removed")]]
	String take_random() {
		if constexpr (Table == SetTable::Convert) convert_to_nodes();
		if (auto *nodes = std::get_if<Nodes>(&table_))
			return take_random_node(*nodes);
		if (auto *dense = std::get_if<Dense>(&table_))
			return take_random_dense(*dense);
		return take_random_flat(std::get<Flat>(table_));
	}

	/// Whether the members are on the dense table (for tests).
	[[nodiscard("ignoring whether the table is dense wastes the call")]]
	bool is_dense() const {
		return std::holds_alternative<Dense>(table_);
	}

	/// Whether the members are on the node-based table (for tests).
	[[nodiscard("ignoring whether the table is node-based wastes the call")]]
	bool is_node_based() const {
		return std::holds_alternative<Nodes>(table_);
	}

private:
	using Variant = std::variant<Flat, Nodes, Dense>;

	static Variant empty_table(const allocator_type &alloc) {
		if constexpr (Table == SetTable::Node)
			return Variant(std::in_place_type<Nodes>, alloc);
		else if constexpr (Table == SetTable::Dense ||
						   Table == SetTable::Segmented)
			return Variant(std::in_place_type<Dense>, alloc);
		else return Variant(std::in_place_type<Flat>, alloc);
	}

	static Variant copy_table(const Variant &other,
							  const allocator_type &alloc) {
		return std::visit(
			[&](const auto &table) {
				return Variant(
					std::in_place_type<std::decay_t<decltype(table)>>,
					table,
					alloc);
			},
			other);
	}

	static Variant move_table(Variant &&other, const allocator_type &alloc) {
		return std::visit(
			[&](auto &&table) {
				return Variant(
					std::in_place_type<std::decay_t<decltype(table)>>,
					std::move(table),
					alloc);
			},
			std::move(other));
	}

	static std::mt19937_64 &engine() {
		thread_local std::mt19937_64 random{std::random_device{}()};
		return random;
	}

	/// Moves every member of a flat table into a node-based one.
	void convert_to_nodes() {
		auto *flat = std::get_if<Flat>(&table_);
		if (flat == nullptr) return;
		Nodes nodes(flat->get_allocator());
		nodes.reserve(flat->size());
		// Erasing one element invalidates only its own iterator.
		for (auto it = flat->begin(); it != flat->end();) {
			const auto next = std::next(it);
			nodes.insert(std::move(flat->extract(it).value()));
			it = next;
		}
		table_ = std::move(nodes);
	}

	/// A random non-empty bucket, then a random entry within it: O(buckets)
	/// worst case, no copy of the set.
	static String take_random_node(Nodes &nodes) {
		std::uniform_int_distribution<size_t> pick_bucket(0,
														  nodes.bucket_count() -
															  1);
		size_t bucket = pick_bucket(engine());
		while (nodes.bucket_size(bucket) == 0)
			bucket = (bucket + 1) % nodes.bucket_count();

		std::uniform_int_distribution<size_t> pick_entry(
			0,
			nodes.bucket_size(bucket) - 1);
		auto local = nodes.begin(bucket);
		std::advance(local, pick_entry(engine()));
		return std::move(nodes.extract(nodes.find(*local)).value());
	}

	/// A flat table has no buckets to pick from: walk to a uniformly random
	/// index, O(size). Uniform, unlike taking the first member after a random
	/// slot, which favours members that follow a long run of empty slots.
	static String take_random_flat(Flat &flat) {
		std::uniform_int_distribution<size_t> pick(0, flat.size() - 1);
		auto it = flat.begin();
		std::advance(it, pick(engine()));
		return std::move(flat.extract(it).value());
	}

	/// A uniformly random index into the member vector, O(1). The string is
	/// copied, not moved: erasing finds its bucket by hashing it.
	static String take_random_dense(Dense &dense) {
		std::uniform_int_distribution<size_t> pick(0, dense.size() - 1);
		const auto it =
			dense.begin() + static_cast<std::ptrdiff_t>(pick(engine()));
		String member(*it,
					  typename String::allocator_type(dense.get_allocator()));
		dense.erase(it);
		return member;
	}

	Variant table_;
};

} // namespace redis::detail
