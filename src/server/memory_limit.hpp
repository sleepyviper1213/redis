#pragma once
#include "common/store/allocator.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep (evict_one)
#include "core/utils/move_only_function.hpp"
#include "memory_limit_settings.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace redis {

/**
 * \brief Keeps the keyspace under maxmemory before each command that may grow
 * it (DX-106): evicts by the policy until under the limit, or says the command
 * must be refused.
 *
 * Used on the keyspace thread only. A command replayed from the append-only
 * file runs in a context without one, so a replay never evicts (DX-107).
 */
class MemoryLimit {
public:
	/// Bytes the keyspace uses now.
	using UsedBytes = move_only_function<std::size_t() const noexcept>;

	/// Most keys evicted for one command. Past it the command runs anyway,
	/// and the next one carries on: one command after a large cut of the
	/// limit (CONFIG SET maxmemory) must not stall every client.
	static constexpr std::size_t MAX_EVICTIONS_PER_COMMAND = 1000;

	/// What make_room() found.
	enum class Room : uint8_t {
		Enough,  ///< under the limit, or no limit
		Partial, ///< still over after MAX_EVICTIONS_PER_COMMAND evictions
		Refused, ///< over, and nothing may be evicted: refuse the command
	};

	/// \param settings The maxmemory limit and eviction policy.
	/// \param used Bytes the keyspace uses now; the allocator's count unless
	///        a test measures otherwise.
	explicit MemoryLimit(MemoryLimitSettings settings = {},
						 UsedBytes used = &DefaultAllocator::bytes_in_use)
		: settings_(settings), used_(std::move(used)) {}

	/// The configured limit and policy.
	[[nodiscard]]
	const MemoryLimitSettings &settings() const noexcept {
		return settings_;
	}

	/// Bytes the keyspace uses now.
	[[nodiscard]]
	std::size_t used_bytes() const {
		return used_();
	}

	/// Apply \p settings, and turn access tracking in \p db on or off to match
	/// the policy.
	void configure(MemoryLimitSettings settings, Database &db) {
		settings_ = settings;
		db.track_lru(settings_.policy != MaxMemoryPolicy::NoEviction);
	}

	/// Evict from \p db until it is under the limit, as the policy allows.
	[[nodiscard("ignoring it runs a command that must be refused")]]
	Room make_room(Database &db) const {
		if (settings_.max_bytes == 0) return Room::Enough;
		for (std::size_t evicted = 0; used_() > settings_.max_bytes;
			 ++evicted) {
			if (evicted == MAX_EVICTIONS_PER_COMMAND) return Room::Partial;
			if (!evict_one(db)) return Room::Refused;
		}
		return Room::Enough;
	}

private:
	[[nodiscard("false is the only sign nothing could be evicted")]]
	bool evict_one(Database &db) const {
		switch (settings_.policy) {
		case MaxMemoryPolicy::NoEviction: return false;
		case MaxMemoryPolicy::AllKeysLru:
			return db.evict_one(detail::EvictFrom::AllKeys, settings_.samples);
		case MaxMemoryPolicy::VolatileLru:
			return db.evict_one(detail::EvictFrom::Volatile, settings_.samples);
		}
		return false;
	}

	MemoryLimitSettings settings_;
	UsedBytes used_;
};

} // namespace redis
