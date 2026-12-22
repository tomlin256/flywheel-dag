# A Store's Restore That Throws Puts Back the Nodes It Restored

**Status: implemented.** D1 approved at snapshot fidelity, not bit-exact live-state fidelity. Linux checks are left to CI.
The measurements and alternative designs below describe the prototype.

**Original proposal. D1 is Rob's call:** my default puts a node back as exact as a restore of its own snapshot, and
every design that puts a `RollingStats` back exact in the rollback alone breaks the plan's bar (What it costs, D1). D2
to D4 below are my defaults, each one a place to edit before approving.

Closes [flywheel-dag#100](https://github.com/tomlin256/flywheel-dag/issues/100).

This plan is the last of five that change the restores, which land in the order flywheel-dag#88, flywheel-dag#98,
flywheel-dag#99, flywheel-dag#101 and flywheel-dag#100. It builds on two of them. flywheel-dag#99's plan
(`docs/plans/malformed_snapshot_fix_plan.md`) builds each bag of a node's state with its place, `node 'n'`, which an
error names, and adds the rows of stateful nodes in `tests/stateful_node_rows.hpp`, which this plan's test of every
class reads (D4). flywheel-dag#101's plan splits a restore in two: `IStatefulNode::restoreState()` changes the node's
state alone, and `dag::finishRestore(nodes)`, which a store calls with the nodes it restored, has them publish their
values and settle. This plan puts a node back with `restoreState()` and nothing else, so that it is as it was, and
calls `finishRestore()` only when no restore throws (D1), as flywheel-dag#101's plan asks of it.

The prototype is written on flywheel-dag#101's prototype, which carries flywheel-dag#88's, flywheel-dag#98's and
flywheel-dag#99's fixes. flywheel-dag#101's D9 leaves Rob the choice of where a node keeps the marks of a restore: in a
track of its own, 8 bytes in each stateful node, its default (A); or in a byte of `NodeBase`'s padding, with what the
sources held in a table for the process, under a lock (B). Each is a stack of commits on flywheel-dag#99's layer,
`84e23f1`, in which flywheel-dag#101's and this plan's alternate: on (A), flywheel-dag#101's `9588a22`, this plan's fix
`01a24e6`, flywheel-dag#101's `9758d16` for GCC, Step 1's restores alone `0214f9f`, flywheel-dag#101's closing design
for the keys it writes beside a node's state `d647371`, Step 1's checks of the store's error (D4) `4b4e84d`, and
flywheel-dag#101's `c452629`, `83e55e2` and `7e12981` from its review, the engine's outputs due when the store throws
(The fix) and its test `3f003f1`, flywheel-dag#101's `7fe288c` and `9bc7ed4`, also from its review, the comment of
`Engine::restoreState()` on what its own `finishRestore()` throws `cbbd07a`, flywheel-dag#101's `2a41ea9`, also from its
review, the comment of `restoreEach()` on what a node put back saves `02d83b0`, and flywheel-dag#101's `a788522`, the
engine's two comments on the marks of a restore worded again, and `57d1190`, also from its review, this plan's 15th test
and its wording in `restoreEach()`'s comment of when a node put back stops being unfinished `3154ba3`, and
flywheel-dag#101's `2306dba`, a clause in the comment of its test of what a publish lets go; on (B), `826914b`,
`203cd70`, `6a86571`, `b3d16e0`, `bdf8b9c`, `fbebaef`, `f1b1e9c`, `9a02ecf`, `b4a9d16`, `2beb49d`, `40db999`, `3c40f7d`,
`a319be2`, `5bf18cc`, `682546e`, `ba4fa56`, `8ac26da`, `ce2dc8f` and `9284d57`, in the same roles. (B) differs from (A)
in `dag.hpp`, `dag_timeseries.hpp` and `dag_timeseries.inl` alone. The fix is the same four files over both,
`dag_engine.hpp`, `dag_engine.inl`, `dag_state_store.hpp` and `dag_state_store.inl`, with the same tests: the rollback
calls `saveState()`, `restoreState()` and `finishRestore()` alone, which are the same under both. The top of each stack,
`2306dba` and `9284d57`, is the code as it stands once both plans have landed, under each of D9's designs, and this plan
describes it. A figure below is measured on `3f003f1` and `2beb49d`, unless it names its commit; over them
flywheel-dag#101's `7fe288c` has a node publish a restored value before its track changes, with a test, `9bc7ed4` words
that test's comments, `cbbd07a` changes comments alone, `2a41ea9` keeps a node unfinished, saving what its snapshot
kept, until a `publishRestored()` publishes the value its state gives or finds that it gives none, or it takes a sample,
`takeRestoreMark()` clearing only the mark that it was restored, and changes no track before what may throw, with four
tests, `02d83b0` and `a788522` change comments alone, `57d1190` adds a test of flywheel-dag#101's and comments,
`3154ba3` adds this plan's 15th test and words a comment, and `2306dba` changes a test's comment alone.

## Problem

`InMemoryStateStore::restore()` and `JsonFileStateStore::restore()` call each node's `restoreState()` in turn and let an
exception through, and `Engine::restoreState()` passes it on. The nodes before the one that threw hold the snapshot,
the one that threw holds whatever it changed before it threw, and the rest hold what they held. `IStateStore::restore()`
says only that it "Throws std::runtime_error on unrecoverable parse/version errors".

Measured at `ba87b87` with Apple clang 21: `EWMANode` `a`, a windowed node `w` and `EWMANode` `b` over one input take
the samples 1 to 20 with `w` at a window of 8, are saved, and are restored into a graph built fresh with `w` at 4,
through each store, called directly and through `Engine::restoreState()`, which finds them in the order `a`, `w`, `b`.
The four ways give the same:

| `w` | `restore()` | Then `a` | `w` | `b` |
|---|---|---|---|---|
| `RollingSumNode` | throws `RollingSumNode 'w': the snapshot holds 8 samples, more than the window of 4` | the snapshot's, an average of 19.000001907348633 | as built | as built |
| `RollingStats` | throws the ring buffer's `std::logic_error` | the snapshot's | 5 of the samples, with a count and a mean of 0 | as built |
| `DelayNode<double>` | the same | the snapshot's | 5 of the samples, not warm | as built |
| `ZScoreNode`, `OutlierGateNode` | the same, from their `RollingStats` | the snapshot's | as `RollingStats` | as built |
| `RollingMinMaxNode` | the same | the snapshot's | 5 entries in its min deque, none in its max | as built |
| `WindowNode<double>` | returns | the snapshot's | the 8 samples | the snapshot's |

The issue's case is the first row. With flywheel-dag#88's, flywheel-dag#98's and flywheel-dag#99's fixes,
`RollingStats`, `DelayNode`, `WindowNode` and the two nodes built on a `RollingStats` refuse the snapshot by name before
they change anything, as `RollingSumNode` does, and `RollingMinMaxNode` takes it at its own window. Each refusal leaves
`a` holding the snapshot, and `w` and `b` as they were. Measured on flywheel-dag#101's first commit on (A),
`9588a22`, in a graph that has taken 1, 2 and 3: `a` still gives its own 2.25 at an evaluation that brings no sample,
since the first half of a restore changes the state alone, and gives 11.500000953674316 at the next sample, 4, where a
twin never restored gives 3.125. A program that catches the exception and goes on runs a graph that is neither the
snapshot's nor its own, and nothing tells it which nodes took the snapshot. flywheel-dag#99 refuses more snapshots, so a
restore throws there more often.

## The fix

**A store puts back the nodes it restored when a restore throws (D1).** Before the first node changes, the store has
every node save its state into memory, one `detail::MapNodeState` each, as `InMemoryStateStore` keeps a snapshot, with
the place that store gives a node's bag (`node 'n'`). If a node's restore throws, each node the store restored before
it, and that node, restores what it saved, and the exception is rethrown as it was. A node the snapshot does not hold,
which the store skips with a warning, is not touched, and nor are the nodes after the throw. Every node is copied
before the first restore, not each just before its own, so that a node reached twice is put back: a `RollingStats`
that a `ZScoreNode` shares, and that an output reaches on its own, is restored through the z-score node's snapshot and
as itself (`discoverStatefulNodes()` lists it beside the z-score node), and a copy made before its own restore would
hold what the first restore left.

**A node put back is as it was.** The put-back is `restoreState()` and nothing else. flywheel-dag#101 makes that change
the node's state alone: not its value, not whether it is marked for re-evaluation, not what its consumers see; and a
node an earlier restore has readied to tell a sample from what its input held stays ready
(flywheel-dag#101's `ARestoredNodePutBackBeforeAStepTakesNoSample`). The second half, `finishRestore()`, is called by
`restoreEach()` once, with the nodes restored and no other, when no restore throws, and never after a put-back, as
flywheel-dag#101's plan says of this one. A node put back then holds the value it held, is marked only if it was, and
goes on as a node never restored, as far as its own save and restore keep its state (What the rollback leaves).
`ANodePutBackIsFinishedByNoRestore` counts what the restores publish, since a put-back that `finishRestore()` followed
would show in no value of a node that has run: the node would publish the value it holds and settle over a clean
input, and be a constant to a pass and to a reduction until its next sample (flywheel-dag#101's D3).

**What a node's state does not give is put back with it.** flywheel-dag#101 keeps, under keys beside the state, what a
node's state does not give (its D2): `delta`, the difference a `DeltaNode` published; `delayed`, the sample a warm
`DelayNode` published; `edge`, which with a `LatchedDebounceNode`'s latch gives its value; `standIn`, in place of one of
those three where the node holds a stand-in or a value a restore would not give back; and `sampled`, whether a
`ThresholdNode`, `DebounceCountNode` or `LatchedDebounceNode` has taken a sample. A node writes each wherever it
applies, and reads it through `detail::readsKey()`: where its bag holds it (`INodeState::contains()`), and, from a bag
that holds every key (`INodeState::holdsEveryKey()`), wherever it applies, so that one that is absent is refused by
name. Both default to no. The bag of a file without a revision, saved before flywheel-dag#101, does not hold every key,
and its nodes take stand-ins for the keys it lacks. The copy is each node's own `saveState()` into a
`detail::MapNodeState`, which, as `InMemoryStateStore`'s bag does, answers yes from `contains()` for every key a save
assigned, and from `holdsEveryKey()`, since only `saveState()` fills it; so the put-back reads every key the node wrote,
and lacks none that applies. The put-back is the first half alone: the node keeps what the keys give beside its state,
in place of whatever a restore kept before (in its track under (A), in its marks and an entry of the table under (B)),
and publishes nothing, so its value is the one it held, a value no key keeps included: one that is not finite
(flywheel-dag#104), or an integer a double does not give back (flywheel-dag#103). Until its next sample, the node saves
what it saved before the restore, the keys included, unless a later restore restores it: flywheel-dag#101's first half
leaves it unfinished, saving the state restored and what the keys gave, until a `publishRestored()` publishes the value
its state gives or finds that it gives none, or it takes a sample, and a restore that does not restore it leaves it so
(`ANodePutBackSavesWhatItSavedUntilItsNextSample`); at its next sample it lets go of what it kept and samples as a node
never restored. A bag that kept both defaults would read the keys as absent: the node would still hold its value, but a
save before its next sample would write `standIn` in place of the value, and the three would save as nodes that have
sampled. One that answered no `contains()` alone would read `standIn` as absent, and a node that wrote it would refuse
its copy for want of the value it stands in for. `EveryStatefulNodeTakesBackWhatItSaved` holds every row through a
put-back, and fails both (Step 1).

**A throw from `finishRestore()` goes through as it is,** and nothing is put back: every node then holds the snapshot,
which no node refused, and a node that published its value before the throw holds that value. It throws only when an
allocation fails, or when a node's `doRestoredValue()`, `heldValue()`, `givenSince()` or equality policy throws
(flywheel-dag#101's plan). The call is outside the `try` around the restores, so the rollback never runs for it.

**Only a restore of its own finishes a node put back.** Through an `Engine`, a store of one's own that calls
`restoreState()` alone has every node it restored finished by `Engine::restoreState()` once it returns `true`
(flywheel-dag#101's net): the first half marks a node restored and unfinished, and the engine reads the marks through
`IStatefulNode::takeRestoreMark()`, which clears only the mark that the node was restored; the node stays unfinished
until a `publishRestored()` publishes the value its state gives or finds that it gives none, or it takes a sample. A
put-back is a first half, so a node put back is left marked. The engine takes every node's restore mark before its store
runs, so a later restore finishes a node put back only if its own store restores it; when the store throws, the engine
finishes nothing. `putBack()` clears no mark. The rollback rests on both. `ANodePutBackIsFinishedByNoRestore` holds both
through `InMemoryStateStore`, and flywheel-dag#101's `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` through a store
that puts its nodes back by `restoreState()` alone, as `restoreEach()` does: the hand-made change that leaves out either
fails both (Step 1).

**The engine makes every output due when the store throws,** as it does once the store returns `true`, and marks them
before its own `finishRestore()`. A node's publish leaves its own dirty mark as it was, so one that published its value
and is clean when a `finishRestore()` throws part-way, the store's or the engine's, holds that value as a restored node
does, and its output would not deliver it: its callback would miss the value until the value moved again, while the
consumers the node invalidated delivered theirs. With every output due, the next cycle delivers it. After a put-back,
which publishes nothing, or a file that cannot be read, no node's value has changed, and an output delivers only a value
its callback has not had. It costs one statement in a handler on the restore path and one moved before the engine's
`finishRestore()`, and nothing on a cycle's path. `ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep`
holds both (Step 1).

**It is written once, in `IStateStore`, and each store calls it (D2):**

```cpp
protected:
    template<typename RestoreOne>
    static void restoreEach(const std::vector<std::shared_ptr<IStatefulNode>>& nodes, const RestoreOne& restoreOne);
```

`restoreOne(node)` restores one node from the store's snapshot and returns `true`, or returns `false` for a node the
snapshot does not hold. `InMemoryStateStore::restore()` and `JsonFileStateStore::restore()` pass the body of the loop
they have, and leave the call of `finishRestore()` to `restoreEach()`; a store of one's own does the same, and gets both
halves of a restore and the rollback from the one call. `MapValue` and `MapNodeState` move from `InMemoryStateStore`'s
private section to `dag::detail`, beside `JsonNodeState`, so that `IStateStore` can hold them, with flywheel-dag#101's
`contains()` and `holdsEveryKey()` and their comments. A bag is built with its place and is neither copied nor moved, so
the copies are kept in a `std::deque`. No code outside the header names them.

**A node that does not take back what it saved is named (D3).** The other nodes are still put back, and the restore
throws `std::runtime_error` that names the node and both errors, with the one that stopped the restore nested
(`std::throw_with_nested()`):

```cpp
"IStateStore: the restore threw (" + first + "), and node '" + node
    + "' threw when put back (" + second + "): the nodes hold part of the snapshot"
```

No engine node throws there. Every row of `tests/stateful_node_rows.hpp`, the 14 classes that derive `StatefulNodeBase`
and the four templates at `std::int64_t` as well, at each size its `make()` takes among 0, 1 and 3, given back its own
state after each of 0 to 40 samples by a put-back, through `restoreState()` alone from a `detail::MapNodeState`,
throws nothing and saves the same snapshot again (D4).

**The contract says what a throw leaves.** `IStateStore::restore()` keeps flywheel-dag#101's first sentences, that a
store calls `finishRestore()` with the nodes it restored and no other, and that through an `Engine` the engine finishes
the nodes of one that leaves any unfinished, and says what it throws:

```cpp
    /// Throws std::runtime_error if the snapshot cannot be read, and what a
    /// node's restoreState() throws for a snapshot it cannot take: either way
    /// the nodes then hold the state they held before the call. Throws what
    /// finishRestore() throws, the nodes then holding the snapshot. A store
    /// does all of this through restoreEach(), which says what each throw
    /// leaves.
```

`restoreEach()`'s own comment says the rest:

```cpp
    /// Calls restoreOne(node) for each of `nodes`, in order, once every node
    /// has saved its state in memory. restoreOne returns true if it restored
    /// the node, and false if it left it as it was, for a node the snapshot
    /// does not hold. If no call throws, finishRestore() is called once with
    /// the nodes restored, and what it throws is let through, the nodes then
    /// holding the snapshot. If a call throws, each node restored before it,
    /// and the node it was called for, is given back what it saved through
    /// restoreState() alone, and the exception is rethrown as it was; no other
    /// node is touched, and finishRestore() is not called. A node given back
    /// its state is as its restoreState() leaves it: one that derives
    /// StatefulNodeBase as it was, its value, whether it is dirty and what its
    /// consumers see, and a node of one's own that keeps the defaults of
    /// publishRestored() and settleRestored() marked for re-evaluation
    /// (IStatefulNode::restoreState()). A node with a second half is left
    /// unfinished, saving what it was given back until it is restored again, a
    /// publishRestored() publishes the value its state gives or finds that it
    /// gives none, or it takes a sample; it forgets the restore when the next
    /// Engine::restoreState() asks, before its store runs, but stays
    /// unfinished, so that only a restore of its own finishes it
    /// (IStatefulNode::takeRestoreMark()). Its state is what its own save and
    /// restore keep, every key the save wrote included, since the bag it saves
    /// into answers contains() for each: a RollingStats whose window has turned
    /// over goes on within rounding, as its class comment says of any restore,
    /// and a value of a 64-bit type above 2^53 comes back rounded
    /// (flywheel-dag#103). A node reached twice, as a RollingStats that a
    /// ZScoreNode shares and an output reaches, is saved twice before either
    /// restore changes it.
    ///
    /// A node that throws when it is given back its state leaves the nodes
    /// holding part of the snapshot. The other nodes are still put back, and
    /// restoreEach() throws std::runtime_error naming that node and both
    /// errors, with the one that stopped the restore nested
    /// (std::nested_exception).
```

`Engine::restoreState()`'s comment, beside flywheel-dag#101's, says that it throws what the store's `restore()` throws,
which says what the nodes then hold, and then finishes nothing, and what its own `finishRestore()` throws, every node
the store restored then holding the snapshot; and that once `restore()` returns `true` or throws, every output is due at
the next cycle, which delivers the value its node then holds if its callback has not had it, one published before a
`finishRestore()` that threw part-way included. The comment on the engine's `due_` names `restoreState()` among what
sets it. `IStatefulNode::saveState()` asks that `restoreState()` take what it saves at any point of a run.

**What does not change:** `JsonFileStateStore` refuses a file it cannot read (not JSON; another version, though it reads
`version` as an `int`, so that 4294967297 passes as 1, flywheel-dag#115; a revision that is not an integer from 1 below
2^63, written as one; no `nodes`) before any node changes, so there is nothing to put back; the warning for a node the
snapshot does not hold; `restore()`'s `false` without a snapshot and `true` after one; every node's `restoreState()`;
`finishRestore()`; `Engine`'s code but `restoreState()`; every push path, and so everything `bench_hot_path` runs.

The fix and Step 1's tests are on both stacks, the engine's outputs due when the store throws and its test in `3f003f1`
and `2beb49d`; built with Apple clang 21 and the repo's warning flags. Measured on `3f003f1` and `2beb49d`, unless a
line says otherwise: the read-order changes on copies equal to them byte for byte, and the rest on copies whose code is
theirs, made before the engine change's comments took their wording there:

- All 136 tests of the three suites pass, 43, 32 and 61, on both: the 14 new ones, the two that hold that a graph that
  has run is as it was after a refusal included, and the 122 that flywheel-dag#101's prototype has there, its
  `JsonStoreTests.EveryStatefulNodeGivenBackItsStateAloneIsAsItWas`,
  `EngineStateTests.ARestoredNodePutBackBeforeAStepTakesNoSample` and
  `EngineStateTests.ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` among them; and so do the four other suites that
  restore a node, `test_timeseries`, `test_stateful_node_base`, `test_engine_stateful_discovery` and
  `test_dag_reduce_timeseries`, 122 tests. On `a788522` and `ba4fa56`, with the 15th test, all 142 of the three suites
  pass, 43, 38 and 61, on both. At the tops the three suites hold 143 tests, 43, 39 and 61, with flywheel-dag#101's test
  from `57d1190`, and on `3154ba3` and `ce2dc8f` they pass, as the four other suites' 122 do, with the sanitizers too
  (below).
- The whole tree passes on the Mac on `3154ba3` and `ce2dc8f`, which the tops differ from in a test's comment alone, 146
  of 146 `ctest` tests with clang-tidy and CI's flags, no warning, `bench_hot_path --invariants` matching; on `cbbd07a`
  and `a319be2`, below flywheel-dag#101's `2a41ea9` and `5bf18cc`, and on `7fe288c` and `40db999`, which hold the engine
  change, 146 of 146 `ctest` tests with clang-tidy, and `bench_hot_path --invariants` matched; on `83e55e2` and
  `9a02ecf`, without the engine change, 146 of 146 with clang-tidy; and on `d647371` and `bdf8b9c` with no warning,
  `bench_hot_path --invariants` matching. The other 34 suites, 849 tests, passed with the fix at `01a24e6`.
- AddressSanitizer and UndefinedBehaviorSanitizer (Apple clang, `detect_stack_use_after_return=1`) report nothing in the
  three suites, on both, and on `3154ba3` and `ce2dc8f` nothing in the seven suites that restore a node, 265 tests on
  each, the three suites' 143 among them.
- clang-tidy 23.1.7 with the repo's `.clang-tidy` finds nothing in the three suites' units on `3f003f1`, the headers
  included; a control with two findings fails, alone and appended to `test_engine_state.cpp`, which the engine change
  adds a test to. On `d647371` the same held with the checks of D4 and without them, the control appended to
  `test_dag_state_store.cpp`. The files the fix changes are the same on `2beb49d`. On `a788522`, with the 15th test, it
  finds nothing in `test_engine_state.cpp`'s unit, and the control reports.
- GCC 13.3 in `ubuntu-dev` on aarch64 built `9758d16` and `6a86571`, the fix and its 13 tests on each, `d647371` and
  `bdf8b9c`, and `7fe288c` and `40db999`, which hold the engine change, each with no warning and 94 of 94 `ctest` tests,
  `bench_hot_path --invariants` matching on the last four; `7fe288c` and `40db999` with CI's flags, and no CMake warning
  either. `cbbd07a` and `a319be2` differ from them in comments alone: flywheel-dag#101's in its test, and this plan's of
  `Engine::restoreState()` and of the engine test file's list; `3154ba3` and `ce2dc8f` add flywheel-dag#101's `2a41ea9`
  and `5bf18cc`, which change its code and none of the fix's, and comments and tests, this plan's 15th test among them,
  and GCC built them with CI's flags, with no CMake or build warning and 94 of 94, `bench_hot_path --invariants`
  matching.

## What the rollback leaves

- **On a graph that has not run,** as a program restores one at its start, every node is as built. An engine whose
  `RollingSumNode` refuses the snapshot then gives the 90 callbacks of 30 samples that a twin never restored gives, to
  the bit, with the fix (`ARefusedRestoreLeavesAGraphThatHasNotRunAsItWas`); without it, on `9588a22`, 30 of the 90
  differ, the first `a` = 10.000000953674316 for the twin's 1.
- **On a graph that has run,** each node put back is as it was, as flywheel-dag#101's `restoreState()` leaves it: no
  node is marked for re-evaluation, and a step that brings no sample delivers nothing, every output being due and every
  value the one its callback has had, and the steps after deliver what a twin never restored delivers. After 10 samples
  (`ARefusedRestoreLeavesAGraphThatHasRunAsItWas`): the step with no sample fires no callback, and the 60 callbacks of
  the 20 samples after it are the twin's to the bit. Without the fix, on `9588a22`, that step fires nothing either, `a`
  holding the snapshot's state but its own value, unmarked; then `a` differs from the twin's at each of the 20 samples
  after it, the first 15.000000953674316 for 10.0009765625. Where `restoreState()` marks the node, as on
  flywheel-dag#99's `84e23f1`, the put-back marks each node it gives back its state, the one that refused included, and
  each takes its input's held value as a sample again: there, with the fix, the step fired `a` = 9.5009765625 and `w` =
  37, where the twin's fires nothing, and over the 20 samples after it `a` differed from the twin's at every one and `w`
  at 2. That is why this plan lands after flywheel-dag#101.
- **A node of one's own** is put back as its `restoreState()` leaves it. One that keeps the defaults of
  `publishRestored()` and `settleRestored()` marks itself there, as flywheel-dag#101 asks of it, and is put back
  marked.
- **What a node's state does not give,** under flywheel-dag#101's keys beside the state, is put back with it (The fix):
  the difference a `DeltaNode` published, the sample a warm `DelayNode` published, a `LatchedDebounceNode`'s edge, the
  stand-in in place of one of those, and whether a `ThresholdNode`, `DebounceCountNode` or `LatchedDebounceNode` has
  taken a sample. Every row of `tests/stateful_node_rows.hpp`, put back after each of 0 to 40 samples, saves what it
  saved, those keys included, on both stacks (`EveryStatefulNodeTakesBackWhatItSaved`). The node publishes none of it:
  the value it holds is the one it held, and what it kept goes at its next sample, unless a restore of its own replaces
  it first.
- **A `RollingStats` whose window has turned over** goes on within rounding of a twin once put back, as its class
  comment says of a restore with a full window: the snapshot holds the samples and not the front and back, which the
  next sample rebuilds. So do the `ZScoreNode` and `OutlierGateNode` built on one. Put back once after 3,001 samples
  into a window of 1,000, by a restore that a `RollingSumNode` after it refuses, its `mean()` and `stddev()` differ from
  a twin's in 1,844 of 2,000 readings over the next 1,000 samples, by at most 24 ulp, and a `ZScoreNode`'s value, the
  sample less the mean over the deviation, by up to 14,281 ulp where the sample is near the mean. Put back before the
  window first fills, or at exactly a full window, nothing differs. Measured on `3f003f1`.
  flywheel-dag#101's test of every row holds these three classes, saved after their window has filled, within
  window × 2^−50 of the largest of 1 and the two magnitudes, in the value and in every saved number, and every other
  row to the bit. That is the standard D1 holds a put-back to, as exact as a restore of the node's own snapshot, as
  flywheel-dag#85's D2 holds a restore of a `RollingStats`; the designs that would make it exact, and why that is
  Rob's call, are in D1.
- **A node over `std::int64_t`** holding a value above 2^53 is put back rounded, as its own save and restore rounds it
  (flywheel-dag#103): a `DelayNode<std::int64_t>` of 1 that holds 2^53 + 3 is put back holding 2^53 + 4, and a
  `DeltaNode<std::int64_t>` beside it gives 1 at the next sample, 2^53 + 5, where a twin gives 2, on `3f003f1`. A fix
  for flywheel-dag#103 reaches the rollback, which saves and restores.
- **Where a restore may run (flywheel-dag#107).** The rollback reads every node's state, through `saveState()`, on
  every restore, and writes it back after a throw, so a restore is safe where a save and a restore are: between cycles,
  on the thread that runs them. flywheel-dag#107 is that neither `Engine::saveState()` nor `restoreState()` is refused
  inside a cycle or on another thread. A restore from another thread while a cycle runs already writes state the eval
  thread reads; the copy adds reads of that state, the race flywheel-dag#107 measures for a save. flywheel-dag#101
  refuses `Engine::restoreState()` inside a cycle, so through the engine the rollback does not run inside one; a
  store's `restore()` called from an output callback, or from another thread, is not covered. A fix for
  flywheel-dag#107 decides where a restore may be called, and changes nothing in the rollback.

## What it costs

**The plan's bar:** nothing on the hot path, and at a restore a copy no more than a snapshot of the nodes it copies,
what each node's own `saveState()` writes into the bag an `InMemoryStateStore` keeps. The copy is made on every restore,
the ones that succeed included, for the one that throws, so the plan holds it to what a program already pays to save the
same nodes into memory. The rollback meets both: the restore alone changes, and `bench_hot_path` never calls it; the
copy is that save. The engine's outputs due when the store throws add a handler of one statement to
`Engine::restoreState()`, which runs only for a throw, and nothing to a cycle. Every design that puts a `RollingStats`
back exact to the bit in the rollback alone breaks the second (D1).

At the restore, without the rollback on `9588a22` and with it on `01a24e6`, whose restore includes `finishRestore()`;
on the Mac with Apple clang 21 at `-O2`, with nothing else running: 10,000 `RollingStats` with windows of 1,000,
restored into a graph built fresh; the medians of 9 restores in each of 3 sessions that alternate the two builds; memory
from a build that counts allocations, as the peak beyond the fresh graph:

| | flywheel-dag#101's headers | With the rollback |
|---|---|---|
| `InMemoryStateStore::restore()` | 16.6 to 17.2 ms, 1.1 MB | 20.4 to 20.6 ms, 9.6 MB |
| `JsonFileStateStore::restore()`, a file of 271.6 MB | 1,368.8 to 1,373.6 ms, 163.4 MB | 1,367.1 to 1,368.7 ms, 171.8 MB |

The rollback's own work is the copy of every node, made on every restore: 2.0 to 2.1 ms and 8.4 MB for those nodes built
fresh, and 5.7 to 6.0 ms and 86.5 MB for the same nodes after 1,007 samples, their windows full and turned over, on a
graph that has run, whose nodes hold 240.3 MB. Each bag carries its place and each value its key (flywheel-dag#99).
The commits since `01a24e6` write no key more into these graphs' snapshots: none of their nodes writes `sampled`, and a
warm `DelayNode` among them writes the `delayed` it wrote, not `standIn`. For 2,000 each of `RollingStats`,
`RollingSumNode`, `DelayNode<double>`, `WindowNode<double>` and `RollingMinMaxNode`, the copy takes 1.2 to 1.3 ms and
5.1 MB fresh and 10.0 to 11.3 ms and 68.3 MB full; the restore goes from 27.9 to 28.0 ms to 30.3 to 30.4 ms in memory,
with a peak of 32.5 MB to one of 37.7 MB, and from 1,109.7 to 1,131.9 ms to 1,110.1 to 1,139.6 ms from a file of
217.9 MB, with a peak of 162.9 MB to one of 168.0 MB.

In memory the rollback adds 3.4 to 3.8 ms a session to the restore of the 10,000 `RollingStats`, and 2.4 to 2.5 ms to
that of the mixed graph, of which the copy is 2.0 to 2.1 ms and 1.2 to 1.3 ms. From a file no session tells it from the
two builds' layout: with the rollback the restore took 1.7 to 6.1 ms less for the 10,000 `RollingStats`, and from 21.8
ms less to 26.2 ms more for the mixed graph, and the builds that count allocations put it 14.1 and 20.3 ms more: the
layout of each build moves a restore from a file by more than the copy takes.

## Decisions to confirm

- **D1. Roll back: a store puts back the nodes it restored when a restore throws, through `restoreState()` alone, from
  a snapshot of them in memory. Rob's call, for how exact a put-back must be (below).** It needs nothing new of a
  node: each node's `restoreState()` takes what its `saveState()` gave, which every class does (D4), and a node may
  change part of its state before it throws, since it is put back too. A test's node that does is put back. With
  flywheel-dag#101's `restoreState()`, a node put back is as it was, as exact as a restore of its own snapshot (What
  the rollback leaves). It costs the copy above, on every restore, within the plan's bar. The alternatives:
  - *Check first:* a new `IStatefulNode` member that reads and checks a snapshot and changes nothing, called on every
    node before the store restores any, with a default that accepts for a node of one's own. Each of the 14 classes
    splits its restore into that check and a change that cannot throw: every key, type and length checked in two places,
    kept in step by hand, flywheel-dag#101's keys beside a node's state among them. The extra read of every node's
    samples costs 2.4 to 2.6 ms in memory and 35.9 to 36.7 ms from a file for the 10,000 `RollingStats` above, on
    `01a24e6`, and no memory beyond a node's own. On its own it leaves the issue open wherever a check misses what its
    restore refuses: a node of one's own without one, a check that falls out of step with its restore, an allocation
    that fails in the change.
  - *Both:* the check in front of the copy, at both costs and with the 14 checks.
  - *An exact copy:* a new `IStatefulNode` member that copies the node's own state object, which `StatefulNodeBase`
    gives every class and which falls back to `saveState()` and `restoreState()` for a node of one's own. It closes
    what the bags leave: a `RollingStats`, `ZScoreNode` or `OutlierGateNode` put back after its window has turned over
    goes on as a twin to the bit, and a value above 2^53 is not rounded. Measured on a scratch copy of `01a24e6` whose
    `StatefulNodeBase` hands out its state object, for the 10,000 `RollingStats` above: 7.3 ms and 236.2 MB
    built fresh, and 7.9 ms and 236.2 MB after 1,007 samples, since a `RollingStats` holds its front at its window's
    size from construction, where the bags take 2.7 ms and 8.4 MB, and 6.8 ms and 86.5 MB, in the same run: 28 and
    2.7 times a snapshot, which breaks the plan's bar. Copied only for a node whose window has turned over, it takes
    the bags' 8.4 MB on a graph that has not run, and the state object's 236.2 MB, 2.7 times the bags, after 1,007
    samples. It must also give back what flywheel-dag#101 keeps beside a node's state, a track of the node's own under
    (A) and marks and an entry of a table under (B), so the fix would no longer be the same over both.
  - *The contract alone:* `IStateStore::restore()` and `Engine::restoreState()` say that a throw leaves the nodes before
    it restored, and that a program starts again from a fresh graph. No code, and the issue stays open. D1 meets the
    plan's bar (What it costs), so the contract alone is no fix.

  What decides: whether the copy on every restore is worth covering every throw, a node of one's own and a check that
  falls out of step included. Once flywheel-dag#101's `restoreState()` changes the state alone, a refusal under D1
  leaves the nodes as a check first would, but for the marks of a restore, that a node was restored, which the next
  `Engine::restoreState()` forgets, and that it is unfinished, saving what the first half keeps beside its state until a
  restore of its own finishes it or it takes a sample, and a put-back's rounding (What the rollback leaves), so
  check-first saves the copy, and that rounding where its check catches the refusal. And how exact a put-back must be,
  which is Rob's call.

  **Why the standard is a put-back as exact as a restore of the node's own snapshot.** A put-back is that restore: the
  node's own save, given back the one way the engine gives a node a state. flywheel-dag#85's D2, approved, holds a
  restore of a `RollingStats` to that standard: restored after its window has turned over, a node splits the window
  where the one saved did not, and goes on within rounding, not to the bit. Had no node refused, the program would hold
  the snapshot's graph, to that standard; held to it too, the rollback gives the program back its own graph as exactly
  as a restore gives any graph. Putting back through `restoreState()` keeps the rollback in step with every fix to a
  node's restore, which reaches a put-back as it reaches every restore, one for flywheel-dag#103 among them. A node of
  one's own is put back through its own save and restore under every design here, so it is the one standard the rollback
  can hold every node to. And no put-back of a `RollingStats` more exact than that fits the bar in the rollback alone:
  an exact one has to hold what a snapshot leaves out, the node's front, whose suffixes take 16 of the 24 bytes a slot
  that its class comment counts, where a snapshot holds the sample's 8. The exact copy, made for every node or only
  where a window has turned over, breaks the bar. Checking first leaves a node untouched where its check catches the
  refusal, at the costs above, and a node is still put back within rounding after a throw no check catches.

  The design that would close it within the bar changes the node, not the rollback: flywheel-dag#85's D2 named a seventh
  key, the front's size, which it says rebuilds the split exactly, and declined it because reading a snapshot written
  without the key needs `INodeState::contains()`, an addition to a public interface, which flywheel-dag#101 makes. It
  would change every snapshot of a `RollingStats` and every restore of one, a put-back with them, and leave the rollback
  as it is. To be exact, its rebuilt front must round as the flip's did, which two copies of one update need not do
  (flywheel-dag#90). It is outside this plan, tracked as flywheel-dag#114, and reopening flywheel-dag#85's D2 is Rob's.
- **D2. The rollback is `IStateStore::restoreEach()`, protected, which each store calls.** The engine's two stores call
  it, and a store of one's own reaches it, and `finishRestore()` with it, with one call and the contract
  `IStateStore::restore()` states. A store of one's own that does not call it keeps today's behaviour. The
  alternatives:
  - *A copy in `Engine::restoreState()`,* around `store_->restore()`, which reaches every store through the engine. It
    cannot tell which nodes the store restored, so it puts back all of them, a node the snapshot does not hold included;
    it does nothing for a store's `restore()` called directly; and through the engine's two stores it copies every node
    twice: another 2.0 to 2.1 ms and 8.4 MB fresh, 5.7 to 6.0 ms and 86.5 MB full, for the 10,000 `RollingStats` above.
  - *`IStateStore::restore()` made non-virtual,* around a new virtual that restores one node. Every store gets the
    rollback, and every store of one's own must be rewritten, since `restore()` is the one member a store implements.

  What decides: whether a store of one's own is reached through its contract (D2), covered from the engine, or forced.
- **D3. A node that does not take back what it saved: `std::runtime_error` that names it and both errors, the first
  nested.** The first error is not lost: `std::rethrow_if_nested()` gives it back as thrown, of whatever type. Every
  other node is still put back, so the nodes hold as little of the snapshot as they can. No engine node throws there
  (D4). The alternatives: a type of its own, derived from `std::runtime_error`, so that a caller can tell by type the
  one throw after which the graph must be built again; `std::terminate()`; or the first error rethrown alone, which
  hides that the nodes hold part of the snapshot. What decides: whether a caller needs to catch that case by type.
- **D4. `NodeStateTests.EveryStatefulNodeTakesBackWhatItSaved` beside flywheel-dag#101's
  `JsonStoreTests.EveryStatefulNodeGivenBackItsStateAloneIsAsItWas`.** The rollback rests on every node taking back what
  it saved, at any point of a run, from the bag the rollback keeps, through `restoreState()` alone. So this plan's test
  gives each row of `tests/stateful_node_rows.hpp`, 36 nodes over its 18 rows and their sizes, after each of 0 to 40
  samples, its own snapshot twice: through an `InMemoryStateStore`'s restore, 1,476 restores, of which none may throw;
  and, in a second node given the same samples, through a restore of the same kind that a `LevelNode` after it refuses,
  so that the store puts it back from the copy, 1,476 put-backs. After each, the node saves what it saved, compared as
  JSON, exactly, D2's keys of flywheel-dag#101 included; and each put-back's restore throws the `LevelNode`'s refusal
  as it was thrown, nothing nested, which the store does only once every node has taken back its copy. A node that
  refuses its copy changes nothing, and it was restored from the same state just before, so only the error shows it.
  So the test fails where the copy's bag does not answer as `InMemoryStateStore`'s does, whether the node then reads
  its copy otherwise or refuses it (Step 1). Those samples take each row at `std::int64_t` through the type's least and
  greatest values.
  flywheel-dag#101's test holds what a node given back its state through `restoreState()` alone does next, as the
  put-back gives it: at its largest size, after 1, 3 and 20 samples, with and without a sample waiting, through the JSON
  store's bag, its value is the same object, it is dirty only if it was, and it goes on as a twin for 5 samples, to the
  bit or, for `RollingStats`, `ZScoreNode` and `OutlierGateNode` saved after their window has filled, within window ×
  2^−50. Neither does the other's work: this one holds the in-memory bag and the put-back itself, every size and every
  count from 0, and the state to the bit; flywheel-dag#101's holds the values and whether a node is dirty.
  `test_stateful_restore_list`, which flywheel-dag#99's plan registers, holds the rows to the classes, so a class added
  later fails there until it has a row, and both tests then hold it; this plan registers no list. The alternatives:
  - *flywheel-dag#101's test alone,* which reads its rows through the JSON store's bag, at one size and three counts.
  - *The store's restore alone,* without the put-back: then only flywheel-dag#99's two tests of every node would put a
    copy back, of each row after 0 and after 3 samples, through the JSON store. They fail the same changes to the
    copy's bag, but the one that answers no `contains()` only at `DeltaNode<std::int64_t>` after 3 samples, their one
    node that writes `standIn`.
  - *The put-back from a `dag::detail::MapNodeState` of the test's own,* in place of the refused restore. It names the
    bag the fix moves to `dag::detail`, so its suite does not compile against the headers before the fix, and the tests
    that fail there cannot be told apart; the refused restore reaches the same `restoreState()` from the same bag, and
    compiles against both. Step 1's restores alone in the earlier plans' in-memory tests name it too, and so come after
    the fix.

## Steps

Every commit subject is scoped to flywheel-dag#100 in the repo's `type(#N): …` form; the subjects below omit the scope.
Steps 1 and 2 end with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with `-Werror`
(the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on. Step 1 starts once
flywheel-dag#101 has landed: the two tests of a graph that has run rest on its `restoreState()`,
`ANodePutBackIsFinishedByNoRestore` on its engine and its `CountedSumNode`, and `restoreEach()` calls its
`finishRestore()`.

### Step 0 — Approval

The plan is committed as Proposed and pushed with the work, once approved. A comment on flywheel-dag#100 gives its path.

**Done when:** `git status` is clean on that commit and the issue carries the path.

Commit: `docs: add plan for putting back the nodes a refused restore reached`.

### Step 1 — The fix, tests first

In `tests/test_dag_state_store.cpp`, which includes `stateful_node_rows.hpp`, a stateful node of the test's own,
`LevelNode` (a `NodeBase` and an `IStatefulNode`), holds a level and a count. Its restore takes the level before it
reads the count, as a restore that does not read every key first does, and it can be told to throw at its n-th
restore, a `std::runtime_error` or the `int` 7, as a node that does not take back what it saved would, or to throw from
its `publishRestored()`, the first step of the second half. In the `InMemoryStoreTests`, beside the store's other
tests:

| Test | Asserts |
|---|---|
| `ARefusedRestoreLeavesEveryNodeAsItWas` | `a`, `w` and `b` saved after 1 to 20 with `w` at 8, given to a graph at 4 that has taken 1, 2 and 3 beside a twin, with `w` each of `RollingSumNode`, `RollingStats`, `DelayNode<double>`, `WindowNode<double>`, `ZScoreNode` and `OutlierGateNode`: the restore throws the node's refusal, no node is marked for re-evaluation, and `a`, `w` and `b` give the twin's values to the bit at an evaluation that brings no sample and for 9 more samples |
| `ARestoreThatThrowsPutsBackTheNodeThatThrew` | a `LevelNode` given a snapshot without its count throws `INodeState: node 'n': key absent: 'count'` and keeps its level |
| `ARestoreThatThrowsDoesNotTouchANodeTheSnapshotDoesNotHold` | `p`, `x` and `r`, each evaluated, with `x` not in the snapshot and `r`'s lacking its count: the restore throws, `x` is not marked and keeps its level, `p` is put back and marked, as its own restore marks it, and `r` is put back |
| `ARefusedRestorePutsBackANodeReachedTwice` | a `RollingStats` `s` of 4 that a `ZScoreNode` `z` shares, given `z`'s snapshot of 4 samples and `s`'s of 8, in the order `z`, `s`: the restore throws `RollingStats 's': the snapshot holds 8 samples, more than the window of 4`, `s` holds 3 samples with a mean of 2, and `z` and `s` agree with a twin pair to the bit for 9 more samples |
| `ANodeThatDoesNotTakeBackItsStateLeavesPartOfTheSnapshotAndSaysSo` | `p`, which throws at its second restore, an `EWMANode` `q` and `r`, whose snapshot lacks its count: the restore throws, to the letter, `IStateStore: the restore threw (INodeState: node 'r': key absent: 'count'), and node 'p' threw when put back (LevelNode 'p' refuses restore 2): the nodes hold part of the snapshot`, with `r`'s error nested; `p` holds the snapshot's level, `r` its own, and `q` agrees with a twin. A `p` that saves no count, put back, is named with the store's `INodeState: node 'p': key absent: 'count'` |
| `AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack` | a node that throws 7: the restore rethrows 7 once the other node is put back; a node that throws 7 when put back is named with `an exception that is not a std::exception`; and the restore's own 7 is named so, and nested |
| `ARestoreWhoseSecondHalfThrowsLeavesTheSnapshot` | `p` and `q`, whose `publishRestored()` throws: the restore throws `LevelNode 'q' refuses to publish` as it is, and `p` and `q` hold the snapshot's levels |

And in the `NodeStateTests`:

| Test | Asserts |
|---|---|
| `EveryStatefulNodeTakesBackWhatItSaved` | each row of `stateful_node_rows.hpp` at each of its sizes, 36 nodes, after each of 0 to 40 samples: saved to an `InMemoryStateStore` and restored into itself, 1,476 restores, none of which throws; and a second node given the same samples, saved beside a `LevelNode` that refuses its restore and restored with it, so that the store puts it back, 1,476 put-backs, each restore throwing the `LevelNode`'s refusal as it was thrown, `LevelNode 'r' refuses restore 1` with nothing nested; each node then saves the same state again, compared as `JsonFileStateStore` writes it, flywheel-dag#101's keys beside the state included (D4) |

The middles of `ARefusedRestoreLeavesEveryNodeAsItWas` are built through plain functions, not `std::function`: GCC 15
warns where a `std::function` that holds a lambda with no capture is copied (`docs/engine_rules.md`). The comment in
`NodeStateTests.WriteReadDouble` that calls `MapNodeState` private to `InMemoryStateStore` says that it is
`detail::MapNodeState`, not part of the interface.

In `tests/test_json_state_store.cpp`:

| Test | Asserts |
|---|---|
| `JsonStoreTests.ARefusedRestoreLeavesEveryNodeAsItWas` | the issue's graph, `a`, `sum` at 8 and `b`, given to a graph at 4 that has taken 1, 2 and 3: the restore throws `RollingSumNode 'sum': the snapshot holds 8 samples, more than the window of 4`, and each node then saves what it saved before |
| `JsonStoreTests.AFileThatCannotBeReadLeavesTheNodesUntouched` | a file that is not JSON, one of version 99 and one without `nodes`: each throws `std::runtime_error`, and the node is not marked, holds no mark of a restore (`takeRestoreMark()`), and keeps its value |

In `tests/test_engine_state.cpp`, an engine whose `restoreState()` is refused, with outputs `a`, `sum` and `b` in the
first two tests, and in the third with flywheel-dag#101's `CountedSumNode`, which counts the values its restores
publish; and in the fourth an engine whose restore's second half throws, at a running sum of the test's own,
`SumNodeThatCannotPublish`, whose `doRestoredValue()` throws. flywheel-dag#101, which lands first, has a running sum
whose `doRestoredValue()` throws while a flag holds, `SumNodeThatMayNotPublish`: as it lands, the test uses that sum
with its flag set, in place of a class of its own. The fifth restores into an engine three times: a restore whose second
half throws at a `SumNodeThatMayNotPublish` whose flag is set, before it reaches a `DeltaNode` and a `ThresholdNode`; a
restore that a `RollingSumNode` after them refuses, which puts them back; and a restore from a store that holds no
snapshot.

| Test | Asserts |
|---|---|
| `EngineStateTests.ARefusedRestoreLeavesAGraphThatHasNotRunAsItWas` | 30 samples then give 90 callbacks, equal to a twin's |
| `EngineStateTests.ARefusedRestoreLeavesAGraphThatHasRunAsItWas` | after 10 samples: no node is marked for re-evaluation, a step that brings no sample delivers nothing, and 20 more samples give 90 callbacks in all, equal to a twin's |
| `EngineStateTests.ANodePutBackIsFinishedByNoRestore` | `first`, restored before `w` refuses, is put back: the refused restore publishes nothing of it, and a later restore whose snapshot holds `second` alone publishes `second` once and `first` not at all |
| `EngineStateTests.ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep` | outputs `a`, an `EWMANode`, and `b`, a `SumNodeThatCannotPublish`, saved after 1, 2 and 3 and restored into a graph that has taken 1, through `InMemoryStateStore`, whose `finishRestore()` throws at `b`, and through flywheel-dag#101's `RestoreOnlyStore`, which restores by `restoreState()` alone and leaves the engine's `finishRestore()` to throw there: the restore throws, and the next step, which brings no sample, delivers `a`'s restored 2.25 and nothing of `b` |
| `EngineStateTests.ANodePutBackSavesWhatItSavedUntilItsNextSample` | a `SumNodeThatMayNotPublish` `m`, a `DeltaNode` `d` and a `ThresholdNode` `t`, saved after 1 and 4, restored into a graph whose `m` has its flag set, whose `d` has taken 2 and 9 and whose `t` has taken nothing, through `InMemoryStateStore` and through flywheel-dag#101's `RestoreOnlyStore`: the second half throws at `m`; then `d`, `t` and `w`, saved after 1 to 10 with `w` at 8 and `t` given nothing, restored into that graph, whose `w` is at 4: the restore throws `RollingSumNode 'w': the snapshot holds 8 samples, more than the window of 4`; then a restore from a store that holds no snapshot. After each restore `d` saves the difference 3 and `t` that it has sampled, what the first snapshot kept, not the 7 `d` holds or that `t` has not sampled; after the next sample, 10, `d` saves 6, the difference from the state it was put back with, and `t` that it has sampled |

No list is registered: `test_stateful_restore_list`, flywheel-dag#99's, holds the rows the round-trip test reads.

The tests run first against the headers as they are, without the fix. On flywheel-dag#101's first commit on (A),
`9588a22`, nine of the 13 fail:

| Test | Fails there with |
|---|---|
| `InMemoryStoreTests.ARefusedRestoreLeavesEveryNodeAsItWas` | at its first middle, `RollingSumNode`: no node is marked and the evaluation that brings no sample gives the twin's values, but at the next sample, 4, `a` gives 11.500000953674316 for the twin's 3.125 |
| `ARestoreThatThrowsPutsBackTheNodeThatThrew` | the snapshot's level, 7, for 1 |
| `ARestoreThatThrowsDoesNotTouchANodeTheSnapshotDoesNotHold` | `p` at the snapshot's 5 for 1, and `r` at 9 for 2 |
| `ARefusedRestorePutsBackANodeReachedTwice` | `s` with 4 samples and a mean of 18.5, from the z-score node's snapshot, for 3 and 2 |
| `ANodeThatDoesNotTakeBackItsStateLeavesPartOfTheSnapshotAndSaysSo` | `INodeState: node 'r': key absent: 'count'` alone, with nothing nested |
| `AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack` | the other node at the snapshot's 6 for 1, and the put-back's error never named |
| `JsonStoreTests.ARefusedRestoreLeavesEveryNodeAsItWas` | `a` saved `{"ewma":19.000001907348633,"initialized":true}` after the restore, and `{"ewma":2.25,"initialized":true}` before |
| `EngineStateTests.ARefusedRestoreLeavesAGraphThatHasNotRunAsItWas` | the first callback `a` = 10.000000953674316 for the twin's 1; 30 of the 90 differ |
| `EngineStateTests.ARefusedRestoreLeavesAGraphThatHasRunAsItWas` | no node marked and no callback at the step that brings no sample, as the twin's, but at the next sample `a` = 15.000000953674316 for the twin's 10.0009765625; 20 of the 60 callbacks after that step differ |

Four pass there, and the changes below make each fail: `EveryStatefulNodeTakesBackWhatItSaved`, what the fix rests on;
`AFileThatCannotBeReadLeavesTheNodesUntouched`, what it leaves alone; `ARestoreWhoseSecondHalfThrowsLeavesTheSnapshot`,
since flywheel-dag#101's stores let a throw from `finishRestore()` through, the nodes holding the snapshot, which the
fix keeps; and `ANodePutBackIsFinishedByNoRestore`, since the headers put nothing back, and a node a refused restore
left holding the snapshot is not finished either. The 14th,
`ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep`, came with the engine's outputs due when the store
throws, and fails without that change on `7e12981` and on `b4a9d16`, at both its stores: the step after the restore
delivers nothing of `a`. The 15th, `ANodePutBackSavesWhatItSavedUntilItsNextSample`, holds what flywheel-dag#101's
`2a41ea9` gives a node put back, and fails on `cbbd07a` and on `a319be2`, below it, where taking a node's restore mark
ended its being unfinished: it alone of its suite's 34 fails, at both its stores, `d` saving the 7 it holds and `t` that
it has not sampled, through `InMemoryStateStore` after the put-back and after the restore from no snapshot, and through
the store that restores alone after the first restore too, whose marks the engine takes before its own `finishRestore()`
throws. At the next sample `d` saves 6 and `t` that it has sampled there too. It has not been run without the fix, where
the refused restore would leave `d` and `t` holding what its snapshot gave, `d` the difference 1 and `t` that it has not
sampled, from the second check on.

Then the fix: `restoreEach()` and its comment, the move of `MapValue` and `MapNodeState`, the two stores' loops, which
leave the call of `finishRestore()` to `restoreEach()`, and the engine's outputs due when the store throws, marked
before its own `finishRestore()`.

With the fix all 136 tests of the three suites pass, the two of a graph that has run included; on `a788522` and
`ba4fa56`, with the 15th, all 142. On flywheel-dag#99's headers, `84e23f1`, the fix left those two failing: each node
put back was marked, the one that refused included. In every middle of `ARefusedRestoreLeavesEveryNodeAsItWas`, `a` and
`w` were marked, and at the evaluation that brings no sample `a` gave 2.625 for 2.25, and `w` 9 for 6 as a
`RollingSumNode`; the engine's step that brings no sample delivered 2 callbacks, and the run ended with 92 for the
twin's 90.

The rollback puts back the node that threw, so a test that restores through a store finds the node as it was whatever
the node's own restore changed before it threw. The earlier plans' tests of a refused snapshot restore through a store,
and with the fix alone they would no longer hold the rule `IStatefulNode::restoreState()` states, flywheel-dag#99's,
that a refused restore changes nothing: a restore that reads a key after it has changed the node passes them all. So
each test of an earlier plan that claims a refused restore leaves the node as it was first gives the node, through
`restoreState()` alone, the bag its store would give it, which must throw `std::runtime_error`; the store's restore and
the checks after it stay as they are, and check the rollback. A helper in each suite, `expectRefusedAlone()`, builds the
bag as the store does. From the file it is a `dag::detail::JsonNodeState` named `node '<name>'` over the node's object,
which holds every key (`INodeState::holdsEveryKey()`) when the file has a revision, as `JsonFileStateStore::restore()`
builds it. In memory it is a `dag::detail::MapNodeState` of that name, into which the node the store saved saves, and
which holds every key, as the store's does. A bag that did not hold every key where the store's does would let the node
take what the store refuses: at revision 1, a snapshot without a key the node writes beside its state, which the node
would read as one saved before flywheel-dag#101, with a stand-in. Built without the revision, on `d647371`, the JSON
helper fails `EveryStatefulNodeRefusesASnapshotThatLacksAKey` at 22 of its cases: each snapshot at revision 1 without
`delta`, `delayed`, `edge` or `sampled`, given to its node after 0 and after 3 samples, which takes it alone where the
store refuses it. The in-memory ones name the bag the fix moves to `dag::detail`, so they come after it, in the same
commit, the one in flywheel-dag#101's in-memory test among them, since that test cannot name the bag before the fix:

| Test | From | Restored alone |
|---|---|---|
| `JsonStoreTests.RollingStatsRefusesASnapshotThatLacksAKey`, `DelayNodeRefusesASnapshotThatLacksAKey`, `RollingMinMaxRefusesASnapshotThatLacksAKey`, `OutlierGateRefusesASnapshotThatLacksAKey` | flywheel-dag#88 | each snapshot that lacks a key |
| `NodeStateTests.RollingStatsRefusesASnapshotOfALargerWindow`, `DelayNodeRefusesASnapshotOfALongerDelay`, `OutlierGateRefusesASnapshotOfALargerWindow`, `WindowNodeRefusesASnapshotOfALargerCapacity` | flywheel-dag#88 | the wider node's snapshot |
| `NodeStateTests.RollingSumRefusesASnapshotOfALargerWindow` | flywheel-dag#86, on `main` | the same |
| `JsonStoreTests.EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType` | flywheel-dag#99, with flywheel-dag#101's keys beside a node's state and its revision | each case, in `expectRefused()`, at revision 1 and without a revision |
| `RollingStatsRefusesACountOtherThanItsSamples` | flywheel-dag#99 | the same |
| `RollingMinMaxRefusesADequeItCouldNotHaveSaved` | flywheel-dag#99 | each of the 10 deques |
| `InMemoryStoreTests.RefusesAKeyOfAnotherType` | flywheel-dag#99 | each of the four, as the `Writer` saves it |
| `InMemoryStoreTests.RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState` | flywheel-dag#101 | the `ThresholdNode`'s snapshot without `sampled`, as the `Writer` saves it |

Each one's comment says that it restores the node alone and then through the store. `expectRefused()`, the helper of
flywheel-dag#99's two tests of every node, also requires a store's error that names no node that threw when put back,
and its comment says so: the node refused before it changed anything, so it is as it was after a put-back that throws as
after one that does not, and only the error tells them apart. The other tests that see a restore refused claim nothing
of the node after it: `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` asserts that the restore refuses; the four whose
errors name the node and the sub-bags, in the JSON store and in memory, the text; `VersionMismatchThrows`,
`MalformedJsonThrows` and flywheel-dag#101's `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` refuse a file before any
node; and flywheel-dag#101's `ARestoreInsideACycleIsRefused` and `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`
refuse at the engine and in a store of their own. flywheel-dag#101's claim that a refused snapshot leaves the node as it
was, its keys beside the state included, is held by flywheel-dag#99's two tests of every node, by
`RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState`, above, and by flywheel-dag#101's
`ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` and `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`,
whose `expectStandInChecked()` gives a snapshot holding `standIn` beside its value alone to a node that has taken
samples, which must refuse it and save what it saved, before the store refuses it for a node built afresh. With these
changes all 136 tests of the three suites pass.

Hand-made changes, each on a scratch copy of the fixed headers with the three suites compiled against it and run whole
under a 120 s watchdog, each copy of the JSON suite with a `TMPDIR` of its own (flywheel-dag#105), with a control that
changes nothing, the suites with the checks of the store's error (D4), and what fails without them after the table.
Measured on `3f003f1`, and the four on the bags on `2beb49d` as well, which fail the same tests there. The four on the
engine's marks were run again on `a788522` and `ba4fa56`, with the 15th test, since `2a41ea9` changed what
they act on: each fails there the tests it fails on `3f003f1`, at the same stores, and none fails the 15th, which holds
what a node saves, not what the engine finishes or makes due:

| Change | Fails |
|---|---|
| none (the control) | none |
| nothing put back: the exception rethrown alone | the nine that fail at the headers as they are |
| the node that threw not put back | `ARestoreThatThrowsPutsBackTheNodeThatThrew`, `ARestoreThatThrowsDoesNotTouchANodeTheSnapshotDoesNotHold`, `ANodeThatDoesNotTakeBackItsStateLeavesPartOfTheSnapshotAndSaysSo`, `AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack` |
| every node in the list put back, those after the throw included | `ARestoreThatThrowsDoesNotTouchANodeTheSnapshotDoesNotHold` |
| a node before the throw that the snapshot does not hold put back | the same |
| each node copied just before its own restore | `ARefusedRestorePutsBackANodeReachedTwice` |
| the rollback for a `std::exception` alone | `AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack` |
| a put-back that throws not reported: the first error rethrown | `ANodeThatDoesNotTakeBackItsStateLeavesPartOfTheSnapshotAndSaysSo`, `AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack` |
| the first error not nested | the same two |
| putting back stops at the first node that throws | the same two |
| the put-back's error named as the restore's | the same two |
| an exception that is not a `std::exception` not described | `AnExceptionOfAnyTypeIsRethrownOnceTheNodesArePutBack` |
| the copy's bags built without a place | `ANodeThatDoesNotTakeBackItsStateLeavesPartOfTheSnapshotAndSaysSo` |
| `detail::MapNodeState::contains()` answering no, as `INodeState`'s default does, in the store's bags and the copies alike | `EveryStatefulNodeTakesBackWhatItSaved`, whose restore of `DeltaNode<std::int64_t>` after 3 samples, which wrote `standIn`, is refused for want of the `delta` it stands in for; flywheel-dag#99's two tests of every node, whose put-back of that node after 3 samples throws so; and flywheel-dag#101's `ContainsSaysWhetherTheBagHoldsAValue` |
| the put-back's copies alone answering no `contains()`, the store's bags still answering | `EveryStatefulNodeTakesBackWhatItSaved`, at its put-back of `DeltaNode<std::int64_t>` after 3 samples, and flywheel-dag#99's two tests of every node, at the same node: each by the store's error alone, which names the node that threw when put back, since the node is as it was all the same |
| the put-back's copies answering as `INodeState`'s defaults do, no `contains()` and no `holdsEveryKey()` | `EveryStatefulNodeTakesBackWhatItSaved`, at its put-back, and flywheel-dag#99's two tests of every node: a `DeltaNode` put back saves `standIn` in place of the `delta` it holds |
| the put-back's copies answering no `holdsEveryKey()`, and `contains()` as they do | none: a node's own save writes each key wherever it applies, so its copy holds every key a read asks for, and `holdsEveryKey()` decides no read |
| `InMemoryStateStore::restore()` not through `restoreEach()`: its loop, then `finishRestore()` | the eight of the nine that restore through it |
| `JsonFileStateStore::restore()`: the same | `JsonStoreTests.ARefusedRestoreLeavesEveryNodeAsItWas` |
| a file that cannot be read puts the nodes back | `AFileThatCannotBeReadLeavesTheNodesUntouched`, at the mark of a restore alone |
| `finishRestore()` not called | `ARestoreWhoseSecondHalfThrowsLeavesTheSnapshot`, and 16 of flywheel-dag#101's |
| `finishRestore()` called after a put-back, with the nodes put back | `ANodePutBackIsFinishedByNoRestore` |
| `finishRestore()` given every node, those the snapshot does not hold included | `ANodePutBackIsFinishedByNoRestore`, and flywheel-dag#101's `ANodeRestoredThroughAnEngineIsFinishedOnce` and `ARestoreLeavesANodeTheSnapshotDoesNotHoldAsItWas` |
| `finishRestore()` called inside the `try`, so that a throw from it puts the nodes back | `ARestoreWhoseSecondHalfThrowsLeavesTheSnapshot` |
| the engine does not take the marks before its store runs | `ANodePutBackIsFinishedByNoRestore`, and flywheel-dag#101's `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`; the same on `a788522` and `ba4fa56` |
| the engine finishes, when the store throws, as when it returns `true` | the same two; the same on `a788522` and `ba4fa56` |
| the engine makes no output due when the store throws | `ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep`, through `InMemoryStateStore`; the same on `a788522` and `ba4fa56` |
| the engine makes every output due after its own `finishRestore()` | `ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep`, through the store that restores alone; the same on `a788522` and `ba4fa56` |
| `RollingStats` refuses its own full window (`>=` for `>`) | `EveryStatefulNodeTakesBackWhatItSaved`, and 17 more that restore a `RollingStats` with a full window, `ARefusedRestorePutsBackANodeReachedTwice` and four of flywheel-dag#101's among them |
| `WindowNode`: the same | `EveryStatefulNodeTakesBackWhatItSaved`, `WindowNodeRefusesASnapshotOfALargerCapacity`, `AnIntegerNodeTakesBackWhatItSaves`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and six of flywheel-dag#101's |
| `RollingSumNode`: the same | `EveryStatefulNodeTakesBackWhatItSaved`, `ARefusedRestoreLeavesAGraphThatHasRunAsItWas`, `RollingSumRestoredContinuesTheOriginal`, `RollingSumRestoresASnapshotWhoseSumCarriesAResidue`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and six of flywheel-dag#101's |
| `DelayNode`: the same | `EveryStatefulNodeTakesBackWhatItSaved`, `WriteReadVecDouble`, `DelayNodeSaveRestore`, `DelayNodeRestoresWarmOnlyWithAFullBuffer`, `AnIntegerNodeTakesBackWhatItSaves`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and ten of flywheel-dag#101's |

Without the check of the mark of a restore in `AFileThatCannotBeReadLeavesTheNodesUntouched`, the change that puts the
nodes back after a file that cannot be read fails nothing: the put-back of a node that derives `StatefulNodeBase`
changes neither its value nor whether it is dirty, and leaves only the marks of a restore: that it was restored, which
the next `Engine::restoreState()` forgets, and that it is unfinished, which only a restore of its own that finishes it,
or its next sample, ends. Without `ANodePutBackIsFinishedByNoRestore`, the change that calls `finishRestore()` after a
put-back fails nothing, and the first two engine changes fail flywheel-dag#101's test alone. Without the checks of the
store's error, in `EveryStatefulNodeTakesBackWhatItSaved`'s put-back and in `expectRefused()`, the copies that answer no
`contains()` fail nothing, and `MapNodeState` answering no fails the restore of `EveryStatefulNodeTakesBackWhatItSaved`
and `ContainsSaysWhetherTheBagHoldsAValue` alone, on `d647371` and on `bdf8b9c`, which had no checks: the node that
refuses its copy is as it was all the same. Without the put-back of `EveryStatefulNodeTakesBackWhatItSaved`, the copies
that keep both defaults fail flywheel-dag#99's two tests of every node alone. The last two engine changes, which the
rollback does not rest on, fail the engine's test of a second half that throws alone, each at one of its stores: a
put-back publishes nothing, so no other test sees what the engine makes due after a throw.

Hand-made changes that move a key's read, or a check, after the restore has changed the node, on `3f003f1`: the
read-order rows of flywheel-dag#88's D3 table, flywheel-dag#98's and flywheel-dag#99's, ported to the restores as they
now stand; one for each test above that no such row reaches; three on flywheel-dag#101's keys beside a node's state; and
three on its refusal of a snapshot that holds `standIn` beside the value it stands in for. Each is a scratch copy of
`dag_timeseries.inl`, with the seven suites that restore a node built from the tests as they are, and the two this step
changes built again without the restores alone: each `expectRefusedAlone()` gives the node nothing, and the two
in-memory tests that give it the bag themselves do not. Each suite runs whole under a 120 s watchdog with a `TMPDIR` of
its own, the two this step changes with the checks of the store's error (D4); on `d647371` the first 20 gave the same
results with those checks and without them. Without the restores alone 14 of the 23 fail nothing, since the store puts
back the node that changed before it threw; `RollingStats`' length check fails the same four either way, by the full
buffer's `std::logic_error`; and eight fail flywheel-dag#101's two tests of a snapshot that holds `standIn` beside its
value, whose `expectStandInChecked()` gives such a snapshot alone to a node that has taken samples, which must refuse it
and save what it saved: the three that move that refusal after the change, and the five that change a `DeltaNode`, a
`DelayNode` or a `LatchedDebounceNode` before it, the two on `LatchedDebounceNode` failing
`ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` and the other six
`ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`. With them each fails a test. "The two of every node" are
`EveryStatefulNodeRefusesASnapshotThatLacksAKey` and `EveryStatefulNodeRefusesAValueOfAnotherType`:

| Change | Fails without the restores alone | Fails with them |
|---|---|---|
| none (the control) | none | none |
| `RollingStats`: the length check after the buffer is refilled (flywheel-dag#88) | `RollingStatsRefusesASnapshotOfALargerWindow`, `OutlierGateRefusesASnapshotOfALargerWindow`, and this plan's in-memory `ARefusedRestoreLeavesEveryNodeAsItWas` and `ARefusedRestorePutsBackANodeReachedTwice`, each by the full buffer's `std::logic_error` at a snapshot of 8 alone | the same four; also by the store's error that the node, its `RollingStats` left holding 5 samples and a count of 3 by the restore alone, threw when put back: `RollingStatsRefusesASnapshotOfALargerWindow` at a snapshot of 5, and `OutlierGateRefusesASnapshotOfALargerWindow`, whose node is `gate`, at its snapshot of 8 |
| `RollingStats`: `count` read after the change (flywheel-dag#88) | none | `RollingStatsRefusesASnapshotThatLacksAKey`, `RollingStatsRefusesACountOtherThanItsSamples`, and the two of every node |
| `DelayNode`: `warm` read after the buffer changes (flywheel-dag#88, flywheel-dag#98) | flywheel-dag#101's `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, given alone | the same; `DelayNodeRefusesASnapshotThatLacksAKey`, without `warm`: 3 samples for 2, and 7 for the twin's 0 at the next sample; and the two of every node |
| `RollingMinMaxNode`: `tick` read after the deques change (flywheel-dag#88) | none | `RollingMinMaxRefusesASnapshotThatLacksAKey`, `RollingMinMaxRefusesADequeItCouldNotHaveSaved`, and the two of every node |
| `OutlierGateNode`: the flag set before its z-score node restores (flywheel-dag#88) | none | `OutlierGateRefusesASnapshotOfALargerWindow`, `OutlierGateRefusesASnapshotThatLacksAKey`, `RollingStatsRefusesACountOtherThanItsSamples`, and the two of every node |
| `OutlierGateNode`: the flag read after its z-score node restores (flywheel-dag#88) | none | `OutlierGateRefusesASnapshotThatLacksAKey`, and the two of every node |
| `EWMANode`: `ewma` set before `initialized` is read (flywheel-dag#99) | none | `InMemoryStoreTests.RefusesAKeyOfAnotherType`, and the two of every node |
| `DeltaNode<T>`: `prev` set before `hasPrev` is read (flywheel-dag#99) | flywheel-dag#101's `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, given alone | the same, and the two of every node |
| `RateLimiterNode<T>`: `lastEmitted` set before `hasEmitted` is read (flywheel-dag#99) | none | the two of every node |
| `LatchedDebounceNode`: `latched` set before `count` is read (flywheel-dag#99) | flywheel-dag#101's `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, given alone | the same, and the two of every node |
| `RollingStats`: the count compared after the samples are taken (flywheel-dag#99) | none | `RollingStatsRefusesACountOtherThanItsSamples` |
| `DelayNode`: the length check after the buffer is cleared | none | `DelayNodeRefusesASnapshotOfALongerDelay` |
| `WindowNode<T>`: the length check after the buffer is refilled | none | `WindowNodeRefusesASnapshotOfALargerCapacity` |
| `RollingSumNode`: the length check after the buffer is cleared | none | `RollingSumRefusesASnapshotOfALargerWindow` |
| `RollingMinMaxNode`: the deques checked after they are cleared | none | `RollingMinMaxRefusesADequeItCouldNotHaveSaved` |
| `WindowNode<T>`: the samples' type checked after the buffer is cleared | none | `EveryStatefulNodeRefusesAValueOfAnotherType` |
| `DeltaNode<T>`: `delta` read after `prev` is set (flywheel-dag#101) | flywheel-dag#101's `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, given alone | the same, and the two of every node |
| `DelayNode<T>`: `delayed` read after the buffer changes (flywheel-dag#101) | flywheel-dag#101's `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, given alone | the same, and the two of every node |
| `LatchedDebounceNode`: `edge` read after `latched` is set (flywheel-dag#101) | none | the two of every node |
| `ThresholdNode<T>`: `triggered` set before `sampled` is read (flywheel-dag#101) | none | flywheel-dag#101's `RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState`, and the two of every node |
| `DeltaNode<T>`: `standIn` beside `delta` refused after `prev` is set (flywheel-dag#101) | flywheel-dag#101's `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, given alone | the same |
| `DelayNode<T>`: `standIn` beside `delayed` refused after the buffer changes (flywheel-dag#101) | the same | the same |
| `LatchedDebounceNode`: `standIn` beside `edge` refused after `latched` is set (flywheel-dag#101) | flywheel-dag#101's `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, given alone | the same |

The ports differ from the rows they port where the restores have changed since. A restore now reads every key and checks
every deque before it changes one, so flywheel-dag#88's `tick` row clears the deques before `tick` is read, and no
longer fails `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn`, whose snapshots restore unchanged by it.
flywheel-dag#88's `warm` row and flywheel-dag#98's are one change on these restores. A length check moves after the
clear, not the refill, where a refill of more samples than the window would throw, as the full buffer does in
`RollingStats`' row, or write past `RollingSumNode`'s front. flywheel-dag#101's first three move the read of a value
after the change and leave `standIn`'s before it: a node reads the value only where `standIn` does not stand in for it,
so no change puts `standIn`'s read after the change and leaves the value's before it. Its last three fail its two tests
of that refusal alone, each the one of its node's class, since no other test gives a node `standIn` beside its value.
The same changes on (B)'s `dag_timeseries.inl`, on `2beb49d`, each fail the same tests with the restores alone.

**Done when:** against the headers as they are the tests the table names fail and the rest pass; with the fix all
pass and no other test changes its result; each hand-made change fails exactly the tests in its row, and the control
none, the read-order changes with the earlier plans' tests restoring the node alone; the full build prints no warning
and `ctest` passes; `bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`.

Commit: `fix: put back the nodes a store restored when a restore throws`.

### Step 2 — The comments

- `IStateStore::restore()` (`dag_state_store.hpp`) says what a throw leaves, a throw from `finishRestore()` included, in
  the words under The fix, after flywheel-dag#101's sentences that a store calls `finishRestore()` with the nodes it
  restored and that through an `Engine` the engine finishes what a store leaves unfinished, and names `restoreEach()` as
  what does both. `restoreEach()`'s comment is written with it (Step 1), and says that a node put back is left
  unfinished, saving what it was given back until it is restored again, a `publishRestored()` publishes the value its
  state gives or finds that it gives none, or it takes a sample, that it forgets the restore when the next
  `Engine::restoreState()` asks, before its store runs, but stays unfinished, so that only a restore of its own finishes
  it, and that it takes back every key it saved, since the bag it saves into answers `contains()` for each.
  `detail::MapNodeState` keeps flywheel-dag#101's comments on `contains()` and `holdsEveryKey()`.
- `IStatefulNode::saveState()` says that `restoreState()` must take what it saves at any point of a run, since a store
  puts a node back that way (`IStateStore::restoreEach()`).
- `InMemoryStateStore`'s class comment names `detail::MapNodeState`. `JsonFileStateStore`'s says that a file it cannot
  read is refused before any node changes, and that a node's refusal comes once the nodes it restored are put back.
- `Engine::restoreState()` (`dag_engine.hpp`) says, beside flywheel-dag#101's words, that it throws what the store's
  `restore()` throws, which says what the nodes then hold, and then finishes nothing, and what its own `finishRestore()`
  throws, every node the store restored then holding the snapshot; and that once `restore()` returns `true` or throws,
  every output is due at the next cycle, which delivers the value its node then holds if its callback has not had it,
  one published before a `finishRestore()` that threw part-way included. The comment on the engine's `due_` names
  `restoreState()` among what sets it, and the comments in `Engine::restoreState()` say why each output is due where it
  is marked.
- `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: the contract is at the declarations that the author
  of a store reads. `restoreEach()`'s comment cites flywheel-dag#103, which flywheel-dag#99's plan adds to
  `OPEN_ISSUES` in `tests/CMakeLists.txt`.

**Done when:** each comment states what is true after Step 1, and `test_comment_refs` passes.

Commit: `docs: say what a store's restore leaves when it throws`.

### Step 3 — Close

Before the push, the GCC 13.3 build and `ctest` of `relwithdebinfo-linux-arm64` in `ubuntu-dev`, with the CI flags. The
plan gets its Outcome and its Status, and is pushed with Steps 0 to 2: once, `git fetch` first, never forced. CI is not
waited for, and a run is looked at only once it has finished. A closing comment on flywheel-dag#100 says what was seen,
and the issue is closed by hand.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** Its notes would say that a store's restore that throws puts back the nodes it restored, that
  `IStateStore` gains the protected `restoreEach()` for a store of one's own, which also calls `finishRestore()`, and
  that `MapValue` and `MapNodeState`, private to `InMemoryStateStore`, move to `dag::detail`.
- **flywheel-dag#103:** a value of a 64-bit type above 2^53 restores rounded, and so the rollback puts it back rounded
  (What the rollback leaves).
- **flywheel-dag#107:** where `Engine::saveState()` and `restoreState()` may be called. The rollback is as safe as the
  restore it is part of (What the rollback leaves).
- **flywheel-dag#85's seventh key,** the front's size, with which a restore of a `RollingStats` whose window has turned
  over, a put-back included, would rebuild the split the saved node had: a change to every snapshot and every restore of
  one, which flywheel-dag#85's D2 declined for needing `INodeState::contains()`, which flywheel-dag#101 adds (D1).
  Tracked as flywheel-dag#114.

## Self-review — risks and assumptions

- **The plan follows flywheel-dag#101,** and is written on the stacks as they stand, `2306dba` on (A) and `9284d57` on
  (B), whose last commits are this plan's 15th test, with its wording of `restoreEach()`'s comment, `3154ba3` and
  `ce2dc8f`, and then flywheel-dag#101's comment of its own test, `2306dba` and `9284d57`, over flywheel-dag#101's from
  its review and this plan's comments of `Engine::restoreState()` and `restoreEach()`, and the engine's outputs due when
  the store throws, `3f003f1` and `2beb49d`. On flywheel-dag#99's `84e23f1` the rollback left a graph that has run
  marked, each node put back taking its input's held value again, and the two tests that hold it failed there; on both
  stacks both pass, and after a refused restore the outputs the engine makes due deliver nothing, since a put-back
  publishes nothing. The fix calls `saveState()`, `restoreState()` and `finishRestore()` alone, which (A) and (B) share,
  and the three suites pass on both: flywheel-dag#101's D9 does not move it. A change to flywheel-dag#101's prototype
  from its review is measured here again, as its closing design was: it gave the bag the rollback keeps
  `holdsEveryKey()`, and the JSON bag of Step 1's restores alone the file's revision. Its review's `2a41ea9` and
  `5bf18cc` keep a node unfinished until a `publishRestored()` publishes the value its state gives or finds that it
  gives none, or it takes a sample, which made untrue three comments that had the next `Engine::restoreState()` forget
  that a node is unfinished: this plan words `restoreEach()`'s again (Step 2), and flywheel-dag#101's plan the engine's
  two. flywheel-dag#101's run on `2a41ea9` and `5bf18cc` passes its five suites, 168 of 168, the 141 tests of the three
  suites among them. On `a788522` and `ba4fa56`, with this plan's 15th test, the three suites pass, 142 of 142, and the
  four hand-made changes on the engine's marks fail what they fail on `3f003f1` (Step 1). On `3154ba3` and `ce2dc8f` the
  whole tree passes on the Mac and under GCC with CI's flags, and the seven suites that restore a node under the
  sanitizers (The fix).
- **The copy's bag answers as `InMemoryStateStore`'s does** (The fix): yes from `contains()` for every key the save
  wrote, and from `holdsEveryKey()`. flywheel-dag#101's keys beside a node's state are read where the bag holds them,
  and where they apply in a bag that holds every key, so a put-back from a bag that kept both defaults would read them
  as absent, and a node saved before its next sample would save `standIn` in place of its value, and the three that
  cannot tell from their state would save that they have sampled; from a bag that answered no `contains()` alone, a node
  that wrote `standIn` would refuse its copy, and be left as the restore left it. `detail::MapNodeState` keeps
  flywheel-dag#101's `contains()` and `holdsEveryKey()` as it moves, and `EveryStatefulNodeTakesBackWhatItSaved` fails
  copies that answer no `contains()` or keep both defaults; copies that answer no `holdsEveryKey()` alone put every row
  back the same, since a node's own save holds every key a read asks for (Step 1). The review found that the copies that
  answer no `contains()` failed nothing while the tests looked at the node alone: a node that refuses its copy changes
  nothing, so where the restore before it gave the same state, or refused, it is as it was all the same. The put-back of
  `EveryStatefulNodeTakesBackWhatItSaved` and `expectRefused()` now look at the store's error as well. The copy is
  `restoreEach()`'s own, so a store of one's own whose bags keep the defaults gets the same put-back; its snapshot then
  restores as one saved before flywheel-dag#101, with the stand-ins.
- **The restores alone build the bag as the store does** (Step 1): a `dag::detail::JsonNodeState` holds every key only
  when its builder says so, and the JSON helper says so when the file has a revision, as `JsonFileStateStore::restore()`
  does. A helper that did not would expect a refusal that never comes, of a snapshot at revision 1 without a key a node
  writes beside its state. A change to how a store builds a node's bag changes the helper with it.
- **Only a restore of its own finishes a node put back** (The fix): a node put back is left marked restored and
  unfinished, and `Engine::restoreState()` takes every node's restore mark before its store runs, leaving it unfinished,
  and finishes nothing when the store throws. The rollback rests on both, and `putBack()` clears no mark.
  `ANodePutBackIsFinishedByNoRestore` holds both through `restoreEach()`, and flywheel-dag#101's
  `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` through a store of its own that puts back the same way. Outside an
  `Engine` nothing reads the restore mark. Until it is restored again, a `publishRestored()` publishes the value its
  state gives or finds that it gives none, or it takes a sample, a node put back saves what it was given back, as one a
  second half that threw left unfinished saves what its snapshot kept (flywheel-dag#101's
  `ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept`). `ANodePutBackSavesWhatItSavedUntilItsNextSample` holds it
  for such a node put back, and through a restore from no snapshot after: it passes on `a788522` and `ba4fa56`, and on
  `cbbd07a` and `a319be2`, before `2a41ea9`, `d` saves the 7 it holds and `t` that it has not sampled (Step 1).
- **The engine makes every output due when the store throws** (The fix), and before its own `finishRestore()`: a node's
  publish leaves its own dirty mark as it was, so a node that published its value and is clean when a `finishRestore()`
  throws part-way holds that value, and without the change its output would miss the value until the value moved again,
  while the consumers the node invalidated delivered theirs. With it, the next cycle delivers the value.
  flywheel-dag#101 marks the outputs due for a restore that returns `true`, for the same reason, and its plan leaves the
  throw to this one. After a throw that published nothing, a put-back or a file that cannot be read, no node's value has
  changed, and an output delivers only a value its callback has not had; the cost is a handler of one statement and one
  statement moved, on the restore path alone (What it costs).
  `ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep` holds both, one at each of its stores.
- **`finishRestore()` that throws** goes through as it is, the nodes holding the snapshot, which no node refused, and,
  through an `Engine`, every output due: flywheel-dag#101's stores let it through the same way, and `restoreEach()`'s
  comment says so. `ARestoreWhoseSecondHalfThrowsLeavesTheSnapshot` holds it. It throws only when an allocation fails,
  or when a node's `doRestoredValue()`, `heldValue()`, `givenSince()` or equality policy throws; a program that catches
  it holds a graph whose nodes hold the snapshot, with the second half not run for some of them.
- **The rollback is as faithful as each node's own save and restore:** to the bit on a graph that has not run and,
  with flywheel-dag#101, on one that has; within rounding for a `RollingStats` whose window has turned over; rounded
  above 2^53 for a node over `std::int64_t` (flywheel-dag#103). That standard is D1's, and Rob's call: the exact copy
  would put a `RollingStats` back to the bit at 236.2 MB per 10,000 of 1,000, beyond the plan's bar, and
  flywheel-dag#85's seventh key (flywheel-dag#114) would close its rounding for every restore, outside this plan.
- **The copy is made on every restore,** not only on one that throws: a snapshot of the nodes, as the plan's bar
  allows, 8.4 MB per 10,000 `RollingStats` of 1,000 restored into a fresh graph, and 86.5 MB beside the nodes' 240.3 MB
  on a graph that has run, freed when `restore()` returns, on `01a24e6` (What it costs).
- **The copy can throw** (an allocation that fails): it comes before any node changes, so the nodes stay as they were.
  So can the list of the nodes restored that `restoreEach()` hands `finishRestore()`, built after the last restore: the
  nodes then hold the snapshot, and the throw goes through as one from `finishRestore()` does.
- **A store of one's own that does not call `restoreEach()`** keeps today's behaviour, and breaks the contract
  `IStateStore::restore()` then states (D2). One whose `restoreOne` returns `false` for a node it did restore leaves
  that node holding the snapshot when a later node throws, and leaves it out of `finishRestore()`.
- **The earlier plans' tests of a refused snapshot restore the node alone as well** (Step 1): the rollback puts back the
  node that threw, so through a store alone they would find it as it was whatever its own restore changed, and nothing
  would check the rule that a node reads every key before it changes anything, which `IStatefulNode::restoreState()`
  states (flywheel-dag#99). Restored alone first, the node keeps the change a restore that breaks the rule makes, and
  the store's put-back then gives it back that change, so the checks after both fail; Step 1's read-order changes show
  it, each failing a test with the restores alone, and 14 of the 23 failing none without: the others fail by
  `RollingStats`' full buffer, or at flywheel-dag#101's two tests of `standIn` beside its value, which also give a node
  a snapshot alone. A failure of those checks does not say which restore changed the node; this plan's own tests say
  whether the put-back did.
- **The tests compare to the bit** a graph and its twin that run the same code on the same samples, so they hold under
  any compiler; the JSON tests compare saved states that JSON carries exactly.
- **The test's node throws an `int`** to reach the store's `catch (...)`, under a
  `NOLINTNEXTLINE(bugprone-std-exception-baseclass)` whose comment says why.
- **GCC:** the new tests copy no `std::function` that holds a lambda with no capture, and brace every `if` over a gtest
  macro. GCC 13.3 in `ubuntu-dev` on aarch64 built `9758d16` and `6a86571`, the fix and its 13 tests on each, `d647371`
  and `bdf8b9c`, and `7fe288c` and `40db999`, which hold the engine change, with no warning; the tree is built there
  again at Step 3.
- **Assumptions:** flywheel-dag#88, flywheel-dag#98, flywheel-dag#99 and flywheel-dag#101 have landed as planned;
  `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is up.

## Progress

| Step | Status | Notes |
|---|---|---|
| 0 — Approval | Proposed; D1 is Rob's call | Written on the stacks as they stand, (A) `2306dba` and (B) `9284d57`, both on `84e23f1`, whose last commits are this plan's 15th test, with its wording of when a node put back stops being unfinished, `3154ba3` and `ce2dc8f`, and then flywheel-dag#101's comment of its own test, over flywheel-dag#101's from its review and this plan's comments of `Engine::restoreState()` and `restoreEach()`, the engine's outputs due when the store throws, `3f003f1` and `2beb49d`, and Step 1's checks of the store's error (D4) below them. On `3f003f1` and `2beb49d` the 136 tests of the three suites, and the 122 of the four other suites that restore a node, pass on both, with AddressSanitizer and UndefinedBehaviorSanitizer reporting nothing in the three; clang-tidy reports nothing in the three units on (A). The whole tree passes on the Mac on `7fe288c` and `40db999`, which hold the engine change, 146 of 146 `ctest` tests with clang-tidy and `bench_hot_path --invariants` matching, and GCC 13.3 in `ubuntu-dev` built them with CI's flags, with no CMake or build warning, 94 of 94, the invariants matching; `cbbd07a` and `a319be2` differ from them in comments alone, and pass the whole tree on the Mac, 146 of 146, `--invariants` matching; `3154ba3` and `ce2dc8f` add flywheel-dag#101's code of `2a41ea9` and `5bf18cc`, its comments and tests, and this plan's wording of `restoreEach()`'s comment and its 15th test, and the tops differ from them in a test's comment alone. On `3154ba3` and `ce2dc8f` the whole tree passes on the Mac with clang-tidy and CI's flags, 146 of 146 with no warning, `--invariants` matching; AddressSanitizer and UndefinedBehaviorSanitizer report nothing in the seven suites that restore a node, 265 tests on each; and GCC 13.3 in `ubuntu-dev` built each with CI's flags, no CMake or build warning, 94 of 94, the invariants matching. flywheel-dag#101's run on `2a41ea9` and `5bf18cc` passes its five suites, 168 of 168, the three suites' 141 among them. The hand-made changes of the rollback, four on the bags and four on the engine among them, and the probes of What the rollback leaves are measured on (A), the four on the bags on (B) as well; the read-order changes on (A) with the restores alone and without them, and on (B) with them. The red-first table, D1's exact copy and the costs in three sessions are measured on `9588a22` and `01a24e6`, and the 849 tests of the other 34 suites with the fix on `01a24e6`. After the review of the five plans, What it costs states the plan's bar, and D1 says why a put-back is held to a restore's exactness, what would make it exact, and that the choice is Rob's; nothing was built or timed for that. After a run of flywheel-dag#98's hand-made changes on the stack found that the rollback hid them, the earlier plans' tests of a refused snapshot restore the node alone before the store does (Step 1): without them 14 of the 23 read-order changes fail nothing on `3f003f1`, and with them each fails a test, the same tests on both stacks. flywheel-dag#101's closing design gave the JSON bag of those restores the file's revision, as the store gives it, and added a test of its own that restores alone. Its review found that copies answering no `contains()` failed nothing, since a node that refuses its copy is as it was all the same: `EveryStatefulNodeTakesBackWhatItSaved`'s put-back now requires the `LevelNode`'s refusal as it was thrown, and `expectRefused()` a store's error that names no node that threw when put back, and those copies fail both. The review of this plan found that after a `finishRestore()` that threw part-way the output of a node that had published its value and was clean was not due, its callback missing the value, and that the change making every output due when the store throws failed nothing: the engine now makes them due, and before its own `finishRestore()`, and `ARestoreWhoseSecondHalfThrowsDeliversWhatItPublishedAtTheNextStep` fails without either, each at one of its stores. flywheel-dag#101's review kept a node unfinished until a `publishRestored()` publishes the value its state gives or finds that it gives none, or it takes a sample, which made untrue three comments that had the next `Engine::restoreState()` forget that a node is unfinished: `restoreEach()`'s is worded again here (Step 2), the engine's two by flywheel-dag#101's plan. The 15th test, `ANodePutBackSavesWhatItSavedUntilItsNextSample`, holds what a node put back while unfinished saves through restores that do not finish it, and after its next sample: it fails on `cbbd07a` and `a319be2`, alone of its suite, and passes on `a788522` and `ba4fa56`, where the three suites pass, 142 of 142, and the four hand-made changes on the engine's marks fail what they fail on `3f003f1`. At the tops the three suites hold 143 tests, with flywheel-dag#101's test from `57d1190`, and pass. To do before approval: Rob's D1 |
| D1 — Final approval | Done | Snapshot fidelity, including the node's ordinary rounding limits. |
| 1 — The fix | Done | `732ff07`, on the landed two-phase restore. |
| 2 — The comments | Done | Store and engine declarations document refusal, rollback failure, and partial publication separately. |
| 3 — Close | macOS complete | Linux assigned to CI. |

## Outcome

Both built-in stores now take all rollback bags before the first read can change shared state. A refusal puts back
the node that threw and every earlier node that took the snapshot. It publishes nothing. A failure during
publication does not undo the snapshot; an engine delivers changed values already published at the next cycle.

On macOS arm64 all 146 CTest checks passed, including clang-tidy. Benchmark invariants matched unchanged, and
the seven restore-related suites passed under ASan/UBSan. The strict configure flags were used; CMake 4.5.1
reported two non-target-directive warnings in the fetched GoogleTest/GoogleMock configuration.

In an isolated control without rollback and with the old engine scheduling, 11 regression tests failed.
Six further mutations were caught individually: skipping the refusing node, touching a skipped node, stopping
at the first rollback failure, omitting the finish, and omitting either of the two output-due updates. The unmodified
controls passed. These checks do not repeat the prototype's full mutation or timing matrices. No local Linux build was run.
