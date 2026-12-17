#pragma once
// The first REDIS_VERIFY failure of the process, kept where the crash handler
// can read it (DX-96).
//
// verify_failed() records the note before it prints anything: printing goes
// through {fmt}, which may allocate on a heap that may be corrupt, and the
// crash report must still say why the process aborted. Recording copies into
// a fixed buffer, with no allocation and no lock, so it is safe there and
// failure_note() is safe in a signal handler.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace redis::detail {

/**
 * \brief Write "<condition> at <file>:<line>: <message>" into \p out, cut to
 * its size (": <message>" left out when the message is empty).
 * \return The number of characters written. Allocates nothing.
 */
[[nodiscard("the count is the only sign of how much of the note was written")]]
std::size_t
format_failure_note(std::span<char> out, std::string_view condition,
					std::string_view message, std::string_view file,
					std::uint_least32_t line) noexcept;

/// Record the failure, unless one is recorded already: the first one is the
/// cause, a later one (while reporting) a consequence.
void record_failure(std::string_view condition, std::string_view message,
					std::string_view file, std::uint_least32_t line) noexcept;

/// The recorded failure, or empty if there is none (or it is still being
/// written). Async-signal-safe.
[[nodiscard]]
std::string_view failure_note() noexcept;

} // namespace redis::detail
