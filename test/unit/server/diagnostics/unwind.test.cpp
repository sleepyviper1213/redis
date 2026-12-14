// The frame-pointer walk (DX-85; TC-303 to TC-305), on fake stacks: arrays of
// words laid out as frame records, read through a read that refuses (and
// counts) anything outside the array.
#include "server/diagnostics/detail/unwind.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

using redis::diagnostics::detail::FrameRecord;
using redis::diagnostics::detail::MAX_FRAMES;
using redis::diagnostics::detail::StackRange;
using redis::diagnostics::detail::unwind_frames;

namespace {

/// Words of memory that a walk reads, and what it read outside them.
template <std::size_t N>
struct FakeStack {
	alignas(16) std::array<std::uintptr_t, N> words{};
	std::size_t reads_outside = 0;

	[[nodiscard]] std::uintptr_t address_of(std::size_t word) const {
		return reinterpret_cast<std::uintptr_t>(&words[word]);
	}

	[[nodiscard]] StackRange range() const {
		return {.low = address_of(0), .high = address_of(0) + sizeof(words)};
	}

	/// A frame record at \p word: the caller's record at \p caller (or the
	/// raw value \p caller_address when given), and \p return_address.
	void link(std::size_t word, std::uintptr_t caller_address,
			  std::uintptr_t return_address) {
		// Through a pointer, not words[]: GCC merges the identical link()
		// bodies of every N and then reports -Warray-bounds against N = 6.
		std::uintptr_t *const at = words.data() + word;
		at[0]                    = caller_address;
		at[1]                    = return_address;
	}

	bool read(std::uintptr_t address, FrameRecord &record) {
		const auto low  = address_of(0);
		const auto high = low + sizeof(words);
		if (address < low || address + sizeof(record) > high) {
			++reads_outside;
			return false;
		}
		std::memcpy(record.data(),
					reinterpret_cast<const void *>(address),
					sizeof(record));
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
		stack.link(0, stack.address_of(2), 0x1111);
		stack.link(2, stack.address_of(4), 0x2222);
		stack.link(4, 0, 0x3333);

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
			CHECK(walk(stack, stack.address_of(0) + sizeof(stack.words)).empty());
			CHECK(walk(stack, stack.address_of(0) - 64).empty());
			CHECK(stack.reads_outside == 0);
		}
	}
	WHEN("a return address is null") {
		stack.link(0, stack.address_of(2), 0x1111);
		stack.link(2, stack.address_of(4), 0);
		THEN("the walk ends before it") {
			CHECK(walk(stack, stack.address_of(0)) ==
				  std::vector<std::uintptr_t>{0x1111});
		}
	}
	WHEN("a caller's frame pointer is not higher") {
		stack.link(4, stack.address_of(2), 0x4444); // points back down
		stack.link(2, stack.address_of(6), 0x2222);
		THEN("that frame is the last") {
			CHECK(walk(stack, stack.address_of(4)) ==
				  std::vector<std::uintptr_t>{0x4444});
		}
	}
	WHEN("a frame pointer is misaligned") {
		stack.link(0, stack.address_of(2) + 1, 0x1111);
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
			stack.link(i, stack.address_of(i + 2), 0x1000 + i);
		stack.link(398, 0, 0x9999);

		THEN("at most 64 frames are reported") {
			CHECK(walk(stack, stack.address_of(0)).size() == MAX_FRAMES);
		}
	}
	GIVEN("a frame that points to itself") {
		FakeStack<2> stack;
		stack.link(0, stack.address_of(0), 0x1111);

		THEN("the loop ends at once") {
			CHECK(walk(stack, stack.address_of(0)) ==
				  std::vector<std::uintptr_t>{0x1111});
		}
	}
}
