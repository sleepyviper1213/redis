#pragma once
#include "core/convert/from.hpp"
#include "core/size_units.hpp"
#include "core/utils/error_enum_formatter.hpp"
#include "value.hpp"

#include <string_view>

namespace redis {

namespace resp {
/**
 * \brief Parser for RESP-formatted data.
 */
class Parser {
public:
	/// Why input could not be parsed.
	enum class RespError : uint8_t {
		UNEXPECTED_EOF,
		MISSING_CRLF,
		EMPTY_LINE,
		INVALID_BULK_LENGTH,
		TRUNCATED_BULK_STRING,
		INVALID_ARRAY_LENGTH,
		PARSE_NUMBER,
		NOT_SUPPORTED,
		SYNTAX_ERROR,
		INLINE_TOO_LONG,
		NESTING_TOO_DEEP
	};

	/// Deepest array nesting accepted; bounds recursion on hostile input.
	static constexpr int MAX_DEPTH = 8;

	/**
	 * \brief Parse a single RESP value from the provided buffer.
	 * \param data The input buffer containing RESP-encoded bytes.
	 * \return The parsed Value on success; an error on failure.
	 */
	static std::expected<Value, RespError> parse(std::string_view data);

	/**
	 *  \brief Check if the given view starts with a CRLF sequence.
	 *  \param s The string view to test.
	 *  \return true if \p s begins with "\\r\\n"; false otherwise.
	 */
	[[nodiscard]]
	static bool is_crlf(std::string_view s);

	/**
	 * \brief Parses one value from \p data starting at \p pos.
	 *
	 * On success \p pos is moved past the value. \p depth is how deeply nested
	 * the value is; deeper than MAX_DEPTH fails with NESTING_TOO_DEEP.
	 */
	static std::expected<Value, RespError>
	parse_recursive(std::string_view data, size_t &pos, int depth = 0);

	/**
	 * \brief Whether \p err means the input is a valid but incomplete prefix.
	 *
	 * Network reads deliver arbitrary byte chunks, so a frame may be split
	 * across reads. Callers should buffer more bytes and retry on these
	 * errors, and treat every other error as a protocol violation.
	 */
	[[nodiscard]]
	static bool is_incomplete(RespError err) noexcept;

	/**
	 * \brief Largest bulk string accepted (same default as Redis'
	 * proto-max-bulk-len).
	 */
	static constexpr int64_t MAX_BULK_LENGTH = static_cast<int64_t>(512 * MiB);

	/**
	 * \brief Largest number of array elements pre-allocated up front. Bigger
	 * arrays still parse, but memory grows only as elements actually arrive,
	 * so a client cannot make the server allocate by just declaring a length.
	 */
	static constexpr int64_t MAX_ARRAY_RESERVE = 1024;

private:
	/**
	 * \brief Carriage-return and line-feed delimiter used by RESP.
	 */
	static constexpr std::string_view CRLF = "\r\n";
};

} // namespace resp

template <>
struct From<std::errc, resp::Parser::RespError> {
	static resp::Parser::RespError convert(std::errc ec) noexcept;
};

} // namespace redis

ENUM_DEBUG_FORMATTER(redis::resp::Parser::RespError);
