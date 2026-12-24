#include "common/resp/crlf.hpp"
#include "core/utils/parse_number.hpp"
#include "support/command_server.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_quantifiers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>

#include <array>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using Catch::Matchers::AnyTrue;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

using namespace redis;

namespace {
/// The payloads of every bulk string in a reply, so a bulk "a" gives "a". An
/// array header is skipped.
std::vector<std::string> bulk_payloads(std::string_view reply) {
	std::vector<std::string> out;
	size_t at = reply.find('$');
	while (at != std::string_view::npos) {
		const size_t line_end = reply.find(resp::CRLF, at);
		const auto parsed =
			parse_integer(reply.substr(at + 1, line_end - at - 1));
		REQUIRE(parsed.has_value());
		const auto length = static_cast<size_t>(*parsed);
		out.emplace_back(reply.substr(line_end + 2, length));
		at = reply.find('$', line_end + 2 + length + 2);
	}
	return out;
}

std::string member(int n) { return fmt::format("m{}", n); }
} // namespace

SCENARIO("Adding and removing set members", "[commands][set]") {
	GIVEN("an empty keyspace") {
		test::Server server;

		WHEN("members are added, some twice") {
			const auto added = server.run({"SADD", "s", "a", "b", "a"});

			THEN("duplicates are counted once") {
				CHECK(added == ":2\r\n");
				CHECK(server.run({"SCARD", "s"}) == ":2\r\n");
				CHECK(server.run({"SISMEMBER", "s", "a"}) == ":1\r\n");
				CHECK(server.run({"SISMEMBER", "s", "z"}) == ":0\r\n");
			}

			AND_WHEN("every member is removed") {
				const auto removed = server.run({"SREM", "s", "a", "b", "z"});

				THEN("only existing members count and the set is deleted") {
					CHECK(removed == ":2\r\n");
					CHECK(server.run({"EXISTS", "s"}) == ":0\r\n");
				}
			}
		}
	}
}

SCENARIO("Intersecting sets", "[commands][set]") {
	GIVEN("two overlapping sets") {
		test::Server server;
		REQUIRE(server.run({"SADD", "x", "a", "b", "c"}) == ":3\r\n");
		REQUIRE(server.run({"SADD", "y", "b", "c", "d"}) == ":3\r\n");

		WHEN("they are intersected") {
			const auto both = server.run({"SINTER", "x", "y"});

			THEN("the shared members are returned") {
				CHECK_THAT(both, StartsWith("*2\r\n"));
				CHECK_THAT(both, ContainsSubstring("$1\r\nb\r\n"));
				CHECK_THAT(both, ContainsSubstring("$1\r\nc\r\n"));
			}
		}

		WHEN("one of the keys is missing") {
			THEN("the intersection is empty") {
				CHECK(server.run({"SINTER", "x", "missing"}) == "*0\r\n");
			}

			AND_WHEN("a later key holds another type") {
				REQUIRE(server.run({"SET", "str", "v"}) == "+OK\r\n");

				THEN("every key is still type-checked, as in Redis") {
					CHECK(
						server.run({"SINTER", "missing", "str"}) ==
						"-WRONGTYPE Operation against a key holding the wrong "
						"kind of value\r\n");
				}
			}
		}
	}
}

SCENARIO("Popping random members", "[commands][set]") {
	GIVEN("a set of three members") {
		test::Server server;
		REQUIRE(server.run({"SADD", "s", "a", "b", "c"}) == ":3\r\n");

		WHEN("one member is popped") {
			const auto popped = server.run({"SPOP", "s"});

			THEN("it is one of the members and is removed") {
				const std::array is_member{popped == "$1\r\na\r\n",
										   popped == "$1\r\nb\r\n",
										   popped == "$1\r\nc\r\n"};
				INFO(popped);
				CHECK_THAT(is_member, AnyTrue());
				CHECK(server.run({"SCARD", "s"}) == ":2\r\n");
			}
		}

		WHEN("more members are popped than the set holds") {
			const auto popped = server.run({"SPOP", "s", "5"});

			THEN("all are returned and the set is deleted") {
				CHECK_THAT(popped, StartsWith("*3\r\n"));
				CHECK(server.run({"EXISTS", "s"}) == ":0\r\n");
			}
		}
	}
}

// TC-344: what SPOP and SINTER promise must hold on either set table
// (REDIS_SET_TABLE), at a size where the table has rehashed many times.
SCENARIO("A large set keeps its behaviour", "[commands][set]") {
	constexpr int members = 1000;

	GIVEN("a set of 1000 members") {
		test::Server server;
		for (int i = 0; i < members; ++i)
			REQUIRE(server.run({"SADD", "big", member(i)}) == ":1\r\n");

		WHEN("members are popped one at a time until it is empty") {
			std::set<std::string> seen;
			for (int i = 0; i < members; ++i) {
				const auto popped = bulk_payloads(server.run({"SPOP", "big"}));
				REQUIRE(popped.size() == 1);
				seen.insert(popped.front());
			}

			THEN("every member came back exactly once and the set is gone") {
				CHECK(seen.size() == static_cast<size_t>(members));
				CHECK(*seen.begin() != "");
				CHECK(server.run({"EXISTS", "big"}) == ":0\r\n");
			}
		}

		WHEN("a count of members is popped") {
			const auto popped =
				bulk_payloads(server.run({"SPOP", "big", "300"}));

			THEN("exactly that many distinct members are removed") {
				CHECK(std::set<std::string>(popped.begin(), popped.end())
						  .size() == 300);
				CHECK(server.run({"SCARD", "big"}) == ":700\r\n");
				for (const auto &gone : popped)
					CHECK(server.run({"SISMEMBER", "big", gone}) == ":0\r\n");
			}
		}

		WHEN("it is intersected with a set that shares every fifth member") {
			for (int i = 0; i < 2 * members; i += 5)
				REQUIRE(server.run({"SADD", "fifth", member(i)}) == ":1\r\n");
			const auto both =
				bulk_payloads(server.run({"SINTER", "big", "fifth"}));

			THEN("exactly the shared members are returned") {
				std::set<std::string> expected;
				for (int i = 0; i < members; i += 5) expected.insert(member(i));
				CHECK(std::set<std::string>(both.begin(), both.end()) ==
					  expected);
				CHECK(both.size() == expected.size());
			}
		}
	}
}

// TC-345 (ADR-0015): a set that has been popped from keeps its members and its
// intersections, whichever table it is on now. With REDIS_SET_TABLE=convert the
// popped set has become node-based and "fresh" is still flat, so SINTER also
// crosses the two representations.
SCENARIO("A set popped once keeps its members and intersections",
		 "[commands][set]") {
	constexpr int members = 1000;

	GIVEN("a set that has been popped once and a set that never was") {
		test::Server server;
		for (int i = 0; i < members; ++i)
			REQUIRE(server.run({"SADD", "popped", member(i)}) == ":1\r\n");
		for (int i = 0; i < 2 * members; i += 5)
			REQUIRE(server.run({"SADD", "fresh", member(i)}) == ":1\r\n");
		const auto taken = bulk_payloads(server.run({"SPOP", "popped"}));
		REQUIRE(taken.size() == 1);

		WHEN("every member is asked for") {
			THEN("only the popped one is gone") {
				CHECK(server.run({"SCARD", "popped"}) == ":999\r\n");
				for (int i = 0; i < members; ++i) {
					const bool gone = member(i) == taken.front();
					CHECK(server.run({"SISMEMBER", "popped", member(i)}) ==
						  (gone ? ":0\r\n" : ":1\r\n"));
				}
			}
		}

		WHEN("they are intersected") {
			const auto both =
				bulk_payloads(server.run({"SINTER", "popped", "fresh"}));

			THEN("the shared members are returned, less the popped one") {
				std::set<std::string> expected;
				for (int i = 0; i < members; i += 5) expected.insert(member(i));
				expected.erase(taken.front());
				CHECK(std::set<std::string>(both.begin(), both.end()) ==
					  expected);
				CHECK(both.size() == expected.size());
			}
		}

		WHEN("the popped member is added again") {
			THEN("it counts once and the set is whole again") {
				CHECK(server.run({"SADD", "popped", taken.front()}) ==
					  ":1\r\n");
				CHECK(server.run({"SCARD", "popped"}) == ":1000\r\n");
			}
		}
	}
}

SCENARIO("SPOP with a bad argument count or count value", "[commands][set]") {
	GIVEN("a set") {
		test::Server server;
		REQUIRE(server.run({"SADD", "s", "a"}) == ":1\r\n");

		THEN("too many arguments are refused") {
			CHECK(server.run({"SPOP", "s", "1", "2"}) ==
				  "-ERR wrong number of arguments for 'spop' command\r\n");
		}
		THEN("a negative or non-numeric count is out of range") {
			CHECK(server.run({"SPOP", "s", "-1"}) ==
				  "-ERR value is out of range, must be positive\r\n");
			CHECK(server.run({"SPOP", "s", "x"}) ==
				  "-ERR value is out of range, must be positive\r\n");
		}
	}
}
