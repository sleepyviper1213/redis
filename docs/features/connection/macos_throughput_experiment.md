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

**Method.** `scripts/profile_server.sh aarch64-apple-darwin-llvm-profile clients`, with `DURATION=20`, on a tree built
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

## Stage 2: kqueue read path (TC-349)

Build two binaries from one revision, differing only in `Session::receive` on kqueue. The switch is the CMake option
`REDIS_SPECULATIVE_READ` (default `OFF`, so A), which defines `REDIS_SPECULATIVE_READ` for `redis_server_lib`; where Asio
uses epoll it changes nothing, because that path already reads in place:

* **A (today):** `async_wait(wait_read)` then `read_available()`.
* **B:** `async_read_some`, which tries a `recv` first.

Run the `clients` and `latency` scenarios of `bench_server.sh` alternating A and B for at least 7 rounds each, under the
protocol of BEN-001 section 2.4. **Accept B** (on macOS only, behind the platform guard that exists) if its median
`clients` throughput is at least 3 % higher than A's, and its median `latency` figure is not worse, in repeated runs. Keep
A otherwise, and record the measured cost of the speculative `recv` in place of the Linux figure the comment quotes.

**Which build is running.** The server logs `Session reads: <mode>` at startup (`in place (async_read_some)` for B,
`wait, then read_some` for A). Check it in every run's log: a build tree configured once with the option keeps it in the
CMake cache, so a later "A" run from that tree can silently be B. Record the line with the figures (protocol item 5).

**CI run (indicative only).** `.github/workflows/bench-macos.yml` (push to a `bench-macos/<name>` branch) builds A and B on
a `macos-15` runner and runs `scripts/bench_server.sh` with `CONNECTION_ONLY=1` (the `clients` and `latency` scenarios),
`RUNS=7`, A and B alternating in the same job. A shared VM is not the MacBook of protocol section 2.4: no pinning, the clock
and neighbours are not controlled. Use it to see whether B is clearly different and to catch a broken B build. The accept
decision above still needs the section 2.4 run on the MacBook.

## Stage 3: reply fast path (TC-350): dropped

`CommandHandler::execute` formats every reply with `fmt::format_to(out, "{:e}", response)`. Replacing it for the common
reply kinds with a direct append would save only the spec parsing, about 0.5 % of the main thread, under the 2 %
threshold. Not done. TC-350 stays in the test plan as dropped, so the decision is on record; revisit only if a later
profile shows the share above the threshold.

## Out of scope

* The per-command clock reads in `CommandHandler::dispatch` (`TickTimer`, `set_current_command`): `mach_absolute_time`
  measured 0.8 % of the main thread, under the 2 % bar, and the watchdog and the statistics need them. Not done.
* io_uring and the Linux path: [io_uring_experiment.md](io_uring_experiment.md).
