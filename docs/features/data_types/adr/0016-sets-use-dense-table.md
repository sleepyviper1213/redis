# ADR-0016: Sets use a dense member vector with an index table

- **Status:** Proposed (the default is not switched yet)
- **Date:** 2026-12-03
- **Requirements:** FR-004, NFR-001
- **Supersedes:** [ADR-0015](0015-set-table-converts-on-first-spop.md)

## Context

The [flat hash set experiment](../flat_hash_set_experiment.md) found that a flat table makes `SINTER` 2.7 times faster
but `SPOP` 20 times slower (no random slot), and that converting on the first `SPOP` (ADR-0015) stalls the command
thread for 104 to 150 ms on a 360,000-member set.

## Decision

`Set` uses `ankerl::unordered_dense::set<String>` (`REDIS_SET_TABLE=dense`): the members live in a vector, and the hash
table holds only a distance, a hash fingerprint and an index. `SPOP` picks a random vector index and swap-removes: O(1),
uniform, no conversion. Switching the default from `std` to `dense` is the proposal; this ADR is Accepted when the memory
question below is settled.

## Evidence (run 46842609366, [experiment](../flat_hash_set_experiment.md#option-d-measured-benchmark-run-46842609366-commit-b2f5d0b-2026-12-02))

- `SINTER`: 27 % faster than `absl` on clang, 8 to 14 % faster than the flat `convert` table on gcc, about 3.8 times `std` on clang.
- `SPOP`: 1.0 times `std`, round 1 max latency 0.09 ms (no stall).
- Churn (`SADD` with `SPOP`): 1.0 times `std`, max latency 3.5 ms.
- Memory: RSS 27.3 MiB (`absl` 30.0, `std` 33.5); `used_memory` 26.0 MiB (`absl` 23.8, `std` 27.1).

## Consequences

- One more dependency (`unordered-dense`, vcpkg).
- `SPOP` copies the member out before erasing it (erasing hashes the key), one string copy per pop.
- The vector and the bucket array grow by doubling: an amortised pause on a growing set (churn showed none above 3.5 ms).
- `ankerl` iterates the vector, so `SMEMBERS`, `SINTER` and the snapshot walk memory in order.
- `REDIS_SET_TABLE` keeps `std`, `absl`, `convert` and `dense` until the default is switched, then `absl` and `convert`
  are removed (they have no case `dense` does not cover).

## Open before Accepted

1. `used_memory` is 9 % above `absl` while RSS is 9 % below: confirm it is unused vector capacity, and decide whether
   `shrink_to_fit` or a growth factor below 2 is worth it.
2. Repeat the run: two rounds per scenario, and the gcc `absl` and `std` rows were unreliable.
3. Run the unit tests, the differential run and the append-only-file and snapshot tests with the default switched.
