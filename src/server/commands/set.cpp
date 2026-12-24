// Set commands: SADD, SREM, SCARD, SMEMBERS, SISMEMBER, SINTER, SPOP.
#include "command.hpp"
#include "common/resp/value.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep
#include "common/store/object.hpp"
#include "server/commands/args.hpp"
#include "server/persistence/append_only_file.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <version> // IWYU pragma: keep

namespace redis {
using resp::Value;

namespace {
Value sadd(CommandContext &ctx, Args args) {
	const auto set = ctx.db.find_or_create<Set>(args[1]);
	if (!set) return reply::wrong_type();
	int64_t added = 0;
	for (const std::string_view member : args.subspan(2))
		added += (*set)->add(member) ? 1 : 0;
	return reply::integer(added);
}

Value srem(CommandContext &ctx, Args args) {
	const std::string_view key = args[1];
	const auto set             = ctx.db.find_as<Set>(key);
	if (!set) return reply::wrong_type();
	if (*set == nullptr) return reply::integer(0);

	int64_t removed = 0;
	for (const std::string_view member : args.subspan(2))
		removed += static_cast<int64_t>((*set)->erase(member));
	ctx.db.erase_if_empty(key);
	return reply::integer(removed);
}

Value scard(CommandContext &ctx, Args args) {
	const auto set = ctx.db.find_as<Set>(args[1]);
	if (!set) return reply::wrong_type();
	return reply::integer(
		((*set) != nullptr) ? static_cast<int64_t>((*set)->size()) : 0);
}

Value smembers(CommandContext &ctx, Args args) {
	const auto set = ctx.db.find_as<Set>(args[1]);
	if (!set) return reply::wrong_type();
	if (*set == nullptr) return reply::array({});
	Value::Array members;
	members.reserve((*set)->size());
	(*set)->for_each(
		[&](const auto &member) { members.push_back(reply::bulk(member)); });
	return reply::array(std::move(members));
}

Value sismember(CommandContext &ctx, Args args) {
	const auto set = ctx.db.find_as<Set>(args[1]);
	if (!set) return reply::wrong_type();
	return reply::integer(((*set) != nullptr) && (*set)->contains(args[2]) ? 1
																		   : 0);
}

Value sinter(CommandContext &ctx, Args args) {
	std::vector<const Set *> sets;
	sets.reserve(args.size() - 1);
	bool has_missing = false;
	for (const std::string_view key : args.subspan(1)) {
		const auto set = ctx.db.find_as<Set>(key);
		// Every key is type-checked, as in Redis: a wrong type after a missing
		// key is still an error.
		if (!set) return reply::wrong_type();
		if (*set == nullptr) has_missing = true;
		else sets.push_back(*set);
	}
	// A missing key is an empty set, so the intersection is empty.
	if (has_missing) return reply::array({});

	// Probe from the smallest set: O(min size * number of sets). The array
	// header needs the count, so the members are collected before they are
	// written.
	std::ranges::sort(sets, {}, &Set::size);
	std::vector<std::string_view> result;
	const auto is_in_all = [&](std::string_view member) {
		return std::all_of(sets.begin() + 1, sets.end(), [&](const Set *s) {
			return s->contains(member);
		});
	};
	sets.front()->for_each([&](const auto &member) {
		if (is_in_all(member)) result.emplace_back(member);
	});
	Value::Array members;
	members.reserve(result.size());
	for (const std::string_view member : result)
		members.push_back(reply::bulk(member));
	return reply::array(std::move(members));
}

/// SPOP's work on a set that exists: takes members at random and keeps them
/// for the append-only file, if there is one.
class RandomPop {
public:
	RandomPop(Set &set, bool is_logged) : set_(&set), is_logged_(is_logged) {}

	/// Replies with one member at random, and removes it.
	Value one() {
		const auto member = set_->take_random();
		if (is_logged_) popped_.emplace_back(std::string_view(member));
		return reply::bulk(member);
	}

	/// Replies with up to \p count members at random, as an array, and removes
	/// them.
	Value up_to(int64_t count) {
		const auto n =
			std::min<size_t>(static_cast<size_t>(count), set_->size());
		Value::Array members;
		members.reserve(n);
		for (size_t i = 0; i < n; ++i) members.push_back(one());
		return reply::array(std::move(members));
	}

	/// The members removed, if they were kept.
	[[nodiscard]]
	const std::vector<std::string> &popped() const noexcept {
		return popped_;
	}

private:
	Set *set_;
	bool is_logged_;
	std::vector<std::string> popped_;
};

// SPOP key [count]
Value spop(CommandContext &ctx, Args args) {
	if (args.size() > 3) return reply::wrong_arity("spop");
	const auto parsed = optional_count(args, 2);
	if (!parsed) return parsed.error();
	const std::optional<int64_t> count = *parsed;

	const std::string_view key = args[1];
	const auto set             = ctx.db.find_as<Set>(key);
	if (!set) return reply::wrong_type();
	if (*set == nullptr) return count ? reply::array({}) : reply::nil();

	// The choice is random, so a replay of SPOP would pop other members: the
	// append-only file gets the members that were popped, as SREM.
	RandomPop pop(**set, ctx.aof != nullptr);
	Value result = count ? pop.up_to(*count) : pop.one();
	ctx.db.erase_if_empty(key);

	if (!pop.popped().empty() && ctx.aof != nullptr) {
		std::vector<std::string_view> srem{"SREM", key};
		srem.insert(srem.end(), pop.popped().begin(), pop.popped().end());
		ctx.aof->replace(srem);
	}
	return result;
}

constexpr std::array COMMANDS{
	CommandInfo{.name        = "SADD",
				.fn          = sadd,
				.arity       = -3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name = "SREM", .fn = srem, .arity = -3, .is_write = true},
	CommandInfo{.name = "SCARD", .fn = scard, .arity = 2},
	CommandInfo{.name = "SMEMBERS", .fn = smembers, .arity = 2},
	CommandInfo{.name = "SISMEMBER", .fn = sismember, .arity = 3},
	CommandInfo{.name = "SINTER", .fn = sinter, .arity = -2},
	CommandInfo{.name = "SPOP", .fn = spop, .arity = -2, .is_write = true},
};
} // namespace

std::span<const CommandInfo> set_commands() { return COMMANDS; }

} // namespace redis
