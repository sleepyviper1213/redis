#pragma once
#include "basic_object.hpp"
#include "common/store/database_fwd.hpp"
#include "core/chrono/date_time.hpp"
#include "core/chrono/deadline_timer.hpp"
#include "core/config.hpp"
#include "core/error/failed.hpp"
#include "core/utils/function_ref.hpp"
#include "core/utils/thread_owner.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace redis::detail {
/// Returned when a command expects one value type and the key holds another.
struct WrongType {};

/// Which keys evict_one() may remove.
enum class EvictFrom : uint8_t {
	AllKeys,  ///< any key (allkeys-lru)
	Volatile, ///< only keys with a deadline (volatile-lru)
};

/**
 * \brief One keyspace: keys mapped to typed values, with optional expiry.
 *
 * Expired keys are removed two ways, like Redis:
 * - lazily, when a lookup finds the key past its deadline;
 * - actively, by active_expire_cycle(), so keys nobody reads again do not
 *   hold memory forever.
 *
 * Deadlines are kept in two indexes: a hash map for O(1) TTL queries, and a
 * set ordered by deadline so the active cycle removes due keys in O(log n)
 * each, without scanning or sampling.
 *
 * Deadlines use the wall clock because EXPIREAT, PXAT and snapshot files
 * exchange absolute Unix times.
 *
 * Under a memory limit, keys are evicted by sampled LRU (ADR-0017): with
 * track_lru() on, every lookup and store stamps the object with the current
 * access clock, and evict_one() removes the key idle longest among a sample
 * and a pool of candidates kept from earlier samples. The database does not
 * measure memory; the caller evicts until it is under its limit.
 *
 * \tparam Allocator A standard allocator. Keys, values, the tables and the
 * deadline index all allocate from the one the database is constructed with.
 */
template <typename Allocator>
class BasicDatabase {
	using Types = BasicValueTypes<Allocator>;

	template <typename V>
	using KeyMap = Types::template KeyMap<V>;

	template <typename T>
	using rebound = std::allocator_traits<Allocator>::template rebind_alloc<T>;

public:
	using allocator_type = Allocator;
	using time_point     = DateTime;
	using String         = Types::String;
	using Key            = Types::Key;
	using Object         = BasicObject<Allocator>;

	BasicDatabase()
		requires std::is_default_constructible_v<Allocator>
		: BasicDatabase(Allocator()) {}

	explicit BasicDatabase(const Allocator &alloc)
		: alloc_(alloc),
		  dict_(typename KeyMap<Object>::allocator_type(alloc)),
		  expires_(typename KeyMap<time_point>::allocator_type(alloc)),
		  by_deadline_(typename DeadlineIndex::allocator_type(alloc)),
		  expired_(rebound<Key>(alloc)) {}

	[[nodiscard("dropping the keyspace allocator wastes the call")]]
	allocator_type get_allocator() const noexcept {
		return alloc_;
	}

	/**
	 * \brief Debug builds: make the calling thread the keyspace's owner. Any
	 * later use from another thread fails an assert, since nothing here is
	 * synchronized. Commands claim it before they run, so the owner is the
	 * thread that executes them. Does nothing in release builds.
	 */
	void claim_owner() noexcept { owner_.claim(); }

	/// Debug builds: let another thread become the owner. For a keyspace
	/// filled on one thread (replaying the AOF at startup) and then served
	/// from another.
	void release_owner() noexcept { owner_.release(); }

	/**
	 * \brief Turn deadlines on or off. While off - replaying a log, whose
	 * commands ran at an earlier time - nothing expires and a deadline in the
	 * past is stored rather than deleting its key, so the replay sees the
	 * keyspace as it was. On again, due keys go the usual ways.
	 */
	void set_expiry_enabled(bool is_enabled) noexcept {
		is_expiry_enabled_ = is_enabled;
	}

	/**
	 * \brief Remember the keys removed because their deadline passed, for the
	 * AOF to log a DEL for each: a replay must not depend on when it runs.
	 * Whoever turns this on must drain_expired() regularly.
	 */
	void track_expired(bool is_on) noexcept { is_tracking_expired_ = is_on; }

	[[nodiscard("ignoring whether keys await draining wastes the call")]]
	bool has_expired() const noexcept {
		return !expired_.empty();
	}

	/// Call \p fn(key) for each key remembered by track_expired() (expired or
	/// evicted), then forget them.
	void drain_expired(function_ref<void(std::string_view)> fn) {
		for (const Key &key : expired_) fn(std::string_view(key));
		expired_.clear();
	}

	/**
	 * \brief Look up \p key, removing it first if it has expired.
	 * \return The value, or nullptr if the key does not exist.
	 */
	[[nodiscard("dropping the object found wastes the lookup")]]
	Object *find(std::string_view key) {
		owner_.check();
		if (expire_if_due(key)) {
			++misses_;
			return nullptr;
		}
		const auto it = dict_.find(key);
		if (it == dict_.end()) {
			++misses_;
			return nullptr;
		}
		++hits_;
		touch(it->second);
		return &it->second;
	}

	/// Lookups that found a key / did not (an expired key counts as not),
	/// including those made on the way to a write. For INFO.
	[[nodiscard("dropping the keyspace hit count wastes the call")]]
	uint64_t keyspace_hits() const noexcept {
		return hits_;
	}

	[[nodiscard("dropping the keyspace miss count wastes the call")]]
	uint64_t keyspace_misses() const noexcept {
		return misses_;
	}

	/// Keys removed because their deadline passed, lazily or actively.
	[[nodiscard("dropping the count of expired keys wastes the call")]]
	uint64_t expired_keys() const noexcept {
		return expired_count_;
	}

	/**
	 * \brief Look up \p key expecting a value of type \p T.
	 * \return nullptr if the key does not exist; WrongType if it holds
	 *         another type.
	 */
	template <typename T>
	[[nodiscard("the error is the only sign the key holds another type")]]
	std::expected<T *, WrongType> find_as(std::string_view key) {
		Object *object = find(key);
		if (object == nullptr) return nullptr;
		if (T *value = object->template as<T>()) return value;
		REDIS_FAILED(WrongType{});
	}

	/**
	 * \brief Look up \p key expecting a string. Strings are read and written
	 * through the object (string(), assign_string()), since a short one is
	 * embedded in it rather than held in a String.
	 * \return nullptr if the key does not exist; WrongType if it holds
	 *         another type.
	 */
	[[nodiscard("the error is the only sign the key holds another type")]]
	std::expected<Object *, WrongType> find_string(std::string_view key) {
		Object *object = find(key);
		if (object == nullptr || object->type() == ObjectType::String)
			return object;
		REDIS_FAILED(WrongType{});
	}

	/**
	 * \brief Like find_string(), but stores an empty string when the key is
	 * missing. Used by APPEND.
	 */
	[[nodiscard("the error is the only sign the key holds another type")]]
	std::expected<Object *, WrongType>
	find_or_create_string(std::string_view key) {
		auto found = find_string(key);
		if (!found || *found != nullptr) return found;
		auto [it, _] =
			dict_.emplace(make_key(key), Object::make_string(alloc_, {}));
		touch(it->second);
		return &it->second;
	}

	/**
	 * \brief Like find_as(), but creates an empty \p T when the key is
	 * missing. Used by commands that write to collections (LPUSH, SADD, ...).
	 */
	template <typename T>
	[[nodiscard("the error is the only sign the key holds another type")]]
	std::expected<T *, WrongType> find_or_create(std::string_view key) {
		auto found = find_as<T>(key);
		if (!found || *found != nullptr) return found;
		auto [it, _] =
			dict_.emplace(make_key(key), Object::template make<T>(alloc_));
		touch(it->second);
		return it->second.template as<T>();
	}

	/**
	 * \brief Store \p value at \p key, replacing any previous value. An
	 * existing deadline is kept; callers decide whether to clear it. A key
	 * already past its deadline is expired first, as Redis does, so it counts
	 * in expired_keys() and its stale deadline does not outlive the old value.
	 */
	void set(std::string_view key, Object value) {
		owner_.check();
		expire_if_due(key);
		if (auto it = dict_.find(key); it != dict_.end()) {
			it->second = std::move(value);
			touch(it->second);
		} else {
			auto [added, _] = dict_.emplace(make_key(key), std::move(value));
			touch(added->second);
		}
	}

	/**
	 * \brief Remove \p key as a command does (DEL): a key past its deadline is
	 * expired first, so it counts in expired_keys() and is not reported as
	 * removed. Unlike find(), it does not count a hit or a miss.
	 * \return true if the key existed and was live.
	 */
	bool remove(std::string_view key) {
		owner_.check();
		if (expire_if_due(key)) return false;
		return erase(key);
	}

	/**
	 * \brief Remove \p key and its deadline.
	 * \return true if the key existed.
	 */
	bool erase(std::string_view key) {
		owner_.check();
		if (!expires_.empty())
			if (auto it = expires_.find(key); it != expires_.end())
				erase_deadline(it);
		const auto it = dict_.find(key);
		if (it == dict_.end()) return false;
		dict_.erase(it);
		return true;
	}

	/**
	 * \brief Remove \p key if it holds an empty collection. Redis never keeps
	 * empty lists, sets or hashes; commands that remove elements call this.
	 */
	void erase_if_empty(std::string_view key) {
		owner_.check();
		const auto it = dict_.find(key);
		if (it == dict_.end()) return;
		const bool empty = it->second.visit([]<typename T>(const T &value) {
			if constexpr (std::is_same_v<T, std::string_view>) return false;
			else return value.empty();
		});
		if (empty) erase(key);
	}

	[[nodiscard("ignoring whether the key exists wastes the call")]]
	bool contains(std::string_view key) {
		return find(key) != nullptr;
	}

	/// Number of keys, including expired ones not yet removed.
	[[nodiscard("dropping the count of keys wastes the call")]]
	size_t size() const noexcept {
		return dict_.size();
	}

	/// Number of keys with an expiry set, including expired ones not yet
	/// removed.
	[[nodiscard("dropping the count of keys with an expiry wastes the call")]]
	size_t expiring() const noexcept {
		return expires_.size();
	}

	/**
	 * \brief Ask the CPU to start loading the table memory a lookup of \p key
	 * will read, so the loads of several keys overlap. Changes nothing
	 * observable; a no-op for the maps without such an operation.
	 */
	void prefetch([[maybe_unused]] std::string_view key) const noexcept {
#ifdef REDIS_KEYSPACE_MAP_ABSL
		dict_.prefetch(key);
#endif
	}

	void clear() noexcept {
		owner_.check();
		dict_.clear();
		expires_.clear();
		by_deadline_.clear();
		pool_.clear();
		hand_.reset();
		volatile_hand_.reset();
	}

	// ---- eviction (ADR-0017) ----------------------------------------------

	/// How many candidates evict_one() keeps between calls.
	static constexpr size_t EVICTION_POOL_SIZE = 16;

	/**
	 * \brief Stamp objects with the access clock on every lookup and store.
	 * Off by default: a GET then writes nothing, and a forked child shares
	 * more pages. Keys stored while it was off read as idle since clock 0.
	 */
	void track_lru(bool is_on) noexcept { is_tracking_lru_ = is_on; }

	[[nodiscard("ignoring whether LRU stamping is on wastes the call")]]
	bool is_tracking_lru() const noexcept {
		return is_tracking_lru_;
	}

	/// Set the access clock, in seconds; only the low 24 bits are kept. The
	/// owner advances it (housekeeping), so a lookup does not read a clock.
	void set_lru(std::chrono::seconds seconds) noexcept {
		lru_clock_ =
			static_cast<uint32_t>(seconds.count()) & Object::LRU_CLOCK_MASK;
	}

	[[nodiscard("dropping the access clock wastes the call")]]
	uint32_t lru_clock() const noexcept {
		return lru_clock_;
	}

	/// Seconds since \p object was last stamped, modulo 2^24.
	[[nodiscard("ignoring how long the object has been idle wastes the call")]]
	std::chrono::seconds idle(const Object &object) const noexcept {
		return std::chrono::seconds{idle_since(object.lru_clock())};
	}

	/// Keys removed by evict_one().
	[[nodiscard("dropping the count of evicted keys wastes the call")]]
	uint64_t evicted_keys() const noexcept {
		return evicted_count_;
	}

	/**
	 * \brief Remove the key idle longest among \p samples keys allowed by
	 * \p from and the candidates pooled by earlier calls.
	 *
	 * The sample is the \p samples keys after where the last one ended, in
	 * the table's own order, which is the order of the hashes: consecutive
	 * entries are unrelated keys, and successive calls cover the whole table.
	 * The evicted key counts in evicted_keys() and, with track_expired() on,
	 * is remembered for drain_expired() like an expired one.
	 *
	 * \return false if no key could be removed: the table (all keys, or those
	 *         with a deadline) is empty.
	 */
	bool evict_one(EvictFrom from, size_t samples) {
		owner_.check();
		if (from == EvictFrom::AllKeys) sample_into_pool(dict_, hand_, samples);
		else sample_into_pool(expires_, volatile_hand_, samples);
		while (!pool_.empty()) {
			const auto best = pick_from_pool(from);
			if (best == pool_.end()) break;
			const Key key = std::move(best->key);
			pool_.erase(best);
			++evicted_count_;
			if (is_tracking_expired_) expired_.push_back(key);
			erase(key);
			return true;
		}
		return false;
	}

	/// What set_expiry() does with a deadline that has already passed.
	enum class PastDeadline : uint8_t {
		Delete, ///< delete the key at once, as the EXPIRE family does
		Keep,   ///< store the deadline; the key goes when read or swept
	};

	/// The conditions of EXPIRE's NX, XX, GT and LT options; none set means
	/// always. A key without a deadline counts as infinite for GT and LT.
	struct ExpireOptions {
		bool is_nx = false; ///< only a key without a deadline
		bool is_xx = false; ///< only a key with a deadline
		bool is_gt = false; ///< only a later deadline; never without one
		bool is_lt = false; ///< only an earlier deadline; always without one
	};

	/// What set_expiry() did.
	enum class [[nodiscard("ignoring it hides whether the deadline was "
						   "set")]] ExpiryResult : uint8_t {
		Refused, ///< no such key, or the options said no: nothing changed
		Deleted, ///< the deadline was already past: the key is gone
		Set,     ///< the key has the deadline
	};

	/**
	 * \brief Expire \p key at \p deadline. A deadline in the past deletes the
	 * key immediately, as EXPIRE with a non-positive TTL does in Redis, unless
	 * \p past is Keep, as for SET ... EXAT or PXAT in the past. \p options may
	 * refuse to set the deadline, as EXPIRE's NX, XX, GT and LT do.
	 * \return what was done, decided once: the caller need not look at the
	 * clock again to learn it.
	 */
	ExpiryResult set_expiry(std::string_view key, DeadlineTimer timer,
							PastDeadline past     = PastDeadline::Delete,
							ExpireOptions options = {}) {
		owner_.check();
		if (!contains(key)) return ExpiryResult::Refused;
		const auto old = expires_.find(key);
		if (!is_allowed(options, old, timer)) return ExpiryResult::Refused;
		if (is_expiry_enabled_ && past == PastDeadline::Delete &&
			timer.has_expired()) {
			erase(key);
			return ExpiryResult::Deleted;
		}
		if (old != expires_.end()) erase_deadline(old);
		auto [it, _] = expires_.emplace(make_key(key), timer.date_time());
		by_deadline_.emplace(timer.date_time(), it->first);
		return ExpiryResult::Set;
	}

	/**
	 * \brief Remove the deadline of \p key, making it persistent.
	 * \return true if a deadline was removed.
	 */
	bool persist(std::string_view key) {
		owner_.check();
		// Most keyspaces have few or no deadlines: skip the hash of the key.
		if (expires_.empty()) return false;
		const auto it = expires_.find(key);
		if (it == expires_.end()) return false;
		erase_deadline(it);
		return true;
	}

	/**
	 * \brief The deadline of \p key, or std::nullopt if it has none. The key
	 * must exist; check with contains() or find() first.
	 */
	[[nodiscard("dropping the key's deadline wastes the lookup")]]
	std::optional<time_point> expiry(std::string_view key) const {
		owner_.check();
		const auto it = expires_.find(key);
		if (it == expires_.end()) return std::nullopt;
		return it->second;
	}

	/**
	 * \brief Remove up to \p max_keys keys whose deadline has passed, oldest
	 * first. Bounded so one cycle never stalls the event loop.
	 * \return Number of keys removed.
	 */
	size_t active_expire_cycle(size_t max_keys) {
		owner_.check();
		if (!is_expiry_enabled_) return 0;
		const auto now = DateTime::current();
		size_t removed = 0;
		while (removed < max_keys && !by_deadline_.empty() &&
			   by_deadline_.begin()->first <= now) {
			// Copy: erase() destroys the set node that owns the key.
			const Key key = by_deadline_.begin()->second;
			note_expired(key);
			erase(key);
			++removed;
		}
		return removed;
	}

	/**
	 * \brief Call \p fn(key, value, deadline) for every live key. \p deadline
	 * is an std::optional<time_point>. Expired keys are skipped, not removed,
	 * so this works on a const Database (snapshots iterate a forked copy).
	 * The key's view stays valid while nothing writes to the database.
	 */
	void for_each(function_ref<void(std::string_view, const Object &,
									std::optional<time_point>)>
					  fn) const {
		const auto now = DateTime::current();
		for (const auto &[key, value] : dict_) {
			std::optional<time_point> deadline;
			if (auto it = expires_.find(key); it != expires_.end()) {
				if (it->second <= now) continue;
				deadline = it->second;
			}
			fn(key, value, deadline);
		}
	}

private:
	/// A key that evict_one() may remove, and its clock when it was sampled.
	struct Candidate {
		Key key;
		uint32_t clock;
	};

	using Pool = std::vector<Candidate, rebound<Candidate>>;

	using DeadlineIndex = std::set<std::pair<time_point, Key>, std::less<>,
								   rebound<std::pair<time_point, Key>>>;

	[[nodiscard("dropping an owned copy of the key wastes the call")]]
	Key make_key(std::string_view key) const {
		return Key(key, rebound<char>(alloc_));
	}

	/// Whether \p options let a key, whose deadline is at \p it (end() if it
	/// has none), get the deadline \p timer.
	[[nodiscard("ignoring whether the options allow it wastes the call")]]
	bool is_allowed(ExpireOptions options,
					KeyMap<time_point>::const_iterator it,
					DeadlineTimer timer) const {
		if (!(options.is_nx || options.is_xx || options.is_gt || options.is_lt))
			return true;
		const bool has_deadline = it != expires_.end();
		const auto current      = has_deadline ? it->second : time_point{};
		if (options.is_nx && has_deadline) return false;
		if (options.is_xx && !has_deadline) return false;
		if (options.is_gt && (!has_deadline || timer.date_time() <= current))
			return false;
		if (options.is_lt && has_deadline && timer.date_time() >= current)
			return false;
		return true;
	}

	/// Remove \p key if its deadline has passed. \return true if removed.
	bool expire_if_due(std::string_view key) {
		if (!is_expiry_enabled_ || expires_.empty()) return false;
		const auto it = expires_.find(key);
		if (it == expires_.end() ||
			!DeadlineTimer::at(it->second).has_expired())
			return false;
		note_expired(key);
		erase(key);
		return true;
	}

	void touch(Object &object) const noexcept {
		if (is_tracking_lru_) object.set_lru_clock(lru_clock_);
	}

	[[nodiscard("dropping the seconds idle since the clock wastes the call")]]
	uint32_t idle_since(uint32_t clock) const noexcept {
		return (lru_clock_ - clock) & Object::LRU_CLOCK_MASK;
	}

	/// Offer \p samples entries of \p table, starting at \p hand, to the pool,
	/// and leave \p hand at the first entry not offered.
	template <typename Table>
	void sample_into_pool(const Table &table, std::optional<Key> &hand,
						  size_t samples) {
		if (table.empty()) return;
		auto it = hand ? table.find(std::string_view(*hand)) : table.end();
		if (it == table.end()) it = table.begin();
		const size_t count = std::min(samples, table.size());
		for (size_t i = 0; i < count; ++i) {
			if (const auto found = dict_.find(std::string_view(it->first));
				found != dict_.end())
				offer(it->first, found->second.lru_clock());
			if (++it == table.end()) it = table.begin();
		}
		hand.emplace(make_key(it->first));
	}

	/// Pool \p key unless the pool is full of keys idle longer.
	void offer(const Key &key, uint32_t clock) {
		const auto same = std::ranges::find_if(pool_, [&](const Candidate &c) {
			return std::string_view(c.key) == std::string_view(key);
		});
		if (same != pool_.end()) {
			same->clock = clock;
			return;
		}
		if (pool_.size() < EVICTION_POOL_SIZE) {
			pool_.push_back({.key = key, .clock = clock});
			return;
		}
		const auto freshest =
			std::ranges::min_element(pool_, {}, [&](const Candidate &c) {
				return idle_since(c.clock);
			});
		if (idle_since(clock) > idle_since(freshest->clock))
			*freshest = Candidate{.key = key, .clock = clock};
	}

	/**
	 * \brief The pooled candidate idle longest that \p from still allows.
	 * Candidates whose key is gone (or lost its deadline, for Volatile) are
	 * dropped; one used since it was pooled gets its new clock and the choice
	 * is made again.
	 */
	typename Pool::iterator pick_from_pool(EvictFrom from) {
		while (!pool_.empty()) {
			const auto best =
				std::ranges::max_element(pool_, {}, [&](const Candidate &c) {
					return idle_since(c.clock);
				});
			const std::string_view key(best->key);
			const auto found = dict_.find(key);
			if (found == dict_.end() ||
				(from == EvictFrom::Volatile && !expires_.contains(key))) {
				pool_.erase(best);
				continue;
			}
			if (const uint32_t now = found->second.lru_clock();
				now != best->clock) {
				best->clock = now;
				continue;
			}
			return best;
		}
		return pool_.end();
	}

	void note_expired(std::string_view key) {
		++expired_count_;
		if (is_tracking_expired_) expired_.push_back(make_key(key));
	}

	void erase_deadline(KeyMap<time_point>::iterator it) {
		by_deadline_.erase({it->second, it->first});
		expires_.erase(it);
	}

	REDIS_NO_UNIQUE_ADDRESS Allocator alloc_;
	KeyMap<Object> dict_;
	KeyMap<time_point> expires_;
	DeadlineIndex by_deadline_;
	std::vector<Key, rebound<Key>> expired_;
	Pool pool_{rebound<Candidate>(alloc_)};
	/// Where the next sample of all keys / of keys with a deadline starts.
	std::optional<Key> hand_;
	std::optional<Key> volatile_hand_;
	uint32_t lru_clock_       = 0;
	uint64_t evicted_count_   = 0;
	uint64_t hits_            = 0;
	uint64_t misses_          = 0;
	uint64_t expired_count_   = 0;
	bool is_expiry_enabled_   = true;
	bool is_tracking_expired_ = false;
	bool is_tracking_lru_     = false;
	REDIS_NO_UNIQUE_ADDRESS ThreadOwner owner_;
};

} // namespace redis::detail
