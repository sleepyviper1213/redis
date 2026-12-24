# Master Test Plan and Level Test Report

**Project:** Redis-compatible in-memory data store
**Document ID:** TEST-001
**Structure:** IEEE Std 829-2008 [1] (master test plan and level test report)

## Document control

| Date        | Revision | Author             | Change                                      |
|-------------|----------|--------------------|---------------------------------------------|
| 13 Nov 2026 | 1.0      | Khac Truong Nguyen | First version; replaces `TEST_CHECKLIST.md` |
| 17 Nov 2026 | 1.1      | Khac Truong Nguyen | Section 12 split by feature; A-9 and A-10 added; the checklist file removed |
| 26 Nov 2026 | 1.2      | Khac Truong Nguyen | Fuzz level added (parsers, #51): sections 5.2, 6, 9 |
| 27 Nov 2026 | 1.3      | Khac Truong Nguyen | Fuzz level extended to the glob matcher, number parsing and log replay: section 5.2 |
| 24 Dec 2026 | 1.4      | Khac Truong Nguyen | Rules for unit tests (DX-117): section 5.1, A-1 |

## Table of contents

Part A: Test plan

1. [Introduction](#1-introduction)
2. [Test items](#2-test-items)
3. [Features to be tested](#3-features-to-be-tested)
4. [Features not to be tested](#4-features-not-to-be-tested)
5. [Approach](#5-approach)
6. [Item pass/fail criteria](#6-item-passfail-criteria)
7. [Suspension and resumption criteria](#7-suspension-and-resumption-criteria)
8. [Test deliverables](#8-test-deliverables)
9. [Environmental needs](#9-environmental-needs)
10. [Responsibilities and schedule](#10-responsibilities-and-schedule)
11. [Risks and contingencies](#11-risks-and-contingencies)
12. [Requirements traceability](#12-requirements-traceability)
13. [Use case test coverage](#13-use-case-test-coverage)

Part B: Level test report

14. [Overview](#14-overview)
15. [Test results](#15-test-results)
16. [Anomalies](#16-anomalies)
17. [Assessment](#17-assessment)
18. [References](#18-references)

---

# Part A: Test plan

## 1. Introduction

### 1.1 Purpose

This plan defines how the server is verified against the requirements in the Software Requirements Specification
(SRS) [2], and the design in the Software Design Description (SDD) [3]. Part B reports the results of the test run of
13 Nov 2026.

### 1.2 Scope

All functional requirements marked *Implemented* in the SRS (FR-001 to FR-019) and the non-functional requirements
that can be measured (NFR-001, NFR-003, NFR-004). Performance is measured in the benchmark report [4].

### 1.3 Definitions

| Term         | Meaning                                                                                      |
|--------------|----------------------------------------------------------------------------------------------|
| Test level   | A group of tests with one purpose and one environment: unit, integration, stress, and so on  |
| BDD          | Behaviour-driven style: each test is a `SCENARIO` with `GIVEN`, `WHEN`, `THEN` steps         |
| TC-nnn       | Identifier of an integration test case; UT-nnnn identifies a unit test case                  |
| Differential | Comparing this server's replies with real Redis' for the same commands                       |
| `[fork]`     | Tag for tests that need `fork()`; skipped on Windows                                         |

## 2. Test items

| Item                                  | Version                          | Tested at levels                       |
|---------------------------------------|----------------------------------|----------------------------------------|
| `redis_server` executable and library | Git commit `1f9e70c` and later   | Unit, integration, stress, differential |
| Snapshot and append-only file formats | Snapshot format version 2        | Unit, integration                      |
| Scripts in `scripts/`                 | Same commit                      | Used to run the levels above           |

## 3. Features to be tested

Each feature is identified by its requirement in the SRS and its use case [5]. Section 12 gives the tests for each.

| Features                                                                                        | Requirements          |
|-------------------------------------------------------------------------------------------------|-----------------------|
| String, list, hash, set and keyspace commands                                                   | FR-001 to FR-005      |
| Key expiry, lazy and by the periodic sweep                                                      | FR-006                |
| `PING`, `ECHO`, `INFO`, `CONFIG GET`, `CONFIG SET loglevel`                                     | FR-007                |
| RESP2 parsing, inline commands, pipelining, requests split across reads                         | FR-008                |
| Concurrent clients, one command at a time on the keyspace                                       | FR-009                |
| Error replies                                                                                   | FR-010                |
| Snapshots and the append-only file, including recovery from corrupt and truncated files         | FR-011, FR-012, FR-018 |
| Client limits                                                                                   | FR-014                |
| Logging, watchdog                                                                               | FR-015, FR-016        |
| Graceful shutdown                                                                               | FR-017                |
| Compatibility with Redis' replies                                                               | NFR-004               |

## 4. Features not to be tested

| Feature                                                    | Reason                                                      |
|------------------------------------------------------------|-------------------------------------------------------------|
| `AUTH`, Pub/Sub, transactions, Lua, replication, eviction  | Not implemented (FR-020 to FR-025)                          |
| `BGSAVE` and `BGREWRITEAOF` on Windows                     | Windows has no `fork`; the server replies with an error     |
| The POSIX crash report                                     | No automated test yet (G-3)                                 |
| Third-party libraries (Boost, spdlog, fmt, abseil, stdexec)| Assumed correct; they have their own tests                  |

## 5. Approach

### 5.1 Principles

* Test where the behaviour lives: in-process when no socket is needed, against a live server when one is.
* Compare with real Redis for compatibility, and check every reply against a model under load, because
  `redis-benchmark` proves only that *a* reply arrived.
* Run in random order, to expose tests that depend on each other.
* Use several compilers and sanitizers in CI.

Rules for unit tests (DX-117), after Sanderson [6]:

* **One behaviour, one test.** A change of behaviour should fail the test that specifies it, not several. Do not assert
  what another test already covers.
* **File a test with its unit.** What the dispatcher does with a request is in `handler`, whatever command shows it.
* **No shared state.** Each test makes its own keyspace, and its own files through `TempFile` and `TempDir`.
* **Assert what a client or caller can see**, not how it is stored.
* **Wait for an event, never for a guessed time.** Where the clock must be read, allow for a slow machine in the one
  direction it can err.
* **Name the scenario and the result**, and share a helper from `test/support/` once a second suite needs it.

### 5.2 Test levels

| Level           | Location                  | Runs against                  | Command                                      |
|-----------------|---------------------------|-------------------------------|----------------------------------------------|
| Unit            | `test/unit/`              | The code in-process           | `ctest --preset <preset>`                    |
| Integration     | `test/integration/`       | A running server, via hiredis | `scripts/test/test_server.sh <workflow-preset>`   |
| Stress          | `test/stress/`            | A running server              | `scripts/test/stress_server.sh <workflow-preset>` |
| Differential    | `scripts/test/diff_test.py`    | This server and real Redis    | `scripts/test/diff_server.sh <workflow-preset>`   |
| Fuzz            | `test/fuzz/`              | Parsers and log replay in-process | `cmake --workflow --preset x86_64-linux-gnu-clang-fuzz`; CI job `fuzz` |
| Static analysis | clang-tidy, cppcheck      | The source                    | CI job `x86_64-linux-gnu-clang-analysis`                |
| Performance     | `scripts/bench/bench_server.sh` | This server and real Redis    | See [4]                                      |

**Unit tests** (`redis_unit_test`, 166 test cases) mirror `src/`: protocol (`common/resp`), keyspace
(`common/store`), commands, network, persistence, diagnostics and the foundation library (`core`).

**Integration tests** (`redis_integration_test`) cover `SAVE` (TC-001 to TC-006), `SET` (TC-007 to TC-014), `GET`
(TC-015 to TC-021), `DEL` (TC-022 to TC-027) and `PING` (TC-1002 and others).

**Stress test** (`redis_stress_test`) runs four phases and prints its seed so any failure replays exactly: (1) every
request split at every byte boundary, malformed framing, garbage; (2) many clients against local models, pipelined, with
large binary values and shared counters and sets checked for exact totals; (3) a final sweep that re-reads everything;
(4) several clients racing on one key, whose replies must match one order that respects each client's own order
(linearizability, itself tested by `redis_stress_check_test`).

**Differential test** sends one seeded, deterministic command stream (strings, lists, sets, hashes, keys) to both
servers and stops at the first reply that differs. It sends nothing that depends on time, so expiry is not covered.

**Fuzz tests** (`redis_fuzz_resp_parser`, `redis_fuzz_resp_request`) feed libFuzzer-generated input to
`resp::Parser::parse` and `resp::parse_request` under AddressSanitizer and UBSan, and check properties as well as
the absence of crashes: bounded allocation, prefix consistency of framing, and encoding idempotence (TC-300, TC-307,
TC-308 in the connection test plan). Without libFuzzer (Windows, GCC) the same harnesses link a replay driver, and
CTest replays the checked-in corpus in every preset. Each crashing input found is added to that corpus.

Three more harnesses take input that does not come from a socket: `redis_fuzz_glob` checks `is_glob_match` against
a reference matcher (TC-329, keyspace), `redis_fuzz_parse_number` checks `parse_integer` and `parse_double` against
Redis's canonical spelling and a print-and-parse round trip (TC-330, data types), and `redis_fuzz_aof_replay` replays
arbitrary bytes as an append-only log, running every command it frames (TC-331, persistence). Each harness has its own
corpus directory under `test/fuzz/corpus/`; the AOF harness also reads the RESP one.

### 5.3 Test design technique

Each test follows the use case's flows [5]: the main flow first, then each alternate flow (wrong arity, wrong type,
missing key, out of range, resource failure). Boundaries are tested at, below and above the limit.

## 6. Item pass/fail criteria

* A test case passes when every assertion in it holds. A level passes when all its test cases pass or are skipped
  for a stated reason.
* The stress and differential tests pass when they finish with no wrong reply.
* The fuzz level passes when the corpus replay passes and each harness runs its CI time budget with no crash,
  sanitizer report, failed property, timeout or out-of-memory.
* A release passes when the exit criteria in section 17.3 are met.

## 7. Suspension and resumption criteria

* **Suspend** testing of a level when its build fails, when the server cannot start, or when more than one test
  case in a row fails for an environmental reason (a port in use, a full disk).
* **Resume** after the cause is fixed and the failing level is rerun from the start.
* A test that fails under load but passes alone is recorded as an anomaly (section 16), not as a pass.

## 8. Test deliverables

| Deliverable                            | Location                                               |
|----------------------------------------|--------------------------------------------------------|
| This plan and report                   | `docs/test/test_plan_and_report.md`                    |
| Test code                              | `test/`                                                |
| Run scripts                            | `scripts/`                                             |
| CI definitions and logs                | `.github/workflows/ci.yml`; the Actions page           |
| Benchmark results                      | `bench.yml` artifacts; [4]                             |

## 9. Environmental needs

| Environment                  | Where             | Runs                                                        |
|------------------------------|-------------------|-------------------------------------------------------------|
| Linux, GCC 16.2, Debug       | GitHub Actions    | Unit, integration (`x86_64-linux-gnu-gcc-debug`)                       |
| Linux, GCC 16.2, Release     | GitHub Actions    | Optimised build with LTO (`x86_64-linux-gnu-gcc-release`)              |
| Linux, Clang 22, Debug       | GitHub Actions    | Unit, integration (`x86_64-linux-gnu-clang-debug`)                     |
| Linux, GCC, ThreadSanitizer  | GitHub Actions    | Unit, integration (`x86_64-linux-gnu-gcc-tsan`, privileged container)  |
| macOS, Homebrew LLVM         | GitHub Actions    | Unit, integration (`aarch64-apple-darwin-llvm-debug`)                |
| Linux, Clang 22, libFuzzer + ASan | GitHub Actions | Fuzz (`x86_64-linux-gnu-clang-fuzz`, job `fuzz`)       |
| Windows 11, Clang-cl         | Developer machine | Unit tests (Part B)                                         |

Tools: CMake with Ninja, vcpkg for the dependencies, Catch2 (test framework), hiredis (client), `redis-benchmark`
and `redis-server` (reference). `x86_64-linux-gnu-gcc-asan` is switched off in CI until GCC 16.2 accepts stdexec's `let_value`
under `-fsanitize=address,undefined`.

## 10. Responsibilities and schedule

| Role                                 | Person             | Responsibility                                  |
|--------------------------------------|--------------------|-------------------------------------------------|
| Developer and tester                 | Khac Truong Nguyen | Writes and runs the tests, triages anomalies    |

Tests run in CI on every push to `main`, on every pull request, and on demand on `test/` and `bench/` branches. The
full plan is executed before each release.

## 11. Risks and contingencies

| Risk                                                      | Effect                          | Contingency                                      |
|-----------------------------------------------------------|---------------------------------|--------------------------------------------------|
| Timing-based tests miss their deadline on a busy machine  | False failures                  | Wider margins; rerun alone to confirm (A-1)      |
| No Linux machine for the developer                        | Linux bugs found late           | All Linux work goes through GitHub Actions       |
| Shared CI runners are noisy                               | Unreliable benchmark numbers    | Compare the two servers within one job only      |
| A sanitizer preset is broken by a compiler update         | Races or UB go unseen           | Keep TSan on; restore ASan (A-4)                 |

## 12. Requirements traceability

Test scenarios, their levels and their coverage are kept with each feature, so a change to a feature touches one
folder. Each feature's `traceability.md` links use cases and requirements to scenarios and existing tests; each
`test_plan.md` marks every scenario Unit, Integration, Stress, Differential, Partial or Gap. This plan keeps the
strategy, the environments, the results and the anomalies. Scenario IDs are one project-wide sequence: the
integration tests in this plan are `TC-001` to `TC-027`, and feature scenarios continue from `TC-028` (ranges in
[features/README.md](../features/README.md#id-ranges)).

| Feature            | Requirements            | Test plan | Traceability |
|--------------------|-------------------------|-----------|--------------|
| Data types         | FR-001 to FR-004        | [test_plan](../features/data_types/test_plan.md) | [traceability](../features/data_types/traceability.md) |
| Keyspace           | FR-005                  | [test_plan](../features/keyspace/test_plan.md) | [traceability](../features/keyspace/traceability.md) |
| Key expiry         | FR-006, NFR-010         | [test_plan](../features/key_expiry/test_plan.md) | [traceability](../features/key_expiry/traceability.md) |
| Connection         | FR-008, FR-009, FR-014  | [test_plan](../features/connection/test_plan.md) | [traceability](../features/connection/traceability.md) |
| Observability      | FR-007, FR-015, FR-016  | [test_plan](../features/observability/test_plan.md) | [traceability](../features/observability/traceability.md) |
| Persistence        | FR-011, FR-012          | [test_plan](../features/persistence/test_plan.md) | [traceability](../features/persistence/traceability.md) |
| Server lifecycle   | FR-013, FR-017, FR-018  | [test_plan](../features/server_lifecycle/test_plan.md) | [traceability](../features/server_lifecycle/traceability.md) |
| Extensibility      | BR-009, FR-020 to FR-025 (planned) | [test_plan](../features/extensibility/test_plan.md) | [traceability](../features/extensibility/traceability.md) |

Requirements that cut across features stay here. "Unit" paths are under `test/unit/`. A level marked *Gap* has no
automated test.

| Requirement                     | Unit tests                                                                         | Other tests                                  | Result    |
|---------------------------------|------------------------------------------------------------------------------------|----------------------------------------------|-----------|
| FR-010 Error replies            | `server/commands/reply`, `handler`, `server/net/net_error`                         | Stress phase 1; differential                 | Covered   |
| FR-019 Benchmarking             | None                                                                               | `bench.yml` on `bench/` branches             | By CI     |
| NFR-001 Performance             | None                                                                               | Benchmark report [4]                         | Measured  |
| NFR-003 Reliability             | `core/os/save_file`, `persistence/snapshot`, `aof`                                 | None                                         | Unit only |
| NFR-004 Compatibility           | `server/commands/*`                                                                | Differential test                            | Covered   |
| NFR-007 Portability             | None                                                                               | CI matrix; Windows unit run                  | Partly    |

## 13. Use case test coverage

| Use case                           | Verified by                                                                                         |
|------------------------------------|-----------------------------------------------------------------------------------------------------|
| UC-001 Save snapshot               | `snapshot` (round trip, corrupt and truncated files, background save `[fork]`); TC-001 to TC-006 (hidden, A-5) |
| UC-002 Set key-value pair          | `string`, `set_ttl` (options and invalid expiry); TC-007 to TC-014 (empty and binary values, 1 MB value, missing arguments) |
| UC-003 Get key value               | `string`; TC-015 to TC-021 (missing key, overwrite, empty and binary values, missing arguments)     |
| UC-004 Delete keys                 | `keyspace`; TC-022 to TC-027 (twice, several keys, no argument, binary name)                        |
| UC-005 Ping                        | `handler`; integration `ping_pong`                                                                  |
| UC-006 Connect over TCP            | `session`, `pipeline`, `listener`, `guard`; stress phase 1                                          |
| UC-007 Strings and counters        | `string` (INCR and DECR, several keys, APPEND, wrong type, integer parsing)                         |
| UC-008 to UC-010 Lists, hashes, sets | `list`, `hash`, `set`; stress model                                                               |
| UC-011 Expire keys                 | `set_ttl`, `deadline_timer`, `database`                                                             |
| UC-012 Inspect the keyspace        | `keyspace`, `glob`                                                                                  |
| UC-013 Rewrite the append-only file | `aof` ("Rewriting the log", `[fork]`); no test of a failing or cancelled rewrite                   |
| UC-014 Inspect the server          | `info`, `config`                                                                                    |
| UC-015 Change the log level        | `config` ("Changing the log level at runtime", "CONFIG SET is off unless enabled"), `lifecycle`     |
| UC-016 Configure and start         | None for option parsing (A-2); `snapshot` and `aof` cover loading and refusing to start             |
| UC-017 Stop the server             | `listener` (`[shutdown]`); the final save and exit status are not tested (A-6)                      |
| UC-018 Watch the logs              | `command_watchdog`, `watchdog`                                                                      |
| UC-019 Extend system features      | Not a testable flow                                                                                 |

---

# Part B: Level test report

## 14. Overview

This report covers one run of the unit test level on a developer machine, plus the status of the other levels. The
other levels run in CI and were not run for this report.

| Item                  | Value                                                                            |
|-----------------------|----------------------------------------------------------------------------------|
| Date                  | 13 Nov 2026                                                                      |
| Binary                | Prebuilt `redis_unit_test.exe`, Clang-cl, RelWithDebInfo, built the same day     |
| Source                | Commit `1f9e70c` plus the uncommitted working tree                               |
| Machine               | Windows 11, developer desktop, other programs running                            |
| Order                 | Catch2 default (random)                                                          |

## 15. Test results

### 15.1 Unit level

| Measure           | Run 1 | Run 2 |
|-------------------|------:|------:|
| Test cases        | 166   | 166   |
| Passed            | 160   | 159   |
| Failed            | 2     | 3     |
| Skipped           | 4     | 4     |
| Assertions        | 1787  | 1787  |
| Assertions passed | 1785  | 1781  |

* **Skipped (4):** tests tagged `[fork]`, for example "Saving in the background". Windows cannot fork. They run on
  Linux and macOS in CI.
* **Failed:** timer-based tests in `core/stdexec_ext/watchdog.test.cpp` and `every.test.cpp`, where a callback was
  expected within a few milliseconds and had not run. The failing set differed between the runs.
* **Rerun of those tests alone** (`[watchdog],[every]`; 10 test cases, 74 assertions): all passed, 3 runs of 3.

### 15.2 Other levels

| Level                     | Status in this report                                                                   |
|---------------------------|-----------------------------------------------------------------------------------------|
| Integration               | Not run. Runs on Linux and macOS in CI                                                  |
| Stress, differential      | Not run. Run on Linux with `scripts/test/stress_server.sh` and `scripts/test/diff_server.sh`      |
| Static analysis           | Not run. CI job `x86_64-linux-gnu-clang-analysis`                                                  |
| Performance               | See [4]                                                                                 |

## 16. Anomalies

| ID  | Description                                                                                                  | Severity | Recommended action                                           |
|-----|--------------------------------------------------------------------------------------------------------------|----------|--------------------------------------------------------------|
| A-1 | Timer-based tests (`watchdog`, `every`, and the snapshot tests with a short `PX`) fail under load, mostly in the sanitizer jobs on shared runners, and pass alone | Low      | Widen the time margins, or wait on a signal instead of a clock. The watchdog and snapshot tests were widened to 200 to 300 ms after CI run 59; `every` was not. Widening only moves the threshold: in CI run 45771728216 `aarch64-apple-darwin-llvm-asan` missed 50 and 500 ms deadlines in `set_ttl`, `expiry` and `aof` on both attempts (7 to 10 s per test). For the expiry and persistence tests the fix is a fake wall clock, not wider margins (#53, DX-90, TC-322 to TC-324). The fake clocks were later removed (DX-93): a test that waits on the real clock is tagged `[timing]` and the sanitizer test presets exclude it (TC-332). Since DX-117 most tests wait for an event or make the key due directly, and three keep the tag; `every` and the `watchdog` reports are waited for, not timed |
| A-2 | No automated test of option parsing and of precedence among command line, config file and environment (FR-013) | Medium  | Add tests that run the app with each source                  |
| A-3 | The POSIX crash report is not tested (FR-016)                                                                | Low      | Crash a child on purpose and check the log                   |
| A-4 | `x86_64-linux-gnu-gcc-asan` is off in CI                                                                                | Medium   | Re-enable when the GCC and stdexec problem is fixed          |
| A-5 | Integration `save` tests TC-001 to TC-006 carry the hidden tag `[.]`, and `scripts/test/test_server.sh` runs the binary with no tag, so they never run by default | Medium | Run them explicitly (`"[save]"`), or fix them and remove the tag |
| A-6 | No end-to-end test of the final save on `SIGTERM`, or of a non-zero exit when it fails (FR-017); `scripts/common.sh` `stop_server` does send `SIGTERM` and check exit status 0 after each run | Medium   | Script a test that starts, writes, signals and inspects the snapshot |
| A-7 | Append-only file and client limits are tested in-process only                                                | Low      | Add integration tests for an `--appendonly` restart and `--maxclients` |
| A-8 | Expiry (FR-006) has no live-server test; the differential test avoids time                                   | Low      | Add integration tests with short `PX` expiries               |
| A-9 | Sections 12 and 13 (before this revision) credited more coverage than the tests show: `INFO` selectors and `CONFIG GET` patterns (FR-007), log format and sinks (FR-015), `ECHO` and `PING` arity (UC-005), `EXISTS`/`KEYS`/`TYPE`/`DBSIZE`/`FLUSHDB` in integration (FR-005), hash and pop commands in the stress test | Medium | Gaps are listed per scenario in the feature test plans; write the missing tests |
| A-10 | Integration `save` tests expect behaviour the use case does not state: a backup file after a second `SAVE`, `ERR snapshot failed` and `ERR cannot write snapshot`, and a lower-case `background save already in progress` | Low | Fix the tests or the use case when A-5 is resolved |
| A-11 | `aarch64-apple-darwin-llvm-asan` hangs in the unit test `a child allocates freely though other threads were allocating at the fork` (`child_process.test.cpp`): the child does not finish within 10 s. Passes on Linux and on the other macOS jobs. Seen in CI runs 51, 55 (also on `x86_64-linux-gnu-gcc-asan`), 59 and 60 (macOS); passed in runs 52 and 54. Cause not reproduced; likely ASan's allocator, which may hold a lock at the fork | Low | Done: the test is skipped under AddressSanitizer, in any preset, because it checks the system allocator's fork handlers and ASan replaces that allocator; it still runs in every other preset. The cause of the hang was not reproduced |

A-5, A-9 and A-10 were found while preparing this report and are unconfirmed: the tag was read from the source, and the tests were not
run.

## 17. Assessment

### 17.1 Results against the plan

No functional unit test failed. The 2 and 3 failures in the unit run are timing-sensitive tests that pass alone (A-1).
The Windows run cannot assess the `fork`-based features, and the integration, stress and differential levels were not
run, so this report alone does not show the release criteria are met.

### 17.2 Coverage

FR-013 and FR-017 have no automated test that exercises the requirement itself (A-2, A-6). Six requirements (FR-006,
FR-011, FR-012, FR-014, FR-018 and NFR-003) are covered by unit tests only, with no test on a live server (section 12).

### 17.3 Exit criteria for release

* [ ] All CI jobs are green on the release commit (Linux GCC and Clang, TSan, macOS).
* [ ] The stress and differential tests pass on Linux with `--io-threads 1` and with `--io-threads 4`.
* [ ] No open anomaly above Low severity (A-2, A-4, A-5 and A-6 closed).
* [ ] Every requirement marked Implemented in the SRS has an automated test in section 12.
* [ ] The benchmark figures in the README match the latest benchmark report.

## 18. References

[1] *IEEE Standard for Software and System Test Documentation*, IEEE Std 829-2008, 2008.

[2] K. T. Nguyen, "Software Requirements Specification," `docs/analysis/software_requirement_specification.md`, 2026.

[3] K. T. Nguyen, "Software Design Description," `docs/design/software_design_document.md`, 2026.

[4] K. T. Nguyen, "Benchmark and Evaluation Report," `docs/evaluation/benchmark_report.md`, 2026.

[5] K. T. Nguyen, "Use Case Descriptions," `docs/analysis/use_cases/README.md`, 2026.

[6] S. Sanderson, "Writing Great Unit Tests: Best and Worst Practices," 2009. [Online]. Available:
https://gist.github.com/vadymhimself/763e96dd8495bb77325efd082e63c9f5
