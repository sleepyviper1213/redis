#include "memory_limit.hpp"

#include "common/store/database.hpp"
#include "common/store/database_fwd.hpp"
#include "server/memory_limit_settings.hpp"

#include <cstddef>
#include <utility>

namespace redis {
MemoryLimit::MemoryLimit(MemoryLimitSettings settings, UsedBytes used)
	: settings_(settings), used_(std::move(used)) {}

[[nodiscard]]
const MemoryLimitSettings &MemoryLimit::settings() const noexcept {
	return settings_;
}

[[nodiscard]]
std::size_t MemoryLimit::used_bytes() const {
	return used_();
}

void MemoryLimit::configure(MemoryLimitSettings settings, Database &db) {
	settings_ = settings;
	db.track_lru(settings_.policy != MaxMemoryPolicy::NoEviction);
}

[[nodiscard("ignoring it runs a command that must be refused")]]
MemoryLimit::Room MemoryLimit::make_room(Database &db) const {
	if (settings_.max_bytes == 0) return Room::Enough;
	for (std::size_t evicted = 0; used_() > settings_.max_bytes; ++evicted) {
		if (evicted == MAX_EVICTIONS_PER_COMMAND) return Room::Partial;
		if (!evict_one(db)) return Room::Refused;
	}
	return Room::Enough;
}

[[nodiscard("false is the only sign nothing could be evicted")]]
bool MemoryLimit::evict_one(Database &db) const {
	switch (settings_.policy) {
	case MaxMemoryPolicy::NoEviction: return false;
	case MaxMemoryPolicy::AllKeysLru:
		return db.evict_one(detail::EvictFrom::AllKeys, settings_.samples);
	case MaxMemoryPolicy::VolatileLru:
		return db.evict_one(detail::EvictFrom::Volatile, settings_.samples);
	}
	return false;
}


} // namespace redis