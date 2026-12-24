#include "command.hpp"

#include "common/resp/value.hpp"
#include "core/utils/ascii.hpp"
#include "core/utils/parse_number.hpp"
#include "server/commands/args.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace redis {
namespace reply {
resp::Value ok() { return resp::Value::from_simple_string("OK"); }

resp::Value integer(int64_t n) { return resp::Value::from_integer(n); }

resp::Value nil() { return resp::Value::from_null(); }

resp::Value nil_array() { return resp::Value::from_null_array(); }

resp::Value bulk(std::string_view text) {
	return resp::Value::from_bulk_string(std::string(text));
}

resp::Value array(resp::Value::Array elements) {
	return resp::Value::from_array(std::move(elements));
}

resp::Value wrong_type() {
	return error("WRONGTYPE Operation against a key holding the wrong kind of "
				 "value");
}

resp::Value not_integer() {
	return error("ERR value is not an integer or out of range");
}

resp::Value syntax_error() { return error("ERR syntax error"); }

resp::Value wrong_arity(std::string_view name) {
	return error("ERR wrong number of arguments for '{}' command",
				 ascii_lowered(name));
}
} // namespace reply

std::expected<std::optional<int64_t>, resp::Value>
optional_count(Args args, size_t index) {
	if (args.size() <= index) return std::nullopt;
	const auto parsed = parse_integer(args[index]);
	if (!parsed || *parsed < 0) {
		return std::unexpected(
			reply::error("ERR value is out of range, must be positive"));
	}
	return *parsed;
}

} // namespace redis
