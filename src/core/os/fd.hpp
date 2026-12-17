#pragma once

#include "core/config.hpp"

#include <cstdint>
#include <utility>

#if REDIS_WINDOWS
#include <io.h>
#else
#include <unistd.h>
#endif

namespace redis::os {

/// A descriptor's number, as a type of its own: not an int, so it cannot be
/// mixed up with a size, a flag set or a process id, and it does not convert
/// to or from one by accident. Naming a number does not own it.
enum class FdNumber : int {
	none            = -1, ///< no descriptor
	standard_input  = 0,
	standard_output = 1,
	standard_error  = 2,
};

/// True for a number that names a descriptor.
[[nodiscard("ignoring whether the number names a descriptor wastes the call")]]
constexpr bool is_valid(FdNumber number) noexcept {
	return std::to_underlying(number) >= 0;
}

/**
 * \brief A file descriptor that closes itself: the one owner of a descriptor.
 *
 * Move-only. The default state and the state after release() or a move hold
 * FdNumber::none and close nothing. Code that merely uses a descriptor it does
 * not own takes a `const Fd &` (or an FdNumber, when only the number is kept)
 * and never closes it. On Windows it holds a C runtime descriptor (_open),
 * closed with _close.
 *
 * The system calls speak int: adopt() takes one in from them and native()
 * hands one back, and those two are the only places that cross.
 */
class [[nodiscard("a dropped Fd closes its descriptor at once")]] Fd {
public:
	constexpr Fd() noexcept = default;
	constexpr explicit Fd(FdNumber number) noexcept : number_(number) {}

	Fd(const Fd &)            = delete;
	Fd &operator=(const Fd &) = delete;

	constexpr Fd(Fd &&other) noexcept
		: number_(std::exchange(other.number_, FdNumber::none)) {}

	Fd &operator=(Fd &&other) noexcept {
		if (this != &other) reset(std::exchange(other.number_, FdNumber::none));
		return *this;
	}

	~Fd() { reset(); }

	/// Take over what open(), pipe(), socket() and the like returned: a
	/// descriptor, or -1 for failure (which owns nothing).
	static constexpr Fd adopt(int native) noexcept {
		return Fd(native >= 0 ? FdNumber{native} : FdNumber::none);
	}

	/// The descriptor's number. Still owned by this.
	[[nodiscard("dropping the descriptor's number wastes the call")]]
	constexpr FdNumber get() const noexcept {
		return number_;
	}

	/// The number as the system calls take it. Still owned by this.
	[[nodiscard("dropping the descriptor's number wastes the call")]]
	constexpr int native() const noexcept {
		return std::to_underlying(number_);
	}

	[[nodiscard("ignoring whether a descriptor is held wastes the call")]]
	constexpr bool is_open() const noexcept {
		return is_valid(number_);
	}

	/// Give the descriptor up without closing it; the caller now owns it.
	[[nodiscard("dropping the number leaks the released descriptor")]]
	constexpr FdNumber release() noexcept {
		return std::exchange(number_, FdNumber::none);
	}

	/// Close the descriptor now (if any) and take \p number, or none, in its
	/// place.
	void reset(FdNumber number = FdNumber::none) noexcept {
		if (is_open()) {
#if REDIS_WINDOWS
			::_close(native());
#else
			::close(native());
#endif
		}
		number_ = number;
	}

private:
	FdNumber number_ = FdNumber::none;
};

} // namespace redis::os
