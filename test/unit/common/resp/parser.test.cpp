#include "common/resp.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <fmt/format.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Catch::Matchers::WithinAbs;
using namespace redis::resp;

namespace {
/// \p value as the bytes sent to a client.
std::string encoded(const Value &value) { return fmt::format("{:e}", value); }

/// The value \p input holds; fails the test if it does not parse.
Value decoded(std::string_view input) {
	auto result = Parser::parse(input);
	INFO(fmt::format("input {:?}", input));
	REQUIRE(result.has_value());
	return std::move(result.value());
}
} // namespace

SCENARIO("TC-2001: Encode RESP values into wire format", "[Encode][RESP]") {
	THEN("each type has its prefix, its content and its CRLF") {
		CHECK(encoded(Value::from_simple_string("OK")) == "+OK\r\n");
		CHECK(encoded(Value::from_simple_error("ERR unknown command")) ==
			  "-ERR unknown command\r\n");
		CHECK(encoded(Value::from_integer(42)) == ":42\r\n");
		CHECK(encoded(Value::from_double(1.234567)) == ",1.234567\r\n");
		CHECK(encoded(Value::from_bulk_string("Hello")) == "$5\r\nHello\r\n");
	}

	THEN("a null is the null bulk string of RESP2") {
		CHECK(encoded(Value::from_null()) == "$-1\r\n");
	}

	THEN("an array is its length, then its elements") {
		CHECK(encoded(Value::from_array(
				  {Value::from_bulk_string("EX"), Value::from_integer(60)})) ==
			  "*2\r\n$2\r\nEX\r\n:60\r\n");
	}

	THEN("an array made from raw strings holds bulk strings") {
		const std::vector<std::string> raw{"SET", "a", "1"};
		CHECK(encoded(Value::from_raw_array(raw)) ==
			  "*3\r\n$3\r\nSET\r\n$1\r\na\r\n$1\r\n1\r\n");
	}
}

SCENARIO("TC-2002: Decode RESP wire format into values", "[Decode][RESP]") {
	THEN("a simple string keeps its text, empty or not") {
		for (const std::string_view text : {"OK", ""}) {
			const auto value = decoded(fmt::format("+{}\r\n", text));
			CHECK(value.is_simple_string());
			CHECK(value.as_string() == text);
		}
	}

	THEN("a bulk string keeps its bytes, empty or not") {
		for (const std::string_view bytes : {"Hello", ""}) {
			const auto value =
				decoded(fmt::format("${}\r\n{}\r\n", bytes.size(), bytes));
			CHECK(value.is_bulk_string());
			CHECK(value.as_string() == bytes);
		}
	}

	THEN("an error keeps its message") {
		const auto value = decoded("-ERR unknown command\r\n");
		CHECK(value.is_error());
		CHECK(value.as_string() == "ERR unknown command");
	}

	THEN("an integer is read over the whole range of int64") {
		for (const std::int64_t number :
			 {std::int64_t{42},
			  std::int64_t{-42},
			  std::numeric_limits<std::int64_t>::max(),
			  std::numeric_limits<std::int64_t>::min()}) {
			const auto value = decoded(fmt::format(":{}\r\n", number));
			CHECK(value.is_integer());
			CHECK(value.as_integer() == number);
		}
	}

	THEN("a double is read, with its sign") {
		CHECK(decoded(",3.141592\r\n").is_double());
		CHECK_THAT(decoded(",3.141592\r\n").as_double(),
				   WithinAbs(3.141592, 1e-9));
		CHECK_THAT(decoded(",-2.5\r\n").as_double(), WithinAbs(-2.5, 1e-9));
	}

	THEN("a double can be infinite or not a number") {
		constexpr double INFINITE = std::numeric_limits<double>::infinity();
		CHECK(decoded(",inf\r\n").as_double() == INFINITE);
		CHECK(decoded(",-inf\r\n").as_double() == -INFINITE);
		CHECK(std::isnan(decoded(",nan\r\n").as_double()));
	}

	THEN("every spelling of null is null") {
		for (const std::string_view input : {"_\r\n", "$-1\r\n", "*-1\r\n"})
			CHECK(decoded(input).is_null());
	}

	THEN("a null array is told from a null, so it encodes back the same") {
		CHECK(decoded("*-1\r\n").type() == Value::Type::NullArray);
		CHECK(encoded(decoded("*-1\r\n")) == "*-1\r\n");
	}

	THEN("an array can hold nothing") {
		const auto value = decoded("*0\r\n");
		CHECK(value.is_array());
		CHECK(value.as_array().empty());
	}

	THEN("an array holds values of any type, arrays included") {
		const auto value =
			decoded("*3\r\n*2\r\n$5\r\nHello\r\n:2\r\n+OK\r\n_\r\n");
		REQUIRE(value.is_array());
		const auto &outer = value.as_array();
		REQUIRE(outer.size() == 3);
		REQUIRE(outer[0].is_array());
		const auto &inner = outer[0].as_array();
		REQUIRE(inner.size() == 2);
		CHECK(inner[0].as_string() == "Hello");
		CHECK(inner[1].as_integer() == 2);
		CHECK(outer[1].as_string() == "OK");
		CHECK(outer[2].is_null());
	}
}

SCENARIO("Parser says what is wrong with malformed data", "[resp][parser]") {
	using enum Parser::RespError;

	struct Case {
		std::string_view input;
		Parser::RespError expected;
	};

	THEN("each mistake has its error, and more bytes would not help") {
		constexpr std::array CASES{
			Case{.input = "!\r\n", .expected = NOT_SUPPORTED},
			Case{.input = "*-2\r\n", .expected = INVALID_ARRAY_LENGTH},
			Case{.input = "$3\r\nabcXY", .expected = MISSING_CRLF},
			Case{.input = ",abc\r\n", .expected = PARSE_NUMBER},
			Case{.input = ",1.5abc\r\n", .expected = PARSE_NUMBER},
			Case{.input = ",1.5 \r\n", .expected = PARSE_NUMBER},
			Case{.input = ":12abc\r\n", .expected = PARSE_NUMBER},
			Case{.input = "_abc\r\n", .expected = SYNTAX_ERROR},
			// The mistake can be in an element, after good ones.
			Case{.input = "*2\r\n:42\r\n_-1\r\n", .expected = SYNTAX_ERROR},
			Case{.input = "*2\r\n+OK\r\n\r\n+OK\r\n", .expected = EMPTY_LINE},
		};
		for (const auto &[input, expected] : CASES) {
			INFO(fmt::format("input {:?}", input));
			const auto result = Parser::parse(input);
			REQUIRE_FALSE(result.has_value());
			CHECK(result.error() == expected);
			CHECK_FALSE(Parser::is_incomplete(result.error()));
		}
	}
}

SCENARIO("Parser separates incomplete frames from malformed ones",
		 "[resp][parser][framing]") {
	THEN("every strict prefix of a valid frame is reported as incomplete") {
		const std::string_view frame = "*2\r\n$3\r\nGET\r\n+key\r\n";
		for (size_t len = 0; len < frame.size(); ++len) {
			const auto result = Parser::parse(frame.substr(0, len));
			INFO("prefix length " << len);
			REQUIRE_FALSE(result.has_value());
			CHECK(Parser::is_incomplete(result.error()));
		}
		CHECK(Parser::parse(frame).has_value());
	}

	THEN("pipelined frames are consumed one at a time") {
		const std::string_view data = "+A\r\n+B\r\n";
		size_t pos                  = 0;
		REQUIRE(Parser::parse_recursive(data, pos)->as_string() == "A");
		REQUIRE(pos == 4);
		REQUIRE(Parser::parse_recursive(data, pos)->as_string() == "B");
		REQUIRE(pos == data.size());
	}
}

SCENARIO("Parser rejects or bounds client-declared lengths",
		 "[resp][parser][limits]") {
	THEN("an oversized bulk length is rejected") {
		const auto result = Parser::parse("$999999999999\r\n");
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error() == Parser::RespError::INVALID_BULK_LENGTH);
	}

	THEN("a huge declared array length does not allocate up front") {
		const auto result = Parser::parse("*999999999999\r\n+A\r\n");
		REQUIRE_FALSE(result.has_value());
		CHECK(Parser::is_incomplete(result.error()));
	}
}

SCENARIO("Parser bounds array nesting", "[resp][parser][limits]") {
	THEN("deeply nested arrays are rejected instead of overflowing the stack") {
		std::string data;
		for (int i = 0; i < 100'000; ++i) data += "*1\r\n";
		const auto result = Parser::parse(data);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error() == Parser::RespError::NESTING_TOO_DEEP);
	}
}
