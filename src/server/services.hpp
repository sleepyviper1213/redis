#pragma once
#include "commands/command.hpp"
#include "commands/handler.hpp"
#include "common/store/database.hpp" // IWYU pragma: keep
#include "net/executor.hpp"
#include "net/guard.hpp"
#include "memory_limit.hpp"
#include "persistence.hpp"
#include "stats.hpp"

#include <filesystem>
#include <optional>
#include <utility>

namespace redis {

/**
 * \brief What the server and all of its sessions share: the keyspace, how it
 * is saved, the command table and the thread that executes commands.
 *
 * One of these, many users: RedisServer, the Listener and every session hold
 * it through a std::shared_ptr, so it lives until the last of them is gone and
 * none of them can outlive what they use.
 */
struct Services {
	/// \param dump_file The snapshot file.
	/// \param is_threaded Whether the server runs a thread pool; see
	///        Executor::is_threaded().
	/// \param limits Connection counts and buffer limits for every client.
	/// \param is_config_set_enabled Whether CONFIG SET may change settings.
	/// \param memory_settings The maxmemory limit and eviction policy.
	/// \param aof_config Log write commands to an append-only file; if not
	///        set, the server persists with snapshots alone.
	Services(std::filesystem::path dump_file, bool is_threaded,
			 std::optional<AofConfig> aof_config = std::nullopt,
			 NetLimits limits                    = {},
			 bool is_config_set_enabled             = false,
			 MemoryLimitSettings memory_settings    = {})
		: persistence(dump_file), // copies dump_file; move is below
		  guard(limits),
		  keyspace(is_threaded) {
		ctx.is_config_set_enabled = is_config_set_enabled;
		ctx.stats              = &stats;
		ctx.guard              = &guard;
		memory.configure(memory_settings, db);
		ctx.memory = &memory;
		if (aof_config)
			aof.emplace(std::move(*aof_config), std::move(dump_file));
	}

/// The keyspace.
	Database db;
/// Command counters and ops per second, reported by INFO.
	ServerStats stats;
/// Snapshots: SAVE, BGSAVE, loading at start, saving at shutdown.
	SnapshotManager persistence;
/// Looks up and runs commands.
	CommandHandler handler;
	/// maxmemory; checked by the dispatcher through ctx.
	MemoryLimit memory;
	/// Gets its aof once the log has been replayed; see AppendOnlyFile::load.
	CommandContext ctx{.db = db, .persistence = persistence};
/// The append-only file; empty when the server persists with snapshots only.
	std::optional<AppendOnlyFile> aof;
	/// Admission control and buffer limits for every client; see NetGuard.
	NetGuard guard;
	/// Declared last so it is destroyed first: its thread, the only one
	/// touching the keyspace, is joined before the keyspace goes away.
	Executor keyspace;
};

} // namespace redis
