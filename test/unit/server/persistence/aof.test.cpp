#include "common/resp/value.hpp"
#include "common/store/database.hpp"
#include "common/store/database_fwd.hpp"
#include "core/chrono/deadline_timer.hpp"
#include "core/chrono/elapsed_timer.hpp"
#include "core/config.hpp"
#include "server/commands/args.hpp"
#include "server/commands/command.hpp"
#include "server/commands/handler.hpp"
#include "server/memory_limit.hpp"
#include "server/memory_limit_settings.hpp"
#include "server/persistence/aof_config.hpp"
#include "server/persistence/append_only_file.hpp"
#include "server/persistence/persist_error.hpp"
#include "server/persistence/snapshot_manager.hpp"
#include "support/command_server.hpp"
#include "support/temp_file.hpp"
#include "support/wait.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/base.h>
#include <fmt/format.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

using namespace redis;
namespace fs = std::filesystem;

namespace {

/// DISCARDTHENTHROW: calls discard(), then throws what the dispatcher does
/// not catch, so the command never reaches command_ran().
resp::Value discard_then_throw(CommandContext &ctx, Args /*args*/) {
	ctx.aof->discard();
	throw std::runtime_error("escaped the dispatcher");
}

constexpr std::array TEST_COMMANDS{
	CommandInfo{
		.name = "DISCARDTHENTHROW", .fn = discard_then_throw, .arity = 1},
};

/// A keyspace logging to (and loaded from) the append-only files in \p dir.
/// Constructing another one over the same directory is a restart.
struct AofServer {
	explicit AofServer(const fs::path &dir, const fs::path &snapshot,
					   FsyncPolicy fsync = FsyncPolicy::no)
		: persistence(snapshot),
		  aof(AofConfig{.dir = dir, .fsync = fsync}, snapshot) {}

	/// Replay the files; separate from the constructor so a test can look at
	/// the failure.
	std::expected<void, persistence::PersistError> start() {
		return aof.load(ctx, handler);
	}

	/// One batch of one command: its reply, with the log written out.
	std::string run(const std::vector<std::string> &argv) {
		auto reply = handler.execute(ctx, resp::Value::from_raw_array(argv));
		aof.after_batch();
		return reply;
	}

	/// What the newest incremental file holds.
	std::string log() const { return test::contents_of(aof.files().back()); }

	Database db;
	SnapshotManager persistence;
	CommandHandler handler{TEST_COMMANDS};
	CommandContext ctx{.db = db, .persistence = persistence};
	AppendOnlyFile aof;
};

/// Appends \p argv to \p out as it appears in the log.
void append_logged(std::string &out, const std::vector<std::string> &argv) {
	auto to = std::back_inserter(out);
	fmt::format_to(to, "*{}\r\n", argv.size());
	for (const auto &arg : argv)
		fmt::format_to(to, "${}\r\n{}\r\n", arg.size(), arg);
}

/// A command as it appears in the log.
std::string logged(const std::vector<std::string> &argv) {
	std::string out;
	append_logged(out, argv);
	return out;
}

/// Several commands as they appear in the log, one after the other. Not an
/// overload of logged(): a braced pair like {"DEL", "k"} also converts to a
/// std::string (its iterator-pair constructor), so the call could go wrong.
std::string
logged_all(std::initializer_list<std::vector<std::string>> commands) {
	std::string out;
	for (const auto &argv : commands) append_logged(out, argv);
	return out;
}

/// Replaying the files in \p dir into a fresh keyspace.
struct Restarted : AofServer {
	explicit Restarted(const fs::path &dir, const fs::path &snapshot)
		: AofServer(dir, snapshot) {
		const auto started = start();
		REQUIRE(started.has_value());
	}
};
} // namespace

SCENARIO("Write commands are logged", "[aof]") {
	GIVEN("a server with an append-only file") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer server(dir.path(), snapshot.path());
		REQUIRE(server.start().has_value());

		WHEN("it runs reads, writes and a write that fails") {
			CHECK(server.run({"SET", "a", "1"}) == "+OK\r\n");
			CHECK(server.run({"GET", "a"}) == "$1\r\n1\r\n");
			CHECK(server.run({"INCR", "a"}) == ":2\r\n");
			CHECK_THAT(server.run({"LPUSH", "a", "x"}),
					   StartsWith("-WRONGTYPE"));
			CHECK(server.run({"DEL", "a"}) == ":1\r\n");

			THEN("only the writes that succeeded are in the log, in order") {
				CHECK(server.log() ==
					  logged_all(
						  {{"SET", "a", "1"}, {"INCR", "a"}, {"DEL", "a"}}));
			}
		}
	}
}

SCENARIO("Commands that cannot be replayed as received", "[aof]") {
	GIVEN("a server with an append-only file") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer server(dir.path(), snapshot.path());
		REQUIRE(server.start().has_value());

		WHEN("TC-112: SET has a relative expiry") {
			server.run({"SET", "k", "v", "EX", "100"});

			THEN("the log has the absolute deadline") {
				const auto log = server.log();
				CHECK_THAT(log, ContainsSubstring("PXAT"));
				CHECK_THAT(log, !ContainsSubstring("EX\r\n"));
			}
		}

		WHEN("TC-111: EXPIRE is used") {
			server.run({"SET", "k", "v"});
			server.run({"EXPIRE", "k", "100"});

			THEN("the log has PEXPIREAT") {
				const auto log = server.log();
				CHECK_THAT(log, ContainsSubstring("PEXPIREAT"));
				CHECK_THAT(log, !ContainsSubstring("\r\nEXPIRE\r\n"));
			}
		}

		WHEN("EXPIRE deletes the key because the time has passed") {
			server.run({"SET", "k", "v"});
			server.run({"PEXPIREAT", "k", "1"});

			THEN("the log has DEL") {
				CHECK(server.log() ==
					  logged_all({{"SET", "k", "v"}, {"DEL", "k"}}));
			}
		}

		WHEN("SPOP removes random members") {
			server.run({"SADD", "s", "a", "b", "c"});
			server.run({"SPOP", "s", "2"});

			THEN("a replay leaves the same member behind") {
				const auto remaining = server.run({"SMEMBERS", "s"});
				CHECK_THAT(server.log(), ContainsSubstring("SREM"));
				CHECK_THAT(server.log(), !ContainsSubstring("SPOP"));

				// A restart, not a second server: the first lets go of the
				// directory.
				server.aof.close();
				Restarted again(dir.path(), snapshot.path());
				CHECK(again.run({"SMEMBERS", "s"}) == remaining);
			}
		}
	}
}

SCENARIO("A restart gets back what was logged", "[aof]") {
	GIVEN("a server that logged every kind of value") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		std::optional<DeadlineTimer> deadline;
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			server.run({"SET", "str", "hello"});
			server.run({"MSET", "x", "1", "y", "2"});
			server.run({"INCRBY", "x", "41"});
			server.run({"APPEND", "str", " world"});
			server.run({"RPUSH", "list", "a", "b", "c"});
			server.run({"LPOP", "list"});
			server.run({"SADD", "set", "m"});
			server.run({"HSET", "hash", "f", "v"});
			server.run({"SET", "ttl", "v", "EX", "100"});
			server.run({"DEL", "y"});
			deadline = server.db.expiry("ttl");
			REQUIRE(deadline.has_value());
		}

		WHEN("another server starts over the same files") {
			Restarted server(dir.path(), snapshot.path());

			THEN("the keyspace is the same") {
				CHECK(server.run({"GET", "str"}) == "$11\r\nhello world\r\n");
				CHECK(server.run({"GET", "x"}) == "$2\r\n42\r\n");
				CHECK(server.run({"EXISTS", "y"}) == ":0\r\n");
				CHECK(server.run({"LRANGE", "list", "0", "-1"}) ==
					  "*2\r\n$1\r\nb\r\n$1\r\nc\r\n");
				CHECK(server.run({"SISMEMBER", "set", "m"}) == ":1\r\n");
				CHECK(server.run({"HGET", "hash", "f"}) == "$1\r\nv\r\n");
			}

			AND_THEN("the deadline is the original, not one from the restart") {
				// To the millisecond: one renewed at the restart would be
				// later.
				CHECK(server.db.expiry("ttl") == deadline);
			}

			AND_THEN("it keeps logging after the old commands") {
				server.run({"SET", "more", "1"});
				server.aof.close();
				Restarted third(dir.path(), snapshot.path());
				CHECK(third.run({"GET", "more"}) == "$1\r\n1\r\n");
				CHECK(third.run({"GET", "str"}) == "$11\r\nhello world\r\n");
			}
		}
	}
}

SCENARIO("A replay does not depend on when it runs", "[aof]") {
	GIVEN("a key that expired before the restart, and one that was persisted") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			// The log of commands that ran before k's deadline, replayed after
			// it: with expiry off, k is alive for the INCR and the PERSIST
			// although its deadline is in 1970.
			server.db.set_expiry_enabled(false);
			server.run({"SET", "k", "5", "PXAT", "1"});
			REQUIRE(server.run({"INCR", "k"}) == ":6\r\n");
			REQUIRE(server.run({"PERSIST", "k"}) == ":1\r\n");
			server.db.set_expiry_enabled(true);
			// gone is found expired by a read, which logs a DEL; INCR then
			// starts over from 1.
			server.run({"SET", "gone", "5", "PXAT", "1"});
			REQUIRE(server.run({"GET", "gone"}) == "$-1\r\n");
			REQUIRE(server.run({"INCR", "gone"}) == ":1\r\n");
		}

		WHEN("TC-116: the files are replayed after the deadlines") {
			Restarted server(dir.path(), snapshot.path());

			THEN("commands saw the keys as they were") {
				CHECK(server.run({"GET", "k"}) == "$1\r\n6\r\n");
				CHECK(server.run({"GET", "gone"}) == "$1\r\n1\r\n");
			}
		}
	}
}

SCENARIO("A log that ends in the middle of a command", "[aof]") {
	GIVEN("a log with a torn last command") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		fs::path incr;
		std::string whole;
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			server.run({"SET", "a", "1"});
			incr  = server.aof.files().back();
			whole = server.log();
		}
		{
			std::ofstream out(incr, std::ios::binary | std::ios::app);
			out << "*3\r\n$3\r\nSET\r\n$1\r\nb";
		}

		WHEN("the server starts") {
			Restarted server(dir.path(), snapshot.path());

			THEN("the torn command is cut off and the rest is kept") {
				CHECK(server.run({"GET", "a"}) == "$1\r\n1\r\n");
				CHECK(server.run({"EXISTS", "b"}) == ":0\r\n");
				CHECK(fs::file_size(incr) == whole.size());
			}
		}
	}

	GIVEN("a log with a command that cannot be parsed") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		fs::path incr;
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			server.run({"SET", "a", "1"});
			incr = server.aof.files().back();
		}
		{
			std::ofstream out(incr, std::ios::binary | std::ios::app);
			out << "*x\r\n";
		}

		WHEN("the server starts") {
			AofServer server(dir.path(), snapshot.path());

			THEN("it refuses to") { CHECK_FALSE(server.start().has_value()); }
		}
	}
}

SCENARIO("Turning the append-only file on keeps the snapshot", "[aof]") {
	GIVEN("a snapshot written by a server without AOF") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		{
			test::Server plain;
			plain.run({"SET", "old", "1"});
			// Saved to the path the AOF server will be given.
			SnapshotManager manager(snapshot.path());
			REQUIRE(manager.save(plain.db).has_value());
		}

		WHEN("a server starts with AOF over it") {
			{
				AofServer server(dir.path(), snapshot.path());
				REQUIRE(server.start().has_value());
				CHECK(server.run({"GET", "old"}) == "$1\r\n1\r\n");
				server.run({"SET", "new", "2"});
			}

			THEN("the snapshot's keys survive a restart without it") {
				fs::remove(snapshot.path());
				Restarted server(dir.path(), snapshot.path());
				CHECK(server.run({"GET", "old"}) == "$1\r\n1\r\n");
				CHECK(server.run({"GET", "new"}) == "$1\r\n2\r\n");
			}
		}
	}
}

SCENARIO("Rewriting the log", "[aof][rewrite][fork]") {
#if REDIS_WINDOWS
	SKIP("BGREWRITEAOF forks, and Windows cannot");
#else
	constexpr int INCREMENTS = 100;
	GIVEN("a server with a long log") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		WHEN("it is rewritten while commands keep coming") {
			{
				AofServer server(dir.path(), snapshot.path());
				REQUIRE(server.start().has_value());
				for (int i = 0; i < INCREMENTS; ++i)
					server.run({"INCR", "counter"});
				server.run({"SET", "keep", "me"});

				REQUIRE(server.aof.start_rewrite(server.db).has_value());
				server.run(
					{"INCR", "counter"}); // after the fork: not in the base
				REQUIRE(test::wait_for([&server] {
					server.aof.poll();
					return !server.aof.is_rewrite_in_progress();
				}));

				THEN("the files are one base and one short incremental log") {
					const auto files = server.aof.files();
					REQUIRE(files.size() == 2);
					CHECK_THAT(files[0].filename().string(),
							   ContainsSubstring("base"));
					CHECK(server.log() == logged({"INCR", "counter"}));
				}
			}

			THEN("a server starting over the rewritten files lost nothing") {
				Restarted server(dir.path(), snapshot.path());
				CHECK(server.run({"GET", "counter"}) == "$3\r\n101\r\n");
				CHECK(server.run({"GET", "keep"}) == "$2\r\nme\r\n");
			}
		}
	}
#endif
}

SCENARIO("A keyspace that tracks its expiry", "[aof][database]") {
	GIVEN("a key with a deadline in the past, expiry disabled") {
		Database db;
		db.set("k", String("v"));
		db.set_expiry_enabled(false);
		db.track_expired(true);
		(void)db.set_expiry("k",
							DeadlineTimer::after(-std::chrono::seconds{1}));

		THEN("the key is kept") {
			CHECK(db.contains("k"));
			CHECK(db.active_expire_cycle(10) == 0);
			CHECK_FALSE(db.has_expired());
		}

		WHEN("expiry is enabled") {
			db.set_expiry_enabled(true);

			THEN("the key goes, and is remembered") {
				CHECK_FALSE(db.contains("k"));
				std::vector<std::string> expired;
				db.drain_expired(
					[&](std::string_view key) { expired.emplace_back(key); });
				CHECK(expired == std::vector<std::string>{"k"});
				CHECK_FALSE(db.has_expired());
			}
		}
	}
}

SCENARIO("A manifest cannot point outside the append-only directory",
		 "[aof][security]") {
	GIVEN(
		"a directory with a manifest and a file beside it that must survive") {
		test::TempDir dir;
		test::TempFile snapshot;
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			server.run({"SET", "a", "1"});
		}
		const fs::path precious = dir.path().parent_path() / "precious.txt";
		std::ofstream(precious) << "keep me";

		const auto start_with = [&](const std::string &manifest) {
			std::ofstream(dir.path() / "appendonly.manifest", std::ios::trunc)
				<< manifest;
			AofServer server(dir.path(), snapshot.path());
			return server.start();
		};

		WHEN("an incremental file name climbs out of the directory") {
			const auto started = start_with("incr ../precious.txt\nseq 1\n");
			THEN("the server refuses to start and leaves the file alone") {
				REQUIRE_FALSE(started);
				CHECK(started.error().kind ==
					  persistence::PersistKind::ManifestBadIncr);
				CHECK(started.error().quoted == "../precious.txt");
				CHECK(fmt::format("{}", started.error())
						  .contains("bad incremental file name"));
				CHECK(fs::file_size(precious) == 7);
			}
		}
		WHEN("a base file name is a path or not one of the server's names") {
			for (const char *name : {"../x.snap",
									 "/etc/passwd",
									 "sub/appendonly.1.base.snap",
									 "appendonly..base.snap",
									 "appendonly.1x.base.snap",
									 "other.snap"}) {
				const auto started = start_with(fmt::format(
					"base {}\nincr appendonly.1.incr.aof\nseq 1\n", name));
				THEN(fmt::format("it is refused: {}", name)) {
					REQUIRE_FALSE(started);
					CHECK(started.error().kind ==
						  persistence::PersistKind::ManifestBadBase);
					CHECK(started.error().quoted == name);
					CHECK(fmt::format("{}", started.error())
							  .contains("bad base file name"));
				}
			}
		}
		WHEN("the names are the server's own") {
			const auto started =
				start_with("incr appendonly.1.incr.aof\nseq 1\n");
			THEN("it starts") { CHECK(started); }
		}

		std::error_code ignored;
		fs::remove(precious, ignored);
	}
}

SCENARIO("One server at a time uses the directory", "[aof][security]") {
	GIVEN("a server that has started over a directory") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer first(dir.path(), snapshot.path());
		REQUIRE(first.start().has_value());

		WHEN("a second one starts over the same directory") {
			AofServer second(dir.path(), snapshot.path());
			const auto started = second.start();

			THEN("it refuses, and the first carries on undisturbed") {
				REQUIRE_FALSE(started);
				CHECK(started.error().kind == persistence::PersistKind::InUse);
				CHECK(started.error().path == dir.path());
				CHECK(fmt::format("{}", started.error())
						  .contains("in use by another server"));
				CHECK(first.run({"SET", "a", "1"}) == "+OK\r\n");
				CHECK(first.log() == logged({"SET", "a", "1"}));
			}
		}

		WHEN("the first one is closed") {
			first.aof.close();
			AofServer second(dir.path(), snapshot.path());

			THEN("the directory is free for the next") {
				CHECK(second.start().has_value());
			}
		}
	}
}

SCENARIO("The server's files are private, and links are not followed",
		 "[aof][security]") {
#if REDIS_WINDOWS
	SKIP("file modes and symbolic links are not what they are on POSIX");
#else
	GIVEN("a file elsewhere that must survive") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		const test::TempFile precious;
		std::ofstream(precious.path()) << "keep me";

		WHEN("a link is planted where the manifest is written first") {
			fs::create_directories(dir.path());
			fs::create_symlink(precious.path(),
							   dir.path() / "appendonly.manifest.tmp");
			AofServer server(dir.path(), snapshot.path());

			THEN(
				"the server starts and the file behind the link is untouched") {
				REQUIRE(server.start().has_value());
				CHECK(test::contents_of(precious.path()) == "keep me");
				CHECK_FALSE(fs::is_symlink(dir.path() / "appendonly.manifest"));
			}
		}

		WHEN("the server makes the directory and its files") {
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			const auto mode = [](const fs::path &path) {
				return fs::status(path).permissions() & fs::perms::mask;
			};

			THEN("only its owner can use them") {
				constexpr auto FILE_MODE =
					fs::perms::owner_read | fs::perms::owner_write;
				CHECK(mode(dir.path()) == fs::perms::owner_all);
				CHECK(mode(dir.path() / "appendonly.manifest") == FILE_MODE);
				CHECK(mode(server.aof.files().back()) == FILE_MODE);
			}
		}

		WHEN("the log it would append to has been replaced by a link") {
			fs::path incr;
			{
				AofServer server(dir.path(), snapshot.path());
				REQUIRE(server.start().has_value());
				server.run({"SET", "a", "1"});
				incr = server.aof.files().back();
			}
			fs::remove(incr);
			fs::create_symlink(precious.path(), incr);
			AofServer again(dir.path(), snapshot.path());
			const auto started = again.start();

			THEN("it refuses to start, and the file behind the link is "
				 "untouched") {
				REQUIRE_FALSE(started);
				CHECK(started.error().kind ==
					  persistence::PersistKind::CannotOpen);
				CHECK(started.error().cause);
				CHECK(
					fmt::format("{}", started.error()).contains("cannot open"));
				CHECK(test::contents_of(precious.path()) == "keep me");
			}
		}
	}
#endif
}

namespace {
std::size_t occurrences(const std::string &text, const std::string &part) {
	size_t count = 0;
	for (auto at = text.find(part); at != std::string::npos;
		 at      = text.find(part, at + part.size()))
		++count;
	return count;
}
} // namespace

SCENARIO("A deadline already past is logged", "[aof][expiry]") {
	GIVEN("a server with an append-only file and a key") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer server(dir.path(), snapshot.path());
		REQUIRE(server.start().has_value());
		server.run({"SET", "k", "old"});

		WHEN("TC-113: EXPIRE gets a zero amount, then SET gets a PXAT in the "
			 "past") {
			CHECK(server.run({"EXPIRE", "k", "0"}) == ":1\r\n");
			CHECK(server.run({"SET", "k", "v", "PXAT", "1"}) == "+OK\r\n");

			THEN("EXPIRE is logged as a DEL; SET as received, then a DEL "
				 "once the key is read (#48)") {
				CHECK(server.run({"EXISTS", "k"}) == ":0\r\n");
				server.aof.log_expired(server.db);
				server.aof.after_batch();
				CHECK(server.log() ==
					  logged_all({{"SET", "k", "old"},
								  {"DEL", "k"},
								  {"SET", "k", "v", "PXAT", "1"},
								  {"DEL", "k"}}));
			}
		}
	}
}

SCENARIO("Only an EXPIRE that was applied is logged", "[aof][expiry]") {
	GIVEN("a server with an append-only file and a key with a deadline") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer server(dir.path(), snapshot.path());
		REQUIRE(server.start().has_value());
		server.run({"SET", "k", "v"});
		server.run({"PEXPIREAT", "k", "4102444800000"});

		WHEN("TC-270: GT refuses one deadline and accepts another (#41)") {
			CHECK(server.run({"EXPIRE", "k", "50", "GT"}) == ":0\r\n");
			CHECK(server.run({"PEXPIREAT", "k", "4102444801000", "GT"}) ==
				  ":1\r\n");
			CHECK(server.run({"EXPIRE", "nokey", "10", "NX"}) == ":0\r\n");

			THEN("the log holds the SET and the two that were applied, "
				 "nothing for the refused ones") {
				CHECK(server.log() ==
					  logged_all({{"SET", "k", "v"},
								  {"PEXPIREAT", "k", "4102444800000"},
								  {"PEXPIREAT", "k", "4102444801000"}}));
			}
		}
	}
}

SCENARIO("A discard does not outlive its command", "[aof][expiry]") {
	GIVEN("a server with an append-only file") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer server(dir.path(), snapshot.path());
		REQUIRE(server.start().has_value());

		WHEN("a command called discard() but never reached command_ran()") {
			CHECK_THROWS_AS(server.run({"DISCARDTHENTHROW"}),
							std::runtime_error);

			AND_WHEN("the next command starts and a write runs") {
				server.run({"SET", "a", "b"});

				THEN("the write is logged") {
					CHECK(server.log() == logged({"SET", "a", "b"}));
				}
			}
		}
	}
}

SCENARIO("A key that expires is logged as DEL, once", "[aof][expiry]") {
	GIVEN("two keys that expire and one that does not") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		AofServer server(dir.path(), snapshot.path());
		REQUIRE(server.start().has_value());
		// A past PXAT keeps the key until it is read or swept (TC-263), so
		// both are due without waiting (DX-93).
		server.run({"SET", "by_access", "v", "PXAT", "1"});
		server.run({"SET", "by_sweep", "v", "PXAT", "1"});
		server.run({"SET", "kept", "v"});

		WHEN("TC-114: one is found by a read and the other by the sweep") {
			CHECK(server.run({"GET", "by_access"}) == "$-1\r\n");
			REQUIRE(server.db.active_expire_cycle(100) == 1);
			server.aof.log_expired(server.db);
			server.aof.after_batch();

			THEN("the log has one DEL for each, and none for the kept key") {
				const auto log = server.log();
				CHECK(occurrences(log, logged({"DEL", "by_access"})) == 1);
				CHECK(occurrences(log, logged({"DEL", "by_sweep"})) == 1);
				CHECK(occurrences(log, logged({"DEL", "kept"})) == 0);
			}
		}
	}
}

SCENARIO("A replay does not extend a lifetime", "[aof][expiry]") {
	GIVEN("a key set to live 100 seconds, and a restart a moment later") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		std::optional<DeadlineTimer> before;
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			server.run({"SET", "k", "v", "EX", "100"});
			before = server.db.expiry("k");
			REQUIRE(before.has_value());
		}
		// A deadline counted again from the replay would now be a later one.
		test::wait_until_expired(
			DeadlineTimer::after(std::chrono::milliseconds{2}));

		WHEN("TC-115: the files are replayed") {
			const Restarted server(dir.path(), snapshot.path());

			THEN("the deadline is the same instant") {
				const auto after = server.db.expiry("k");
				REQUIRE(after.has_value());
				CHECK(after.value().since_unix_epoch() ==
					  before.value().since_unix_epoch());
			}
		}
	}
}

SCENARIO("The once-a-second sync thread stops with the log", "[aof][fsync]") {
	// The thread waits one second between syncs. A close that waited the period
	// out would not fit in this; a close that wakes it does, with room for a
	// slow disk.
	constexpr auto CLOSE_LIMIT = std::chrono::milliseconds{700};

	GIVEN("a log with appendfsync everysec") {
		const test::TempDir dir;
		const test::TempFile snapshot;

		WHEN("TC-297: it is closed after some writes") {
			std::chrono::milliseconds took{};
			{
				AofServer server(
					dir.path(), snapshot.path(), FsyncPolicy::everysec);
				REQUIRE(server.start().has_value());
				server.run({"SET", "a", "1"});
				server.run({"INCR", "a"});
				const ElapsedTimer timer;
				server.aof.close();
				took = timer.elapsed<std::chrono::milliseconds>();
			}

			THEN("close() returns inside the sync period") {
				CHECK(took < CLOSE_LIMIT);
			}

			AND_THEN("every write is replayed") {
				Restarted again(dir.path(), snapshot.path());
				CHECK(again.run({"GET", "a"}) == "$1\r\n2\r\n");
			}
		}

		WHEN("TC-297: it is destroyed without close()") {
			{
				AofServer server(
					dir.path(), snapshot.path(), FsyncPolicy::everysec);
				REQUIRE(server.start().has_value());
				server.run({"SET", "a", "1"});
			}

			THEN("the thread has ended and every write is replayed") {
				Restarted again(dir.path(), snapshot.path());
				CHECK(again.run({"GET", "a"}) == "$1\r\n1\r\n");
			}
		}
	}
}

// A save writes only live keys, so the setup must finish before the deadline:
// excluded under the sanitizers (DX-93).
SCENARIO("A base keeps a deadline that passes before the restart",
		 "[aof][expiry][timing]") {
	constexpr auto DEADLINE_MS = "500";
	GIVEN("a base with a short deadline and a logged command on that key") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		DeadlineTimer deadline = DeadlineTimer::never();
		{
			// The snapshot the server had before AOF was turned on: it becomes
			// the base on the first start.
			test::Server plain;
			plain.run({"SET", "short", "v", "PX", DEADLINE_MS});
			plain.run({"SET", "kept", "v"});
			deadline = plain.db.expiry("short").value();
			SnapshotManager manager(snapshot.path());
			REQUIRE(manager.save(plain.db).has_value());
		}
		{
			AofServer server(dir.path(), snapshot.path());
			REQUIRE(server.start().has_value());
			// Still before the deadline: the key is there to be appended to.
			REQUIRE(server.run({"APPEND", "short", "x"}) == ":2\r\n");
		}
		test::wait_until_expired(deadline);

		WHEN("TC-119: the files are replayed after the deadline") {
			Restarted server(dir.path(), snapshot.path());

			THEN("the logged command found the key, so it kept its deadline") {
				CHECK(server.db.size() == 2);
				CHECK(server.db.expiring() == 1);
			}

			AND_THEN("the key expires once a command looks at it, and a DEL is "
					 "logged") {
				CHECK(server.run({"GET", "short"}) == "$-1\r\n");
				CHECK(server.db.expired_keys() == 1);
				server.aof.log_expired(server.db);
				server.aof.after_batch();
				CHECK(occurrences(server.log(), logged({"DEL", "short"})) == 1);
				CHECK(server.run({"GET", "kept"}) == "$1\r\nv\r\n");
			}
		}
	}
}

namespace {
/// A MemoryLimit for \p db that counts 100 bytes per key.
MemoryLimit per_key_limit(Database &db, std::size_t keys) {
	MemoryLimit limit({}, [&db] noexcept { return db.size() * 100; });
	limit.configure(
		{.max_bytes = keys * 100, .policy = MaxMemoryPolicy::AllKeysLru}, db);
	return limit;
}

std::set<std::string> keys_of(const Database &db) {
	std::set<std::string> keys;
	db.for_each([&](std::string_view key,
					const Object & /*value*/,
					const auto & /*deadline*/) { keys.emplace(key); });
	return keys;
}
} // namespace

SCENARIO("TC-370: evictions are logged as DEL, and a replay evicts nothing",
		 "[aof][maxmemory]") {
	GIVEN("a server with an append-only file and a limit of two keys") {
		const test::TempDir dir;
		const test::TempFile snapshot;
		std::set<std::string> before;
		{
			AofServer server(dir.path(), snapshot.path());
			MemoryLimit limit = per_key_limit(server.db, 2);
			server.ctx.memory = &limit;
			REQUIRE(server.start().has_value());
			for (const char *key : {"a", "b", "c", "d"})
				REQUIRE(server.run({"SET", key, "v"}) == "+OK\r\n");
			REQUIRE(server.db.evicted_keys() == 1);
			before = keys_of(server.db);

			THEN("the evicted key is logged as a DEL before the write") {
				const std::set<std::string> all{"a", "b", "c", "d"};
				std::string evicted;
				for (const auto &key : all)
					if (!before.contains(key)) evicted = key;
				CHECK(server.log() == logged_all({{"SET", "a", "v"},
												  {"SET", "b", "v"},
												  {"SET", "c", "v"},
												  {"DEL", evicted},
												  {"SET", "d", "v"}}));
			}
		}

		WHEN("it restarts under a limit of one key") {
			AofServer server(dir.path(), snapshot.path());
			MemoryLimit limit = per_key_limit(server.db, 1);
			server.ctx.memory = &limit;
			REQUIRE(server.start().has_value());

			THEN(
				"the replay reaches the keyspace it logged, evicting nothing") {
				CHECK(keys_of(server.db) == before);
				CHECK(server.db.evicted_keys() == 0);
			}
		}
	}
}
