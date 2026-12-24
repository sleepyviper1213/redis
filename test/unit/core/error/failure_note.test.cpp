// The note REDIS_VERIFY leaves for the crash report (DX-96, TC-338).
#include "core/error/failure_note.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <string_view>

using redis::detail::format_failure_note;

namespace {
std::string_view note_of(std::span<char> buffer, std::size_t size) {
	return {buffer.data(), size};
}
} // namespace

SCENARIO("A failure note is built without allocating", "[failure_note]") {
	std::array<char, 128> buffer{};

	THEN("it names the condition, the place and the message") {
		const auto size = format_failure_note(
			buffer, "index < size_", "the slot", "a.cpp", 42);
		CHECK(note_of(buffer, size) == "index < size_ at a.cpp:42: the slot");
	}
	THEN("an empty message leaves out its separator") {
		const auto size =
			format_failure_note(buffer, "fd >= 0", {}, "b.cpp", 7);
		CHECK(note_of(buffer, size) == "fd >= 0 at b.cpp:7");
	}
	THEN("line 0 is written as a number too") {
		const auto size = format_failure_note(buffer, "x", {}, "c.cpp", 0);
		CHECK(note_of(buffer, size) == "x at c.cpp:0");
	}
	THEN("a note longer than the buffer is cut to it") {
		std::array<char, 10> small{};
		const auto size =
			format_failure_note(small, "a_long_condition", "m", "f.cpp", 1);
		CHECK(size == small.size());
		CHECK(note_of(small, size) == "a_long_con");
	}
}
