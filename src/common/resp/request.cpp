#include "request.hpp"

#include "core/error/failed.hpp"
#include "core/utils/realtime.hpp"
#include "parser.hpp"
#include "value.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace redis::resp {
namespace {
using RespError = Parser::RespError;

/// What separates the words of an inline command.
constexpr std::array<char, 2> BLANKS{' ', '\t'};

std::expected<RequestKind, RespError>
parse_inline(std::string_view data, size_t &pos,
			 std::vector<std::string_view> &args) {
	const auto newline = data.find('\n', pos);
	if (newline == std::string_view::npos) {
		if (data.size() - pos > MAX_INLINE_LENGTH)
			REDIS_FAILED(RespError::INLINE_TOO_LONG);
		REDIS_FAILED(RespError::UNEXPECTED_EOF);
	}
	if (newline - pos > MAX_INLINE_LENGTH)
		REDIS_FAILED(RespError::INLINE_TOO_LONG);

	std::string_view line = data.substr(pos, newline - pos);
	pos                   = newline + 1;
	if (line.ends_with('\r')) line.remove_suffix(1);

	const size_t before = args.size();
	size_t i            = 0;
	while (i < line.size()) {
		while (i < line.size() && std::ranges::contains(BLANKS, line[i])) ++i;
		const size_t start = i;
		while (i < line.size() && !std::ranges::contains(BLANKS, line[i])) ++i;
		if (i > start) push_back_growing(args, line.substr(start, i - start));
	}

	return args.size() == before ? RequestKind::Blank : RequestKind::Command;
}

// Reads an unsigned decimal followed by CRLF at `pos`, moving `pos` past it.
// Anything else (a sign, a leading zero, more than 18 digits, no CRLF yet) is
// left to the generic parser, which is why this is a plain digit loop and not a
// general integer parser: it runs for every header of every request. It must
// accept no more than the generic parser does, or the same request would be
// answered differently depending on where a read ended (#52).
std::optional<int64_t> read_length(std::string_view data, size_t &pos) {
	constexpr size_t MAX_DIGITS = 18; // 19 digits could overflow an int64_t
	constexpr int64_t BASE      = 10;

	size_t i      = pos;
	int64_t value = 0;
	while (i < data.size() && data[i] >= '0' && data[i] <= '9') {
		if (i - pos == MAX_DIGITS) return std::nullopt;
		if (i > pos && value == 0) return std::nullopt; // "04": leading zero
		value = (value * BASE) + (data[i] - '0');
		++i;
	}
	if (i == pos || data.size() - i < 2 || data[i] != '\r' ||
		data[i + 1] != '\n')
		return std::nullopt;
	pos = i + 2;
	return value;
}

// Fast path for the one shape clients really send: an array of non-null bulk
// strings. It reads lengths and slices payloads in place, without the
// per-element recursion, intermediate Values and line scans of the generic
// parser.
//
// Returns false, leaving `pos` and `args` untouched, for anything else (other
// element types, null bulk strings, incomplete or malformed input), so the
// generic parser still decides every error and every edge case.
bool parse_bulk_array(std::string_view data, size_t &pos,
					  std::vector<std::string_view> &args) {
	size_t p         = pos + 1; // past '*'
	const auto count = read_length(data, p);
	if (!count || *count < 1 || *count > Parser::MAX_ARRAY_RESERVE)
		return false;

	const size_t before = args.size();
	const auto give_up  = [&] {
		args.resize(before);
		return false;
	};
	for (int64_t i = 0; i < *count; ++i) {
		if (p >= data.size() || data[p] != '$') return give_up();
		++p;
		const auto length = read_length(data, p);
		if (!length || *length < 0 || *length > Parser::MAX_BULK_LENGTH)
			return give_up();
		const auto size = static_cast<size_t>(*length);
		if (data.size() - p < size + 2 || data[p + size] != '\r' ||
			data[p + size + 1] != '\n')
			return give_up();
		push_back_growing(args, data.substr(p, size));
		p += size + 2;
	}
	pos = p;
	return true;
}
} // namespace

std::expected<RequestKind, Parser::RespError>
parse_request(std::string_view data, size_t &pos,
			  std::vector<std::string_view> &args,
			  std::deque<std::string> &owned) {
	if (pos >= data.size()) REDIS_FAILED(RespError::UNEXPECTED_EOF);
	if (data[pos] != '*') return parse_inline(data, pos, args);

	if (parse_bulk_array(data, pos, args)) return RequestKind::Command;

	// The generic parser advances `pos` as it reads, even when it then fails
	// for lack of bytes; restore it so an error consumes nothing.
	// Decoding builds Values on the heap: not what the fast path is for.
	const RealtimeExemption generic;
	const size_t start = pos;
	auto value         = Parser::parse_recursive(data, pos);
	if (!value) {
		pos = start;
		REDIS_FAILED(value.error());
	}

	// Not Value::is_string(): a null Value holds an empty string too.
	const auto is_argument = [](const Value &v) {
		return v.is_bulk_string() || v.is_simple_string();
	};
	const bool is_well_formed =
		value->is_array() && !value->as_array().empty() &&
		std::ranges::all_of(value->as_array(), is_argument);
	if (!is_well_formed) return RequestKind::Malformed;
	for (const Value &arg : value->as_array())
		args.push_back(owned.emplace_back(arg.as_string()));
	return RequestKind::Command;
}

} // namespace redis::resp
