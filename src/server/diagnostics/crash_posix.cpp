#include "core/config.hpp"
#include "core/error/failure_note.hpp"
#include "core/error/verify.hpp"
#include "core/os/child_process.hpp"
#include "core/os/fd.hpp"
#include "core/os/sandbox.hpp"
#include "core/size_units.hpp"
#include "crash.hpp"
#include "current_command.hpp"
#include "detail/unwind.hpp"

#include <sys/types.h>
#include <sys/ucontext.h>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers): sigaction
#include <unistd.h>

#if REDIS_HAS_EXECINFO
#include <execinfo.h>
#endif

#if REDIS_LINUX
#include <elf.h>
#include <link.h>
#elif REDIS_APPLE
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

// Everything reachable from the signal handler must be async-signal-safe:
// no allocation, no stdio, no locks, so no logger and no fmt. Output goes
// through write(2), numbers through the small formatter below. The handler
// path is built without AddressSanitizer (REDIS_NO_SANITIZE_ADDRESS, DX-97).
namespace redis::diagnostics {
namespace {

// The handler's state is global: a signal handler gets no context of its own,
// so what it reads was put at namespace scope at install time.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)

/// The log file, opened at install time (the owner; the handler only reads the
/// number): open(2) is safe in a handler, but a
/// path string is not something to rely on while the heap may be corrupt.
os::Fd log_fd;

/// Set by the first fatal signal (DX-97): a second one on the same thread is
/// a fault inside the report and skips straight to the default action; one on
/// another thread waits for the report instead of cutting it short.
std::atomic<bool> is_reporting{false};
thread_local bool is_reporting_thread = false;

// SIGSYS: a system call the sandbox refused (ADR-0014). SIGTRAP: a trap
// (__builtin_trap() on arm64, libc++ hardening, UBSan in trap mode; DX-97).
constexpr std::array FATAL_SIGNALS{
	SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGSYS, SIGTRAP};

/// How long the report may take before on_report_timeout() ends the process.
constexpr unsigned REPORT_TIMEOUT_SECONDS = 3;

/// Test seam for TC-301: set at install time from REDIS_TEST_CRASH_REPORT_HANG,
/// it makes the report stop after its first line, as if a lock were held.
/// Not a documented option.
bool is_stalling_report = false;

/// A crash on a thread that has run out of stack needs another stack to
/// report from. Covers the thread that installed the handler (main).
constexpr std::size_t ALT_STACK_SIZE = 64 * KiB;
/// The strictest alignment a stack needs on a supported system (arm64's).
constexpr std::size_t STACK_ALIGNMENT = 16;
alignas(STACK_ALIGNMENT) std::array<std::byte, ALT_STACK_SIZE> alt_stack;

/// Bounds of the installing thread's stack (DX-84); 0 where unknown.
std::uintptr_t stack_low = 0;

/// One guard page, read at install (DX-99): `sysconf` is not async-signal-safe,
/// and pages are 16 KB on Apple Silicon.
std::uintptr_t guard_page_size = 4 * KiB;

/// How far below the stack's lowest address a fault still counts as running
/// off it: the guard gap, and a large frame that jumps over part of it.
constexpr std::uintptr_t OVERFLOW_WINDOW = 256 * KiB;

/// Unmapped on every supported system (the first page never is), and not null,
/// so neither the compiler nor UBSan turns the write into a trap of its own.
/// Volatile, so the compiler cannot see what it points to.
constexpr std::uintptr_t UNMAPPED_ADDRESS  = 16;
volatile std::uintptr_t seam_fault_address = UNMAPPED_ADDRESS;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// ---- the binaries a frame can be in (DX-98) -------------------------------

/// An executable or shared library mapped into the process, listed at
/// install time. AKA an image in Mach-O and dyld context.
struct LoadedBinary {
	std::uintptr_t start = 0; ///< lowest mapped address
	std::uintptr_t end   = 0; ///< one past the highest
	std::uintptr_t bias  = 0; ///< subtracted from an address to give its offset
	const char *name     = nullptr;
};

/// More than a server loads: its own libraries and the system's.
constexpr std::size_t MAX_BINARIES = 256;

// handler state, see above
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
/// Immutable once installed. A binary loaded later is reported as "?".
std::array<LoadedBinary, MAX_BINARIES> binaries;
std::size_t binary_count = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

#if REDIS_LINUX || REDIS_APPLE
/// Record \p binary, unless the table is full.
void add_binary(const LoadedBinary &binary) noexcept {
	if (binary_count == binaries.size()) return;
	// below size(), checked above
	// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index)
	binaries[binary_count] = binary;
	++binary_count;
}
#endif

#if REDIS_LINUX
/// Room for the executable's path; a longer one is cut short.
constexpr std::size_t EXECUTABLE_PATH_SIZE = 1024;

/// The executable's path: dl_iterate_phdr gives it an empty name.
// handler state, see above
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::array<char, EXECUTABLE_PATH_SIZE> executable_path{};

int collect_binary(dl_phdr_info *info, std::size_t /*size*/, void * /*data*/) {
	if (binary_count == binaries.size()) return 1;
	std::uintptr_t low  = UINTPTR_MAX;
	std::uintptr_t high = 0;
	const std::span segments(info->dlpi_phdr, info->dlpi_phnum);
	for (const auto &segment : segments) {
		if (segment.p_type != PT_LOAD) continue;
		const std::uintptr_t start = info->dlpi_addr + segment.p_vaddr;
		low                        = std::min(low, start);
		high = std::max(high,
						static_cast<std::uintptr_t>(start + segment.p_memsz));
	}
	if (high <= low) return 0;
	const bool is_executable =
		info->dlpi_name == nullptr || *info->dlpi_name == '\0';
	add_binary(
		{.start = low,
		 .end   = high,
		 .bias  = info->dlpi_addr,
		 .name  = is_executable ? executable_path.data() : info->dlpi_name});
	return 0;
}

void collect_binaries() {
	// The array is zeroed and readlink() writes at most size - 1 bytes, so the
	// path stays terminated, and empty if the link cannot be read.
	[[maybe_unused]] const ssize_t length = ::readlink(
		"/proc/self/exe", executable_path.data(), executable_path.size() - 1);
	::dl_iterate_phdr(collect_binary, nullptr);
}
#elif REDIS_APPLE
void collect_binaries() {
	const std::uint32_t count = ::_dyld_image_count();
	for (std::uint32_t i = 0; i < count && binary_count < binaries.size();
		 ++i) {
		const auto *header = reinterpret_cast<const mach_header_64 *>(
			::_dyld_get_image_header(i));
		if (header == nullptr || header->magic != MH_MAGIC_64) continue;
		const auto slide =
			static_cast<std::uintptr_t>(::_dyld_get_image_vmaddr_slide(i));
		std::uintptr_t low  = UINTPTR_MAX;
		std::uintptr_t high = 0;
		const auto *command =
			reinterpret_cast<const load_command *>(header + 1);
		for (std::uint32_t c = 0; c < header->ncmds; ++c) {
			if (command->cmd == LC_SEGMENT_64) {
				const auto *segment =
					reinterpret_cast<const segment_command_64 *>(command);
				if (std::strcmp(segment->segname, SEG_PAGEZERO) != 0 &&
					segment->vmsize != 0) {
					const auto start =
						slide + static_cast<std::uintptr_t>(segment->vmaddr);
					const auto end =
						start + static_cast<std::uintptr_t>(segment->vmsize);
					low  = std::min(low, start);
					high = std::max(high, end);
				}
			}
			command = reinterpret_cast<const load_command *>(
				reinterpret_cast<const char *>(command) + command->cmdsize);
		}
		if (high > low)
			add_binary({.start = low,
						.end   = high,
						.bias  = slide,
						.name  = ::_dyld_get_image_name(i)});
	}
}
#else
void collect_binaries() {}
#endif

REDIS_NO_SANITIZE_ADDRESS const LoadedBinary *
binary_of(std::uintptr_t address) noexcept {
	for (const LoadedBinary &binary : std::span(binaries).first(binary_count))
		if (address >= binary.start && address < binary.end) return &binary;
	return nullptr;
}

// ---- reading a stack that may be corrupt (DX-85) --------------------------

#if REDIS_LINUX
// handler state, see above
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
/// /proc/self/mem, opened at install (before the sandbox): a read of an
/// unmapped address fails with EIO instead of faulting again.
os::Fd memory_fd;
/// The process that opened it: in a forked child the descriptor still reads
/// the parent's memory, so it must not be used there.
pid_t memory_fd_owner = -1;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
#endif

REDIS_NO_SANITIZE_ADDRESS bool
read_frame_record(std::uintptr_t address,
				  detail::FrameRecord &record) noexcept {
#if REDIS_LINUX
	if (!memory_fd.is_open() || ::getpid() != memory_fd_owner) return false;
	const auto n = ::pread(memory_fd.native(),
						   record.data(),
						   sizeof(record),
						   static_cast<off_t>(address));
	return std::cmp_equal(n, sizeof(record));
#elif REDIS_APPLE
	mach_vm_size_t size = 0;
	return ::mach_vm_read_overwrite(
			   ::mach_task_self(),
			   address,
			   sizeof(record),
			   reinterpret_cast<mach_vm_address_t>(record.data()),
			   &size) == KERN_SUCCESS &&
		   size == sizeof(record);
#else
	(void)address;
	(void)record;
	return false;
#endif
}

/// Where the fault happened, from the context the kernel saved.
struct Registers {
	std::uintptr_t pc = 0;
	std::uintptr_t fp = 0;
};

REDIS_NO_SANITIZE_ADDRESS Registers registers_of(const void *context) noexcept {
	if (context == nullptr) return {};
	const auto *uc = static_cast<const ucontext_t *>(context);
#if REDIS_LINUX && REDIS_X86_64
	return {.pc = static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]),
			.fp = static_cast<std::uintptr_t>(uc->uc_mcontext.gregs[REG_RBP])};
#elif REDIS_LINUX && REDIS_AARCH64
	return {.pc = static_cast<std::uintptr_t>(uc->uc_mcontext.pc),
			.fp = static_cast<std::uintptr_t>(uc->uc_mcontext.regs[29])};
#elif REDIS_APPLE && REDIS_AARCH64
	return {.pc = static_cast<std::uintptr_t>(uc->uc_mcontext->__ss.__pc),
			.fp = static_cast<std::uintptr_t>(uc->uc_mcontext->__ss.__fp)};
#elif REDIS_APPLE && REDIS_X86_64
	return {.pc = static_cast<std::uintptr_t>(uc->uc_mcontext->__ss.__rip),
			.fp = static_cast<std::uintptr_t>(uc->uc_mcontext->__ss.__rbp)};
#else
	(void)uc;
	return {};
#endif
}

/// A return address in a system library may carry a pointer authentication
/// code on Apple silicon; strip it to get the address.
REDIS_NO_SANITIZE_ADDRESS std::uintptr_t
strip_pointer_auth(std::uintptr_t address) noexcept {
#if REDIS_APPLE && REDIS_AARCH64
	// xpaclri strips the code from x30 only. It is a hint instruction, so it
	// is a no-op on a CPU without pointer authentication. The value goes
	// through x30 inside the asm, not by a `register` variable (C++17 removed
	// the keyword).
	asm("mov x30, %[address]\n\t"
		"xpaclri\n\t"
		"mov %[address], x30"
		: [address] "+r"(address)
		:
		: "x30");
	return address;
#else
	return address;
#endif
}

// ---- output ---------------------------------------------------------------

/// \p fd is a borrowed number (stderr, or an Fd's get()), never closed.
REDIS_NO_SANITIZE_ADDRESS void write_fd(os::FdNumber fd,
										std::string_view text) noexcept {
	while (os::is_valid(fd) && !text.empty()) {
		const auto n =
			::write(std::to_underlying(fd), text.data(), text.size());
		if (n <= 0) return; // nothing more can be done about it
		text.remove_prefix(static_cast<std::size_t>(n));
	}
}

REDIS_NO_SANITIZE_ADDRESS void out(std::string_view text) noexcept {
	write_fd(os::FdNumber::standard_error, text);
	write_fd(log_fd.get(), text);
}

constexpr unsigned DECIMAL        = 10;
constexpr unsigned HEXADECIMAL    = 16;
constexpr std::string_view DIGITS = "0123456789abcdef";

/// \p value in \p base, without allocating.
REDIS_NO_SANITIZE_ADDRESS void out_number(std::uintmax_t value,
										  unsigned base = DECIMAL) noexcept {
	// One digit per bit: enough for any value in any base from 2 up.
	std::array<char, std::numeric_limits<std::uintmax_t>::digits> buf{};
	const std::span<char> digits(buf);
	auto pos = digits.size();
	do {
		--pos;
		digits[pos] = DIGITS[value % base];
		value /= base;
	} while (value != 0 && pos > 0);
	if (base == HEXADECIMAL) out("0x");
	std::string_view text{buf.data(), buf.size()};
	text.remove_prefix(pos);
	out(text);
}

REDIS_NO_SANITIZE_ADDRESS std::string_view signal_name(int sig) noexcept {
	switch (sig) {
	case SIGSEGV: return "SIGSEGV";
	case SIGBUS: return "SIGBUS";
	case SIGFPE: return "SIGFPE";
	case SIGILL: return "SIGILL";
	case SIGABRT: return "SIGABRT";
	case SIGSYS: return "SIGSYS";
	case SIGTRAP: return "SIGTRAP";
	default: return "signal";
	}
}

REDIS_NO_SANITIZE_ADDRESS void report_command() noexcept {
	const auto cmd = current_command();
	out("Current command: ");
	if (cmd.name.empty()) {
		out("(none)\n");
		return;
	}
	out(cmd.name);
	out(" (");
	out_number(cmd.argc);
	out(" args)\n");
}

/// "#<n> 0x<address> <binary>+0x<offset>" (DX-98); scripts/profile/symbolize.sh
/// turns the binary and offset into a function and a line.
REDIS_NO_SANITIZE_ADDRESS void out_frame(std::size_t index,
										 std::uintptr_t address) noexcept {
	out("#");
	out_number(index);
	out(" ");
	out_number(address, HEXADECIMAL);
	out(" ");
	if (const LoadedBinary *binary = binary_of(address)) {
		out(binary->name != nullptr ? std::string_view{binary->name} : "?");
		out("+");
		out_number(address - binary->bias, HEXADECIMAL);
	} else {
		out("?");
	}
	out("\n");
}

/// Prints each return address the walk finds, one byte back: at the call
/// instruction, not the one after it.
struct FramePrinter {
	std::size_t next_index = 1;

	REDIS_NO_SANITIZE_ADDRESS void
	operator()(std::uintptr_t return_address) noexcept {
		out_frame(next_index++, strip_pointer_auth(return_address) - 1);
	}
};

/// The frames from the faulting instruction outwards, by the frame-pointer
/// walk (DX-85). \return How many were printed.
REDIS_NO_SANITIZE_ADDRESS std::size_t
report_walked_frames(const void *context) noexcept {
	const Registers regs = registers_of(context);
	if (regs.pc == 0) return 0;
	out_frame(0, regs.pc);
	FramePrinter printer;
	detail::unwind_frames(
		regs.fp, {}, read_frame_record, printer, detail::MAX_FRAMES - 1);
	return printer.next_index;
}

REDIS_NO_SANITIZE_ADDRESS void report_backtrace(const void *context) noexcept {
	out("\n------ STACK TRACE ------\n");
	if (report_walked_frames(context) >= 2) return;
	// Too short to be the stack: no frame pointers here. backtrace() can
	// unwind without them, at the cost of being less safe (DX-85).
#if REDIS_HAS_EXECINFO
	out("(frame pointers missing; unwound by backtrace())\n");
	std::array<void *, detail::MAX_FRAMES> frames{};
	const int depth =
		::backtrace(frames.data(), static_cast<int>(frames.size()));
	std::size_t index = 0;
	for (const void *frame :
		 std::span(frames).first(static_cast<std::size_t>(std::max(depth, 0))))
		// the address, to print
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
		out_frame(index++, reinterpret_cast<std::uintptr_t>(frame));
#else
	out("(no stack trace on this platform; use the core dump)\n");
#endif
}

/// Whether \p fault_address lies just below, or at the edge of, the recorded
/// stack: a SIGSEGV there is an overflow, not a wild pointer.
REDIS_NO_SANITIZE_ADDRESS bool
is_stack_overflow(std::uintptr_t fault_address) noexcept {
	return stack_low != 0 && fault_address < stack_low + guard_page_size &&
		   fault_address + OVERFLOW_WINDOW >= stack_low;
}

#if REDIS_LINUX
// siginfo_t, sigset_t and stack_t below are <signal.h>'s, and pthread_attr_t
// <pthread.h>'s; glibc declares them in bits/ headers, which the include
// cleaner asks for instead.

/// The system call the sandbox refused, by number and, when known, name.
REDIS_NO_SANITIZE_ADDRESS void
// <signal.h>, see above
// NOLINTNEXTLINE(misc-include-cleaner)
report_refused_call(const siginfo_t &info) noexcept {
	out("Refused system call: ");
	// <signal.h>
	// NOLINTNEXTLINE(misc-include-cleaner)
	const std::string_view name = os::syscall_name(info.si_syscall);
	out(name.empty() ? std::string_view{"unknown"} : name);
	out(" (");
	out_number(static_cast<unsigned>(info.si_syscall));
	out("); the sandbox allows only what the server needs (ADR-0014, "
		"--sandbox no to turn it off)\n");
}
#endif

/// The report hung (a lock held by the crashed thread, a corrupt heap behind
/// a libc call): give up on it and die with a core dump, which is what a
/// crash with no report would have done.
void on_report_timeout(int /*sig*/) {
	// Nothing to do if it fails: abort() still ends the process.
	(void)::signal(SIGABRT, SIG_DFL);
	std::abort();
}

/// The exit status a shell gives a process a signal ended: this plus the
/// signal's number.
constexpr int SIGNAL_EXIT_BASE = 128;

/// End the process of \p sig, as if no handler had been installed: with its
/// default action (a core dump where enabled), on this thread (DX-97).
[[noreturn]] REDIS_NO_SANITIZE_ADDRESS void die_of(int sig) noexcept {
	struct sigaction action{};
	action.sa_handler = SIG_DFL;
	sigemptyset(&action.sa_mask);
	::sigaction(sig, &action, nullptr);
	sigset_t unblock; // NOLINT(misc-include-cleaner): <signal.h>
	sigemptyset(&unblock);
	sigaddset(&unblock, sig);
	::pthread_sigmask(SIG_UNBLOCK, &unblock, nullptr);
	(void)::raise(sig); // a failure falls through to the _exit()
	::_exit(SIGNAL_EXIT_BASE +
			sig);       // only if the signal did not end the process
}

REDIS_NO_SANITIZE_ADDRESS void write_report(int sig, const siginfo_t *info,
											const void *context) noexcept {
	out("Crashed by signal: ");
	out(signal_name(sig));
	out(" (");
	out_number(static_cast<unsigned>(sig));
	out(")\n");
	// DX-96: why it aborted, when a REDIS_VERIFY says so.
	if (const auto note = redis::detail::failure_note(); !note.empty()) {
		out("Assertion failed: ");
		out(note);
		out("\n");
	}
	if ((sig == SIGSEGV || sig == SIGBUS) && info != nullptr) {
		// the address, to compare and print; si_addr is <signal.h>'s
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,misc-include-cleaner)
		const auto fault = reinterpret_cast<std::uintptr_t>(info->si_addr);
		out("Fault address: ");
		out_number(fault, HEXADECIMAL);
		out("\n");
		// DX-84: a fault at the end of the stack is the stack running out,
		// not a wild pointer.
		if (is_stack_overflow(fault))
			out("Stack overflow: the fault is at the end of the main "
				"thread's stack\n");
	}
#if REDIS_LINUX
	if (sig == SIGSYS && info != nullptr) report_refused_call(*info);
#endif
	out("Pid: ");
	out_number(static_cast<std::uintmax_t>(::getpid()));
	out("\n");
	report_command();
	report_backtrace(context);
}

REDIS_NO_SANITIZE_ADDRESS void on_fatal_signal(int sig, siginfo_t *info,
											   void *context) {
	if (is_reporting.exchange(true)) {
		// A fault inside the report: give up on it. Another thread's crash:
		// let the report finish; its thread ends the process (or the DX-100
		// alarm does).
		if (is_reporting_thread) die_of(sig);
		for (;;) ::pause();
	}
	is_reporting_thread = true;
	::alarm(REPORT_TIMEOUT_SECONDS);
	out("\n\n=== REDIS BUG REPORT START: Cut & paste starting from "
		"here ===\n");
	if (is_stalling_report)
		for (;;) ::pause(); // only SIGALRM gets us out
	write_report(sig, info, context);
	out("\n=== REDIS BUG REPORT END. Make sure to include from START "
		"to END. ===\n\n");
	if (log_fd.is_open()) ::fsync(log_fd.native());
	die_of(sig);
}

/// Not in a signal handler, but the process is about to abort: report the
/// exception, then let SIGABRT write the rest of the report.
[[noreturn]] void on_terminate() noexcept {
	out("\nUncaught exception");
	if (const auto current = std::current_exception()) {
		try {
			std::rethrow_exception(current);
		} catch (const std::exception &e) {
			out(": ");
			out(e.what());
		} catch (...) { out(" of an unknown type"); }
	}
	out("\n");
	std::abort();
}

void record_stack_bounds() noexcept {
	if (const long page = ::sysconf(_SC_PAGESIZE); page > 0)
		guard_page_size = static_cast<std::uintptr_t>(page);
#if REDIS_LINUX
	// <pthread.h>, see report_refused_call
	// NOLINTNEXTLINE(misc-include-cleaner)
	pthread_attr_t attr;
	if (::pthread_getattr_np(::pthread_self(), &attr) != 0) return;
	void *low        = nullptr;
	std::size_t size = 0;
	if (::pthread_attr_getstack(&attr, &low, &size) == 0)
		// an address to compare
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
		stack_low = reinterpret_cast<std::uintptr_t>(low);
	::pthread_attr_destroy(&attr);
#elif REDIS_APPLE
	// macOS gives the top of the stack, which grows down from it.
	const auto top = reinterpret_cast<std::uintptr_t>(
		::pthread_get_stackaddr_np(::pthread_self()));
	const std::size_t size = ::pthread_get_stacksize_np(::pthread_self());
	if (top > size) stack_low = top - size;
#endif
}

/// Make the calls the report makes once now, so none is bound for the first
/// time in the handler, where the dynamic loader's lock may be held (the
/// Release configuration is not linked with -z now).
void warm_up_report() {
#if REDIS_HAS_EXECINFO
	// The first call also loads the unwinder, which allocates.
	std::array<void *, 1> frames{};
	(void)::backtrace(frames.data(), 1);
#endif
	detail::FrameRecord record{};
	// any readable address will do
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
	(void)read_frame_record(reinterpret_cast<std::uintptr_t>(&record), record);
	write_fd(log_fd.get(), {});
	(void)::getpid();
}

/**
 * \brief Overflows the stack on purpose.
 *
 * Never returns normally; the volatile buffer and the work after the call
 * keep the compiler from turning the recursion into a loop. Every byte of the
 * buffer is written, so each frame touches all of its pages and the overflow
 * lands on the guard page with a store. Writing two bytes was enough only by
 * luck of the build: under clang's ThreadSanitizer without
 * -ftrivial-auto-var-init=zero (hardening) the frames could skip the guard
 * page, and the server hung or died with no report (TC-302).
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winfinite-recursion"

/// Each frame's share of the overflow: several frames per guard page.
constexpr std::size_t OVERFLOW_FRAME_SIZE = 1024;

// the overflow is the point
// NOLINTNEXTLINE(misc-no-recursion)
[[gnu::noinline]] int recurse_forever(int depth) {
	volatile char buffer[OVERFLOW_FRAME_SIZE];
	for (volatile char &byte : buffer) byte = static_cast<char>(depth);
	const int result = recurse_forever(depth + 1);
	buffer[1]        = static_cast<char>(result);
	return buffer[0] + buffer[1];
}

#pragma GCC diagnostic pop

bool is_seam_set(const char *name) {
	return std::getenv(name) != nullptr; // NOLINT(concurrency-mt-unsafe): read
										 // before any thread starts
}

/// The crash test seams (TC-224, TC-301, TC-302, TC-338, TC-339), read once
/// the handler is installed; each makes the server crash a different way.
/// Not documented options.
void run_crash_seams() {
	if (is_seam_set("REDIS_TEST_CRASH_STACK_OVERFLOW")) recurse_forever(0);
	// A synchronous SIGSEGV, as a real crash is, unlike a kill() from outside,
	// which ThreadSanitizer may hold back.
	if (is_seam_set("REDIS_TEST_CRASH_FAULT"))
		// the seam's fault, at an address no object has
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
		*reinterpret_cast<volatile int *>(seam_fault_address) = 0;
	if (is_seam_set("REDIS_TEST_CRASH_VERIFY"))
		REDIS_VERIFY(seam_fault_address == 0, "the crash test seam");
	if (is_seam_set("REDIS_TEST_CRASH_TRAP")) __builtin_trap();
}

/// The crash log's permissions: rw-r--r--, like the server's other logs.
constexpr mode_t LOG_FILE_MODE = 0644;

/// Open the crash log, appending, unless \p log_file is empty.
void open_crash_log(const std::filesystem::path &log_file) {
	if (!log_file.empty())
		// POSIX open()
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
		log_fd = os::Fd::adopt(::open(log_file.c_str(),
									  O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC,
									  LOG_FILE_MODE));
	// A BGSAVE child closes what it inherited; it must keep this one, or its
	// crash report would go nowhere, or into whatever file reused the number
	// (the snapshot it is writing).
	os::keep_open_in_children(log_fd);
}

/// Open what read_frame_record() reads the stack through.
void open_memory_reader() {
#if REDIS_LINUX
	// Before the sandbox, which would refuse it later (ADR-0014).
	// POSIX open()
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
	memory_fd = os::Fd::adopt(::open("/proc/self/mem", O_RDONLY | O_CLOEXEC));
	memory_fd_owner = ::getpid();
#endif
}

/// Give the installing thread the alternate stack a stack overflow is
/// reported from.
void install_alt_stack() noexcept {
	// <signal.h>, see report_refused_call
	// NOLINTNEXTLINE(misc-include-cleaner)
	stack_t stack{};
	stack.ss_sp   = alt_stack.data();
	stack.ss_size = alt_stack.size();
	::sigaltstack(&stack, nullptr);
}

/// on_fatal_signal() for every fatal signal, and on_report_timeout() for the
/// alarm that bounds the report.
void install_signal_handlers() noexcept {
	struct sigaction action{};
	action.sa_sigaction = on_fatal_signal;
	// SA_* are unsigned; sa_flags is an int and SA_RESETHAND sets its top bit.
	action.sa_flags =
		static_cast<int>(SA_SIGINFO | SA_RESETHAND | SA_NODEFER | SA_ONSTACK);
	sigemptyset(&action.sa_mask);
	for (const int sig : FATAL_SIGNALS) ::sigaction(sig, &action, nullptr);

	struct sigaction timeout{};
	timeout.sa_handler = on_report_timeout;
	timeout.sa_flags   = static_cast<int>(SA_RESETHAND | SA_ONSTACK);
	sigemptyset(&timeout.sa_mask);
	::sigaction(SIGALRM, &timeout, nullptr);
}

} // namespace

void install_crash_handler(const std::filesystem::path &log_file) {
	is_stalling_report = is_seam_set("REDIS_TEST_CRASH_REPORT_HANG");
	open_crash_log(log_file);
	open_memory_reader();
	collect_binaries();
	warm_up_report();
	install_alt_stack();
	install_signal_handlers();
	std::set_terminate(on_terminate);

	record_stack_bounds();
	run_crash_seams();
}

} // namespace redis::diagnostics
