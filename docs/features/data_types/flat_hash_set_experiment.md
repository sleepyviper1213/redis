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

### Still open

| Item | State |
|------|-------|
| `sinter` on clang | `clang-set-table` job added; not run |
| `SPOP` cost of option A | `spop` scenario added; not run |
| Memory of the two tables | `sets memory` lines added; not run |

The decision rule above is not complete until these three are in; the default stays `std`.
