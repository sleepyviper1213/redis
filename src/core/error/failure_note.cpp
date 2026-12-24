#include "failure_note.hpp"

#include <array>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string_view>

namespace redis::detail {

// The parameter list is the header's, which its tests and callers use; each
// text lands in its own place in the note, so a swap shows in any test.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::size_t format_failure_note(std::span<char> out, std::string_view condition,
								std::string_view message, std::string_view file,
								std::uint_least32_t line) noexcept {
	std::size_t size  = 0;
	const auto append = [&](std::string_view text) noexcept {
		for (const char c : text) {
			if (size == out.size()) return;
			out[size++] = c;
		}
	};
	std::array<char, std::numeric_limits<std::uint_least32_t>::digits10 + 1>
		digits{};
	const auto written =
		std::to_chars(digits.data(), std::to_address(digits.end()), line);

	append(condition);
	append(" at ");
	append(file);
	append(":");
	append({digits.data(), written.ptr});
	if (!message.empty()) {
		append(": ");
		append(message);
	}
	return size;
}

namespace {
namespace note {

/// Room for the condition, the location and the message; longer is cut.
inline constexpr std::size_t FAILURE_NOTE_SIZE = 512;

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the note is
// process-wide state by design, written once on the failing path and read by
// the crash handler, which has no other way to reach it.
std::array<char, FAILURE_NOTE_SIZE> text{};
std::size_t size = 0;
/// 0: none; 1: being written; 2: written and readable.
std::atomic<int> state{0};
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
} // namespace note
} // namespace

void record_failure(std::string_view condition, std::string_view message,
					std::string_view file, std::uint_least32_t line) noexcept {
	int expected = 0;
	if (!note::state.compare_exchange_strong(
			expected, 1, std::memory_order_relaxed))
		return;
	note::size =
		format_failure_note(note::text, condition, message, file, line);
	note::state.store(2, std::memory_order_release);
}

std::string_view failure_note() noexcept {
	if (note::state.load(std::memory_order_acquire) != 2) return {};
	return {note::text.data(), note::size};
}

} // namespace redis::detail
