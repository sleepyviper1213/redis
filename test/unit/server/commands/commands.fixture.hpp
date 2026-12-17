#pragma once
#include "common/resp/value.hpp"
#include "common/store/database.hpp"
#include "core/utils/parse_number.hpp"
#include "server/commands.hpp"
#include "server/persistence/snapshot_manager.hpp"
#include "server/stats.hpp"
#include "support/temp_file.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_templated.hpp>
#include <fmt/chrono.h>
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
	CommandContext ctx{.db                    = db,
					   .persistence           = persistence,
					   .is_config_set_enabled = true,
					   .stats                 = &stats};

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

/// How much scheduling delay a TTL check absorbs. TTL counts down
/// on the real clock (DX-93), so a test that sets a deadline and reads it back
/// a moment later can see it a second or two lower on a loaded CI runner.
inline constexpr std::chrono::seconds TTL_MARGIN{2};

/// Matches a TTL reply that is \p seconds, or up to \p margin less: the
/// time that passed since the deadline was set. Like WithinAbs for floating
/// point, but one-sided, because a deadline cannot have more time left than it
/// was given. A "no deadline" (-1) or "no key" (-2) reply never matches.
class WithinTtlMatcher final : public Catch::Matchers::MatcherGenericBase {
public:
	WithinTtlMatcher(std::chrono::seconds seconds, std::chrono::seconds margin)
		: seconds_(seconds), margin_(margin) {}

	[[nodiscard("ignoring whether the TTL matches wastes the call")]]
	bool match(std::string_view reply) const {
		constexpr std::string_view END = "\r\n";
		if (!reply.starts_with(':') || !reply.ends_with(END)) return false;
		const auto number =
			parse_integer(reply.substr(1, reply.size() - 1 - END.size()));
		if (!number || *number < 0) return false;
		const std::chrono::seconds left{*number};
		return left <= seconds_ && left >= seconds_ - margin_;
	}

	[[nodiscard("dropping the description wastes the call")]]
	std::string describe() const override {
		return fmt::format("is a TTL of {}, or up to {} less",
						   seconds_,
						   margin_);
	}

private:
	std::chrono::seconds seconds_;
	std::chrono::seconds margin_;
};

/// CHECK_THAT(server.run({"TTL", key}), WithinTtl(100s)).
[[nodiscard("dropping the matcher wastes the call")]]
inline WithinTtlMatcher WithinTtl(std::chrono::seconds seconds,
								  std::chrono::seconds margin = TTL_MARGIN) {
	return {seconds, margin};
}

} // namespace redis::test
