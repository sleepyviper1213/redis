#pragma once
#include "support/temp_file.hpp"
#include "common/resp/value.hpp"
#include "server/commands.hpp"
#include "server/persistence/snapshot_manager.hpp"
#include "common/store/database.hpp"
#include "core/utils/parse_number.hpp"
#include "server/stats.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace redis::test {

/// Everything a command needs, in-process: no sockets, no event loop.
struct Server {
	TempFile dump;
	Database db;
	SnapshotManager persistence{dump.path()};
	ServerStats stats;
	CommandContext ctx{.db                 = db,
					   .persistence        = persistence,
					   .is_config_set_enabled = true,
					   .stats              = &stats};

	/// Run one command and return the RESP-encoded reply, exactly the bytes
	/// a client would receive.
	std::string run(std::vector<std::string> argv) {
		static const CommandHandler handler;
		return handler.execute(ctx, resp::Value::from_raw_array(argv));
	}
};

/// The number in an integer reply (":1500\r\n" gives 1500); fails the test if
/// the reply is anything else.
inline int64_t integer_reply(std::string_view reply) {
	constexpr std::string_view END = "\r\n";
	REQUIRE(reply.starts_with(':'));
	REQUIRE(reply.ends_with(END));
	const auto number =
		parse_integer(reply.substr(1, reply.size() - 1 - END.size()));
	REQUIRE(number.has_value());
	return *number;
}

} // namespace redis::test
