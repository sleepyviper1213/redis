#include "server/commands/handler.hpp"

#include "common/resp/value.hpp"
#include "server/commands/args.hpp"
#include "server/commands/command.hpp"
#include "support/captured_log.hpp"
#include "support/command_server.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>

#include <array>
#include <cstdint>
#include <new>
#include <string>
#include <string_view>
#include <vector>

using Catch::Matchers::EndsWith;
using Catch::Matchers::StartsWith;

using namespace redis;

namespace {
// A command that runs out of memory while it works out its reply.
resp::Value runs_out_of_memory(CommandContext & /*ctx*/, Args /*args*/) {
	throw std::bad_alloc();
}

constexpr std::array EXTRA{
	CommandInfo{.name = "OOMTEST", .fn = runs_out_of_memory, .arity = 1}};
} // namespace

SCENARIO("Malformed requests get RESP error replies", "[commands]") {
	GIVEN("a command handler") {
		test::Server server;
		const CommandHandler handler;

		WHEN("the request is an empty array") {
			const auto reply = handler.execute(
				server.ctx, resp::Value::from_array(resp::Value::Array{}));
			THEN("it is rejected instead of indexing past the end") {
				CHECK_THAT(reply, StartsWith("-ERR Protocol error"));
				CHECK_THAT(reply, EndsWith("\r\n"));
			}
		}

		WHEN("an argument is not a string") {
			const auto reply = handler.execute(
				server.ctx,
				resp::Value::from_array({resp::Value::from_bulk_string("GET"),
										 resp::Value::from_integer(1)}));
			THEN("it is rejected") {
				CHECK_THAT(reply, StartsWith("-ERR Protocol error"));
			}
		}

		WHEN("the command is unknown or has the wrong arity") {
			THEN("the errors match Redis' wording") {
				CHECK(server.run({"NOPE", "a", "b"}) ==
					  "-ERR unknown command 'NOPE', with args beginning with: "
					  "'a' 'b' \r\n");
				CHECK(server.run({"GET", "a", "b"}) ==
					  "-ERR wrong number of arguments for 'get' command\r\n");
			}
		}
	}
}

SCENARIO("Command names are matched without regard to case",
		 "[commands][dispatch]") {
	GIVEN("a keyspace holding one key") {
		test::Server server;
		REQUIRE(server.run({"set", "k", "v"}) == "+OK\r\n");

		THEN("lower and mixed case names find their command") {
			CHECK(server.run({"get", "k"}) == "$1\r\nv\r\n");
			CHECK(server.run({"GeT", "k"}) == "$1\r\nv\r\n");
			CHECK(server.run({"strlen", "k"}) == ":1\r\n");
		}

		THEN("an unknown name is echoed back as the client sent it") {
			CHECK(server.run({"NoSuchCmd"}) ==
				  "-ERR unknown command 'NoSuchCmd', with args beginning with: "
				  "\r\n");
			CHECK(server.run({""}) ==
				  "-ERR unknown command '', with args beginning with: \r\n");
		}

		THEN("a name longer than any command is unknown, not truncated") {
			const std::string longer(40, 'a');
			CHECK(server.run({longer}) ==
				  fmt::format("-ERR unknown command '{}', with args beginning "
							  "with: \r\n",
							  longer));
			// A long name must not match a real command by prefix.
			const std::string long_get =
				fmt::format("GET{}", std::string(40, 'x'));
			CHECK(server.run({long_get}) ==
				  fmt::format("-ERR unknown command '{}', with args beginning "
							  "with: \r\n",
							  long_get));
		}

		THEN("the echoed name and arguments stop at 128 bytes, as in Redis") {
			const std::string name(200, 'n');
			const std::string arg(100, 'a');
			// The second argument gets only what is left of the 128: 128 - 103.
			CHECK(server.run({name, arg, arg, arg}) ==
				  fmt::format("-ERR unknown command '{}', with args beginning "
							  "with: '{}' '{}' \r\n",
							  std::string(128, 'n'),
							  arg,
							  std::string(25, 'a')));
		}
	}
}

SCENARIO("A reply is appended to the caller's buffer", "[commands][dispatch]") {
	GIVEN("a handler and a buffer that already holds a reply") {
		const CommandHandler handler;
		test::Server server;
		std::string out = "+earlier\r\n";

		WHEN("two requests run against it") {
			const std::vector<std::string> ping{"PING"};
			const std::vector<std::string> set{"SET", "k", "v"};
			handler.execute(server.ctx, resp::Value::from_raw_array(ping), out);
			handler.execute(server.ctx, resp::Value::from_raw_array(set), out);

			THEN("their replies follow, in order, and nothing is lost") {
				CHECK(out == "+earlier\r\n+PONG\r\n+OK\r\n");
			}
		}
	}
}

SCENARIO("A command that runs out of memory", "[commands][handler]") {
	GIVEN("a handler with a command that runs out of memory") {
		test::Server server;
		const CommandHandler handler{EXTRA};
		// Replies of earlier requests in the same pipelined batch.
		std::string replies = "+OK\r\n";

		WHEN("it is executed") {
			const std::array<std::string_view, 1> argv{"OOMTEST"};
			handler.execute(server.ctx, Args{argv}, replies);

			THEN("it is answered with an error, earlier replies kept") {
				CHECK(replies ==
					  "+OK\r\n-OOM command not allowed: out of memory\r\n");
			}

			AND_THEN("the next request in the batch runs normally") {
				const std::array<std::string_view, 1> ping{"PING"};
				handler.execute(server.ctx, Args{ping}, replies);
				CHECK(replies ==
					  "+OK\r\n-OOM command not allowed: out of memory\r\n"
					  "+PONG\r\n");
			}
		}
	}
}

SCENARIO("Each command is traced with its client and number",
		 "[commands][handler][trace]") {
	GIVEN("a client label and its command count") {
		test::CapturedLog log;
		test::Server server;
		std::uint64_t seen       = 0;
		server.ctx.client        = "s1 127.0.0.1:5000";
		server.ctx.commands_seen = &seen;

		WHEN("it sets a key, in lower case, and reads it back") {
			server.run({"set", "k", "v"});
			server.run({"get", "k"});
			const std::string text = log.text();

			THEN("each command has a line before and after, numbered") {
				CHECK(seen == 2);
				CHECK_THAT(
					text,
					test::ContainsInOrder({"s1 127.0.0.1:5000 #1 SET 3",
										   "s1 127.0.0.1:5000 #1 SET ok 5B ",
										   "s1 127.0.0.1:5000 #2 GET 2",
										   "s1 127.0.0.1:5000 #2 GET ok 7B "}));
			}
		}
	}
}

SCENARIO("Trace holds no client data", "[commands][handler][trace]") {
	GIVEN("a traced client") {
		test::CapturedLog log;
		test::Server server;
		server.ctx.client = "s1 127.0.0.1:5000";

		WHEN("it sends a key, a value and an unknown command name") {
			server.run({"SET", "secretkey", "secretvalue"});
			server.run({"secretname", "x"});
			const std::string text = log.text();

			THEN("none of them is in the log, and the unknown name is '?'") {
				using Catch::Matchers::ContainsSubstring;
				CHECK_THAT(text, ContainsSubstring("SET ok"));
				CHECK_THAT(text, ContainsSubstring("? rejected"));
				CHECK_THAT(text, !ContainsSubstring("secretkey"));
				CHECK_THAT(text, !ContainsSubstring("secretvalue"));
				CHECK_THAT(text, !ContainsSubstring("secretname"));
			}
		}
	}
}

SCENARIO("PING with too many arguments", "[commands][handler]") {
	GIVEN("a server") {
		test::Server server;
		THEN("it is refused, naming the command in lower case") {
			CHECK(server.run({"PING", "a", "b"}) ==
				  "-ERR wrong number of arguments for 'ping' command\r\n");
		}
	}
}
