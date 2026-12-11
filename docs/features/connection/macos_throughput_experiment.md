# Experiment: where a non-pipelined request goes on macOS, and what can be taken out (TC-349; TC-350 dropped)

The macOS numbers are the ones the project shows (see [BEN-001 section 2.4](../../evaluation/benchmark_report.md)), so the
kqueue path is a target in its own right. Nothing in the server changes until stage 1 has been read.

## Question

On the Linux (epoll) path, `Session::receive` does one `async_read_some` and no speculative `recv` (see the comment in
`session.cpp` and [io_uring_experiment.md](io_uring_experiment.md)). kqueue does not read
`reactor.reset_edge_on_partial_read`, so the macOS branch does `async_wait(wait_read)` and then a plain `read_some`, which
re-arms the descriptor with a `kevent` call on every request. Where the main thread's time goes, `clients` scenario
(50 clients, no pipelining, `SET`):

| Share of the main thread | Where |
|-------------------------:|-------|
| 33.7 % | `recvfrom` |
| 32.9 % | `sendto` |
| 12.7 % | `kevent` in `kqueue_reactor::run`: the event loop's poll |
| 5.9 % | `kevent` from `start_op`: the per-request re-arm |
| 4.6 % | `Conversation::execute_ingested_requests`: parsing, commands, replies |
| 1.3 % | `fmt::vformat_to`, of which about 0.5 % is parsing the `{:e}` spec |
| 0.8 % | `mach_absolute_time` |

The server is single-threaded on that path and saturated, so the 5 to 7 % gap to Redis on `clients` is per-request cost on
one thread. The syscall pair (67 %) is the floor Redis pays too, and the poll is the same for any kqueue server. The one
cost this server pays that Redis does not is the re-arm.

## Stage 1: profile on a build that is not sanitized (done, 7 Dec 2026)

**Method.** `scripts/profile/profile_server.sh aarch64-apple-darwin-llvm-profile clients`, with `DURATION=20`, on a tree built
without ASan (the plain tree's RelWithDebInfo; check that no `libclang_rt.asan` appears in the report). Run three times.

**What is read**

| Figure | Says |
|--------|------|
| Main-thread share in `kevent` | What the `async_wait` branch costs per request |
| Main-thread share in `fmt::` | What reply formatting costs |
| Share in `recvfrom` + `sendto` | The floor: should be about half or more |
| Idle threads (`cvwait`) | Expected: the logger and timer threads, 100 % idle. Anything else is a hop to look at |

**Result.** One run of 16 s (16,419 samples on the main thread) on the plain tree's RelWithDebInfo, with no ASan symbols in
the report: the table above. An earlier run on the ASan development tree gave the same shape (re-arm 4.7 %, `fmt` 2.6 %
inclusive), so the sanitizer did not change the conclusion, but only the clean run is quoted. One run is one sample: the
re-arm share has not yet been repeated.

**Threats to validity.** `sample` at 1 ms gives about 16,000 samples per thread: fine for shares of a few percent. A
fanless MacBook Air throttles under sustained load (protocol: BEN-001 section 2.4). The idle `cvwait` samples are the
logger and timer threads, 100 % idle; there is no thread hop on the request path.

**Decision.** Thresholds were set before the numbers were seen: stage 2 if the `kevent` re-arm share is 3 % or more, stage 3
if the avoidable `fmt` share is 2 % or more. Measured: re-arm 5.9 %, so **stage 2 goes ahead**; `fmt` spec parsing about
0.5 %, so **stage 3 is dropped**.

## Stage 2: kqueue read path (TC-349): B rejected, A stays

Two binaries of one revision, differing only in `Session::receive` on kqueue:

* **A (kept):** `async_wait(wait_read)` then `read_available()`.
* **B:** `async_read_some`, which tries a `recv` first.

B was built with a temporary CMake switch, `REDIS_SPECULATIVE_READ`. Where Asio uses epoll the switch changed nothing, because
that path already reads in place. The rule set before the run: **accept B** (on macOS only) if its median `clients`
throughput is at least 3 % higher than A's and its median `latency` figure is not worse; keep A otherwise, and record the
measured cost of the speculative `recv` in place of the Linux figure the comment quotes.

### Result (9 Dec 2026)

`bench_server.sh`, `clients` and `latency` scenarios, A and B and Redis 7.2.8 (`malloc=libc`) alternating, `RUNS=7`,
`REQUESTS=200000`, one client thread, `ulimit -n 65536`, BEN-001 section 2.4 protocol: round 1 discarded, median of rounds 2 to
7, with the range. MacBook Air M1, macOS 14.2, Homebrew LLVM 21, revision `6a2f795` (the revision of PR #56, which has the
switch). Figures are requests per second.

| Scenario | A | B | B against A | Redis |
|----------|--:|--:|------------:|------:|
| `clients` (50 clients, `SET`) | 94,518 (93,458 to 95,694) | 67,070 (66,423 to 67,522) | **-29.0 %** | 100,252 (98,522 to 101,678) |
| `latency` (1 client) | 32,568 (32,446 to 32,798) | 30,802 (30,488 to 30,883) | **-5.4 %** | 34,323 (34,270 to 34,459) |

B is below A in every round of both scenarios, and the ranges do not overlap. A is 94 % (`clients`) and 95 % (`latency`) of
Redis; B is 67 % and 90 %. In `clients` the p50 latency is 0.271 ms for A and about 0.40 ms for B.

**The measured cost of the speculative `recv`:** about 1.8 microseconds per request at one client (30.7 against 32.5 microseconds
per round trip, 5.4 %), and 29 % of the throughput with 50 clients, where the extra failed syscall competes with the work of
the other connections. The comment in `session.cpp` now quotes this.

**Decision: A stays.** B fails both parts of the rule. The switch, the CI workflow that built both, the `CONNECTION_ONLY` knob of
`bench_server.sh` and the startup log line that named the build were removed after the result; they are in the history of PR #56
(`6a2f795`) if the experiment has to be run again.

## Stage 3: reply fast path (TC-350): dropped

`CommandHandler::execute` formats every reply with `fmt::format_to(out, "{:e}", response)`. Replacing it for the common
reply kinds with a direct append would save only the spec parsing, about 0.5 % of the main thread, under the 2 %
threshold. Not done. TC-350 stays in the test plan as dropped, so the decision is on record; revisit only if a later
profile shows the share above the threshold.

## Out of scope

* The per-command clock reads in `CommandHandler::dispatch` (`TickTimer`, `set_current_command`): `mach_absolute_time`
  measured 0.8 % of the main thread, under the 2 % bar, and the watchdog and the statistics need them. Not done.
* io_uring and the Linux path: [io_uring_experiment.md](io_uring_experiment.md).
