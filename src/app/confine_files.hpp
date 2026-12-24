#pragma once

#include "core/os/sandbox.hpp"

#include <CLI/CLI.hpp>

#include <expected>
#include <string>

namespace redis {
/**
 * \brief Confine the files every later thread can open to the server's own
 * (ADR-0014): the dump file's, the append-only and the log file's
 * directories, and the time zone, read only.
 *
 * Before the server starts its threads (the keyspace, the I/O): Landlock
 * covers only the calling thread and those it starts. The log writer, already
 * running, holds only the log file.
 */
[[nodiscard]] std::expected<os::Confinement, std::string>
confine_files(const CLI::App &app);
} // namespace redis
