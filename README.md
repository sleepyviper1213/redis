# redis

[![CI](https://github.com/sleepyviper1213/redis/actions/workflows/ci.yml/badge.svg)](https://github.com/sleepyviper1213/redis/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
![C++23](https://img.shields.io/badge/C%2B%2B-23-informational)

A Redis-compatible in-memory key-value server written from scratch in C++23.  
Point `redis-cli`, `redis-benchmark`, or any Redis client library at it — no client changes required.

On Linux CI runners it is level with real Redis on single-key writes and **11–27 % faster** on pipelined and random-key work, with both GCC and Clang. Numbers and method are under [Performance](#performance).

![Throughput relative to Redis 8.0.2](docs/images/perf_vs_redis.svg)

*Requests per second on Linux CI runners, Release build, Redis in the same job. Runner noise is large, so treat small gaps as ties. Full method and caveats are in the [Benchmark report](docs/evaluation/benchmark_report.md).*

```console
$ redis-cli -p 6379 SET greeting hello EX 60
OK
$ redis-cli -p 6379 TTL greeting
(integer) 60
```

## What it does

- **Speaks Redis** — Strings, lists, sets, hashes, key expiry, and pipelining  
  ([full command list](#supported-commands))
- **Keeps your data** — `SAVE` / `BGSAVE` snapshots and an optional append-only file, written so a crash never leaves a half-written file
- **Stays predictable** — One thread executes commands (like Redis), so there are no locks and every command is short and bounded
- **Is built defensively** — Bounded input, crash reporter, hardened builds, and a self-imposed sandbox on Linux

**Not implemented:** sorted sets, streams, pub/sub, transactions, replication, and multiple databases.  
Snapshots use this project’s own format (not Redis RDB).

## Build and run

**Requirements:** Linux or macOS, GCC 14+ or Clang 18+, CMake 3.28+, Ninja, and [vcpkg](https://learn.microsoft.com/vcpkg/get-started/get-started) with `VCPKG_ROOT` set.

```sh
git clone https://github.com/sleepyviper1213/redis.git && cd redis
cmake --workflow --preset x86_64-linux-gnu-gcc-relwithdebinfo      # build + unit tests
scripts/run.sh x86_64-linux-gnu-gcc-release -- --port 6379
```

On macOS use the `aarch64-apple-darwin-llvm` preset (requires Homebrew LLVM).  
Full list of presets, sanitizer/hardening defaults, and integration tests: [docs/build.md](docs/build.md).

## Supported commands

| Family  | Commands |
|---------|----------|
| **Strings** | `SET` (with `EX`/`PX`/`EXAT`/`PXAT`/`KEEPTTL`/`NX`/`XX`), `GET`, `INCR`, `DECR`, `INCRBY`, `DECRBY`, `MSET`, `MGET`, `APPEND`, `STRLEN` |
| **Keys**    | `DEL`, `EXISTS`, `KEYS`, `TYPE`, `EXPIRE`, `PEXPIRE`, `EXPIREAT`, `PEXPIREAT`, `PERSIST`, `TTL`, `PTTL`, `DBSIZE`, `FLUSHDB` |
| **Lists**   | `LPUSH`, `RPUSH`, `LPOP`, `RPOP`, `LLEN`, `LRANGE`, `LINDEX` |
| **Sets**    | `SADD`, `SREM`, `SCARD`, `SMEMBERS`, `SISMEMBER`, `SINTER`, `SPOP` |
| **Hashes**  | `HSET`, `HGET`, `HMGET`, `HDEL`, `HGETALL`, `HLEN`, `HEXISTS` |
| **Server**  | `PING`, `ECHO`, `SAVE`, `BGSAVE`, `LASTSAVE`, `CONFIG GET`, `CONFIG SET` |

## Server options

| Option | Default | Description |
|--------|---------|-------------|
| `--host`, `--port` | `127.0.0.1`, `6379` | Listen address (`REDIS_HOST`, `REDIS_PORT`) |
| `--io-threads` | `1` | Network I/O threads. Above 1, commands still run on a single dedicated thread (`REDIS_IO_THREADS`) |
| `--dump` | `dump.snap` | Snapshot file (`REDIS_DUMP_FILE`) |
| `--idle-timeout` | `0` (never) | Close idle clients after N seconds (`REDIS_IDLE_TIMEOUT`) |
| `--request-timeout` | `0` (never) | Close a client if a request is not fully answered within N seconds (`REDIS_REQUEST_TIMEOUT`) |
| `--appendonly` | off | Enable AOF; every command is written and replayed at startup (`REDIS_APPENDONLY`) |
| `--appendfsync` | `everysec` | AOF fsync policy: `always`, `everysec`, `no` (`REDIS_APPENDFSYNC`) |
| `--appenddir` | `appendonlydir` | Directory for AOF files (`REDIS_APPENDDIR`) |
| `--watchdog-ms` | `1000` | Warn when a single command has been running this long (`REDIS_WATCHDOG_MS`) |
| `--log-level` | `info` | `trace` … `critical`, or `off` (`REDIS_LOGLEVEL`) |
| `--log-file` | `redis_server.log` | Log file in addition to stderr (`REDIS_LOGFILE`) |
| `--config` | | Config file containing any of the above (`REDIS_CONFIG_FILE`) |

All options can also be set via the corresponding environment variables.

## Performance

Best of 2 rounds from the CI benchmark workflow (run 47279113646, branch `bench/no-hardening`, commit `fb1cbd4`): shared 4-CPU `ubuntu-24.04` runner, server on CPUs 0-1, 2 client threads on CPUs 2-3, Redis 8.0.2 as reference, Release build with LTO. Shared runners are noisy, so read gaps under about 5 % as ties.

| Scenario | GCC | Redis | | Clang | Redis | |
|----------|----:|------:|-|------:|------:|-|
| 50 clients, `SET` | 78,462 rps | 80,386 rps | 98 % | 100,100 rps | 104,112 rps | 96 % |
| 1 client, serial `SET` | 23,838 rps | 22,371 rps | +7 % | 39,968 rps | 38,052 rps | +5 % |
| Pipelined (`-P 16`) `SET` | **1,142,694 rps** | 1,031,859 rps | **+11 %** | **1,683,856 rps** | 1,523,229 rps | **+11 %** |
| `GET`, 2 M random keys, pipelined | **914,077 rps** | 761,615 rps | **+20 %** | **1,230,580 rps** | 969,110 rps | **+27 %** |
| `MSET`, 10 keys | **347,645 rps** | 145,127 rps | **+140 %** | **420,787 rps** | 169,895 rps | **+148 %** |
| `MGET`, 10 keys | **222,148 rps** | 173,641 rps | **+28 %** | **380,735 rps** | 185,770 rps | **+105 %** |

Release is built without hardening (`_FORTIFY_SOURCE`, library assertions, stack protector, trap-mode UBSan); with it, GCC reached only 58 % of Redis on pipelined `SET` and 65 % on random-key `GET`. Hardening is per build tree (`REDIS_HARDENING`, set in the presets); see [docs/build.md](docs/build.md). Absolute rates differ between runs because the runners differ, so only the gap to Redis in the same job means anything.

The large-value / random-key advantage comes mainly from zero-copy argument parsing (`string_view` into the read buffer) and writing replies directly into the output buffer. The keyspace uses `absl::flat_hash_map` by default (configurable to `boost::unordered_flat_map` or `std::unordered_map`).

Full methodology, caveats about shared-runner noise, and Apple Silicon numbers are in the [Benchmark and evaluation report](docs/evaluation/benchmark_report.md).

Quick check yourself:

```sh
redis-benchmark -p 6379 -q -P 16 \
  -t set,get,incr,lpush,rpush,lpop,rpop,sadd,hset,spop,mset
```

## Testing

- **Unit tests** — in-process (parser, keyspace, every command family, snapshot loading including corrupt files)
- **Integration tests** — start a real server and drive it through hiredis

All tests use Catch2 in BDD style and run in random order.

## Documentation

| Document | Standard | Contents |
|----------|----------|----------|
| [Software requirements specification](docs/analysis/software_requirement_specification.md) | IEEE 830-1998 | Functional & non-functional requirements |
| [Use case descriptions](docs/analysis/use_cases/README.md) | — | 19 use cases |
| [Software design description](docs/design/software_design_document.md) | IEEE 1016-2009 | Architecture, data structures, concurrency, persistence |
| [Master test plan and report](docs/test/test_plan_and_report.md) | IEEE 829-2008 | Strategy, traceability, results |
| [User and installation guide](docs/user/user_guide.md) | ISO/IEC/IEEE 26514 | Build, run, configure, troubleshooting |
| [Benchmark report](docs/evaluation/benchmark_report.md) | — | Full performance comparison with Redis |
| [Feature docs](docs/features/README.md) | — | Per-feature design and test plans |
| [Build presets & safety defaults](docs/build.md) | — | CI presets, sanitizers, hardening, LTO |
| [Directory layout](docs/directory_layout.md) | — | Module map and request path |
| [Design diagrams (PlantUML)](docs/analysis/diagrams/) | UML | Use-case, component, sequence, etc. |

## License

MIT. See [LICENSE](LICENSE).
