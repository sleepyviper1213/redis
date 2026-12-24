// redis::move_only_function: std::move_only_function where the standard
// library has it (libstdc++), the fallback in core/utils elsewhere (libc++, so
// the macOS jobs). The same checks hold for both.
#include "core/utils/move_only_function.hpp" // IWYU pragma: keep (the fallback)

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

using redis::move_only_function;

namespace {
/// Too large for the small-buffer storage: lives on the heap.
struct Big {
	std::array<char, 64> pad{};
	int base = 7;

	int operator()(int x) const noexcept { return base + x; }
};

int twice(int x) noexcept { return 2 * x; }
} // namespace

static_assert(!std::is_copy_constructible_v<move_only_function<void()>>);
static_assert(std::is_nothrow_move_constructible_v<move_only_function<void()>>);

SCENARIO("A move_only_function holds a callable it alone owns",
		 "[move_only_function]") {
	GIVEN("a callable that only moves") {
		auto owned                     = std::make_unique<int>(5);
		move_only_function<int(int)> f = [owned = std::move(owned)](int x) {
			return *owned + x;
		};

		THEN("it can be called") { CHECK(f(1) == 6); }

		WHEN("it is moved") {
			auto moved = std::move(f);

			THEN("the target goes with it") {
				CHECK(moved(1) == 6);
				CHECK_FALSE(f); // NOLINT(bugprone-use-after-move)
			}
		}

		WHEN("it is swapped with an empty one") {
			move_only_function<int(int)> empty;
			swap(f, empty);

			THEN("the target changes hands") {
				CHECK_FALSE(f);
				CHECK(empty(2) == 7);
			}
		}

		WHEN("it is assigned nullptr") {
			f = nullptr;
			THEN("it is empty") { CHECK(f == nullptr); }
		}
	}

	GIVEN("each qualified signature, with small and large targets") {
		const move_only_function<int(int) const> small_const = [](int x) {
			return x - 1;
		};
		const move_only_function<int(int) const> big_const = Big{};
		const move_only_function<int(int) const noexcept> big_const_noexcept =
			Big{};
		move_only_function<int(int) noexcept> small_noexcept =
			[](int x) noexcept { return x * 2; };

		THEN("each calls its target") {
			CHECK(small_const(3) == 2);
			CHECK(big_const(2) == 9);
			CHECK(big_const_noexcept(1) == 8);
			CHECK(small_noexcept(3) == 6);
		}
	}

	GIVEN("a target built in place") {
		move_only_function<int(int)> f(std::in_place_type<Big>);
		THEN("it is called") { CHECK(f(0) == 7); }
	}

	GIVEN("a function named directly, which binds as a reference") {
		// A function reference is never null: the fallback must not test it
		// as a pointer (clang: -Wtautological-pointer-compare).
		const move_only_function<int(int) const noexcept> f = twice;
		THEN("it is called") { CHECK(f(4) == 8); }
	}

	GIVEN("a null function pointer") {
		int (*none)(int)                     = nullptr;
		const move_only_function<int(int)> f = none;
		THEN("the function is empty") { CHECK_FALSE(f); }
	}
}
