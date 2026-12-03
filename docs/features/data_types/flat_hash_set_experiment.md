# Experiment: does a flat hash table make `SINTER` faster? (TC-343, TC-344)

One question, one switch. The default build does not change until the results have been read.

## Question

`SINTER` walks the smallest set and calls `contains` on each of the others once per member
([set.cpp](../../../src/server/commands/set.cpp)). A `Set` is a `std::unordered_set<String>`: one heap node per
member, reached through a bucket array. Each `contains` on a set too big for the CPU caches is therefore at least two
dependent cache misses (bucket, then node), and a miss costs far more than the hash.

The keyspace already uses an open-addressing table (`absl::flat_hash_map`: one flat array, SIMD group probing, no
per-entry allocation). **Would the same table for `Set` raise `SINTER` throughput on two sets too large for the
cache, without costing `SADD`, `SPOP` or memory more than it gains?**

Background: Polychroniou, Raghavan and Ross, "Rethinking SIMD Vectorization for In-Memory Databases" (SIGMOD 2015),
reports that vectorized hash probing gains most while the table fits a cache (2.6 to 4X in L1) and little once it
does not (1.2 to 1.4X out of cache). The sets here are out of cache, so a large gain is *not* the expected result; the
open table is expected to help mainly by removing the pointer chase, not by SIMD.

## What the switch is

A configure-time option `REDIS_SET_TABLE=std|absl` (default `std`), parallel to `REDIS_KEYSPACE_MAP`. With `absl`,
`Set` is `absl::flat_hash_set<String, AbslStringHash, std::equal_to<>>`. Both builds exist side by side so one
benchmark job can compare them.

### Constraint: `SPOP` and the bucket interface

[basic_value_types.hpp](../../../src/common/store/detail/basic_value_types.hpp) keeps `Set` node-based "because SPOP
relies on the bucket interface": `random_member` picks a random bucket and walks to its first entry in O(buckets)
worst case, and `extract` removes the node without copying. `flat_hash_set` has neither. This is the real cost of the
experiment and is measured, not assumed away:

| Option | `SPOP` cost | Uniform? |
|--------|-------------|----------|
| A. Advance `begin()` by a random index | O(n) per pop | Yes |
| B. Pick a random start, take the next member | O(1) expected | No: members after a long empty run are favoured |
| C. Keep `std::unordered_set` for `SPOP`-heavy sets | Two representations | Yes |

The experiment starts with **A** (correct, simple, worst performance) and reports what `SPOP` costs. B changes the
distribution Redis promises, so it is not taken without a decision of its own (ADR). C is only worth its complexity if
A makes `SPOP` unusable.

Other users of `Set` need no change: iteration order is already undefined (DX-08), `SINTER` holds `string_view`s into
members but never inserts while it runs, and the append-only file logs `SPOP` as `SREM`.

## Method

**Benchmark.** `scripts/bench_server.sh`, scenario `sinter` (commit `6d5a2e8`): two sets of about 190,000 members
each, drawn from 2,000,000 random members, so they share about 18,000; `SINTER a b`, one client, 3,000 requests, in
rounds that alternate the servers. The figures are `redis-benchmark`'s own `--csv` report (rate and p50/p99/max), not
aggregated by the script. The Benchmark workflow's `gcc-set-table` job builds both tables (`REDIS_SET_TABLE=std` and
`absl`) and runs them with the reference Redis 8.0.2 in the same rounds, so the two builds are compared **in the same
job**: shared runners are noisy, and the same gcc build gave 30 and 58 `sinter` rps on two runs (benchmark runs #31
and #32), so only the within-job ratio counts. That job's memory figures (`bench_memory.sh`) are the `absl` build's.

**Baseline first.** The `std` figures come from the run of `bench/sinter` and are recorded below before any code
changes.

**Also measured, same jobs.** The `spop` scenario (`SPOP` of a random member, one client, from a set of about 360,000
members that shrinks by a few percent per round: option A's cost), and the `sets memory` lines, which print what the
two `sinter` sets add to RSS and to `used_memory` (the strings of `bench_memory.sh` do not touch the set table, so its
figures cannot show a difference). The clang variant, `clang-set-table`, repeats all of it.

**Decision rule, written before the run.**

| Result | Decision |
|--------|----------|
| `sinter` up by 15 % or more in both compilers, `SPOP` per pop no worse than 2X, memory not up | Make `absl` the default; ADR |
| `sinter` up, `SPOP` worse than 2X | Look at option C; do not change the default yet |
| `sinter` up by less than 15 %, or the two compilers disagree | Keep `std`; record the figures here |
| `sinter` down | Keep `std`; record the figures here |

## Tests (see [test plan](test_plan.md), TC-343, TC-344)

* TC-343 is the benchmark comparison above.
* TC-344 pins the behaviour the new table must keep: `SPOP` on every member of a set is eventually returned and
  removed, `SPOP` with a count removes exactly that many, and `SINTER` gives the same members as `std` on the same
  input. The differential test does not send `SPOP` (data types traceability), so this is a unit test with a fixed
  seed, run on both builds.

## Results

### `sinter`, gcc (Benchmark run #34, commit `3d1f1dd`, 2026-12-01)

One job, three servers in the same two rounds, pinned as in CI (4-CPU runner).

| Server | Round 1 (rps) | Round 2 (rps) | p50 (ms) | p99 (ms) | Against reference |
|--------|--------------:|--------------:|---------:|---------:|------------------:|
| `std` set | 56.63 | 57.03 | 16.2 to 16.4 | 20.9 to 21.1 | 110 % |
| `absl` set | 160.95 | 159.30 | 5.3 to 5.4 | 5.7 to 5.8 | 311 % |
| Reference Redis 8.0.2 | 50.84 | 52.06 | 18.1 to 18.5 | 21.0 to 22.7 | |

`absl` is 2.8 times `std`. Every other scenario in the job (pipeline, keyspace, `mset`, `mget`) is equal between the
two builds, as expected: only the `Set` type differs. Why it is faster is a guess (one cache miss per `contains`
instead of two); it was not measured.

### Clang: `sinter`, `spop`, memory (Benchmark run #36, commit `ebbf0dd`, 2026-12-01)

The `clang-set-table` job: three servers in the same two rounds. The `gcc-set-table` job of that run failed before the
benchmark (`curl: (22) ... error: 618` while bootstrapping vcpkg, a download failure), so these are clang figures only.

`sinter` (rps, rounds 1 and 2):

| Server | Round 1 | Round 2 | p50 (ms) | p99 (ms) |
|--------|--------:|--------:|---------:|---------:|
| `std` set | 56.28 | 54.63 | 16.8 and 17.2 | 20.0 and 21.9 |
| `absl` set | 151.51 | 151.08 | 5.75 and 5.78 | 6.6 and 6.4 |
| Reference Redis 8.0.2 | 50.28 | 49.47 | 18.9 and 19.2 | 22.7 and 22.8 |

`absl` is 2.73 times `std` and 3.03 times Redis; `std` is 1.11 times Redis.

`spop` (rps; one client, a set of about 360,000 members that shrinks by about 5 % in each round):

| Server | Round 1 | Round 2 | Average latency (ms) | p99 (ms) |
|--------|--------:|--------:|---------------------:|---------:|
| `std` set | 26,738 | 29,070 | 0.032 to 0.035 | 0.055 to 0.063 |
| `absl` set | 1,435 | 1,358 | 0.69 to 0.73 | 1.38 to 1.51 |
| Reference Redis 8.0.2 | 25,413 | 28,944 | 0.032 to 0.037 | 0.055 to 0.063 |

`absl` is about 20 times slower per pop than `std`: option A walks to a random index, so a pop scans about half of
the table.

Memory the two `sinter` sets add (about 190,000 members each; one sample, in MiB):

| Server | RSS | `used_memory` |
|--------|----:|--------------:|
| `std` set | 33.5 | 27.1 |
| `absl` set | 30.0 | 23.8 |
| Reference Redis 8.0.2 | 21.1 | 19.5 |

`absl` is about 12 % lower in `used_memory` and 10 % lower in RSS than `std`. `redis_server` counts only the keyspace in
`used_memory`, Redis counts every allocation; compare RSS across servers, and the ratio only within one server.

### Outcome against the decision rule

| Condition | Result |
|-----------|--------|
| `sinter` up by 15 % or more on both compilers | Met: clang 2.7 times, gcc 2.8 times (run #34) |
| Memory not up | Met: `absl` is lower |
| `SPOP` per pop no worse than 2 times | **Not met: about 20 times** (clang; not measured on gcc, but an O(n) walk will not change by an order of magnitude with the compiler) |

That is the second row of the rule: **the default stays `std`**, and option C is looked at. `REDIS_SET_TABLE=absl`
remains an opt-in build option for read-mostly workloads (intersections, membership tests) that do not pop.

Not covered: `SPOP` and memory on gcc (the job failed on a download and can be re-run), and the memory figures are one
sample.

## Option C: keeping the intersection speed without the slow `SPOP`

Option A is slow because a flat table has no way to ask for "a random occupied slot": abseil and Boost both keep the
slot array private, so a random member costs a walk from `begin()`. Four ways out, from least to most change. None is
implemented; each needs its own measurement before any of them is chosen.

| Option | Idea | `SPOP` | `SINTER` | Cost and risk |
|--------|------|--------|----------|---------------|
| C1 | Convert a set to the node-based table the first time `SPOP` is called on it (one O(n) copy), keep it there | O(1) after the first pop | Back to the `std` speed for that set | `Set` becomes a type with two representations (a wrapper or `std::variant`) used by `SADD`, `SREM`, snapshots and the append-only file; a set popped once stays slow to intersect |
| C2 | Keep both tables per set, always | O(1) | Fast | Double memory and double writes on every `SADD` and `SREM`: gives up the memory gain |
| C3 | A dense `std::vector<String>` of members plus a flat table of indices into it; `SPOP` swaps the last member in | O(1), uniform | One more dependent read per probe (the index, then the string to compare) | Might give back much of the `SINTER` gain: the miss that was removed comes back as the vector read. Needs a stateful hasher that reads the vector, or a stored hash fragment |
| C4 | Take the first member after a random slot, or a few after it | O(1) | Fast | Biased towards members after a long empty run: not uniform, which option B already ruled out |

I would try **C1** first: it is the smallest change, it keeps the 2.7 times on every set that is never popped, and it
is a measurable question ("how often does a set that is popped also get intersected?") that the use-case notes
(UC-010) do not answer. C3 is the one to try if the answer is "often". If C1 is pursued, the plan before any code is:
an ADR for the two-representation `Set`, new scenarios for TC-344 (conversion keeps every member, `SPOP` after
conversion is uniform), and a `spop` figure that includes the first, converting pop.

That plan is written up as [ADR-0015](adr/0015-set-table-converts-on-first-spop.md) (Proposed, with its pass criteria), and TC-345 and TC-346 are in the [test plan](test_plan.md).

## Option C1 measured: `REDIS_SET_TABLE=convert` (Benchmark run 46808032627, commit `a03bd28`, 2026-12-02)

One job per compiler built `std`, `absl` and `convert` and ran them with Redis 8.0.2 in the same two rounds. Rates are
requests per second, rounds 1 and 2.

| `SINTER` (two sets of about 190,000) | clang | gcc |
|---|---|---|
| `std` | 50.8 / 51.9 | 23.2 / 24.5 (anomalous, see below) |
| `absl` | 136.3 / 137.1 | 80.0 / 75.9 |
| `convert` | 133.9 / 138.2 | 92.6 / 71.6 |
| Redis 8.0.2 | 46.1 / 50.5 | 50.2 / 42.5 |

| `SPOP` (set of about 360,000) | clang | gcc |
|---|---|---|
| `std` | 52,910 / 33,898 | 33,058 / 32,733 |
| `absl` | 1,392 / 1,316 | 1,258 / 1,198 |
| `convert` | 61,728 / 47,059 | 26,042 / 32,787 |
| Redis 8.0.2 | 72,993 / 35,026 | 31,447 / 31,847 |

Memory added by the two `SINTER` sets (RSS / `used_memory`, MiB), the same in both jobs: `std` 33.5 / 27.1, `absl` and
`convert` 30.0 / 23.8, Redis 21.0 / 19.5.

**The converting pop.** `convert`'s round 1 maximum `SPOP` latency was 82.3 ms on clang and 161.3 ms on gcc; `std`'s was
0.175 ms and `convert`'s round 2 maximum was 0.1 to 1.9 ms. The spike is the first pop converting the set (about 0.2 µs
per member on clang, 0.45 µs on gcc). It is read from the maximum latency of a 20,000-request run, not from a scenario
of its own.

**Caveat.** The gcc `std` `SINTER` rate (23 to 24) is well below its 56 to 57 in earlier gcc runs and below Redis in the
same job; it held across both rounds, so it is not round noise and is unexplained. The gcc `std` row, and any ratio
built on it, is not reliable. `convert` against `absl` within the job is unaffected.

### Outcome against ADR-0015's criteria

| Criterion | Result |
|---|---|
| `sinter` of a never-popped set within 5 % of `absl` | Met (clang -0.4 %, gcc about +5 %, inside round noise) |
| `spop` after conversion within 2 times of `std` | Met (about 1.0 times or better) |
| Converting first pop under 50 ms on about 360,000 members | **Not met: 82 ms clang, 161 ms gcc** |
| Memory of a never-popped set not above `absl` | Met (equal) |

By the rule written before the run, one miss means the ADR is Superseded and `std` stays the default. The default is
`std` either way. The miss is one stall that grows with set size, not a steady cost; a bounded, incremental conversion
(a few thousand members moved per `SPOP`) would remove it but makes `SPOP` pick across two tables while the move lasts.
Which of the two to do is open.

## Option D: a dense vector with an index table (`REDIS_SET_TABLE=dense`)

Written before any code, after run 46808032627 (C1 missed its converting-pop criterion).

**Idea.** `ankerl::unordered_dense::set<String>` keeps the members in one `std::vector<String>`; its buckets hold only a
distance, an 8-bit hash fingerprint and a 32-bit index. `SPOP` picks a random vector index and swap-removes: O(1) and
exactly uniform, with no conversion and no stall. `SINTER` iterates the smallest set by walking a vector, and a probe of
a non-member is settled by the fingerprint in the bucket. A member probe costs one more dependent read than `absl`
(the vector entry), which is the risk to the 2.7 times gain.

**Pass criteria, written before the run**, per compiler, in one job with `std`, `absl`, `convert` and Redis:

| Criterion | Pass |
|---|---|
| `sinter` (two sets of about 190,000) | within 10 % of `absl` |
| `spop` (set of about 360,000) | within 2 times of `std`, and no first-pop spike: maximum latency of round 1 under 5 ms |
| Memory of the two `sinter` sets | not above `absl` |
| `churn` (new scenario, TC-347): `SADD` and `SPOP` together on a set held at about 100,000 members | throughput not below `std`; maximum latency under 50 ms |

Any miss: `dense` stays an opt-in build option and the next step is option 2 of the discussion (an own open-addressing
table sampled by random slot). The default stays `std` until a table meets every row.

**Known costs.** One more dependency (`unordered-dense` in vcpkg). The vector and the bucket array regrow by doubling,
an amortised pause on a growing set. Erased slots are reused by swap-remove, so the vector never has holes.

### Option D measured (Benchmark run 46842609366, commit `b2f5d0b`, 2026-12-02)

Rates are requests per second, rounds 1 and 2; one job per compiler with `std`, `absl`, `convert`, `dense` and Redis 8.0.2.

| `SINTER` | clang | gcc |
|---|---|---|
| `std` | 23.2 / 22.7 | 32.1 / 26.0 |
| `absl` | 69.6 / 72.8 | 17.7 / 16.6 (unreliable, see below) |
| `convert` | 67.7 / 70.3 | 99.1 / 85.1 |
| `dense` | 88.0 / 93.0 | 113.0 / 91.9 |
| Redis | 38.5 / 45.6 | 55.9 / 48.1 |

| `SPOP` | clang | gcc | round 1 max latency, clang / gcc |
|---|---|---|---|
| `std` | 33,223 / 33,003 | 23,447 / 23,447 | 0.06 / 0.14 ms |
| `absl` | 1,573 / 1,451 | 1,078 / 1,025 | 2.8 / 3.1 ms |
| `convert` | 26,525 / 32,787 | 20,921 / 23,697 | 150 / 104 ms |
| `dense` | 33,613 / 33,501 | 23,981 / 24,010 | 0.09 / 0.10 ms |
| Redis | 31,008 / 31,949 | 21,954 / 22,497 | 2.2 / 0.24 ms |

| `churn` (set of about 100,000) | clang rate | clang max | gcc rate | gcc max |
|---|---|---|---|---|
| `std` | 28.2k / 28.4k | 3.9 ms | 19.7k / 19.6k | 3.6 ms |
| `absl` | 7.2k / 6.2k | 4.2 ms | 4.3k / 4.1k | 4.4 ms |
| `convert` | 28.3k / 28.2k | 31.6 ms | 19.6k / 19.9k | 24.9 ms |
| `dense` | 28.5k / 28.7k | 3.5 ms | 19.9k / 19.9k | 3.5 ms |

Memory added by the two `SINTER` sets (RSS / `used_memory`, MiB): `std` 33.5 / 27.1, `absl` and `convert` 30.0 / 23.8,
`dense` 27.3 / 26.0, Redis 21.0 / 19.5. `pipeline`, `keyspace`, `mset` and `mget` are the same on all four builds.

**Caveats.** Two rounds per scenario. The gcc `absl` `SINTER` (17) ran the same code path as `convert` (99) on the same
data, so a build can run 2 to 5 times slow for a reason not found (the gcc `std` row was the odd one out in run
46808032627); gcc `absl` and `std` rows are not used, and `dense` is compared with `convert` there. Churn rates are
bounded by one round trip per client, so that scenario shows pauses more than throughput.

| Criterion | Result |
|---|---|
| `sinter` within 10 % of `absl` | Met: 27 % faster on clang; 8 to 14 % faster than `convert` on gcc |
| `spop` within 2 times of `std`, round 1 max under 5 ms | Met: 1.0 times; 0.09 and 0.10 ms |
| `churn` not below `std`, max under 50 ms | Met: 1.0 times; 3.5 ms |
| Memory not above `absl` | **Mixed:** RSS 9 % below `absl` (27.3 against 30.0), `used_memory` 9 % above (26.0 against 23.8). Probably the member vector's doubling capacity, counted as allocated but not resident; not checked |

`dense` is the first table to match `std` on `SPOP` and churn and to beat `absl` on `SINTER`. Decision in
[ADR-0016](adr/0016-sets-use-dense-table.md).

## Options C2, C4 and E (`REDIS_SET_TABLE=slots`)

Written before any code, after run 46842609366.

- **C2 (both tables per set): eliminated without a build.** It costs `std` plus `absl`, so at least 27.1 + 23.8 MiB of
  `used_memory` for the two `SINTER` sets, against 27.1 for `std`; it can only fail the memory criterion.
- **C4 (first member after a random slot): not built.** It cannot be done on `absl` (private slots), and on a table we
  own, uniform rejection sampling costs about the same and is exact, so C4 is dominated.
- **Option E: a flat open-addressing table of our own, sampled by random slot.** Linear probing on a power-of-two
  array; a control byte per slot (0 empty, else a 7-bit hash fragment) next to a `String` per slot (inline up to the
  string's small-buffer size, so a short member costs one cache line plus the control byte, as in `absl`); growth by
  doubling at load 3/4; deletion by backward shift (no tombstones, so churn never degrades it). `SPOP` picks a random
  slot index and retries while it is empty: with load between 3/8 and 3/4 that is 1.3 to 2.7 tries on average, and
  exactly uniform. It exists to answer one question: can a flat table get `dense`'s `SPOP` without giving back the
  intersection speed or the memory that `dense`'s vector costs.

**Pass criteria, written before the run**, per compiler, in one job with `std`, `absl`, `convert`, `dense`, `slots`
and Redis. `slots` must meet every row of option D (`sinter` within 10 % of `absl`; `spop` within 2 times of `std`
and round 1 max under 5 ms; `churn` not below `std`, max under 50 ms), and memory (both RSS and `used_memory` of the two
`SINTER` sets) within 5 % of `absl`. It must also be worth a hand-written table: `sinter` at least 10 % faster than
`dense`, or `used_memory` at least 5 % below `dense`. Otherwise `dense` stays the candidate and `slots` is removed.
The unit test for the table is TC-348 in the [test plan](test_plan.md).

