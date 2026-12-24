# Observability: Test Scenarios

Test scenarios for inspecting the server (`INFO`, `CONFIG GET`), changing the log level and watching the logs, derived
from the flows of the use cases [UC-014](use_cases/uc_014_inspect_server.md),
[UC-015](use_cases/uc_015_change_log_level.md) and [UC-018](use_cases/uc_018_watch_logs.md) of the
[Observability feature](README.md) (FR-007, FR-015, FR-016). They extend the
[Master Test Plan](../../test/test_plan_and_report.md), whose section 12 lists FR-007 and FR-015 as covered and FR-016
as partly covered (anomaly A-3).

Scenario IDs are `TC-nnn`, one sequence for the whole project ([ID ranges](../README.md#id-ranges)). Replies are quoted as the server writes them (RESP2 notation). The use cases have no
acceptance criteria, so scenarios come from their flows and alternate flows (A1, A2, ...).

## How to read the coverage columns

Two columns, one question each:

| Column | Meaning |
|--------|---------|
| *Level* | The levels the scenario is designed for. A plan, not a record of what runs |
| *Tested at* | The levels where a test exists today, found from the *Existing test* column: `Unit`, `Integration`, `Stress`, `Differential`, or `none` |
| *Status* | `Covered` when every level in *Level* is in *Tested at*; `Partial` when some are; `Gap` when none are |

So a row with Level `Unit, Integration`, Tested at `Unit` and Status `Partial` has its unit test and lacks its
integration test. `Differential` counts as tested only where the differential script sends the scenario and the run is
gating.

## Levels and technique

| Level       | Use for                                                                                         |
|-------------|-------------------------------------------------------------------------------------------------|
| Unit        | `INFO` and `CONFIG` through the command handler; the stall detector with times the test chooses |
| Integration | A running server: log file content, a crash of a child process, tools such as redis-benchmark   |

Timing rules: assert counters by relation (rises by, at least) rather than exact values where time or memory is
involved; the watchdog unit tests judge the detector at chosen instants, so they need no real waiting.

## 1. Inspect the server with INFO (UC-014 main flow, A1)

| ID | Behaviour | Given / When | Expected | Level | Existing test | Tested at | Status |
|-----------|-----------|--------------|----------|-------|---------------|----------|----------|
| TC-193 | `INFO` returns the default sections as one bulk string | A server that has run some commands; `INFO` | A `# Name` line per section (`Server`, `Clients`, `Stats`, `Persistence`, `Keyspace`, and `Memory`), then `field:value` lines | Unit | `info`: "INFO reports the server's state" (five titles; `# Memory` only in its own scenario, not in the default reply) | Unit | Covered |
| TC-194 | Chosen sections only | `INFO keyspace`; `INFO clients stats` | Only those sections, in the order asked | Unit | `info`: "INFO reports the server's state" (one section) | Unit | Covered |
| TC-195 | Section selectors | `INFO CLIENTS`; `INFO all`; `INFO everything`; `INFO default` | Names are case-insensitive; `all` and `everything` add `commandstats`; `default` gives the default sections | Unit, Differential | None found | none | Gap |
| TC-196 | Unknown section | `INFO nope` | `$0\r\n\r\n` (empty bulk string), as in Redis | Unit | `info`: "INFO reports the server's state" | Unit | Covered |
| TC-197 | `server` and `clients` fields | `INFO server clients` | `uptime_in_seconds`; `connected_clients`, `maxclients` | Unit | `info`: "INFO reports connections when there is a network" (clients; no check of `uptime_in_seconds`) | Unit | Covered |
| TC-198 | Commands are counted, unknown ones are not | `SET`, `SET`, `EXPIRE`, an unknown command, then `INFO` | `total_commands_processed:3` (`INFO` itself counts after it replies) | Unit | `info`: "INFO reports the server's state" | Unit | Covered |
| TC-199 | Lookups are counted | One existing and one missing key read | `keyspace_hits` and `keyspace_misses` each rise by 1 | Unit | `info`: "INFO counts lookups and times each command" | Unit | Covered |
| TC-200 | `commandstats` times each command | `GET` x2, `SET` x1; `INFO commandstats` | `cmdstat_get:calls=2,usec=...`; `cmdstat_set:calls=1,usec=...`; `usec_per_call` present | Unit | `info`: "INFO counts lookups and times each command" (`calls` and `usec`; `usec_per_call` not checked) | Unit | Covered |
| TC-201 | Memory follows the keyspace | Store a large value, then delete it | `used_memory` rises by at least the value and falls back; `used_memory_human` present | Unit | `info`: "INFO reports the memory the keyspace holds" | Unit | Covered |
| TC-202 | Connection counters | Guard admits one client and refuses another | `connected_clients:1`, `maxclients:1`, `rejected_connections:1`, `total_connections_received:2` | Unit | `info`: "INFO reports connections when there is a network" | Unit | Covered |
| TC-203 | `persistence` fields | Default server; server with `--appendonly` | `rdb_bgsave_in_progress`, `rdb_last_save_time`, `aof_enabled`; with the file, also `aof_rewrite_in_progress`, `aof_fsync_policy` | Unit | None found | none | Gap |
| TC-204 | `keyspace` line | Two keys, one with an expiry; and an empty keyspace | `db0:keys=2,expires=1`; no `db0` line when empty | Unit | `expiry`: "INFO reports the keys with a deadline and the keys that expired" (non-empty case only) | Unit | Covered |
| TC-205 | Expiry and rate counters | Keys expire; ops run for a second | `expired_keys` counts them; `instantaneous_ops_per_sec` is reported | Unit, Integration | `expiry`: "INFO reports the keys with a deadline and the keys that expired"; see [key expiry](../key_expiry/test_plan.md) TC-121 | Unit | Partial |

## 2. Read settings with CONFIG GET (UC-014 A2, A3)

| ID | Behaviour | Given / When | Expected | Level | Existing test | Tested at | Status |
|-----------|-----------|--------------|----------|-------|---------------|----------|----------|
| TC-206 | `CONFIG GET` by name | `CONFIG GET loglevel`; `CONFIG GET dbfilename` | Array of name and value | Unit | `config`: "Changing the log level at runtime"; `snapshot` ("CONFIG GET asks for the snapshot file name") | Unit | Covered |
| TC-207 | Glob patterns, the six settings, no match | `CONFIG GET *`; `append*`; `nomatch`; `save`; `appendonly`; `dir` | Pairs for `appendonly`, `appendfsync`, `dbfilename`, `dir`, `loglevel`, `save` (always empty); no match gives an empty array; redis-benchmark's start-up probes (`save`, `appendonly`) succeed | Unit, Integration | None found for patterns, `save`, `appendonly`, `appendfsync`, `dir` | none | Gap |
| TC-208 | `CONFIG GET` works while `CONFIG SET` is disabled | Server without `--enable-config-set`; `CONFIG GET loglevel` | The setting is returned | Unit | `config`: "CONFIG SET is off unless the operator enables it" | Unit | Covered |
| TC-209 | Unsupported `CONFIG` form | `CONFIG`; `CONFIG RESETSTAT`; `CONFIG GET` (no pattern) | `-ERR CONFIG supports only 'CONFIG GET <pattern>' and 'CONFIG SET loglevel <level>'` | Unit | None found | none | Gap |

## 3. Change the log level (UC-015)

| ID | Behaviour | Given / When | Expected | Level | Existing test | Tested at | Status |
|-----------|-----------|--------------|----------|-------|---------------|----------|----------|
| TC-210 | A level applies everywhere | Server at `info`, started with the option on; `CONFIG SET loglevel debug` | `+OK`; the default logger and every channel are at `debug`; `CONFIG GET loglevel` reports it | Unit | `config`: "Changing the log level at runtime" | Unit | Covered |
| TC-211 | Every level is accepted | `trace`, `debug`, `info`, `warning`, `error`, `critical`, `off` | `+OK` each; `CONFIG GET loglevel` reports each | Unit | `config`: "Changing the log level at runtime" (`debug` only) | Unit | Covered |
| TC-212 | The change is logged at warning | `CONFIG SET loglevel error`, then read the log | `Log level changed to error by CONFIG SET` is in the log even at a high level | Integration | None found | none | Gap |
| TC-213 | Refused when not enabled (A1) | `config_set_enabled` false; `CONFIG SET loglevel trace` | `-ERR CONFIG SET is disabled; ...`; level unchanged | Unit | `config`: "CONFIG SET is off unless the operator enables it" | Unit | Covered |
| TC-214 | Off by default at start-up | Server started without `--enable-config-set` | `CONFIG SET loglevel` is refused | Integration | None found (the unit test sets the flag by hand; option parsing is anomaly A-2) | none | Gap |
| TC-215 | Another parameter (A2) | `CONFIG SET port 1` | `-ERR Unsupported CONFIG parameter: port` | Unit | `config`: "Changing the log level at runtime" | Unit | Covered |
| TC-216 | Unknown level (A3) | `CONFIG SET loglevel loud` | `-ERR Invalid argument 'loud' for CONFIG SET 'loglevel'`; level unchanged | Unit | `config`: "Changing the log level at runtime" | Unit | Covered |

## 4. Watch the logs (UC-018)

| ID | Behaviour | Given / When | Expected | Level | Existing test | Tested at | Status |
|-----------|-----------|--------------|----------|-------|---------------|----------|----------|
| TC-217 | A line carries time, channel and level; goes to stderr and the file | `--log-file` set; messages on the `server` and `net` channels | Each line is tagged with its channel and level, and is on stderr and in the file | Integration | `lifecycle` writes to a file but checks only that lines arrive | Unit | Partial |
| TC-218 | Asynchronous logging loses nothing at shutdown | 200 warning lines queued; the logger shut down | Every line is in the file | Unit | `lifecycle`: "shutting down the async logger writes out everything queued" | Unit | Covered |
| TC-219 | Warnings are flushed at once | A warning, then a kill of the process | The warning is in the file | Integration | None found | none | Gap |
| TC-220 | A slow command is reported once | Threshold 50 ms; a command that started at t0 | Not reported at t0+10 ms; reported at t0+60 ms with name, argument count and run time; not again while it runs; a later long command is reported too; nothing if it ended first | Unit | `command_watchdog`: "A command running past the threshold is reported once"; `watchdog` (`stdexec_ext`): "A stall detector reports work past its threshold" | Unit | Covered |
| TC-221 | A stalled command is reported while it still runs (A1) | A watchdog task and a command started long ago | One report naming the command, before the command ends | Unit | `command_watchdog`: "The watchdog reports a stalled command while it runs"; `watchdog`: "monitor() reports work stuck past its threshold", "A heartbeat slot says what work is running, consistently" | Unit | Covered |
| TC-222 | Warning wording | A report is logged | `Command '<name>' (<n> args) has been running for <ms> ms; no other command runs until it ends` | Unit | None found (tests check the stall's fields, not the logged text) | none | Gap |
| TC-223 | `--watchdog-ms 0` turns it off (A1) | Threshold 0 | The watchdog is disabled and its task completes at once | Unit | `command_watchdog`: "The watchdog reports a stalled command while it runs" (no threshold case) | Unit | Covered |
| TC-224 | Crash report (A2, POSIX) | A child process aborts or faults while a command runs | Between `=== REDIS BUG REPORT START` and `END`: signal, fault address, pid, running command, backtrace; core dump left | Integration | `crash_report`: "TC-224: A fault ends with the report and the original signal" (signal, report markers; not yet the pid, running command or backtrace); the fault is the test seam `REDIS_TEST_CRASH_FAULT`, a real `SIGSEGV` at install (see Faults below) | Integration (Linux CI, `scripts/test/test_server.sh`) | Written; flaky under ThreadSanitizer while the fault was `kill()` (CI run 45769079584), rerun pending |
| TC-225 | Uncaught exception and missing backtrace support (A2) | An uncaught exception; a C library with no backtrace | The message is reported before the report; the report points to the core dump | Integration | None found | none | Gap |
| TC-226 | Errors worth acting on are logged (A3) | A dropped connection, a protocol error; a failed save, rewrite or append | Client errors on the `net` channel at error level; persistence failures at error or critical | Integration | None found (the error texts are tested in `net_error` and `persist_error`, not the logging) | none | Gap |
| TC-301 | A hung crash report ends in an abort (A2, POSIX, DX-100) | A child faults; the report is made to hang (a lock held, or a `SIGSEGV` handler stubbed to block) | Within about 3 s the child dies of `SIGABRT` with a core dump; the parent sees the signal, not a timeout; a normal crash still ends with the original signal and the full report | Integration | `crash_report`: "TC-301: A hung crash report ends in an abort"; the stall is the test seam `REDIS_TEST_CRASH_REPORT_HANG`, and the fault is `REDIS_TEST_CRASH_FAULT` (see Faults below) | Integration (Linux CI, `scripts/test/test_server.sh`) | Written; flaky under ThreadSanitizer while the fault was `kill()` (CI run 45769079584), rerun pending |
| TC-302 | A stack overflow is named in the report (A2, POSIX, DX-84) | The server recurses without end once the handler is installed (test seam, see Plan) | The report has `Stack overflow` after the signal line; the process still ends of `SIGSEGV` | Integration | `crash_report`: "TC-302: A stack overflow is named in the report"; the overflow is the test seam `REDIS_TEST_CRASH_STACK_OVERFLOW`, which recurses at install | Integration (Linux CI, `scripts/test/test_server.sh`; macOS CI) | Covered (CI run 45769079584, every preset) |
| TC-303 | The walker lists frames innermost first (DX-85) | A fake stack in an array: three frame records chained, the last with previous pointer 0 | The action sees the three return addresses in order, then the walk ends | Unit | `unwind`: "The walker lists frames innermost first" (planned) | none | Gap |
| TC-304 | The walker stops on bad data (DX-85) | Fake stacks with: a frame pointer outside the bounds, a null return address, a previous pointer that is not higher, a misaligned pointer | Each walk ends at the bad frame without reading outside the array and without an error | Unit | `unwind`: "The walker stops on bad data" (planned) | none | Gap |
| TC-305 | The walker is bounded (DX-85) | A fake stack whose chain is 200 frames long; a loop (a frame pointing to itself) | At most 64 frames are reported; the loop ends at once | Unit | `unwind`: "The walker is bounded" (planned) | none | Gap |
| TC-306 | An overflow on a worker thread (DX-84, open question) | A non-main thread overflows its stack | Today: the process dies with no report. Target: the same report as TC-302. Stays a known gap until each thread has an alternate stack | Integration | None found | none | Gap |
| TC-338 | A failed `REDIS_VERIFY` is the report's reason (A2, POSIX, DX-96) | The server fails a `REDIS_VERIFY` once the handler is installed (test seam `REDIS_TEST_CRASH_VERIFY`) | Between the report markers: `Assertion failed:` with the condition, the file and line, and the message, before the stack trace; the process still ends of `SIGABRT`. The note is formatted without allocating (unit: `failure_note` fills and truncates a fixed buffer) | Unit, Integration | `failure_note`: "A failure note is built without allocating" (planned); `crash_report`: "TC-338" (planned) | none | Gap |
| TC-339 | A trap is reported (A2, POSIX, DX-97) | `__builtin_trap()` once the handler is installed (test seam `REDIS_TEST_CRASH_TRAP`): `SIGILL` on x86-64, `SIGTRAP` on arm64 (libc++ hardening and UBSan in trap mode end this way) | The full report, naming the signal; the process ends of that signal | Integration | `crash_report`: "TC-339" (planned) | none | Gap |
| TC-340 | Frames name their binary and offset (A2, POSIX, DX-98) | A fault once the handler is installed (`REDIS_TEST_CRASH_FAULT`) | Each line of the stack trace is `#<n> 0x<address> <binary>+0x<offset>`, the first frame the faulting instruction; `scripts/profile/symbolize.sh` turns a line into a function and a source line with `llvm-symbolizer` or `addr2line` | Integration | `crash_report`: "TC-224" checks the `<binary>+0x` form (planned) | none | Gap |
| TC-341 | A crash on a second thread does not cut the first report short (A2, POSIX, DX-97) | Two threads fault at once | One complete report, from the first; the second thread waits, so the process ends of the first signal after `REPORT END` (or of the DX-81 alarm) | Integration | None found (two simultaneous faults cannot be made to happen on demand) | none | Gap |
| TC-342 | The stack-overflow check uses the system page size (A2, POSIX, DX-99) | Infinite recursion on a thread with the handler installed, on a platform whose page is not 4 KB (macOS arm64 through CI) | The report says `Stack overflow`, as it does with 4 KB pages | Integration | `crash_report`: the stack-overflow case (TC-224 family) runs on the macOS job (planned) | none | Gap |

**Plan for TC-302 to TC-306.** TC-303 to TC-305 test a pure function, so they are unit tests and run on Windows too: the walker takes `read_memory` and `on_frame` as parameters and the test passes an array. TC-302 and TC-306 need a real overflow, so they run under `scripts/test/test_server.sh` on Linux CI, with a test seam like `REDIS_TEST_CRASH_REPORT_HANG`: an environment variable read at install that makes a chosen command recurse. TC-302 and TC-306 are written first, to confirm the current report says only `SIGSEGV`; then the code changes.

**TC-302 under ThreadSanitizer (open, 9 Dec 2026).** On the clang `-tsan` presets (Linux and macOS) the test fails: the log is
empty, and on macOS the server does not end within 15 s. The other crash seams (TC-224, TC-301, TC-338, TC-339) pass there. The
last green `main` run (4 Dec) had the sanitizer trees hardened; commit `c4540e6` set `REDIS_HARDENING=OFF` on them, and the failure
starts there. Run 48232794106 (`test/hardening-on-sanitizer-trees`, presets reverted) passed, so hardening is the cause;
`-fstack-clash-protection` alone is not (run 48230456858). Which flag is it: one branch per candidate, each adding only that flag
to the `ThreadSanitizer` configuration over the unhardened presets, running only the two clang `-tsan` jobs
(`test/tsan-bisect-<flag>`):

| Branch suffix | Flag added to the TSan configuration |
|---|---|
| `stack-protector` | `-fstack-protector-strong` |
| `auto-var-init` | `-ftrivial-auto-var-init=zero` |
| `unwind-tables` | `-fasynchronous-unwind-tables` |
| `cfi` | `-mbranch-protection=standard` (arm64) or `-fcf-protection=full` (x86-64) |
| `stdlib-asserts` | `_GLIBCXX_ASSERTIONS` (libstdc++) or `_LIBCPP_HARDENING_MODE_FAST` (libc++) |

**Pass/fail:** a branch whose two jobs pass names the flag. If none passes, the cause is a combination or a link flag (`-z now`,
`relro`, PIE; Linux only, so unlikely for a failure on both) and the next round tries those. The fix then adds that flag to the
TSan configuration only, so the Release trees stay unhardened.

**Result (9 Dec 2026).** Only `-ftrivial-auto-var-init=zero` passed both clang `-tsan` jobs, twice (runs 48241055529, attempts 1
and 2); the unhardened baseline failed both (run 48242854560). The test seam's frame (`recurse_forever`) wrote two bytes of a
1 KB buffer, so without the flag a frame need not touch every page. Fix: the seam writes the whole buffer, so every frame touches its pages. Verified on the unhardened presets with no
hardening flag (`test/tsan-recurse-touch`, run 48244229438, attempt 1): both clang `-tsan` jobs pass, Linux and macOS. The
flag is not added to any configuration; Release stays unhardened.

**Faults come from inside the process.** TC-224 and TC-301 first faulted the server with `kill(pid, SIGSEGV)`. That
signal is asynchronous, and ThreadSanitizer holds an asynchronous signal until the receiving thread reaches a call it
intercepts. In CI run 45769079584 each TSan job lost one of the two tests that way: the server neither reported nor
ended within 15 s. Both tests now use the test seam `REDIS_TEST_CRASH_FAULT`, read at install like the other seams:
the server writes to an unmapped address just after installing the handler. That gives a synchronous `SIGSEGV` with a
fault address, as a real crash does, which every sanitizer delivers at once. The tests no longer wait for the server
to listen.

Coverage per use case is in [traceability.md](traceability.md).

## 5. Allocate the keyspace with jemalloc (DX-80, #50)

The allocator tests ran in the Linux CI job `x86_64-linux-gnu-gcc-jemalloc-debug` (preset with
`REDIS_USE_JEMALLOC=ON`), except TC-274, which every build runs. The job was removed from `ci.yml` on 2026-11-25:
these tests still exist and build with the option on, but no workflow runs them (the Benchmark workflow still builds
the preset). They first ran on Windows against a stand-in
`jemalloc.h`, then in CI against real jemalloc (run 65, #50). TC-276 is a benchmark: it ran once (Benchmark workflow
run #27) and its numbers are in [jemalloc_benchmark.md](jemalloc_benchmark.md); repeat runs are still wanted.

| ID | Behaviour | Given / When | Expected | Level | Existing test | Tested at | Status |
|-----------|-----------|--------------|----------|-------|---------------|----------|----------|
| TC-277 | The allocator meets the Allocator requirements | `JemallocAllocator<T>` under `std::vector`, `std::basic_string` and a `Database` | Allocate and deallocate work; all instances and rebinds compare equal; a `Database` stores and reads back keys of every type | Unit | `jemalloc_allocator`: "JemallocAllocator is a standard allocator" (containers, alignment, overflow) | Unit (Linux CI) | Covered |
| TC-272 | `used_memory` follows the keyspace | As TC-201, with jemalloc | `used_memory` rises by at least the value stored and falls back after the delete | Unit | `info`: "INFO reports the memory the keyspace holds" runs with the chosen `DefaultAllocator` | Unit (Linux CI) | Covered |
| TC-273 | Counting does not drift | Allocate and free blocks of many sizes (1 byte to 1 MiB), in mixed order | The counter returns exactly to its start; usable size is counted on both sides | Unit | `jemalloc_allocator`: "The count returns to where it started" | Unit (Linux CI) | Covered |
| TC-274 | The fallback is the default | Option off, or a platform without jemalloc | `DefaultAllocator` is `CountingAllocator` (`static_assert`); every existing test passes unchanged | Unit | `default_allocator`: "The keyspace allocator is the one the build chose" | Unit | Covered |
| TC-275 | The whole suite passes with jemalloc | Linux CI, option on | Unit and integration tests pass; sanitizer presets build with the option off | CI | None: the CI job `x86_64-linux-gnu-gcc-jemalloc-debug` (unit and integration) was removed on 2026-11-25; it passed while it ran (run 65) | none | Gap |
| TC-276 | Measured gain | `redis-benchmark` (SET/GET throughput), and resident memory (`VmRSS`) beside `used_memory` through three phases, with and without the option, beside Debian's `redis-server`: (1) fill 200,000 random keys each of 16, 200 and 2000-byte values; (2) delete most of the large keys and half of the medium ones; (3) write 700-byte values over new keys, into the freed space | Both results recorded in this folder; the option's default is decided from them. The fragmentation ratio is `VmRSS` / `used_memory` after each phase; a lower ratio after phase 3 is the gain | Benchmark | `scripts/bench/bench_memory.sh`, run by the Benchmark workflow (job per preset); first results in [jemalloc_benchmark.md](jemalloc_benchmark.md) (run #27: refill RSS 432 MiB with jemalloc, 451 MiB without; the option stays off) | Linux CI (benchmark workflow) | Covered |

## 6. Trace a connection (DX-112 to DX-115)

For lifetime and concurrency bugs: the unit scenarios log at `trace` to a file, synchronously, and read the lines back.

| ID | Behaviour | Given / When | Expected | Level | Existing test | Tested at | Status |
|-----------|-----------|--------------|----------|-------|---------------|----------|----------|
| TC-376 | Every line names its thread | Logging initialised; a line logged | The line has `[t:<id>]` after the level; the JSON form has a `"thread"` field | Unit | `lifecycle`: "Every line names the thread that wrote it" | Unit | Covered |
| TC-377 | Sessions are labelled | Two connections served one after the other | Their lines carry `s<N>` and `s<N+1>` with the address; the second never reuses the first's number | Unit | `session`: "Sessions are labelled with numbers never reused" | Unit | Covered |
| TC-378 | A session's life is traced in order | One client connects, sends `PING`, disconnects | In order: created, `run` starting, round 1, the batch running, round 2, `disconnected normally`, `over after 2 rounds, 1 commands`, destroyed; `run`, each round, the batch and the destruction name one address. Only the milestones of the session's life: the I/O inside a round is TC-382, the command lines TC-380 and TC-383 | Unit | `session`: "A session traces its life" | Unit | Covered |
| TC-379 | Stop and close are traced | A session waiting to read; the sessions stopped | `stopping every session, 1 live`, then the session's stop request (close posted), `stopped after 2 rounds, 1 commands`, destroyed, and `drained, 0 live`; the posted close says either `socket closed` or `nothing to close`, never both: the stop also cancels the pending read, so the session may unwind first | Unit | `session`: "Stopping a session is traced" | Unit | Covered |
| TC-380 | Each command is traced with its client and number | Client label `s1 127.0.0.1:5000`; `set k v`, then `get k` | `s1 127.0.0.1:5000 #1 SET 3`, then `#1 SET ok 5B <n>us`; `#2 GET 2` and its outcome | Unit | `handler`: "Each command is traced with its client and number" | Unit | Covered |
| TC-381 | Trace holds no client data | `SET secretkey secretvalue`; unknown command `secretname` | No line contains `secretkey`, `secretvalue` or `secretname`; the unknown command prints as `?` with outcome `rejected` | Unit | `handler`: "Trace holds no client data" | Unit | Covered |
| TC-382 | A round's I/O is traced in order | One client sends `PING` | In order: a read, its ingest, `batch ran, 7 reply bytes`, back on the strand, `replies sent, 7 bytes`; the write is traced either as sent at once or as `socket full`. Byte counts of the read are not pinned: loopback may split it | Unit | `session`: "A session traces each round's I/O" | Unit | Covered |
| TC-383 | A session's commands carry its label | One client sends `PING` | The command lines (DX-115) begin with the session's label (DX-113): `<label> #1 PING 1`, `<label> #1 PING ok` | Unit | `session`: "A session's commands carry its label" | Unit | Covered |

## Entry and exit criteria

* **Entry**: the server builds; the unit suite runs in the chosen preset; for POSIX crash scenarios, a platform with
  `fork` and signals (Linux or macOS through CI).
* **Exit**: every scenario is Unit or higher, or has a Gap recorded in the test plan's anomaly list (section 16);
  the timer-based watchdog tests pass under load (anomaly A-1).
