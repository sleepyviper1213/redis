// TC-224, TC-301, TC-302: a fatal signal gets a crash report, and a report that
// hangs still ends in an abort (UC-018 A2, DX-100).
//
// Starts its own server binary, so it runs only where the suite is given one
// (scripts/test/test_server.sh sets REDIS_TEST_SERVER_BIN) and only on POSIX,
// which has fork(). Otherwise it skips.

#include "core/config.hpp"
#include "support/test_client.hpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_quantifiers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <fmt/format.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <span>
#include <string>
#include <thread>

#if !REDIS_WINDOWS
#include <sys/types.h>
#include <sys/wait.h>

#include <csignal>
#include <signal.h> // NOLINT(modernize-deprecated-headers): POSIX kill, signals
#include <stdlib.h> // NOLINT(modernize-deprecated-headers): POSIX setenv, W* macros
#include <unistd.h>

using Catch::Matchers::ContainsSubstring;

namespace {

namespace fs = std::filesystem;
using Clock  = std::chrono::steady_clock;

/// How a process ended: the signal that killed it, or 0.
struct Ending {
	int signal = 0;
	std::chrono::milliseconds waited{0};
};

/// Starts \p binary on \p port with its log in \p log_file, with each of
/// \p seams set in its environment. The test seams, read once the crash
/// handler is installed: the server faults (REDIS_TEST_CRASH_FAULT), overflows
/// its stack (REDIS_TEST_CRASH_STACK_OVERFLOW), or its report stalls
/// (REDIS_TEST_CRASH_REPORT_HANG).
pid_t spawn_server(const std::string &binary, int port,
				   const fs::path &log_file,
				   std::span<const char *const> seams) {
	const std::string port_text = std::to_string(port);
	const std::string log_text  = log_file.string();
	const pid_t pid             = fork();
	if (pid == 0) {
		// NOLINTNEXTLINE(concurrency-mt-unsafe): the forked child has one thread
		for (const char *seam : seams) setenv(seam, "1", 1);
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): execl is a variadic POSIX API
		execl(binary.c_str(),
			  binary.c_str(),
			  "--port",
			  port_text.c_str(),
			  "--log-file",
			  log_text.c_str(),
			  static_cast<char *>(nullptr));
		_exit(127);
	}
	return pid;
}

/// The signal that ended \p pid, waiting up to 15 s; -1 if it did not end (then
/// killed).
Ending wait_for_signal(pid_t pid) {
	const auto start = Clock::now();
	for (int i = 0; i < 150; ++i) {
		int status = 0;
		if (waitpid(pid, &status, WNOHANG) == pid) {
			return {.signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0,
					.waited =
						std::chrono::duration_cast<std::chrono::milliseconds>(
							Clock::now() - start)};
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	kill(pid, SIGKILL);
	waitpid(pid, nullptr, 0);
	return {.signal = -1, .waited = std::chrono::milliseconds(15000)};
}

/// REDIS_TEST_SERVER_BIN, or null.
const char *server_binary() {
	// NOLINTNEXTLINE(concurrency-mt-unsafe): read before the test starts any thread
	return std::getenv("REDIS_TEST_SERVER_BIN");
}

std::string read_file(const fs::path &path) {
	std::ifstream in(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(in),
			std::istreambuf_iterator<char>()};
}

/// Starts a server that faults with a real SIGSEGV once its crash handler is
/// installed (REDIS_TEST_CRASH_FAULT), plus \p extra_seam if not null, and
/// reports how it ended. Not kill() from here: ThreadSanitizer holds an
/// asynchronous signal back until the thread reaches a call it intercepts, and
/// the server may not end in time.
Ending crash_server(const std::string &binary, int port,
					const fs::path &log_file, const char *extra_seam) {
	const std::array seams{"REDIS_TEST_CRASH_FAULT", extra_seam};
	const std::span<const char *const> used(seams.data(),
											extra_seam == nullptr ? 1 : 2);
	const pid_t pid = spawn_server(binary, port, log_file, used);
	REQUIRE(pid > 0);
	return wait_for_signal(pid);
}

} // namespace

TEST_CASE("TC-224: A fault ends with the report and the original signal",
		  "[crash][integration]") {
	const char *binary = server_binary();
	if (binary == nullptr)
		SKIP("REDIS_TEST_SERVER_BIN is not set; run through "
			 "scripts/test/test_server.sh");

	const fs::path dir =
		fs::temp_directory_path() / fmt::format("tc224-{}", getpid());
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path log_file = dir / "server.log";

	const auto ending =
		crash_server(binary, test_port() + 2, log_file, nullptr);
	CHECK(ending.signal == SIGSEGV);

	const std::string log = read_file(log_file);
	CHECK_THAT(log, ContainsSubstring("=== REDIS BUG REPORT START"));
	CHECK_THAT(log, ContainsSubstring("Crashed by signal: SIGSEGV"));
	CHECK_THAT(log, ContainsSubstring("=== REDIS BUG REPORT END"));
	// TC-340: frames name their binary and the offset in it (DX-98).
	CHECK_THAT(log, ContainsSubstring("------ STACK TRACE ------\n#0 0x"));
	CHECK_THAT(log,
			   ContainsSubstring(
				   fmt::format("{}+0x", fs::path(binary).filename().string())));

	fs::remove_all(dir);
}

TEST_CASE("TC-301: A hung crash report ends in an abort",
		  "[crash][integration]") {
	const char *binary = server_binary();
	if (binary == nullptr)
		SKIP("REDIS_TEST_SERVER_BIN is not set; run through "
			 "scripts/test/test_server.sh");

	const fs::path dir =
		fs::temp_directory_path() / fmt::format("tc301-{}", getpid());
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path log_file = dir / "server.log";

	const auto ending = crash_server(
		binary, test_port() + 3, log_file, "REDIS_TEST_CRASH_REPORT_HANG");
	// SIGABRT, not SIGSEGV (the report never finished) and not -1 (it ended).
	CHECK(ending.signal == SIGABRT);
	// The watchdog is 3 s; startup and the poll add a little.
	CHECK(ending.waited >= std::chrono::milliseconds(2500));
	CHECK(ending.waited < std::chrono::milliseconds(6000));

	// The report stalled after its first line, so it never got to its end.
	CHECK_THAT(read_file(log_file),
			   !ContainsSubstring("=== REDIS BUG REPORT END"));

	fs::remove_all(dir);
}

TEST_CASE("TC-302: A stack overflow is named in the report",
		  "[crash][integration]") {
	const char *binary = server_binary();
	if (binary == nullptr)
		SKIP("REDIS_TEST_SERVER_BIN is not set; run through "
			 "scripts/test/test_server.sh");

	const fs::path dir =
		fs::temp_directory_path() / fmt::format("tc302-{}", getpid());
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path log_file = dir / "server.log";

	// The seam overflows the stack at install time, so the server never
	// listens: wait for it to end, not for it to accept a connection.
	constexpr std::array seams{"REDIS_TEST_CRASH_STACK_OVERFLOW"};
	const pid_t pid = spawn_server(binary, test_port() + 4, log_file, seams);
	REQUIRE(pid > 0);
	const auto ending = wait_for_signal(pid);
	CHECK(ending.signal == SIGSEGV);

	const std::string log = read_file(log_file);
	CHECK_THAT(log, ContainsSubstring("Crashed by signal: SIGSEGV"));
	CHECK_THAT(log, ContainsSubstring("Stack overflow"));
	CHECK_THAT(log, ContainsSubstring("=== REDIS BUG REPORT END"));

	fs::remove_all(dir);
}

namespace {
/// Starts the server with only \p seam set, and waits for the signal it ends
/// of; the seam crashes it at install, so it never listens.
Ending crash_with(const std::string &binary, int port, const fs::path &log_file,
				  const char *seam) {
	const std::array seams{seam};
	const pid_t pid = spawn_server(binary, port, log_file, seams);
	REQUIRE(pid > 0);
	return wait_for_signal(pid);
}
} // namespace

TEST_CASE("TC-338: A failed REDIS_VERIFY is the report's reason",
		  "[crash][integration]") {
	const char *binary = server_binary();
	if (binary == nullptr)
		SKIP("REDIS_TEST_SERVER_BIN is not set; run through "
			 "scripts/test/test_server.sh");

	const fs::path dir =
		fs::temp_directory_path() / fmt::format("tc338-{}", getpid());
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path log_file = dir / "server.log";

	const auto ending = crash_with(
		binary, test_port() + 5, log_file, "REDIS_TEST_CRASH_VERIFY");
	CHECK(ending.signal == SIGABRT);

	const std::string log = read_file(log_file);
	const auto start      = log.find("=== REDIS BUG REPORT START");
	const auto reason =
		log.find("Assertion failed: seam_fault_address == 0 at ");
	const auto trace = log.find("------ STACK TRACE ------");
	REQUIRE(start != std::string::npos);
	REQUIRE(reason != std::string::npos);
	CHECK(start < reason);
	CHECK(reason < trace);
	CHECK_THAT(log, ContainsSubstring("crash_posix.cpp:"));
	CHECK_THAT(log, ContainsSubstring(": the crash test seam\n"));
	CHECK_THAT(log, ContainsSubstring("=== REDIS BUG REPORT END"));

	fs::remove_all(dir);
}

TEST_CASE("TC-339: A trap is reported", "[crash][integration]") {
	const char *binary = server_binary();
	if (binary == nullptr)
		SKIP("REDIS_TEST_SERVER_BIN is not set; run through "
			 "scripts/test/test_server.sh");

	const fs::path dir =
		fs::temp_directory_path() / fmt::format("tc339-{}", getpid());
	fs::remove_all(dir);
	fs::create_directories(dir);
	const fs::path log_file = dir / "server.log";

	const auto ending =
		crash_with(binary, test_port() + 6, log_file, "REDIS_TEST_CRASH_TRAP");
	// __builtin_trap(): ud2 on x86-64, brk on arm64.
	const std::array is_trap{ending.signal == SIGILL, ending.signal == SIGTRAP};
	INFO("signal " << ending.signal);
	CHECK_THAT(is_trap, Catch::Matchers::AnyTrue());

	const std::string log  = read_file(log_file);
	const std::string name = ending.signal == SIGTRAP ? "SIGTRAP" : "SIGILL";
	CHECK_THAT(log,
			   ContainsSubstring(fmt::format("Crashed by signal: {}", name)));
	CHECK_THAT(log, ContainsSubstring("=== REDIS BUG REPORT END"));

	fs::remove_all(dir);
}
#endif
