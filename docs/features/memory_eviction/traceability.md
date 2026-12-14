# Memory Eviction: Traceability

| Criteria | Use case | FR | NFR | Scenarios | Unit | Integration | Differential | Diagram |
|----------|----------|----|-----|-----------|------|-------------|--------------|---------|
| AC-12 | UC-023 | FR-025 | NFR-001 | TC-359, TC-375 | `maxmemory` | | | |
| AC-13 | UC-024 | FR-025 | | TC-360, TC-361 | `maxmemory` | | | [activity_eviction](diagrams/activity_eviction.puml) |
| AC-14 | UC-024 | FR-025 | | TC-362, TC-363, TC-371 | `maxmemory`, `eviction` | | | [activity_eviction](diagrams/activity_eviction.puml) |
| AC-15 | UC-024 | FR-025, FR-006 | | TC-364, TC-365 | `maxmemory`, `eviction` | | | [activity_eviction](diagrams/activity_eviction.puml) |
| AC-16 | UC-024 | FR-025 | | TC-366, TC-367, TC-368 | `eviction` | | | [activity_eviction](diagrams/activity_eviction.puml) |
| AC-17 | UC-023 | FR-025, FR-007, FR-011 | | TC-369, TC-370 | `maxmemory`, `aof` | | | |

TC-372 covers UC-023 alternate flow A2 (no acceptance criterion).

## Non-functional requirements and how each is checked

| ID | Quality | Verification |
|----|---------|--------------|
| NFR-001 | Performance | `redis-benchmark` with `maxmemory` 0 against the previous release: no regression; with a limit, throughput reported (FR-019) |
| NFR-010 | Expiry correctness | `volatile-lru` leaves deadlines untouched (TC-364) |

## Design choices to requirements

| Choice | Requirements |
|--------|--------------|
| DX-101 to DX-102 | FR-025, FR-013 |
| DX-103 to DX-105, DX-109, DX-110 | FR-025 (ADR-0017) |
| DX-106, DX-111 | FR-025 |
| DX-107 | FR-025, FR-011, FR-012 |
| DX-108 | FR-025, FR-007 |
