// List commands: LPUSH, RPUSH, LPOP, RPOP, LLEN, LRANGE, LINDEX.
#include "command.hpp"
#include "common/resp/value.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep
#include "common/store/object.hpp"
#include "core/config.hpp"
#include "core/utils/parse_number.hpp"
#include "server/commands/args.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace redis {
using resp::Value;

namespace {
enum class End : bool { Head, Tail };

template <End Where>
Value push(CommandContext &ctx, Args args) {
	const auto list = ctx.db.find_or_create<List>(args[1]);
	if (!list) return reply::wrong_type();
	for (const std::string_view element : args.subspan(2))
		if constexpr (Where == End::Head) (*list)->emplace_front(element);
		else (*list)->emplace_back(element);
	return reply::integer(static_cast<int64_t>((*list)->size()));
}

/// Replies with the element at \p Where, then drops it.
template <End Where>
Value take_one(List &list) {
	if constexpr (Where == End::Head) {
		Value element = reply::bulk(list.front());
		list.pop_front();
		return element;
	} else {
		Value element = reply::bulk(list.back());
		list.pop_back();
		return element;
	}
}

/// Replies with up to \p count elements from \p Where, as an array, and drops
/// them.
template <End Where>
Value take_up_to(List &list, int64_t count) {
	const auto n = std::min<size_t>(static_cast<size_t>(count), list.size());
	Value::Array popped;
	popped.reserve(n);
	for (size_t i = 0; i < n; ++i) popped.push_back(take_one<Where>(list));
	return reply::array(std::move(popped));
}

// LPOP key [count] / RPOP key [count]. Without a count the reply is one
// element; with one it is an array of up to count elements.
template <End Where>
Value pop(CommandContext &ctx, Args args) {
	if (args.size() > 3)
		return reply::wrong_arity(Where == End::Head ? "lpop" : "rpop");

	const auto parsed = optional_count(args, 2);
	if (!parsed) return parsed.error();
	const std::optional<int64_t> count = *parsed;

	const std::string_view key = args[1];
	const auto list            = ctx.db.find_as<List>(key);
	if (!list) return reply::wrong_type();
	if (*list == nullptr) {
		// With a count the reply is an array, so its nil is the null array.
		return count ? reply::nil_array() : reply::nil();
	}

	Value result =
		count ? take_up_to<Where>(**list, *count) : take_one<Where>(**list);
	ctx.db.erase_if_empty(key);
	return result;
}

Value llen(CommandContext &ctx, Args args) {
	const auto list = ctx.db.find_as<List>(args[1]);
	if (!list) return reply::wrong_type();
	return reply::integer(
		((*list) != nullptr) ? static_cast<int64_t>((*list)->size()) : 0);
}

// Converts a Redis list index (negative counts from the tail) to an offset.
REDIS_ATTRIBUTE(const, hot) int64_t normalize_index(int64_t index,
													int64_t size) {
	return index < 0 ? index + size : index;
}

Value lrange(CommandContext &ctx, Args args) {
	const auto start_arg = parse_integer(args[2]);
	const auto stop_arg  = parse_integer(args[3]);
	if (!start_arg || !stop_arg) return reply::not_integer();

	const auto list = ctx.db.find_as<List>(args[1]);
	if (!list) return reply::wrong_type();
	if (*list == nullptr) return reply::array({});

	const auto size  = static_cast<int64_t>((*list)->size());
	const auto start = std::max<int64_t>(normalize_index(*start_arg, size), 0);
	const auto stop  = std::min(normalize_index(*stop_arg, size), size - 1);
	if (start > stop) return reply::array({});

	Value::Array range;
	range.reserve(static_cast<size_t>(stop - start + 1));
	for (auto i = start; i <= stop; ++i)
		range.push_back(reply::bulk((**list)[static_cast<size_t>(i)]));
	return reply::array(std::move(range));
}

Value lindex(CommandContext &ctx, Args args) {
	// The key before the index, as in Redis: a missing key is nil and a wrong
	// type an error whatever the index says.
	const auto list = ctx.db.find_as<List>(args[1]);
	if (!list) return reply::wrong_type();
	if (*list == nullptr) return reply::nil();

	const auto index_arg = parse_integer(args[2]);
	if (!index_arg) return reply::not_integer();

	const auto size  = static_cast<int64_t>((*list)->size());
	const auto index = normalize_index(*index_arg, size);
	if (index < 0 || index >= size) return reply::nil();
	return reply::bulk((**list)[static_cast<size_t>(index)]);
}

constexpr std::array COMMANDS{
	CommandInfo{.name        = "LPUSH",
				.fn          = push<End::Head>,
				.arity       = -3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name        = "RPUSH",
				.fn          = push<End::Tail>,
				.arity       = -3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{
		.name = "LPOP", .fn = pop<End::Head>, .arity = -2, .is_write = true},
	CommandInfo{
		.name = "RPOP", .fn = pop<End::Tail>, .arity = -2, .is_write = true},
	CommandInfo{.name = "LLEN", .fn = llen, .arity = 2},
	CommandInfo{.name = "LRANGE", .fn = lrange, .arity = 4},
	CommandInfo{.name = "LINDEX", .fn = lindex, .arity = 3},
};
} // namespace

std::span<const CommandInfo> list_commands() { return COMMANDS; }

} // namespace redis
