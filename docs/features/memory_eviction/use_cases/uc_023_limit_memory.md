# Use Case: Limit Memory

## Use Case ID

UC-023

## Description

The operator caps the memory the keyspace may use and chooses what the server does at the cap.

## Primary Actor

Operator

## Preconditions

* The server is started with `--maxmemory <bytes>`, and optionally `--maxmemory-policy <policy>` and
  `--maxmemory-samples <n>`

## Postconditions

* Writes that grow the keyspace past the cap are handled by the policy (UC-024)
* `INFO` reports the limit, the policy and the number of evicted keys

## Flow of Events

| Step | Actor    | Description                                                      |
|------|----------|------------------------------------------------------------------|
| 1    | Operator | Starts the server with the options (or sets them with `CONFIG SET` when allowed) |
| 2    | Server   | Validates them; refuses to start on a bad policy name or a samples count of 0   |
| 3    | Operator | Runs `INFO memory` and `INFO stats`                              |
| 4    | Server   | Replies with `used_memory`, `maxmemory`, `maxmemory_policy`, `evicted_keys`      |

## Alternate Flows

### A1: No limit

* `--maxmemory 0` (the default): nothing is evicted and no write is refused

### A2: Unknown policy

* The server prints the accepted names and exits non-zero

## Acceptance Criteria

* **AC-12**: Given the server started without `--maxmemory` (or with 0), when clients write without bound, then no key is evicted and no command is refused, whatever the policy.
* **AC-17**: Given a limit, a policy and some evictions, when the operator runs `INFO`, then `maxmemory`, `maxmemory_policy` and `evicted_keys` are shown, and `CONFIG GET maxmemory*` returns the same settings. With the AOF on, each eviction is logged as a `DEL` and a replay evicts nothing.

## Related Functional Requirements

FR-025, FR-013, FR-007

## Related Nonfunctional Requirements

NFR-001: with no limit set, the cost on the hot path is one comparison of a cached flag
