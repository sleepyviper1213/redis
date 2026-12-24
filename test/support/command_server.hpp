#pragma once
/**
 * \file
 * Support for the command tests: a server held in-process, with no sockets and
 * no event loop, and checks on the replies it gives.
 */
#include "common/store/database.hpp"
#include "server/commands.hpp"
#include "server/persistence/snapshot_manager.hpp"
#include "server/stats.hpp"
#include "temp_file.hpp"

#include <catch2/matchers/catch_matchers_templated.hpp>

#include <chrono>
#include <cstdint>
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
	std::string run(std::vector<std::string> argv);

	/// Give the existing \p key a deadline already past, without waiting
	/// (DX-93): with expiry off the deadline is stored, not acted on, so the
	/// key is due but still there.
	void make_due(const std::string &key);
};

/// The number in an integer reply (":1500\r\n" gives 1500); fails the test if
/// the reply is anything else.
std::int64_t integer_reply(std::string_view reply);

/// How much scheduling delay a TTL check absorbs. TTL counts down
/// on the real clock (DX-93), so a test that sets a deadline and reads it back
/// a moment later can see it a second or two lower on a loaded CI runner.
inline constexpr std::chrono::seconds TTL_MARGIN{2};

/// Matches a TTL or PTTL reply that is \p left, or up to \p margin less: the
/// time that passed since the deadline was set. Like WithinAbs for floating
/// point, but one-sided, because a deadline cannot have more time left than it
/// was given. A "no deadline" (-1) or "no key" (-2) reply never matches.
class WithinTtlMatcher final : public Catch::Matchers::MatcherGenericBase {
public:
	/// The time a reply should show, how much less it may be, and the unit
	/// the reply counts in.
	struct Window {
		std::chrono::milliseconds left;
		std::chrono::milliseconds margin;
		std::chrono::milliseconds unit;
	};

	explicit WithinTtlMatcher(Window window);

	[[nodiscard]]
	bool match(std::string_view reply) const;

private:
	/// Private as in MatcherGenericBase: Catch2 calls it through toString().
	[[nodiscard]]
	std::string describe() const override;

	Window window_;
};

/// CHECK_THAT(server.run({"TTL", key}), WithinTtl(100s)).
[[nodiscard]]
WithinTtlMatcher WithinTtl(std::chrono::seconds seconds,
						   std::chrono::seconds margin = TTL_MARGIN);

/// CHECK_THAT(server.run({"PTTL", key}), WithinPttl(5000ms)).
[[nodiscard]]
WithinTtlMatcher WithinPttl(std::chrono::milliseconds left,
							std::chrono::milliseconds margin = TTL_MARGIN);

} // namespace redis::test
