#include "parser.hpp"

#include "core/config.hpp"
#include "core/error.hpp"
#include "core/utils/parse_number.hpp"
#include "crlf.hpp"
#include "value.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace redis {
namespace resp {
namespace {
using RespError = Parser::RespError;
using Parsed    = std::expected<Value, RespError>;

Parsed parse_integer_value(std::string_view payload) {
	const auto i = REDIS_TRY_FROM(parse_integer(payload), RespError);
	return Value::from_integer(i);
}

Parsed parse_double_value(std::string_view payload) {
	const auto number = REDIS_TRY_FROM(parse_double(payload), RespError);
	return Value::from_double(number);
}

Parsed parse_null(std::string_view payload) {
	if (!payload.empty()) REDIS_FAILED(RespError::SYNTAX_ERROR);
	return Value::from_null();
}

/// The bulk string whose length line has payload \p payload, its bytes at
/// \p pos in \p data; moves \p pos past them.
Parsed parse_bulk_string(std::string_view data, size_t &pos,
						 std::string_view payload) {
	using enum RespError;
	const auto len = REDIS_TRY_FROM(parse_integer(payload), RespError);
	if (len == -1) return Value::from_null();
	if (len < -1 || len > Parser::MAX_BULK_LENGTH)
		REDIS_FAILED(INVALID_BULK_LENGTH);

	// len is in [0, MAX_BULK_LENGTH] here.
	const auto size = static_cast<size_t>(len);
	if (pos + size + CRLF.size() > data.size())
		REDIS_FAILED(TRUNCATED_BULK_STRING);

	const std::string_view bulk_data = data.substr(pos, size);
	if (!Parser::is_crlf(data.substr(pos + size, CRLF.size())))
		REDIS_FAILED(MISSING_CRLF);

	pos += size + CRLF.size(); // skip data + CRLF
	return Value::from_bulk_string(std::string(bulk_data));
}

/// The array whose length line has payload \p payload, its elements from
/// \p pos in \p data at nesting \p depth; moves \p pos past them.
// NOLINTNEXTLINE(misc-no-recursion): bounded by Parser::MAX_DEPTH
Parsed parse_array(std::string_view data, size_t &pos, std::string_view payload,
				   int depth) {
	const auto len = REDIS_TRY_FROM(parse_integer(payload), RespError);
	// Not from_null(): that one formats back as $-1, another RESP type.
	if (len == -1) return Value::from_null_array();
	if (len < -1) REDIS_FAILED(RespError::INVALID_ARRAY_LENGTH);

	std::vector<Value> arr;
	arr.reserve(static_cast<size_t>(std::min(len, Parser::MAX_ARRAY_RESERVE)));

	for (int64_t i = 0; i < len; ++i) {
		auto v = REDIS_TRY(Parser::parse_recursive(data, pos, depth + 1));
		arr.push_back(std::move(v));
	}

	return Value::from_array(std::move(arr));
}
} // namespace

std::expected<Value, Parser::RespError> Parser::parse(std::string_view data) {
	size_t pos = 0;
	return Parser::parse_recursive(data, pos);
}

std::expected<Value, Parser::RespError>
// NOLINTNEXTLINE(misc-no-recursion): bounded by MAX_DEPTH
Parser::parse_recursive(std::string_view data, size_t &pos, int depth) {
	using enum RespError;
	if (depth > MAX_DEPTH) REDIS_FAILED(NESTING_TOO_DEEP);
	if (pos >= data.size()) REDIS_FAILED(UNEXPECTED_EOF);

	// Read a line
	const auto line_end = data.find(CRLF, pos);
	if (line_end == std::string_view::npos) REDIS_FAILED(UNEXPECTED_EOF);

	const std::string_view line = data.substr(pos, line_end - pos);
	pos                         = line_end + CRLF.size();

	if (line.empty()) REDIS_FAILED(EMPTY_LINE);

	const char prefix              = line[0];
	const std::string_view payload = line.substr(1);

	switch (prefix) {
	case '+': return Value::from_simple_string(std::string(payload));
	case '-': return Value::from_simple_error(std::string(payload));
	case ':': return parse_integer_value(payload);
	case '$': return parse_bulk_string(data, pos, payload);
	case '*': return parse_array(data, pos, payload, depth);
	case '_': return parse_null(payload);
	case ',': return parse_double_value(payload);
	default: REDIS_FAILED(NOT_SUPPORTED);
	}
}

bool Parser::is_incomplete(RespError err) noexcept {
	constexpr std::array INCOMPLETE{RespError::UNEXPECTED_EOF,
									RespError::TRUNCATED_BULK_STRING};
	return std::ranges::contains(INCOMPLETE, err);
}

bool Parser::is_crlf(std::string_view s) { return s == CRLF; }

} // namespace resp

resp::Parser::RespError
From<std::errc, resp::Parser::RespError>::convert(std::errc ec) noexcept {
	switch (ec) {
	case std::errc::result_out_of_range:
	case std::errc::invalid_argument:
		return resp::Parser::RespError::PARSE_NUMBER;
	default: REDIS_UNREACHABLE();
	}
}
} // namespace redis
