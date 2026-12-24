#pragma once
#include <string_view>

namespace redis::resp {

/// The carriage return and line feed that end every RESP line.
inline constexpr std::string_view CRLF = "\r\n";

} // namespace redis::resp
