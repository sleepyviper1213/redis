#pragma once
// The maxmemory settings alone, for configuration (ServerConfig, the options);
// MemoryLimit, which applies them to the keyspace, is in memory_limit.hpp.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace redis {

/// What the server does when a command would grow the keyspace past
/// maxmemory (FR-025, DX-101).
enum class MaxMemoryPolicy : uint8_t {
	NoEviction, ///< refuse the command
	AllKeysLru, ///< evict any key, least recently used first (sampled)
	VolatileLru ///< evict only keys with a deadline, least recently used first
};

/// The policies by their Redis names, as the options and CONFIG take them.
inline constexpr std::array<std::pair<std::string_view, MaxMemoryPolicy>, 3>
	MAX_MEMORY_POLICY_NAMES{{
		{"noeviction", MaxMemoryPolicy::NoEviction},
		{"allkeys-lru", MaxMemoryPolicy::AllKeysLru},
		{"volatile-lru", MaxMemoryPolicy::VolatileLru},
	}};

[[nodiscard]]
constexpr std::string_view format_as(MaxMemoryPolicy policy) noexcept {
	for (const auto &[name, value] : MAX_MEMORY_POLICY_NAMES)
		if (value == policy) return name;
	return "unknown";
}

/// The policy named \p name, matched exactly (Redis names are lower case).
[[nodiscard("nullopt is the only sign the name is unknown")]]
constexpr std::optional<MaxMemoryPolicy>
parse_max_memory_policy(std::string_view name) noexcept {
	for (const auto &[candidate, value] : MAX_MEMORY_POLICY_NAMES)
		if (candidate == name) return value;
	return std::nullopt;
}

/// Keys looked at per eviction unless --maxmemory-samples says otherwise:
/// Redis' default.
inline constexpr std::size_t DEFAULT_MAXMEMORY_SAMPLES = 5;

/// --maxmemory, --maxmemory-policy, --maxmemory-samples (DX-102).
struct MemoryLimitSettings {
	/// Bytes the keyspace may use; 0 for no limit.
	std::size_t max_bytes = 0;
	/// What to do when over max_bytes: refuse writes or evict keys.
	MaxMemoryPolicy policy = MaxMemoryPolicy::NoEviction;
	/// Keys looked at per eviction; at least 1.
	std::size_t samples = DEFAULT_MAXMEMORY_SAMPLES;
};

} // namespace redis
