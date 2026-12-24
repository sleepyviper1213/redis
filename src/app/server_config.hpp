#pragma once

#include "server/persistence/append_only_file.hpp"
#include "server/redis_server.hpp"

#include <CLI/CLI.hpp>

#include <optional>

namespace redis {
/// The append-only file the options ask for, if any.
[[nodiscard]] std::optional<AofConfig> aof_config(const CLI::App &app);

/// The server configuration the parsed options describe. \p is_sandboxed is
/// whether the files were confined (see confine_files()).
[[nodiscard]] ServerConfig server_config(const CLI::App &app,
										 bool is_sandboxed);
} // namespace redis
