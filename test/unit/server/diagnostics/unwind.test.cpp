// The frame-pointer walk (DX-85; TC-303 to TC-305), on fake stacks: arrays of
// words laid out as frame records, read through a read that refuses (and
// counts) anything outside the array.
#include "server/diagnostics/detail/unwind.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

using redis::diagnostics::detail::FrameRecord;
using redis::diagnostics::detail::MAX_FRAMES;
using redis::diagnostics::detail::StackRange;
using redis::diagnostics::detail::unwind_frames;

namespace {

/// A frame record's two words: the caller's frame pointer and the return
/// address.
struct Frame {
	std::uintptr_t caller;
	std::uintptr_t return_address;
};

/// Words of memory that a walk reads, and what it read outside them.
template <std::size_t N>
struct FakeStack {
	alignas(16) std::array<std::uintptr_t, N> words{};
	std::size_t reads_outside = 0;

	std::uintptr_t address_of(std::size_t word) const {
		// The walker takes addresses as integers, so the test needs them too.
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
		return reinterpret_cast<std::uintptr_t>(
			std::span(words).subspan(word).data());
	}

	StackRange range() const {
		return {.low = address_of(0), .high = address_of(0) + sizeof(words)};
	}

	/// A frame record \p frame at \p word.
	void link(std::size_t word, Frame frame) {
		// Through a pointer, not words[], hence the NOLINT: GCC merges the
		// identical link() bodies of every N and then reports -Warray-bounds
		// against N = 6.
		// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic)
		std::uintptr_t *const at = words.data() + word;
		at[0]                    = frame.caller;
		at[1]                    = frame.return_address;
		// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)
	}

	bool read(std::uintptr_t address, FrameRecord &record) {
		const auto low  = address_of(0);
		const auto high = low + sizeof(words);
		if (address < low || address + sizeof(record) > high) {
			++reads_outside;
			return false;
		}
		const auto bytes = std::as_bytes(std::span(words));
		std::memcpy(
			record.data(), bytes.subspan(address - low).data(), sizeof(record));
		return true;
	}
};

/// Walks \p stack from the record at \p first_word, collecting return
/// addresses.
template <std::size_t N>
std::vector<std::uintptr_t> walk(FakeStack<N> &stack, std::uintptr_t start,
								 std::size_t max_frames = MAX_FRAMES) {
	std::vector<std::uintptr_t> seen;
	const auto read = [&stack](std::uintptr_t address, FrameRecord &record) {
		return stack.read(address, record);
	};
	const auto collect = [&seen](std::uintptr_t ret) { seen.push_back(ret); };
	unwind_frames(start, stack.range(), read, collect, max_frames);
	return seen;
}

} // namespace

SCENARIO("The walker lists frames innermost first", "[unwind]") {
	GIVEN("three frame records chained, the last with no caller") {
		FakeStack<6> stack;
		stack.link(0,
				   {.caller = stack.address_of(2), .return_address = 0x1111});
		stack.link(2,
				   {.caller = stack.address_of(4), .return_address = 0x2222});
		stack.link(4, {.caller = 0, .return_address = 0x3333});

		THEN("it sees the three return addresses in order, then ends") {
			CHECK(walk(stack, stack.address_of(0)) ==
				  std::vector<std::uintptr_t>{0x1111, 0x2222, 0x3333});
			CHECK(stack.reads_outside == 0);
		}
	}
}

SCENARIO("The walker stops on bad data", "[unwind]") {
	FakeStack<8> stack;

	WHEN("the frame pointer is outside the stack") {
		THEN("nothing is read and nothing reported") {
			CHECK(
				walk(stack, stack.address_of(0) + sizeof(stack.words)).empty());
			CHECK(walk(stack, stack.address_of(0) - 64).empty());
			CHECK(stack.reads_outside == 0);
		}
	}
	WHEN("a return address is null") {
		stack.link(0,
				   {.caller = stack.address_of(2), .return_address = 0x1111});
		stack.link(2, {.caller = stack.address_of(4), .return_address = 0});
		THEN("the walk ends before it") {
			CHECK(walk(stack, stack.address_of(0)) ==
				  std::vector<std::uintptr_t>{0x1111});
		}
	}
	WHEN("a caller's frame pointer is not higher") {
		stack.link(4,
				   {.caller         = stack.address_of(2),
					.return_address = 0x4444}); // points back down
		stack.link(2,
				   {.caller = stack.address_of(6), .return_address = 0x2222});
		THEN("that frame is the last") {
			CHECK(walk(stack, stack.address_of(4)) ==
				  std::vector<std::uintptr_t>{0x4444});
		}
	}
	WHEN("a frame pointer is misaligned") {
		stack.link(
			0, {.caller = stack.address_of(2) + 1, .return_address = 0x1111});
		THEN("the walk ends there, without reading it") {
			CHECK(walk(stack, stack.address_of(0) + 1).empty());
			CHECK(walk(stack, stack.address_of(0)) ==
				  std::vector<std::uintptr_t>{0x1111});
			CHECK(stack.reads_outside == 0);
		}
	}
}

SCENARIO("The walker is bounded", "[unwind]") {
	GIVEN("a chain of 200 frames") {
		FakeStack<400> stack;
		for (std::size_t i = 0; i + 2 < 400; i += 2)
			stack.link(i,
					   {.caller         = stack.address_of(i + 2),
						.return_address = 0x1000 + i});
		stack.link(398, {.caller = 0, .return_address = 0x9999});

		THEN("at most 64 frames are reported") {
			CHECK(walk(stack, stack.address_of(0)).size() == MAX_FRAMES);
		}
	}
	GIVEN("a frame that points to itself") {
		FakeStack<2> stack;
		stack.link(0,
				   {.caller = stack.address_of(0), .return_address = 0x1111});

		THEN("the loop ends at once") {
			CHECK(walk(stack, stack.address_of(0)) ==
				  std::vector<std::uintptr_t>{0x1111});
		}
	}
}
