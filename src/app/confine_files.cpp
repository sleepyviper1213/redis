#include "confine_files.hpp"

#include "core/os/sandbox.hpp"
#include "server/persistence/append_only_file.hpp"
#include "server/persistence/persist_error.hpp"
#include "server_config.hpp"

#include <CLI/App.hpp>

#include <array>
#include <expected>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace redis {
namespace {
/// The directory \p file is in, absolute: "redis_server.log" is in the
/// working directory, not in "".
std::filesystem::path directory_of(const std::filesystem::path &file) {
	std::error_code ec;
	const auto absolute = std::filesystem::absolute(file, ec);
	return (ec ? file : absolute).parent_path();
}
} // namespace

std::expected<os::Confinement, std::string> confine_files(const CLI::App &app) {
	std::vector<std::filesystem::path> read_write{
		directory_of(app.get_option("--dump")->as<std::string>()),
		directory_of(app.get_option("--log-file")->as<std::string>()),
	};
	if (const auto aof = aof_config(app)) {
		// Landlock allows only what exists: make it now, as load() would.
		if (auto made = AppendOnlyFile::create_directory(aof->dir); !made)
			return std::unexpected(display(made.error()));
		read_write.push_back(aof->dir);
	}
	const std::array<std::filesystem::path, 2> read_only{"/etc/localtime",
														 "/usr/share/zoneinfo"};

	auto confined =
		os::confine_paths({.read_write = read_write, .read_only = read_only});
	if (!confined) return std::unexpected(display(confined.error()));
	return *confined;
}
} // namespace redis
