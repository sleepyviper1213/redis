// maxmemory and its policies through the command dispatcher (FR-025).
// Scenario IDs are those of docs/features/memory_eviction/test_plan.md.
//
// Memory is measured by a stand-in, KEY_BYTES per key, so the tests do not
// depend on allocator sizes. The limit is checked before a command, as in
// Redis: a write may take the keyspace one command past it, and the next
// write evicts first.
#include "common/store/object.hpp"
#include "server/memory_limit.hpp"
#include "server/memory_limit_settings.hpp"
#include "support/command_server.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

using namespace redis;

namespace {
constexpr std::size_t KEY_BYTES = 100;
constexpr std::string_view OOM =
	"-OOM command not allowed when used memory > 'maxmemory'.\r\n";

/// A server whose keyspace "uses" KEY_BYTES per key, under \p settings.
struct LimitedServer {
	test::Server server;
	MemoryLimit memory{
		{}, [this] noexcept { return server.db.size() * KEY_BYTES; }};

	explicit LimitedServer(MemoryLimitSettings settings) {
		memory.configure(settings, server.db);
		server.ctx.memory = &memory;
	}

	std::string run(std::vector<std::string> argv) {
		return server.run(std::move(argv));
	}

	/// Store \p count keys "<prefix><i>" without going through the limit.
	void fill(std::string_view prefix, int count) {
		for (int i = 0; i < count; ++i)
			server.db.set(fmt::format("{}{}", prefix, i), String("v"));
	}
};

MemoryLimitSettings limit_of(std::size_t keys, MaxMemoryPolicy policy) {
	return {.max_bytes = keys * KEY_BYTES, .policy = policy, .samples = 5};
}
} // namespace

SCENARIO("TC-359: no limit by default", "[commands][maxmemory]") {
	for (const auto policy : {MaxMemoryPolicy::NoEviction,
							  MaxMemoryPolicy::AllKeysLru,
							  MaxMemoryPolicy::VolatileLru}) {
		GIVEN(fmt::format("maxmemory 0 and {}", format_as(policy))) {
			LimitedServer s({.max_bytes = 0, .policy = policy});

			WHEN("many keys are written") {
				for (int i = 0; i < 1000; ++i)
					REQUIRE(s.run({"SET", fmt::format("k{}", i), "v"}) ==
							"+OK\r\n");

				THEN("none was evicted or refused") {
					CHECK(s.server.db.size() == 1000);
					CHECK(s.server.db.evicted_keys() == 0);
				}
			}
		}
	}
}

SCENARIO("TC-360, TC-361: noeviction refuses writes that grow the keyspace",
		 "[commands][maxmemory]") {
	GIVEN("a keyspace over its limit under noeviction") {
		LimitedServer s(limit_of(10, MaxMemoryPolicy::NoEviction));
		s.fill("k", 11);

		WHEN("a client writes a new key") {
			THEN("it is refused and nothing changes") {
				CHECK(s.run({"SET", "new", "v"}) == OOM);
				CHECK(s.run({"LPUSH", "list", "a"}) == OOM);
				CHECK(s.run({"APPEND", "k0", "more"}) == OOM);
				CHECK_FALSE(s.server.db.contains("new"));
				CHECK(s.server.db.size() == 11);
				CHECK(s.server.db.evicted_keys() == 0);
			}
		}

		WHEN("it reads, deletes or changes deadlines") {
			THEN("those still run") {
				CHECK(s.run({"GET", "k0"}) == "$1\r\nv\r\n");
				CHECK(s.run({"EXPIRE", "k1", "100"}) == ":1\r\n");
				CHECK(s.run({"PERSIST", "k1"}) == ":1\r\n");
				CHECK(s.run({"TTL", "k1"}) == ":-1\r\n");
				CHECK(s.run({"DEL", "k2"}) == ":1\r\n");
			}

			AND_THEN("once a delete brings it under the limit, writes run") {
				REQUIRE(s.run({"DEL", "k0", "k1"}) == ":2\r\n");
				CHECK(s.run({"SET", "new", "v"}) == "+OK\r\n");
			}
		}
	}
}

SCENARIO("TC-362, TC-363: allkeys-lru evicts until under the limit",
		 "[commands][maxmemory]") {
	GIVEN("a keyspace over its limit under allkeys-lru") {
		LimitedServer s(limit_of(10, MaxMemoryPolicy::AllKeysLru));
		s.fill("k", 15);

		WHEN("a client writes a new key") {
			const auto reply = s.run({"SET", "new", "v"});

			THEN("old keys go until it is under, then the write runs") {
				CHECK(reply == "+OK\r\n");
				// 15 -> 10 by eviction, then the SET adds one.
				CHECK(s.server.db.size() == 11);
				CHECK(s.server.db.evicted_keys() == 5);
			}

			AND_THEN("the written key is there") {
				CHECK(s.run({"GET", "new"}) == "$1\r\nv\r\n");
			}
		}

		WHEN("writes keep coming") {
			for (int i = 0; i < 100; ++i)
				REQUIRE(s.run({"SET", fmt::format("n{}", i), "v"}) ==
						"+OK\r\n");

			THEN("the keyspace stays within one write of the limit") {
				CHECK(s.server.db.size() == 11);
				CHECK(s.server.db.evicted_keys() == 104);
			}
		}
	}
}

SCENARIO("TC-364, TC-365: volatile-lru evicts only keys with a deadline",
		 "[commands][maxmemory]") {
	GIVEN("persistent keys and keys with a deadline, over the limit") {
		LimitedServer s(limit_of(10, MaxMemoryPolicy::VolatileLru));
		s.fill("p", 8);
		for (int i = 0; i < 4; ++i) {
			const auto key = fmt::format("e{}", i);
			s.server.db.set(key, String("v"));
			REQUIRE(s.run({"EXPIRE", key, "1000"}) == ":1\r\n");
		}

		WHEN("writes push it over") {
			THEN("keys with a deadline go first, then writes are refused") {
				CHECK(s.run({"SET", "a", "v"}) == "+OK\r\n");
				CHECK(s.server.db.expiring() == 2);
				CHECK(s.run({"SET", "b", "v"}) == "+OK\r\n");
				CHECK(s.run({"SET", "c", "v"}) == "+OK\r\n");
				CHECK(s.server.db.expiring() == 0);
				CHECK(s.run({"SET", "d", "v"}) == OOM);
				for (int i = 0; i < 8; ++i)
					CHECK(s.server.db.contains(fmt::format("p{}", i)));
			}
		}
	}
}

SCENARIO("TC-369: INFO and CONFIG report the memory settings",
		 "[commands][maxmemory]") {
	GIVEN("a limit, a policy and some evictions") {
		LimitedServer s(limit_of(10, MaxMemoryPolicy::AllKeysLru));
		s.fill("k", 12);
		REQUIRE(s.run({"SET", "new", "v"}) == "+OK\r\n");

		THEN("INFO memory shows the limit and the policy") {
			const auto info = s.run({"INFO", "memory"});
			CHECK_THAT(info, ContainsSubstring("used_memory:1100\r\n"));
			CHECK_THAT(info, ContainsSubstring("maxmemory:1000\r\n"));
			CHECK_THAT(info,
					   ContainsSubstring("maxmemory_policy:allkeys-lru\r\n"));
		}

		THEN("INFO stats counts the evicted keys") {
			CHECK_THAT(s.run({"INFO", "stats"}),
					   ContainsSubstring("evicted_keys:2\r\n"));
		}

		THEN("CONFIG GET returns the settings") {
			CHECK(s.run({"CONFIG", "GET", "maxmemory*"}) ==
				  "*6\r\n$9\r\nmaxmemory\r\n$4\r\n1000\r\n"
				  "$16\r\nmaxmemory-policy\r\n$11\r\nallkeys-lru\r\n"
				  "$17\r\nmaxmemory-samples\r\n$1\r\n5\r\n");
		}

		WHEN("CONFIG SET changes them") {
			CHECK(s.run({"CONFIG", "SET", "maxmemory-policy", "noeviction"}) ==
				  "+OK\r\n");
			CHECK(s.run({"CONFIG", "SET", "maxmemory", "500"}) == "+OK\r\n");

			THEN("they apply to the next write") {
				CHECK(s.memory.settings().max_bytes == 500);
				CHECK_FALSE(s.server.db.is_tracking_lru());
				CHECK(s.run({"SET", "x", "v"}) == OOM);
			}
		}

		WHEN("CONFIG SET is given a bad value") {
			THEN("it is refused and nothing changes") {
				CHECK_THAT(s.run({"CONFIG", "SET", "maxmemory-policy", "lfu"}),
						   StartsWith("-ERR Invalid argument 'lfu'"));
				CHECK_THAT(s.run({"CONFIG", "SET", "maxmemory-samples", "0"}),
						   StartsWith("-ERR Invalid argument '0'"));
				CHECK_THAT(s.run({"CONFIG", "SET", "maxmemory", "-1"}),
						   StartsWith("-ERR Invalid argument '-1'"));
				CHECK(s.memory.settings().policy ==
					  MaxMemoryPolicy::AllKeysLru);
				CHECK(s.memory.settings().max_bytes == 1000);
			}
		}
	}

	GIVEN("a bare server with no limit attached") {
		test::Server server;

		THEN("INFO reports no limit") {
			const auto info = server.run({"INFO", "memory"});
			CHECK_THAT(info, ContainsSubstring("maxmemory:0\r\n"));
			CHECK_THAT(info,
					   ContainsSubstring("maxmemory_policy:noeviction\r\n"));
		}
	}
}

SCENARIO("A large cut of the limit is worked off over several commands",
		 "[commands][maxmemory]") {
	GIVEN("far more keys than the limit allows") {
		const std::size_t over = MemoryLimit::MAX_EVICTIONS_PER_COMMAND + 50;
		LimitedServer s(limit_of(10, MaxMemoryPolicy::AllKeysLru));
		s.fill("k", static_cast<int>(10 + over));

		WHEN("one write arrives") {
			THEN("it runs after at most the per-command number of evictions") {
				CHECK(s.run({"SET", "a", "v"}) == "+OK\r\n");
				CHECK(s.server.db.evicted_keys() ==
					  MemoryLimit::MAX_EVICTIONS_PER_COMMAND);
				CHECK(s.run({"SET", "b", "v"}) == "+OK\r\n");
				CHECK(s.server.db.size() == 11);
			}
		}
	}
}
