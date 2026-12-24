#include "stats.hpp"

#include "core/chrono/elapsed_timer.hpp"
#include "core/utils/badge.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string_view>
#include <vector>

namespace redis {

void ServerStats::command_ran(Badge<CommandHandler> /*unused*/,
							  std::string_view name,
							  std::chrono::nanoseconds took) noexcept {
	commands_.store(commands_.load(std::memory_order_relaxed) + 1,
					std::memory_order_relaxed);
	// Never rehashes after the first call of each command: the table holds
	// one entry per command name, which is a small fixed set.
	CommandStat &stat = per_command_[name];
	++stat.calls;
	stat.total += took;
}

[[nodiscard]]
uint64_t ServerStats::commands_processed() const noexcept {
	return commands_.load(std::memory_order_relaxed);
}

[[nodiscard]]
std::vector<NamedCommandStat> ServerStats::by_command() const {
	std::vector<NamedCommandStat> all;
	all.reserve(per_command_.size());
	for (const auto &[name, stat] : per_command_)
		all.push_back({.name = name, .stat = stat});
	std::ranges::sort(all, {}, &NamedCommandStat::name);
	return all;
}

void ServerStats::sample() noexcept {
	const auto now = commands_processed();
	// One reading ends this window and starts the next.
	const auto window = sampled_.restart();
	if (window <= ElapsedTimer::duration::zero()) return;
	const auto per_sec =
		static_cast<uint64_t>(static_cast<double>(now - sampled_commands_) /
							  std::chrono::duration<double>(window).count());
	ops_per_sec_.store(per_sec, std::memory_order_relaxed);
	sampled_commands_ = now;
}

[[nodiscard]]
uint64_t ServerStats::ops_per_sec() const noexcept {
	return ops_per_sec_.load(std::memory_order_relaxed);
}

[[nodiscard]]
std::chrono::seconds ServerStats::uptime() const noexcept {
	return started_.elapsed<std::chrono::seconds>();
}

} // namespace redis
