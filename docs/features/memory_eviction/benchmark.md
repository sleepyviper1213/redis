# Memory eviction: what it costs in throughput (TC-375)

Whether adding eviction slowed the server down when no limit is set (`maxmemory` 0, the default), which is the exit
criterion of the [test plan](test_plan.md) (NFR-001). The comparison with Redis as a whole is in
[BEN-001](../../evaluation/benchmark_report.md).

## What could cost

With no limit, eviction support still adds work to every command:

* **The access clock.** Each lookup that finds a key, and each write, stores the 24-bit clock in the object
  (`Database::touch()`), but only when tracking is on, which it is not under `noeviction`. With tracking off, each
  access pays one extra branch.
* **The memory check.** Each command flagged `uses_memory` calls `MemoryLimit::make_room()`, which returns at once
  when `max_bytes` is 0.
* **Smaller embedded strings.** The clock takes 3 of the object's 16 bytes, so strings of 12 to 14 bytes now go to
  the heap (`EMBEDDED_CAPACITY` 14 to 11). This benchmark does not see that: redis-benchmark's values are 3 bytes,
  and its keys are 16 (`key:__rand_int__` expands to `key:` and 12 digits), over both capacities.

## Method

| Item | Value |
|------|-------|
| Builds | `redis_server`, Release, from this branch and from `main` before it (`761bca4`), built in the same job |
| Reference | Debian's `redis-server`, started by the same script in the same job |
| Workflow | Benchmark (`.github/workflows/bench.yml`), pushed to a `bench/` branch; one job per compiler (GCC 16.2, Clang 22) |
| Script | `scripts/bench/bench_server.sh`, `SCENARIOS=all`, the workflow's defaults for threads, requests and runs; `main`'s build passed as `ALT_SERVERS` so all three servers take turns in the same rounds |
| Settings | Every server with its defaults: no limit, `noeviction` |
| Pass | No scenario's median rate on this branch is below `main`'s by more than the spread of `main`'s own rounds |

Runner speed moves a rate by up to 2X between jobs, so only figures from the same job are compared.

## Results

To be filled in from the run.

## Conclusion

To be filled in from the run.
