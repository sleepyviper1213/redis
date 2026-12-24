#include "current_command.hpp"

#include "core/chrono/tick_clock.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <string_view>

namespace redis::diagnostics {
namespace {

/// Longer than any command name; a longer (unknown) name is cut short.
constexpr std::size_t MAX_NAME = 32;

// Globals rather than thread_locals: the crash may happen on another thread
// than the one running the command (an I/O thread, the logger's worker).
// Relaxed atomics: a crash handler needs no ordering, only no torn sizes.
// A copy of the name, not a pointer to it: a crash report must not follow a
// pointer that may have gone bad.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): see above
std::array<char, MAX_NAME> name_buf{};
std::atomic<std::size_t> name_len{0};
std::atomic<std::size_t> arg_count{0};

// For the watchdog, which reads while commands run, so name_buf (plain chars)
// is off limits to it: the slot keeps a view of the name instead of a copy.
constinit CommandHeartbeat heartbeat_slot;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

} // namespace

void set_current_command(std::string_view name, std::size_t argc,
						 TickClock::time_point started) noexcept {
	const auto len = name.copy(name_buf.data(), name_buf.size());
	arg_count.store(argc, std::memory_order_relaxed);
	name_len.store(len, std::memory_order_release);
	heartbeat_slot.beat({.name = name, .argc = argc}, started);
}

void clear_current_command() noexcept {
	name_len.store(0, std::memory_order_release);
	heartbeat_slot.rest();
}

CurrentCommand current_command() noexcept {
	const auto len = name_len.load(std::memory_order_acquire);
	return {.name = {name_buf.data(), len},
			.argc = arg_count.load(std::memory_order_relaxed)};
}

const CommandHeartbeat &command_heartbeat() noexcept { return heartbeat_slot; }

} // namespace redis::diagnostics
