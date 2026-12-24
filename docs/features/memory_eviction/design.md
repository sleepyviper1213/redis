# Memory Eviction: Design Choices

Choices specific to this feature. System-wide design stays in the SDD; the real trade-off is in
[ADR-0017](adr/0017-sampled-lru-eviction.md).

| #      | Choice | Why | Where recorded |
|--------|--------|-----|----------------|
| DX-101 | Three policies: `noeviction` (default), `allkeys-lru`, `volatile-lru`. `volatile-lru` considers only keys with a deadline. | The smallest set that covers "refuse", "cache" and "cache with pinned keys". Others can be added behind the same enum. | FR-025 |
| DX-102 | Options `--maxmemory <bytes>` (0 = no limit, the default), `--maxmemory-policy`, `--maxmemory-samples` (default 5), each with a `REDIS_*` variable. `CONFIG GET` reads them; `CONFIG SET` changes them only under `--enable-config-set`. | Matches FR-013 (every option on the command line, file or environment) and Redis names. | FR-013, FR-025 |
| DX-103 | Eviction is sampled LRU: pick `maxmemory-samples` random candidate keys, evict the one idle longest. | Exact LRU needs a list node and a second key copy per key; sampling needs only a timestamp per key. | ADR-0017 |
| DX-104 | Each object carries a 24-bit access clock in whole seconds, stamped on every lookup and store of the key while tracking is on (any policy but `noeviction`). The database's clock is advanced by housekeeping every 100 ms (seconds since start), so a lookup reads no clock. | The cost of tracking is one 3-byte store on a hit, paid only when eviction can happen. | ADR-0017 |
| DX-105 | An eviction pool of 16 candidates carries the best ones from earlier samples into the next round, as Redis does. | Raises quality at small `maxmemory-samples` for little extra work. | ADR-0017 |
| DX-106 | The check runs in the dispatcher before a command flagged `uses_memory` (a `CommandInfo` flag apart from `is_write`, Redis' `denyoom`: `SET`, `MSET`, `APPEND`, `INCR`/`DECR` and their `BY` forms, `LPUSH`, `RPUSH`, `SADD`, `HSET`; not `DEL`, `EXPIRE`, `PERSIST`, the pops or `FLUSHDB`). While `used_memory > maxmemory`, evict one key and re-check; when nothing can be evicted, reply `-OOM command not allowed when used memory > 'maxmemory'.` and run nothing. As in Redis, the check is before the command, so a write may leave the keyspace one command over the limit. | Evicting before the command, on the keyspace thread, keeps it atomic; a refused command changes nothing. | ADR-0001, FR-025 |
| DX-107 | An eviction counts in `evicted_keys` and is logged to the AOF as a `DEL`, as expired keys are. Eviction is off while replaying the AOF or loading a snapshot, and in the forked saving child. | A replay must not depend on memory at the time it runs; it must reach the keyspace the log recorded. | FR-011, FR-012, [key_expiry](../key_expiry/design.md) |
| DX-108 | `used_memory` is the allocator's byte count already reported by `INFO` (`CountingAllocator::bytes_in_use()` or jemalloc's equivalent). `INFO memory` adds `maxmemory` and `maxmemory_policy`; `INFO stats` adds `evicted_keys`. | One number, already cheap to read (a relaxed atomic load). | LI-09 |

| DX-109 | The access clock takes three bytes at the front of both object layouts (after the type and size bytes), so `EMBEDDED_CAPACITY` drops from 14 to 11 bytes. Strings of 12 to 14 bytes now go to the heap. | The embedded layout had no spare byte; the heap layout has six bytes of padding but the clock must sit in the common initial sequence to be read without knowing the layout. Redis' robj carries the same 24 bits. | ADR-0017, [data_types](../data_types/design.md) |
| DX-110 | A sample is the next `maxmemory-samples` entries of the table (all keys, or keys with a deadline) after a remembered key, the "hand", in the table's own order; the hand moves on each call. | The flat hash maps have no bucket interface to pick a random slot. Table order is hash order, so consecutive entries are unrelated keys, and the hand covers every key in turn with no bias towards keys after empty slots. | ADR-0017 |
| DX-111 | At most 1000 evictions per command. If the keyspace is still over the limit after them, the command runs and the next one carries on. | A large cut of `maxmemory` by `CONFIG SET` must not stall every client behind one command; Redis bounds its eviction loop by time for the same reason. | FR-025 |

## Code map

| Area | What it holds |
|------|---------------|
| `src/common/store/detail/basic_object.hpp` | The access clock: `lru_clock()`, `set_lru_clock()` |
| `src/common/store/detail/basic_database.hpp` | `track_lru()`, `set_lru()`, `idle()`, `evict_one()`, the hands and the pool, `evicted_keys()` |
| `src/server/memory_limit_settings.hpp` | `MaxMemoryPolicy` and its names, `MemoryLimitSettings` |
| `src/server/memory_limit.hpp` | `MemoryLimit::make_room()`: the eviction loop |
| `src/server/commands/command.hpp`, `handler.cpp` | `CommandInfo::uses_memory`, `CommandContext::memory`; the check before dispatch |
| `src/server/commands/server.cpp` | `INFO` fields; `CONFIG GET` and `CONFIG SET` for the three settings |
| `src/server/services.hpp`, `redis_server.cpp` | The limit's owner; housekeeping advances the access clock |
| `src/app/setup_cli_options.cpp`, `main.cpp` | The options |

Evicted keys reach the AOF through the list `track_expired()` already keeps for expired keys, so `log_expired()` writes
a `DEL` for both.

## Settled questions

* **Where the clock lives**: DX-109.
* **How to sample**: DX-110.
* **A bound per command**: DX-111.

## Follow-ups

* Lookups stamp the clock even while a forked child saves, which dirties pages the child shares. Redis skips the
  update then; doing so needs the database to know a child is running.
* `--maxmemory` takes bytes only; Redis also accepts `100mb` and the like.
* A candidate pooled long ago keeps the clock it had when sampled until it is chosen; it is then re-read, so a key
  used since is not evicted for its old clock.
