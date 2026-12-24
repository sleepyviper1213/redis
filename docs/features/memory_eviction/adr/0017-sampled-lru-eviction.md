# ADR-0017: Sampled LRU for memory eviction

- **Status:** Proposed
- **Date:** 2026-12-14
- **Requirements:** FR-025
- **Source:** `docs/features/memory_eviction/`

## Context

With `maxmemory` set, the server must pick keys to remove. The keyspace is a flat hash map with a 16-byte value
slot per key; memory per key is the thing being limited.

## Decision

Approximate LRU by sampling, as Redis does: each object stores a 24-bit idle clock; to evict, sample
`maxmemory-samples` keys (default 5), merge them into a pool of 16 best candidates, and remove the one idle longest.

## Alternatives considered

- **Exact LRU (a list ordered by use, plus a map to nodes):** exact, O(1), but costs a list node and a copy of
  the key per key (at least 40 bytes more on a 48-byte slot), and every read relinks a node. That defeats the limit
  it is meant to enforce. An exact cache container suits small caches, not the keyspace.
- **Random eviction:** no per-key cost, but it evicts hot keys as readily as cold ones.

## Consequences

- Three bytes of every object are taken for the clock (see the open question in [design.md](../design.md)).
- Eviction quality depends on `maxmemory-samples`; hit rate is measured against exact LRU in TC-371.
- The clock wraps after about 194 days; an idle time is computed modulo 2^24 seconds, so a key idle longer looks
  recently used. Redis accepts the same.
