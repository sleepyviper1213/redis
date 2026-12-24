#include "display_debug.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace redis {

std::string debug_struct(std::string_view name,
						 const std::vector<DebugField> &fields,
						 bool is_pretty) {
	if (fields.empty()) return std::string(name);

	std::string out(name);
	if (is_pretty) {
		out += " {\n";
		for (const auto &[field, value] : fields) {
			out += "    ";
			out += field;
			out += ": ";
			for (const char c : value) {
				out += c;
				if (c == '\n') out += "    ";
			}
			out += ",\n";
		}
		out += '}';
	} else {
		out += " { ";
		bool is_first = true;
		for (const auto &[field, value] : fields) {
			if (!is_first) out += ", ";
			is_first = false;
			out += field;
			out += ": ";
			out += value;
		}
		out += " }";
	}
	return out;
}

} // namespace redis
