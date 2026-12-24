#pragma once

#include "core/config.hpp"
#include "core/error/verify.hpp"

#include <atomic>
#include <thread>

namespace redis {

#if !REDIS_DEBUG

/// Compiles to nothing: see the debug version.
class ThreadOwner {
public:
	/// Records the calling thread as the owner. Does nothing in this build.
	void claim() noexcept {}

	/// Gives up ownership. Does nothing in this build.
	void release() noexcept {}

	/// Checks the caller is the owner. Does nothing in this build.
	void check() const noexcept {}
};

#else

/**
 * \brief Debug-only check that one thread owns some unsynchronized state.
 *
 * The first thread to claim() becomes the owner. From then on check() asserts
 * that it runs on that thread, and so does a later claim(). Nothing is checked
 * before the first claim, so setup code and tests that never claim are
 * unaffected. Copying or moving the guarded state does not carry ownership.
 */
class ThreadOwner {
public:
	ThreadOwner() = default;

	ThreadOwner(const ThreadOwner & /*other*/) noexcept {}

	ThreadOwner(ThreadOwner && /*other*/) noexcept {}

	// Keeps this object's owner and reads nothing from the source, so
	// self-assignment is as harmless as any other.
	// NOLINTNEXTLINE(cert-oop54-cpp)
	ThreadOwner &operator=(const ThreadOwner & /*other*/) noexcept {
		return *this;
	}

	ThreadOwner &operator=(ThreadOwner && /*other*/) noexcept { return *this; }

	~ThreadOwner() = default;

	void claim() noexcept {
		auto expected = std::thread::id{};
		if (!owner_.compare_exchange_strong(expected,
											std::this_thread::get_id()))
			REDIS_VERIFY(expected == std::this_thread::get_id(),
						 "state claimed by one thread is used from another");
	}

	/// Forget the owner, so the next claim() may come from another thread.
	/// For state set up on one thread (loading at startup) and then handed to
	/// the thread that will run on it.
	void release() noexcept { owner_.store(std::thread::id{}); }

	void check() const noexcept {
		const auto owner = owner_.load();
		REDIS_VERIFY(owner == std::thread::id{} ||
						 owner == std::this_thread::get_id(),
					 "state owned by one thread is used from another");
	}

private:
	std::atomic<std::thread::id> owner_;
};

#endif

} // namespace redis
