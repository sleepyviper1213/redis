#include "log_channels.hpp"

#include "core/logging.hpp"

#include <spdlog/logger.h>

#include <cstddef>
#include <string>
#include <vector>

namespace redis::logging {

std::vector<std::string> channel_names() {
	return {"server", "net", "commands", "persistence"};
}

spdlog::logger &logger_for(channel which) noexcept {
	return logger_at(static_cast<std::size_t>(which));
}

} // namespace redis::logging
