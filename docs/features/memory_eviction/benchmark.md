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

Benchmark run #48 (id 49253281421), commit `456adb4` against `main-761bca4`, branch `bench/memory-eviction`,
2026-12-14; `THREADS=2`, `REQUESTS=200000`, `RUNS=2`. Each cell holds the two rounds. Ratio is this branch's median
over `main`'s, from the rates.

The rates move in steps: redis-benchmark with `--threads` times a run in 250 ms ticks, and most runs last a few
seconds, so a step is 4 to 8 % and most pairs of rounds are identical. A spread of 0 % between `main`'s rounds is that
step, not a sign of a steady machine. The average latency is not stepped, so it is given for the scenarios where the
rates differ.

### GCC 16.2

| Scenario | This branch (rps) | `main` (rps) | Redis (rps) | Ratio |
|----------|------------------:|-------------:|------------:|------:|
| clients SET | 76k / 77k | 77k / 77k | 79k | 0.99 |
| saturate SET | 107k / 107k | 108k / 108k | 106k | 0.99 |
| latency SET | 24k / 23k | 24k / 23k | 22k | 1.00 |
| pipeline SET | 1143k / 1143k | 1143k / 1143k | 1000k | 1.00 |
| keyspace SET | 865k / 865k | 865k / 889k | 688k | 0.99 |
| keyspace GET | 889k / 865k | 889k / 889k | 744k | 0.99 |
| **mset** | **308k / 308k** | **333k / 333k** | 140k | **0.92** |
| **mget** | **200k / 200k** | **205k / 205k** | 163k | **0.97** |
| sinter | 106 / 109 | 108 / 107 | 52 | 1.00 |
| spop | 23k / 23k | 23k / 23k | 21k | 1.00 |
| churn SPOP / SADD | 19k / 19k | 19k / 19k | 17k | 1.00 |

Average latency, ms: MSET 2.557 / 2.559 on this branch against 2.350 / 2.359 on `main` (+8.6 %); MGET 3.943 / 3.970
against 3.832 / 3.851 (+3.0 %).

### Clang 22

| Scenario | This branch (rps) | `main` (rps) | Redis (rps) | Ratio |
|----------|------------------:|-------------:|------------:|------:|
| clients SET | 127k / 130k | 128k / 128k | 133k | 1.00 |
| saturate SET | 167k / 167k | 170k / 163k | 170k | 1.00 |
| latency SET | 31k / 32k | 31k / 32k | 31k | 1.00 |
| pipeline SET | 1600k / 1600k | 1524k / 1600k | 1391k | 1.02 |
| keyspace SET | 1066k / 1066k | 1066k / 1032k | 831k | 1.02 |
| keyspace GET | 1032k / 1032k | 1032k / 1032k | 914k | 1.00 |
| mset | 333k / 348k | 333k / 333k | 143k | 1.02 |
| mget | 308k / 308k | 308k / 308k | 170k | 1.00 |
| sinter | 132 / 136 | 132 / 136 | 53 | 1.00 |
| spop | 33k / 31k | 32k / 31k | 31k | 1.02 |
| churn SPOP / SADD | 30k / 30k | 30k / 30k | 27k | 1.00 |

Average latency, ms: MSET 2.318 / 2.290 against 2.322 / 2.294; MGET 2.509 / 2.556 against 2.569 / 2.556.

### Memory

Two sets of about 200,000 members add the same to both builds with either compiler: 25.1 to 25.2 MiB of RSS and
21.7 MiB of `used_memory`. `bench_memory.sh` measured this branch only (it is not given the baseline).

## Conclusion

* **Clang: met.** No scenario is slower than `main` beyond a step of the rates, and the latencies agree.
* **GCC: not met for MSET**, and borderline for MGET. MSET is 8 % slower in rate and 8.6 % in average latency, in both
  rounds, with the servers taking turns; MGET is 3 % slower. Every single-key scenario is within a step.
* The cost grows with the keys per command (MSET and MGET touch ten), and only GCC shows it. With no limit, the
  database adds one branch per key (`touch()` reads no object while tracking is off), so the likelier cause is in
  `BasicObject`: its moves and stores now keep the clock bytes, and an overwrite (`it->second = std::move(value)`)
  goes through that path ten times per MSET. That points at GCC's code for the object rather than at work the
  feature must do. Not yet confirmed: the next step is a profile of MSET on both builds.
* The pass rule above assumed the rounds would spread; with stepped rates it should compare average latency instead.
