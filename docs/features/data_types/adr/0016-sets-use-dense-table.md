# ADR-0016: Sets use a dense member table with segmented storage

- **Status:** Accepted (default `REDIS_SET_TABLE=segmented`, 2026-12-03)
- **Date:** 2026-12-03
- **Requirements:** FR-004, NFR-001
- **Supersedes:** [ADR-0015](0015-set-table-converts-on-first-spop.md)

## Context

The [flat hash set experiment](../flat_hash_set_experiment.md) found that a flat table makes `SINTER` 2.7 times faster
but `SPOP` 20 times slower (no random slot), and that converting on the first `SPOP` (ADR-0015) stalls the command
thread for 104 to 150 ms on a 360,000-member set.

## Decision

`Set` uses `ankerl::unordered_dense::segmented_set<String>` (`REDIS_SET_TABLE=segmented`, now the default): the members
live in fixed-size segments, and the hash table holds only a distance, a hash fingerprint and an index. `SPOP` picks a
random index and swap-removes: O(1), uniform, no conversion. Segments instead of one vector remove the unused capacity
of a doubling vector (the memory row `dense` missed) and the whole-vector copy on growth.

## Evidence

Runs 46842609366, 47027215963 and 47033502284 ([experiment](../flat_hash_set_experiment.md)). `segmented` against `absl`
and `std`, per run 47033502284:

- `SINTER`: 5 to 8 % above `absl` on clang, 25 to 29 % above the flat `convert` on gcc, about 2.6 times `std` on clang;
  within 5 % of `dense` (4 to 5 % slower on clang, 7 % faster on gcc).
- `SPOP`: round 1 max latency 0.17 and 0.11 ms (no stall).
- Churn (`SADD` with `SPOP`): matches `std`, max latency 2.8 ms.
- Memory: RSS 25.1 MiB (`absl` 30.0, `std` 33.5) and `used_memory` 21.7 MiB (`absl` 23.8, `std` 27.1), 16 % and 9 %
  below `absl`.

## Consequences

- One more dependency (`unordered-dense`, vcpkg).
- `SPOP` copies the member out before erasing it (erasing hashes the key), one string copy per pop.
- The vector and the bucket array grow by doubling: an amortised pause on a growing set (churn showed none above 3.5 ms).
- `ankerl` iterates the vector, so `SMEMBERS`, `SINTER` and the snapshot walk memory in order.
- `REDIS_SET_TABLE` keeps `std`, `absl`, `convert` and `dense` as opt-in builds for comparison. `convert` and `dense` have
  no case `segmented` does not cover and can be removed in a follow-up.

## Alternatives measured

- `convert` (ADR-0015): 104 to 150 ms first-pop stall, twice. Superseded.
- An own open-addressing table sampled by random slot (option E): `SINTER` 24 to 78 % below `absl`, far below `dense`;
  removed.
- Both tables per set: eliminated on memory (at least `std` plus `absl`).

Run 47027215963 repeated the `dense` figures: `SINTER` 20 to 27 % above `absl` on both compilers, `SPOP` with no stall,
churn max under 4.2 ms, memory 27.3 / 26.0 MiB.

## Done before Accepted

1. `used_memory` above `absl`: the doubling vector's unused capacity (2.18 MiB per 190,000-member set), reproduced to
   0.1 MiB with a counting allocator; `segmented` removes it (21.7 MiB measured).
2. The run was repeated twice (46842609366, 47027215963 for `dense`; 47033502284 for `segmented`).
3. The unit tests (set, snapshot and append-only-file scenarios included) pass with the new default; the differential
   run is a Linux job and runs in CI.

## Still open

The `spop` benchmark scenario lasts about 0.3 s, too short to rank the O(1) tables by rate; lengthen it before
quoting its rates.
