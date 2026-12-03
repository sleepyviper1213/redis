#include "common/store/detail/slot_set.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <string_view>

using namespace redis::detail;

namespace {
struct PlainHash {
	size_t operator()(std::string_view text) const noexcept {
		// Spread the bits: std::hash<string_view> is not avalanching.
		return std::hash<std::string_view>{}(text) * 0x9E3779B97F4A7C15ULL;
	}
};

/// Members land in at most eight places: every probe runs through a long run.
struct CollidingHash {
	size_t operator()(std::string_view text) const noexcept {
		const size_t spread = PlainHash{}(text);
		return (spread & 7U) | (spread & (~size_t{0} << 57));
	}
};

template <typename Hash>
using Table = SlotSet<std::string, Hash, std::allocator<std::string>>;

/// Random add, erase, contains against a std::set model.
template <typename Hash>
void follow_the_model(unsigned seed) {
	std::mt19937_64 random(seed);
	Table<Hash> table;
	std::set<std::string> model;
	for (int step = 0; step < 50000; ++step) {
		// A small alphabet so members repeat; "" is a member like any other.
		const std::string member = std::string(random() % 3, 'x') +
								   std::to_string(random() % 700);
		const std::string_view key = (random() % 50 == 0) ? "" : member;
		switch (random() % 4) {
			case 0:
			case 1: {
				std::string copy(key);
				CHECK(table.insert(std::move(copy)).second ==
					  model.insert(std::string(key)).second);
				break;
			}
			case 2: {
				const auto found = table.find(key);
				const bool present = found != table.end();
				CHECK(present == (model.count(std::string(key)) == 1));
				if (present) {
					table.erase(found);
					model.erase(std::string(key));
				}
				break;
			}
			default:
				CHECK(table.contains(key) == (model.count(std::string(key)) == 1));
		}
		REQUIRE(table.size() == model.size());
	}
	std::set<std::string> seen;
	for (const auto &member : table) seen.insert(member);
	CHECK(seen == model);
}
} // namespace

// TC-348: the own open-addressing table behaves like std::set.
TEST_CASE("A slot set follows a std::set through random operations",
		  "[store][set][slot_set]") {
	SECTION("with a good hash") { follow_the_model<PlainHash>(1); }
	SECTION("with a hash that collides on the low bits") {
		follow_the_model<CollidingHash>(2);
	}
}

TEST_CASE("take_random removes a member and favours none",
		  "[store][set][slot_set]") {
	std::mt19937_64 engine(7);
	std::map<std::string, int> taken;
	for (int round = 0; round < 4000; ++round) {
		Table<PlainHash> table;
		for (const char *member : {"a", "b", "c", "d"})
			table.insert(std::string(member));
		const std::string pick = table.take_random(engine);
		CHECK(table.size() == 3);
		CHECK_FALSE(table.contains(pick));
		++taken[pick];
	}
	REQUIRE(taken.size() == 4);
	for (const auto &[member, count] : taken) {
		INFO(member);
		CHECK(count > 800);
		CHECK(count < 1200);
	}
}

TEST_CASE("A slot set grows and drains completely", "[store][set][slot_set]") {
	std::mt19937_64 engine(11);
	Table<PlainHash> table;
	std::set<std::string> model;
	for (int i = 0; i < 20000; ++i) {
		table.insert("m" + std::to_string(i));
		model.insert("m" + std::to_string(i));
	}
	while (table.size() != 0) {
		const std::string member = table.take_random(engine);
		REQUIRE(model.erase(member) == 1);
	}
	CHECK(model.empty());
	CHECK(table.begin() == table.end());
}
