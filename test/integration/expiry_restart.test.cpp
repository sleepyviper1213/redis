// Key expiry across a restart. These are two phases of one scenario, run by
// scripts/test/test_expiry_server.sh with a server restart between them, so
// both are hidden from the normal run ([.]). Scenario IDs are those of
// docs/features/key_expiry/test_plan.md; issue #43.
//
//   [restart-write]   TC-122: keys expire by the sweep (the script then checks
//                     the trace log); TC-117: keys with deadlines are saved
//   [restart-verify]  TC-117, TC-118: after the restart, a key kept its
//                     deadline and a key whose deadline passed while the
//                     server was down is not restored
//
// The server is another process, so its clock and its sweep are the real ones.
// The sweep is polled for, the deadline that survives is absolute, and a
// machine too slow for the short deadline fails the write phase and says so.
#include "core/chrono/wall_clock.hpp"
#include "support/redis_fixture.hpp"
#include "support/test_client.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>

#include <chrono>
#include <optional>
#include <string_view>

using Catch::Matchers::ContainsSubstring;
using redis::WallClock;
using std::chrono::seconds;
using std::chrono::year;

namespace {
/// Still ahead after any restart in a test.
constexpr WallClock::time_point FAR_DEADLINE =
	std::chrono::sys_days{year{2100} / std::chrono::January / 1};
/// Long enough to outlast the SAVE on a loaded machine. The script waits longer
/// than this (SHORT_DEADLINE_S) before it starts the second server.
constexpr std::chrono::milliseconds SHORT_DEADLINE = seconds{5};

/// The time \p key has left; nothing if it is missing or has no deadline.
std::optional<std::chrono::milliseconds> time_left(TestClient &client,
												   std::string_view key) {
	const auto pttl = integer(client, fmt::format("PTTL {}", key));
	if (pttl < 0) return std::nullopt;
	return std::chrono::milliseconds{pttl};
}
} // namespace

TEST_CASE_METHOD(RedisTestFixture,
				 "TC-117, TC-118, TC-122: expire keys, then save some",
				 "[restart-write][.]") {
	// TC-122: nobody reads these. Their names are distinctive so the script can
	// check that the trace log never repeats them.
	for (int i = 0; i < 20; ++i) {
		const auto key = fmt::format("secret_expiring_{}", i);
		REQUIRE(client.send("SET %s v PX 50", key.c_str()).ok);
	}
	// DBSIZE does not look keys up, so only the sweep brings it down.
	REQUIRE(wait_for([&] { return integer(client, "DBSIZE") == 0; }));

	// TC-117, TC-118: one case with the sweep above, because a second flush
	// would drop what this saves.
	const auto far_deadline = fmt::format(
		"SET live v PXAT {}", FAR_DEADLINE.time_since_epoch().count());
	const auto short_deadline =
		fmt::format("SET short v PX {}", SHORT_DEADLINE.count());
	REQUIRE(client.send(far_deadline.c_str()).ok);
	REQUIRE(client.send("SET plain v").ok);
	REQUIRE(client.send(short_deadline.c_str()).ok);
	REQUIRE(client.send("SAVE").value == "OK");

	// A save leaves out keys already due. Still here after it, `short` is in
	// the snapshot, and the verify phase does test that the load skips it.
	REQUIRE(client.send("EXISTS short").value == "1");
}

TEST_CASE("TC-118: a key whose deadline passed while the server was down is "
		  "not restored",
		  "[restart-verify][.]") {
	TestClient client;
	REQUIRE(client.is_connected());

	// In this order. A restored `short` is either still counted by DBSIZE or
	// already swept, and then counted by expired_keys. Looking it up first
	// would remove it and hide the difference.
	CHECK(integer(client, "DBSIZE") == 2);
	CHECK_THAT(client.send("INFO stats").value,
			   ContainsSubstring("expired_keys:0\r\n"));

	CHECK(client.send("EXISTS short").value == "0");
	CHECK(client.send("TTL short").value == "-2");
}

TEST_CASE("TC-117: keys keep their value and absolute deadline over a restart",
		  "[restart-verify][.]") {
	TestClient client;
	REQUIRE(client.is_connected());

	SECTION("a key with a deadline") {
		CHECK(client.send("GET live").value == "v");

		// The server read the same clock between these two readings, so its
		// deadline lies between them, each moved by the time left.
		const auto before = WallClock::now();
		const auto left   = time_left(client, "live");
		const auto after  = WallClock::now();
		REQUIRE(left.has_value());
		CHECK(before + left.value() <= FAR_DEADLINE);
		CHECK(after + left.value() >= FAR_DEADLINE);
	}

	SECTION("a key without one") {
		CHECK(client.send("GET plain").value == "v");
		CHECK(client.send("TTL plain").value == "-1");
	}
}
