#pragma once

#include "core/stdexec_ext/every.hpp"
#include "core/stdexec_ext/pipeable.hpp"

#include <exec/finally.hpp>
#include <exec/timed_scheduler.hpp>
#include <exec/when_any.hpp>
#include <stdexec/execution.hpp>

#include <atomic>
#include <concepts>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>

namespace redis::stdexec_ext {

namespace detail {
/// What the timer side of fail_after() completes with once the limit passes.
struct TimedOut {
	auto operator()() const noexcept {
		return stdexec::just_error(std::make_error_code(std::errc::timed_out));
	}
};

/// fail_after()'s on_expiry when there is nothing to force.
struct NothingToForce {
	void operator()() const noexcept {}
};

/**
 * What one fail_after() race shares between its branches: whether the limit
 * has passed, and the stop callback that forces the work once it has. Kept in
 * let_value's operation state, so its address is stable while both run.
 *
 * Moved only before the race starts, with the sender that holds it, when
 * there is nothing yet to carry over but on_expiry.
 */
template <class OnExpiry>
struct RaceState {
	/// The stop callback on the work's stop token. when_any requests that stop
	/// once a branch has won, so when the limit has passed the race is already
	/// decided for timed_out; a stop from outside the race forces nothing.
	struct Force {
		RaceState *state;

		void operator()() const noexcept {
			if (state->expired.load(std::memory_order_acquire))
				state->on_expiry();
		}
	};

	OnExpiry on_expiry;
	std::atomic<bool> expired{false};
	std::optional<stdexec::inplace_stop_callback<Force>> force;

	explicit RaceState(OnExpiry f) : on_expiry(std::move(f)) {}

	RaceState(RaceState &&other) noexcept(
		std::is_nothrow_move_constructible_v<OnExpiry>)
		: on_expiry(std::move(other.on_expiry)) {}

	RaceState(const RaceState &)            = delete;
	RaceState &operator=(const RaceState &) = delete;
	RaceState &operator=(RaceState &&)      = delete;
	~RaceState()                            = default;
};

/// Marks the limit as passed, just before the timer branch fails the race.
template <class State>
struct Expire {
	State *state;

	void operator()() const noexcept {
		state->expired.store(true, std::memory_order_release);
	}
};

/// Drops the stop callback once the work has ended, before when_any (and its
/// stop source) can go away.
template <class State>
struct Disarm {
	State *state;

	void operator()() const noexcept { state->force.reset(); }
};

/// Given the work's stop token, arms the callback that forces the work, then
/// runs the work, disarming once it ends however it ends.
template <class Work, class State>
struct ArmForce {
	Work work;
	State *state;

	/// Not const: the work is moved out, as it is started only once.
	stdexec::sender auto operator()(stdexec::inplace_stop_token token) {
		state->force.emplace(token, typename State::Force{state});
		return std::move(work) |
			   exec::finally(stdexec::just() |
							 stdexec::then(Disarm<State>{state}));
	}
};

/// What let_value runs as a race starts, given its state: the work, forced
/// through its stop token, against the timer.
template <class Work, class Scheduler, class Duration>
struct StartRace {
	Work work;
	Scheduler scheduler;
	Duration limit;

	/// Not const: the work is moved out, as it is started only once.
	template <class State>
	stdexec::sender auto operator()(State &state) {
		return exec::when_any(
			stdexec::read_env(stdexec::get_stop_token) |
				stdexec::let_value(ArmForce<Work, State>{
					.work = std::move(work), .state = &state}),
			exec::schedule_after(std::move(scheduler), std::move(limit)) |
				stdexec::then(Expire<State>{&state}) |
				stdexec::let_value(TimedOut{}));
	}
};
} // namespace detail

/**
 * \brief \p work, failed with `std::errc::timed_out` if \p limit passes
 * first: whichever finishes first cancels the other through the stop token,
 * and the race completes once both have unwound.
 *
 * time_limited() replaces a late answer with a value; this makes it a
 * failure, so that retry() sees a hang as it sees any other failed attempt
 * (a std::system_error holding `timed_out`, to its policy) and tries again.
 * The error is an error code, not an exception: nothing is thrown. \p work's
 * own values and errors pass through unchanged.
 *
 * For a retried operation, the limit goes inside the attempt, so that each
 * attempt gets its own: `retry([&] { return request() | fail_after(timer,
 * 2s); }, policy)`. Around the whole retry() it would bound every attempt
 * together, and a timeout would end the retry rather than be retried.
 *
 * No attempt outlives its race: when_any waits for \p work to unwind once it
 * is stopped. That needs \p work to end promptly when asked. Where a stop
 * request alone cannot promise that (a send that Windows does not complete
 * while the peer is not reading, say), \p on_expiry forces it, by closing
 * the socket for example. It runs once the limit has decided the race, from
 * the stop request that asks \p work to unwind (DX-88), so work it ends can
 * no longer answer in place of the timeout. A stop from outside the race does
 * not run it.
 *
 * The limit is timed from when the race starts (see time_limited()).
 *
 * \tparam Work The type of the raced sender.
 * \tparam Scheduler A TimedScheduler; \p on_expiry runs on its thread.
 * \tparam Duration The limit's type, one the scheduler takes.
 * \tparam OnExpiry What runs when the time runs out: no arguments, returning
 *         nothing. It runs in a stop callback, so it must not throw.
 * \return A sender; its type is deduced.
 */
template <stdexec::sender Work, class Scheduler, class Duration,
		  std::invocable OnExpiry = detail::NothingToForce>
	requires TimedScheduler<Scheduler, Duration> &&
			 std::same_as<std::invoke_result_t<OnExpiry>, void>
stdexec::sender auto fail_after(Work work, Scheduler scheduler, Duration limit,
								OnExpiry on_expiry = {}) {
	using State = detail::RaceState<OnExpiry>;

	return stdexec::just(State(std::move(on_expiry))) |
		   stdexec::let_value(detail::StartRace<Work, Scheduler, Duration>{
			   .work      = std::move(work),
			   .scheduler = std::move(scheduler),
			   .limit     = std::move(limit)});
}

/// `work | fail_after(scheduler, limit[, on_expiry])`: as above.
template <class Scheduler, class Duration,
		  std::invocable OnExpiry = detail::NothingToForce>
	requires TimedScheduler<Scheduler, Duration> &&
			 std::same_as<std::invoke_result_t<OnExpiry>, void>
auto fail_after(Scheduler scheduler, Duration limit, OnExpiry on_expiry = {}) {
	return Pipeable{
		[scheduler = std::move(scheduler),
		 limit,
		 on_expiry = std::move(on_expiry)]<class Work>(Work &&work) mutable {
			return fail_after(std::forward<Work>(work),
							  std::move(scheduler),
							  limit,
							  std::move(on_expiry));
		}};
}

} // namespace redis::stdexec_ext
