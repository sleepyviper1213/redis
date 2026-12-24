// shutdown() with the async logger, as the server ends: everything queued
// must reach the file, and under ThreadSanitizer the logger must be freed in
// an order it can see (the worker is joined before the last reference goes).
#include "core/logging.hpp"
#include "server/log_channels.hpp"
#include "support/temp_file.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>
#include <spdlog/spdlog.h>

#include <fstream>
#include <sstream>
#include <string>

namespace {
/// The suite's own logging, as logging.setup.cpp installs it: synchronous and
/// silent.
void restore_test_logging() {
	redis::logging::init({.level    = "off",
						  .log_file = "",
						  .channels = redis::logging::channel_names(),
						  .is_async = false});
}
} // namespace

TEST_CASE("shutting down the async logger writes out everything queued",
		  "[logging]") {
	redis::logging::shutdown(); // the suite's logger
	const redis::test::TempFile file;
	redis::logging::init({.level    = "warn",
						  .log_file = file.path(),
						  .channels = redis::logging::channel_names(),
						  .is_async = true});

	constexpr int LINES = 200;
	for (int i = 0; i < LINES; ++i) spdlog::warn("line {} of {}", i, LINES);
	redis::logging::shutdown();

	std::ifstream in(file.path());
	std::stringstream text;
	text << in.rdbuf();
	in.close();
	restore_test_logging();

	for (int i = 0; i < LINES; ++i)
		CHECK_THAT(
			text.str(),
			Catch::Matchers::ContainsSubstring(fmt::format("line {} of", i)));
}

TEST_CASE("Every line names the thread that wrote it", "[logging]") {
	redis::logging::shutdown(); // the suite's logger
	const redis::test::TempFile file;
	redis::logging::init({.level    = "info",
						  .log_file = file.path(),
						  .channels = redis::logging::channel_names(),
						  .is_async = false});
	spdlog::info("from the test thread");
	redis::logging::shutdown();

	std::ifstream in(file.path());
	std::stringstream text;
	text << in.rdbuf();
	in.close();
	restore_test_logging();

	using Catch::Matchers::ContainsSubstring;
	CHECK_THAT(text.str(), ContainsSubstring("] [t:"));
	CHECK_THAT(text.str(), ContainsSubstring("from the test thread"));
}
