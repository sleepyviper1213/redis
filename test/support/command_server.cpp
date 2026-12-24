#include "command_server.hpp"

#include "common/resp/crlf.hpp"
#include "common/resp/value.hpp"
#include "core/utils/parse_number.hpp"
#include "server/commands/handler.hpp"

#include <catch2/catch_test_macros.hpp>
#include <fmt/chrono.h> // IWYU pragma: keep (formats durations)
#include <fmt/format.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace redis::test {
using resp::CRLF;

std::string Server::run(std::vector<std::string> argv) {
	static const CommandHandler handler;
	return handler.execute(ctx, resp::Value::from_raw_array(argv));
}

void Server::make_due(const std::string &key) {
	db.set_expiry_enabled(false);
	const auto reply = run({"PEXPIREAT", key, "1"});
	db.set_expiry_enabled(true);
	REQUIRE(reply == ":1\r\n");
}

std::int64_t integer_reply(std::string_view reply) {
	REQUIRE(reply.starts_with(':'));
	REQUIRE(reply.ends_with(CRLF));
	const auto number =
		parse_integer(reply.substr(1, reply.size() - 1 - CRLF.size()));
	REQUIRE(number.has_value());
	return *number;
}

WithinTtlMatcher::WithinTtlMatcher(Window window) : window_(window) {}

bool WithinTtlMatcher::match(std::string_view reply) const {
	if (!reply.starts_with(':') || !reply.ends_with(CRLF)) return false;
	const auto number =
		parse_integer(reply.substr(1, reply.size() - 1 - CRLF.size()));
	if (!number || *number < 0) return false;
	const auto left = *number * window_.unit;
	return left <= window_.left && left >= window_.left - window_.margin;
}

std::string WithinTtlMatcher::describe() const {
	return fmt::format("is a time of {}, or up to {} less, counted in {}",
					   window_.left,
					   window_.margin,
					   window_.unit);
}

WithinTtlMatcher WithinTtl(std::chrono::seconds seconds,
						   std::chrono::seconds margin) {
	return WithinTtlMatcher(
		{.left = seconds, .margin = margin, .unit = std::chrono::seconds{1}});
}

WithinTtlMatcher WithinPttl(std::chrono::milliseconds left,
							std::chrono::milliseconds margin) {
	return WithinTtlMatcher(
		{.left = left, .margin = margin, .unit = std::chrono::milliseconds{1}});
}

} // namespace redis::test
