# Experiment: where a non-pipelined request goes on macOS, and what can be taken out (TC-349, TC-350)

The macOS numbers are the ones the project shows (see [BEN-001 section 2.4](../../evaluation/benchmark_report.md)), so the
kqueue path is a target in its own right. Nothing in the server changes until stage 1 has been read.

## Question

On the Linux (epoll) path, `Session::receive` does one `async_read_some` and no speculative `recv` (see the comment in
`session.cpp` and [io_uring_experiment.md](io_uring_experiment.md)). kqueue does not read
`reactor.reset_edge_on_partial_read`, so the macOS branch does `async_wait(wait_read)` and then a plain `read_some`. A
profile of the `clients` scenario (one sample, taken on an ASan build: see threats) put the server's main thread at:

| Share of the main thread | Where |
|-------------------------:|-------|
| 27 % | `recvfrom` |
| 26 % | `sendto` |
| 15 % | `Conversation::execute_ingested_requests` |
| 4.6 % | `kevent`, from `kqueue_reactor::start_op` under `Session::run` |
| about 2.5 % | `fmt::vformat_to` parsing the `{:e}` spec in `CommandHandler::execute` |

The server is single-threaded on that path and saturated, so the 5 to 7 % gap to Redis on `clients` is per-request cost on
one thread. The syscall pair is the floor Redis pays too. Two things are this server's own: the `kevent` re-arm and the
reply formatting.

## Stage 1: profile on a build that is not sanitized

**Method.** `scripts/profile_server.sh aarch64-apple-darwin-llvm-profile clients`, with `DURATION=20`, on a tree built
without ASan (the plain tree's RelWithDebInfo; check that no `libclang_rt.asan` appears in the report). Run three times.

**What is read**

| Figure | Says |
|--------|------|
| Main-thread share in `kevent` | What the `async_wait` branch costs per request |
| Main-thread share in `fmt::` | What reply formatting costs |
| Share in `recvfrom` + `sendto` | The floor: should be about half or more |
| Idle threads (`cvwait`) | Expected: the logger and timer threads, 100 % idle. Anything else is a hop to look at |

**Threats to validity.** The profile in hand was taken on the ASan development tree, which inflates every memory
operation and wraps `recv`/`send`. `sample` at 1 ms for 8 s gives about 8,000 samples per thread: fine for shares of a
few percent. A fanless MacBook Air throttles under sustained load (protocol: BEN-001 section 2.4).

**Decision.** Stage 2 is worth doing if, on the unsanitized tree, the `kevent` share is 3 % or more. Stage 3 if the `fmt`
share is 2 % or more. Both thresholds are set here, before the numbers are seen.

## Stage 2: kqueue read path (TC-349)

Build two binaries from one revision, differing only in `Session::receive` on kqueue:

* **A (today):** `async_wait(wait_read)` then `read_available()`.
* **B:** `async_read_some`, which tries a `recv` first.

Run the `clients` and `latency` scenarios of `bench_server.sh` alternating A and B for at least 7 rounds each, under the
protocol of BEN-001 section 2.4. **Accept B** (on macOS only, behind the platform guard that exists) if its median
`clients` throughput is at least 3 % higher than A's, and its median `latency` figure is not worse, in repeated runs. Keep
A otherwise, and record the measured cost of the speculative `recv` in place of the Linux figure the comment quotes.

## Stage 3: reply fast path (TC-350)

`CommandHandler::execute` formats every reply with `fmt::format_to(out, "{:e}", response)`. Replace it, for the reply
kinds that dominate (simple string, integer, bulk string, null), with a direct append to `out`, keeping the `{:e}`
formatter for everything else and as the reference. **Accept** if:

* the bytes written equal the formatter's for every reply kind (a unit test over a table of values, plus the
  differential test against Redis, `scripts/diff_server.sh`);
* the median `pipeline` and `clients` throughput is not lower, and `latency` is not worse;
* all existing unit and integration tests pass.

The formatter stays the single definition of the wire format: the fast path must be tested against it, not beside it.

## Out of scope

* The per-command clock reads in `CommandHandler::dispatch` (`TickTimer`, `set_current_command`): small, needed by the
  watchdog and the statistics; revisit only if stage 1 shows them above 2 %.
* io_uring and the Linux path: [io_uring_experiment.md](io_uring_experiment.md).
