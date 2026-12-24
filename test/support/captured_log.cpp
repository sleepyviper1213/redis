#include "captured_log.hpp"

#include "core/logging.hpp"
#include "server/log_channels.hpp"

#include <fmt/base.h>
#include <fmt/format.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace redis::test {

CapturedLog::CapturedLog(std::string level) {
	logging::shutdown(); // the suite's logger
	logging::init({.level    = std::move(level),
				   .log_file = file_.path(),
				   .channels = logging::channel_names(),
				   .is_async = false});
}

CapturedLog::~CapturedLog() { restore(); }

std::string CapturedLog::text() {
	restore();
	const std::ifstream in(file_.path());
	std::stringstream read;
	read << in.rdbuf();
	return read.str();
}

void CapturedLog::restore() {
	if (is_restored_) return;
	is_restored_ = true;
	logging::shutdown();
	logging::init({.level    = "off",
				   .log_file = "",
				   .channels = logging::channel_names(),
				   .is_async = false});
}

ContainsInOrderMatcher::ContainsInOrderMatcher(std::string prefix,
											   std::vector<std::string> parts)
	: prefix_(std::move(prefix)), parts_(std::move(parts)) {}

std::string ContainsInOrderMatcher::wanted(const std::string &part) const {
	return prefix_.empty() ? part : fmt::format("{} {}", prefix_, part);
}

bool ContainsInOrderMatcher::match(std::string_view text) const {
	size_t from = 0;
	for (const std::string &part : parts_) {
		const std::string whole = wanted(part);
		const size_t at         = text.find(whole, from);
		if (at == std::string_view::npos) {
			missing_ = part;
			return false;
		}
		from = at + whole.size();
	}
	return true;
}

std::string ContainsInOrderMatcher::describe() const {
	std::string text =
		prefix_.empty()
			? std::string("contains, in this order:")
			: fmt::format("contains, in this order, each led by \"{}\":",
						  prefix_);
	auto out = std::back_inserter(text);
	for (const std::string &part : parts_) fmt::format_to(out, "\n  {}", part);
	if (!missing_.empty())
		fmt::format_to(
			out, "\nbut not, after the parts before it: {}", missing_);
	return text;
}

ContainsInOrderMatcher ContainsInOrder(std::vector<std::string> parts) {
	return {{}, std::move(parts)};
}

ContainsInOrderMatcher ContainsInOrder(std::string prefix,
									   std::vector<std::string> parts) {
	return {std::move(prefix), std::move(parts)};
}

} // namespace redis::test
