// Connection and server commands: PING, ECHO, SAVE, BGSAVE, LASTSAVE,
// CONFIG GET, CONFIG SET loglevel and the maxmemory settings.
#include "command.hpp"
#include "common/resp/crlf.hpp"
#include "common/resp/value.hpp"
#include "common/store/allocator.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep
#include "core/config.hpp"
#include "core/logging/lifecycle.hpp"
#include "core/size_units.hpp"
#include "core/utils/ascii.hpp"
#include "core/utils/enum_name.hpp"
#include "core/utils/glob.hpp"
#include "core/utils/parse_number.hpp"
#include "server/commands/args.hpp"
#include "server/log_channels.hpp"
#include "server/memory_limit.hpp"
#include "server/memory_limit_settings.hpp"
#include "server/net/guard.hpp"
#include "server/persistence/append_only_file.hpp"
#include "server/persistence/persist_error.hpp"
#include "server/persistence/snapshot_manager.hpp"
#include "server/stats.hpp"

#include <fmt/base.h>
#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace redis {
using resp::Value;

namespace {
Value ping(CommandContext & /*unused*/, Args args) {
	if (args.size() > 2) return reply::wrong_arity("ping");
	if (args.size() == 1) return reply::simple("PONG");
	return reply::bulk(args[1]);
}

Value echo(CommandContext & /*unused*/, Args args) {
	return reply::bulk(args[1]);
}

// The error reply for a persistence failure: the protocol's "ERR", then the
// sentence. The wording belongs to PersistError; only the prefix is the command
// layer's.
Value reply_failure(const persistence::PersistError &error) {
	return reply::error("ERR {}", error);
}

Value save(CommandContext &ctx, Args /*unused*/) {
	const auto result = ctx.persistence.save(ctx.db);
	return result ? reply::ok() : reply_failure(result.error());
}

Value bgsave(CommandContext &ctx, Args /*unused*/) {
	const auto result = ctx.persistence.background_save(ctx.db);
	return result ? reply::simple("Background saving started")
				  : reply_failure(result.error());
}

/// The last save as LASTSAVE and INFO write it: whole Unix seconds.
int64_t last_save_unix_seconds(const CommandContext &ctx) {
	return std::chrono::floor<std::chrono::seconds>(
			   ctx.persistence.last_snapshot())
		.time_since_epoch()
		.count();
}

Value lastsave(CommandContext &ctx, Args /*unused*/) {
	return reply::integer(last_save_unix_seconds(ctx));
}

Value bgrewriteaof(CommandContext &ctx, Args /*unused*/) {
	if (ctx.aof == nullptr)
		return reply::error("ERR Append only file is not enabled");
	const auto result = ctx.aof->start_rewrite(ctx.db);
	return result
			   ? reply::simple("Background append only file rewriting started")
			   : reply_failure(result.error());
}

Value invalid_config_argument(std::string_view name, std::string_view value) {
	return reply::error("ERR Invalid argument '{}' for CONFIG SET '{}'",
						value,
						ascii_lowered(name));
}

/// A CONFIG SET parameter and the value it is given.
struct ConfigChange {
	std::string_view name;
	std::string_view value;
};

/// \p settings with the change made; nullopt if the value is not valid for
/// it. \pre the change's name is one of the three maxmemory settings.
std::optional<MemoryLimitSettings>
with_memory_setting(MemoryLimitSettings settings, const ConfigChange &change) {
	const auto [name, value] = change;
	if (iequals(name, "maxmemory-policy")) {
		const auto policy = parse_max_memory_policy(ascii_lowered(value));
		if (!policy) return std::nullopt;
		settings.policy = *policy;
		return settings;
	}
	const auto number = parse_integer(value);
	if (!number || *number < 0) return std::nullopt;
	if (iequals(name, "maxmemory")) {
		settings.max_bytes = static_cast<std::size_t>(*number);
	} else {
		if (*number == 0) return std::nullopt;
		settings.samples = static_cast<std::size_t>(*number);
	}
	return settings;
}

bool is_memory_setting(std::string_view name) {
	return iequals(name, "maxmemory") || iequals(name, "maxmemory-policy") ||
		   iequals(name, "maxmemory-samples");
}

// CONFIG SET maxmemory | maxmemory-policy | maxmemory-samples <value>.
Value config_set_memory(CommandContext &ctx, std::string_view name,
						std::string_view value) {
	if (ctx.memory == nullptr)
		return reply::error("ERR Unsupported CONFIG parameter: {}", name);
	const auto settings = with_memory_setting(ctx.memory->settings(),
											  {.name = name, .value = value});
	if (!settings) return invalid_config_argument(name, value);
	ctx.memory->configure(*settings, ctx.db);
	logging::logger_for(logging::channel::server)
		.warn("{} changed to {} by CONFIG SET", ascii_lowered(name), value);
	return reply::ok();
}

// CONFIG SET <name> <value>: the log level, to look closer at a running server
// without losing its state, and the memory limit.
Value config_set(CommandContext &ctx, Args args) {
	if (!ctx.is_config_set_enabled) {
		return reply::error("ERR CONFIG SET is disabled; start the server with "
							"--enable-config-set to allow it");
	}
	if (is_memory_setting(args[2]))
		return config_set_memory(ctx, args[2], args[3]);
	if (!iequals(args[2], "loglevel"))
		return reply::error("ERR Unsupported CONFIG parameter: {}", args[2]);
	if (!logging::set_level(args[3]))
		return invalid_config_argument(args[2], args[3]);
	// Warn, so the change is on record at any level short of error.
	logging::logger_for(logging::channel::server)
		.warn("Log level changed to {} by CONFIG SET", logging::level());
	return reply::ok();
}

using ConfigParameter = std::pair<std::string_view, std::string_view>;

/// The name and value of every parameter whose name \p pattern matches.
Value::Array matching_parameters(std::span<const ConfigParameter> parameters,
								 std::string_view pattern) {
	size_t matches = 0;
	for (const auto &[name, value] : parameters)
		if (is_glob_match(pattern, name)) ++matches;

	Value::Array found;
	found.reserve(matches * 2);
	for (const auto &[name, value] : parameters) {
		if (!is_glob_match(pattern, name)) continue;
		found.push_back(reply::bulk(name));
		found.push_back(reply::bulk(value));
	}
	return found;
}

// CONFIG GET <pattern>: read-only view of the settings clients commonly probe
// (redis-benchmark asks for "save" and "appendonly" on startup).
Value config_get(const CommandContext &ctx, std::string_view pattern) {
	// Views, except for the two path parts, which have to live somewhere.
	const std::string filename = ctx.persistence.file().filename().string();
	const std::string dir      = ctx.persistence.file().parent_path().string();
	const MemoryLimitSettings memory =
		ctx.memory != nullptr ? ctx.memory->settings() : MemoryLimitSettings{};
	const std::string max_bytes = fmt::format("{}", memory.max_bytes);
	const std::string samples   = fmt::format("{}", memory.samples);
	const std::array parameters{
		ConfigParameter{"appendonly", ctx.aof != nullptr ? "yes" : "no"},
		ConfigParameter{"appendfsync",
						enum_name(ctx.aof != nullptr ? ctx.aof->fsync_policy()
													 : AofConfig{}.fsync)},
		ConfigParameter{"dbfilename", filename},
		ConfigParameter{"dir", dir},
		ConfigParameter{"loglevel", logging::level()},
		ConfigParameter{"maxmemory", max_bytes},
		ConfigParameter{"maxmemory-policy", format_as(memory.policy)},
		ConfigParameter{"maxmemory-samples", samples},
		ConfigParameter{"save", ""},
	};
	return reply::array(matching_parameters(parameters, pattern));
}

// CONFIG GET <pattern> or CONFIG SET <parameter> <value>.
Value config(CommandContext &ctx, Args args) {
	if (iequals(args[1], "SET") && args.size() == 4)
		return config_set(ctx, args);
	if (!iequals(args[1], "GET") || args.size() != 3) {
		return reply::error(
			"ERR CONFIG supports only 'CONFIG GET <pattern>' and "
			"'CONFIG SET <parameter> <value>'");
	}
	return config_get(ctx, args[2]);
}

/// "1.50M" for 1572864, as Redis writes used_memory_human.
std::string human_bytes(size_t bytes) {
	constexpr std::array<char, 4> UNITS{'K', 'M', 'G', 'T'};
	constexpr auto STEP = static_cast<double>(KiB);
	if (bytes < KiB) return fmt::format("{}B", bytes);
	auto value = static_cast<double>(bytes);
	for (const char unit : UNITS) {
		value /= STEP;
		if (value < STEP || unit == UNITS.back())
			return fmt::format("{:.2f}{}", value, unit);
	}
	REDIS_UNREACHABLE();
}

/// Whether INFO's argument \p name asks for \p section. "default" asks for
/// the sections that are not long or costly, as in Redis; "all" and
/// "everything" ask for every one.
bool names_section(std::string_view name, std::string_view section,
				   bool is_in_default) {
	if (iequals(name, section)) return true;
	if (iequals(name, "default")) return is_in_default;
	return iequals(name, "all") || iequals(name, "everything");
}

/// Whether INFO's arguments ask for \p section; no argument at all is
/// "default".
bool wants_section(Args args, std::string_view section, bool is_in_default) {
	if (args.size() == 1) return is_in_default;
	return std::ranges::any_of(args.subspan(1), [&](std::string_view name) {
		return names_section(name, section, is_in_default);
	});
}

/// Starts the "# Title" block of \p title in \p text.
void begin_section(std::string &text, std::string_view title) {
	fmt::format_to(std::back_inserter(text),
				   "{}# {}\r\n",
				   text.empty() ? "" : resp::CRLF,
				   title);
}

void write_server(std::string &text, CommandContext &ctx) {
	if (ctx.stats != nullptr)
		fmt::format_to(std::back_inserter(text),
					   "uptime_in_seconds:{}\r\n",
					   ctx.stats->uptime().count());
}

void write_clients(std::string &text, CommandContext &ctx) {
	if (ctx.guard != nullptr)
		fmt::format_to(std::back_inserter(text),
					   "connected_clients:{}\r\nmaxclients:{}\r\n",
					   ctx.guard->clients(),
					   ctx.guard->limits().max_clients);
}

void write_memory(std::string &text, CommandContext &ctx) {
	const auto used = ctx.memory != nullptr ? ctx.memory->used_bytes()
											: DefaultAllocator::bytes_in_use();
	const MemoryLimitSettings limit =
		ctx.memory != nullptr ? ctx.memory->settings() : MemoryLimitSettings{};
	fmt::format_to(std::back_inserter(text),
				   "used_memory:{}\r\nused_memory_human:{}\r\n"
				   "maxmemory:{}\r\nmaxmemory_human:{}\r\n"
				   "maxmemory_policy:{}\r\n",
				   used,
				   human_bytes(used),
				   limit.max_bytes,
				   human_bytes(limit.max_bytes),
				   format_as(limit.policy));
}

void write_stats(std::string &text, CommandContext &ctx) {
	if (ctx.guard != nullptr) {
		const auto rejected = ctx.guard->count(Violation::TooManyClients);
		fmt::format_to(std::back_inserter(text),
					   "total_connections_received:{}\r\n"
					   "rejected_connections:{}\r\n",
					   ctx.guard->admitted() + rejected,
					   rejected);
	}
	if (ctx.stats != nullptr)
		fmt::format_to(std::back_inserter(text),
					   "total_commands_processed:{}\r\n"
					   "instantaneous_ops_per_sec:{}\r\n",
					   ctx.stats->commands_processed(),
					   ctx.stats->ops_per_sec());
	fmt::format_to(std::back_inserter(text),
				   "expired_keys:{}\r\n"
				   "evicted_keys:{}\r\n"
				   "keyspace_hits:{}\r\n"
				   "keyspace_misses:{}\r\n",
				   ctx.db.expired_keys(),
				   ctx.db.evicted_keys(),
				   ctx.db.keyspace_hits(),
				   ctx.db.keyspace_misses());
}

void write_commandstats(std::string &text, CommandContext &ctx) {
	if (ctx.stats == nullptr) return;
	using Microseconds = std::chrono::duration<double, std::micro>;
	for (const auto &[name, stat] : ctx.stats->by_command()) {
		const double usec = Microseconds{stat.total}.count();
		fmt::format_to(std::back_inserter(text),
					   "cmdstat_{}:calls={},usec={:.0f},"
					   "usec_per_call={:.2f}\r\n",
					   ascii_lowered(name),
					   stat.calls,
					   usec,
					   usec / static_cast<double>(stat.calls));
	}
}

void write_persistence(std::string &text, CommandContext &ctx) {
	fmt::format_to(std::back_inserter(text),
				   "rdb_bgsave_in_progress:{}\r\n"
				   "rdb_last_save_time:{}\r\n"
				   "aof_enabled:{}\r\n",
				   ctx.persistence.is_background_save_in_progress() ? 1 : 0,
				   last_save_unix_seconds(ctx),
				   ctx.aof != nullptr ? 1 : 0);
	if (ctx.aof != nullptr)
		fmt::format_to(std::back_inserter(text),
					   "aof_rewrite_in_progress:{}\r\n"
					   "aof_fsync_policy:{}\r\n",
					   ctx.aof->is_rewrite_in_progress() ? 1 : 0,
					   enum_name(ctx.aof->fsync_policy()));
}

void write_keyspace(std::string &text, CommandContext &ctx) {
	if (ctx.db.size() > 0)
		fmt::format_to(std::back_inserter(text),
					   "db0:keys={},expires={}\r\n",
					   ctx.db.size(),
					   ctx.db.expiring());
}

/// One of INFO's sections: its name as asked for, its "# Title", whether
/// "default" includes it, and what writes its fields.
struct InfoSection {
	std::string_view name;
	std::string_view title;
	bool is_in_default;
	void (*write)(std::string &, CommandContext &);
};

constexpr std::array INFO_SECTIONS{
	InfoSection{.name          = "server",
				.title         = "Server",
				.is_in_default = true,
				.write         = write_server},
	InfoSection{.name          = "clients",
				.title         = "Clients",
				.is_in_default = true,
				.write         = write_clients},
	InfoSection{.name          = "memory",
				.title         = "Memory",
				.is_in_default = true,
				.write         = write_memory},
	InfoSection{.name          = "stats",
				.title         = "Stats",
				.is_in_default = true,
				.write         = write_stats},
	InfoSection{.name          = "commandstats",
				.title         = "Commandstats",
				.is_in_default = false,
				.write         = write_commandstats},
	InfoSection{.name          = "persistence",
				.title         = "Persistence",
				.is_in_default = true,
				.write         = write_persistence},
	InfoSection{.name          = "keyspace",
				.title         = "Keyspace",
				.is_in_default = true,
				.write         = write_keyspace},
};

// INFO [section ...]: "# Name" blocks of "field:value" lines, as Redis writes
// them. Sections whose source is missing (no stats, no network) are left empty
// of those fields. An unknown section yields an empty reply, as in Redis.
Value info(CommandContext &ctx, Args args) {
	// The default sections come to about 650 bytes: one allocation for them.
	// "commandstats" (about 80 bytes a command) may still grow it.
	constexpr size_t TYPICAL_REPLY_BYTES = 1024;
	std::string text;
	text.reserve(TYPICAL_REPLY_BYTES);
	for (const InfoSection &section : INFO_SECTIONS) {
		if (!wants_section(args, section.name, section.is_in_default)) continue;
		begin_section(text, section.title);
		section.write(text, ctx);
	}
	return reply::bulk(text);
}

constexpr std::array COMMANDS{
	CommandInfo{.name = "INFO", .fn = info, .arity = -1},
	CommandInfo{.name = "PING", .fn = ping, .arity = -1},
	CommandInfo{.name = "ECHO", .fn = echo, .arity = 2},
	CommandInfo{.name = "SAVE", .fn = save, .arity = 1},
	CommandInfo{.name = "BGSAVE", .fn = bgsave, .arity = 1},
	CommandInfo{.name = "LASTSAVE", .fn = lastsave, .arity = 1},
	CommandInfo{.name = "BGREWRITEAOF", .fn = bgrewriteaof, .arity = 1},
	CommandInfo{.name = "CONFIG", .fn = config, .arity = -2},
};
} // namespace

std::span<const CommandInfo> server_commands() { return COMMANDS; }

} // namespace redis
