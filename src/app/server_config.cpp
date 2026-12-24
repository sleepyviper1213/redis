#include "server_config.hpp"

#include "core/utils/enum_name.hpp"
#include "core/utils/parse_number.hpp"
#include "server/memory_limit_settings.hpp"
#include "server/net/net_limits.hpp"
#include "server/persistence/aof_config.hpp"
#include "server/redis_server.hpp"

#include <CLI/App.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

namespace redis {
namespace {
NetLimits net_limits(const CLI::App &app) {
	return NetLimits{
		.max_clients = app.get_option("--maxclients")->as<size_t>(),
		.max_query_buffer =
			app.get_option("--client-query-buffer-limit")->as<size_t>(),
		.max_output_buffer =
			app.get_option("--client-output-buffer-limit")->as<size_t>(),
		.idle_timeout = std::chrono::seconds(
			app.get_option("--idle-timeout")->as<int64_t>()),
		.request_timeout = std::chrono::seconds(
			app.get_option("--request-timeout")->as<int64_t>()),
	};
}

MemoryLimitSettings memory_limit(const CLI::App &app) {
	return MemoryLimitSettings{
		.max_bytes = app.get_option("--maxmemory")->as<size_t>(),
		// The option only accepts the policies' names.
		.policy  = parse_max_memory_policy(
					   app.get_option("--maxmemory-policy")->as<std::string>())
					   .value_or(MaxMemoryPolicy::NoEviction),
		.samples = app.get_option("--maxmemory-samples")->as<size_t>(),
	};
}

/// Test seam for TC-262: REDIS_TEST_FAIL_HOUSEKEEPING_AFTER=<ticks> makes
/// housekeeping fail after that many ticks. Not a documented option.
std::optional<unsigned> test_fail_housekeeping_after() {
	// NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread starts
	const char *env = std::getenv("REDIS_TEST_FAIL_HOUSEKEEPING_AFTER");
	if (env == nullptr) return std::nullopt;
	// A value that is not a number leaves the seam off; strtoul read it as 0.
	const auto ticks = parse_integer(env);
	if (!ticks || !std::in_range<unsigned>(*ticks)) return std::nullopt;
	return static_cast<unsigned>(*ticks);
}
} // namespace

std::optional<AofConfig> aof_config(const CLI::App &app) {
	if (!app.get_option("--appendonly")->as<bool>()) return std::nullopt;
	return AofConfig{
		.dir = app.get_option("--appenddir")->as<std::string>(),
		// The option only accepts the enumerators' names.
		.fsync = enum_cast<FsyncPolicy>(
					 app.get_option("--appendfsync")->as<std::string>())
					 .value_or(FsyncPolicy::everysec),
	};
}

ServerConfig server_config(const CLI::App &app, const bool is_sandboxed) {
	return ServerConfig{
		.host       = app.get_option("--host")->as<std::string>(),
		.port       = app.get_option("--port")->as<uint16_t>(),
		.dump_file  = app.get_option("--dump")->as<std::string>(),
		.io_threads = app.get_option("--io-threads")->as<unsigned>(),
		.aof        = aof_config(app),
		.limits     = net_limits(app),
		.memory     = memory_limit(app),
		.is_config_set_enabled =
			app.get_option("--enable-config-set")->as<bool>(),
		.watchdog     = {.threshold = std::chrono::milliseconds(
							 app.get_option("--watchdog-ms")->as<int64_t>())},
		.is_sandboxed = is_sandboxed,
		.fail_housekeeping_after = test_fail_housekeeping_after(),
	};
}
} // namespace redis
