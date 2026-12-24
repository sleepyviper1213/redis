#include "setup_cli_options.hpp"

#include "core/utils/enum_name.hpp"
#include "server/diagnostics/command_watchdog.hpp"
#include "server/memory_limit_settings.hpp"
#include "server/net/net_limits.hpp"
#include "server/persistence/aof_config.hpp"

#include <CLI/CLI.hpp>
#include <fmt/base.h>
#include <fmt/format.h>

#include <climits>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace redis {
namespace {
struct MyFormatter : public CLI::Formatter {
	std::string make_option_opts(const CLI::Option *opt) const override {
		if (opt->get_option_text().empty()) return {};
		return fmt::format(" {}", opt->get_option_text());
	}

	std::string make_option_desc(const CLI::Option *opt) const override {
		std::string out = opt->get_description();

		if (!opt->get_envname().empty()) {
			fmt::format_to(std::back_inserter(out),
						   "{}(Env: {}",
						   out.empty() ? "" : " ",
						   opt->get_envname());
		} else if (!out.empty()) {
			out += " (";
		} else {
			out += "(";
		}

		if (!opt->get_default_str().empty()) {
			if (out.back() != '(') out += ", ";
			fmt::format_to(
				std::back_inserter(out), "default: {}", opt->get_default_str());
		}

		if (out.back() == '(') out.pop_back();
		else out += ")";

		return out;
	}
};

/// The values --appendfsync accepts: the enumerators' names.
std::vector<std::string> fsync_policy_names() {
	std::vector<std::string> names;
	for (const std::string_view name : enum_names<FsyncPolicy>())
		names.emplace_back(name);
	return names;
}

/// Redis's default port.
constexpr int DEFAULT_PORT = 6379;
/// The most --io-threads accepts.
constexpr int MAX_IO_THREADS = 256;

/// Where to listen, and the I/O threads.
void add_network_options(CLI::App &app) {
	app.add_option("--host", "Address to listen on")
		->envname("REDIS_HOST")
		->option_text("<hostname>")
		->group("Network")
		->check(CLI::ValidIPV4)
		->default_val("127.0.0.1");
	app.add_option("--io-threads",
				   "Network I/O threads. 1 serves everything on one thread; "
				   "more adds a thread that executes commands, so I/O and "
				   "parsing run in parallel")
		->envname("REDIS_IO_THREADS")
		->option_text("<count>")
		->group("Network")
		->check(CLI::Range(1, MAX_IO_THREADS))
		->default_val(1);
	app.add_option("-p,--port", "Port to listen on")
		->envname("REDIS_PORT")
		->option_text("<port>")
		->group("Network")
		->check(CLI::PositiveNumber)
		->default_val(DEFAULT_PORT);
}

/// The snapshot and the append-only file.
void add_persistence_options(CLI::App &app) {
	app.add_option("--dump",
				   "Snapshot file, loaded at startup and written "
				   "by SAVE, BGSAVE and on shutdown")
		->envname("REDIS_DUMP_FILE")
		->option_text("<file>")
		->group("Persistence")
		->default_val("dump.snap");
	app.add_flag("--appendonly",
				 "Log every write command to an append-only file and replay "
				 "it at startup, so writes since the last snapshot survive a "
				 "crash")
		->envname("REDIS_APPENDONLY")
		->group("Persistence")
		->default_val(false);
	app.add_option("--appendfsync",
				   "When the append-only file is forced to disk: 'always' "
				   "before replying, 'everysec' once a second, 'no' never")
		->envname("REDIS_APPENDFSYNC")
		->option_text("<policy>")
		->group("Persistence")
		->check(CLI::IsMember(fsync_policy_names()))
		->default_val(enum_name(AofConfig{}.fsync));
	app.add_option("--appenddir", "Directory of the append-only files")
		->envname("REDIS_APPENDDIR")
		->option_text("<dir>")
		->group("Persistence")
		->default_val("appendonlydir");
}

/// What one client, and how many, may use.
void add_client_limits(CLI::App &app) {
	app.add_option("--maxclients", "Maximum number of simultaneous clients")
		->envname("REDIS_MAXCLIENTS")
		->option_text("<count>")
		->group("Limits")
		->check(CLI::PositiveNumber)
		->default_val(NetLimits{}.max_clients);
	app.add_option("--client-query-buffer-limit",
				   "Bytes one client may have buffered, not yet parsed")
		->envname("REDIS_CLIENT_QUERY_BUFFER_LIMIT")
		->option_text("<bytes>")
		->group("Limits")
		->check(CLI::PositiveNumber)
		->default_val(NetLimits{}.max_query_buffer);
	app.add_option("--client-output-buffer-limit",
				   "Bytes of unsent replies after which a client is dropped")
		->envname("REDIS_CLIENT_OUTPUT_BUFFER_LIMIT")
		->option_text("<bytes>")
		->group("Limits")
		->check(CLI::PositiveNumber)
		->default_val(NetLimits{}.max_output_buffer);
}

/// When an idle or unanswered client is closed.
void add_client_timeouts(CLI::App &app) {
	app.add_option("--idle-timeout",
				   "Close a client idle this many seconds; 0 never")
		->envname("REDIS_IDLE_TIMEOUT")
		->option_text("<seconds>")
		->group("Limits")
		->check(CLI::NonNegativeNumber)
		->default_val(0);
	app.add_option("--request-timeout",
				   "Close a client whose request is not answered (executed "
				   "and its replies written) within this many seconds; 0 "
				   "never")
		->envname("REDIS_REQUEST_TIMEOUT")
		->option_text("<seconds>")
		->group("Limits")
		->check(CLI::NonNegativeNumber)
		->default_val(0);
}

/// The keyspace's memory limit and what happens past it.
void add_memory_options(CLI::App &app) {
	app.add_option("--maxmemory",
				   "Bytes the keyspace may use; past them, --maxmemory-policy "
				   "applies. 0 for no limit")
		->envname("REDIS_MAXMEMORY")
		->option_text("<bytes>")
		->group("Limits")
		->check(CLI::NonNegativeNumber)
		->default_val(MemoryLimitSettings{}.max_bytes);
	app.add_option(
		   "--maxmemory-policy",
		   "Past --maxmemory: 'noeviction' refuses writes that grow the "
		   "keyspace; 'allkeys-lru' evicts the least recently used "
		   "keys; 'volatile-lru' only those with a deadline")
		->envname("REDIS_MAXMEMORY_POLICY")
		->option_text("<policy>")
		->group("Limits")
		->check(CLI::IsMember({"noeviction", "allkeys-lru", "volatile-lru"}))
		->default_val(std::string(format_as(MemoryLimitSettings{}.policy)));
	app.add_option("--maxmemory-samples",
				   "Keys sampled to pick each one to evict; more is closer to "
				   "exact LRU and slower")
		->envname("REDIS_MAXMEMORY_SAMPLES")
		->option_text("<count>")
		->group("Limits")
		->check(CLI::PositiveNumber)
		->default_val(MemoryLimitSettings{}.samples);
}

/// What clients may change, and the sandbox.
void add_access_options(CLI::App &app) {
	app.add_flag("--enable-config-set",
				 "Let any client change settings with CONFIG SET (there is no "
				 "authentication, so leave it off unless the port is private)")
		->envname("REDIS_ENABLE_CONFIG_SET")
		->group("Limits")
		->default_val(false);

	app.add_option("--sandbox",
				   "On Linux, once started, open only the server's own files "
				   "and make only the system calls it needs; 'no' turns this "
				   "off")
		->envname("REDIS_SANDBOX")
		->option_text("yes|no")
		->group("Limits")
		->check(CLI::IsMember({"yes", "no"}))
		->default_val("yes");
}

/// The command watchdog and logging.
void add_diagnostic_options(CLI::App &app) {
	app.add_option("--watchdog-ms",
				   "Warn when one command runs this many milliseconds, "
				   "holding up every client; 0 never")
		->envname("REDIS_WATCHDOG_MS")
		->option_text("<ms>")
		->group("Diagnostics")
		->check(CLI::NonNegativeNumber)
		->default_val(diagnostics::CommandWatchdogSettings{}.threshold.count());

	app.add_option("--log-file", "Log file path")
		->envname("REDIS_LOGFILE")
		->group("Logging")
		->default_val("redis_server.log")
		->option_text("<file>");
	app.add_option("--log-level", "Log level")
		->envname("REDIS_LOGLEVEL")
		->group("Logging")
		->default_val("info");
}
} // namespace

CLI::App_p setup_cli_options() {
	auto app = std::make_shared<CLI::App>("Redis-like server");
	app->formatter(std::make_shared<MyFormatter>());
	// Version + config
	app->set_version_flag(
		"--version",
		fmt::format("version={}, bits={}", "1.0.0", sizeof(long) * CHAR_BIT));
	app->set_config("--config", "", "Config file path")
		->option_text("<file>")
		->check(CLI::ExistingFile)
		->envname("REDIS_CONFIG_FILE");

	add_network_options(*app);
	add_persistence_options(*app);
	add_client_limits(*app);
	add_client_timeouts(*app);
	add_memory_options(*app);
	add_access_options(*app);
	add_diagnostic_options(*app);
	return app;
}

} // namespace redis
