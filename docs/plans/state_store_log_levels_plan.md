# State Stores Log a Routine Save at `debug` and Missing Nodes as One `warn`

**Status: Done (2026-12-25), released in v1.7.2.** Approved as written, so D1 to D4 stood. See Outcome.

Closes [flywheel-dag#139](https://github.com/tomlin256/flywheel-dag/issues/139).

## Problem

`JsonFileStateStore::save()` writes one `info` line for every successful save. A process that calls
`Engine::saveState()` on a timer writes it once per period for ever, and the lines bury the ones that report an
event. Both stores also write one `warn` per node that the snapshot does not hold, so a snapshot taken before a
graph gained N stateful nodes gives N warnings at the next start, although the JSON store's summary line already
reports `restored M/N`.

Read at `f50b741`, the library's log sites are:

| Site | Now |
|---|---|
| `JsonFileStateStore::save()`: `saved {} nodes to '{}'` | `info`, once per save |
| `JsonFileStateStore::restore()`: `restored {}/{} nodes from '{}'` | `info`, once per restore |
| `JsonFileStateStore::restore()`: `no saved state for node '{}' — starting cold` | `warn`, once per missing node |
| `InMemoryStateStore::restore()`: `no saved state for node '{}'` | `warn`, once per missing node |
| `CycleSeqLock`: `interrupted by a cycle {} times in a row` | `warn` |
| `Engine::checkOrphans`: `stateful node '{}' is not reachable from a registered output` | `warn`, once per orphan |

No test asserts on a state store's log line today.

## The fix

One rule for the library's levels: `info` for something that happens once or rarely and that an operator wants to
see, `warn` for something wrong that the process survives, `debug` for routine success and for per-item detail
under a summary.

| Site | After |
|---|---|
| `JsonFileStateStore::save()`: `saved {} nodes to '{}'` | `debug` |
| `JsonFileStateStore::restore()`: `restored {}/{} nodes from '{}'` | `info`, unchanged |
| `JsonFileStateStore::restore()`, missing nodes | one `warn`: `JsonFileStateStore: {} of {} nodes have no saved state in '{}' — starting cold`; each node at `debug`: `JsonFileStateStore: no saved state for node '{}'` |
| `InMemoryStateStore::restore()`, missing nodes | one `warn`: `InMemoryStateStore: {} of {} nodes have no saved state — starting cold`; each node at `debug`: `InMemoryStateStore: no saved state for node '{}'` |
| `CycleSeqLock`, `Engine::checkOrphans` | unchanged |

- A restore that misses no node writes no `warn`.
- The missing nodes' lines are written after `restoreEach()` returns, the `debug` lines first and then the one
  `warn`. A restore that throws (a node refuses its bag, and the nodes reached are put back) therefore writes
  none of them: no node started cold, and the exception is the report. Today the per-node warnings written before
  the refusal stay in the log.
- A failed save gains no line: it throws.
- `InMemoryStateStore` keeps writing nothing for a save or a full restore.
- No public signature changes. The cost is on the restore path only: one vector of the missing nodes' names.

The comment blocks over `InMemoryStateStore` and `JsonFileStateStore` in `dag_state_store.hpp` gain what each
store logs and at which level, and the JSON store's line "Missing nodes are logged at warn level but do not abort
restore" is rewritten to the new state.

## Decisions to confirm

My defaults, each one a place to edit before approving.

- **D1. The summary `warn` carries the count and the total, not the names.** The names are one `debug` line each.
  A long name list in one line is the noise the issue removes.
- **D2. Nothing is logged for the missing nodes when the restore throws.** See above.
- **D3. The release is a patch, v1.7.2.** No public name is added and no signature changes; what a consumer can see
  is the level and wording of log lines. A consumer that reads the per-save `info` line or the per-node `warn`
  line out of its log would see a break, and the release notes say so under Changed.
- **D4. The tests' two copies of `LogCapture` become one header that records each line's level.** The new tests
  must tell `debug` from `warn`, which the copies in `test_dag_async.cpp` and `test_engine_stateful_discovery.cpp`
  cannot (they capture formatted text at the default level). `tests/log_capture.hpp` replaces both, with the
  `text()` they use kept.

## Steps

Each step ends with a full build and `ctest --preset relwithdebinfo-macos-arm64`, both green, and a checkpoint
commit that is pushed.

### Step 1 — one `LogCapture` for the tests

- Add `tests/log_capture.hpp`: `LogCapture` installs a default logger at level `trace` whose sink records each
  line as a level and a message, and puts the previous default logger back in its destructor. It offers
  `records()`, `count(level)`, `count(level, substring)` and `text()` (one `[level] message` line per record).
- Remove the copies in `tests/test_dag_async.cpp` and `tests/test_engine_stateful_discovery.cpp` and include the
  header. Their assertions are unchanged.
- Tests: `tests/test_log_capture.cpp` (new, registered in `tests/CMakeLists.txt`): a line at each of `debug`,
  `info` and `warn` is recorded with its level and message; `count()` by level and by substring; the previous
  default logger is back, with its level, after the capture is destroyed.
- Done when: the suite is green and `grep -rn "class LogCapture" tests` finds the header only.

### Step 2 — the levels

- `include/flywheel/dag_state_store.inl`: the changes in the table above. `dag_state_store.hpp`: the two comment
  blocks.
- Tests, each for both stores (`tests/test_dag_state_store.cpp` for `InMemoryStateStore`,
  `tests/test_json_state_store.cpp` for `JsonFileStateStore`), through `LogCapture`:
  - **a save**: nothing at `info` or above; the JSON store writes exactly one `debug` line naming the count and
    the file, the in-memory store writes nothing.
  - **a full restore**: no `warn`, no `debug` line for a missing node; the JSON store writes exactly one `info`
    line, `restored 3/3`; the in-memory store writes nothing.
  - **a restore with two of three nodes missing**: exactly one `warn`, carrying `2 of 3`; exactly two `debug`
    lines, each naming one missing node; the JSON store's `info` line reads `restored 1/3`; the third node holds
    its restored state.
  - **a restore that a node refuses, after a missing node**: an exception, and no `warn` and no `debug` line for
    the missing node.
- Done when: the suite is green, and each new test fails against the unchanged `.inl` (checked once by running the
  new tests before the `.inl` edit, and recorded in the Outcome).

### Step 3 — release v1.7.2

`docs/releasing.md`, steps 1 to 6:

- Scope from `git log v1.7.1..HEAD` and `git diff v1.7.1..HEAD --stat -- include`.
- Version in three places (`CMakeLists.txt` twice, `README.md`).
- Gate on the tree as committed, on macOS and in the Linux container: configure with
  `-Werror=author -Werror=deprecated -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy`, build, `ctest`, and
  `bench_hot_path --invariants` against `benchmarks/expected_invariants.txt` (expected unchanged: no cycle path is
  touched).
- Commit `build: release v1.7.2` (scoped to this issue), push, annotated tag, push the tag, `gh release create` with notes (lead
  paragraph, Changed, Not covered, Tests, Not changed).
- Done when: the tag and the release page exist and the gate's results are in the commit body.

### Step 4 — record

- This plan's status and Outcome, in a docs commit pushed after the release commit's `CI` run has finished; the
  `CI` and `clang-tidy` runs on the release commit and the last `Sanitizers` run on `main` are read and reported.
- Close the issue by hand with a closing comment.

## Self-review

- **A consumer that greps its log for the old lines.** The per-save `info` line and the per-node `warn` line go
  away at the default level. That is the point of the issue, and D3 puts it in the release notes.
- **A consumer's logger level.** The library logs through spdlog's default logger, whose level the application
  owns. At the usual `info`, the `debug` lines cost one level check each and are not formatted.
- **The capture changes a process-wide logger.** `LogCapture` swaps the default logger, as the two copies do
  today; the tests that use it are single-threaded while it lives, and its destructor restores the logger. Step 1
  tests the restore.
- **`debug` lines in the capture.** A logger made by a test starts at `info`, so a capture that forgot to lower
  its level would pass "nothing at `info`" for the wrong reason and fail "one `debug` line"; the save test asserts
  both.
- **Order of lines on a partial restore.** `debug` lines, then `warn`, then the JSON store's `info`. Tests assert
  counts and content, not order, so the order can change without a test edit; nothing depends on it.
- **Sanitizer and GCC builds.** The change adds a `std::vector<std::string>` on a cold path and a header in
  `tests/`; the Linux container run in Step 3 is the check that GCC accepts both.
- **Assumption:** no other code in the repository reads these lines (checked: no test, example, benchmark, README
  or doc quotes them).

## Outcome

**Done and released in v1.7.2 on 2026-12-25.** `JsonFileStateStore::save()` logs its line at `debug`. Both stores'
`restore()` log the nodes a snapshot does not hold as one `warn` with the count and the total, each name at `debug`,
after `restoreEach()` returns, so a restore that throws logs none. The commits are `b0cdfee` (the capture),
`c03f540` (the levels) and `efd2fc6` (the release).

**Step 1.** `tests/log_capture.hpp` replaces both copies, and `test_log_capture` holds six tests. It also offers
`countFrom(level)`, lines at a level or above, which the plan did not list: "nothing at `info` or above" needs it.

**Step 2.** Against the unchanged `.inl`, five of the eight new tests failed and three passed, where the plan said
each would fail. The three hold lines the change leaves alone: the in-memory store's silent save, its silent full
restore, and the JSON store's one `info` line on a full restore. The JSON store's refusing node is a `Writer` whose
`read` throws once, so the store can put it back.

**Deviations.**

- The Step 2 commit was not pushed on its own. It went up in one push with the release commit and this record,
  after GCC had built the header change in the Linux container, to spend one CI run and not three.
- This record was pushed with the release commit, not after its `CI` run: the maintainer asked not to wait for CI.

**The gate**, on the release commit's tree: Apple clang 21 on macOS arm64 and GCC 13.3 on Linux arm64, with
`-Werror`, `-Werror=author -Werror=deprecated` and clang-tidy, 155 of 155 `ctest` tests on each, and
`bench_hot_path --invariants` equal to `benchmarks/expected_invariants.txt` on both.

**Left for later.** The `CI` and `clang-tidy` runs on this push and the nightly `Sanitizers` run have not been read.
A failure the release carries gets a patch release.
