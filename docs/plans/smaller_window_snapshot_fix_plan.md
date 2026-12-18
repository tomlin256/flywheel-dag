# After a Snapshot of a Smaller Window, DelayNode::isWarm() and RollingMinMaxNode::filled() Count What the Node Holds

**Status: Implemented.** D1 to D3 were accepted as proposed; legacy snapshots remain readable.

Closes [flywheel-dag#98](https://github.com/tomlin256/flywheel-dag/issues/98).

The plan builds on the fix of flywheel-dag#88 (`docs/plans/larger_window_snapshot_fix_plan.md`), which is committed
first.

## Problem

A snapshot saved under the same node name before a window, or a delay, was made larger restores, and the node fills on
from the samples it holds. `DelayNode::isWarm()` and `RollingMinMaxNode::filled()` then report a full window before the
node has one.

Measured at `7d5e656` with Apple clang 21: each node takes the samples 1 to 20 at 4, is saved to an
`InMemoryStateStore`, is restored into a node of the same name at 8, and takes 21 to 28. Two nodes of 8 run beside it:
the *full* node, which took every sample, and the *fill-on* node, which took only the samples the snapshot holds, 17 to
20, and those since. The fill-on node is what a restore can give, since the snapshot does not hold 1 to 16.

| Node | At the restore | Pushes 21 to 24 | Beside the two nodes of 8 |
|---|---|---|---|
| `RollingStats` | `filled()` and `count()` 4 | 5, 6, 7, 8 | as the fill-on node at every push; the status reads full at 24, where the mean is the full node's |
| `RollingSumNode` | `filled()` 4 | 5, 6, 7, 8 | the same, for the sum |
| `WindowNode<double>` | `filled()` 4, not `full()` | 5, 6, 7, 8; `full()` at 24 | the same, for the window |
| `DelayNode<double>`, initial value −1 | 4 samples, **`isWarm()` true** | 5 to 8 samples, warm, and gives −1 | the fill-on node is not warm until push 25, where both give 17; the full node gives 13 to 16 |
| `RollingMinMaxNode` | **`filled()` 8** | 8 | the fill-on node reads 4, then 5 to 8; at pushes 21 to 23 the min is 17 and the full node's 14, 15 and 16, and from 24 the two agree |
| `ZScoreNode` | its stats' `count()` 4 | 5, 6, 7, 8 | as the fill-on node at every push |
| `OutlierGateNode` | reports nothing of its window | | as the fill-on node at every push |

With flywheel-dag#88's fix on a scratch copy of the headers every figure is the same: that fix does not touch a snapshot
of a smaller window.

A consumer that waits for the window sees it full early. A compute node gated on `full()` of
`RollingMinMaxNode::windowStatusNode()` passes a min of 17 at push 21, where the full node reads 14. One gated on
`isWarm()` passes the `DelayNode`'s initial value, −1, at pushes 21 to 24 as if it were a sample.

`DelayNode`'s restore takes `warm` as saved. The node gives its initial value until it holds more samples than its
delay, and `isWarm()` is "True once the first real delayed value has been emitted (i.e., delay+1 ticks seen)": restored
with 4 samples at 8, it has given none. `RollingMinMaxNode::filled()` is `min(tick, window)`, and the snapshot's `tick`
counts every sample the node took, 20, where its deques cover the newest 4.

Two more things the survey shows are not a restore's doing. `DelayNode`'s window status reads full at the push its
buffer fills, which gives the initial value: push 24 here, and push 4 of a node of 4 never restored. `ZScoreNode` scores
a sample against the window before it, so its stats' status reads full at push 24 while that z-score is against 7
samples (1.85164, where the full node's is 1.83712), as a node never restored does at its eighth sample. Both are
flywheel-dag#102, which gets a plan of its own.

The one other size a snapshot can outlive is a debounce node's `required`. `DebounceCountNode` counts every consecutive
`true`, and restores right under any `required`. `LatchedDebounceNode` restores its latch as saved: latched at 3 after
five `true`s and restored at 8, it reports no onset at the eighth `true`, where a node of 8 that took every sample does,
and reports the next `false` as that node does; the onset it reported at the third `true` stands. Neither reports a
window.

## The fix

**A restored `DelayNode<T>` is warm only with a full buffer (D1).** The node gives a sample at the push after its buffer
fills. Restored with fewer samples than its delay, it gives the initial value until its buffer fills again, whatever the
node saved had given, so it is not warm. With a full buffer, the saved `warm` tells a node that has given a delayed
sample from one that has taken exactly its delay.

```cpp
st.warm = warm && vec.size() == delay_;
```

It is set after the buffer is refilled, from the `warm` that flywheel-dag#88's restore reads before it changes anything.

**`RollingMinMaxNode` saves its ticks counted from the oldest sample it covers (D2).** The node covers its newest
`min(tick, max(window, 1))` samples, and no entry in either deque is older than the oldest of them. The save takes
`tick − covered` off every entry's tick and saves `covered` as `tick`, so `tick` says how many samples the snapshot
covers: `filled()`, or at a window of 0 the newest sample alone.

```cpp
const std::size_t covered = std::min(st.tick, std::max<std::size_t>(window_, 1));
const std::size_t oldest  = st.tick - covered;
// each entry is saved at idx - oldest
s["tick"] = covered;
```

The restore does not change. A node restored into a larger window reads `filled()` as the count covered, and fills on
from there. A snapshot of the same or a larger window restores to the same deques as before: a push evicts an entry when
`idx + window ≤ tick`, and flywheel-dag#88's restore keeps one when `idx + reach ≥ tick`, so moving every tick by the
same amount keeps the same entries and changes only `filled()`.

**A snapshot written before the fix restores as it does today (D3).**

**What does not change:** the snapshots' keys, and the restores' reading of every key before they change anything;
`RollingMinMaxNode`'s restore, state and `filled()`; every push path, and so everything `bench_hot_path` runs;
`RollingStats`, `RollingSumNode`, `WindowNode`, `ZScoreNode` and `OutlierGateNode`, which fill on as they should.

A prototype on a scratch copy of the headers with flywheel-dag#88's fix, and the tests of Step 1 on scratch copies of
the two suites:

- Five of the six new tests fail against flywheel-dag#88's fix alone and pass with this one. The sixth, at the same
  window, and the 54 tests already in the two suites pass with both.
- The 19 other suites that include `dag_timeseries.hpp` or `dag_state_store.hpp`, or that flywheel-dag#88 ran, pass with
  the fix: `test_aad_gradient_node`, `test_aad_reverse`, `test_aad_tangent_node`, `test_aad_tape`,
  `test_aad_timeseries`, `test_clean_inputs`, `test_dag_graph`, `test_dag_memoize`, `test_dag_reduce`,
  `test_dag_reduce_timeseries`, `test_engine_state`, `test_engine_stateful_discovery`, `test_lazy_invalidation`,
  `test_reduction_node`, `test_stateful_node_base`, `test_timeseries`, `test_value_slot`, `test_window_status` and
  `test_window_status_integration`.
- AddressSanitizer and UndefinedBehaviorSanitizer report nothing in the two suites.
- clang-tidy 23 with the repo's `.clang-tidy` finds nothing in the two suites' units, the headers included.

## What it costs

Nothing on the hot path. Compiled at `-O2`, `StatefulNodeBase<RollingMinMaxNode, …>::eval`, `RollingMinMaxNode::push`
and `StatefulNodeBase<DelayNode<double>, …>::eval` disassemble the same, instruction for instruction, with the fix and
without it. `RollingMinMaxNode::doSaveState()` takes a min, a max and a subtraction per entry, 229 instructions for 215,
and `DelayNode<double>::doRestoreState()` one comparison, 224 for 214. `bench_hot_path` never saves or restores.

A snapshot stays readable across the change, both ways. Over 75 cases (saved at a window of 0, 1, 4, 8 and 64, restored
at each, after 3, 20 and 200 samples of the fractional parts of k·(√5 − 1)/2), each restored node is checked against the
fill-on node by `filled()`, the min and the max at the restore and for 80 more samples:

| Snapshot written | Restored | Right |
|---|---|---|
| with the fix | with the fix | 75 of 75 |
| with the fix | at `7d5e656`, and with flywheel-dag#88's fix alone | all 48 that are not a larger window's snapshot, which is flywheel-dag#88 |
| before the fix | with the fix | 51 of 75; the other 24 as at `7d5e656` (D3) |

## Decisions to confirm

- **D1. `warm` stays a key, and a restore keeps it only with a full buffer.** The rule, warm as saved and as many
  samples as the delay, is exact for a snapshot of any version, whose `buf` and `warm` mean what they mean now. The
  alternative is to derive `warm` from the buffer alone. A node that has taken exactly its delay holds a full buffer and
  has given no delayed sample, and only the key tells it from one that has: derived, the snapshot of a node of 4 after 4
  samples restores warm (Step 1's change "`warm` from the buffer alone"). The node's value never reads `warm`, so that
  flag is wrong only until the next push, which gives a delayed sample. The key is written either way, since every
  version's restore reads it.
- **D2. `RollingMinMaxNode`'s snapshot counts its ticks from the oldest sample it covers, and gains no key.** A snapshot
  it writes is right in every case above, restored with the fix and at `7d5e656`, whose `RollingMinMaxNode` save,
  restore and push are v1.4.0's. The issue's alternative is a sixth key, the count covered (or the window saved, from
  which the count follows), that the restore counts from. Built on a scratch copy, it is right for its own snapshots in
  75 of 75 cases; `7d5e656` ignores the key, and restores them early in 24, as today; and a snapshot without the key is
  D3's question. The other alternative derives the count from the entries. The oldest entry's distance from `tick` is
  the count only while the window's oldest sample is its min or its max: over 1,000 seeds of 200 samples drawn uniformly
  (splitmix64), it is the window for 486 of them at a window of 4, 239 at 8 and 34 at 64, and short by 0.66, 1.96 and
  20.7 samples on average, at most 2, 6 and 61. A restart at the same window would then read short, where it reads right
  today.
- **D3. A snapshot written before the fix restores as it does today, with no refusal.** It counts its ticks from the
  first sample its node took, and nothing in it says how many of them the node covered. Restored with the fix in the 75
  cases above, 51 restore right. The 24 restored into a window that reaches further than the saved one, after the saved
  one filled, read `filled()` above the count covered, as at `7d5e656`, until the window has turned over: for 4 pushes
  saved at 4 and restored at 8; 60 and 56 saved at 4 and at 8 and restored at 64; and 3, 7 and 63 saved at 0 or 1 and
  restored at 4, 8 and 64. Their min and max are right. The alternative closes those 24 by the rule for a missing
  required value: D2's sixth key, and a restore that refuses a snapshot without it, by name. Measured on that scratch
  copy, it refuses all 75 snapshots written before the fix, the 51 that restore right among them, and a file of an
  `EWMANode`, a `RollingMinMaxNode` and another `EWMANode` written before it throws `INodeState: key absent: 'covered'`
  with the first `EWMANode` restored and the second cold (flywheel-dag#100): every graph with a `RollingMinMaxNode`
  starts cold across the upgrade. That breaks the bar this plan keeps, as flywheel-dag#85 (its D2) and flywheel-dag#90
  did: a snapshot that any version since v1.4.0 saves restores in any other. No design that reads only the five keys can
  tell a snapshot that covered every sample its node took from one that did not, so every design that closes the 24
  breaks that bar. I recommend the default: it makes no restore worse than today, and every snapshot written from the
  fix on is right.

## Steps

Every commit subject is scoped to flywheel-dag#98 in the repo's `type(#N): …` form; the subjects below omit the scope.
Step 1 starts from flywheel-dag#88's fix. Steps 1 and 2 end with a full build and a full `ctest` run of
`relwithdebinfo-macos-arm64`, both green, with `-Werror` (the default), the CI flags
`-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

### Step 0 — Approval

The plan is committed as Proposed and pushed with the work, once approved. A comment on flywheel-dag#98 gives its path.

**Done when:** `git status` is clean on that commit and the issue carries the path.

Commit: `docs: add plan for isWarm() and filled() after a snapshot of a smaller window`.

### Step 1 — The fix, tests first

In `tests/test_dag_state_store.cpp`, beside each node's save and restore tests, with `<algorithm>`, `<optional>` and
`<utility>` included:

| Test | Asserts |
|---|---|
| `NodeStateTests.DelayNodeRestoresWarmOnlyWithAFullBuffer` | eight cases of a saved delay, the samples that node took and a restored delay: (4, 20, 8), (7, 20, 8), (0, 20, 8), (4, 20, 4), (4, 4, 4), (4, 3, 4), (8, 4, 4) and (8, 3, 4), with an initial value of −1. The restored node holds the samples the node saved held, and is warm exactly when that node was and it holds its delay (D1); for 12 more samples it gives the sample `delay` pushes back once it holds more samples than its delay and −1 before, and is warm from that push on |
| `NodeStateTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow` | saved at 4, and at 0, after 1 to 20, restored at 8: `filled()` is 4 (1 from the window of 0) at the restore and one more at each push up to 8; the min and the max are those of the samples covered and those since, and from the push at which `filled()` reads 8 the min is the full node's (D2) |
| `NodeStateTests.AGateOnFilledOrIsWarmWaitsForARestoredNode` | the issue's case through a consumer: a compute node gated on `full()` of the window status of a `RollingMinMaxNode` restored from 4 into 8, which reads `filled()`, passes nothing at pushes 21 to 23 and the full node's min from 24 on; an Eager compute node gated on `isWarm()` of a `DelayNode` restored from 4 into 8 passes nothing at pushes 21 to 24 and the full node's value from 25 on |

In `tests/test_json_state_store.cpp`, beside flywheel-dag#88's `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` and
with its helpers, and `<algorithm>` included:

| Test | Asserts |
|---|---|
| `JsonStoreTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow` | 81 cases: samples that increase, decrease, and the fractional parts of k·(√5 − 1)/2; saved at 0, 1 and 4; restored at 5, 8 and 64; after 3, 20 and 200 samples. The restore does not throw, and `filled()` is the count covered; the snapshot the restored node saves equals the fill-on node's; the two agree on the value and `filled()` for 80 more samples, and whenever `filled()` reads full the value is the full node's (D2) |
| `JsonStoreTests.RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers` | a node of 4 after 1 to 20 saves the min deque's ticks as 0 to 3 and the max deque's as 3, with `tick` 4; a node of 8 after 3, 1 and 2 saves the ticks it took them at, with `tick` 3; and a snapshot in the form v1.4.0 writes, ticks 16 to 19 and 19 with `tick` 20, restores at 4 with `filled()` 4, saves the first snapshot, and goes on as the node saved for 10 samples (D3) |
| `JsonStoreTests.RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` | 45 cases: the three kinds of sample; windows of 0, 1, 4, 8 and 64; after 3, 20 and 200 samples; restored at the window saved. The restored node saves the snapshot the node saved does, and the two agree on the value and `filled()` for 80 more samples. It holds what must not change, and passes before the fix as after |

The two 81- and 45-case tests hold their kinds of sample as function pointers, since a `std::function` that holds an
empty lambda is not copied (`docs/engine_rules.md`).

The tests run first against flywheel-dag#88's fix alone, where five of them fail. Measured on the prototype's tests:

| Test | Fails before the fix with |
|---|---|
| `DelayNodeRestoresWarmOnlyWithAFullBuffer` | saved at 4 after 20 and restored at 8: warm at the restore, and at push 21, which gives −1 |
| `NodeStateTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow` | `filled()` 8 at the restore, for 4, and at push 21, for 5 |
| `AGateOnFilledOrIsWarmWaitsForARestoredNode` | the gate on the window status passes a min of 17 at push 21 |
| `JsonStoreTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow` | at its first case, increasing samples saved at 0 after 3 and restored at 5, `filled()` 3 for 1, and a snapshot whose `tick` is 3 for the fill-on node's 1. Of the 81 cases, 72 restore with `filled()` above the count covered, and in 56 of them the node then reads full with a value that is not the full node's, at 773 pushes in all |
| `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers` | the node of 4 saves ticks 16 to 19 and 19, with `tick` 20 |

`RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` passes, as it must.

Then the fix: `DelayNode<T>::doRestoreState()` and `RollingMinMaxNode::doSaveState()`, and the comments at them.

Hand-made changes, each on a scratch copy of the fixed headers with the two suites compiled against it and run whole
under a 60 s watchdog, with a control that changes nothing. Measured on the prototype, this plan's change on
flywheel-dag#88's (`149b8be` on branch `restore-protos`):

| Change | Fails |
|---|---|
| none (the control) | none |
| `DelayNode`: `warm` as saved | `DelayNodeRestoresWarmOnlyWithAFullBuffer`, `AGateOnFilledOrIsWarmWaitsForARestoredNode` |
| `DelayNode`: `warm` from the buffer alone, the key read and not used | `DelayNodeRestoresWarmOnlyWithAFullBuffer` |
| `DelayNode`: warm one sample short of the delay | `DelayNodeRestoresWarmOnlyWithAFullBuffer` |
| `DelayNode`: warm with any sample | `DelayNodeRestoresWarmOnlyWithAFullBuffer`, `AGateOnFilledOrIsWarmWaitsForARestoredNode` |
| `DelayNode`: `warm` read after the buffer changes | `DelayNodeRefusesASnapshotThatLacksAKey` |
| `RollingMinMaxNode`: ticks and `tick` saved from the first sample, as before | both `RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `AGateOnFilledOrIsWarmWaitsForARestoredNode`, `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers` |
| `RollingMinMaxNode`: a window of 0 covers nothing | both `RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` |
| `RollingMinMaxNode`: the window covered, however few samples were taken | `JsonStoreTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers`, `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` |
| `RollingMinMaxNode`: the ticks from the oldest sample, `tick` as taken | both `RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `AGateOnFilledOrIsWarmWaitsForARestoredNode`, `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn`, `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers`, `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` |
| `RollingMinMaxNode`: `tick` from the oldest sample, the ticks as taken | the same six |
| `RollingMinMaxNode`: the max deque's ticks as taken | `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn`, `JsonStoreTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers`, `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` |
| `RollingMinMaxNode`: one sample more than the window covered | both `RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `AGateOnFilledOrIsWarmWaitsForARestoredNode`, `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers` |

flywheel-dag#88's other fourteen changes, made again on the fixed headers, each still fail the tests of their row in its
plan; three fail one or two of this step's tests as well.

On the final stack, all five prototypes in the landing order (`4917860` on branch `restore-protos`), the two suites hold
43 and 61 tests and pass. There the first four `DelayNode` changes are made on `warmNow`, which also sets what the node
keeps for its first cycle (flywheel-dag#101), and the fifth moves the buffer's change ahead of the read of `warm`. Each
change fails the tests of its row above and those below. The JSON suite's six `EveryStatefulNode…` tests are
`…RefusesASnapshotThatLacksAKey`, `…RefusesAValueOfAnotherType`, `…TakesNoSampleAtAnEvaluationThatBringsItNone`,
`…GivenItsOwnSnapshotIsAsItWas`, `…GivenBackItsStateAloneIsAsItWas` and `…SavedBeforeItsNextSampleSavesWhatItWasGiven`.

| Change | Fails on the final stack as well |
|---|---|
| none (the control) | none |
| `DelayNode`: `warm` as saved | none |
| `DelayNode`: `warm` from the buffer alone, the key read and not used | `EveryStatefulNodeTakesBackWhatItSaved`, `AnIntegerNodeTakesBackWhatItSaves`, and the six but `…GivenBackItsStateAloneIsAsItWas` |
| `DelayNode`: warm one sample short of the delay | none |
| `DelayNode`: warm with any sample | `EveryStatefulNodeTakesBackWhatItSaved`, `AnIntegerNodeTakesBackWhatItSaves` |
| `DelayNode`: `warm` read after the buffer changes | `…RefusesASnapshotThatLacksAKey` and `…RefusesAValueOfAnotherType` of the six |
| `RollingMinMaxNode`: ticks and `tick` saved from the first sample, as before | `EveryStatefulNodeTakesBackWhatItSaved`, `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn`, `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` and the six |
| `RollingMinMaxNode`: a window of 0 covers nothing | `EveryStatefulNodeTakesBackWhatItSaved` |
| `RollingMinMaxNode`: the window covered, however few samples were taken | `RollingMinMaxRefusesASnapshotThatLacksAKey`, `RollingMinMaxRefusesADequeItCouldNotHaveSaved` |
| `RollingMinMaxNode`: the ticks from the oldest sample, `tick` as taken | `EveryStatefulNodeTakesBackWhatItSaved` and the six |
| `RollingMinMaxNode`: `tick` from the oldest sample, the ticks as taken | the same seven |
| `RollingMinMaxNode`: the max deque's ticks as taken | `NodeStateTests.RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`, `AGateOnFilledOrIsWarmWaitsForARestoredNode`, `EveryStatefulNodeTakesBackWhatItSaved` and the six |
| `RollingMinMaxNode`: one sample more than the window covered | `EveryStatefulNodeTakesBackWhatItSaved`, `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn`, `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow`, and the six but `…GivenBackItsStateAloneIsAsItWas` |

**Done when:** against flywheel-dag#88's fix alone the five tests fail and the rest pass; with the fix all pass and no
other test changes its result; each hand-made change fails exactly the tests in its row on the prototype, and the
control none; the full build prints no warning and `ctest` passes; `bench_hot_path --invariants` matches
`benchmarks/expected_invariants.txt`.

Commit: `fix: a restored DelayNode is warm only with a full buffer, and RollingMinMaxNode counts what it covers`.

### Step 2 — The comments

- `DelayNode`'s class comment says that a node restored from a snapshot of fewer samples than its delay gives
  `initialValue` until it holds `delay` samples and takes one more. `isWarm()` says that it is true from the push that
  gives a sample `delay` pushes old, counting the samples a snapshot held, and that a restore leaves it true only from a
  snapshot of `delay` samples whose node was warm.
- `RollingMinMaxNode`'s class comment, in the snapshot paragraph flywheel-dag#88 writes, says that the snapshot's ticks
  count from the oldest sample the node covers, so that `tick` is how many samples that is, and that a node restored
  into a larger window counts them and fills on; and that a snapshot whose ticks count from the first sample taken, as
  v1.4.0 writes, restores with `filled()` counting every sample that node took (D3). The `IWindowed` comment over
  `filled()` says that `tick` counts the samples taken, from the snapshot's count after a restore.
- The design principles at the top of `dag_timeseries.hpp` gain, beside flywheel-dag#88's line on a snapshot of a larger
  window, that a snapshot of a smaller window restores and the node fills on from the samples it holds: `filled()`
  counts them, and a `DelayNode` is warm only once it gives a delayed sample.
- No comment here speaks of the window status's `full()`, which at a `DelayNode` reads full a push before the first
  delayed sample, restored or not: that is flywheel-dag#102's.
- `IStatefulNode`, `IWindowed`, `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: none describes a
  node's restore.

**Done when:** each comment states what is true after Step 1, and `test_comment_refs` passes.

Commit: `docs: say what isWarm() and filled() count after a snapshot of a smaller window`.

### Step 3 — Close

Before the push, the GCC 13.3 build and `ctest` of `relwithdebinfo-linux-arm64` in `ubuntu-dev`, with the CI flags. The
plan gets its Outcome and its Status, and is pushed with Steps 0 to 2: once, `git fetch` first, never forced. CI is not
waited for, and a run is looked at only once it has finished. A closing comment on flywheel-dag#98 says what was seen,
and the issue is closed by hand.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** Its notes would say that a restored `DelayNode` is warm only with a full buffer, and that a
  `RollingMinMaxNode` snapshot counts its ticks from the oldest sample the node covers, which versions before it restore
  right too.
- **flywheel-dag#102:** `DelayNode`'s window status reads full at the push that still gives its initial value, and
  `ZScoreNode`'s stats' status at the sample scored against window − 1 samples, in a node never restored as in one
  restored (Problem). It gets a plan of its own.
- **flywheel-dag#99:** a snapshot that lacks a key, for `EWMANode`, `DeltaNode`, `RateLimiterNode` and
  `LatchedDebounceNode`, and a `RollingMinMaxNode` snapshot whose values and ticks differ in length, or whose ticks are
  not whole numbers below `tick`, each greater than the one before.
- **flywheel-dag#100:** a store's restore that throws part-way leaves the nodes before the throw restored and the rest
  cold.

## Self-review — risks and assumptions

- **The plan needs flywheel-dag#88's fix first.** Step 1's tests use its helpers, and D2 relies on its restore keeping
  only the entries in the window: without it, a snapshot of a larger window still throws.
- **D2 changes what a snapshot's ticks count from,** the first sample taken to the oldest covered. Only the node's
  restore reads them, in any version, and nothing in the repo documents them; a program that read `tick` from the file
  as the count of samples taken would read the count covered.
- **D2 rests on the deques' rules comparing ticks by their difference,** the push's eviction and flywheel-dag#88's drop.
  The 81 and 45 cases check a restored node against a node of its window by the snapshot each saves, which holds both
  deques, and by 80 more samples; `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` checks a larger window's
  snapshot, and fails each change that moves `tick` and the ticks apart.
- **The subtraction cannot wrap.** A node holds no entry older than the oldest sample it covers, after a push and after
  a restore, since flywheel-dag#88's restore drops the entries older than its window. A damaged snapshot whose ticks are
  negative or fractional is flywheel-dag#99's.
- **D3 leaves 24 of its 75 cases as they are today,** for a snapshot written before the fix; its alternative closes them
  at the cost measured there.
- **D1 is exact for a snapshot of any version.** The node's value never reads `warm`, so a wrong flag misleads only a
  consumer of `isWarm()`.
- **The fill-on node is the reference.** The full node differs from it until the window fills, at pushes 21 to 23 here,
  which no restore can avoid: the snapshot does not hold the samples that left the smaller window. The issue says the
  two agree from push 25; they agree from 24, where both read 17.
- **flywheel-dag#99 lands after this plan,** in the order flywheel-dag#88, flywheel-dag#98, flywheel-dag#99,
  flywheel-dag#101, flywheel-dag#100. It makes four other nodes read every key first. Its D5 makes
  `RollingMinMaxNode::doRestoreState()` refuse a deque whose values and ticks differ in length, or whose ticks are not
  whole numbers below `tick`, each greater than the one before; the restore then counts the ticks it keeps from the
  oldest sample its window covers, as D2 saves them, and goes on from a `tick` of the count covered. This plan changes
  the node's `doSaveState()`, not its restore, and the snapshots it saves pass those checks. The rebase moves every tick
  the node keeps by one amount, and the pushes compare ticks only by their difference; it leaves `filled()` as it was
  too, so it changes no restored node's `filled()`, min or max. Measured on the final stack, with the files of the old
  form holding no `revision`, as no file written before the fix does, D3's 75 cases restore as D3 says, 51 right and 24
  early, and the same 75 saved by the fix all right. A snapshot written before the fix is rebased too: ticks 16 to 19
  and `tick` 20, from a node of 4 that took 20 samples, restore into a node of 4 as ticks 0 to 3 and `tick` 4, with
  `filled()` 4, as `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers` checks.
- **On the final stack,** all five prototypes in the landing order (`4917860` on branch `restore-protos`), this plan's
  `doSaveState()` stands as written, and its `DelayNode` rule as `warmNow`, which flywheel-dag#101 also reads for what
  the node keeps for its first cycle. The two suites pass, and every hand-made change fails the tests of its row, most
  of them more as well, as Step 1 records. A store's restore that throws puts back every node it restored, the one that
  threw included (flywheel-dag#100), so a test that restores through a store cannot see what a node's restore changed
  before it threw. `DelayNodeRefusesASnapshotThatLacksAKey` also gives the snapshot to the node's `restoreState()` alone
  (flywheel-dag#100's `expectRefusedAlone()`), and so fails `warm` read after the buffer changes, as do the JSON suite's
  `EveryStatefulNodeRefusesASnapshotThatLacksAKey` and `EveryStatefulNodeRefusesAValueOfAnotherType`.
- **The tests compare to the bit** nodes that run the same code on the same samples, so they hold under any compiler.
  The snapshots hold integer ticks and the samples, which JSON carries exactly.
- **Assumptions:** flywheel-dag#88's fix is committed; `build/relwithdebinfo-macos-arm64` is configured and current,
  with clang-tidy on; `ubuntu-dev` is up.

## Outcome

`8eae21f` changes only the delay restore and the min/max save in the engine; `610a05d` documents
their contracts. In the 4-to-8 case, min/max first reports full at sample 24 and the delay first
reports warm at sample 25, when it emits 17. A legacy min/max snapshot remains readable, with its
original coverage limitation when restored into a larger window.

Five new tests failed on the original headers; the same-window control and all existing tests passed.
With the fix, all 60 tests in the two suites passed. All twelve Step 1 mutations were caught and the
unmodified control passed. The failure sets matched the table except that saving capacity instead
of coverage also failed `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` for a partial window.

The strict macOS arm64 build passed all 145 CTest tests including clang-tidy, and benchmark invariants
matched the checked-in file. With `ubuntu-dev` unavailable, Ubuntu 24.04 arm64 in Docker ran the
strict GCC 13.3 build and all 93 CTest tests passed.
