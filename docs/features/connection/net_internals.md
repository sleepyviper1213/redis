# Network Module: Internals

How `src/server/net/` is built. The behaviour a client sees (limits, errors, pipelining) is in
[README.md](README.md), [design.md](design.md) (DX-34 to DX-44, DX-81, DX-89) and the use cases; this
document is for someone changing the code. The module is not a feature of its own: it is the
implementation of FEAT-CONNECTION.

## 1. Layout

| Path | Role |
|------|------|
| `listener.hpp/.cpp`, `detail/listener_impl.tpp` | `BasicListener<A>`: the acceptor, the accept loop's entry, stop and drain. `Listener` is the one instantiation (`tcp::acceptor`); a test may inject its own acceptor |
| `detail/accept_loop.*` | The accept loop, once, over erased senders (`AcceptSource`), so its deduced sender types are not rebuilt per acceptor |
| `detail/sessions.hpp` | The running sessions: a `counting_scope` that owns each session until it ends |
| `detail/session.*` | One client: the sender chain of a round, timers, I/O |
| `detail/conversation.*` | The session's decisions without I/O (ADR-0012) |
| `detail/pipeline.*` | Cutting requests out of the bytes and running a batch |
| `detail/admission.*` | The `--maxclients` rejection message |
| `detail/close_socket_on_stop.*` | Closes the socket when a stop is requested |
| `detail/asio_context.hpp`, `timer_scheduler.hpp`, `io_config.hpp` | Asio as a stdexec scheduler, timers as a scheduler, Asio tuning |
| `executor.*` | The keyspace thread |
| `guard.*`, `net_limits.hpp` | `NetGuard`, `Violation`, `NetLimits` |
| `net_error.*` | `ListenKind`, `ConnectionKind`, how a failure is reported |

Diagram: [component_net_modules.puml](diagrams/component_net_modules.puml).

## 2. Threads and strands

* `--io-threads N` threads run one Asio executor. With `N > 1` the acceptor has a strand and **every
  accepted client gets a strand of its own** (made per accept, which is what makes it per client);
  with `N = 1` strands are left out, since they cost a lock and a queue hop per completion.
* Reading, parsing and writing run on the session's strand. Only executing a batch moves to the
  `Executor`'s single thread and returns to the strand afterwards; inline (`N = 1`) nothing hops.
* The keyspace is touched only on that thread, so a command needs no lock. The price is that one
  long batch holds every other session's execution (see design.md, open questions).
* `BasicListener::stop()` and `Sessions::stop()` may be called from any thread; they post to the
  right strand themselves.

Diagram: [concurrency_threads.puml](diagrams/concurrency_threads.puml).

## 3. Accepting

[sequence_accept_and_admission.puml](diagrams/sequence_accept_and_admission.puml)

* `accept_loop` is a coroutine (ADR-0003): it runs once per accept, not per request. It repeats
  `retry(accept_one, after_failure)` while the acceptor is open.
* A failed accept is logged (`AcceptFailed`, not if the acceptor was closed) and waited out with
  `backoff_delay(100 ms, 1 s, n)` (DX-89). A served client resets `n`.
* The accepted socket goes to `Sessions::serve`, which spawns the session into the counting scope
  and returns at once: the loop never waits for a session.
* Admission happens in `Session::serve`, not in the loop: `NetGuard::admit()` gives a `Ticket`, held
  by the session, and the slot is freed when the session ends. Over `--maxclients` the client gets
  `-ERR max number of clients reached` by one non-blocking write, `TooManyClients` is counted, the
  socket is dropped (DX-42).

## 4. A session round

[activity_session_round.puml](diagrams/activity_session_round.puml), states in
[state_connection_lifecycle.puml](diagrams/state_connection_lifecycle.puml).

* `Session::run()` is a coroutine too, only to loop `while (!co_await round_chain())`; one frame per
  session, none per round. `round_chain()` is `read | ingest | respond`, as senders.
* **Read**: with epoll, one `async_read_some` (Asio's speculative `recv` is switched off by
  `io_config`, which saves a syscall per request); elsewhere `async_wait` then `read_some`. Raced
  against `--idle-timeout` with `time_limited`.
* **Ingest** (`Conversation::ingest_read_bytes`): append, check the query buffer limit; threaded
  sessions parse here, on the strand, so other sessions parse while this batch executes.
* **Respond**: execute, then write, raced against `--request-timeout`. `write_some` first; only what
  the socket did not take goes through `async_write`. A client with no complete request yet gets no
  reply.
* **Batch** (`pipeline.cpp`): `cut_requests` is real-time safe (no allocation or blocking; checked
  by RealtimeSanitizer); the batch prefetches keys once the table is large; `execute_batch` stops
  early past the output limit; `aof->after_batch()` runs before any reply leaves, so a reply never
  acknowledges what is not in the file.
* **Ownership of the buffers**: `pending_` holds unparsed bytes; a parsed batch only views into it,
  so the consumed prefix is erased once per batch (`drop_consumed`), after the batch has run.

## 5. Where decisions live

`Conversation` has no socket and no clock: it is fed byte counts and answers "run something?", and
it owns `is_over()`. `Session` does the I/O and the scheduling and applies what the conversation
said. A new limit or a new way to end a connection goes in `Conversation` first, with a unit test
from strings (TC-278 to TC-290).

## 6. Errors

* Every failure is a `Failure<ConnectionKind>` (or `ListenKind` at start). `report_for` decides how
  a failed read or write is told: the client leaving is debug, a failure after the server closed
  the socket is debug, anything else is an error.
* Isolation: a session's failure ends that session (`FailPolicy::Isolate`); the accept loop's own
  failure is `FailFast` and the caller ends the server (DX-44).
* Protocol errors are not exceptions: the parser returns them, the pipeline writes
  `ERR Protocol error: ...` after the replies already produced, and the connection closes.

## 7. Stop and drain

[sequence_net_shutdown.puml](diagrams/sequence_net_shutdown.puml)

1. `stop()` posts "close the acceptor" to the acceptor's strand and requests stop on the scope.
2. Each session's stop callback (`CloseSocketOnStop`) **closes** the socket on its strand, instead of
   only cancelling: on Windows a cancelled send to a peer that is not reading never completes, and
   draining would wait forever.
3. `drained()` completes when every session is gone. The listener must be drained before it is
   destroyed.
4. Then `Executor::stop()` waits for queued batches, and only then may the caller touch the keyspace
   (never from the keyspace thread: it would wait for itself).

## 8. Where to look when

| Question | Start at |
|----------|----------|
| A client is dropped and the log says nothing | `Session::fail_io`, `report_for` (`net_error.cpp`) |
| New per-client limit | `NetGuard::Violation`, `Conversation` |
| Accept failures spin or stall | `accept_loop.cpp`, DX-89 |
| Shutdown hangs | `CloseSocketOnStop`, `Sessions::drained`, `Executor::stop` |
| Throughput | `Session::receive`, `io_config.hpp`, [io_uring_experiment.md](io_uring_experiment.md) |
