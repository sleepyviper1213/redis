#include "core/logging.hpp"
#include "server/log_channels.hpp"
#include "support/command_server.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <spdlog/common.h>

#include <string>

using Catch::Matchers::StartsWith;

using namespace redis;

namespace {
/// Logging at info while it lives, then at the level it found: the level is
/// the process's, so a test that fails must put it back too.
class LoggingAtInfo {
public:
	LoggingAtInfo() : before_(logging::level()) {
		REQUIRE(logging::set_level("info"));
	}

	LoggingAtInfo(const LoggingAtInfo &)            = delete;
	LoggingAtInfo &operator=(const LoggingAtInfo &) = delete;

	~LoggingAtInfo() { (void)logging::set_level(before_); }

private:
	std::string before_;
};
} // namespace

SCENARIO("Changing the log level at runtime", "[commands][config]") {
	GIVEN("a server logging at info") {
		const LoggingAtInfo logging_at_info;
		test::Server server;

		WHEN("CONFIG SET loglevel names a level") {
			const auto reply =
				server.run({"CONFIG", "SET", "loglevel", "debug"});

			THEN("it applies to the default logger and every channel") {
				CHECK(reply == "+OK\r\n");
				CHECK(logging::level() == "debug");
				for (const auto which : logging::ALL_CHANNELS)
					CHECK(logging::logger_for(which).level() ==
						  spdlog::level::debug);
			}

			AND_THEN("CONFIG GET reports it") {
				CHECK(server.run({"CONFIG", "GET", "loglevel"}) ==
					  "*2\r\n$8\r\nloglevel\r\n$5\r\ndebug\r\n");
			}
		}

		WHEN("the level is not one") {
			const auto reply =
				server.run({"CONFIG", "SET", "loglevel", "loud"});

			THEN("it is refused and nothing changes") {
				CHECK(reply == "-ERR Invalid argument 'loud' for CONFIG SET "
							   "'loglevel'\r\n");
				CHECK(logging::level() == "info");
			}
		}

		WHEN("another parameter is set") {
			const auto reply = server.run({"CONFIG", "SET", "port", "1"});

			THEN("it is refused") {
				CHECK_THAT(reply,
						   StartsWith("-ERR Unsupported CONFIG parameter"));
			}
		}
	}
}

SCENARIO("CONFIG SET is off unless the operator enables it",
		 "[commands][config][security]") {
	GIVEN("a server started without --enable-config-set") {
		const LoggingAtInfo logging_at_info;
		test::Server server;
		server.ctx.is_config_set_enabled = false;

		WHEN("a client tries to change the log level") {
			const auto reply =
				server.run({"CONFIG", "SET", "loglevel", "trace"});

			THEN("it is refused and nothing changes") {
				CHECK_THAT(reply, StartsWith("-ERR CONFIG SET is disabled"));
				CHECK(logging::level() == "info");
			}
		}
		WHEN("a client reads settings") {
			THEN("CONFIG GET still works") {
				CHECK(server.run({"CONFIG", "GET", "loglevel"}) ==
					  "*2\r\n$8\r\nloglevel\r\n$4\r\ninfo\r\n");
			}
		}
	}
}
