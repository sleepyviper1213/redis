# Memory Eviction: Test Scenarios

Derived from the acceptance criteria in [use_cases/](use_cases/). Extends the
[Master Test Plan](../../test/test_plan_and_report.md). Scenario IDs are `TC-nnn`, one sequence for the whole project ([ID ranges](../README.md#id-ranges)).

Command-level tests measure memory with a stand-in (100 bytes per key) passed to `MemoryLimit`, so they do not depend
on allocator sizes. No test sleeps for the access clock: tests set it with `Database::set_lru()`. As in Redis,
the limit is checked before a command, so after a write the keyspace may be one command over it.

| ID | Behaviour | Given / When | Expected | Level | Existing test |
|----|-----------|--------------|----------|-------|---------------|
| TC-359 | No limit by default (AC-12) | `maxmemory` 0, each policy; 1000 `SET`s | No eviction, no `OOM`, `evicted_keys` 0 | Unit | `maxmemory`: "TC-359: no limit by default" |
| TC-360 | `noeviction` refuses a write over the limit (AC-13) | Over the limit; `SET`, `LPUSH`, `APPEND` | `-OOM command not allowed when used memory > 'maxmemory'.`; nothing stored | Unit | `maxmemory`: "TC-360, TC-361: ..." |
| TC-361 | `noeviction` still serves commands that do not grow the keyspace (AC-13) | Over the limit; `GET`, `EXPIRE`, `PERSIST`, `TTL`, `DEL` | Normal replies; once `DEL` brings it under, `SET` runs | Unit | `maxmemory`: "TC-360, TC-361: ..." |
| TC-362 | `allkeys-lru` evicts until under the limit (AC-14) | 15 keys, a limit of 10; `SET`, then 100 more | Evicted down to the limit before each write; `evicted_keys` equals the keys removed | Unit | `maxmemory`: "TC-362, TC-363: ..." |
| TC-363 | The written key is there after the evictions (AC-14) | Same; `GET` the key written | Its value | Unit | `maxmemory`: "TC-362, TC-363: ..." |
| TC-364 | `volatile-lru` evicts only keys with a deadline (AC-15) | Persistent keys older than keys with a deadline; evict until none qualifies, and through `SET` | Only keys with a deadline removed | Unit | `eviction` and `maxmemory`: "TC-364 ..." |
| TC-365 | `volatile-lru` with no key that has a deadline refuses (AC-15) | Only persistent keys left; over the limit; `SET` | `-OOM ...`; nothing removed | Unit | `maxmemory`: "TC-364, TC-365: ..." |
| TC-366 | The key idle longest of the sample goes (AC-16) | Ten keys used at clocks 0 to 9; samples 10; evict all; and with the oldest used again | Removed oldest first; the next oldest when the oldest was used | Unit | `eviction`: "TC-366: ..." |
| TC-367 | A key outside the sample is never chosen (AC-16, DX-110) | Keys of equal age; `maxmemory-samples` 1; evict all | Removed in the table's order, the order the hand samples | Unit | `eviction`: "TC-367: ..." |
| TC-368 | The pool keeps good candidates between rounds (DX-105) | Four keys with known clocks; two rounds with samples 2; also with the pooled key used or deleted in between | The second round evicts the pooled key; a used one is judged by its new clock, a deleted one skipped | Unit | `eviction`: "TC-368: ..." |
| TC-369 | `INFO` and `CONFIG` report and change the settings (AC-17) | Limit, policy, some evictions; `INFO memory`, `INFO stats`, `CONFIG GET maxmemory*`, `CONFIG SET` good and bad values | Fields shown; `CONFIG GET` agrees; `CONFIG SET` applies to the next write; bad values refused with nothing changed | Unit | `maxmemory`: "TC-369: ..." |
| TC-370 | The AOF logs evictions as `DEL`; a replay evicts nothing (AC-17, DX-107) | AOF on, a limit of two keys, four `SET`s; restart under a limit of one key | A `DEL` before the write that caused it; the replayed keyspace equals the one before the restart, `evicted_keys` 0 | Unit | `aof`: "TC-370: ..." |
| TC-371 | Sampled LRU keeps the keys in use (AC-14, ADR-0017) | 10 000 keys, a hot thousand read every tick, 20 000 arrivals each evicting one key; samples 5 | At least 90% of the hot keys kept (exact LRU keeps all) | Unit | `eviction`: "TC-371: ..." |
| TC-372 | Bad options are refused (UC-023 A2) | `--maxmemory-policy lfu`; `--maxmemory-samples 0`; `--maxmemory -1` | Non-zero exit and a message naming the option | Integration | None yet: CLI11's `IsMember`, `PositiveNumber` and `NonNegativeNumber` checks; not run by a test |
| TC-375 | Eviction support costs no throughput with no limit (AC-12, NFR-001) | Release builds of this branch and of `main` before it (`761bca4`), `maxmemory` 0, in the same Benchmark job beside Debian's `redis-server`; every scenario | No scenario's median rate on this branch below `main`'s by more than the spread of `main`'s own rounds | Benchmark | Benchmark workflow, `bench/` branch; results in [benchmark.md](benchmark.md) |

A further unit scenario, "A large cut of the limit is worked off over several commands", covers DX-111.

Coverage per criterion is in [traceability.md](traceability.md).

## Entry and exit criteria

* **Entry**: the open questions in [design.md](design.md) are settled (idle clock location, sampling bias); this plan is reviewed.
* **Exit**: TC-359 to TC-372 pass, none is `[!shouldfail]`; with `maxmemory` 0, the benchmark shows no regression (TC-375, NFR-001).
