#include "common/resp/crlf.hpp"
#include "common/store/allocator.hpp"
#include "server/net/guard.hpp"
#include "server/net/net_limits.hpp"
#include "support/command_server.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>

#include <string>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

using namespace redis;

namespace {
// The bulk string's payload, without its "$<n>\r\n" header and trailing CRLF.
std::string payload(const std::string &reply) {
	using resp::CRLF;
	const auto start = reply.find(CRLF) + CRLF.size();
	return reply.substr(start, reply.size() - start - CRLF.size());
}
} // namespace

SCENARIO("INFO reports the server's state", "[commands][info]") {
	GIVEN("a server that has run some commands") {
		test::Server server;
		server.run({"SET", "a", "1"});
		server.run({"SET", "b", "2"});
		server.run({"EXPIRE", "b", "100"});
		server.run({"NOSUCHCOMMAND"});

		WHEN("INFO is called without a section") {
			const auto text = payload(server.run({"INFO"}));

			THEN("every section is present") {
				for (const char *title : {"# Server",
										  "# Clients",
										  "# Stats",
										  "# Persistence",
										  "# Keyspace"})
					CHECK_THAT(text, ContainsSubstring(title));
			}
			AND_THEN("it counts the commands that ran, not the unknown one") {
				// SET, SET, EXPIRE; INFO itself is counted after it replies.
				CHECK_THAT(text,
						   ContainsSubstring("total_commands_processed:3\r\n"));
			}
		}

		WHEN("INFO names one section") {
			const auto text = payload(server.run({"INFO", "keyspace"}));

			THEN("only that section is returned") {
				CHECK_THAT(text, StartsWith("# Keyspace\r\n"));
				CHECK_THAT(text, !ContainsSubstring("# Stats"));
			}
		}

		WHEN("INFO names a section that does not exist") {
			THEN("the reply is empty") {
				CHECK(server.run({"INFO", "nope"}) == "$0\r\n\r\n");
			}
		}
	}
}

SCENARIO("INFO counts lookups and times each command", "[commands][info]") {
	GIVEN("a server with one key") {
		test::Server server;
		server.run({"SET", "a", "1"});
		const auto hits   = server.db.keyspace_hits();
		const auto misses = server.db.keyspace_misses();

		WHEN("one existing and one missing key are read") {
			server.run({"GET", "a"});
			server.run({"GET", "nokey"});
			server.run({"GET", "a"});

			THEN("the hits and misses are counted") {
				const auto text = payload(server.run({"INFO", "stats"}));
				CHECK_THAT(text,
						   ContainsSubstring(
							   fmt::format("keyspace_hits:{}\r\n", hits + 2)));
				CHECK_THAT(text,
						   ContainsSubstring(fmt::format(
							   "keyspace_misses:{}\r\n", misses + 1)));
			}
		}

		WHEN("INFO is asked for commandstats") {
			server.run({"GET", "a"});
			server.run({"GET", "a"});

			THEN("each command has its calls and time") {
				const auto text = payload(server.run({"INFO", "commandstats"}));
				CHECK_THAT(text, StartsWith("# Commandstats\r\n"));
				CHECK_THAT(text,
						   ContainsSubstring("cmdstat_get:calls=2,usec="));
				CHECK_THAT(text,
						   ContainsSubstring("cmdstat_set:calls=1,usec="));
			}
			AND_THEN("the default sections leave it out") {
				CHECK_THAT(payload(server.run({"INFO"})),
						   !ContainsSubstring("# Commandstats"));
				CHECK_THAT(payload(server.run({"INFO", "all"})),
						   ContainsSubstring("# Commandstats"));
			}
		}
	}
}

SCENARIO("INFO reports the memory the keyspace holds", "[commands][info]") {
	GIVEN("a server") {
		test::Server server;
		// The tables keep their buckets after a delete, so let them grow first.
		server.run({"SET", "warm", "up"});
		server.run({"DEL", "warm"});

		WHEN("a large value is stored and then deleted") {
			const auto before = DefaultAllocator::bytes_in_use();
			server.run({"SET", "big", std::string(100'000, 'x')});
			const auto during = DefaultAllocator::bytes_in_use();
			server.run({"DEL", "big"});
			const auto after = DefaultAllocator::bytes_in_use();

			THEN("used_memory rises by at least the value, and falls back") {
				CHECK(during >= before + 100'000);
				CHECK(after == before);
			}
			AND_THEN("INFO memory reports the figure") {
				const auto text = payload(server.run({"INFO", "memory"}));
				CHECK_THAT(text,
						   StartsWith(fmt::format(
							   "# Memory\r\nused_memory:{}\r\n", after)));
				CHECK_THAT(text, ContainsSubstring("used_memory_human:"));
			}
		}
	}
}

SCENARIO("INFO reports connections when there is a network",
		 "[commands][info]") {
	GIVEN("a server whose guard admits one client and refuses another") {
		test::Server server;
		NetGuard guard(NetLimits{.max_clients = 1});
		server.ctx.guard  = &guard;
		const auto ticket = guard.admit();
		REQUIRE(ticket.has_value());
		REQUIRE(!guard.admit().has_value());
		guard.record(Violation::TooManyClients, "peer", 2);

		WHEN("INFO is called") {
			const auto text = payload(server.run({"INFO", "clients", "stats"}));

			THEN("clients and connection totals are reported") {
				CHECK_THAT(text, ContainsSubstring("connected_clients:1\r\n"));
				CHECK_THAT(text, ContainsSubstring("maxclients:1\r\n"));
				CHECK_THAT(text,
						   ContainsSubstring("rejected_connections:1\r\n"));
				CHECK_THAT(
					text,
					ContainsSubstring("total_connections_received:2\r\n"));
			}
		}
	}
}
