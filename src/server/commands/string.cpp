// String commands: SET, GET, INCR and friends, MSET/MGET, APPEND, STRLEN.
#include "command.hpp"
#include "common/resp/value.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep
#include "common/store/database_fwd.hpp"
#include "common/store/object.hpp"
#include "core/chrono/deadline_timer.hpp"
#include "core/config.hpp"
#include "core/error/failed.hpp"
#include "core/utils/ascii.hpp"
#include "core/utils/checked.hpp"
#include "core/utils/parse_number.hpp"
#include "detail/expire_time.hpp"
#include "server/commands/args.hpp"
#include "server/persistence/append_only_file.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace redis {
using resp::Value;

namespace {
using std::chrono::milliseconds;
using std::chrono::seconds;

struct SetOptions {
	bool is_nx = false, is_xx = false, is_get = false, is_keep_ttl = false;
	std::optional<DeadlineTimer> deadline;
};

/// A SET option that takes an expiry as its next argument, and what that
/// argument means.
struct ExpiryOption {
	std::string_view name;
	detail::ExpireUnit unit;
	detail::ExpireBase base;
};

constexpr std::array EXPIRY_OPTIONS{
	ExpiryOption{.name = "EX",
				 .unit = detail::ExpireUnit::Seconds,
				 .base = detail::ExpireBase::Relative},
	ExpiryOption{.name = "PX",
				 .unit = detail::ExpireUnit::Milliseconds,
				 .base = detail::ExpireBase::Relative},
	ExpiryOption{.name = "EXAT",
				 .unit = detail::ExpireUnit::Seconds,
				 .base = detail::ExpireBase::Absolute},
	ExpiryOption{.name = "PXAT",
				 .unit = detail::ExpireUnit::Milliseconds,
				 .base = detail::ExpireBase::Absolute},
};

/// Why SET's options were refused. What the client is told is chosen where the
/// reply is written, not here.
enum class SetError : std::uint8_t {
	NotInteger,    ///< an expiry that is not a whole number
	Syntax,        ///< an option that does not exist, or one too many
	InvalidExpire, ///< an expiry that is not positive, or overflows
};

/// Applies \p arg if it is one of SET's flags (NX, XX, GET, KEEPTTL) and may
/// be given with the options read so far; \p has_expiry: EX, PX, EXAT or PXAT
/// was. Returns whether it was.
bool apply_flag(SetOptions &opts, std::string_view arg, bool has_expiry) {
	if (iequals(arg, "NX") && !opts.is_xx) opts.is_nx = true;
	else if (iequals(arg, "XX") && !opts.is_nx) opts.is_xx = true;
	else if (iequals(arg, "GET")) opts.is_get = true;
	else if (iequals(arg, "KEEPTTL") && !has_expiry) opts.is_keep_ttl = true;
	else return false;
	return true;
}

/// The expiry option \p arg names; null if none.
const ExpiryOption *find_expiry(std::string_view arg) {
	// An iterator, not a pointer: only libstdc++'s std::array iterator is
	// a raw pointer, and MSVC's STL rejects `const auto *` here.
	// NOLINTNEXTLINE(readability-qualified-auto): see above.
	const auto expiry =
		std::ranges::find_if(EXPIRY_OPTIONS, [arg](const ExpiryOption &option) {
			return iequals(arg, option.name);
		});
	return expiry == EXPIRY_OPTIONS.end() ? nullptr : &*expiry;
}

/// When a key given \p time by the expiry option \p chosen expires.
std::expected<DeadlineTimer, SetError> deadline_of(const ExpiryOption &chosen,
												   std::string_view time) {
	const auto number = parse_integer(time);
	if (!number) REDIS_FAILED(SetError::NotInteger);
	const auto timer =
		*number > 0 ? detail::expire_time(*number, chosen.unit, chosen.base)
					: std::nullopt;
	if (!timer) REDIS_FAILED(SetError::InvalidExpire);
	return *timer;
}

// Parses SET's options. On failure returns why.
//
// As in Redis, an option may be repeated (the last expiry wins) but not
// combined with one it excludes, and the expiry's value is checked only once
// every option has been read: a syntax error anywhere comes first.
std::expected<SetOptions, SetError> parse_set_options(Args args) {
	SetOptions opts;
	// The expiry option given (EX, PX, EXAT or PXAT), and its last value.
	const ExpiryOption *chosen = nullptr;
	std::string_view chosen_time;

	for (size_t i = 3; i < args.size(); ++i) {
		// Looked up before the loop variable moves on to the option's value.
		const std::string_view arg = args[i];
		if (apply_flag(opts, arg, chosen != nullptr)) continue;
		const ExpiryOption *expiry = find_expiry(arg);
		if (expiry == nullptr || opts.is_keep_ttl ||
			(chosen != nullptr && chosen != expiry) || i + 1 >= args.size())
			REDIS_FAILED(SetError::Syntax);
		chosen      = expiry;
		chosen_time = args[++i];
	}

	if (chosen != nullptr) {
		const auto deadline = deadline_of(*chosen, chosen_time);
		if (!deadline) REDIS_FAILED(deadline.error());
		opts.deadline = *deadline;
	}
	return opts;
}

/// The reply to SET options refused for \p error.
Value set_error_reply(SetError error) {
	switch (error) {
	case SetError::NotInteger: return reply::not_integer();
	case SetError::Syntax: return reply::syntax_error();
	case SetError::InvalidExpire:
		return reply::error("ERR invalid expire time in 'set' command");
	}
	REDIS_UNREACHABLE();
}

/// After SET has written \p value at \p key: gives it the TTL \p opts ask
/// for, and logs the deadline.
void set_expiry(CommandContext &ctx, std::string_view key,
				std::string_view value, const SetOptions &opts) {
	// Like Redis, a plain SET discards any previous TTL unless KEEPTTL.
	if (opts.deadline) {
		// A past EXAT or PXAT keeps the key, as Redis does: it goes when it is
		// read or swept (#48). Only the EXPIRE family deletes at once.
		(void)ctx.db.set_expiry(
			key, *opts.deadline, Database::PastDeadline::Keep);
	} else if (!opts.is_keep_ttl) {
		ctx.db.persist(key);
	}

	// EX and PX are relative to now, which a replay does not share: log the
	// deadline itself. NX, XX and GET are dropped; they only decided to get
	// here. A deadline already past is logged as received too: the key stays
	// until it is read or swept, and that logs the DEL.
	if (ctx.aof != nullptr && opts.deadline) {
		const auto at = opts.deadline->since_unix_epoch().count();
		ctx.aof->replace({"SET", key, value, "PXAT", fmt::to_string(at)});
	}
}

Value set(CommandContext &ctx, Args args) {
	const auto opts = parse_set_options(args);
	if (!opts) return set_error_reply(opts.error());

	const std::string_view key = args[1];

	// A plain SET (no NX, XX or GET) overwrites whatever is there, so it does
	// not need to look the key up first; the set() below does the one lookup.
	Value previous = reply::nil(); // the reply of SET ... GET
	if (opts->is_nx || opts->is_xx || opts->is_get) {
		const auto current = ctx.db.find_string(key);
		// SET ... GET must read a string first.
		if (!current && opts->is_get) return reply::wrong_type();
		const bool is_existing = !current || *current != nullptr;

		// With GET, the reply is the previous value (or nil) instead of OK. It
		// is copied now, before the write below replaces what it views.
		if (opts->is_get)
			previous =
				is_existing ? reply::bulk((*current)->string()) : reply::nil();

		if ((opts->is_nx && is_existing) || (opts->is_xx && !is_existing))
			return opts->is_get ? std::move(previous) : reply::nil();
	}

	ctx.db.set(key, String(args[2]));
	set_expiry(ctx, key, args[2], *opts);
	return opts->is_get ? std::move(previous) : reply::ok();
}

Value get(CommandContext &ctx, Args args) {
	const auto value = ctx.db.find_string(args[1]);
	if (!value) return reply::wrong_type();
	if (*value == nullptr) return reply::nil();
	return reply::bulk((*value)->string());
}

// INCR, DECR, INCRBY, DECRBY: the stored string must be an int64, and the
// result must not overflow.
Value increment_by(CommandContext &ctx, std::string_view key, int64_t delta) {
	const auto value = ctx.db.find_string(key);
	if (!value) return reply::wrong_type();

	int64_t current = 0;
	if (*value != nullptr) {
		const auto parsed = parse_integer((*value)->string());
		if (!parsed) return reply::not_integer();
		current = *parsed;
	}

	const Checked<int64_t> sum = Checked<int64_t>(current) + delta;
	if (sum.has_overflow())
		return reply::error("ERR increment or decrement would overflow");
	const int64_t result = sum.value();

	if (*value != nullptr) {
		(*value)->assign_string(fmt::to_string(result));
	} else {
		const fmt::format_int digits(result);
		ctx.db.set(key, String(digits.data(), digits.size()));
	}
	return reply::integer(result);
}

Value incr(CommandContext &ctx, Args args) {
	return increment_by(ctx, args[1], 1);
}

Value decr(CommandContext &ctx, Args args) {
	return increment_by(ctx, args[1], -1);
}

Value incrby(CommandContext &ctx, Args args) {
	const auto delta = parse_integer(args[2]);
	if (!delta) return reply::not_integer();
	return increment_by(ctx, args[1], *delta);
}

Value decrby(CommandContext &ctx, Args args) {
	const auto delta = parse_integer(args[2]);
	if (!delta) return reply::not_integer();
	// Negating INT64_MIN overflows, so it is out of range here.
	const Checked<int64_t> negated = -Checked<int64_t>(*delta);
	if (negated.has_overflow()) return reply::not_integer();
	return increment_by(ctx, args[1], negated.value());
}

Value mset(CommandContext &ctx, Args args) {
	if (args.size() % 2 != 1) return reply::wrong_arity("mset");
	for (size_t i = 1; i < args.size(); i += 2) {
		ctx.db.set(args[i], String(args[i + 1]));
		ctx.db.persist(args[i]);
	}
	return reply::ok();
}

Value mget(CommandContext &ctx, Args args) {
	Value::Array values;
	values.reserve(args.size() - 1);
	for (const std::string_view key : args.subspan(1)) {
		// MGET reports keys of other types as nil instead of failing.
		const auto value = ctx.db.find_string(key);
		values.push_back(value && *value != nullptr
							 ? reply::bulk((*value)->string())
							 : reply::nil());
	}
	return reply::array(std::move(values));
}

Value append(CommandContext &ctx, Args args) {
	const auto value = ctx.db.find_or_create_string(args[1]);
	if (!value) return reply::wrong_type();
	String &string = (*value)->mutable_string();
	string.append(args[2]);
	return reply::integer(static_cast<int64_t>(string.size()));
}

Value strlen(CommandContext &ctx, Args args) {
	const auto value = ctx.db.find_string(args[1]);
	if (!value) return reply::wrong_type();
	return reply::integer(((*value) != nullptr)
							  ? static_cast<int64_t>((*value)->string().size())
							  : 0);
}

constexpr std::array COMMANDS{
	CommandInfo{.name        = "SET",
				.fn          = set,
				.arity       = -3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name = "GET", .fn = get, .arity = 2},
	CommandInfo{.name        = "INCR",
				.fn          = incr,
				.arity       = 2,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name        = "DECR",
				.fn          = decr,
				.arity       = 2,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name        = "INCRBY",
				.fn          = incrby,
				.arity       = 3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name        = "DECRBY",
				.fn          = decrby,
				.arity       = 3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name        = "MSET",
				.fn          = mset,
				.arity       = -3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name = "MGET", .fn = mget, .arity = -2},
	CommandInfo{.name        = "APPEND",
				.fn          = append,
				.arity       = 3,
				.is_write    = true,
				.uses_memory = true},
	CommandInfo{.name = "STRLEN", .fn = strlen, .arity = 2},
};
} // namespace

std::span<const CommandInfo> string_commands() { return COMMANDS; }

} // namespace redis
