#pragma once
// The first REDIS_VERIFY failure of the process, kept where the crash handler
// can read it (DX-96).
//
// verify_failed() records the note before it prints anything: printing goes
// through {fmt}, which may allocate on a heap that may be corrupt, and the
// crash report must still say why the process aborted. Recording copies into
// a fixed buffer, with no allocation and no lock, so it is safe there and
// failure_note() is safe in a signal handler.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace redis::detail {

/// Room for the condition, the location and the message; longer is cut.
inline constexpr std::size_t FAILURE_NOTE_SIZE = 512;

/**
 * \brief Write "<condition> at <file>:<line>: <message>" into \p out, cut to
 * its size (": <message>" left out when the message is empty).
 * \return The number of characters written. Allocates nothing.
 */
[[nodiscard("the count is the only sign of how much of the note was written")]]
inline std::size_t
format_failure_note(std::span<char> out, std::string_view condition,
					std::string_view message, std::string_view file,
					std::uint_least32_t line) noexcept {
	std::size_t size = 0;
	const auto append = [&](std::string_view text) noexcept {
		for (const char c : text) {
			if (size == out.size()) return;
			out[size++] = c;
		}
	};
	std::array<char, 10> digits{};
	std::size_t first = digits.size();
	do {
		digits[--first] = static_cast<char>('0' + line % 10);
		line /= 10;
	} while (line != 0 && first > 0);

	append(condition);
	append(" at ");
	append(file);
	append(":");
	append({digits.data() + first, digits.size() - first});
	if (!message.empty()) {
		append(": ");
		append(message);
	}
	return size;
}

namespace failure_note_detail {
inline std::array<char, FAILURE_NOTE_SIZE> text{};
inline std::size_t size = 0;
/// 0: none; 1: being written; 2: written and readable.
inline std::atomic<int> state{0};
} // namespace failure_note_detail

/// Record the failure, unless one is recorded already: the first one is the
/// cause, a later one (while reporting) a consequence.
inline void record_failure(std::string_view condition, std::string_view message,
						   std::string_view file,
						   std::uint_least32_t line) noexcept {
	namespace note = failure_note_detail;
	int expected = 0;
	if (!note::state.compare_exchange_strong(expected,
											 1,
											 std::memory_order_relaxed))
		return;
	note::size =
		format_failure_note(note::text, condition, message, file, line);
	note::state.store(2, std::memory_order_release);
}

/// The recorded failure, or empty if there is none (or it is still being
/// written). Async-signal-safe.
[[nodiscard("dropping the recorded failure note wastes the call")]]
inline std::string_view failure_note() noexcept {
	namespace note = failure_note_detail;
	if (note::state.load(std::memory_order_acquire) != 2) return {};
	return {note::text.data(), note::size};
}

} // namespace redis::detail
