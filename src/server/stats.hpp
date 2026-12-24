#pragma once
#include "core/chrono/elapsed_timer.hpp"
#include "core/utils/badge.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace redis {
class CommandHandler;

/// What INFO commandstats reports about one command.
struct CommandStat {
	/// How many times it has run.
	uint64_t calls = 0;
	std::chrono::nanoseconds total{}; ///< time spent running it
};

/// One command's figures, as ServerStats::by_command() lists them.
struct NamedCommandStat {
	std::string_view name; ///< upper case, static
	CommandStat stat;
};

/**
 * \brief Counters INFO reports about the commands the server has run.
 *
 * Only the thread that executes commands writes, so a counter is bumped with a
 * plain load and store instead of an atomic read-modify-write (no lock prefix
 * on the hot path); any thread may read the totals. The per-command table is
 * not synchronised: read it (INFO does) on the thread that executes commands.
 */
class ServerStats {
public:
	/// A command of the given (upper case, static) name finished after \p took.
	/// The dispatcher's to call, once per command.
	void command_ran(Badge<CommandHandler> /*unused*/, std::string_view name,
					 std::chrono::nanoseconds took) noexcept;

	/// Commands run since the server started.
	[[nodiscard]]
	uint64_t commands_processed() const noexcept;

	/// The per-command figures, sorted by name.
	[[nodiscard]]
	std::vector<NamedCommandStat> by_command() const;

	/**
	 * \brief Refresh instantaneous_ops_per_sec: the commands run since the
	 * previous call, over the time since then. Call it on a steady tick.
	 */
	void sample() noexcept;

	/// Commands per second over the most recent sampling window.
	[[nodiscard]]
	uint64_t ops_per_sec() const noexcept;

	/// Time since the server started, in whole seconds.
	[[nodiscard]]
	std::chrono::seconds uptime() const noexcept;

private:
	std::atomic<uint64_t> commands_{0};
	std::atomic<uint64_t> ops_per_sec_{0};
	std::unordered_map<std::string_view, CommandStat> per_command_;
	ElapsedTimer started_;
	ElapsedTimer sampled_;          ///< when sample() last ran
	uint64_t sampled_commands_ = 0; ///< commands_ at that time
};

} // namespace redis
