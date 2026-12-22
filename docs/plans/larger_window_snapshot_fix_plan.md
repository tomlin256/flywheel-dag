# A Windowed Node Refuses a Snapshot of a Larger Window, Before It Changes Anything

**Status: Implemented.** D1 to D3 were accepted as proposed.

Closes [flywheel-dag#88](https://github.com/tomlin256/flywheel-dag/issues/88).

## Problem

A windowed node's `restoreState()` takes the snapshot's samples into its buffer without checking them against its own
window. A snapshot saved under the same node name before the window was made smaller then fails with the ring
buffer's error, which names neither the node nor the snapshot, at the restore or in the first cycle after it, or is
taken in silently.

Measured at `ba87b87` with Apple clang 21: each node takes the samples 1 to 20 at a window (or delay, or capacity) of
5 or of 8, is saved to an `InMemoryStateStore`, is restored into a node of the same name at 4, and then takes 20 more.

| Node | Saved at 5, restored at 4 | Saved at 8, restored at 4 |
|---|---|---|
| `RollingStats` | restores; push 21 throws `RingBuffer::push_back on a full buffer (capacity 5)` | the restore throws the same, with 5 of the samples in the buffer and the stats as they were |
| `DelayNode<double>` | restores, warm; push 21 throws the same | the restore throws the same, with 5 of the samples in the buffer |
| `WindowNode<double>` | restores, and holds 5 samples for as long as it runs | restores, and holds 8 |
| `RollingMinMaxNode` | restores, and runs at the window of 4 | the restore throws the same, part-way through the min deque |
| `RollingSumNode` | refused, by name, since `e2b98d7` (flywheel-dag#86) | refused |

`ZScoreNode` and `OutlierGateNode` restore a `RollingStats` of their own through its `restoreState()`, so they fail
as it does, and the gate sets its `lastWasOutlier` from the snapshot before its stats throw.

A snapshot of a smaller window restores into a larger one and fills on, as it should. What two nodes then report is
flywheel-dag#98.

The restores also read some keys after they have changed the node: a snapshot that lacks one of `RollingStats`' stats,
`DelayNode`'s `warm` or `RollingMinMaxNode`'s `tick` leaves the node half-restored, and a gate's that lacks its
`zscore` sub-bag leaves its flag set. These are four of the eight nodes of flywheel-dag#99 (D3).

## The fix

**`RollingStats`, `DelayNode<T>` and `WindowNode<T>` refuse it (D1).** Each restore reads every key, refuses a
snapshot of more samples than its window with a `std::runtime_error` that names the node, the snapshot's length and the
window, as `RollingSumNode`'s does, and only then changes the node. Each message names the argument the node's `make()`
takes:

```
RollingStats 'z.stats': the snapshot holds 8 samples, more than the window of 4
DelayNode 'lag': the snapshot holds 8 samples, more than the delay of 4
WindowNode 'recent': the snapshot holds 8 samples, more than the capacity of 4
```

A snapshot of the window's own length or less restores as before.

**`RollingMinMaxNode` keeps the entries in its window (D2).** Its snapshot holds the count of samples taken and, for
each monotonic deque, the entries still in it with their ticks: the samples that may yet be the window's min or max,
not the window's samples. The restore keeps the entries that a node of its own window holds once it has taken sample
`tick − 1`, those from `tick − window` on, and the newest, which a window of 0 holds alone, and drops the rest, which
the next push would evict. An entry's place in a monotonic deque depends only on the samples after it, so the entries
kept are, to the bit, the deques that a node of the smaller window holds after the same samples, and they fit its
buffers. Nothing is computed.

**`OutlierGateNode` sets its flag last.** It reads `lastWasOutlier`, restores its z-score node, which may refuse, and
only then sets the flag. `ZScoreNode` holds nothing of its own: its restore is its `RollingStats`'.

**Every key is read before anything changes (D3).** In those four restores, so a snapshot that lacks a key also leaves
the node as it was, as `IStatefulNode::restoreState()` asks. `RollingSumNode`'s restore already does.

**What does not change:** the snapshots' keys; `RollingSumNode`; every push path, and so everything `bench_hot_path`
runs; a snapshot of a smaller window, which restores and fills on as before.

A prototype on a scratch copy of the headers, with the tests of Step 1 on scratch copies of the two suites:

- The nine new tests fail against `ba87b87`'s headers and pass with the fix, and the 45 tests already in the two suites
  pass with both.
- The other suites that restore pass with the fix, and so do three more that include `dag_timeseries.hpp`:
  `test_engine_state`, `test_engine_stateful_discovery`, `test_stateful_node_base`, `test_dag_memoize` and
  `test_timeseries`; `test_window_status`, `test_window_status_integration` and `test_aad_timeseries`.
- GCC 13.3 in `ubuntu-dev` builds the two suites, `test_engine_state`, `test_timeseries` and
  `test_stateful_node_base` with no warning under `-Werror`, and all five pass.
- clang-tidy 23 with the repo's `.clang-tidy` finds nothing in the two suites' units, the headers included.

## What it costs

Nothing on the hot path: `restoreState()` alone changes, and `bench_hot_path` never calls it. `RollingMinMaxNode`'s
restore compares each entry's tick with the window once. A refused restore costs the program its start from the
snapshot (D1).

## Decisions to confirm

- **D1. `RollingStats`, `DelayNode` and `WindowNode` refuse a snapshot of more samples than their window, by name, as
  `RollingSumNode` has since flywheel-dag#86 (its D2).** Once the saved node's window has filled, a snapshot of a larger
  window is refused whatever its samples. The alternative is to keep the snapshot's newest `window` samples. For
  `DelayNode` and `WindowNode` that is exactly the state a node of the smaller window holds after the same samples.
  `RollingStats` would have to recompute its stats from them at the restore, since the saved stats are the larger
  window's, where flywheel-dag#90 made the restore compute nothing; and `RollingSumNode`'s refusal would be reversed to
  match. A window made smaller under a live snapshot would then restore without a word. The refusal costs the program
  its start from that snapshot, and until flywheel-dag#100 is fixed it leaves the graph restored up to the node that
  refused.
- **D2. `RollingMinMaxNode` keeps the entries in its window, and refuses nothing.** Its snapshot holds no samples to
  count and not the window it was saved at, so a check could only ask whether an entry is from before the window, and
  that depends on where the window's min and max fell. Over 1,000 seeds of 200 samples drawn uniformly (splitmix64),
  such a check refuses a snapshot saved at 5 and restored at 4 for 406 of them, saved at 8 for 804, and saved at 64
  and restored at 32 for 746: the same window change would restore on one day and not the next. Today's restore
  already ends in the state D2 gives, one push later, for a snapshot that fits the node's buffers; D2 reaches it at the
  restore, for every snapshot. The alternative is that check, refusing a snapshot with an entry from before the window.
- **D3. The four restores read every key before they change anything.** D1's check must come before the change, as
  must the gate's restore of its z-score node; reading the other keys there too costs nothing, and makes a snapshot
  that lacks a key leave the node as it was, as `IStatefulNode::restoreState()` asks. Four tests hold it, one per node,
  each dropping every key in turn. flywheel-dag#99 then keeps the other four nodes and `RollingMinMaxNode`'s read past
  the end of a list. The alternative is to leave the missing key to flywheel-dag#99, for all eight nodes at once.

## Steps

Every commit subject is scoped to flywheel-dag#88 in the repo's `type(#N): …` form; the subjects below omit the scope.
Steps 1 and 2 end with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with `-Werror`
(the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

### Step 0 — Approval

The plan is committed as Proposed and pushed with the work, once approved. A comment on flywheel-dag#88 gives its path.

**Done when:** `git status` is clean on that commit and the issue carries the path.

Commit: `docs: add plan for refusing a snapshot of a larger window`.

### Step 1 — The fix, tests first

In `tests/test_dag_state_store.cpp`, beside each node's save and restore tests. A node takes the samples 1 to 20 at 5
and at 8 and is saved; a node of the same name at 4 takes 1, 2 and 3 beside a twin that takes the same and is never
restored, and is given the snapshot:

| Test | Asserts |
|---|---|
| `NodeStateTests.RollingStatsRefusesASnapshotOfALargerWindow` | the restore throws `std::runtime_error` that begins `RollingStats 'rolling.stats': ` and names the snapshot's length and `window of 4`; the node then holds 3 samples with a mean of 2, and agrees with the twin to the bit on `count()`, `mean()`, `variance()`, `prevMean()` and `prevStddev()` for 9 more samples |
| `NodeStateTests.DelayNodeRefusesASnapshotOfALongerDelay` | the same, for `DelayNode 'delay': ` and `delay of 4`; the node holds 3 samples and is not warm, and agrees with the twin on its value and `isWarm()` |
| `NodeStateTests.WindowNodeRefusesASnapshotOfALargerCapacity` | the same, for `WindowNode 'window': ` and `capacity of 4`; the node holds 1, 2 and 3, and agrees with the twin on `window()`; and a snapshot of a full window of 4 restores |
| `NodeStateTests.OutlierGateRefusesASnapshotOfALargerWindow` | a gate of 8 whose last sample was gated, given to a gate of 4 whose last was not: the restore throws `RollingStats 'gate.stats': ` with `8 samples` and `window of 4`, the flag stays false, and the gate agrees with its twin on its value and its flag |

The anonymous namespace that holds `splitmix64()`, `uniform01()` and `alwaysFiringInput()` moves from the
`RollingSumNode` section to the top of the file, since the new tests use `alwaysFiringInput()` before it.

In `tests/test_json_state_store.cpp`, with helpers that write a snapshot file from a `nlohmann::json` state and read
one node's state back:

| Test | Asserts |
|---|---|
| `JsonStoreTests.RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` | 81 cases: samples that increase (the min deque full), decrease (the max deque full), and the fractional parts of k·(√5 − 1)/2; saved at 5, 8 and 64; restored at 0, 1 and 4; after 3, 20 and 200 samples. The restore does not throw, the snapshot the restored node saves equals the one a node of its window saves after the same samples, and the two agree on the value and `filled()` for 50 more samples (D2) |
| `JsonStoreTests.RollingStatsRefusesASnapshotThatLacksAKey` | a snapshot written in the test that restores, with each of its six keys dropped in turn: the restore throws `std::runtime_error` naming the key, the node holds 3 samples with a mean of 2, and agrees with its twin (D3) |
| `JsonStoreTests.DelayNodeRefusesASnapshotThatLacksAKey` | the same, for its two keys |
| `JsonStoreTests.RollingMinMaxRefusesASnapshotThatLacksAKey` | the same, for its five keys |
| `JsonStoreTests.OutlierGateRefusesASnapshotThatLacksAKey` | the same, for `lastWasOutlier` and the `zscore` sub-bag; the flag stays false |

The 81-case test holds its kinds of sample as function pointers, since a `std::function` that holds an empty lambda is
not copied (`docs/engine_rules.md`).

The tests run first against the headers as they are, where all nine fail. Measured on the prototype's tests:

| Test | Fails at `ba87b87` with |
|---|---|
| `RollingStatsRefusesASnapshotOfALargerWindow` | the snapshot of 5 restored, leaving a count of 5 and a mean of 18, and the next sample threw the ring buffer's `std::logic_error` |
| `DelayNodeRefusesASnapshotOfALongerDelay` | the snapshot of 5 restored, leaving 5 samples and the node warm, and the next sample threw the same |
| `WindowNodeRefusesASnapshotOfALargerCapacity` | the snapshot of 5 restored as 16 to 20, and the next sample left 5 samples where the twin holds 4 |
| `OutlierGateRefusesASnapshotOfALargerWindow` | the restore threw the ring buffer's `std::logic_error` |
| `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` | the restore threw the same at its first case, increasing samples saved at 5 after 3 and restored at 0. Of the 81 cases, 59 restores throw, 13 restore with entries from before the window, and 9 hold none |
| `RollingStatsRefusesASnapshotThatLacksAKey` | without `M2`, the first key it drops, a mean of 7.5 for 2, and 3 for the twin's 3.5 at sample 5 |
| `DelayNodeRefusesASnapshotThatLacksAKey` | without `warm`, 3 samples for 2, and 7 for the twin's 0 at sample 4 |
| `RollingMinMaxRefusesASnapshotThatLacksAKey` | without `tick`, (3, 7) for the twin's (1, 3) at sample 3 |
| `OutlierGateRefusesASnapshotThatLacksAKey` | without the `zscore` sub-bag, the flag true |

Then the fix: the four restores, and the comments at them.

Hand-made changes, each on a scratch copy of the fixed headers with the two suites compiled against it and run whole
under a 30 s watchdog, with a control that changes nothing. Measured on the prototype:

| Change | Fails |
|---|---|
| none (the control) | none |
| `RollingStats`: no length check | `RollingStatsRefusesASnapshotOfALargerWindow`, `OutlierGateRefusesASnapshotOfALargerWindow` |
| `RollingStats`: the check after the buffer is refilled | the same two |
| `RollingStats`: `>=` for `>` | nine tests that restore a full window, `RollingStatsSaveRestore` and `RollingStatsRestoredContinuesTheOriginal` among them |
| `RollingStats`: `count` read after the change | `RollingStatsRefusesASnapshotThatLacksAKey` |
| `DelayNode`: no length check | `DelayNodeRefusesASnapshotOfALongerDelay` |
| `DelayNode`: `>=` for `>` | `WriteReadVecDouble`, `DelayNodeSaveRestore` |
| `DelayNode`: `warm` read after the change | `DelayNodeRefusesASnapshotThatLacksAKey` |
| `WindowNode`: no length check | `WindowNodeRefusesASnapshotOfALargerCapacity` |
| `WindowNode`: `>=` for `>` | `WindowNodeRefusesASnapshotOfALargerCapacity`, at its full window of 4 |
| `RollingMinMaxNode`: no entry dropped | `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` |
| `RollingMinMaxNode`: a window of 0 holds nothing | the same |
| `RollingMinMaxNode`: `>` for `>=`, which drops the window's oldest entry | the same |
| `RollingMinMaxNode`: `tick` read after the deques change | the same, and `RollingMinMaxRefusesASnapshotThatLacksAKey` |
| `OutlierGateNode`: the flag set before its z-score node restores | `OutlierGateRefusesASnapshotOfALargerWindow`, `OutlierGateRefusesASnapshotThatLacksAKey` |
| `OutlierGateNode`: the flag read after its z-score node restores | `OutlierGateRefusesASnapshotThatLacksAKey`, without `lastWasOutlier` |

**Done when:** against the unfixed headers the nine new tests fail and the rest pass; with the fix all pass and no
other test changes its result; each hand-made change fails exactly the tests in its row, and the control none; the full
build prints no warning and `ctest` passes; `bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`.

Commit: `fix: refuse a snapshot of a larger window, and keep RollingMinMaxNode's own window`.

### Step 2 — The comments

- The design principles at the top of `dag_timeseries.hpp` gain a line beside `make()`'s: `restoreState()` throws
  `std::runtime_error`, naming the node, for a snapshot of more samples than the window of a `RollingStats`,
  `RollingSumNode`, `DelayNode` or `WindowNode`, before it changes anything; a `RollingMinMaxNode` keeps the entries of
  such a snapshot that lie in its window.
- `RollingStats`' class comment says, in its snapshot paragraph, what `RollingSumNode`'s says of the refusal.
  `RollingMinMaxNode`'s says what its snapshot holds and what it keeps of a larger window's (D2). `DelayNode`'s and
  `WindowNode`'s say what they refuse.
- `IStatefulNode::restoreState()`'s comment (`dag_state_store.hpp`) does not change here. At this plan's landing four
  other classes still change their state before an absent key throws (`EWMANode`, `DeltaNode`, `LatchedDebounceNode`
  and `RateLimiterNode`), and a value of another type throws nlohmann's `type_error` or `std::bad_any_cast`, so a
  contract that a refused restore changes nothing would not yet be true of every node. flywheel-dag#99's plan
  (`docs/plans/malformed_snapshot_fix_plan.md`) writes it in its Step 4, once it is.
- `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: none describes a node's restore.

**Done when:** each comment states what is true after Step 1, and `test_comment_refs` passes.

Commit: `docs: say what a windowed node does with a snapshot of a larger window`.

### Step 3 — Close

Before the push, the GCC 13.3 build and `ctest` of `relwithdebinfo-linux-arm64` in `ubuntu-dev`, with the CI flags. The
plan gets its Outcome and its Status, and is pushed with Steps 0 to 2: once, `git fetch` first, never forced. CI is not
waited for, and a run is looked at only once it has finished. A closing comment on flywheel-dag#88 says what was seen,
and the issue is closed by hand; a comment on flywheel-dag#99 says which of its nodes are left.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** Its notes would say that `RollingStats`, `DelayNode` and `WindowNode` refuse a snapshot of more samples
  than their window, where `WindowNode` restored one and kept the larger window, and that `RollingMinMaxNode` restores
  one it threw on.
- **flywheel-dag#98:** after a snapshot of a smaller window, `DelayNode::isWarm()` and `RollingMinMaxNode::filled()`
  report a full window early.
- **flywheel-dag#99:** a snapshot that lacks a key, for `EWMANode`, `DeltaNode`, `RateLimiterNode` and
  `LatchedDebounceNode`; and a `RollingMinMaxNode` snapshot whose values and ticks differ in length, read past the end
  of the shorter list.
- **flywheel-dag#100:** a store's restore that throws part-way leaves the nodes before the throw restored and the rest
  cold.

## Self-review — risks and assumptions

- **The refusal is new behaviour for `WindowNode`,** which restores a snapshot of a larger capacity today and keeps the
  larger window. A program that does that now fails at the restore. `RollingStats` and `DelayNode` failed at the next
  sample already, or at the restore.
- **A refusal stops the store part-way** (flywheel-dag#100). D1 makes a window made smaller throw at the restore, where
  `WindowNode` and, for a snapshot that fits, `RollingMinMaxNode` did not.
- **D2 rests on the monotonic deque's rule** that an entry stays while no later sample in the window is at or beyond it.
  The 81-case test checks the restored node against a node of its window by the snapshot each saves, which holds both
  deques, and by 50 more samples.
- **A refused restore leaves the node clean.** `StatefulNodeBase::restoreState()` invalidates the node after
  `doRestoreState()` returns, so a refused node is not marked dirty: right, since nothing changed.
- **The tests compare to the bit** a node and its twin that run the same code on the same samples, so they hold under
  any compiler. The snapshots written in the tests hold doubles that JSON carries exactly.
- **A damaged `RollingMinMaxNode` snapshot** (ticks out of order, from the future, or not integers) restores as it does
  today: D2 drops only what lies before the window.
- **Assumptions:** `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is up.

## Outcome

`fe7dcf7` implements D1 to D3 without changing the snapshot format or push paths.
`f763830` documents the restore contracts; `a3df59c` addresses a clang-tidy finding in a test.

All nine new tests failed on the original headers, with all 45 existing tests in the two suites passing.
All 54 passed after the fix. The min/max test compared the saved deques at restore and followed each of
the 81 cases for 50 more samples. The mutation control passed and all 15 mutations were caught. The
failure sets matched the table except that the full-window `>=` mutations for `RollingStats` and
`DelayNode` also failed their respective missing-key tests: those fixtures save a full window.

On macOS arm64, all 145 CTest tests passed with the strict flags and clang-tidy 23.1.7 enabled;
`bench_hot_path --invariants` matched the checked-in file. With `ubuntu-dev` unavailable, an Ubuntu 24.04
arm64 container ran the strict GCC 13.3 build and all 93 CTest tests passed. The one test unit subsequently
changed for clang-tidy was rebuilt and passed on GCC as well.
