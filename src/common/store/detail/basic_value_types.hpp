#pragma once

#ifdef REDIS_KEYSPACE_MAP_ABSL
#include <absl/container/flat_hash_map.h>
#elifndef REDIS_KEYSPACE_MAP_STD
#include <boost/unordered/unordered_flat_map.hpp>
#endif
#include "basic_set.hpp"
#include "basic_simple_dynamic_string.hpp"
#include "core/utils/ring_buffer.hpp"
#include "core/utils/transparent_hash.hpp"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

namespace redis::detail {

/// Which table a set holds: REDIS_SET_TABLE=std|absl|convert|dense|segmented
/// (default segmented, ADR-0016).
#if defined(REDIS_SET_TABLE_ABSL)
inline constexpr SetTable SET_TABLE = SetTable::Flat;
#elif defined(REDIS_SET_TABLE_DENSE)
inline constexpr SetTable SET_TABLE = SetTable::Dense;
#elif defined(REDIS_SET_TABLE_CONVERT)
inline constexpr SetTable SET_TABLE = SetTable::Convert;
#elif defined(REDIS_SET_TABLE_STD)
inline constexpr SetTable SET_TABLE = SetTable::Node;
#else
inline constexpr SetTable SET_TABLE = SetTable::Segmented;
#endif

/**
 * \brief The strings and containers a keyspace stores, for allocator \p
 * Allocator.
 *
 * \p Allocator is any type meeting the standard Allocator requirements; its
 * value type does not matter, since every element and node type is rebound from
 * it.
 */
template <typename Allocator>
struct BasicValueTypes {
	template <typename T>
	using rebound = std::allocator_traits<Allocator>::template rebind_alloc<T>;

	using String =
		std::basic_string<char, std::char_traits<char>, rebound<char>>;
	using List = RingBuffer<String, rebound<String>>;
	/// The members of a set; see BasicSet and SET_TABLE.
	using Set = BasicSet<String, SET_TABLE>;

	template <typename V>
	using StringMap =
		std::unordered_map<String, V, TransparentStringHash, std::equal_to<>,
						   rebound<std::pair<const String, V>>>;

	using Hash = StringMap<String>;

	/// Keys of the keyspace: immutable, one pointer, as Redis's sds.
	using Key = BasicSimpleDynamicString<char, rebound<char>>;

	/**
	 * \brief Keyspace map, selected at configure time with
	 * -DREDIS_KEYSPACE_MAP=absl|boost|std (default absl).
	 *
	 * boost and absl are open-addressing (Swiss-table style): one flat array,
	 * SIMD group probing, no per-entry allocation. References and iterators
	 * are invalidated by any insertion, so callers must not hold an Object* (or
	 * a String*) across a later insert into the same Database. std keeps node
	 * stability and serves as the baseline. Hash values always use the
	 * node-based container; sets choose their table separately (SET_TABLE).
	 */
#ifdef REDIS_KEYSPACE_MAP_ABSL
	template <typename V>
	using KeyMap = absl::flat_hash_map<Key, V, AbslStringHash, std::equal_to<>,
									   rebound<std::pair<const Key, V>>>;
#elifdef REDIS_KEYSPACE_MAP_STD
	template <typename V>
	using KeyMap =
		std::unordered_map<Key, V, TransparentStringHash, std::equal_to<>,
						   rebound<std::pair<const Key, V>>>;
#else
	template <typename V>
	using KeyMap = boost::unordered_flat_map<Key, V, TransparentStringHash,
											 std::equal_to<>,
											 rebound<std::pair<const Key, V>>>;
#endif
};

} // namespace redis::detail
