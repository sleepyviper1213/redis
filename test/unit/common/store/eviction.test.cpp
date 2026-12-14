// Sampled LRU eviction in the keyspace (ADR-0017). Scenario IDs are those of
// docs/features/memory_eviction/test_plan.md.
#include "common/store/database.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using namespace redis;
using namespace std::chrono_literals;
using redis::detail::EvictFrom;

namespace {
/// The keys of \p db in the table's own order, the order samples follow.
std::vector<std::string> table_order(const Database &db) {
	std::vector<std::string> keys;
	db.for_each([&](std::string_view key,
					const Object & /*value*/,
					const auto & /*deadline*/) { keys.emplace_back(key); });
	return keys;
}

/// Evict one key and return its name; empty if none was evicted.
std::string evict(Database &db, EvictFrom from, std::size_t samples) {
	if (!db.evict_one(from, samples)) return {};
	std::string removed;
	db.drain_expired([&](std::string_view key) { removed = key; });
	return removed;
}

/// A database that stamps accesses and remembers removed keys.
Database tracking_database() {
	Database db;
	db.track_lru(true);
	db.track_expired(true);
	return db;
}

/// Stamp \p key with \p clock by looking it up at that time.
void use_at(Database &db, std::string_view key, std::chrono::seconds clock) {
	db.set_lru(clock);
	REQUIRE(db.contains(key));
}
} // namespace

SCENARIO("An object keeps its access clock", "[eviction]") {
	GIVEN("an object stamped with a clock") {
		Object object = Object::make_string({}, "short");
		object.set_lru_clock(0x12'3456);

		THEN("the clock reads back") { CHECK(object.lru_clock() == 0x12'3456); }

		WHEN("its value moves between embedded and heap storage") {
			object.assign_string("a string much too long to embed");
			const uint32_t on_heap = object.lru_clock();
			object.assign_string("short");

			THEN("the clock is kept") {
				CHECK(on_heap == 0x12'3456);
				CHECK(object.lru_clock() == 0x12'3456);
			}
		}

		WHEN("it is copied and moved") {
			const Object copy(object);
			const Object moved(std::move(object));

			THEN("the clock comes along") {
				CHECK(copy.lru_clock() == 0x12'3456);
				CHECK(moved.lru_clock() == 0x12'3456);
			}
		}

		THEN("only 24 bits are kept") {
			object.set_lru_clock(0x01AB'CDEF);
			CHECK(object.lru_clock() == 0xAB'CDEF);
		}
	}

	GIVEN("a database with tracking off") {
		Database db;
		db.set_lru(50s);
		db.set("k", String("v"));

		THEN("lookups stamp nothing") {
			REQUIRE(db.contains("k"));
			CHECK(db.find("k")->lru_clock() == 0);
		}
	}

	GIVEN("a database with tracking on") {
		Database db = tracking_database();
		db.set_lru(50s);
		db.set("k", String("v"));

		THEN("a store stamps the key and a lookup restamps it") {
			// No insertion follows, so the pointer stays valid.
			const Object *k = db.find("k");
			REQUIRE(k != nullptr);
			CHECK(k->lru_clock() == 50);
			db.set_lru(60s);
			CHECK(db.idle(*k) == 10s);
			REQUIRE(db.contains("k"));
			CHECK(db.idle(*k) == 0s);
		}

		THEN("idle time wraps with the 24-bit clock") {
			db.set_lru(std::chrono::seconds{Object::LRU_CLOCK_MASK}); // before the wrap
			db.set("w", String("v"));
			const Object *w = db.find("w");
			REQUIRE(w != nullptr);
			db.set_lru(std::chrono::seconds{Object::LRU_CLOCK_MASK + 4}); // wraps to 3
			CHECK(db.lru_clock() == 3);
			CHECK(db.idle(*w) == 4s);
		}
	}
}

SCENARIO("TC-366: the key idle longest of the sample goes", "[eviction]") {
	GIVEN("ten keys last used at clocks 0 to 9") {
		Database db = tracking_database();
		for (uint32_t i = 0; i < 10; ++i) {
			db.set_lru(std::chrono::seconds{i});
			db.set(fmt::format("k{}", i), String("v"));
		}
		db.set_lru(100s);

		WHEN("keys are evicted with a sample as large as the keyspace") {
			std::vector<std::string> removed;
			for (int i = 0; i < 10; ++i)
				removed.push_back(evict(db, EvictFrom::AllKeys, 10));

			THEN("they go oldest first") {
				for (uint32_t i = 0; i < 10; ++i)
					CHECK(removed[i] == fmt::format("k{}", i));
				CHECK(db.size() == 0);
				CHECK(db.evicted_keys() == 10);
			}

			AND_THEN("an empty keyspace has nothing to evict") {
				CHECK_FALSE(db.evict_one(EvictFrom::AllKeys, 10));
			}
		}

		WHEN("the oldest key is used again") {
			use_at(db, "k0", 100s);

			THEN("the next oldest goes instead") {
				CHECK(evict(db, EvictFrom::AllKeys, 10) == "k1");
			}
		}
	}
}

SCENARIO("TC-367: a key outside the sample is never chosen", "[eviction]") {
	GIVEN("keys of equal age and a sample of one") {
		Database db = tracking_database();
		for (int i = 0; i < 20; ++i) db.set(fmt::format("k{}", i), String("v"));
		const auto order = table_order(db);
		db.set_lru(10s);

		WHEN("they are evicted one at a time") {
			std::vector<std::string> removed;
			for (std::size_t i = 0; i < order.size(); ++i)
				removed.push_back(evict(db, EvictFrom::AllKeys, 1));

			THEN("each is the next key in the table's order") {
				CHECK(removed == order);
			}
		}
	}
}

SCENARIO("TC-368: the pool keeps good candidates between rounds",
		 "[eviction]") {
	GIVEN("four keys whose table order is known, the second one old") {
		Database db = tracking_database();
		for (int i = 0; i < 4; ++i) db.set(fmt::format("k{}", i), String("v"));
		const auto order = table_order(db);
		use_at(db, order[0], 1s);
		use_at(db, order[1], 2s);
		use_at(db, order[2], 10s);
		use_at(db, order[3], 11s);
		db.set_lru(20s);

		WHEN("two rounds sample two keys each") {
			const auto first  = evict(db, EvictFrom::AllKeys, 2);
			const auto second = evict(db, EvictFrom::AllKeys, 2);

			THEN("the second round evicts the candidate left by the first") {
				CHECK(first == order[0]);
				// Without the pool it would be order[2], the older of the two
				// it sampled.
				CHECK(second == order[1]);
			}
		}

		WHEN("the pooled candidate is used before the second round") {
			CHECK(evict(db, EvictFrom::AllKeys, 2) == order[0]);
			use_at(db, order[1], 20s);

			THEN("its new clock counts, and an older key goes") {
				CHECK(evict(db, EvictFrom::AllKeys, 2) == order[2]);
			}
		}

		WHEN("the pooled candidate is deleted before the second round") {
			CHECK(evict(db, EvictFrom::AllKeys, 2) == order[0]);
			REQUIRE(db.erase(order[1]));

			THEN("it is skipped") {
				CHECK(evict(db, EvictFrom::AllKeys, 2) == order[2]);
			}
		}
	}
}

SCENARIO("TC-364: volatile eviction takes only keys with a deadline",
		 "[eviction]") {
	GIVEN("old persistent keys and newer keys with a deadline") {
		Database db = tracking_database();
		for (int i = 0; i < 5; ++i) db.set(fmt::format("p{}", i), String("v"));
		db.set_lru(5s);
		for (int i = 0; i < 5; ++i) {
			const auto key = fmt::format("e{}", i);
			db.set(key, String("v"));
			REQUIRE(db.set_expiry(key, DeadlineTimer::after_s(3600)) ==
					Database::ExpiryResult::Set);
		}
		db.set_lru(10s);

		WHEN("keys are evicted until none qualifies") {
			std::vector<std::string> removed;
			while (db.evict_one(EvictFrom::Volatile, 3))
				db.drain_expired(
					[&](std::string_view key) { removed.emplace_back(key); });

			THEN("only the keys with a deadline went") {
				CHECK(removed.size() == 5);
				for (const auto &key : removed) CHECK(key.starts_with('e'));
				CHECK(db.size() == 5);
				CHECK(db.expiring() == 0);
			}
		}
	}
}

SCENARIO("TC-371: sampled LRU keeps the keys in use", "[eviction]") {
	// A cache of CAPACITY keys of which HOT are read at every tick, while new
	// keys keep arriving. Each insertion past CAPACITY evicts one key with the
	// default sample of 5. Exact LRU would never evict a hot key here: they
	// are always the most recently used.
	constexpr std::size_t CAPACITY = 10'000;
	constexpr std::size_t HOT      = 1'000;
	constexpr std::size_t ARRIVALS = 20'000;
	constexpr std::size_t PER_TICK = 100;
	constexpr std::size_t SAMPLES  = 5;

	Database db;
	db.track_lru(true);
	for (std::size_t i = 0; i < CAPACITY; ++i)
		db.set(fmt::format("key:{}", i), String("v"));

	std::chrono::seconds clock{0};
	for (std::size_t i = 0; i < ARRIVALS; ++i) {
		if (i % PER_TICK == 0) {
			db.set_lru(++clock);
			for (std::size_t h = 0; h < HOT; ++h)
				static_cast<void>(db.find(fmt::format("key:{}", h)));
		}
		db.set(fmt::format("new:{}", i), String("v"));
		REQUIRE(db.evict_one(EvictFrom::AllKeys, SAMPLES));
	}

	std::size_t survivors = 0;
	for (std::size_t h = 0; h < HOT; ++h)
		if (db.contains(fmt::format("key:{}", h))) ++survivors;
	const double rate = static_cast<double>(survivors) / HOT;
	UNSCOPED_INFO("hot keys kept: " << survivors << " of " << HOT
									<< " (exact LRU: all)");
	CHECK(db.size() == CAPACITY);
	CHECK(rate >= 0.9);
}
