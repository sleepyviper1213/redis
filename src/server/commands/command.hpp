#pragma once
#include "args.hpp"
#include "common/resp/value.hpp"
#include "common/store/database_fwd.hpp"

#include <fmt/format.h>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace redis {
class SnapshotManager;
class AppendOnlyFile;
class NetGuard;
class ServerStats;
class MemoryLimit;

/// Everything a command may act on. A borrow: the owner (Services) keeps what
/// it points to alive and never rebinds or assigns the context.
struct CommandContext {
	// NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
	/// The keyspace.
	Database &db;
	/// Writes and loads snapshots (SAVE, BGSAVE).
	SnapshotManager &persistence;
	// NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
	/// The append-only file the write commands are logged to; null when the
	/// server runs without one, and while a log is being replayed.
	AppendOnlyFile *aof = nullptr;
	/// Whether CONFIG SET may change settings. Off unless the operator asks
	/// (--enable-config-set): any client could otherwise change them.
	bool is_config_set_enabled = false;
	/// Counted by the dispatcher and reported by INFO; null in a bare context.
	ServerStats *stats = nullptr;
	/// Connection counts and limits for INFO; null when there is no network.
	const NetGuard *guard = nullptr;
	/// The maxmemory limit, checked before a command that uses_memory; null
	/// in a bare context and while a log is replayed, which never evict.
	MemoryLimit *memory = nullptr;
};

/// Runs one command and returns its reply, which the dispatcher writes with
/// `fmt::format("{:e}", reply)`. A command returns only once its outcome is
/// known, so a failure part-way is still an error reply.
using CommandFn = resp::Value (*)(CommandContext &, Args);

/// The replies commands share.
namespace reply {
/// The `+OK` simple string.
inline resp::Value ok() { return resp::Value::from_simple_string("OK"); }

template <typename... Args>
/// A simple-string reply formatted from \p text.
resp::Value simple(fmt::format_string<Args...> text, Args &&...args) {
	return resp::Value::from_simple_string(
		fmt::format(text, std::forward<Args>(args)...));
}

template <typename... Args>
/// A simple-error reply formatted from \p message.
resp::Value error(fmt::format_string<Args...> message, Args &&...args) {
	return resp::Value::from_simple_error(
		fmt::format(message, std::forward<Args>(args)...));
}

/// The error for a command given the wrong number of arguments. \p name is the
/// command's name in any case; Redis words it in lower case.
[[nodiscard]]
resp::Value wrong_arity(std::string_view name);

/// An integer reply.
inline resp::Value integer(int64_t n) { return resp::Value::from_integer(n); }

/// A null reply.
inline resp::Value nil() { return resp::Value::from_null(); }

/// Nil where an array was asked for: *-1, not $-1.
inline resp::Value nil_array() { return resp::Value::from_null_array(); }

/// A bulk-string reply holding a copy of \p text.
inline resp::Value bulk(std::string_view text) {
	return resp::Value::from_bulk_string(std::string(text));
}

/// An array reply of \p elements.
inline resp::Value array(resp::Value::Array elements) {
	return resp::Value::from_array(std::move(elements));
}

/// The `WRONGTYPE` error: the key holds another kind of value.
inline resp::Value wrong_type() {
	return error("WRONGTYPE Operation against a key holding the wrong kind of "
				 "value");
}

/// The error for an argument that is not an integer or is out of range.
inline resp::Value not_integer() {
	return error("ERR value is not an integer or out of range");
}

/// The `ERR syntax error` reply.
inline resp::Value syntax_error() { return error("ERR syntax error"); }
} // namespace reply

/// The optional count of LPOP, RPOP and SPOP: \p args[index] if there is one,
/// read as a non-negative integer. The error is the reply to send instead.
[[nodiscard]]
std::expected<std::optional<int64_t>, resp::Value>
optional_count(Args args, size_t index);

struct CommandInfo {
	std::string_view name; ///< Upper case, as looked up.
	CommandFn fn;
	/// Counts the command name, Redis-style: N means exactly N arguments,
	/// -N means at least N.
	int arity;
	/// Changes the keyspace: logged to the append-only file when it succeeds.
	/// A command that is not deterministic (it reads the clock, picks at
	/// random) must say what to log instead, with AppendOnlyFile::replace().
	bool is_write = false;
	/// May grow the keyspace: refused, or preceded by evictions, while it is
	/// over maxmemory (Redis' "denyoom"). DEL, EXPIRE and the pops write but
	/// never grow it, so they run whatever the memory.
	bool uses_memory = false;
};

/// Command tables, one per family. Each lives with its implementations.
std::span<const CommandInfo> string_commands();
std::span<const CommandInfo> keyspace_commands();
std::span<const CommandInfo> list_commands();
std::span<const CommandInfo> set_commands();
std::span<const CommandInfo> hash_commands();
std::span<const CommandInfo> server_commands();

} // namespace redis
