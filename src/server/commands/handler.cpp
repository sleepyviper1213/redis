#include "handler.hpp"

#include "command.hpp"
#include "common/resp/value.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep (ctx.db.claim_owner())
#include "core/chrono/tick_timer.hpp"
#include "core/utils/scope_guard.hpp"
#include "server/commands/args.hpp"
#include "server/diagnostics/current_command.hpp"
#include "server/log_channels.hpp"
#include "server/memory_limit.hpp"
#include "server/persistence/append_only_file.hpp"
#include "server/stats.hpp"

#include <fmt/base.h>
#include <fmt/ranges.h> // IWYU pragma: keep (fmt::join / range formatting)
#include <spdlog/logger.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace redis {
namespace {
spdlog::logger &log() {
	return logging::logger_for(logging::channel::commands);
}

/// How a command ended, as its trace line says (DX-115).
enum class Outcome : uint8_t {
	Ok,       ///< ran and replied
	Error,    ///< ran and replied with an error, or ran out of memory
	Rejected, ///< not run: unknown, wrong arity, refused for memory
};

std::string_view format_as(Outcome outcome) noexcept {
	switch (outcome) {
	case Outcome::Ok: return "ok";
	case Outcome::Error: return "error";
	case Outcome::Rejected: return "rejected";
	}
	return "?";
}

/// \p has_run: a command was found and started. \p is_out_of_memory: it threw
/// bad_alloc, which leaves no name either, since the dispatch did not return;
/// it may have run part-way, so it is an error, not a rejection.
Outcome outcome_of(bool has_run, bool has_failed,
				   bool is_out_of_memory) noexcept {
	if (is_out_of_memory) return Outcome::Error;
	if (!has_run) return Outcome::Rejected;
	return has_failed ? Outcome::Error : Outcome::Ok;
}

/// The name a trace line may print: the table's spelling, or "?" for a name
/// not in the table, which is the client's own bytes (DX-115).
std::string_view traced_name(std::string_view table_name) noexcept {
	return table_name.empty() ? std::string_view{"?"} : table_name;
}

/// Who sent the command, for its trace lines: the session's label, or "-"
/// without a client (AOF replay, a bare context).
std::string_view traced_client(const CommandContext &ctx) noexcept {
	return ctx.client.empty() ? std::string_view{"-"} : ctx.client;
}

/// This command's number among the client's, 0 without a client.
std::uint64_t traced_sequence(const CommandContext &ctx) noexcept {
	return ctx.commands_seen != nullptr ? *ctx.commands_seen : 0;
}
} // namespace

using resp::Value;

CommandHandler::CommandHandler()
	: CommandHandler(std::span<const CommandInfo>{}) {}

CommandHandler::CommandHandler(std::span<const CommandInfo> extra) {
	for (const auto family : {string_commands(),
							  keyspace_commands(),
							  list_commands(),
							  set_commands(),
							  hash_commands(),
							  server_commands(),
							  extra})
		for (const CommandInfo &info : family)
			commands_.insert_or_assign(std::string(info.name), info);
}

namespace {
// Longer than any command name: a longer one cannot match, so it is not
// looked up at all.
constexpr size_t MAX_COMMAND_NAME = 32;

// Upper-cases an ASCII command name into `buf`, so the lookup needs no
// allocation. Returns an empty view (which matches no command) when the name
// does not fit.
std::string_view upper_name(std::string_view name,
							std::array<char, MAX_COMMAND_NAME> &buf) {
	if (name.size() > buf.size()) return {};
	std::ranges::transform(name, buf.begin(), [](char c) {
		return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
	});
	return {buf.data(), name.size()};
}

/// Redis' wording for a name not in the table: the name, then the first
/// arguments, each quoted and followed by a space, until 128 bytes of them have
/// been echoed.
Value unknown_command(Args args) {
	constexpr size_t MAX_ECHOED = 128;
	std::string echoed;
	for (const std::string_view arg : args.subspan(1)) {
		if (echoed.size() >= MAX_ECHOED) break;
		fmt::format_to(std::back_inserter(echoed),
					   "'{}' ",
					   arg.substr(0, MAX_ECHOED - echoed.size()));
	}
	return reply::error(
		"ERR unknown command '{}', with args beginning with: {}",
		args[0].substr(0, MAX_ECHOED),
		echoed);
}

/// The reply to a request that is not a non-empty array of bulk strings.
Value empty_request() {
	return reply::error(
		"ERR Protocol error: expected a non-empty array of bulk strings");
}

/// Redis' wording for a command refused because memory is over maxmemory.
Value over_maxmemory() {
	return reply::error(
		"OOM command not allowed when used memory > 'maxmemory'.");
}

bool is_arity_ok(const CommandInfo &info, size_t arg_count) noexcept {
	const auto argc = static_cast<int>(arg_count);
	return info.arity >= 0 ? argc == info.arity : argc >= -info.arity;
}

/// Whether \p info needs memory that cannot be made: then it is not run.
bool is_refused_for_memory(CommandContext &ctx, const CommandInfo &info) {
	return info.uses_memory && ctx.memory != nullptr &&
		   ctx.memory->make_room(ctx.db) == MemoryLimit::Room::Refused;
}

/// Answers a request whose command ran out of memory. The command may have
/// changed part of what it was asked to (an MSET, say), and formatting its
/// reply may have added part of it to \p out. Only the reply can be taken back:
/// answer this request with an error, so the client and the rest of its
/// pipeline stay in step, instead of ending the connection. Not formatted:
/// that allocates and would throw bad_alloc again.
void answer_out_of_memory(std::string &out, size_t reply_start, Args args) {
	out.resize(reply_start);
	out += "-OOM command not allowed: out of memory\r\n";
	log().error("Out of memory running '{}'",
				args.empty() ? std::string_view{} : args[0]);
}

} // namespace

std::string CommandHandler::execute(CommandContext &ctx,
									const Value &request) const {
	std::string out;
	execute(ctx, request, out);
	return out;
}

void CommandHandler::execute(CommandContext &ctx, const Value &request,
							 std::string &out) const {
	std::vector<std::string_view> args;
	// Not Value::is_string(): a null Value holds an empty string too.
	const bool is_well_formed =
		request.is_array() &&
		std::ranges::all_of(request.as_array(), [](const Value &arg) {
			return arg.is_bulk_string() || arg.is_simple_string();
		});
	if (is_well_formed)
		for (const Value &arg : request.as_array())
			args.push_back(arg.as_string());
	execute(ctx, args, out);
}

Value CommandHandler::run_command(CommandContext &ctx, const CommandInfo &info,
								  Args args) {
	// Its start also tells the watchdog how long the command has been running.
	const TickTimer timer;
	// For a crash report and the watchdog: which command is running.
	diagnostics::set_current_command(
		info.name, args.size(), timer.started_at());
	const ScopeGuard clear_on_exit{&diagnostics::clear_current_command};
	log().trace("{} #{} {} {}",
				traced_client(ctx),
				traced_sequence(ctx),
				info.name,
				args.size());
	if (ctx.stats == nullptr) return info.fn(ctx, args);
	Value result = info.fn(ctx, args);
	ctx.stats->command_ran({}, info.name, timer.elapsed());
	return result;
}

/// A write that failed changed nothing, so there is nothing to replay. One
/// that "succeeded" without changing anything (DEL of a missing key) is logged
/// anyway: replaying it is harmless, and telling the two apart would need
/// every command to report it.
void CommandHandler::log_to_aof(CommandContext &ctx, const CommandInfo *ran,
								bool has_failed, Args args) {
	if (ctx.aof == nullptr) return;
	ctx.aof->command_ran(
		{}, ctx.db, ran != nullptr && ran->is_write && !has_failed, args);
}

CommandHandler::Dispatched CommandHandler::dispatch(CommandContext &ctx,
													Args args) const {
	if (args.empty())
		return {.reply = empty_request(), .ran = nullptr, .name = {}};

	std::array<char, MAX_COMMAND_NAME> name_buf{};

	const auto it = commands_.find(upper_name(args[0], name_buf));
	if (it == commands_.end()) {
		return {.reply = unknown_command(args),
				.ran   = nullptr,
				// Not the client's spelling: an unknown name is client data.
				.name = {}};
	}

	const CommandInfo &info = it->second;
	if (!is_arity_ok(info, args.size())) {
		return {.reply = reply::wrong_arity(info.name),
				.ran   = nullptr,
				.name  = info.name};
	}
	// Debug builds: the thread that runs commands owns the keyspace.
	ctx.db.claim_owner();
	if (is_refused_for_memory(ctx, info)) {
		// Not run, so not logged; any keys evicted on the way are logged as
		// DEL all the same.
		return {.reply = over_maxmemory(), .ran = nullptr, .name = info.name};
	}
	return {
		.reply = run_command(ctx, info, args), .ran = &info, .name = info.name};
}

void CommandHandler::execute(CommandContext &ctx, Args args,
							 std::string &out) const {
	// Numbered before it runs, so its two trace lines share the number.
	if (ctx.commands_seen != nullptr) ++*ctx.commands_seen;
	const TickTimer took;

	if (ctx.aof != nullptr) ctx.aof->command_starting({});
	const size_t reply_start = out.size();
	const CommandInfo *ran   = nullptr;
	bool has_failed          = false;
	bool is_out_of_memory    = false;
	std::string_view name;
	try {
		const Dispatched dispatched = dispatch(ctx, args);
		fmt::format_to(std::back_inserter(out), "{:e}", dispatched.reply);
		ran        = dispatched.ran;
		name       = dispatched.name;
		has_failed = dispatched.reply.is_error();
	} catch (const std::bad_alloc &) {
		is_out_of_memory = true;
		answer_out_of_memory(out, reply_start, args);
	}

	log_to_aof(ctx, ran, has_failed, args);

	// Only the command's name and size, never its arguments or reply: those are
	// the clients' data (keys, values, and anything else they send), and a log
	// file is read and kept by other people.
	log().trace("{} #{} {} {} {}B {}us",
				traced_client(ctx),
				traced_sequence(ctx),
				traced_name(name),
				outcome_of(ran != nullptr, has_failed, is_out_of_memory),
				out.size() - reply_start,
				took.elapsed<std::chrono::microseconds>().count());
}

} // namespace redis
