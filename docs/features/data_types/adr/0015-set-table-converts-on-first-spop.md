# ADR-0015: Sets use a flat hash table and convert to the node-based table on their first `SPOP`

- **Status:** Superseded by [ADR-0016](0016-sets-use-dense-table.md). C1 is measured (see Result below): three criteria met, the converting pop missed; run 46842609366 showed the same stall (150 ms clang, 104 ms gcc).
- **Date:** 2026-12-02
- **Requirements:** FR-004, NFR-001
- **Issue / PR:** #55 (spike)

## Context

`Set` is a `std::unordered_set<String>`: one heap node per member. The [flat hash set
experiment](../flat_hash_set_experiment.md) built the same type on `absl::flat_hash_set` (`REDIS_SET_TABLE=absl`) and
measured it in one CI job against the node-based table and Redis 8.0.2:

| | `std` (today) | `absl` |
|---|---|---|
| `SINTER`, two sets of about 190,000 members | 1.1 times Redis | 2.7 to 2.8 times `std` (clang, gcc) |
| Memory the two sets add | 27.1 MiB `used_memory` | 23.8 MiB (about 12 % lower) |
| `SPOP`, one member, set of about 360,000 | 0.03 ms, level with Redis | 0.7 ms, about 20 times slower |

`SPOP` is slow on the flat table because it has no way to pick a random occupied slot: the slot array is private, so
a random member costs a walk from `begin()`, O(n). The `std` table picks a random bucket in O(1). By the rule written
before the run, `absl` does not become the default while `SPOP` is that slow.

## Decision

A set starts on the flat table. The first time `SPOP` is called on it, the set is copied once into the node-based
table and stays there. Sets that are never popped keep the flat table's intersection speed and memory; sets that are
popped pay one O(n) conversion and then the `std` cost per pop.

This is **Proposed**, not Accepted: it rests on a guess that a set which is popped is seldom also intersected, and
on the cost of the converting pop. Both are measured first (TC-345, TC-346). If either fails, this ADR is marked
Superseded and the default stays `std`.

## Alternatives considered

- **Keep `std` only (today).** Safe, and level with Redis, but leaves a 2.7 times `SINTER` gain and about 12 % of set
  memory on the table.
- **Flat table only, `SPOP` walks to a random index (option A of the experiment).** Uniform and simple, but about 20
  times slower per pop; one `SPOP` loop over a large set becomes a latency problem.
- **Both tables per set, always (C2).** O(1) `SPOP` and fast `SINTER`, but doubles memory and every `SADD` and `SREM`:
  gives up the memory gain.
- **A dense vector of members plus a flat table of indices (C3).** O(1) uniform `SPOP` by swapping the last member in,
  but every probe then needs a second dependent read (the index, then the string to compare), which may give back
  much of the `SINTER` gain. The next thing to try if conversion turns out to be common on sets that are also
  intersected.
- **First member after a random slot (C4).** O(1), but not uniform: members after a long run of empty slots are
  favoured. Redis's `SPOP` is random; this changes what the command promises.

## Consequences

- `Set` stops being one alias. It becomes a type with two representations (a wrapper or `std::variant`) with the
  common operations the commands use: insert, erase, `contains`, `size`, iteration. `SADD`, `SREM`, `SMEMBERS`,
  `SISMEMBER`, `SINTER`, `SPOP`, the snapshot writer and loader, and the append-only-file replay all go through it.
- The conversion is a stop-the-world O(n) on the single command thread (ADR-0001): a first `SPOP` on a million-member
  set blocks every client for the copy. The first pop's latency must be measured and, if it is too long, bounded.
- A converted set stays node-based; it never converts back, so a set popped once then intersected for the rest of its
  life gets no benefit. If that case is common, C3 replaces this decision.
- `SINTER` across one flat and one node-based set must work and is covered in TC-345.
- The build option `REDIS_SET_TABLE` is replaced by the behaviour above or removed with it.
- The append-only file is unaffected: `SPOP` is already logged as `SREM` of the members taken, so a replay builds
  flat sets and converts only if it replays a `SPOP`, which it never does.

## Plan before any code

1. File a spike issue with the question and the pass criteria below.
2. Add TC-345 and TC-346 to the [test plan](../test_plan.md) (done with this ADR).
3. Build the wrapper behind `REDIS_SET_TABLE=convert`, keeping `std` and `absl` as they are, so all three are
   compared in one Benchmark job.
4. Run the `gcc-set-table` and `clang-set-table` jobs, with the first, converting pop reported on its own.

**Pass criteria, written before the run.** `sinter` on a never-popped set stays within 5 % of the `absl` figure
(2.7 times `std`); `spop` after the conversion is within 2 times of `std` per pop; the converting first pop on a set
of about 360,000 members takes under 50 ms; memory of a never-popped set is not above the `absl` figure. Any miss:
mark this ADR Superseded and keep `std`.

## Result (run 46808032627, commit `a03bd28`)

Details in the [experiment](../flat_hash_set_experiment.md#option-c1-measured-redis_set_tableconvert-benchmark-run-46808032627-commit-a03bd28-2026-12-02).

| Criterion | Result |
|---|---|
| `sinter` within 5 % of `absl` | Met (clang -0.4 %, gcc about +5 %) |
| `spop` after conversion within 2 times of `std` | Met (about 1.0 times) |
| Converting first pop under 50 ms | **Missed: 82 ms (clang), 161 ms (gcc)** |
| Memory not above `absl` | Met (equal) |

The converting pop is one stall of about 0.2 to 0.45 µs per member on the single command thread. Two ways forward, to
be chosen: **(a)** supersede this ADR and keep `std`; **(b)** bound the work per command by moving a few thousand members
per `SPOP` until the set is converted, which needs `SPOP` to pick uniformly across two tables during the move and a new
criterion for the worst pause. The pass criteria are not relaxed after seeing the number.
