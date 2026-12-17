#include "command.hpp"

#include "common/resp/value.hpp"
#include "core/utils/ascii.hpp"
#include "core/utils/parse_number.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

namespace redis {
namespace reply {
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
