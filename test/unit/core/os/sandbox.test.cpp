// The sandbox (ADR-0014; TC-334, TC-335). Each scenario sandboxes a forked
// child and looks at how it ends: the restrictions cannot be undone, and must
// not reach the test runner.
#include "core/os/sandbox.hpp"

#include "core/config.hpp"
#include "core/os/fd.hpp"
#include "support/temp_file.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <string_view>

#if REDIS_HAS_SANDBOX
#include <sys/syscall.h>
#include <sys/wait.h>

#include <cerrno>
#include <fcntl.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers): signal()
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using redis::os::Confinement;

/// How a child ended.
struct Ending {
	bool is_signalled = false;
	int signal        = 0;
	int status        = -1; ///< the exit status, when not signalled
};

// What a child reports through its exit status.
constexpr int PASSED       = 0;
constexpr int FAILED       = 1;
constexpr int NOT_APPLIED  = 77; ///< the kernel has no such sandbox
constexpr int SETUP_FAILED = 78;

/// Run \p body in a forked child, which exits with what it returns.
template <typename Body>
Ending in_child(Body body) {
	const auto pid = ::fork();
	REQUIRE(pid >= 0);
	if (pid == 0) {
		// The default action: the runner's handlers are not the child's.
		::signal(SIGSYS, SIG_DFL);
		::_exit(body());
	}
	int status = 0;
	REQUIRE(::waitpid(pid, &status, 0) == pid);
	if (WIFSIGNALED(status))
		return {.is_signalled = true, .signal = WTERMSIG(status), .status = -1};
	return {.is_signalled = false, .signal = 0, .status = WEXITSTATUS(status)};
}

/// Confines system calls, then makes a call that is never allowed.
int call_ptrace() {
	const auto confined = redis::os::confine_syscalls();
	if (!confined || *confined != Confinement::Applied) return SETUP_FAILED;
	// PTRACE_TRACEME: refused, never run.
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): syscall() is the C API
	::syscall(SYS_ptrace, 0, 0, 0, 0);
	return FAILED; // only reached if the call ran
}

/// Confines system calls, then makes only allowed ones.
int stay_within_allowed() {
	const auto confined = redis::os::confine_syscalls();
	if (!confined || *confined != Confinement::Applied) return SETUP_FAILED;
	return ::getpid() > 0 ? PASSED : FAILED;
}

bool can_create(const fs::path &file) {
	const auto fd = redis::os::Fd::adopt(
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): C API
		::open(file.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600));
	return fd.is_open();
}

/// Confines files to \p allowed, then creates a file there and one in
/// \p other, which must be refused with EACCES.
int create_inside_and_outside(const fs::path &allowed, const fs::path &other) {
	const std::array read_write{allowed};
	const auto confined =
		redis::os::confine_paths({.read_write = read_write, .read_only = {}});
	if (!confined) return SETUP_FAILED;
	if (*confined == Confinement::NotSupported) return NOT_APPLIED;
	if (!can_create(allowed / "inside")) return FAILED;
	if (can_create(other / "outside") || errno != EACCES) return FAILED;
	return PASSED;
}

} // namespace

SCENARIO("A call outside the allow-list is refused", "[sandbox][fork]") {
	WHEN("a confined child calls ptrace") {
		const Ending ending = in_child(call_ptrace);

		THEN("it ends with SIGSYS, the call not run") {
			CHECK(ending.is_signalled);
			CHECK(ending.signal == SIGSYS);
		}
	}
	WHEN("a confined child makes only allowed calls") {
		const Ending ending = in_child(stay_within_allowed);

		THEN("it exits normally") {
			CHECK_FALSE(ending.is_signalled);
			CHECK(ending.status == PASSED);
		}
	}
	THEN("refused calls are named in a report") {
		CHECK(redis::os::syscall_name(SYS_ptrace) == "ptrace");
		CHECK(redis::os::syscall_name(SYS_socket) == "socket");
		CHECK(redis::os::syscall_name(SYS_read) == "read");
		CHECK(redis::os::syscall_name(-1).empty());
	}
}

SCENARIO("Landlock confines files to the allowed directories",
		 "[sandbox][fork]") {
	GIVEN("an allowed directory and another") {
		const redis::test::TempDir allowed;
		const redis::test::TempDir other;
		REQUIRE(fs::create_directory(allowed.path()));
		REQUIRE(fs::create_directory(other.path()));

		WHEN("a child confined to the first creates a file in each") {
			const Ending ending = in_child([&] {
				return create_inside_and_outside(allowed.path(), other.path());
			});

			if (ending.status == NOT_APPLIED)
				SKIP("this kernel has no Landlock");
			THEN("only the one inside is created") {
				CHECK_FALSE(ending.is_signalled);
				CHECK(ending.status == PASSED);
			}
		}
	}
}

#else

SCENARIO("Without a sandbox the calls restrict nothing", "[sandbox]") {
	using redis::os::Confinement;
	const std::array<std::filesystem::path, 0> none{};
	CHECK(redis::os::confine_paths({.read_write = none, .read_only = none}) ==
		  Confinement::NotSupported);
	CHECK(redis::os::syscall_name(0).empty());
}

#endif
