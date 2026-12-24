#pragma once
// The frame-pointer walk behind the crash report's stack trace (DX-85).
//
// Every frame built with frame pointers starts with a record of two words:
// the caller's frame pointer, then the return address into the caller. The
// walk follows that chain with plain reads, no unwinder, no lock and no
// allocation, so it is safe in a signal handler. Memory is read through
// \p read, which may fail on an address that is not mapped: the chain comes
// from a stack that may be corrupt. Taking the read and the per-frame action
// as parameters lets a unit test walk a fake stack in an array.
// After SerenityOS AK::StackUnwinder and Ladybird's crash handler.

#include "core/size_units.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace redis::diagnostics::detail {

/// Where frame records may be: the stack, or everything when it is unknown
/// (the read then rejects what is not mapped).
struct [[nodiscard]] StackRange {
	std::uintptr_t low  = 0;
	std::uintptr_t high = std::numeric_limits<std::uintptr_t>::max();
};

/// At most this many frames: a corrupt chain must not make the report long.
inline constexpr std::size_t MAX_FRAMES = 64;

/// The largest step between two frame records; a bigger one is corruption.
inline constexpr std::uintptr_t MAX_FRAME_STEP = 8 * MiB;

/// A frame record: the caller's frame pointer, then the return address.
using FrameRecord = std::array<std::uintptr_t, 2>;

/**
 * \brief Follow the frame records from \p frame_pointer, calling
 * \p on_frame(return_address) for each, innermost first.
 *
 * Stops, without an error, at the first record that cannot be trusted: a
 * frame pointer that is null, misaligned or outside \p range; one \p read
 * cannot read; a null return address; a caller's frame pointer that is not
 * higher (stacks grow down, so a chain that does not rise is a loop or
 * garbage) or more than MAX_FRAME_STEP higher. At most \p max_frames.
 *
 * \p read and \p on_frame are called once per frame, so they are taken by
 * reference, never moved from: \p on_frame may keep state the caller reads
 * afterwards.
 *
 * \tparam Read bool(std::uintptr_t address, FrameRecord &record)
 * \tparam OnFrame void(std::uintptr_t return_address)
 * \return The number of frames reported.
 */
template <typename Read, typename OnFrame>
std::size_t unwind_frames(std::uintptr_t frame_pointer, StackRange range,
						  Read &read, OnFrame &on_frame,
						  std::size_t max_frames = MAX_FRAMES) noexcept {
	std::size_t count = 0;
	while (count < max_frames) {
		if (frame_pointer == 0 ||
			frame_pointer % alignof(std::uintptr_t) != 0 ||
			frame_pointer < range.low ||
			frame_pointer > range.high - sizeof(FrameRecord))
			break;
		// Filled by read(), through a call the check cannot see into.
		FrameRecord record{}; // NOLINT(misc-const-correctness): see above
		if (!read(frame_pointer, record)) break;
		const auto [caller_frame, return_address] = record;
		if (return_address == 0) break;
		on_frame(return_address);
		++count;
		if (caller_frame <= frame_pointer ||
			caller_frame - frame_pointer > MAX_FRAME_STEP)
			break;
		frame_pointer = caller_frame;
	}
	return count;
}

} // namespace redis::diagnostics::detail
