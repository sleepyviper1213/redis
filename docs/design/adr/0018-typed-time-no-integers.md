# ADR-0018: Time is a time point or a duration, never an integer

- **Status:** Accepted
- **Date:** 2026-12-24
- **Requirements:** NFR-006, NFR-010.1, NFR-010.5, NFR-003
- **Issue / PR:** none yet (DX-116); supersedes [ADR-0013](0013-timers-over-std-chrono-clocks.md)

## Context

ADR-0013 made the elapsed and the deadline timer twins over a `std::chrono` clock. That holds. What it kept around them
does not:

- **Two types for one instant.** `DateTime` and `DeadlineTimer` both hold Unix milliseconds. A `SET` with an expiry
  converted between them three times, and every expiry check once more.
- **Integers as time.** `at_s`, `at_ms`, `after_s`, `after_ms`, `add_msecs`, `msecs_to` and `nsecs_elapsed`, after Qt's
  older API, carry the unit in the name, where the compiler cannot check it.
- **Rounding was not decided.** `after()` rounded down to the clock's tick, so `after(900us)` on a millisecond clock had
  already expired. `restart()` cut each lap to whole milliseconds.
- **`TickDeadlineTimer` contradicted its clock.** On macOS `TickClock` stops while the machine sleeps, and its
  documentation says not to use it for deadlines.

`std::chrono`, Rust (`Instant`, `Duration`) and Swift (`Clock`, `Instant`, `Duration`) agree on the shape: a clock is a
type, an instant belongs to its clock, a span is a type of its own, and no unit appears in a function's name.

## Decision

A time is a `time_point` or a `duration` everywhere inside the server. An integer is time only where it is read from or
written to a client, the append-only file, a snapshot or a log line, and it is converted there.

- `BasicElapsedTimer<C>` counts up from an instant, `BasicDeadlineTimer<C>` down to one. Both take and return only the
  clock's `time_point` and `std::chrono` durations. Passing an integer does not compile, nor does a floating-point
  duration where a deadline is made (it could be NaN).
- `elapsed()`, `remaining()` and `has_expired()` also take `now`. Code that asks more than once, or about many
  deadlines, reads the clock once and gets answers that agree. A test can ask about any instant without waiting, with
  no test seam in the clock, so DX-93 stands.
- `DateTime` is removed. `WallClock` (`WallTime` in ADR-0013) is named for what it is, a clock; its time points are
  `sys_time<milliseconds>`. `WallClock::from_sys(sys_time)` takes an instant of the system clock and refuses another
  clock's, which counts from another epoch.
- A number from a client or a file has no type that records its epoch, so the code states it: `UnixTime{milliseconds{n}}`,
  an alias of `WallClock::time_point`. No function takes a bare duration as an instant: `at_unix(10s)` would compile where
  `after(10s)` was meant, and expire the key at once. The way out is `DeadlineTimer::since_unix_epoch()`.
- The keyspace stores `DeadlineTimer` itself: 8 bytes, ordered by the instant.
- `TickDeadlineTimer` is removed; the template still accepts any clock.

**Rounding.** A reading of a clock rounds down (`WallClock::now()`, `from_sys()`). A timeout rounds up (`after()`), so
it is never cut short by a change of unit. A deadline has expired when `now >= deadline`. With whole-millisecond
deadlines this makes `PXAT` exact, lets a `PX` key go less than 1 ms early (Redis's resolution), and makes `remaining()`
reach zero exactly when `has_expired()` turns true. There is no comparison with a tolerance: it would hide the direction
of an error, and it is not transitive, so it cannot order the expiry index.

**Saturation.** `after()` and `from_sys()` clamp to the clock's range. The commands reject an overflow instead
(TC-101, unchanged).

## Alternatives considered

- **Keep `DateTime` as the one wall-clock type and drop the deadline timer:** loses the symmetry of the twins and the
  deadline on any clock.
- **Keep both, with typed members only:** the conversions between two names for one instant stay.
- **`has_expired(timeout)` on the elapsed timer:** the same name would take a timeout on one twin and the current time
  on the other. `elapsed() >= timeout` says it, and says that reaching the timeout counts.

## Consequences

- A unit mistake or a deadline compared across clocks is a compile error. `STATIC_REQUIRE` tests check that
  (TC-386); a `static_assert` in a header states only what a caller relies on.
- `sys_time<milliseconds>` converts implicitly to a finer unit, which `DateTime` prevented, and near the ends of the
  range that conversion overflows. So the server reads the wall clock only through `WallClock::now()`, never compares
  with a raw `system_clock::now()`, and `from_sys()` is the only conversion that may see an extreme value.
- Replies and file formats do not change.
- Clocks, coarse clocks and `is_clock_v`: as ADR-0013 recorded.
