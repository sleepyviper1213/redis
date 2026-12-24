# Feature: Memory Limit and Eviction

| Item         | Value |
|--------------|-------|
| Feature ID   | FEAT-MEM |
| Status       | Implemented (TC-372 not automated) |
| Requirements | FR-025 (defined in the [SRS](../../analysis/software_requirement_specification.md#33-functional-requirements); not repeated here) |
| Issue / epic | to be filed; label `feat:memory_eviction` |

An operator can cap the memory the keyspace uses. Past the cap, the server removes keys that were used least
recently, chosen by sampling as Redis does (ADR-0017), or refuses writes that would grow the keyspace.
Reads and commands that free memory keep working.

## Documents in this folder

| Document | Contents |
|----------|----------|
| [use_cases/](use_cases/) | UC-023, UC-024 and their acceptance criteria (AC-nn), Given / When / Then |
| [design.md](design.md) | Design choices DX-101 to DX-108, code map, open questions |
| [adr/](adr/) | ADR-0017: sampled LRU instead of exact LRU |
| [test_plan.md](test_plan.md) | Test scenarios TC-359 to TC-372, TC-375 |
| [benchmark.md](benchmark.md) | What eviction support costs in throughput (TC-375) |
| [traceability.md](traceability.md) | AC, use case, requirement, test |
| [diagrams/](diagrams/) | The eviction loop |

## Use cases

| Use case | Actor | Acceptance criteria | What it specifies |
|----------|-------|---------------------|-------------------|
| [UC-023 Limit memory](use_cases/uc_023_limit_memory.md) | Operator | AC-12, 13, 17 | `--maxmemory`, `--maxmemory-policy`, `--maxmemory-samples`; `INFO` shows the limit and the evictions |
| [UC-024 Evict keys under memory pressure](use_cases/uc_024_evict_keys.md) | Server | AC-14, 15, 16 | Before a write, evict by policy until under the limit, or refuse with `OOM` |

## Constraints and known limits

* **LI-09**: `used_memory` counts the keyspace only (the counting or jemalloc allocator). Client buffers, the
  command table and the AOF buffer are not counted, so the process uses more than `maxmemory`. Redis counts client
  buffers; this server does not (yet).
* Sampled LRU is approximate by design: the evicted key is the oldest of a small sample, not the oldest overall.
* Policies not planned: `*-lfu`, `*-random`, `volatile-ttl`.
