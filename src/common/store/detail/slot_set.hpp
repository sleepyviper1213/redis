#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

namespace redis::detail {

/**
 * \brief A flat open-addressing hash set of strings that can pop a random member
 * in O(1).
 *
 * Linear probing over a power-of-two array. A control byte per slot (0 empty,
 * otherwise 0x80 plus 7 bits of the hash) lets a probe skip non-matching slots
 * without touching the string. The table grows by doubling at load 3/4 and
 * deletes by shifting the following run back, so there are no tombstones and
 * churn never degrades it.
 *
 * Unlike abseil's table the slot array is ours, so take_random() can pick a
 * random slot and retry while it is empty: exactly uniform, and 1.3 to 2.7 tries
 * on average at a load between 3/8 and 3/4. See
 * docs/features/data_types/flat_hash_set_experiment.md (option E).
 *
 * \tparam String the member type.
 * \tparam Hash hashes a std::string_view (and so a String).
 * \tparam Allocator allocator of String; the control bytes use it rebound.
 */
template <typename String, typename Hash, typename Allocator>
class SlotSet {
	using Slots = std::vector<String, Allocator>;
	using ByteAllocator =
		typename std::allocator_traits<Allocator>::template rebind_alloc<std::uint8_t>;
	using Controls = std::vector<std::uint8_t, ByteAllocator>;

public:
	using allocator_type = Allocator;

	/// Forward iterator over the occupied slots.
	class const_iterator {
	public:
		const_iterator(const SlotSet *set, size_t index)
			: set_(set), index_(index) {
			skip_empty();
		}

		const String &operator*() const { return set_->slots_[index_]; }

		const_iterator &operator++() {
			++index_;
			skip_empty();
			return *this;
		}

		bool operator==(const const_iterator &other) const {
			return index_ == other.index_;
		}

		[[nodiscard]] size_t index() const { return index_; }

	private:
		void skip_empty() {
			while (index_ < set_->ctrl_.size() && set_->ctrl_[index_] == 0)
				++index_;
		}

		const SlotSet *set_;
		size_t index_;
	};

	using iterator = const_iterator;

	SlotSet() : SlotSet(allocator_type()) {}

	explicit SlotSet(const allocator_type &alloc)
		: slots_(alloc), ctrl_(ByteAllocator(alloc)) {}

	SlotSet(const SlotSet &other, const allocator_type &alloc)
		: slots_(other.slots_, alloc),
		  ctrl_(other.ctrl_, ByteAllocator(alloc)),
		  size_(other.size_) {}

	SlotSet(SlotSet &&other, const allocator_type &alloc)
		: slots_(std::move(other.slots_), alloc),
		  ctrl_(std::move(other.ctrl_), ByteAllocator(alloc)),
		  size_(std::exchange(other.size_, 0)) {}

	SlotSet(const SlotSet &)                = default;
	SlotSet(SlotSet &&other) noexcept
		: slots_(std::move(other.slots_)),
		  ctrl_(std::move(other.ctrl_)),
		  size_(std::exchange(other.size_, 0)) {}
	SlotSet &operator=(const SlotSet &)     = default;
	SlotSet &operator=(SlotSet &&other) noexcept {
		slots_ = std::move(other.slots_);
		ctrl_  = std::move(other.ctrl_);
		size_  = std::exchange(other.size_, 0);
		return *this;
	}
	~SlotSet() = default;

	[[nodiscard]] allocator_type get_allocator() const {
		return slots_.get_allocator();
	}

	[[nodiscard]] size_t size() const { return size_; }

	[[nodiscard]] const_iterator begin() const { return {this, 0}; }
	[[nodiscard]] const_iterator end() const { return {this, ctrl_.size()}; }

	[[nodiscard]] const_iterator find(std::string_view key) const {
		const size_t at = find_index(key, Hash{}(key));
		return at == npos ? end() : const_iterator(this, at);
	}

	[[nodiscard]] bool contains(std::string_view key) const {
		return find_index(key, Hash{}(key)) != npos;
	}

	/// Adds \p member; second is false if it was already in the set.
	std::pair<const_iterator, bool> insert(String &&member) {
		const size_t hash = Hash{}(std::string_view(member));
		if (const size_t at = find_index(member, hash); at != npos)
			return {const_iterator(this, at), false};
		if ((size_ + 1) * 4 > ctrl_.size() * 3) grow();
		const size_t at = free_slot(hash);
		slots_[at]      = std::move(member);
		ctrl_[at]       = fragment(hash);
		++size_;
		return {const_iterator(this, at), true};
	}

	/// Removes the member \p where points at.
	void erase(const_iterator where) { erase_at(where.index()); }

	/// Removes a uniformly random member and returns it. Not empty.
	[[nodiscard]] String take_random(std::mt19937_64 &engine) {
		std::uniform_int_distribution<size_t> pick(0, ctrl_.size() - 1);
		size_t at = pick(engine);
		while (ctrl_[at] == 0) at = pick(engine);
		String member = std::move(slots_[at]);
		erase_at(at);
		return member;
	}

private:
	static constexpr size_t npos = std::numeric_limits<size_t>::max();

	[[nodiscard]] static std::uint8_t fragment(size_t hash) {
		constexpr int bits = std::numeric_limits<size_t>::digits;
		return static_cast<std::uint8_t>(0x80 | (hash >> (bits - 7)));
	}

	[[nodiscard]] size_t mask() const { return ctrl_.size() - 1; }

	[[nodiscard]] size_t find_index(std::string_view key, size_t hash) const {
		if (ctrl_.empty()) return npos;
		const std::uint8_t wanted = fragment(hash);
		size_t at                 = hash & mask();
		while (ctrl_[at] != 0) {
			if (ctrl_[at] == wanted && std::string_view(slots_[at]) == key)
				return at;
			at = (at + 1) & mask();
		}
		return npos;
	}

	[[nodiscard]] size_t free_slot(size_t hash) const {
		size_t at = hash & mask();
		while (ctrl_[at] != 0) at = (at + 1) & mask();
		return at;
	}

	/// An empty string on this set's allocator: what an unused slot holds.
	[[nodiscard]] String blank() const {
		return String(typename String::allocator_type(get_allocator()));
	}

	void grow() {
		const size_t capacity = ctrl_.empty() ? 16 : ctrl_.size() * 2;
		Slots next_slots(capacity, blank(), get_allocator());
		Controls next_ctrl(capacity, 0, ByteAllocator(get_allocator()));
		for (size_t at = 0; at < ctrl_.size(); ++at) {
			if (ctrl_[at] == 0) continue;
			const size_t hash = Hash{}(std::string_view(slots_[at]));
			size_t to         = hash & (capacity - 1);
			while (next_ctrl[to] != 0) to = (to + 1) & (capacity - 1);
			next_slots[to] = std::move(slots_[at]);
			next_ctrl[to]  = ctrl_[at];
		}
		slots_ = std::move(next_slots);
		ctrl_  = std::move(next_ctrl);
	}

	/// Empties slot \p hole and shifts back every later member of its run that
	/// the gap would otherwise hide from a probe.
	void erase_at(size_t hole) {
		--size_;
		size_t next = hole;
		while (true) {
			next = (next + 1) & mask();
			if (ctrl_[next] == 0) break;
			const size_t ideal =
				Hash{}(std::string_view(slots_[next])) & mask();
			// Movable when its ideal slot is not in the cyclic range
			// (hole, next]: a probe from there would not cross the hole.
			if (((next - ideal) & mask()) >= ((next - hole) & mask())) {
				slots_[hole] = std::move(slots_[next]);
				ctrl_[hole]  = ctrl_[next];
				hole         = next;
			}
		}
		ctrl_[hole]  = 0;
		slots_[hole] = blank();
	}

	Slots slots_;
	Controls ctrl_;
	size_t size_ = 0;
};

} // namespace redis::detail
