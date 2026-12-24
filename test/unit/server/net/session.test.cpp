#include "server/net/detail/session.hpp"

#include "core/config.hpp"
#include "core/size_units.hpp"
#include "core/utils/parse_number.hpp"
#include "server/net/detail/sessions.hpp"
#include "server/net/guard.hpp"
#include "server/net/net_limits.hpp"
#include "server/services.hpp"
#include "support/captured_log.hpp"
#include "support/loopback.hpp"
#include "support/temp_file.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_quantifiers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>
#include <stdexec/execution.hpp>

#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ctre.hpp>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace redis;
namespace asio = boost::asio;
using asio::ip::tcp;
using test::Heard;

namespace {

/**
 * \brief One session served over a real loopback connection, in-process:
 * the server side runs on the fixture's I/O thread, and the test is the
 * client.
 */
class SessionFixture {
public:
	/// With \p is_threaded, commands run on a keyspace thread of their own (as
	/// with --io-threads above 1); otherwise inline on the session's thread.
	explicit SessionFixture(NetLimits limits = {}, bool is_threaded = false)
		: services_(std::make_shared<Services>(file_.path(), is_threaded,
											   std::nullopt, limits)),
		  sessions_(context_.executor()),
		  client_(connect_and_serve()) {}

	SessionFixture(const SessionFixture &)            = delete;
	SessionFixture &operator=(const SessionFixture &) = delete;

	~SessionFixture() {
		sessions_.stop();
		if (!drained_) drain_within(std::chrono::seconds{5});
	}

	NetGuard &guard() { return services_->guard; }

	/// The test's end of the connection.
	test::Client &client() { return client_; }

	/// Stores \p value under the key k, from the client.
	void store(std::string_view value) {
		client_.send(fmt::format("*3\r\n$3\r\nSET\r\n$1\r\nk\r\n${}\r\n{}\r\n",
								 value.size(),
								 value));
		REQUIRE(client_.read_exactly(5, std::chrono::seconds{10}) == "+OK\r\n");
	}

	/// Asks for more than the connection holds, and reads none of it: 32 GETs
	/// of a 4 MiB value are 128 MiB of replies, more than the socket buffers at
	/// either end, so the server's write stalls.
	void ask_for_too_much() {
		store(std::string(4 * MiB, 'x'));
		std::string gets;
		for (int i = 0; i < 32; ++i) gets += "*2\r\n$3\r\nGET\r\n$1\r\nk\r\n";
		client_.send(gets);
	}

	/// Cancels the session, as the listener's stop() does.
	void stop() { sessions_.stop(); }

	/// Requires the session to finish within \p limit; see
	/// test::require_finishes_within.
	void drain_within(std::chrono::milliseconds limit) {
		test::require_finishes_within(
			sessions_.drained(), limit, "The session");
		drained_ = true;
	}

	/// Runs \p fn on the keyspace thread, blocking until it has: how a test
	/// holds that thread busy, or reads the keyspace where it lives.
	/// \tparam F The callable's type.
	template <std::invocable F>
	auto on_keyspace(F fn) {
		auto result = stdexec::sync_wait(services_->keyspace.run_on(
			std::move(fn), stdexec::inline_scheduler{}));
		if constexpr (!std::is_void_v<std::invoke_result_t<F>>)
			return std::get<0>(result.value());
	}

	/// How many keys the keyspace holds, read on its own thread.
	size_t keys() {
		return on_keyspace([this] { return services_->db.size(); });
	}

private:
	/// Connects a client to a session served by this fixture, as the listener
	/// would serve it: on a strand of its own.
	test::Client connect_and_serve() {
		tcp::acceptor acceptor(context_.io(),
							   {asio::ip::make_address("127.0.0.1"), 0});
		auto accepted = acceptor.async_accept(asio::make_strand(context_.io()),
											  asio::use_future);
		test::Client connected(context_.io(), acceptor.local_endpoint().port());
		tcp::socket server_side = accepted.get();
		// A small send buffer, so a big reply is only partly taken at once and
		// the session has to send the rest asynchronously.
		boost::system::error_code ignored;
		server_side.set_option(asio::socket_base::send_buffer_size(4 * KiB),
							   ignored);
		sessions_.serve(std::move(server_side), services_);
		return connected;
	}

	test::TempFile file_;
	std::shared_ptr<Services> services_;
	test::RunningContext context_;
	detail::Sessions sessions_;
	bool drained_ = false;
	/// Declared last, so closed first.
	test::Client client_;
};

} // namespace

SCENARIO("A session answers over a real connection", "[net][session]") {
	GIVEN("a connected client") {
		SessionFixture fixture;

		WHEN("it sends PING") {
			THEN("it is answered, and again on the same connection") {
				CHECK(fixture.client().is_ping_answered());
				CHECK(fixture.client().is_ping_answered());
			}
		}

		WHEN("the client hangs up") {
			CHECK(fixture.client().is_ping_answered());
			fixture.client().close();

			THEN("the session ends by itself") {
				fixture.drain_within(std::chrono::seconds{3});
			}
		}

		WHEN("the server is asked to stop") {
			CHECK(fixture.client().is_ping_answered());
			fixture.stop();
			std::string data;

			THEN("the connection is closed and the session finishes") {
				CHECK(fixture.client().listen(std::chrono::seconds{3}, data) ==
					  Heard::Closed);
				fixture.drain_within(std::chrono::seconds{3});
			}
		}
	}
}

SCENARIO("A session closes idle clients", "[net][session][timeout]") {
	GIVEN("a one second idle limit") {
		SessionFixture fixture(
			NetLimits{.idle_timeout = std::chrono::seconds{1}});

		WHEN("the client says nothing") {
			std::string data;
			const auto heard =
				fixture.client().listen(std::chrono::seconds{4}, data);

			THEN("the server hangs up and counts the violation") {
				CHECK(heard == Heard::Closed);
				CHECK(fixture.guard().count(Violation::IdleTimeout) == 1);
				fixture.drain_within(std::chrono::seconds{3});
			}
		}

		WHEN("the client keeps talking, each request inside the limit") {
			bool all_answered = true;
			for (int i = 0; i < 4; ++i) {
				// 4 x 0.6 s outlives the 1 s limit: the timer must be
				// re-armed every round, not run from the connection's start.
				std::this_thread::sleep_for(std::chrono::milliseconds{600});
				all_answered =
					all_answered && fixture.client().is_ping_answered();
			}

			THEN("it is never closed for idling") {
				CHECK(all_answered);
				CHECK(fixture.guard().count(Violation::IdleTimeout) == 0);
			}
		}
	}

	GIVEN("no idle limit") {
		SessionFixture fixture;

		WHEN("the client stays quiet for a while") {
			std::string data;
			const auto heard =
				fixture.client().listen(std::chrono::milliseconds{1500}, data);

			THEN("it is left alone and still served") {
				CHECK(heard == Heard::Silence);
				CHECK(fixture.guard().count(Violation::IdleTimeout) == 0);
				CHECK(fixture.client().is_ping_answered());
			}
		}
	}
}

SCENARIO("A session closes clients whose requests are not answered in time",
		 "[net][session][timeout]") {
	GIVEN("a one second request limit") {
		SessionFixture fixture(
			NetLimits{.request_timeout = std::chrono::seconds{1}});

		WHEN("the client is answered in time") {
			THEN("nothing is counted") {
				CHECK(fixture.client().is_ping_answered());
				CHECK(fixture.client().is_ping_answered());
				CHECK(fixture.guard().count(Violation::RequestTimeout) == 0);
			}
		}
	}

	GIVEN("a one second request limit, and a busy keyspace thread") {
		SessionFixture fixture(
			NetLimits{.request_timeout = std::chrono::seconds{1}}, true);
		std::latch is_busy{1};
		std::latch may_finish{1};
		const std::jthread busy([&] {
			fixture.on_keyspace([&] {
				is_busy.count_down();
				may_finish.wait();
			});
		});
		is_busy.wait();

		WHEN("the client sends a write, which waits behind that job") {
			fixture.client().send("*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$1\r\nv\r\n");
			std::string data;
			const auto heard =
				fixture.client().listen(std::chrono::seconds{4}, data);
			// Only now, so that the write was waiting for the whole limit; and
			// before any check, so that a failed one cannot leave it held.
			may_finish.count_down();

			THEN(
				"the server hangs up and counts it, and the write never runs") {
				CHECK(heard == Heard::Closed);
				CHECK(fixture.guard().count(Violation::RequestTimeout) == 1);
				fixture.drain_within(std::chrono::seconds{3});
				// The delivery guarantee: a batch still queued when the limit
				// runs out is dropped, not applied late.
				CHECK(fixture.keys() == 0);
			}
		}
	}

#if !REDIS_WINDOWS
	// Windows loopback takes even 128 MiB in one write_some, unread, so a
	// write never stalls there; the finite socket buffers of Linux and macOS
	// do stall it.
	GIVEN("a one second request limit") {
		SessionFixture fixture(
			NetLimits{.request_timeout = std::chrono::seconds{1}});

		WHEN("the client asks for more than the connection holds, unread") {
			fixture.ask_for_too_much();

			THEN("the server abandons the write, hangs up and counts it") {
				// The limit is 1s; this only bounds a hang. Under TSan, making
				// and writing 128 MiB of replies alone can take longer than 6s.
				fixture.drain_within(REDIS_TSAN ? std::chrono::seconds{20}
												: std::chrono::seconds{6});
				CHECK(fixture.guard().count(Violation::RequestTimeout) == 1);
			}
		}
	}
#endif

	GIVEN("no request limit") {
		SessionFixture fixture;

		WHEN("the client is served") {
			THEN("nothing is counted") {
				CHECK(fixture.client().is_ping_answered());
				CHECK(fixture.guard().count(Violation::RequestTimeout) == 0);
			}
		}
	}
}

#if !REDIS_WINDOWS
// As above: only where a write to a client that does not read stalls.
SCENARIO("A session stalled on a client that does not read still stops",
		 "[net][session][shutdown]") {
	GIVEN("no request limit") {
		SessionFixture fixture;

		WHEN("the client asks for more than the connection holds, unread, and "
			 "the server stops") {
			fixture.ask_for_too_much();
			// Long enough for the write to be stuck; the test holds either way.
			std::this_thread::sleep_for(std::chrono::milliseconds{500});
			fixture.stop();

			THEN("the session closes its socket and drains") {
				fixture.drain_within(REDIS_TSAN ? std::chrono::seconds{20}
												: std::chrono::seconds{6});
			}
		}
	}
}
#endif

SCENARIO("A reply larger than the socket buffer arrives whole",
		 "[net][session]") {
	GIVEN("a connected client that stored a 4 MiB value") {
		SessionFixture fixture;
		const std::string value(4 * MiB, 'x');
		fixture.store(value);

		WHEN("it reads the value back") {
			fixture.client().send("*2\r\n$3\r\nGET\r\n$1\r\nk\r\n");
			const std::string expected =
				fmt::format("${}\r\n{}\r\n", value.size(), value);

			// On Linux and macOS the socket takes only part of the reply at
			// once, so the rest goes through async_write. Windows loopback
			// takes all 4 MiB in one write_some even with a small send
			// buffer, so there this checks only that the reply arrives whole.
			THEN("the socket takes part of it at once and the rest follows") {
				const std::string reply = fixture.client().read_exactly(
					expected.size(), std::chrono::seconds{20});
				CHECK(reply.size() == expected.size());
				CHECK(reply == expected);
				CHECK(fixture.client().is_ping_answered());
			}
		}
	}
}

namespace {
/// What a session's "created" line says: its label, the number in it, and
/// its address.
struct Created {
	std::string label;
	std::int64_t number = -1;
	std::string address;
};

/// Every session created in \p text, in order. The pattern is compiled with
/// the test (CTRE), not parsed at run time as std::regex would.
std::vector<Created> sessions_created(std::string_view text) {
	std::vector<Created> found;
	for (const auto &match : ctre::search_all<
			 R"((s(\d+) 127\.0\.0\.1:\d+) created at (0x[0-9a-fA-F]+))">(text))
		found.push_back(
			{.label   = match.get<1>().to_string(),
			 .number  = parse_integer(match.get<2>().to_view()).value_or(-1),
			 .address = match.get<3>().to_string()});
	return found;
}

/// The trace of one session, and the label its lines carry.
struct SessionTraced {
	std::string text;
	std::string label;

	/// The address in "<label> <event> 0x...," for the first such line.
	std::string address_after(std::string_view event) const {
		const std::string start = fmt::format("{} {} ", label, event);
		const size_t at         = text.find(start);
		if (at == std::string::npos) return {};
		const size_t from = at + start.size();
		return text.substr(from, text.find_first_of(",: \r\n", from) - from);
	}
};

/// Traces one client that sends PING and hangs up, until its session is gone.
SessionTraced trace_one_ping() {
	test::CapturedLog log;
	{
		SessionFixture fixture;
		REQUIRE(fixture.client().is_ping_answered());
		fixture.client().close();
		fixture.drain_within(std::chrono::seconds{3});
	}
	std::string text   = log.text();
	const auto created = sessions_created(text);
	REQUIRE(created.size() == 1);
	return {.text = std::move(text), .label = created[0].label};
}
} // namespace

// TC-378: the milestones of a session's life only; what happens inside a
// round is TC-382 and TC-383.
SCENARIO("A session traces its life", "[net][session][trace]") {
	GIVEN("tracing on, and one client that sends PING and hangs up") {
		const SessionTraced traced = trace_one_ping();
		const auto &[text, label]  = traced;

		THEN("each milestone is there, in order, with the session's label") {
			CHECK_THAT(text,
					   test::ContainsInOrder(label,
											 {"created at",
											  "run at",
											  "round 1 at",
											  "batch running at",
											  "round 2 at",
											  "disconnected normally",
											  "over after 2 rounds, 1 commands",
											  "destroyed at"}));
		}

		THEN("run, every round and the destruction see one address") {
			const std::string run = traced.address_after("run at");
			REQUIRE_FALSE(run.empty());
			CHECK(traced.address_after("round 1 at") == run);
			CHECK(traced.address_after("batch running at") == run);
			CHECK(traced.address_after("destroyed at") == run);
		}

		THEN("every line names its thread") {
			CHECK_THAT(text, Catch::Matchers::ContainsSubstring("] [t:"));
		}
	}
}

// TC-382. The read's byte count is not pinned: loopback may split the PING
// across reads, each traced with its own count.
SCENARIO("A session traces each round's I/O", "[net][session][trace]") {
	GIVEN("tracing on, and one client that sends PING and hangs up") {
		const auto [text, label] = trace_one_ping();

		THEN("the read, the batch and the write come in order") {
			CHECK_THAT(text,
					   test::ContainsInOrder(label,
											 {"read ",
											  "ingested ",
											  "batch ran, 7 reply bytes",
											  "back on its strand",
											  "replies sent, 7 bytes"}));
		}

		THEN("the write is traced as sent at once or as left to finish later") {
			const std::array is_traced{
				text.contains(
					fmt::format("{} sent 7 of 7 bytes at once", label)),
				text.contains(fmt::format(
					"{} socket full, 7 bytes to send asynchronously", label))};
			CHECK_THAT(is_traced, Catch::Matchers::AnyTrue());
		}
	}
}

// TC-383: the conversation hands the session's label to the dispatcher, whose
// own lines are TC-380.
SCENARIO("A session's commands carry its label", "[net][session][trace]") {
	GIVEN("tracing on, and one client that sends PING and hangs up") {
		const auto [text, label] = trace_one_ping();

		THEN("the PING's lines begin with the label, the first command") {
			CHECK_THAT(
				text,
				test::ContainsInOrder(label, {"#1 PING 1", "#1 PING ok"}));
		}
	}
}

SCENARIO("Sessions are labelled with numbers never reused",
		 "[net][session][trace]") {
	GIVEN("tracing on, and two clients served one after the other") {
		test::CapturedLog log;
		for (int i = 0; i < 2; ++i) {
			SessionFixture fixture;
			REQUIRE(fixture.client().is_ping_answered());
		}
		const auto created = sessions_created(log.text());

		THEN("the second has the next number") {
			REQUIRE(created.size() == 2);
			REQUIRE(created[0].number >= 0);
			CHECK(created[1].number == created[0].number + 1);
		}
	}
}

SCENARIO("Stopping a session is traced", "[net][session][trace]") {
	GIVEN("tracing on, and a session waiting for its client") {
		test::CapturedLog log;
		std::string label;
		{
			SessionFixture fixture;
			REQUIRE(fixture.client().is_ping_answered());
			fixture.stop();
			fixture.drain_within(std::chrono::seconds{3});
		}
		const std::string text = log.text();
		const auto created     = sessions_created(text);
		REQUIRE(created.size() == 1);
		label = created[0].label;

		THEN("the stop, the end and the drain come in order") {
			CHECK_THAT(
				text,
				test::ContainsInOrder(
					{"stopping every session, 1 live",
					 fmt::format("{} stop requested: close posted", label),
					 fmt::format("{} stopped after 2 rounds, 1 commands",
								 label),
					 fmt::format("{} destroyed at", label),
					 "drained, 0 live"}));
		}

		// Two orders are both right: the stop also cancels the pending read,
		// so the session may unwind before the posted close runs, which then
		// finds nothing to close. The close is for a send Windows does not
		// cancel.
		THEN("the posted close either closes the socket or finds it gone") {
			const bool is_closed =
				text.contains(fmt::format("{} stop: socket closed", label));
			const bool was_over = text.contains(fmt::format(
				"{} stop: nothing to close, the session is over", label));
			INFO(text);
			CHECK(is_closed != was_over);
		}
	}
}
