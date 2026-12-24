#include "confine_files.hpp"
#include "core/logging/guard.hpp"
#include "core/os/child_process.hpp"
#include "server/diagnostics/crash.hpp"
#include "server/log_channels.hpp"
#include "server/redis_server.hpp"
#include "server_config.hpp"
#include "setup_cli_options.hpp"

#include <CLI/CLI.hpp>
#include <fmt/base.h>
#include <spdlog/logger.h>

#include <cstdint>
#include <cstdio> // IWYU pragma: keep (stderr: Linux and MinGW disagree)
#include <cstdlib>
#include <exception>
#include <string>

namespace {
/// Who is running, and how: what an operator compares against a crash report
/// or a core dump.
void log_startup(spdlog::logger &log, const CLI::App &app) {
	log.info("Server started, pid {}, port {}, {} I/O thread(s), dump file {}",
			 redis::os::current_pid(),
			 app.get_option("--port")->as<uint16_t>(),
			 app.get_option("--io-threads")->as<unsigned>(),
			 app.get_option("--dump")->as<std::string>());

	if (app.count("--config") != 0U)
		log.info("Using config file: {}",
				 app.get_option("--config")->as<std::string>());
}

/// Confine the files when \p is_sandboxed. \return false when that failed,
/// which is logged.
bool start_sandbox(spdlog::logger &log, const CLI::App &app,
				   bool is_sandboxed) {
	if (!is_sandboxed) {
		log.warn("Sandbox off (--sandbox no)");
		return true;
	}
	const auto confined = redis::confine_files(app);
	if (!confined) {
		log.critical("{} (--sandbox no to start without it)", confined.error());
		return false;
	}
	log.info("Sandbox: files {}", *confined);
	return true;
}

/// Build the server the options describe and run it. \return The exit code.
int serve(spdlog::logger &log, const CLI::App &app) {
	const bool is_sandboxed =
		app.get_option("--sandbox")->as<std::string>() == "yes";
	if (!start_sandbox(log, app, is_sandboxed)) return EXIT_FAILURE;

	auto server = redis::RedisServer::create_from(
		redis::server_config(app, is_sandboxed));
	if (!server) {
		log.critical("{}", server.error());
		return EXIT_FAILURE;
	}
	if (const auto ran = (*server)->run(); !ran) {
		log.critical("{}", ran.error());
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

int run(int argc, char **argv) {
	const auto app = redis::setup_cli_options();
	CLI11_PARSE(*app, argc, argv);

	// Shuts logging down (joining the async writer) on every return path.
	const redis::logging::guard log_guard{{
		.level    = app->get_option("--log-level")->as<std::string>(),
		.log_file = app->get_option("--log-file")->as<std::string>(),
		.channels = redis::logging::channel_names(),
	}};
	auto &log = redis::logging::logger_for(redis::logging::channel::server);
	try {
		redis::diagnostics::install_crash_handler(
			app->get_option("--log-file")->as<std::string>());
		log_startup(log, *app);
		return serve(log, *app);
	} catch (const std::exception &e) {
		// Not expected: setup and run() report their failures as values. This
		// keeps an exception that escapes anyway from ending the process
		// without a log line (the logger is up from here on).
		log.critical("{}", e.what());
		return EXIT_FAILURE;
	}
}
} // namespace

int main(int argc, char **argv) {
	// Only what fails before logging is up (options, log file) lands here: it
	// has nowhere to be logged, so report it on stderr instead of letting it
	// end the process. run() logs everything after that itself.
	try {
		return run(argc, argv);
	} catch (const std::exception &e) {
		fmt::println(stderr, "fatal: {}", e.what());
		return EXIT_FAILURE;
	}
}
