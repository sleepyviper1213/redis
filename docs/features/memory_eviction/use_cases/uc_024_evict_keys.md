# Use Case: Evict Keys Under Memory Pressure

## Use Case ID

UC-024

## Description

When a command that could grow the keyspace arrives while `used_memory` is above `maxmemory`, the server removes
keys by the policy until it is under the limit, or refuses the command.

## Primary Actor

Server

## Preconditions

* `maxmemory` is greater than 0 and `used_memory` is above it

## Postconditions

* Either `used_memory` is at or below the limit and the command ran, or the command did nothing and the client got `-OOM ...`

## Flow of Events

| Step | Actor  | Description                                                                 |
|------|--------|-----------------------------------------------------------------------------|
| 1    | Client | Sends a command flagged `uses_memory` (`SET`, `LPUSH`, ...)                 |
| 2    | Server | Finds `used_memory > maxmemory`                                             |
| 3    | Server | Samples keys allowed by the policy; removes the one idle longest            |
| 4    | Server | Counts `evicted_keys`, logs a `DEL` to the AOF; repeats from step 2 until under the limit |
| 5    | Server | Runs the command                                                            |

## Alternate Flows

### A1: `noeviction`

* The server removes nothing and replies `-OOM command not allowed when used memory > 'maxmemory'.` Reads, `DEL`, `EXPIRE`, `PERSIST` and other commands that do not grow the keyspace still run.

### A2: Nothing can be evicted

* `volatile-lru` with no key that has a deadline, or an empty keyspace: as A1

## Acceptance Criteria

* **AC-13**: Given `noeviction` and `used_memory` above the limit, when a client sends `SET`, then it gets `-OOM ...` and the key is not stored; `GET`, `DEL` and `EXPIRE` still work.
* **AC-14**: Given `allkeys-lru` and a limit, when writes push `used_memory` over it, then keys are evicted until under it, `evicted_keys` rises by the number removed, and the written key exists. A key read just before is kept in more runs than a key left idle (TC-371).
* **AC-15**: Given `volatile-lru`, when over the limit, then only keys with a deadline are evicted; with none, the write gets `-OOM ...`.
* **AC-16**: Given `maxmemory-samples` N, when one key is evicted, then it is the one idle longest among N sampled keys (or the pool), never a key outside the sample.

## Related Functional Requirements

FR-025, FR-006

## Related Nonfunctional Requirements

NFR-001, NFR-010

## Notes

Eviction runs on the keyspace thread before the command, so a command is applied entirely or not at all
(see [ADR-0001](../../connection/adr/0001-single-threaded-command-executor.md)).
