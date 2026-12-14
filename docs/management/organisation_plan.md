# Project Organisation Plan

**Origin:** comparison with mp-units' project layout. Three items, in order.
Docs and test plans first, code after.

## 1. Enforce layering (`server → common → core`)

Per-component targets already exist (`redis::core`, `redis::common`,
`redis::server_lib`) and link strictly downward. The gap: include paths are
rooted at `src/`, so a `core/` file can still `#include "server/..."` and
compile, because every target sees the whole `src/` tree.

- **Change:** add `scripts/ci/check_layering.sh` (grep `#include "<module>/` per
  directory against the allowed set: core → none, common → core, server →
  common + core, app → any). Run it in the `ci.yml` job that already runs
  `check_platform_code.sh`.
- **Test plan:** introduce a deliberate upward include on a scratch branch and
  confirm the check fails; confirm it passes on `main`.
- **Not doing:** per-target include directories (large churn, same guarantee).

## 2. Docs CI (done: `scripts/ci/check_docs.py`, `docs.yml`)

A `docs.yml` workflow, path-filtered to `docs/**`, `README.md`, `CHANGELOG.md`:

1. Relative-link check across all Markdown (no network).
2. ID check: every `TC-`/`DX-`/`LI-`/`AC-` ID referenced in `docs/` is defined
   exactly once, and every `TC-` ID in `test/` is documented.
3. Fails on an unlisted file in `docs/features/` (index completeness).

- **Test plan:** break a link, duplicate an ID and orphan a file on a scratch
  branch; each must fail its own step.

## 3. Group `scripts/` (done)

Move to `scripts/{ci,bench,profile,test,dev}/`; keep `scripts/common.sh` at the
top. Proposed mapping:

| Folder     | Files |
|------------|-------|
| `test/`    | test_server.sh, test_expiry_server.sh, stress_server.sh, diff_server.sh, diff_test.py, fuzz.sh |
| `bench/`   | bench_server.sh, bench_memory.sh |
| `profile/` | profile_server.sh, profile_server_linux.sh, symbolize.sh |
| `ci/`      | bootstrap_vcpkg.sh, check_platform_code.sh, check_layering.sh, check_docs.py, docs_known_problems.txt |
| `dev/`     | run.sh, next_id.sh |

References to update: `.github/workflows/{ci,bench,profile}.yml`,
`docs/build.md`, `docs/design/patterns.md`, `cmake/toolchains/detail/vcpkg-port-flags.cmake`
(comment), and `source scripts/common.sh` paths inside the moved scripts.
Use `git mv` so history follows.

- **Test plan:** grep for stale `scripts/<old name>` after the move; run each
  script's `--help`/dry path locally on Windows where possible; Linux and macOS
  verified by a `test/` branch CI run.

## Order and PRs

Three small PRs: 1 (layering check), 2 (docs CI), 3 (scripts move, last since
it touches the most files and the other two add scripts/workflows).

## 4. Diataxis entry point (done)

The user guide already holds a tutorial (§3), how-to tasks (§4), reference (§5)
and troubleshooting (§6); design docs and ADRs are the explanation. The gap was
navigation: `docs/README.md` lists documents by lifecycle standard only. Added a
"Find what you need" table at its top, by reader goal. No files moved.
