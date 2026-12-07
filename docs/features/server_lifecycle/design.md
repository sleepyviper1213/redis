# Server Lifecycle: Design Choices

Choices specific to this feature. System-wide design stays in the
[SDD](../../design/software_design_document.md); a decision that was a real trade-off has an
[ADR](../../design/adr/). Rows are added when the feature changes.

| #         | Choice | Why | Where recorded |
|-----------|--------|-----|----------------|
| DX-56 | Every option is settable on the command line, in a `--config` file or in a `REDIS_*` environment variable, declared once with CLI11 | One declaration serves all three sources (from code: `->envname(...)` per option) | SDD §8.3, FR-013, `src/app/setup_cli_options.cpp` |
| DX-57 | An unknown option or a value that fails its check is reported on stderr and the server exits non-zero before starting | Fail before any state is touched | UC-016 A1, FR-013 |
| DX-58 | Startup order: logging and crash handler, load the append-only files or else the snapshot, bind, start threads and housekeeping, log "Ready to accept connections" | Data is loaded before any client can connect | SDD §11.2, [activity_startup.puml](diagrams/activity_startup.puml) |
| DX-59 | A load or bind failure is fatal (`ServerKind::LoadFailed`, `ListenFailed`); the server never starts empty | A later save would overwrite the only copy | [ADR-0008](adr/0008-refuse-to-start-on-unreadable-data.md), SDD D8, FR-018 |
| DX-60 | `RedisServer::run()` races the accept loop, housekeeping and the signal wait; the first to finish cancels the others by stop token | Structured cancellation; the shutdown race is a few lines | [ADR-0002](../connection/adr/0002-stdexec-senders-over-callbacks.md), SDD §14.3, FR-017 |
| DX-61 | Accept loop and housekeeping are `FailFast`; sessions are `Isolate` and are drained through a counting scope outside the race; an I/O thread failure requests stop | A server without its accept loop is of no use; one client's failure must not end it | SDD §14.3, `src/core/stdexec_ext/supervise.hpp` |
| DX-62 | Shutdown order: stop accepting and housekeeping, drain sessions, wait for the executing batch, cancel `BGSAVE` and an unfinished rewrite, close the append-only file, write the final snapshot | The final save sees the state after the last command, and a running `BGSAVE` would make it fail (from code comment) | SDD §11.2, FR-017, UC-017 |
| DX-63 | A failed final save exits non-zero (`ServerKind::FinalSaveFailed`) and leaves the previous snapshot | A supervisor sees the failure; the server cannot resume once its event loop has stopped | UC-017 A1, `src/server/server_error.hpp` |
| DX-64 | Lifecycle errors are `Failure<ServerKind>` that carry the stage's own error as source; the wording is in one place | One source of wording for log and exit | [ADR-0009](../../design/adr/0009-errors-as-values.md), SDD §14.5 |
| DX-65 | Dependencies and toolchains are pinned and the CMake presets are layered | Reproducible builds on every platform | [ADR-0010](../../design/adr/0010-pinned-vcpkg-and-layered-presets.md), NFR-007 |
| DX-82 | Hardening is on by default for every configuration of a tree and is chosen per tree by the preset; the plain trees that hold Release set it off (`REDIS_HARDENING`: `OFF`, `ON`/`fast`, `none`, `extensive`, `debug`), configured in `cmake/Hardening.cmake`, ported from `exchange_engine`. Each flag is probed, so a toolchain keeps what it supports. Hardening does not undefine `NDEBUG`: a raw `assert` stays compiled out of Release, and the standard library's own checks (`_GLIBCXX_ASSERTIONS`, `_LIBCPP_HARDENING_MODE`) stand in for it | A network daemon takes untrusted bytes; stack protector, CET/BTI, `_FORTIFY_SOURCE=3`, RELRO, `noexecstack` and bounds checks limit what a memory bug can do. Probing keeps one set of flags working on GCC, Clang, MSVC and macOS arm64. Release is left unhardened because the benchmark run measured 40-50 % lower GCC pipelined and random-key throughput with it (run 47267233384 against 47279113646); `_FORTIFY_SOURCE` is skipped in Debug and the sanitizer configurations. Debug and RelWithDebInfo carry ASan and UBSan by default (`REDIS_SANITIZER=AUTO`, probed; `REDIS_SANITIZER=OFF` turns it off); fortify and the UBSan trap treat them as sanitizer configurations. Where no full sanitizer runs (Release), UBSan in trap mode is layered on (`REDIS_HARDENING_UBSAN_TRAP`, on at top level). PIE, a target property, applies to all | NFR-002, `cmake/Hardening.cmake`, `cmake/ProjectOptions.cmake` |
| DX-76 | After a `FailFast` end the server attempts the final snapshot; if that fails, it exits non-zero | Keeps the writes since the last save when the keyspace thread is still healthy; a dead accept loop does not block the save | UC-017 A2, SDD §11.2, FR-017 |
| DX-78 | Test seam: `ServerConfig::fail_housekeeping_after`, set from the environment variable `REDIS_TEST_FAIL_HOUSEKEEPING_AFTER` (not a command line option), makes housekeeping throw after that many ticks | The accept loop retries its errors, so no real condition ends the server through FailFast; TC-262 needs one | TC-262, `src/app/main.cpp`, `src/server/redis_server.cpp` |
| DX-94 | The server and its listener are built by `create()`, which returns `std::expected`: `RedisServer::create` turns what Asio throws while setting up the event loop or signal handling into `ServerKind::SetupFailed`, and `Listener::create` binds before the listener exists, so no listener is ever constructed but not listening | One error path for every way startup can fail; no half-built object (docs/design/patterns.md, after SerenityOS's fallible constructors) | `src/server/redis_server.hpp`, `src/server/net/listener.hpp` |
| DX-95 | On Linux the server sandboxes itself by default (`--sandbox no` to turn off): Landlock confines files to the dump, append-only and log directories from `main()`, before the server starts its threads, and a seccomp allow-list, installed for every thread after the load and the bind, turns any other system call into a `SIGSYS` crash report naming it. Off in sanitizer builds | A memory bug a client can reach gives it no more than the server needs: no other files, no programs, no new connections | [ADR-0014](adr/0014-least-privilege-on-linux.md), NFR-002, TC-334 to TC-337 |

## Code map

* `src/app/main.cpp`, `src/app/setup_cli_options.cpp`: options, logging and crash-handler setup, building the server.
* `src/server/redis_server.cpp`: `RedisServer::run()`, signals, the supervised race, shutdown and the final save.
* `src/server/server_error.hpp`: `ServerKind`, `ServerError`.
* `src/server/services.hpp`: what the server owns and wires together.
* `src/core/stdexec_ext/supervise.hpp`: `supervised`, `FailPolicy`.
* Diagrams: [activity_startup.puml](diagrams/activity_startup.puml), [sequence_shutdown.puml](diagrams/sequence_shutdown.puml), [sequence_sandbox_confinement.puml](diagrams/sequence_sandbox_confinement.puml).

## Open questions

* Test that a `FailFast` failure ends the server (TC-262). The final snapshot after a FailFast end is decided: attempt it, and exit non-zero if it fails (DX-76). Not yet implemented.
* Check and state the precedence of command line, environment and `--config`: see [TODO.md](../../../TODO.md) (Documentation and submission); the use cases deliberately claim no order.
* SDD §17: on Windows there is no crash handler and `BGSAVE` is unavailable.
