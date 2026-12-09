# Feature: Connection

| Item         | Value |
|--------------|-------|
| Feature ID   | FEAT-CONNECTION |
| Status       | Implemented; documented retroactively |
| Requirements | FR-008, FR-009, FR-014 (defined in the [SRS](../../analysis/software_requirement_specification.md); not repeated here) |
| Issue / epic | TODO |

Accepting TCP clients, the RESP protocol, limits per client.

## Use cases

| Use case | Actor | Commands / trigger | Requirements |
|----------|-------|--------------------|--------------|
| [UC-005 Client connection ping-pong](use_cases/uc_005_ping.md) | Client | `PING`, `ECHO` | FR-007, FR-014 |
| [UC-006 Connect over TCP](use_cases/uc_006_connect.md) | Client | TCP connect, RESP2 or inline requests | FR-008, FR-009, FR-014 |

## Diagrams

* Connection lifecycle: [state_connection_lifecycle.puml](diagrams/state_connection_lifecycle.puml)
* `PING` and connection limits: [sequence_connection_ping_pong.puml](diagrams/sequence_connection_ping_pong.puml)
* Client-server interaction: [sequence_client_server_interaction.puml](diagrams/sequence_client_server_interaction.puml)
* Threads and processes: [concurrency_threads.puml](diagrams/concurrency_threads.puml)
* One request, then shutdown, with several I/O threads: [sequence_threads_request_and_shutdown.puml](diagrams/sequence_threads_request_and_shutdown.puml)
* Network module structure and ownership: [component_net_modules.puml](diagrams/component_net_modules.puml)
* Accept loop, backoff and admission: [sequence_accept_and_admission.puml](diagrams/sequence_accept_and_admission.puml)
* One session round (read, parse, execute, write, limits): [activity_session_round.puml](diagrams/activity_session_round.puml)
* Stop and drain of the listener and sessions: [sequence_net_shutdown.puml](diagrams/sequence_net_shutdown.puml)

## Documents in this folder

| Document | Content |
|----------|---------|
| [test_plan.md](test_plan.md) | Test scenarios `TC-nn` |
| [traceability.md](traceability.md) | Use cases to requirements, scenarios and tests |
| [design.md](design.md) | Design choices `DX-n`, code map, open questions |
| [net_internals.md](net_internals.md) | How `src/server/net/` is built: threads and strands, accept, session round, errors, stop |
| [io_uring_experiment.md](io_uring_experiment.md) | Profile a request's cost, then try Asio's io_uring backend (TC-298) |
| [macos_throughput_experiment.md](macos_throughput_experiment.md) | Where a request goes on macOS; the kqueue read path and the reply fast path (TC-349; TC-350 dropped) |
| [adr/](adr/) | Decisions: ADR-0001 to 0003 |
