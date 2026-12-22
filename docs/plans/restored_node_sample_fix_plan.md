# A Restored Node Takes No Sample Until One Reaches It

**Status: implemented.** D9 uses design A (per-node tracking); D2 accepts pre-change snapshots with stand-ins,
requires applicable keys in new snapshots, and leaves the version-field change to flywheel-dag#115.
Linux validation is assigned to CI. The measurements and alternatives below describe the prototype.

**Original proposal.** D1 to D9 below are my defaults, each one a place to edit before approving. Two are Rob's to
decide. D9 chooses between 8 bytes in each stateful node and a table outside the nodes, both measured, with Step 1's
timings. D2 sets this plan's own bar against the rule that a missing required value is a loud error, as
flywheel-dag#98's D3 does: a snapshot saved after this change holds every key that applies and is refused without one,
and one saved before it, which holds none, restores with stand-ins. D2's keys and D7's count for compute nodes of no
inputs are prototyped under both of D9's designs and measured: under Apple clang neither grows a class, adds an
instruction to a source or to a stateful node's `eval()` or `partials()`, or allocates in a cycle. D7's count adds four
instructions to an evaluation that finds a compute node of no inputs dirty, two to its publish of another value and two
to a memoized one's clean return under Apple clang, and four, two and none under GCC 13.3. On the prototype GCC 13.3
broke the plan's bar on the path of a node no restore has reached in four places (What it costs): a stateful node's
`eval()` held the evaluation's context in a saved register from its entry, up to three instructions on its clean return;
under D9's first design `partials()` called the push of its partial, and the `publish()` of a compute node of no inputs
the increment of a `std::shared_ptr`'s count, each of which the merge does in line; and under its second the path of
`EWMANode::partials()` and `ZScoreNode::partials()` takes two instructions more than its test. The fix takes the closing
designs GCC measured for two of them: `eval()` returns `evalRestored()`, and its clean return is the merge's again; and
under D9's first design the track is let go through a deleter whose call is out of line, and `publish()` holds the
increment in line again. The other two are open, and no design measured moves either: GCC calls the push because the
unit's budget for inlining has run out before it reaches the call, and holds it in line with the budget raised, while
the restore's functions marked cold leave the call where it is; and (B)'s test marked `[[unlikely]]` leaves its two
instructions as they are. They go to Rob with D9, beside two inlinings of the unit's that GCC makes under D9's second
design and that take calls off their paths: one instruction more in `AsyncQueue<double>::flush()`, and 18 more in each
compute node's `publish()`, those with inputs too. D2 also asks Rob whether flywheel-dag#115's one-line fix, `version`
read as the revision is, folds into this change; the default leaves it to that issue.

Closes [flywheel-dag#101](https://github.com/tomlin256/flywheel-dag/issues/101).

## Problem

`StatefulNodeBase::restoreState()` restores the node's state and then calls `invalidate()`. The node is dirty, and its
next `eval()` pulls its input and gives the value to `doCompute()` as a new sample, whether or not the source fired. At
the first cycle after a restore that brings the node's source no sample, the node takes the value the source holds:
after a restart, the source's initial value.

Measured on the merge this plan builds on (flywheel-dag#99's revised prototype, committed as `84e23f1` on the branch
`restore-protos`, which applies the prototypes of flywheel-dag#88, flywheel-dag#98 and flywheel-dag#99 to `main`'s
headers at `a1967d6`, unchanged since `acd081d`), with Apple clang 21 (`clang-2100.4.1.1`) on arm64: the issue's
`RollingSumNode` of 8 behind an `AsyncInput<double>` that holds 0 takes 1, 2 and 3, one per `step()`, and is saved; a
new engine restores it with `filled()` 3 and `sum()` 6.

| | `filled()` | `sum()` | Output callbacks, in all |
|---|---|---|---|
| a `step()` with nothing posted | 4 | 6 | 1 |
| another | 4 | 6 | 1 |
| post 10, `step()` | 5 | 16 | 2 |

The engine that was saved, given 10, holds 4 samples. The three earlier fixes change none of it.

Every class that derives `StatefulNodeBase` does the same. A survey on the merge: each of the 14 classes behind an
`AsyncInput` (0, or `false`) that calls every post a change, with an Eager and a Lazy `ComputeNode` reading it, all
three outputs of an `Engine`; and `EWMANode` and `RollingSumNode` again with `AlwaysChangedPolicy` on the node: 16 rows.
Each takes 8 samples and is saved (JSON), and is then restored three ways: into the graph built afresh; the same with an
identity `ComputeNode` between the source and the node; and into the graph that was saved, its own snapshot. A `step()`
with nothing posted follows, and then one more sample, beside a twin that never stopped.

| Of the 48 cases | Count |
|---|---|
| the node takes a sample at the step with nothing posted | 45 |
| the restored node's value is not the one saved (of the 32 restored afresh) | 28 |
| the node then disagrees with its twin after one more sample | 43 |
| its own snapshot fires callbacks at the empty step, where the twin fires none (of 16) | 16, 1 to 3 each |

The three that take no sample are `DeltaNode`, `ThresholdNode` and `RateLimiterNode` given their own snapshot, whose
state the repeated sample leaves as it was. Afresh, `RollingSumNode` holds 17 for 22, `EWMANode` 2.53125 for 5.0625,
`ZScoreNode` −1.905 for 0.487, `DelayNode` 2 for 9 and `DeltaNode` −6 for 4.

The mark has a purpose a fix must keep. `EWMANodeState::blended`, `DeltaNodeState::differenced` and
`RateLimiterNodeState::passed` are not persisted, because the restore leaves the node dirty, so that it updates before a
pass asks its `partials()`; and a reduction's step (`reduceStep()`, `IReduceStep::bind()`) reads the node's state
against its input's value. And no rule at the node's next evaluation can tell "my input fired" from "a restore marked
me": one dirty mark stands for a node new from construction, for a restore and for an input that fired, and a node that
has not run yet stays dirty from construction and stops the cascade from its source, so a node restored behind one
cannot hear that its source fired.

## The fix

**A restore has two halves (D1).** The first, `IStatefulNode::restoreState()`, reads the snapshot into the node's state
and changes nothing else: not its value, not whether it is dirty, not what its consumers see. It marks the node
restored, a mark only the engine reads, and unfinished, which the node's save reads too: until a `publishRestored()`
publishes the value the state gives, or finds that it gives none, or the node takes a sample, it saves what the snapshot
kept beside its state, not the value it held before; a publish that throws leaves the node unfinished, and a consumer
whose invalidation throws leaves it published. The second, `dag::finishRestore(nodes)`, which a store calls once it has
restored every node of its snapshot without a throw, with those nodes and no other, has each node publish the value its
state gives (`publishRestored()`, which clears the second mark), and then each ready itself to tell a sample from what
its input held at the restore (`settleRestored()`). It evaluates nothing. The three are new virtuals of `IStatefulNode`
that do nothing by default:

```cpp
    virtual void publishRestored() {}
    virtual void settleRestored(RestoreSources& /*sources*/) {}
    virtual RestoreMark takeRestoreMark() { return RestoreMark::None; }  // None, Finished or Unfinished
...
void finishRestore(const std::vector<std::shared_ptr<IStatefulNode>>& nodes);
```

`InMemoryStateStore::restore()` and `JsonFileStateStore::restore()` keep the nodes they restore and call
`finishRestore()` with them. Every node publishes before any settles, so the result is the same in any order of the
nodes, a node that reads another restored node included, and a node named twice (a `RollingStats` that a `ZScoreNode`
shares and an output reaches) is finished once.

**A store that only restores its nodes, through an `Engine` (D1).** `Engine::restoreState()` first takes every stateful
node's marks (`takeRestoreMark()`, which forgets that the node was restored but leaves it unfinished, its save still
giving what its snapshot kept), so that what an earlier restore that threw or returned false left, a put-back included,
is not taken for this restore's. Once the store returns true it takes them again: if the store left any node it restored
unfinished, the engine finishes every node the store restored, with one `finishRestore()`, those the store finished
included, which a second publish leaves as they were and a second settle readies over the restored values of all the
others. A store that calls `finishRestore()` leaves none unfinished. A store of one's own written before this change,
which calls `restoreState()` alone, gives what the two stores give, and so does one that finishes some of its nodes and
leaves the rest. Outside an `Engine`, a store calls `finishRestore()` itself.

**The value: `doRestoredValue()` (D2).** A fourth CRTP method that a class of `StatefulNodeBase` may give:

```cpp
std::optional<Out> doRestoredValue(const State& state) const
```

It returns the value the state gives, as `eval()` published it, or `nullopt` for a state that gives none:

| Class | Value from the state | None for |
|---|---|---|
| `WindowNode<T>` | the buffer | an empty buffer |
| `RollingStats` | the mean | an empty buffer |
| `RollingSumNode` | the sum | an empty buffer |
| `RollingMinMaxNode` | the fronts of the two deques | an empty deque |
| `EWMANode` | the average | `initialized` false |
| `EWMATickRateNode` | the rate | a rate that is not above 0 |
| `ThresholdNode<T>` | `triggered` | a snapshot that says it has not sampled (D2) |
| `DebounceCountNode` | `count >= required` | a snapshot that says it has not sampled (D2) |
| `RateLimiterNode<T>` | `lastEmitted` | `hasEmitted` false |
| `ZScoreNode` | the newest sample's score against the mean and spread from before it | an empty buffer |
| `OutlierGateNode` | the mean if the newest sample was gated, else the sample | an empty buffer |
| `DeltaNode<T>` | the difference the snapshot keeps; without one, the value it holds, or the zero difference | `hasPrev` false |
| `DelayNode<T>` | not warm: the initial value; warm: the sample the snapshot keeps; without one, the value it holds, or the initial value | an empty buffer |
| `LatchedDebounceNode` | the edge that the snapshot's `edge` and the latch give; without `edge`, the edge it holds, or no edge | a snapshot that says it has not sampled (D2) |

The last three hold a value their state does not give: the difference of the last two samples, the sample that left the
delay, the edge. The snapshot keeps it, and keeps whether `ThresholdNode`, `DebounceCountNode` and `LatchedDebounceNode`
have sampled, which their state cannot say (below). A snapshot saved before this change lacks both: a node restored from
one into a graph where it has published nothing holds the stand-in until its next sample, and the three are restored as
nodes that have sampled (D2). One saved after it that lacks either is refused. `publishRestored()` keeps the value the
node holds when the state gives an equal one, as the same object, so a node given back its own snapshot fires no
callback under any policy; another value goes through the node's equality policy, as `eval()` publishes.
`RateLimiterNode::doRestoreState()` no longer sets its cached value: the value is published here.

**What the state does not give (D2).** The snapshot keeps it, under keys of their own in five classes, each written
wherever it applies: `sampled`, true or false, in a `ThresholdNode`, `DebounceCountNode` or `LatchedDebounceNode`; and
in a `DeltaNode` that has a previous sample, a warm `DelayNode` and a `LatchedDebounceNode` that has sampled, the value
it holds: `delta`, the difference; `delayed`, the sample that left the delay; or `edge`, whether the last sample was an
edge, which with the latch gives the value. A node writes the value only from one it published
(`StatefulNodeBase::snapshotValue()`), and `standIn` true in its place where it has none to give: after a restore that
gave it none or a stand-in, until its next sample; where the value is not finite, which `JsonFileStateStore` would write
as `null` (flywheel-dag#104) and the restore would refuse; and where its type is integral and its double does not give
it back, which the restore would give back as another number (flywheel-dag#103): of the rows, `DeltaNode<std::int64_t>`
after three samples, whose difference is −2^63 + 1. A node saved between the two halves of a restore saves what the
restore gave it, whether it has sampled and the value the snapshot keeps, though it publishes that value only at
`finishRestore()`; and so does a node that a second half that throws leaves unfinished, until a `publishRestored()`
publishes the value the state gives, or finds that it gives none, or the node takes a sample, through any later restore
that does not finish it (`ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept`).

A snapshot saved before this change holds none of the keys. A node reads each where the bag holds it, and where it
applies in a bag that holds every key the node writes, which then refuses one that is absent (`detail::readsKey()`),
through two new members of `INodeState`:

```cpp
    /// True when the bag holds a value under `key`. The default answers no, so
    /// a node state of one's own compiles unchanged, and a node restored from
    /// it holds what a snapshot without the key gives.
    virtual bool contains(std::string_view /*key*/) const { return false; }

    /// True when the bag holds every key the engine's classes write where the
    /// key applies, as a bag that this build's saveState() filled does, and one
    /// from a file with a revision (JsonFileStateStore): such a class then
    /// refuses a key that applies and is absent, as it refuses any other. False
    /// for a bag that may come from a snapshot saved before its node wrote such
    /// a key, which the node reads only where the bag holds it, giving a
    /// stand-in for one it lacks (its class comment says which). The answer
    /// speaks for the engine's classes at the snapshot's revision: a node of
    /// one's own that writes a key it did not write when the snapshot was saved
    /// finds yes, and the key absent. The default answers no.
    virtual bool holdsEveryKey() const { return false; }
```

`InMemoryStateStore`'s and `JsonFileStateStore`'s node states give both; the in-memory one answers no from `contains()`
for a key that the non-const `operator[]` made and nothing assigned, and yes from `holdsEveryKey()`, since only
`saveState()` fills it. `JsonFileStateStore` writes `"revision": 1` into its envelope beside `version`, which stays 1,
and each node's bag from a file with a revision, its sub-bags too, holds every key; a file without one, saved before
this change, does not. A restore refuses a revision that is not an integer from 1 below 2^63, written as one, as it
refuses a `version` that is not an integer, before any node changes (`JsonFileStateStore: invalid 'revision' field in
'…'`), and reads a later one as revision 1: `1.0` is refused, and so is a number from 2^63, which reads as a negative
`std::int64_t` below 2^64 and from 2^64 as a double, as `1.0` does. A key that is present is read as every key is, so a
value of another type is refused (flywheel-dag#99), `standIn` and `sampled` included, and so is a snapshot that says
`standIn` beside the value it stands in for, naming both keys (`DeltaNode 'n': the snapshot holds both 'standIn' and
'delta'`): no node saves one, and the node would take the value where its class comment says it holds a stand-in. Each
of the five classes reads and checks every key before it changes anything, and hands what it read to the node
(`StatefulNodeBase::keepRestored()`, which allocates first) before it assigns its state, so a refused snapshot leaves
the node as it was. The first half keeps what it reads outside the node's state, in the track (under D9's second design,
in the marks' top two bits and an entry of the table), and `publishRestored()` publishes it in place of
`doRestoredValue()`'s. A build before this change, which reads no key it does not know and no field of the envelope but
`version` and `nodes`, restores a snapshot saved after it as it restores one saved just before it (D2).

**A state that gives no value is a new node's.** The node marks itself dirty, through `invalidate()`, and takes its next
evaluation's input as its first sample, as a new node does. A class without `doRestoredValue()` does the same after
every restore, which is today's behaviour (D4).

**When the node next samples (D5).** `settleRestored()` evaluates nothing. It sorts the node by what the restore found:

| The node at the restore | It | Its next sample |
|---|---|---|
| clean | stays clean | the next change to reach its input |
| dirty over a value it had published: an input fired since the last cycle | stays dirty | that value, at its next evaluation (D6) |
| dirty over a clean input: new, or dirtied by a restore's publish | is marked clean | the next change to reach its input |
| dirty over an input that has not run | keeps what each source behind it holds | the first value any of them is given |

The last is a node in a graph, or a branch, that no cycle has evaluated. A change from a source stops at the input that
has not run, which is dirty, so the node cannot hear one. It keeps what each source behind it holds instead, through two
new virtuals of `NodeBase`, which a source gives, and a compute node of no inputs (D7):

```cpp
    virtual ValuePtr heldValue() const { return nullptr; }
    virtual bool givenSince(const ValuePtr& held) const { return heldValue() != held; }
```

`finishRestore()` finds the sources with one walk for all the nodes it settles (`RestoreSources`, which
`settleRestored()` is given): each node upstream of them is visited once, and the nodes behind the same sources share
one list of what they hold. At its next evaluation, if no source has been given a value since, the node pulls its input,
which evaluates what has not run as the first cycle of a graph never restored does, and returns the value it holds;
otherwise it takes the input as its sample. A stateful node between it and the source that the snapshot does not hold so
takes its first sample at the first cycle, from what that cycle brings, as in a graph never restored. `Input<T>`,
`AsyncInput<T>` and `ReplayInput<T>` give their value, which moves to another object only when they are given one, and
never to one a reader still holds. `AsyncQueue<T>` and `ReplayQueue<T>` give their batch, and say they have been given
one only for another batch that is not empty: a flush that fires nothing moves them to an empty batch. A compute node of
no inputs gives a count of its evaluations on the dirty path, and of its forced evaluations (`forceRecompute`) that find
it clean and publish another value, and says it has been given a value once it is dirty or has counted another, its
first evaluation excepted (D7). A node behind any other node of no inputs, which gives null, takes its next evaluation's
input as a sample, as today (D7).

**A sample that reached a source before the restore (D6).** A source given a value after an evaluation pulled it holds a
sample until the next pull. `NodeBase` gets `heldUnpulled()`, which says that the source holds such a value: it is
dirty, and an evaluation has pulled it since it was made. It reads a byte, `unpulled_`, true from construction, beside
the dirty mark in the padding of `NodeBase`, which `markClean()` clears in the store that clears the mark; a source's
`set()` and `flush()` do not change. A source that `heldUnpulled()` gives null from `heldValue()`, so a node restored
behind it takes the value at its next evaluation, as a node that has run, dirty over it, does. A source no evaluation
has pulled holds no sample: in a graph built afresh, what it holds before the first cycle is not taken as one.

**The evaluation.** `StatefulNodeBase` holds a `std::unique_ptr<detail::RestoreTrack>`, null until a restore reaches the
node and again once the node takes a sample: where the node is in the restore, whether a sample was waiting, D1's two
marks, what the snapshot keeps that the state does not give (D2), and the list of what its sources held (D9 weighs the
same marks in the padding of `NodeBase`, with the list and D2's value in a table outside the node, which adds no bytes).
`StatefulNodeBase::eval()` reads it on the dirty path only, after the clean return, and the `eval()` of `ZScoreNode` and
`OutlierGateNode`, which are their own, do the same through `restorePending()`:

```cpp
    if (!this->dirty() && !ctx.forceRecompute) return this->cached_;
    if (restore_) [[unlikely]] return evalRestored(ctx);
```

`evalRestored()` lets the track go and returns `this->eval(ctx)`, the evaluation of a node no restore has reached,
unless the node keeps its sources, none has been given a value, and the evaluation is not forced (`forceRecompute`):
then it pulls its input with `beginEval()` and `endEval()`, lets go of the sources, and returns the value it holds. It
asks the sources before it changes anything, and lets go of them only once the pull has returned, so that a source whose
`givenSince()` throws, or an input whose evaluation throws, leaves the node keeping them: an evaluation that brings them
nothing gives it no sample, and the value one of them is given next is its first
(`ARestoredNodeWhoseSourceCannotSayKeepsWatchingIt`, `ARestoredNodeWhoseInputThrowsKeepsWatchingItsSources`).

The restored path returns, and does not rejoin the pull, so that the path of a node no restore has reached holds `ctx`
across no call. GCC 13.3 held `ctx` in a saved register from the entry of `StatefulNodeBase::eval()` while the restored
path passed it on and then, when `evalRestored()` returned null, the pull did too: up to three instructions on the clean
return (What it costs). A node's first sample after a restore takes the dirty test again and a virtual call, and while
it pulls that sample the stack holds up to three of the node's frames where the merge's holds one (What it costs). A
node whose `eval()` is its own returns `evalRestored()` before anything else: where the node takes a sample,
`evalRestored()` calls `eval()` again, and work done before the check would be done twice.

**The nodes restored through another.** `ZScoreNode` forwards both halves to its `RollingStats`, which `make()` may
share and which may then be read on its own before the z-score node next takes a sample. `OutlierGateNode`'s
`ZScoreNode` is its own and is read only when the gate takes a sample, which it then takes too, so the gate forwards
nothing.

**Until its next sample a restored node is a constant (D3).** Its value does not depend on what its input holds, so from
`finishRestore()` on `partials()` names no input and `reduceReads()` reads none (`restoredUnsampled()`), for the eight
classes whose `partials()` or step read the state against the input: `EWMANode`, `RollingStats`, `RollingSumNode`,
`ZScoreNode`, `OutlierGateNode`, `DeltaNode`, `RateLimiterNode` and `DelayNode`. The flags `blended`, `differenced` and
`passed` stay unpersisted: the next sample sets them before the node names its input again.

**The engine.** Once the store returns true, `Engine::restoreState()` finishes every node it restored if it left any
unfinished (above), and marks every output due: a restored node that ends clean holds the value the restore published,
and its output would otherwise not deliver it. It throws inside a cycle, as `addOutput()` does (D8).

**What does not change:** the envelope's `version`, 1, and every key of the snapshot but D2's, which a node reads where
the bag holds them and, from a file at revision 1, wherever they apply, so that a snapshot saved before this change
restores; `IStatefulNode::restoreState()`'s signature; a node of your own that derives `IStatefulNode` and not
`StatefulNodeBase`; the push path and the `partials()` of every stateful node but one read of the track; a source's
`eval()`, `set()` and `flush()`; the `eval()` of every compute node with inputs (one of no inputs counts its
evaluations, D7); the size of every class but those of `StatefulNodeBase` (and of those too under D9's second design).

A prototype over the merge's headers (`84e23f1`), with the tests of Step 1 in copies of five suites, built with Apple
clang 21 (`clang-2100.4.1.1`) on arm64:

- Of the 48 new tests, the 44 that compile against the merge run on it: 39 fail there and pass with the fix. 5 pass with
  both. Four hold what must not change, a sample set before a restore, or read by another node before it, a snapshot of
  nodes that have taken none, and a node the snapshot does not hold; and
  `EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven` holds on the merge, whose restore has one half and
  whose snapshots hold none of D2's keys. Hand-made changes make each of the five fail (below). Four compile only
  against the fix: the two `ContainsSaysWhetherTheBagHoldsAValue`, `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` and
  `TheInMemoryBagHoldsEveryKey`. Of flywheel-dag#99's two tests that this plan changes,
  `EveryStatefulNodeRefusesASnapshotThatLacksAKey` fails on the merge, whose snapshots hold neither `sampled` nor
  `standIn`, and `EveryStatefulNodeRefusesAValueOfAnotherType` passes with both. The other tests of the five suites,
  `test_dag_state_store`'s included, pass with both. Of the engine's net (D1), the four tests fail on the fix without
  the net, and so does `AStoreWhoseNodeStateCannotSayWhetherItHoldsAKeyGivesTheStandIns`, whose store also leaves its
  nodes to the engine; `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive` fails also on a net that finishes only
  the nodes the store left unfinished (the hand-made changes, below). The test of a second half that throws,
  `ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem`, run on the merge alone, fails there: the
  restore does not throw, and both sums take the value their source held. It passes with the fix, with
  flywheel-dag#100's engine change over it.
- Design (ii) alone, the prototype without `heldUnpulled()` and the queues' `givenSince()`, measured before the net and
  its tests, fails 4 tests, `ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore`,
  `ASampleGivenToASourceBeforeARestoreIsTakenOnce`, `ARestoredNodeBehindAQueueTakesNoSampleWithoutABatch` and
  `ARestoredNodeBehindAReplayQueueTakesNoSampleWithoutABatch`, and passes the others it was run with, every new test of
  that time but `ASampleAnotherNodeReadBeforeARestoreIsTakenOnce`, `ARestoredNodeLetsGoOfWhatItKeptOfItsSources` and
  `ARestoredNodePutBackBeforeAStepTakesNoSample`.
- The other 32 suites pass with the fix, 822 tests. `StatefulNodeBase.RestoreMarksNodeDirty`, whose node gives no
  `doRestoredValue()`, still passes.
- The issue's measurement on the fix, `ARestoredNodeTakesNoSampleAtAStepThatBringsItNone`: a `step()` with nothing
  posted leaves `filled()` 3 and `sum()` 6 and delivers 6 once, another delivers nothing, and a post of 10 gives 16 over
  4, as the engine that was saved.
- The survey of the Problem on the fix, under either of D9's designs: of the 48 cases none takes a sample at the step
  with nothing posted, each of the 32 restored afresh holds the value saved, none disagrees with its twin after one more
  sample, and no graph given its own snapshot fires what its twin does not.
- Under AddressSanitizer the five suites pass, 149 tests, with no report (leaks not checked), before the test of a
  second half that throws. clang-tidy 23.1.7, with the repo's `.clang-tidy` and every warning an error, reports nothing
  in the five suites or in the prototype's headers they include. `test_comment_refs` passes over the prototype, with
  `OPEN_ISSUES` 31, 81, 103, 104, 107 and 111, and with 115 once `JsonFileStateStore`'s comment cites flywheel-dag#115.
- `bench_hot_path --invariants`, built against the merge and against the fix, matches
  `benchmarks/expected_invariants.txt` unchanged, at 0 `allocs/cycle` in every row.
- D9's second design passes the same: the five suites, 149 tests, under AddressSanitizer too, and the other 32, 822
  tests; clang-tidy reports nothing, and its `--invariants` match.
- GCC 13.3 in `ubuntu-dev` on aarch64, which fuses multiply-adds, built the prototype with flywheel-dag#100's over it,
  under each of D9's designs, with D2's keys read as a flag and a plain value (`9758d16` and `6a86571` on branch
  `restore-protos`): no warning and no CMake warning under `-Werror`, 94 of 94 `ctest` tests passed, the rounding bounds
  included, and `--invariants` matches. On the Mac the same two, the whole tree with clang-tidy and the CI flags, pass
  146 of 146 `ctest` tests with no warning. The closing design for D2's keys, which came after, is `d647371` (A) and
  `bdf8b9c` (B), over `0214f9f` and `b3d16e0`, the same two with flywheel-dag#100's refusal tests that also give the
  node its bag alone. GCC built each with no warning and no CMake warning, 94 of 94 `ctest` tests passed, and
  `--invariants` matches; on the Mac the whole tree of each, with clang-tidy and the CI flags, passes 146 of 146 with no
  warning, the six suites pass 176 tests each, and clang-tidy reports nothing in the three suites it changes.
- The fix as it lands, with the closing designs and the review's items (over `83e55e2` (A) and `9a02ecf` (B), which hold
  flywheel-dag#100's change over the reviews' earlier items): on the Mac, with Apple clang 21, the whole tree of each,
  with clang-tidy and the CI flags, builds with no warning and no CMake warning but googletest's two, which the root
  demotes, passes 146 of 146 `ctest` tests, its clang-tidy tests included, and its `--invariants` match. The JSON suite
  against this change's headers alone over `84e23f1`, as it lands, before flywheel-dag#100: the two stand-in tests,
  which give a node that has taken samples the bag with `standIn` beside the value, and the revision test pass, and of
  the suite's 59 tests that compile there only flywheel-dag#100's `ARefusedRestoreLeavesEveryNodeAsItWas` fails, which
  needs its put-back. With a publish that throws changing nothing (`7fe288c` (A) and `40db999` (B), over
  flywheel-dag#100's engine change, `3f003f1` and `2beb49d`; the test file's list and the new test's comment in
  `9bc7ed4` and `3c40f7d`; and flywheel-dag#100's comment of `Engine::restoreState()` in `cbbd07a` and `a319be2`, which
  change comments alone): the same on the Mac, 146 of 146, on both pairs; and GCC 13.3 in `ubuntu-dev` builds `7fe288c`
  and `40db999` with no warning and no CMake warning, passes 94 of 94 `ctest` tests, and its `--invariants` match. GCC's
  counts are in What it costs.
- **The review's part 2d**, five defects of the restore's failure paths, each closed over `cbbd07a` (A) and `a319be2`
  (B), with a test that fails without its fix, but for a lock that throws, which no test can make; a hand-made change
  that undoes the fix; and its cost. On the Mac, with Apple clang 21, the five suites pass under both designs, 168 tests
  each, with no warning; the three of the four new tests that compile against the merge fail there; and no function the
  counts cover changes, under either design, with Apple clang or with GCC 13.3. The five are committed as `2a41ea9` (A)
  and `5bf18cc` (B): GCC's counts of them equal those of `cbbd07a` and `a319be2` in every row, and give the figures What
  it costs states, the four `eval()`s 134, 157, 258 and 122 under both designs; `partials()` 38, 37, 33 and 41 under (A)
  and 90, 89, 85 and 41 under (B); `AsyncQueue<double>::flush()` 260 under (A) and 261 under (B); the compute nodes'
  `publish()` 88, 89, 83 and 84 under (A) and 106, 107, 101 and 102 under (B); and the destructor's clones 375 in all
  under (A) and 157 under (B).
- **A node a restore leaves unfinished (both designs, the review's N1).** `takeRestoreMark()` cleared the unfinished
  mark with the restored one, and the engine takes every node's marks before its store runs and again once the store
  returns true: after a second half that throws, the engine's own or a store's that a later restore through the engine
  follows, a save wrote the value the node held before, and `sampled` from it, beside the snapshot's state, so that a
  restart from that save published no value for a node whose state has samples. `takeRestoreMark()` forgets only the
  restore; the node is unfinished until a `publishRestored()` publishes the value the state gives, or finds that it
  gives none, or the node takes a sample. `ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept` fails on `cbbd07a` and
  `a319be2`, through the store that restores alone after the restore that threw, and through either store after a later
  restore from a store that holds nothing: the `DeltaNode` saves a delta of 7 where its snapshot kept 3, and the
  `ThresholdNode` `sampled` false. The hand-made change that clears the mark again fails it alone, under both designs.
  It costs nothing.
- **A publish whose consumer throws (A, the review's fix b).** `publishRestored()` set the phase after
  `notifyDownstream()`, so that a consumer whose invalidation throws left the node watching with its sources let go: the
  value its source was given next was no sample. The phase is set before the publish, as (B) sets its marks.
  `ANodeWhosePublishThrowsInAConsumerIsLeftPublished` fails on `cbbd07a` (A), 20 over 4 where 40 over 5 is due, and
  passes on `a319be2` (B); the hand-made change that sets the phase after the publish fails it alone. It costs nothing.
- **The table's entries under one lock (B, the review's fix a).** `publishRestored()` took the node's sources out of the
  table under one lock and its value under another: a second lock that throws left the node watching with no sources to
  ask. `detail::dropKept()` takes both under one lock, before the marks change. No test can make a lock throw, and the
  hand-made change back to two locks fails nothing; one that keeps the value's entry fails the test of what a publish
  lets go (below). It costs nothing: the walk's publish takes as long within the runs' spread.
- **A source that cannot say (B, the review's N2).** `evalRestored()` took the sources out of the table before asking
  their `givenSince()`, so that one that throws left the node watching with no entry, and the value its source was given
  next counted as no sample. The node asks through `detail::keptSources()` and takes them out after.
  `ARestoredNodeWhoseSourceCannotSayKeepsWatchingIt` fails on `a319be2` (B), 12 over 3 where 22 over 4 is due, and
  passes on `cbbd07a` (A), which asks before it changes anything; the hand-made change that takes them out first fails
  it alone. It costs a second lock and lookup at a watching node's first evaluation, on the restore's path (D9). Taking
  the entry out with `extract()` before asking, and putting it back if `givenSince()` or the pull throws, would save
  that lock on the normal path, but loses the entry if the put-back's own lock throws after either has thrown, leaving
  the node watching with no sources to ask, the hole the review's fix a closes in the publish: the plan keeps
  `keptSources()` then `takeSources()`.
- **An input that throws (both designs, found with the review's part 2d).** A watching node's first evaluation let go of
  its sources and settled before its pull, so that an input whose evaluation throws left it settled, and its next
  evaluation took what the source held at the restore as a sample. It lets go once the pull has returned.
  `ARestoredNodeWhoseInputThrowsKeepsWatchingItsSources` fails under both designs without the fix, which is also its
  hand-made change, 20 over 4 where 12 over 3 is due, and no other test of the five suites does. It costs nothing under
  (A), and under (B) about 7 ns a node in chains of their own and nothing behind one shared chain, on the restore's path
  (D9).
- **What a publish lets go (both designs, a gap the review's part 2d left).** A publish lets go of the value the
  snapshot kept and of the sources an earlier restore kept, and does not leave them to the node's next sample, but no
  test saw it: a `dropKept()` that kept the value's entry under (B), and a `publishRestored()` that kept the value under
  (A), failed nothing. `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` counts the instances of its node's type alive
  after two restores, the second after the node's source is given a value, and reads no table, so that one test holds
  both designs: each of those changes fails both its counts, and one that keeps the sources an earlier restore kept
  fails the second. It changes no code of the engine's and costs nothing. Over `2a41ea9` (A) and `5bf18cc` (B), on the
  Mac with Apple clang 21, the five suites pass under both designs, 169 tests each, with no warning, and clang-tidy 23
  finds nothing in the test's file. It compiles only against the fix, whose `RestoreKept`, `snapshotValue()` and
  `INodeState::contains()` its node uses.
- **The final tops, `2306dba` (A) and `9284d57` (B).** They hold this plan's `57d1190` and `8ac26da`, the test of what a
  publish lets go and the comments on when a node stops being unfinished, and over them flywheel-dag#100's v13,
  `3154ba3` and `ce2dc8f` (`ANodePutBackSavesWhatItSavedUntilItsNextSample` and `restoreEach()`'s comment), from which
  they differ in one comment of the test of what a publish lets go alone: that `Input<T>::set()` keeps no value it
  replaces, on which the test's second count depends. The final runs are on `3154ba3` and `ce2dc8f`. On the Mac, with
  Apple clang 21, the whole tree of each, with clang-tidy and the CI flags, passes 146 of 146 `ctest` tests with no
  warning, and its `--invariants` match; under ASan and UBSan, with `detect_stack_use_after_return=1`, the seven suites
  that restore a node pass 43 + 61 + 39 + 77 + 9 + 18 + 18 = 265 tests each, with no report. GCC 13.3 in `ubuntu-dev`,
  with the CI flags, builds each with no warning and no CMake warning, passes 94 of 94 `ctest` tests, and its
  `--invariants` match. The hand-made change that keeps the value the snapshot kept after the publish (Step 1,
  `publishRestored()`'s row among the changes to D2's keys) fails `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` alone
  on `3154ba3`, both its counts, 3 instances where 2 are due, and so does its counterpart under (B) on `ce2dc8f`, which
  leaves the value's table entry and the kept mark to the node's next sample; the five suites' other 169 tests pass
  under each, with no warning.

## What the rollback of flywheel-dag#100 gets

- **A put-back is `restoreState()` alone.** It changes the node's state and nothing else, so a node put back is as it
  was: the same value, as the same object, dirty as before, a sample that had reached it still waiting, and the same
  next cycle. `EveryStatefulNodeGivenBackItsStateAloneIsAsItWas` holds it for every class, after 1, 3 and 20 samples,
  with and without a sample waiting, and fails on the merge, where each put-back marks the node dirty. The partials do
  not change either, which no test holds: the track a put-back makes, which no `finishRestore()` follows, changes
  nothing a pass reads. A put-back of a node that a restore has readied (one `finishRestore()` reached) keeps it ready:
  what it kept of its sources and whether a sample is waiting do not change, which
  `ARestoredNodePutBackBeforeAStepTakesNoSample` holds for a node that keeps its sources. A put-back marks the node
  restored, a mark only `Engine::restoreState()` reads, and unfinished, which the node's save reads too, and the engine
  takes every node's marks before its store runs, forgetting that the node was restored: a later restore through the
  engine never finishes a node put back (`ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`), the node saves what it
  was put back with until its next sample, and the marks go with the track at that sample.
- **Its bags give `INodeState::contains()` and `holdsEveryKey()` (D2).** A put-back that reads D2's keys gives the node
  back what it held: saved again before its next sample, it saves what it was given, D2's keys included
  (`EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven`, given back by `restoreState()` alone). Its bags,
  which only `saveState()` fills, hold every key that applies, as `InMemoryStateStore`'s do, so a put-back refuses none.
  A bag that keeps the defaults reads the keys as absent, as from a snapshot saved before this change: the node keeps
  its value, but a save before its next sample writes `standIn` in place of D2's value, and the three that cannot tell
  from their state whether they have sampled are put back as nodes that have.
- **To the bit, but for `RollingStats`.** A `RollingStats` given back its own state, and the `ZScoreNode` and
  `OutlierGateNode` that read one, go on to the bit if the window had not filled when it was saved, and to within
  rounding if it had: the restore puts every sample in the back, so the next sample splits the window where the node
  saved did not (flywheel-dag#90's restore, `RollingStats`' class comment). Measured on the prototype, under either of
  D9's designs, beside a twin over 1,000 uniform samples, each given back through a JSON bag by `restoreState()` alone:
  saved at half a window and at a full window, at windows of 3, 8, 64 and 1,000, every mean, spread and score is the
  twin's to the bit; saved after three windows and one sample more, up to 1,844 of the 2,000 means and spreads differ,
  by up to 24 ulp, and up to 987 of the 1,000 scores, by up to 14,281 ulp. Over the larger of 1 and the twin's, the
  largest difference is 2^−49.4 in the stats and 2^−47.5 in a score, at a window of 1,000, where the bound below is
  2^−40; at a window of 3 a score comes to 2^−48.9, within a factor of 1.4 of the bound's 2^−48.4. The bound reads the
  class comment's "the error of Welford's update over at most `window` samples" as 2^−50 a sample; for a score, whose
  division by the spread can magnify a difference, it is measured, not proven. Over the rows' own samples, given back
  after 1 to 60 of them, the largest drift is 2^−51.5 in a value and 2^−51.9 in a saved number, an eighth of the bound
  or less. The test asserts each class to the bit, and those three, saved after their window filled, within the window ×
  2^−50 of the larger of the two numbers and 1, in their value and in every number they save.
- **`finishRestore()` once, with the nodes restored, when nothing threw.** A store calls it after its loop, so a throw
  from any node's `restoreState()` leaves the loop before it, and a put-back is never followed by one. The prototype's
  two stores do so, and flywheel-dag#100's `IStateStore::restoreEach()` can keep the nodes it restores and call
  `finishRestore()` with them once none has thrown. Through an `Engine`, a `restoreEach()` that calls `restoreState()`
  alone and returns true gets the same: the engine finishes the nodes it restored.
- **`Engine::restoreState()` finishes nothing when the store throws or returns false:** it finishes only after
  `restore()` returns true, and marks no output due when it returns false. When the store throws, flywheel-dag#100 marks
  every output due and lets the exception through to the caller.
- **If `finishRestore()` throws,** the store's or the engine's, which it does only when an allocation fails (the track,
  the value it publishes, the walk to the sources) or a node's own `doRestoredValue()`, `heldValue()`, `givenSince()` or
  equality policy throws, the exception goes through and every node holds the snapshot's state. A node's publish leaves
  its own dirty mark as it was, so one that published its value and is clean when the store throws holds that value as a
  restored node does, and its output would not deliver it: flywheel-dag#100 marks every output due when the store
  throws, and the engine marks them before its own `finishRestore()`, so that the next cycle delivers that value to a
  callback that has not had it. A node's publish calls what may throw, `doRestoredValue()`, the value's allocation and
  the equality policy, before it changes anything, so a node whose publish throws, and one after it that
  `finishRestore()` does not reach, keeps what an earlier restore readied it for beside the snapshot's state: one left
  watching its sources keeps watching them, holding the value that restore published; an evaluation that brings them
  nothing gives it no sample, and the value one of them is given is its first
  (`ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem`). Each node it did not publish stays
  unfinished until a `publishRestored()` publishes the value the state gives, or finds that it gives none, or the node
  takes a sample, through a later restore that does not finish it too, since the engine forgets only that the node was
  restored: meanwhile its save gives what the snapshot kept beside the snapshot's state, not the value the node holds,
  so that a restart from that save gives the node the snapshot's value
  (`ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept`). A node whose publish throws in a consumer's invalidation,
  after it holds the value it publishes, is left published, as is a node the throw finds published: its phase is set
  before it tells its consumers (`ANodeWhosePublishThrowsInAConsumerIsLeftPublished`). Under (B) a publish takes the
  node's two entries out of the table under one lock, so that a lock that throws changes nothing. Any other node it had
  not settled evaluates as one no restore reached: dirty, it takes its next evaluation's input as a sample, as today,
  and clean, it waits for a change. The other design, a `finishRestore()` that catches, has each node it had not
  published drop what it was readied for, and throws again, makes every such node one no restore reached, at the cost of
  a virtual of `IStatefulNode`'s more, which `ZScoreNode` forwards, and of the sample this plan refuses: a node left
  watching would take the value its source held at the restore as its next sample. Under Apple clang the order changes
  no function the counts below cover; under GCC it moves an inlining of the unit's under (B), each compute node's
  `publish()` 18 instructions longer and a publish of another value 10 shorter (What it costs). The review's part 2d
  changes no function the counts cover either, under both designs, with Apple clang or with GCC 13.3.

## What it costs

Measured with Apple clang 21 (`clang-2100.4.1.1`) on arm64, at -O2, on the merge (`84e23f1`) and on the prototype, D2's
keys with their revision and D7's count included, and on D9's second design where it differs. Where a figure is given
"without" D2 or D7, it is the prototype with the rest of the fix and not that part. The closing design for D2's keys
(the revision, `holdsEveryKey()`, `sampled` always and `standIn`) changes no instruction count, size, survey case or
invariant below: each was measured again with it, and is the same. The closing designs for what GCC adds (`eval()`
returning `evalRestored()`, and under D9's first design the track let go through a deleter whose call is out of line)
are in every Apple clang count below, of the fix as it lands over `84e23f1` under each design, the review's items
included: they shorten the restored path of `eval()` by an instruction and, under (A), the destructor, and change no
path of a node no restore has reached.

Beside each Apple clang count is GCC 13.3's (`g++` 13.3.0 in `ubuntu-dev` on aarch64), from a probe compiled with `g++
-O2 -g -DNDEBUG -std=gnu++23` against the merge's headers, against the prototype's 14 over them, as `d647371` (A) and
`bdf8b9c` (B) hold them with the review's first items but for flywheel-dag#100's lines in three, and against the same
with the closing designs, each clone of the destructor counted; compiled with Apple clang, the probe prints every Apple
clang count below. The closing designs GCC measured also mark the restored checks of `partials()` and `reduceReads()`
`[[unlikely]]`, which leaves GCC's `partials()` as they were and which the fix does not take (`partials()` below); GCC's
counts of the fix as it lands over `84e23f1`, under each design, are those with the closing designs, function by
function, but for (B)'s `publish()` once a publish that throws changes nothing (A compute node of no inputs, below). A
path is the instructions a node runs in the function, read from GCC's code, a call counted as its one instruction. GCC's
inliner budgets the whole translation unit, so a count moves in a function whose text the fix does not touch: in the
probe's unit the prototype of (A) calls the increment of `std::shared_ptr`'s count out of line at 142 places where the
merge does at 113 and (B) at 111, and at 137 with the closing designs, and the push of a partial at 9 where the merge
does at 5 and (B) at 2, the same with them; (B) calls `std::vector<double>`'s destructor at 32 where the merge and (A)
do at 42; and the prototype of (A) holds the release of its track in line in 76 functions, 63 of them destructors and
their thunks, where the closing design's deleter holds it in one. A GCC count is the probe's unit's, then, and a
program's unit may inline otherwise, under the merge too. Where an inlining moves a count below, the bullet says so;
where GCC breaks a bar the plan claims, it says so plainly, with the closing design.

- **Size.** Each class of `StatefulNodeBase` grows by 8 bytes, the track's pointer: `EWMANode` 200 to 208,
  `RollingSumNode` 296 to 304, `RollingStats` 352 to 360, `DeltaNode<double>` 192 to 200, `WindowNode<double>` 256 to
  264, `DelayNode<double>` 264 to 272, `RateLimiterNode<double>` 200 to 208, `ThresholdNode<double>` 208 to 216,
  `DebounceCountNode` 192 to 200, `LatchedDebounceNode` 200 to 208. A `ZScoreNode` and its `RollingStats` grow by 16 in
  all, an `OutlierGateNode` and the two it holds by 24. `NodeBase` does not grow, its byte and D7's count in padding:
  `Input<double>`, `AsyncInput<double>`, `ReplayInput<double>`, `AsyncQueue<double>`, `ReplayQueue<double>` and
  `ComputeNode<double, double>` stay at 144, 288, 200, 328, 184 and 200, and the compute nodes of no inputs
  `ComputeNode<double>`, `InPlaceComputeNode<std::vector<double>>` and `TweakableComputeNode<double>` at 192, 216 and
  216. D2's keys and D7's count add no byte to any class. Under D9's second design no class grows.
- **A restored node, until its next sample,** holds a track of 40 bytes on the heap, 16 of them the value D2's keys give
  back (24 without D2). A node that keeps its sources shares the list of what they held, 32 bytes a source, with every
  node the same walk found behind them; a compute node of no inputs among them is held as its count, a value of its own
  (D7). Under D9's second design the node holds no track, and the table holds an entry for a node that keeps its sources
  and one for a value it keeps.
- **`eval()`.** `StatefulNodeBase<EWMANode,…>::eval()` goes from 102 instructions to 112, `RollingSumNode`'s from 122 to
  132, `RollingStats`'s from 106 to 116, `ZScoreNode::eval()` from 108 to 119, under either of D9's designs, and D2's
  keys and D7's count change none of them. In each, the path of a node no restore has reached gains two after the clean
  return: `ldr` and `cbnz` of the track's pointer, 192 bytes into an `EWMANode`, or under D9's second design `ldrb` and
  `cbnz` of a byte 12 bytes in, beside the dirty mark the clean return has just read. The others are the restored path,
  which the compiler places after the function's return: the call of `evalRestored()` and the return of what it returns.
  The prototype's restored path, which rejoined the pull where `evalRestored()` returned null, was an instruction longer
  in the three of `StatefulNodeBase`, 113, 133 and 117, and its other paths were the same. Under GCC 13.3 the prototype
  went from 128 to 141, 151 to 166, 252 to 269 and 115 to 132, under both designs, and broke the bar: it held the
  evaluation's context in a saved register from the entry, because the restored path passed it to `evalRestored()` and
  then, when that returned null, the pull passed it on. The clean return of a node whose `dirty()` is `NodeBase`'s,
  holding a value, gained a `mov` of the context, and in `EWMANode`'s the register's save and restore: 39 instructions
  to 42 in `EWMANode`'s, 41 to 42 in `RollingSumNode`'s and `RollingStats`'s, and 42 in `ZScoreNode`'s, whose second
  pull holds the context in that register on the merge too. The dirty path of a node no restore has reached, each later
  branch taken as it falls through, gained the test and the moves that keep the context: 76 to 80 in `EWMANode`'s, 88 to
  92 in `RollingSumNode`'s and 130 to 134 in `RollingStats`'s, and the test alone in `ZScoreNode`'s, 86 to 88. The
  closing design, which the fix takes, returns from the restored path, which then does not rejoin the pull (The fix,
  "The evaluation"): under it GCC's counts are 134, 157, 258 and 122 under both designs, the clean return is the
  merge's, 39, 41, 41 and 42 instructions, and the dirty path the merge's and the test, 78, 90, 132 and 88. A node's
  first sample after a restore takes the dirty test again and a virtual call, and while it pulls that sample the stack
  holds more of the node's frames than the merge's one: under Apple clang, (A)'s `eval()` and `evalRestored()` call each
  other in tail position, one frame at a time as on the merge, and (B)'s `evalRestored()` calls `eval()` from a frame of
  its own, 112 bytes over `eval()`'s 96; under GCC neither call is in tail position, and the stack holds `eval()`'s 112
  bytes, `evalRestored()`'s, 80 under (A) and 112 under (B), and `eval()`'s again, where the merge holds 112. A chain of
  restored nodes that all take their first sample in one cycle takes that much more stack in that cycle alone, at most
  three times the merge's.
- **A compute node of no inputs (D7).** `ComputeNode<double>`'s `eval()` goes from 49 instructions to 53 and its
  `publish()` from 107 to 115, `InPlaceComputeNode<double>`'s from 48 to 52 and from 108 to 116, under either of D9's
  designs, none of them on the clean return: an evaluation that finds the node dirty tests the dirty mark it has read
  and adds one to the count, and a publish that tells the consumers of another value tests the mark, to count a forced
  evaluation of a clean node. `TweakableComputeNode<double>`'s `eval()` goes from 53 to 64, 9 of them the count's (55
  without D7), of which a test, two instructions, is on the path of a tweaked node evaluated clean; and
  `MemoizedComputeNode<double>`'s from 215 to 232, two of them on its clean return, a pair of registers more saved and
  restored. A compute node with inputs keeps its code: `ComputeNode<double, double>`'s `eval()` and `publish()` stay at
  32 and 107, and `InPlaceComputeNode<std::vector<double>, double>`'s at 32 and 108. Under GCC 13.3,
  `ComputeNode<double>`'s `eval()` goes from 80 to 86 and `InPlaceComputeNode<double>`'s from 79 to 85, under either
  design, and their clean return keeps its 42 instructions; an evaluation that finds the node dirty gains four, the
  count's `ldr`, `add` and `str` and a `ccmp` that joins two of the merge's tests, 48 to 52 and 47 to 51. `publish()`
  goes from 83 to 88 and from 84 to 89 under (B): a publish of another value tests the dirty mark, `ldrb` and `cbnz`, 60
  instructions to 62 in `ComputeNode<double>`'s, and a forced evaluation of a clean node adds the count's three, 65.
  Under the prototype of (A) they went to 78 and 79, with the same five, because GCC called the increment of
  `std::shared_ptr`'s count for the value `publish()` returns, which it does in line on the merge and under (B) (above):
  a publish of another value ran 56 instructions and the call's 8, where the merge runs 60, and one of the same value,
  which D7 does not touch, 47 and the call's 8, where the merge runs 53. That broke the bar, by an inlining of the
  unit's. With the closing design, whose deleter takes the track's release out of the 76 functions that held it in line,
  GCC holds the increment in line again in the probe's unit: `publish()` is 88 and 89 under (A) too, (B)'s code. The
  restore's functions marked cold, the candidate for `partials()` (below), make GCC call the increment again, 78 and 79.
  Under (B), with the order that leaves a stateful node's publish as it was when it throws (What the rollback of
  flywheel-dag#100 gets), GCC inlines in each compute node's `publish()` the copy of the published value into `cached_`,
  which it calls out of line on the merge, under (A) and under (B) without that order: `publish()` is 106 and 107, and
  101 and 102 in the two with inputs, whose text the fix does not touch, 18 instructions more in each. The count grows;
  the path, which is the bar, holds: a publish of another value makes the copy in 14 instructions of its own where it
  made it in 2 and the call's 22, 10 fewer, 74 in `ComputeNode<double>`'s where (B) without the order ran 62 and the
  call's 22 and the merge runs 60 and the call's 22, and a publish of the same value is as it was. The choice is the
  unit's: the stateful nodes' publishes move their value in, where the prototype copied it, so (B)'s unit calls the
  copy's out-of-line function at 13 places, by the object's relocations, where the merge's does at 18 and (B)'s without
  the order at 25. GCC's reason for each call it leaves, in its report of the inlinings it did not make
  (`-fopt-info-inline-missed`), is the unit's budget for growth (`--param inline-unit-growth limit reached`), at 8
  publishes on the merge and 3 under (B). A copy in place of the move, measured as the closing design for the count,
  gives the calls back, 25 by the relocations, with the same reason in the report at the 8 publishes and at 7 stateful
  nodes' `publishRestored()`, and the counts, 88, 89, 83 and 84, every other count as it was; it costs the path those 10
  instructions to hold a count in the probe's unit only, and the fix keeps the move. `TweakableComputeNode<double>`'s
  `eval()` goes from 81 to 99: its clean return keeps its 41 instructions, a tweaked node evaluated clean takes `ldrb`
  and `cbz` and one branch fewer, 32 to 33, and 36 evaluated dirty, the count's three more, and an evaluation of a node
  not tweaked that finds it dirty gains five, 47 to 52. `MemoizedComputeNode<double>`'s goes from 283 to 294, and its
  clean return keeps its 42, where Apple clang's gains two. A compute node with inputs keeps its code under GCC too, but
  for (B)'s `publish()` (above): `ComputeNode<double, double>`'s `eval()` and `publish()` stay at 110 and 83, and
  `InPlaceComputeNode<std::vector<double>, double>`'s at 109 and 84, the merge's instructions but for the offsets of the
  bytes after the dirty mark.
- **`partials()`.** `EWMANode::partials()` goes from 33 instructions to 39: `ldr` and `cbz` at its entry, and `ldrb`,
  `and`, `cmp` and `b.eq` for a node that holds a track; to 36 under D9's second design. `RollingStats::partials()` goes
  from 32 to 38 and 35, `RollingSumNode::partials()` from 28 to 34 and 31, `ZScoreNode::partials()` from 37 to 43 and
  42. D2's keys and D7's count change none of them. Under GCC 13.3, (B)'s go from 85 to 90, 85 to 89, 80 to 85 and 33 to
  41: the test of the marks at the entry, `ldr`, `and`, `sub`, `and`, `cmp` and `b.hi`, then the merge's code with its
  frame set up after the test, so that the path of a node no restore has reached, with room in the vector, goes from 21
  instructions to 27 in `RollingStats`'s and 16 to 22 in `RollingSumNode`'s, the test alone, and gains two more in the
  other two: 20 to 28 in `EWMANode`'s, where a `tst` and an `fcsel` take the place of the merge's `tbz` and the `ldr`
  that the `tbz` skips is made on every path (one more than the test on the blended path, where the merge makes the
  `ldr` too), and 32 to 40 in `ZScoreNode`'s, a `mov` and a branch back, beside the call of the push it makes on the
  merge too. By the bar the plan holds `eval()` to, (B) breaks it there by two instructions, which `[[unlikely]]` does
  not move (below) and no design of (B) measured removes: they go to Rob with D9. (A)'s go to 38, 37, 33 and 41, and GCC
  breaks the bar there: it calls the push of the partial, which the merge and (B) do in line, and a stack guard comes
  with the call, the partial being built on the stack, so that the same path takes 30 instructions and the push's 14 in
  `EWMANode`'s, 31 and 14 in `RollingStats`'s and 27 and 14 in `RollingSumNode`'s, where Apple clang's gains two;
  `ZScoreNode`'s, which calls the push on the merge too, takes 40 and the push. GCC's choice is the unit's (above), not
  the code of the check, which under (A) is `ldr` and `cbz` before the merge's code. Neither closing design moves it:
  with the restored check `[[unlikely]]`, and under (A) the track let go through the deleter, each of GCC's `partials()`
  is the prototype's, instruction for instruction, under both designs, and the push is still called at 9 places under
  (A), 5 on the merge and 2 under (B). Under Apple clang `[[unlikely]]` sets the frame up before the test, which puts a
  `mov` on the path under (A) and three instructions under (B), so the fix leaves the checks as they are. GCC says why
  (`-fopt-info-inline-missed`): at each of the four calls the merge does not make, in `EWMANode`'s, `RollingStats`'s,
  `RollingSumNode`'s and `OutlierGateNode`'s, the unit's budget for growth has run out by the time it reaches the call
  (`--param inline-unit-growth limit reached`), the reason it gives at the calls the merge makes too; with a budget that
  does not run out (`--param inline-unit-growth=1000`), (A)'s `partials()` hold the push in line, `EWMANode`'s at 95
  instructions where the merge's is 85 with that budget. A candidate, each function only a restore runs marked
  `[[gnu::cold]]`, so that GCC inlines into them only what shrinks them, changes none of Apple clang's counts and does
  not move the push: GCC's `partials()` stay at 38, 37, 33 and 41, and `publish()` calls the increment again (above).
  The fix does not take it, and the choice goes to Rob with D9. The push would stay in line in every unit only with an
  `aad::Partials` that appends without `std::vector::push_back()`, which changes the type `entries()` returns and every
  node's push on the merge too, a change of its own, flywheel-dag#116, and not this plan's.
- **A source given a value: nothing.** `Input::set()`, `AsyncInput::flush()`, `ReplayInput::flush()`,
  `AsyncQueue::flush()` and `ReplayQueue::flush()` are the merge's instructions, but for addresses (113, 120, 131, 201
  and 123), under either design, and so is the `eval()` of each, 9: `markClean()` clears `unpulled_` and the dirty mark
  with one `strh` where the merge has an `strb`. Under GCC 13.3 the same holds of every one but one: `set()` stays at 67
  instructions, `AsyncInput::flush()`, `ReplayInput::flush()` and `ReplayQueue::flush()` at 91, 82 and 98,
  `AsyncQueue::flush()` at 260 under (A), and each `eval()` at 27, with the `strh` for the `strb`. Under (B),
  `AsyncQueue<double>::flush()` is 261: the count grows; the path, which is the bar, holds. Its text is the merge's, and
  so is its code but where the flush lets go of the two vectors it moved the batch through, both empty by then: GCC
  inlines `std::vector<double>`'s destructor there under (B), and calls it on the merge and under (A) (above). One of
  the two folds away, so that a flush that publishes runs `ldr` and `cbz` where the merge makes two calls. No design of
  (B) holds the count. The choice is the unit's, which code anywhere in it moves, the probe's own lambda inlining the
  destructor under (B) too, so that no header holds it for a program's unit; (A) holds it in the probe's. It goes to Rob
  with D9.
- **The destructor.** `StatefulNodeBase<RollingSumNode,…>`'s goes from 130 instructions to 135, under D9's first design
  with the closing design, which lets the track go through a deleter whose call is out of line: `ldr`, `str` and `cbz`
  on the path of a node that holds no track, and the call for one that does. With the track's release in line, the
  prototype's, it was 159, the track's `delete` and the release of the value D2's keys give back (148 without D2). Under
  D9's second design it goes to 173 (155 without D2), a test of the marks and, for a node that keeps its sources or a
  value, the table's lock. Under GCC 13.3 its clones, D0, D1 and the thunks to them, 90, 92, 93 and 96 instructions on
  the merge, 371 in all, are 92, 94, 95 and 94 under (A) with the deleter, 375, `ldr` and `cbz` on the path of a node
  that holds no track (100, 102, 103 and 102, 407, the prototype's, each with the track's release in line). Under (B) D1
  is 134, and GCC no longer copies it into the others, which call it: D0 10, the thunks 11 and 2, 157 in all. D1 tests
  the marks, `ldrb`, `and`, `cmp`, `b.eq`, `lsr`, `cmp` and `b.eq`, and sets and checks a stack guard for the table's
  lock, on the path of every node.
- **The engine's net (D1)** adds no byte, the two marks in the track's padding, and nothing to `eval()`. Each
  `Engine::restoreState()` calls `takeRestoreMark()` on every stateful node before the store runs and after it returns,
  and keeps the nodes the store restored in place in the list it already holds: no allocation.
- **At the restore.** An `AsyncInput`, an `EWMANode` and a `RollingSumNode`, the sum restored from an
  `InMemoryStateStore`, the allocations of the store's `restore()`: 1 on the merge; with the fix, 3 into the graph that
  has run, the store's vector of the nodes it restored and the node's track, and 12 into the graph built afresh, where
  the node also publishes a value and walks through the `EWMANode`, which has not run, to the source. Through
  `Engine::restoreState()`, one more each, the engine's list of its stateful nodes: 2 on the merge, 4 and 13 with the
  fix. With a store that calls `restoreState()` alone: 10 on the merge, and 11 and 20 with the fix, the track and,
  afresh, the publish and the walk added, the engine finishing the nodes in the list it already holds. Under D9's second
  design: 2 and 12 in the store's `restore()`, no track and a table entry for a node that keeps its sources; 3 and 13
  through the engine; 10 and 20 with the store that calls `restoreState()` alone; and 2 more, once in a process, where
  the table is first used. D2's keys and D7's count change none of these. The engine visits each output once at the
  next cycle; an output whose value is the object it last delivered fires no callback.
- **The walk at scale.** Graphs built afresh and given a twin's snapshot after 8 samples, each restored node a
  `RollingSumNode` of 8: 10,000 behind chains of their own, 3 `ComputeNode`s from one `Input`; 10,000 behind one chain
  of 100; and a chain of 1,000 with one on each node. Medians of 5 runs, each on a graph of its own, in milliseconds and
  allocations:

  | | Chains of their own | One chain of 100 | A chain of 1,000 |
  |---|---|---|---|
  | the first half, `restoreState()` of each from a JSON bag | 2.46, 100,000 | 2.37, 100,000 | 0.26, 10,000 |
  | `publishRestored()` | 0.14, 10,000 | 0.11, 10,000 | 0.012, 1,000 |
  | `settleRestored()`, a walk for each node | 2.99, 140,000 | 55.1, 2,180,000 | 29.7, 1,022,420 |
  | `settleRestored()`, one walk for all (the fix) | 2.74, 60,021 | 0.086, 218 | 0.071, 2,015 |
  | the first evaluation after, nothing set | 0.62, 30,000 | 0.14, 100 | 0.029, 1,000 |
  | `Engine::restoreState()`, `InMemoryStateStore` | 5.09, 90,023 | 1.92, 30,220 | 0.24, 5,017 |
  | `Engine::restoreState()`, `JsonFileStateStore` | 21.1, 270,054 | 22.7, 210,252 | 2.31, 23,047 |
  | D9's second design: the first half | 2.37, 90,000 | 2.39, 90,000 | 0.26, 9,000 |
  | D9's second design: a walk for each node | 3.17, 150,000 | 55.6, 2,190,000 | 28.6, 1,023,420 |
  | D9's second design: one walk for all | 2.91, 70,021 | 0.29, 10,218 | 0.091, 3,015 |
  | D9's second design: the first evaluation after | 0.88, 30,000 | 0.39, 100 | 0.048, 1,000 |
  | D9's second design: `Engine::restoreState()`, `InMemoryStateStore` | 4.76, 90,023 | 2.04, 30,220 | 0.26, 5,017 |

  In the rows "a walk for each node" each node walks with a `RestoreSources` of its own, and visits a shared upstream
  once for each node over it: N × U visits. One walk, which `finishRestore()` and the engine share among the nodes of a
  restore, visits each node once. (B)'s first half makes no track, one allocation fewer for each node.

  With each chain from x·k in place of x, k a `ComputeNode` of no inputs that gives 2 (D7), one walk for all takes 2.52
  ms and 60,034 allocations in chains of their own and 0.090 ms and 230 behind one chain of 100, 13 and 12 more than
  without k, k's count among them; and the first evaluation after takes 0.64 ms and 30,002, and 0.15 ms and 102, the 2
  more k's and the product's first values. Without D7's count the walk keeps nothing for a node behind k, and each takes
  its next input as a sample: 40,002 and 10,102 allocations at the first evaluation. Under D9's second design the walk
  takes 2.70 ms and 70,034, and 0.27 ms and 10,230, and the first evaluation 0.95 ms and 30,002, and 0.40 ms and 102.
- **After the restore.** The three steps that follow a restore, each with one post, in the graph of "At the restore"
  built afresh, allocate 8 times, against 9 in a twin built afresh and never restored and 9 on the merge; and 3 times,
  against 4 in the twin and 4 on the merge, where the node keeps one of the two buffers the `AsyncInput`'s slot
  recycles, the input read by another output for two steps before the restore. Either of D9's designs gives the same.
- **D2's keys.** For each node that writes one, against the prototype without D2: a node of each class after 20 samples,
  and one that has taken none where that writes `sampled`. Bytes, the node's state as `JsonNodeState` writes it; a save
  into a `JsonNodeState`, a restore from that JSON into a node of the same class that has taken 20 other samples,
  `finishRestore()` included, and `InMemoryStateStore::restore()` of the node alone, each in nanoseconds a call, the
  median of 7 runs of 500, and allocations a call:

  | Class, samples taken | Bytes | Save: ns, allocations | Restore from JSON | Restore in memory |
  |---|---|---|---|---|
  | `DeltaNode<double>`, 20 | 42 → 69 | 139 → 227, 9 → 13 | 130 → 250, 7 → 11 | 127 → 182, 3 → 4 |
  | `DeltaNode<std::int64_t>`, 20 | 28 → 41 | 136 → 231, 9 → 13 | 135 → 258, 7 → 11 | 127 → 190, 3 → 4 |
  | `DelayNode<double>`, 20 | 78 → 106 | 197 → 277, 13 → 16 | 158 → 278, 8 → 12 | 148 → 204, 4 → 5 |
  | `DelayNode<std::int64_t>`, 20 | 52 → 66 | 196 → 276, 13 → 16 | 159 → 276, 8 → 12 | 152 → 206, 4 → 5 |
  | `ThresholdNode<double>`, 20 | 19 → 34 | 80 → 138, 6 → 9 | 71 → 140, 5 → 7 | 104 → 128, 3 |
  | `ThresholdNode<double>`, 0 | 19 → 35 | 80 → 137, 6 → 9 | 70 → 139, 5 → 7 | 104 → 126, 3 |
  | `DebounceCountNode`, 20 | 11 → 26 | 80 → 140, 6 → 9 | 74 → 138, 5 → 7 | 104 → 130, 3 |
  | `DebounceCountNode`, 0 | 11 → 27 | 78 → 140, 6 → 9 | 72 → 137, 5 → 7 | 106 → 130, 3 |
  | `LatchedDebounceNode`, 20 | 27 → 54 | 140 → 280, 9 → 16 | 124 → 299, 7 → 13 | 118 → 184, 3 → 4 |
  | `LatchedDebounceNode`, 0 | 27 → 43 | 137 → 218, 9 → 13 | 124 → 228, 7 → 10 | 119 → 158, 3 |

  Under D9's second design the same bytes; a save 57 to 144 ns more and 3 to 7 allocations more, a restore from JSON 60
  to 196 ns more and 2 to 7 allocations more, and one in memory 22 to 96 ns more, and 2 allocations more where the
  node keeps a value, the value and the table's entry. A node of another class, and a `DeltaNode` or `DelayNode` that
  writes none of the keys, keeps its bytes and its allocations. The file `JsonFileStateStore` writes for a node of
  every class after 20 samples goes from 3,007 bytes to 3,227, its revision included.
- **`bench_hot_path`.** Every row flushes a source, and `chain`, `gradient` and `tangent` evaluate stateful nodes: all
  nine rows are timed, by Step 1's protocol. Nothing in it restores, and `--invariants` matches
  `benchmarks/expected_invariants.txt` unchanged with the fix, under either of D9's designs, at 0 `allocs/cycle`.

## Decisions to confirm

- **D1. Two halves, the second run by the store with the nodes it restored, and by the engine for a store that does
  not.** Keeping the first half free of every change but the state is what lets flywheel-dag#100 put a node back by
  restoring it. The alternative is one half that publishes and settles in `restoreState()`: a node restored before the
  node it reads, in a graph that has run, then settles over that node's old value and takes the restored one as a sample
  (the change that publishes and settles each node in turn fails `NodesRestoredInAnyOrderTakeNoSample`), and a put-back
  publishes and settles, which leaves the node a constant to a pass (D3) and gives a node of D2's three a stand-in where
  its state lacks D2's keys. The net in `Engine::restoreState()` keeps a store of one's own written before this change,
  which calls `restoreState()` alone, working through an `Engine`: the first half marks the node restored and
  unfinished, `publishRestored()` clears the second mark, and the engine takes every node's marks before the store runs,
  through a third virtual, `IStatefulNode::takeRestoreMark()`, which returns them and forgets that the node was
  restored, leaving it unfinished, so that its save gives what its snapshot kept until a `publishRestored()` publishes
  the value the state gives, or finds that it gives none, or the node takes a sample; once the store returns true it
  takes them again and, if any node is unfinished, finishes every node the store restored, in one call. Measured with a
  store that restores each node and calls nothing else, a `RollingSumNode` behind an `AsyncInput`, saved at 6 over 3 and
  restored into a graph that has run to 15 over 2: with the net, a step with nothing leaves it at 6 over 3 and delivers
  6, and 10 then gives 16 over 4, as the two stores do; without the net (the prototype less it, one of Step 1's
  hand-made changes), the step leaves it at 6 over 3 holding 15, the value from before the restore, and delivers nothing
  until 10 gives 16 over 4; the merge takes the 8 its input held, 14 over 4, and delivers it. Five tests hold the net:
  such a store gives at every step what `InMemoryStateStore` gives, in a graph that has run, one built afresh, and one
  with a sample waiting (`AStoreThatOnlyRestoresItsNodesGivesWhatTheStoresGive`); so does a store that finishes some of
  its nodes and leaves the rest, whichever it finishes (`AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive`: where
  the store finishes the outer of two running sums, one over the other, an engine that finished only the nodes the store
  left gave 16 over 4 at the step with nothing, the inner's restored 6 taken as a sample, where the stores give 10 over
  3); a node a store finishes itself is finished once (`ANodeRestoredThroughAnEngineIsFinishedOnce`); a restore that
  throws, returns false or puts its nodes back leaves no node that a later restore through the engine finishes
  (`ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`); and a node a restore leaves unfinished saves what its snapshot
  kept, after a second half that throws and after a later restore from a store that holds nothing, through the store's
  `finishRestore()` and the engine's (`ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept`): with `takeRestoreMark()`
  clearing the second mark too, a `DeltaNode` that held a difference of 7 before the restore saves 7 where its snapshot
  kept 3, and a `ThresholdNode` that had taken no sample saves `sampled` false where its snapshot says true, so that a
  restart from that save publishes no value for a node whose state has samples. The net adds no byte and nothing to
  `eval()`; each restore through the engine calls `takeRestoreMark()` twice on each stateful node and keeps the nodes
  the store restored in its own list, in place, with no allocation (What it costs): it breaks no bar of the plan. What
  it cannot do: outside an `Engine` nothing finishes a store's nodes for it, so a store of one's own calls
  `finishRestore()` itself, which the release note says.
- **D2. What the state does not give, the snapshot keeps; a snapshot saved after this change that lacks it is refused,
  and one saved before it restores with stand-ins.** `DeltaNode`, a warm `DelayNode` and `LatchedDebounceNode` hold a
  value their state does not give: the difference of the last two samples, the sample that left the delay, whether the
  last sample was an edge. `ThresholdNode`, `DebounceCountNode` and `LatchedDebounceNode` cannot tell from their state
  whether they have taken a sample (`triggered` false, a count of 0). Each writes what it holds wherever it applies (The
  fix): `sampled` in the three, and `delta`, `delayed` or `edge` in a node that has a value to keep, or `standIn` where
  it holds a stand-in or a value the restore would not give back. So a snapshot saved after this change gives the
  restored node the value and the mark it saved, as its twin that never stopped holds them, into a graph built afresh
  and into one that has run.

  The rule that a missing required value is a loud error decides the rest. A snapshot saved after this change says that
  it holds every key that applies: `JsonFileStateStore` writes `"revision": 1` into its envelope, and each node's bag
  from a file with a revision answers yes to `INodeState::holdsEveryKey()`, as `InMemoryStateStore`'s bags do, which
  only `saveState()` fills. A node then reads a key that applies whether the bag holds it or not (`detail::readsKey()`),
  so one that is absent is refused by name, as flywheel-dag#99 refuses every other (`INodeState: node 'n': key absent:
  'sampled'`), before the restore changes anything. In such a snapshot an absent key is damage and nothing else. A value
  of another type is refused, `standIn`'s and `sampled`'s too, and so are `standIn` beside the value it stands in for,
  which no node saves, and a revision that is not an integer from 1 below 2^63, written as one. The revision is read as
  `version` is, an integer: flywheel-dag#99's D3 takes a count written in a fraction's notation, `3.0`, because such a
  count restores today, and no file with a revision restores today. `version` itself is read through an `int`, so that a
  file whose `version` reads as 1 through one, 4294967297 or −4294967295, restores as version 1 (flywheel-dag#115):
  `JsonFileStateStore`'s comment states that, citing the issue. Read as the revision is, through a `std::int64_t`, it is
  refused, a line of `JsonFileStateStore::restore()` and a case of the revision's test. The default leaves it to
  flywheel-dag#115, which exists on the merge and does not touch a restored node's sample; folding it into this change
  is Rob's call.

  A snapshot saved before this change, by any version since v1.4.0, holds none of the keys, and nothing in it gives
  them. Its file has no revision, and it restores with the stand-ins: `DeltaNode`, a warm `DelayNode` and
  `LatchedDebounceNode` restored into a node that has published nothing hold the zero difference, the initial value and
  no edge until their next sample, and keep their value when restored into one that has published; and the three are
  restored as nodes that have sampled, so that one saved before its first sample takes no sample at its first
  evaluation, where its twin takes one. The alternative refuses that snapshot too, by the rule. Measured on the
  prototype with every file read as one at revision 1 (hand-made change E6), it refuses every file that v1.4.0 and
  `84e23f1` save of the 18 rows after 0, 1, 3 and 20 samples: at 0 samples with `INodeState: node 'n11': key absent:
  'sampled'`, a `ThresholdNode`'s, and after a sample with `INodeState: node 'n7': key absent: 'delta'`, a
  `DeltaNode`'s. Restored alone, 3 of the 18 rows are refused at 0 samples, 5 at 1 and at 3, and 7 at 20. A file of an
  `EWMANode`, a `DeltaNode` and another `EWMANode` that `84e23f1` saved after 5 samples throws `INodeState: node 'd':
  key absent: 'delta'` with the first `EWMANode` restored and the second cold, and on the stack with flywheel-dag#100
  with all three as they were before the restore, here cold. Every graph with a `ThresholdNode`, a `DebounceCountNode`,
  a `LatchedDebounceNode`, a `DeltaNode` that has taken a sample or a warm `DelayNode` starts cold across the upgrade.
  That breaks the bar this plan keeps, as flywheel-dag#98's D3 does: a snapshot that any version since v1.4.0 saves
  restores in any other. No design that reads only what such a snapshot holds can give the value or the mark it lacks,
  so every design that closes the stand-ins for it refuses it, and breaks that bar. I recommend the default: every
  snapshot that restores today still restores, and every one saved from this change on restores whole or is refused.
  This is Rob's to decide, beside flywheel-dag#98's D3.

  The revision keeps that bar for a snapshot saved after this change. A build before it reads no field of the envelope
  but `version`, which stays 1, and `nodes`, and no key it does not know. Measured with a probe that saves every row
  after 0, 1, 3 and 20 samples, built against v1.4.0's headers, `84e23f1`'s and the prototype's, each restoring each
  one's files: every restore returns true. v1.4.0 and `84e23f1` restore the prototype's files, the revision and D2's
  keys in them, as they restore `84e23f1`'s: `84e23f1`'s restored nodes save what its twins that took the same samples
  save, and v1.4.0's differ from its twins in the same 1 and 4 of the 18 rows after 3 and 20 samples (`RollingSumNode`;
  `RollingStats`, `RollingMinMaxNode`, `ZScoreNode` and `OutlierGateNode`), whose state the fixes since v1.4.0 save
  otherwise. The prototype restores both older builds' files with the stand-ins above and nothing else, but for the rows
  of v1.4.0's that `84e23f1` restores otherwise too. A later revision is read as revision 1, so this change restores the
  files of a later build, which hold revision 1's keys.

  A store of one's own keeps `holdsEveryKey()`'s default, no, until it says yes for the bags it knows hold every key:
  nothing tells the engine which of its snapshots were saved before this change, so a default of yes would refuse every
  one of them, which breaks the bar as above. Its nodes keep the stand-ins for a key its bags lack, and `contains()`'s
  default, no, keeps a store written before this change compiling and running with them
  (`AStoreWhoseNodeStateCannotSayWhetherItHoldsAKeyGivesTheStandIns`).

  Read only where the bag holds them, as `01a24e6` reads them, the keys let a snapshot saved after this change that lost
  `sampled` restore silently as a node that has sampled; and there, reading `sampled` as the key's absence
  (`!s.contains("sampled")`) in the three classes passes all 132 tests of the three suites the review ran, whose
  snapshots of every row are saved after 20 samples, where `01a24e6` writes no `sampled`. flywheel-dag#99's two tests
  over every row here take the snapshot saved before the first sample as well as the one after 20:
  `EveryStatefulNodeRefusesAValueOfAnotherType`, at revision 1, and `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, in
  which a snapshot at revision 1 that lacks any one key is refused, and one without a revision that lacks one of D2's
  keys restores with its stand-in. The review's change, hand-made change E1, fails 10 tests, both of those among them.
  `ASnapshotFileSaysWhetherItsBagsHoldEveryKey`,
  `InMemoryStoreTests.RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState`, `TheInMemoryBagHoldsEveryKey`,
  `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` and `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, in
  which each node restored with a stand-in saves `standIn` before its next sample and a node restored from that at
  revision 1 holds the stand-in too, hold the rest.

  Measured (What it costs), the keys and their revision break no bar of the plan: no class grows; no `eval()`,
  `partials()` or source's push path gains an instruction under Apple clang, and under GCC 13.3, whose counts are of the
  whole fix, no instruction there reads or writes a key; `--invariants` matches, at 0 `allocs/cycle`. They cost a save
  and a restore alone: a node that writes them adds 13 to 28 bytes to the snapshot, and a save or a restore of it takes
  22 to 175 ns and up to 7 allocations more a call; the file of the 18 rows' nodes after 20 samples grows from 3,007
  bytes to 3,227.
- **D3. Until its next sample a restored node is a constant to a pass and to a reduction.** Its value comes from the
  snapshot, not from what its input holds, so its partial with respect to that input is 0, and a reduction over it is
  its value. The alternative persists `blended`, `differenced` and `passed`, three keys of D2's kind, and still needs
  the input's value at the node's last sample, which no snapshot holds.
- **D4. A class of one's own without `doRestoredValue()` keeps today's behaviour:** marked dirty by the restore, it
  takes its input's value as a sample at its next evaluation. The alternative requires the method (a `static_assert`),
  which stops every such class compiling until it gives one.
- **D5. The restore evaluates nothing; a node over an input that has not run keeps what its sources hold.** A node the
  snapshot does not hold, or whose `persistState()` is false, between a restored node and its sources, takes its first
  sample at the first cycle, from what that cycle brings, as in a graph never restored.
  `ANodeTheSnapshotDoesNotHoldTakesTheSamplesOfAGraphNeverRestored` measures it: an `EWMANode` of 0.5 that the snapshot
  does not hold, behind an `AsyncInput` that holds 4, with a restored `RollingSumNode` of 4 over it. After the restore
  the `EWMANode` is dirty and has taken no sample. A step with nothing gives it 4, as its twin never restored, and
  leaves the sum as saved; a post of 10 then gives it 7, its twin's, and the sum takes 7. With no empty step first, the
  post gives it 10, its twin's, and the sum takes 10. The two alternatives each break that graph. The first has the
  second half pull the input, which gives the node the snapshot does not hold its first sample at the restore: on that
  design's prototype, rebased onto the merge, the `EWMANode` is clean and initialized after the restore, and holds 7
  after the post of 10 where its twin holds 10, the 4 it took at the restore kept in its average. The second leaves the
  restored node dirty behind such a node, to take that node's first value as a sample: flywheel-dag#101 again, for that
  node; the merge does this, and its sum takes 4 at the empty step. Watching the sources costs the two virtuals of
  `NodeBase` and, at the restore, one walk from the nodes over an input that has not run to their sources, which every
  node of one `finishRestore()` shares: behind one chain of 100, 10,000 nodes walking each on its own took 55.1 ms and
  2,180,000 allocations, and sharing the walk 0.086 ms and 218, beside 2.4 ms for the first half (What it costs).
- **D6. A sample that reached the graph before the restore is taken at the next cycle, once.** An input set between two
  cycles, then a restore: a node that has run, dirty over the value, stays dirty and takes it; a node that has not run
  finds it at the source (`heldUnpulled()`) and takes it too; in either case as a twin never restored does. The
  alternative drops it: the restored node holds its restored value until the source is given another. Measured with
  `ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore`'s graph: a `RollingSumNode` of 8 over a doubling
  `ComputeNode`, saved at a sum of 12 over 3, restored into a graph that has run two cycles, of 7 and 8, with 10 set
  after the second and before the restore, or nothing set, then one `step()`:

  | The node restored | Set before the restore | The merge | Design (ii) alone | The fix |
  |---|---|---|---|---|
  | has run | 10 | 32 over 4 | 32 over 4 | 32 over 4 |
  | has not run | 10 | 32 over 4 | 12 over 3 | 32 over 4 |
  | has not run | nothing | 28 over 4 | 12 over 3 | 12 over 3 |

  A graph given the snapshot and then 10 holds 32 over 4, and one given it and nothing 12 over 3. The fix gives both;
  the merge takes the 8 the input held as a sample when nothing was set, and design (ii) alone, without
  `heldUnpulled()`, drops the 10 at a node that has not run: measured again on the prototype as it stands with
  `Input::heldValue()` ignoring `heldUnpulled()`, one of Step 1's hand-made changes, the column's three figures are the
  same. `heldUnpulled()` is read only by a restored node's walk to its sources, so it gives no sample to a node the
  snapshot does not hold. In the same graph with an `EWMANode` of 0.5 that the snapshot does not hold in place of the
  doubling node, and a sum saved at 6 over 3, the `EWMANode` takes 10 as its first sample with 10 set and 8 without, as
  its twin never restored does, on the merge and with the fix; the sum takes the 10, 16 over 4, and without it holds 6
  over 3, where the merge takes 8, 14 over 4.

  A source no evaluation has pulled holds no sample: in a graph built afresh, a value set before the restore and the
  first cycle is held, not taken, so that a program that gives its sources their last values at start-up does not give
  its restored nodes a sample. What decides: whether a value given before a restore is a sample. `unpulled_` costs no
  byte, in padding, and no instruction on the path of a source given a value, under Apple clang or GCC 13.3:
  `markClean()` clears it in the store that clears the dirty mark, an `strh` where the merge has an `strb` (What it
  costs). By count, GCC adds one under D9's second design: `AsyncQueue<double>::flush()`, whose text is the merge's, is
  261 instructions against 260, because GCC inlines `std::vector<double>`'s destructor where the flush lets go of the
  batch it published, which takes two calls off its path; D9 weighs it. A flag that each source set where it is given a
  value, measured before, cost 4 to 7 instructions in each of the five sources' `set()` or `flush()`; the two agree for
  the five sources, which are dirty only when given a value.
- **D7. A node behind a source that cannot say takes its next input as a sample, as today; a compute node of no inputs
  can say.** An always-dirty node fires at every pull, so a node behind it takes a sample at every cycle in a graph
  never restored too. Besides the five sources, a compute node of no inputs can say: `ComputeNode`,
  `InPlaceComputeNode`, `MemoizedComputeNode` and `TweakableComputeNode` of no `Ins` (`aad::DifferentiableNode` takes at
  least one input, `static_assert(N > 0)`). Nothing upstream invalidates one, so it is dirty only when new or when its
  caller invalidates or tweaks it, and its value is its own evaluation's. Each counts the evaluations that find it
  dirty, and the forced evaluations (`forceRecompute`) that find it clean and publish another value, in four bytes of
  `NodeBase`'s padding (under D9's second design, the word that holds a stateful node's marks: no node is both), gives
  the count from `heldValue()`, and has been given a value since (`givenSince()`) if it is dirty or has counted another
  evaluation, its first excepted. So a restored node behind it takes no sample from its first value, which a program
  that builds the graph afresh gives it at start-up, as it takes none from what a source holds before the first cycle
  (D6); and takes as a sample any invalidation or tweak after that, before the restore or after it, whether the node
  then gives another value or the same, as its twin, whose stateful nodes are `Eager`, takes one. That decides the joint
  review's edge, a node of no inputs whose functor reads state its caller changes and which the caller invalidates by
  hand: a sample, once the node has a value. A forced evaluation of a clean one is a sample only when it publishes
  another value, which reaches its consumers as a cycle's would: one that gives back the value it holds tells its
  consumers nothing, and the twin's take no sample. Counting every forced evaluation gives the restored node a sample
  there, and counting none misses the other value (the hand-made changes of Step 1). The review measured the first value
  on its probe: a `RollingSumNode` of 8 over x·k, k a `ComputeNode` of no inputs that gives 2, saved at 12 over 3 and
  restored into the graph built afresh, gives 12 over 4 at a step with nothing under both of D9's designs, k's first
  value taken through the product as a sample, then 32 over 5 after 10, where its twin gives 12 over 3, then 32 over 4.
  Its variant, a `NodeBase::neverGiven()` true for a `ComputeNode` of no inputs, for which the walk keeps nothing, gives
  the twin's figures and passes the five suites; but it keeps nothing for k once k has evaluated either, so a hand
  invalidation then gives the restored node no sample where its twin takes one. Comparing k's value, as for a source,
  misses an invalidation that gives back the same value when another reader evaluates k first. The count misses neither,
  and its 0 says what `neverGiven()` says, which it replaces; it is compared modulo 2^32. Measured (What it costs): the
  four classes keep their size, the count in padding, and a compute node with inputs keeps its code. Of no inputs, under
  Apple clang, `ComputeNode<double>`'s `eval()` goes from 49 instructions to 53 and its `publish()` from 107 to 115
  under either of D9's designs, none of them on the clean return, and `MemoizedComputeNode<double>`'s clean return gains
  two, a pair of registers saved and restored. Under GCC 13.3 the `eval()` goes from 80 to 86, and the `publish()` from
  83 to 88 under (B) and to 78 under (A), where GCC calls the increment of the count of the value it returns, which the
  merge does in line; none of them is on a clean return, `MemoizedComputeNode<double>`'s included. Behind k, 10,000
  restored nodes walk with 13 allocations more, and take no sample at their first evaluation, where without the count
  each takes one. A source of one's own joins by giving `heldValue()`, and `givenSince()` if its value moves without its
  being given one, and by being dirty only when given a value, as the five are; until it does, a node behind it keeps
  today's behaviour. `ARestoredNodeBehindASourceThatCannotSayTakesItsNextInputAsASample` pins it, and
  `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` and
  `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample` the compute nodes of no inputs. The alternative
  refuses the restore of a node behind a source that cannot say, which breaks a graph that works today.
- **D8. `Engine::restoreState()` throws inside a cycle**, as `addOutput()`, `install()`, `step()` and `run()` do
  (`refuseInCycle()`). Called from an output callback, a restore changes the state of nodes the cycle has evaluated, or
  is about to; since the second half reads whether each node and its input are dirty, a restore inside a cycle would
  read the cycle's half-done marks. flywheel-dag#107 tracks the rest, `saveState()` inside a cycle and either call from
  another thread, which nothing refuses: the comment over `restoreState()` cites it as the limitation it tracks.
  `ARestoreInsideACycleIsRefused` pins the refusal: thrown from a callback, the message is `Engine::restoreState()
  called during a cycle`, and the restore changes nothing.
- **D9. The restore's marks in a track of the node's own, 8 bytes in each stateful node; or in the padding of
  `NodeBase`, with the sources' list in a table outside the node, which adds no byte.** Both are prototyped, and both
  pass every test (the five suites, 149 tests; the other 32, 822) and match the bench's invariants. They behave the same
  where a restore's second half throws, which the prototypes did not, once a publish that throws leaves its node as it
  was (What the rollback of flywheel-dag#100 gets): with flywheel-dag#100's engine change over them, the five suites
  pass under both, 164 tests, 168 with the review's part 2d, 169 with the test of what a publish lets go, and 170 on
  `3154ba3` and `ce2dc8f`, which add flywheel-dag#100's `ANodePutBackSavesWhatItSavedUntilItsNextSample`. (A), the
  plan's default, is the track above: a `std::unique_ptr<detail::RestoreTrack>` in `StatefulNodeBase`. (B) keeps the
  phase and its three marks in the low byte of a word of `NodeBase` (`restoreWord_`, 12 bytes in, in the padding after
  `heardMaybe_`, which only `StatefulNodeBase` reads and writes, and in which a compute node of no inputs keeps D7's
  count), and the list of what its sources held, for a node that keeps one, in a table for the process, keyed by the
  node's address, under a mutex, and never destroyed, so that a node destroyed at exit still finds it; a node takes its
  entry out at its first evaluation, at a publish, or in its destructor. What D2's keys gave takes the byte's top two
  bits (nothing, a value, a stand-in, or no sample), and a value kept waits in an entry of the table's own from the
  first half until the node publishes it. Measured (What it costs; Apple clang's counts, then GCC 13.3's): (B) adds no
  byte to any class, where (A) adds 8 to each class of `StatefulNodeBase`; `eval()` is the same length under both, two
  instructions on the path of a node no restore has reached, (B)'s reading a byte beside the dirty mark and (A)'s a word
  192 bytes into an `EWMANode`; `partials()` is 36 instructions under (B) and 39 under (A), from 33; the destructor 173
  instructions under (B) and 135 under (A), from 130, (A)'s track let go through its deleter. Under GCC `eval()` is the
  same length under both too, 134 instructions from 128 in `EWMANode`'s, with the merge's clean return and the test on
  the dirty path under both; `partials()` is 90 under (B) and 38 under (A), from 85, (A)'s calling the push of its
  partial, which the merge and (B) do in line: 28 instructions on the path of a node no restore has reached under (B),
  two more than its test, as in `ZScoreNode`'s, and 30 and the push's 14 under (A), from 20; the destructor's clones 157
  instructions under (B), which call the one that tests the marks, 134, and 375 under (A), from 371; under (B)
  `AsyncQueue<double>::flush()` is one instruction longer, by an inlining of the unit's that takes two calls off its
  path, which no design of (B) holds; and under (B), with a publish that throws changing nothing, each compute node's
  `publish()` is 18 instructions longer, those with inputs too, 101 from 83 in `ComputeNode<double, double>`'s, by an
  inlining of the unit's that runs the copy of the published value in line, 10 instructions fewer on the path of a
  publish of another value; a copy in place of the move holds the count and costs the path those 10, and is not taken.
  GCC calls the push under (A) because the unit's budget for inlining has run out by the time it reaches the call, and
  holds it in line with the budget raised; neither closing design moves it, nor the restore's functions marked cold,
  which make `publish()` call its increment again, and no design of (B) measured takes its two instructions off
  `partials()`. The push would stay in line in every unit only with an `aad::Partials` that appends without
  `std::vector::push_back()`, which changes the type `entries()` returns and every node's push, on the merge's code too,
  which this plan keeps (What does not change): a change of its own, flywheel-dag#116. At the restore (B) makes no
  track, and a table entry under the lock for each node that keeps its sources: for 10,000 nodes behind one chain of
  100, on the prototype, the walk takes 0.29 ms and 10,218 allocations under (B) against 0.086 ms and 218 under (A), the
  first evaluation after 0.39 ms against 0.14 ms, and `Engine::restoreState()` through an `InMemoryStateStore` 2.04 ms
  against 1.92 ms. On `cbbd07a` (A) and `a319be2` (B), and with the review's part 2d over them, the builds in one
  rotation, three rounds of the three shapes: (B)'s first evaluation asks the table what the node keeps before it takes
  it out, a second lock and lookup, which takes it from 0.36 ms to 0.43 ms behind one chain of 100, from 0.84 ms to 0.93
  ms in chains of their own and from 0.047 ms to 0.056 ms on a chain of 1,000, 6 to 9 ns a node; and takes it out only
  once its pull has returned, which adds about 7 ns a node in chains of their own, 0.93 ms to 1.01 ms, nothing behind
  one chain of 100, 0.426 ms to 0.428 ms, and 0.056 ms to 0.060 ms on the chain of 1,000. (A)'s is the same on `cbbd07a`
  and with the fixes: 0.554 ms and 0.559 ms in chains of their own, 0.137 ms and 0.135 ms behind one chain of 100, and
  0.027 ms on the chain of 1,000. Both costs are on the restore's path, at a restored node's first evaluation, and not
  on the path of a node no restore has reached, which is the plan's bar. No design takes the check out of `eval()`: a
  node that keeps its sources decides at its first evaluation whether one was given a value. What (B) costs that is not
  a number: the engine's second static for the process, after `MemoizedComputeNode`'s cache, and the first with a lock,
  which every restore takes, and every first evaluation after one, twice where the node keeps its sources, across
  engines and threads; and a byte of `NodeBase` that one derived class uses. What decides: whether 8 bytes in each
  stateful node are worth more than a table and a lock for the process, and under GCC which of the units' inlinings to
  take, (A)'s push called in `partials()`, or (B)'s two instructions more than its test on the path of two `partials()`,
  its instruction more in a queue's `flush()` and its 18 more in each compute node's `publish()`. Both add the same
  instructions to `eval()` under either compiler, and the lock is off the hot path, taken only at a restore, at a
  restored node's first evaluation, and when a node that still keeps its sources is destroyed: a preference for no bytes
  over a cleaner design takes (B). (A) is the default here because Step 1's hand-made changes ran on it. Step 1 times
  the bench under both, and the numbers go to Rob before Step 2; under (B), Step 1 is made again with it, before the
  push, and its hand-made changes run again on (B)'s code.

## Steps

Every commit subject is scoped to flywheel-dag#101 in the repo's `type(#N): …` form; the subjects below omit the
scope. Steps 1 and 2 end with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with
`-Werror` (the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on. The plan
lands after flywheel-dag#99's and before flywheel-dag#100's.

### Step 0 — Approval

The plan is committed as Proposed and pushed with the work, once approved. A comment on flywheel-dag#101 gives its path.

**Done when:** `git status` is clean on that commit and the issue carries the path.

Commit: `docs: add plan for a restored node that takes no sample until one reaches it`.

### Step 1 — The fix, tests first

In `tests/test_engine_state.cpp`, whose list of tests at its top gains each:

| Test | Asserts |
|---|---|
| `EngineStateTests.ARestoredNodeTakesNoSampleAtAStepThatBringsItNone` | the issue's case: after the restore, two `step()`s with nothing posted leave `filled()` 3 and `sum()` 6 and deliver 6 once; post 10, and the sum is 16 over 4 |
| `EngineStateTests.AGraphRestoredGoesOnAsOneThatNeverStopped` | every class, and a Lazy `ComputeNode`, in one graph behind an `AsyncInput`, all outputs, and no feedback edge (flywheel-dag#111); 20 steps, a sample at each but every fifth, saved, and restored into the graph built afresh; steps 21 to 40, 21 bringing nothing, beside the graph that never stopped: at every step each node saves what its twin saves, and the outputs hold the twin's values, to the bit, the three that D2's keys give included; step 21 delivers every output once, and from step 22 each step delivers what the twin's does |
| `EngineStateTests.AGraphGivenBackItsOwnSnapshotGoesOnAsItWas` | the same graph given its own snapshot after step 20, beside a twin never given it: a step that brings no sample, then 12 that bring one; at each the outputs hold the twin's values and the step delivers what the twin's does |
| `EngineStateTests.AValueSetBeforeARestoreIsTakenOnceAtTheNextStep` | an `EWMANode` and a `RollingSumNode` over it, behind an `Input` set to 7 after their snapshot is taken, then given that snapshot in either order: the next three steps, the first bringing nothing, deliver what a twin's deliver, the 7 taken once (D6) |
| `EngineStateTests.NodesRestoredInAnyOrderTakeNoSample` | an `EWMANode`, a `ZScoreNode` and an `OutlierGateNode`, each with a `RollingSumNode` over it, restored into the graph built afresh and into one that has run, with each consumer before or after the node it reads: a step with nothing leaves the six as saved, and two more samples as the graph saved |
| `EngineStateTests.AGraphGivenAnEarlierSnapshotDeliversItsValueAtTheNextStep` | a graph that took 1 to 5, given its snapshot from after 3: the next step delivers 6 and takes nothing; post 10, and it delivers 16 over 4 |
| `EngineStateTests.ANodeTheSnapshotDoesNotHoldTakesTheSamplesOfAGraphNeverRestored` | D5's figures |
| `EngineStateTests.ARestoredNodeBehindANodeThatHasNotRunTakesTheNextSample` | a `RollingSumNode` restored behind a doubling `ComputeNode` that has not run: a step with nothing leaves 12 over 3; post 10, and it holds 32 over 4 |
| `EngineStateTests.ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes` | a snapshot saved before the first step, restored into the graph built afresh: every step delivers what a twin never restored delivers |
| `EngineStateTests.ARestoreInsideACycleIsRefused` | D8: `restoreState()` from an output callback throws `Engine::restoreState() called during a cycle`, the sum keeps 35 over 3, and a post of 1 gives 36 over 4 |
| `EngineStateTests.ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn` | a `RollingSumNode` over an `Input` no step has pulled, restored twice before a step: the step leaves 6 over 3 and delivers 6; with 10 set between the two restores, 16 over 4 |
| `EngineStateTests.ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore` | D6's figures |
| `EngineStateTests.ARestoredNodeBehindAQueueTakesNoSampleWithoutABatch` | a `RollingSumNode` over the sum of an `AsyncQueue`'s batch, restored into the graph built afresh and into one whose queue holds the last batch another node read: a step with nothing leaves 6 over 3; a batch of 4 and 5 gives 15 over 4 |
| `EngineStateTests.ARestoredNodeLetsGoOfWhatItKeptOfItsSources` | a `RollingSumNode` restored behind a doubling `ComputeNode` that has not run keeps the value its `Input` holds: that value is freed once the input holds another, after the step that held, and after a second restore; the next step takes 10, 22 over 4 |
| `EngineStateTests.ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` | a node of the test's own, over a type that counts its instances alive, whose snapshot keeps its last value, 3, beside its count of samples, restored by `InMemoryStateStore` behind a `ComputeNode` that passes its input on and has not run, then restored again after its `Input`, holding 4 at the first restore, is given 5: after each restore the instances alive are the value the `Input` holds and the 3 the node publishes, neither the value the snapshot kept nor, after the second, the 4 the first restore kept of the node's source; the next evaluation takes 5 |
| `EngineStateTests.ARestoredNodePutBackBeforeAStepTakesNoSample` | the same node, restored by the engine and then given back its own state by `restoreState()` alone, as a store puts a node back: a step with nothing leaves 12 over 3; set 5, and it holds 22 over 4 |
| `EngineStateTests.AStoreThatOnlyRestoresItsNodesGivesWhatTheStoresGive` | D1's net: a store of the test's own that saves each node and restores it by `restoreState()` alone, through an `Engine`, into a graph that has run, one built afresh and one with a sample waiting: the steps after the restore give what `InMemoryStateStore`'s restore gives, 12 over 3 delivered, and 22 over 4 with the sample |
| `EngineStateTests.AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive` | a running sum over another, restored through an `Engine` into a graph that has run by the test's store, which hands the outer sum, the inner, or neither to an `InMemoryStateStore` that finishes it, and leaves the rest to the engine: the next two steps give what `InMemoryStateStore`'s restore gives, 10 over 3 delivered, and 26 over 4 after 10 |
| `EngineStateTests.ANodeRestoredThroughAnEngineIsFinishedOnce` | a node that counts the values it gives from its state, restored through an `Engine` by `InMemoryStateStore`, which finishes it, and by the test's store, which leaves it to the engine: each publishes once, and a node the snapshot does not hold none |
| `EngineStateTests.ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` | the test's store throws, returns false, or puts back what it restored and throws, after one node; a later restore through the engine of another node alone publishes that node once and the first none |
| `EngineStateTests.ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem` | a running sum whose `doRestoredValue()` throws while a flag holds, and a `RollingSumNode` of 8 after it, over an `Input` that has not run, restored by `InMemoryStateStore` from a snapshot after 1 to 3, which leaves both watching the `Input`, then with the flag set from one after 1 to 4, whose `finishRestore()` throws at the first: an evaluation with nothing given holds 6 and 6, the second over 4 samples summing 10, and 10 then gives 20 and 20 over 5; with 10 given before the first evaluation, 20 and 20 over 5 |
| `EngineStateTests.ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept` | a running sum whose `doRestoredValue()` throws, registered before a `DeltaNode<double>` and a `ThresholdNode<double>` whose snapshot holds a delta of 3 and a sample, restored through an `Engine` by the test's store and by `InMemoryStateStore` into nodes that hold a delta of 7 and no sample: the restore throws, and a save then holds `delta` 3 and `sampled` true, as it does after a restore from a store that holds nothing, which returns false; after the next sample, of 10, it holds `delta` 6 |
| `EngineStateTests.ANodeWhosePublishThrowsInAConsumerIsLeftPublished` | a `RollingSumNode` of 8 over a doubling `ComputeNode` that has not run, left keeping its `Input`'s value by a restore of 12 over 3, under a consumer whose invalidation throws while a flag holds: a restore of 20 over 4 throws in the consumer, and with 10 set the next evaluation gives 40 over 5 |
| `EngineStateTests.ARestoredNodeWhoseSourceCannotSayKeepsWatchingIt` | the same sum restored at 12 over 3 behind a source whose `givenSince()` throws while a flag holds: the first evaluation throws; with 5 given, the next gives 22 over 4 |
| `EngineStateTests.ARestoredNodeWhoseInputThrowsKeepsWatchingItsSources` | the same sum restored at 12 over 3 behind a doubling `ComputeNode` whose functor throws while a flag holds: the first evaluation throws; the next, with nothing given, leaves 12 over 3; with 5 given, the next gives 22 over 4 |
| `EngineStateTests.ARestoredNodeBehindTwoSourcesTakesAValueGivenToEither` | a `RollingSumNode` restored over the sum of two `Input`s that has not run, beside one over the first `Input` alone: a step with nothing leaves both as saved; a value given to either source is a sample for the first, 18 or 17 over 4, and only one given to the first for the second, 13 over 4 |
| `EngineStateTests.ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` | D7, the joint review's probe: a `RollingSumNode` of 8 over x·k, x an `Input` and k a `ComputeNode` of no inputs that gives 2, saved at 12 over 3 and restored into the graph built afresh, x set to 3 at start-up: a step with nothing leaves 12 over 3, and 10 then gives 32 over 4, as its twin; the same with an output of k's own, registered first, that gives k its first value before the sum reads it; k's captured factor set to 3 and k invalidated by hand before that step, which a restored node cannot tell from k's first value, leaves 12 over 3, and 10 then gives 42 over 4; with an output of k's own registered first, whose callback invalidates k at that step before the sum reads it, 18 over 4, as its twin; the same with k each of the three other compute nodes of no inputs (a `TweakableComputeNode` tweaked in place of the factor) |
| `EngineStateTests.ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample` | D7's edge: the same graph built afresh, x set to 3 at start-up and k's functor reading a factor it captures, k evaluated before the restore by an output of its own, registered first, and the sum's branch not; each case from the restore: a step with nothing leaves 12 over 3; the factor set to 3 and k invalidated by hand, after the restore or before it, gives 21 over 4 at the next step; and k invalidated with the factor left at 2 gives 18 over 4, though its output evaluates it again, to the same value, before the sum reads it; k evaluated again under `forceRecompute` while clean gives 12 over 3 when it gives back its value, and 21 over 4 when it publishes 3, its factor set with no invalidation; each as its twin, and the same with k each of the three other compute nodes of no inputs |
| `EngineStateTests.AStoreWhoseNodeStateCannotSayWhetherItHoldsAKeyGivesTheStandIns` | D2: a store of the test's own whose node state keeps the defaults of `contains()` and `holdsEveryKey()` compiles, and restores D2's five classes, saved after this change, with the stand-ins and as nodes that have sampled, as a snapshot saved before this change restores them |

In `tests/test_json_state_store.cpp`, with flywheel-dag#99's `everyStatefulNode()` rows
(`tests/stateful_node_rows.hpp`):

| Test | Asserts |
|---|---|
| `JsonStoreTests.EveryStatefulNodeTakesNoSampleAtAnEvaluationThatBringsItNone` | every row, after 1, 3 and 20 samples, restored into a node built afresh: an evaluation that brings no sample leaves the state saved and the value saved, D2's three included, but for `DeltaNode<std::int64_t>` after 3, whose difference, −2^63 + 1, no double holds (flywheel-dag#103), and which holds the stand-in; one more sample gives what the node saved gives |
| `JsonStoreTests.EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas` | every row, with and without a sample waiting: the store gives the node its own snapshot, and it is dirty as before, holds the same value object, and takes 5 more samples as its twin |
| `JsonStoreTests.EveryStatefulNodeGivenBackItsStateAloneIsAsItWas` | the same, given back by `restoreState()` alone, as flywheel-dag#100 puts a node back |
| `JsonStoreTests.ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` | D2's stand-ins, for a snapshot saved before this change, in a file without a revision: the three snapshots with `delta`, `delayed` and `edge` dropped, restored afresh, hold the stand-in, and restored into a node that holds a value keep it; each node holding the stand-in, saved before its next sample, says `standIn` in place of the value, and that snapshot, at revision 1, restored afresh, holds the stand-in too and takes the next sample as the node saved does; `LatchedDebounceNode`'s snapshot that says `standIn`, at revision 1, is refused with `standIn` 5, `"true"` or null, naming `standIn`, and without `standIn` with `INodeState: node 'n': key absent: 'edge'`; and with `standIn` beside an `edge`, at revision 1 or without one, with `LatchedDebounceNode 'n': the snapshot holds both 'standIn' and 'edge'`, through the store and given alone to a node that has taken samples, which then saves what it saved |
| `JsonStoreTests.ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas` | D2's three, saved before their first sample and restored from a file without a revision, with `sampled` dropped, over inputs that would trigger them: each holds its untriggered value at the next evaluation, and the threshold and the count trigger at their next sample |
| `JsonStoreTests.ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive` | D2: `DeltaNode` and a warm `DelayNode` at both types, and `LatchedDebounceNode` at an edge and between edges, restored into a node built afresh and into one that has taken other samples since the save: at an evaluation that brings no sample each holds its twin's value, to the bit; one more sample gives its twin's value and state |
| `JsonStoreTests.ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot` | D2: `ThresholdNode`, `DebounceCountNode` and `LatchedDebounceNode` saved before their first sample, restored into a node built afresh and into one that has sampled: each takes its next evaluation's input as its first sample, as its twin |
| `JsonStoreTests.ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` | D2 and flywheel-dag#104: `DeltaNode<double>` holding infinity or −infinity, and a warm `DelayNode<double>` holding infinity or NaN, save `standIn` true in place of `delta` or `delayed`; the snapshot restores, and the node holds the stand-in; at revision 1 the snapshot with `standIn` 5, `"true"` or null is refused, naming `standIn`, and without `standIn` with `INodeState: node 'n': key absent: 'delta'` or `'delayed'`; with `standIn` beside `delta` or `delayed`, at revision 1 or without one, it is refused with `DeltaNode 'n': the snapshot holds both 'standIn' and 'delta'`, or `DelayNode 'n'`'s for `delayed`, through the store and given alone to a node that has taken samples, which then saves what it saved |
| `JsonStoreTests.EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven` | D2: every row, saved before its first sample and after 1, 3 and 20, restored into a node built afresh, into one that has taken 20 other samples, and given back to the node that saved it, and saved again before its next sample, between `restoreState()` and `finishRestore()` and once the store's restore has finished: it saves the snapshot it was given, D2's keys included |
| `JsonStoreTests.ContainsSaysWhetherTheBagHoldsAValue` | `contains()` of the JSON node state: a key of each of the four types, set, holds a value, also after a round trip through the file; a key never set, or made by the non-const `operator[]` and never assigned, holds none |
| `JsonStoreTests.ASnapshotFileSaysWhetherItsBagsHoldEveryKey` | D2: the file the store saves holds `revision` 1; a node restored from it finds that its bag and the bag's sub-bag hold every key (`holdsEveryKey()`), and from the file at revision 2 too; from the file without a revision, and in a bag made by hand, that they do not; a revision of `"1"`, 0, −1, 1.5, 1.0, 2^63, 2^64, true or null, each written so in the file, is refused, naming `revision`, before any node changes |
| `InMemoryStoreTests.RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState` | D2: `InMemoryStateStore`'s bags hold every key; a `ThresholdNode` given a snapshot that holds `triggered` true and no `sampled` throws `INodeState: node 'threshold': key absent: 'sampled'`, and takes its first sample, below its level, as a node never restored does |
| `JsonStoreTests.ARestoreLeavesANodeTheSnapshotDoesNotHoldAsItWas` | a `ThresholdNode` the snapshot does not hold, restored beside an `EWMANode` it holds, stays dirty and takes its first sample |
| `JsonStoreTests.ANodeGivenTheStateOfANewNodeTakesAFirstSampleAgain` | an `EWMANode` given the state of a new node takes its input as its first sample; given back its own before that, it holds that snapshot's value |
| `JsonStoreTests.AZScoreNodeGivesTheStatsItSharesTheirRestoredValue` | a `RollingStats` shared by a `ZScoreNode` that alone is restored, evaluated on its own: the restored mean, over 3 samples |
| `JsonStoreTests.ARestoredNodeBehindAReplayInputTakesNoSampleAtACycleThatBringsItNone` | a `RollingSumNode` over a `ReplayInput`: a cycle that gives the input nothing leaves 6 over 3, and the next, which gives it 10, 16 over 4 |
| `JsonStoreTests.ARestoredNodeBehindASourceThatCannotSayTakesItsNextInputAsASample` | D7: behind an always-dirty node the next evaluation takes 2, 8 over 4; over an `Input`, an evaluation with `forceRecompute` takes it, and one without does not |
| `JsonStoreTests.ARestoredNodeBehindAReplayQueueTakesNoSampleWithoutABatch` | a `RollingSumNode` over the sum of a `ReplayQueue`'s batch: an empty batch leaves 6 over 3, and a batch of 4 and 5 gives 15 over 4 |
| `JsonStoreTests.ASampleGivenToASourceBeforeARestoreIsTakenOnce` | D6 at each source the engine flushes, an `AsyncInput`, a `ReplayInput`, an `AsyncQueue` and a `ReplayQueue`: given 7, read by a node that has run, then given 10 or nothing before a `RollingSumNode` that has not run is restored over that node: 16 over 4 with 10, 6 over 3 without |
| `JsonStoreTests.ASampleAnotherNodeReadBeforeARestoreIsTakenOnce` | a `RollingSumNode` over an `Input` given 10 after the node last ran, which another node has read since, so that only the node's own mark says a sample waits: given back its own snapshot, it takes the 10 at its next evaluation, 13 over 3, as its twin |

The three tests over every row compare each class to the bit, and a `RollingStats`, `ZScoreNode` or `OutlierGateNode`
saved after its window filled within rounding (the window × 2^−50 of the larger of the two numbers and 1: 3 ×
2^−50, or 2^−48.4, for the rows' window of 3), in its value and in every number it saves (What the rollback of
flywheel-dag#100 gets).

flywheel-dag#99's two tests over every row change (D2). Each takes the snapshot that a node of the row's class saves
before its first sample as well as the one it saves after 20, since `sampled` is false only in the first. In
`JsonStoreTests.EveryStatefulNodeRefusesASnapshotThatLacksAKey`, a snapshot at revision 1 that drops any one key or
sub-bag is refused, D2's keys included, naming it, restored into a node that has taken no sample and into one that has
taken 3; one without a revision that drops one of D2's keys restores, and the node saves the snapshot with the stand-in,
`sampled` true and `standIn` where its value is gone; one that drops any other key is refused, as before; and the whole
snapshot restores from either file. `JsonStoreTests.EveryStatefulNodeRefusesAValueOfAnotherType` writes its snapshots at
revision 1, and refuses a value of another type under every key, `sampled` included (`standIn`'s is refused in
`ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`). In `tests/test_dag_state_store.cpp`,
`NodeStateTests.ContainsSaysWhetherTheBagHoldsAValue`: `contains()` of the in-memory node state, a key of each of the
four types, set, holds a value; a key never set, or made by the non-const `operator[]` and never assigned, holds none.
And `NodeStateTests.TheInMemoryBagHoldsEveryKey`: the in-memory node state and its sub-bag hold every key
(`holdsEveryKey()`).

In `tests/test_dag_reduce_timeseries.cpp`, `ReductionTimeseries.ARestoredNodeIsAConstantUntilItTakesASample`: an
`EWMANode`, `RollingStats`, `RollingSumNode`, `ZScoreNode`, `OutlierGateNode`, `DeltaNode`, `RateLimiterNode` and a
`DelayNode` of no ticks, each restored afresh: before it is evaluated again, `reduceReads()` reads no input and
`partials()` names none; its input's adjoint is 0, a reduction reads nothing, and the reduction's functor gives the held
value at any input; after one sample its value and adjoint are its twin's, and so are the reductions of the six that
give a step (D3). In `tests/test_stateful_node_base.cpp`,
`StatefulNodeBase.ANodeThatGivesItsRestoredValueTakesNoSampleFromARestore`: a class of the test's own with
`doRestoredValue()` takes no sample from a restore, and one without takes one (D4).

The tests run first against the merge. Of the 48, the 44 that compile against it run, and 39 fail. 5 pass with both:
four guards, which hold what must not change, `AValueSetBeforeARestoreIsTakenOnceAtTheNextStep`,
`ASampleAnotherNodeReadBeforeARestoreIsTakenOnce`, `ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes` and
`ARestoreLeavesANodeTheSnapshotDoesNotHoldAsItWas`; and `EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven`,
which the merge passes because its restore has one half and its snapshots hold none of D2's keys, and which hand-made
changes make fail (below). `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot` fails on the merge, whose snapshot
holds no `sampled`, and `RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState` because the merge restores the
snapshot, triggered. The four that compile only against the fix, the two `ContainsSaysWhetherTheBagHoldsAValue`,
`ASnapshotFileSaysWhetherItsBagsHoldEveryKey` and `TheInMemoryBagHoldsEveryKey`, join after this run. Of
flywheel-dag#99's two tests, changed (above), `EveryStatefulNodeRefusesAValueOfAnotherType` passes against the merge,
and `EveryStatefulNodeRefusesASnapshotThatLacksAKey` fails there: restored from a file without a revision, its nodes
save no `sampled` and no `standIn`. The other tests already in the five suites pass against both. The later tests run
against the merge where they compile: `ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem`,
`ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept`, `ANodeWhosePublishThrowsInAConsumerIsLeftPublished` and
`ARestoredNodeWhoseInputThrowsKeepsWatchingItsSources` fail there, and
`ARestoredNodeWhoseSourceCannotSayKeepsWatchingIt`, whose source overrides `givenSince()`, compiles only against the
fix, and so does `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes`, whose node keeps its value through `RestoreKept` and
saves it from `snapshotValue()`.

Then the fix: `IStatefulNode`'s three virtuals, `RestoreSources` and `finishRestore()` (`dag_state_store.hpp`, `.inl`),
the two stores' calls, and `Engine::restoreState()`'s refusal, net and due outputs (`dag_engine.hpp`, `.inl`);
`NodeBase::heldValue()`, `givenSince()`, `heldUnpulled()` and `unpulled_`, which `markClean()` clears (`dag.hpp`), and
the five sources' overrides (`dag.hpp`, `dag_async.hpp`, `.inl`, `dag_replay.hpp`, `.inl`); and in `dag_timeseries.hpp`
and `.inl` `detail::RestoreTrack`, and `StatefulNodeBase`'s track, `publishRestored()`, `settleRestored()`,
`takeRestoreMark()`, `evalRestored()`, `restoredUnsampled()`, `restorePending()` and `reduceReads()`, a
`doRestoredValue()` in each of the 14 classes, `ZScoreNode`'s forwarding, the two `eval()`s of their own, the eight
`partials()`, and `RateLimiterNode::doRestoreState()` without its cached value. D2's keys add `INodeState::contains()`
and `holdsEveryKey()` and the two node states' overrides, and `JsonFileStateStore`'s `revision`, written at the save and
checked at the restore, which tells each node's bag whether it holds every key (`dag_state_store.hpp`, `.inl`);
`StatefulNodeBase::keepRestored()`, `snapshotSampled()` and `snapshotValue()`, `detail::readsKey()`, the keys in the
five classes' `doSaveState()` and `doRestoreState()`, each read as a flag and a plain value, never into a
`std::optional` (GCC, Step 3), and what the track keeps of them (`dag_timeseries.hpp`, `.inl`). D7's count adds
`NodeBase::countEval()`, `countForcedChange()`, `heldEvals()` and `givenSinceEvals()` (`dag.hpp`), and the count,
`heldValue()` and `givenSince()` of the four compute nodes of no inputs (`dag.hpp`, `dag.inl`, `dag_memoize.hpp`,
`.inl`). `tests/CMakeLists.txt` adds 104, 107 and 111 to `test_comment_refs`' `OPEN_ISSUES`: 107 for the comment over
`Engine::restoreState()`, 104 for the rule that writes no value that is not finite, and 111 for the comment over
`AGraphRestoredGoesOnAsOneThatNeverStopped`, which holds a graph without a feedback edge. On the prototype: 14 headers,
963 lines added and 34 removed (D9's second design: 1,109 and 34); the five suites, 2,918 added and 67 removed, comments
included.

**Timing.** `bench_hot_path`'s nine rows, built against the merge, against the fix under each of D9's designs, and
against a second copy of the merge's headers, the control, each at 16 code alignments: a pad of 0 to 15 four-byte `nop`s
in a function the link places before `main`, which moves all the code after it. The rows are timed twice over: with the
binaries in rotation, one run of each in every round, and with each binary run once on its own. Each binary of the fix
and the control is paired with the merge's binary whose `Engine::cycle()` lands at the same offset in its 64-byte line
(`nm`), so that a pair differs by the change and not by where the hot loop falls. A cost counts only if it holds in all
16 pairs and lies beyond the spread of the control's pairs; if one does, the numbers go to Rob before Step 2. They go to
him for D9 in any case.

Hand-made changes, each on a copy of the prototype's headers over the merge's, with the five suites compiled against it
and run whole under a 60 s watchdog, each suite with a `TMPDIR` of its own (flywheel-dag#105), with a control that
changes nothing. Measured on the prototype as it stands, D2's keys with their revision and D7's count included, each
against every test of Step 1: the 64 changes of the earlier rounds, 39 to the lines D2's keys and D7's count add (the
second part of the table), and 26 to the lines the revision, `holdsEveryKey()`, `sampled` written always and `standIn`
add, the review's change to `sampled` first (the third). The last part is measured on the fix as it lands over `83e55e2`
(A), against every test of Step 1 as it lands there, each suite compiled with Apple clang 21 at -O2 with every warning
an error and run once, with a `TMPDIR` of its own, without the watchdog: the review's five changes, three that refuse
`standIn` beside the value after the node's state is assigned, Step 1's five changes whose lines the closing designs
change, made again on them, and one to the line the closing design of `eval()` adds. A row names the tests it fails in
the order of their names, up to three, and counts the rest. The second revision's five changes to the sources' calls of
`markGiven()` are gone with it: the sources are the merge's.

| Change | Fails |
|---|---|
| none (the control) | nothing |
| `StatefulNodeBase::eval()`: no restore check | 29 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 26 more |
| `publishRestored()` publishes an equal value too | `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas` |
| `settleRestored()`: a node dirty over a clean input stays dirty | 4 tests: `ANodeGivenTheStateOfANewNodeTakesAFirstSampleAgain`, `ASampleGivenToASourceBeforeARestoreIsTakenOnce`, `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive`, and 1 more |
| `settleRestored()`: keeps no source | 26 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 23 more |
| `settleRestored()` keeps the sources and does not watch them | 26 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 23 more |
| `RestoreTrack::sourceGiven()`: always given | 26 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 23 more |
| `RestoreTrack::sourceGiven()`: never given | 37 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AnIntegerNodeTakesBackWhatItSaves`, `ANodeTheSnapshotDoesNotHoldTakesTheSamplesOfAGraphNeverRestored`, and 34 more |
| `evalRestored()`: a node that holds over an input that has not run pulls nothing | 8 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue`, and 5 more |
| `RestoreTrack::holds()`: not while the node keeps its sources | `ARestoredNodeIsAConstantUntilItTakesASample` |
| `sampleWaiting()`: a node a restore left new counts as dirty over its value | `ANodeGivenTheStateOfANewNodeTakesAFirstSampleAgain` |
| `sampleWaiting()`: a node that keeps its sources counts by its dirty mark | `ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn` |
| `settleRestored()`: ignores a sample waiting | `ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn`, `ASampleAnotherNodeReadBeforeARestoreIsTakenOnce` |
| `ZScoreNode::eval()`: no restore check | 4 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ARestoredNodeIsAConstantUntilItTakesASample`, `EveryStatefulNodeTakesNoSampleAtAnEvaluationThatBringsItNone`, and 1 more |
| `OutlierGateNode::eval()`: no restore check | 4 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ARestoredNodeIsAConstantUntilItTakesASample`, `EveryStatefulNodeTakesNoSampleAtAnEvaluationThatBringsItNone`, and 1 more |
| `Engine::restoreState()`: no output marked due | `AGraphGivenAnEarlierSnapshotDeliversItsValueAtTheNextStep`, `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive`, `AStoreThatOnlyRestoresItsNodesGivesWhatTheStoresGive` |
| `InMemoryStateStore::restore()`: no `finishRestore()` | 7 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ANodeThatGivesItsRestoredValueTakesNoSampleFromARestore`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue`, and 4 more |
| `JsonFileStateStore::restore()`: no `finishRestore()` | 12 tests: `ANodeGivenTheStateOfANewNodeTakesAFirstSampleAgain`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, and 9 more |
| `JsonFileStateStore::restore()`: `finishRestore()` with every node it was given | `ARestoreLeavesANodeTheSnapshotDoesNotHoldAsItWas` |
| `finishRestore()`: each node publishes and settles in turn | `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive`, `NodesRestoredInAnyOrderTakeNoSample` |
| a state that gives no value leaves the node unmarked | `ANodeGivenTheStateOfANewNodeTakesAFirstSampleAgain`, `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot`, `RestoreMarksNodeDirty` |
| `Engine::restoreState()`: no refusal inside a cycle | `ARestoreInsideACycleIsRefused` |
| `AsyncInput::heldValue()` gives null | 6 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeTheSnapshotDoesNotHoldTakesTheSamplesOfAGraphNeverRestored`, `ARestoredNodeBehindANodeThatHasNotRunTakesTheNextSample`, and 3 more |
| `Input::heldValue()` gives null | 17 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, and 14 more |
| `ReplayInput::heldValue()` gives null | `ARestoredNodeBehindAReplayInputTakesNoSampleAtACycleThatBringsItNone` |
| `RollingSumNode::doRestoredValue()` gives none | 24 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphGivenAnEarlierSnapshotDeliversItsValueAtTheNextStep`, `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, and 21 more |
| `DeltaNode::doRestoredValue()`: always the zero difference | `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas` |
| `RateLimiterNode::doRestoreState()` sets its cached value | `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `EveryStatefulNodeGivenBackItsStateAloneIsAsItWas`, `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas` |
| `EWMANode::partials()`: no restore check | `ARestoredNodeIsAConstantUntilItTakesASample` |
| `StatefulNodeBase::reduceReads()`: no restore check | `ARestoredNodeIsAConstantUntilItTakesASample` |
| `ZScoreNode::publishRestored()`: its `RollingStats` not published | `AZScoreNodeGivesTheStatsItSharesTheirRestoredValue` |
| `ZScoreNode::settleRestored()`: its `RollingStats` not settled | `AZScoreNodeGivesTheStatsItSharesTheirRestoredValue` |
| `EWMANode::doRestoredValue()` gives a value when not `initialized` | `ANodeGivenTheStateOfANewNodeTakesAFirstSampleAgain`, `ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes` |
| `EWMATickRateNode::doRestoredValue()` gives a rate of 0 | `ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes` |
| `restoreState()` records no sample waiting | `ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn`, `ASampleAnotherNodeReadBeforeARestoreIsTakenOnce` |
| `restoreState()` makes no track, so a first restore records neither a sample waiting nor the engine's two marks | 5 tests: `ANodeRestoredThroughAnEngineIsFinishedOnce`, `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`, `ASampleAnotherNodeReadBeforeARestoreIsTakenOnce`, and 2 more |
| `evalRestored()` holds under `forceRecompute` too | `ARestoredNodeBehindASourceThatCannotSayTakesItsNextInputAsASample` |
| `evalRestored()`: a node that held goes on keeping its sources | 18 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, and 15 more |
| `evalRestored()`: a node that held does not let go of the sources it kept | `ARestoredNodeLetsGoOfWhatItKeptOfItsSources` |
| `settleRestored()` settles a node named twice again | nothing |
| `RestoreSources`: a source that cannot say is skipped | `ARestoredNodeBehindASourceThatCannotSayTakesItsNextInputAsASample`, `ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore`, `ASampleGivenToASourceBeforeARestoreIsTakenOnce` |
| `sampleWaiting()`: a node that has published nothing counts as dirty over its value | 27 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 24 more |
| `publishRestored()` keeps the sources an earlier restore kept | `ARestoredNodeLetsGoOfWhatItKeptOfItsSources` |
| `RollingStats::partials()`: no restore check | `ARestoredNodeIsAConstantUntilItTakesASample` |
| `DelayNode::reduceReads()`: no restore check | `ARestoredNodeIsAConstantUntilItTakesASample` |
| `ZScoreNode::reduceReads()`: no restore check | `ARestoredNodeIsAConstantUntilItTakesASample` |
| `AsyncQueue::givenSince()`: an empty batch counts as given | `ARestoredNodeBehindAQueueTakesNoSampleWithoutABatch` |
| `ReplayQueue::givenSince()`: an empty batch counts as given | `ARestoredNodeBehindAReplayQueueTakesNoSampleWithoutABatch` |
| `markClean()` leaves `unpulled_` as it was | `ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore`, `ASampleGivenToASourceBeforeARestoreIsTakenOnce` |
| `heldUnpulled()`: `!unpulled_` alone | 9 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 6 more |
| `Input::heldValue()` ignores `heldUnpulled()` | `ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore` |
| `AsyncQueue::heldValue()` gives null | `ARestoredNodeBehindAQueueTakesNoSampleWithoutABatch` |
| `ReplayQueue::heldValue()` gives null | `ARestoredNodeBehindAReplayQueueTakesNoSampleWithoutABatch` |
| `RestoreTrack::sourceGiven()` compares `heldValue()` in place of asking `givenSince()` | 4 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue`, `ARestoredNodeBehindAQueueTakesNoSampleWithoutABatch`, and 1 more |
| `restoreState()` records no sample waiting, and `markClean()` leaves `unpulled_` as it was | 8 tests: `ARestoredNodeLetsGoOfWhatItKeptOfItsSources`, `ARestoredNodeThatHasNotRunTakesAValueGivenBeforeTheRestore`, `ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn`, and 5 more |
| `restoreState()` makes a new track each time, so a put-back forgets what the restore readied | `ARestoredNodePutBackBeforeAStepTakesNoSample` |
| `Engine::restoreState()`: finishes no node the store left unfinished | 5 tests: `ANodeRestoredThroughAnEngineIsFinishedOnce`, `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`, `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive`, and 2 more |
| `Engine::restoreState()`: does not forget earlier marks before the store runs | `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` |
| `Engine::restoreState()`: finishes the nodes the store restored even when it finished them all | `ANodeRestoredThroughAnEngineIsFinishedOnce` |
| `publishRestored()` leaves the node marked unfinished | 7 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeRestoredThroughAnEngineIsFinishedOnce`, `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas`, and 4 more |
| `restoreState()` does not mark the node unfinished | 6 tests: `ANodeRestoredThroughAnEngineIsFinishedOnce`, `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish`, `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive`, and 3 more |
| `Engine::restoreState()`: finishes the nodes before it reads the store's answer | `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` |
| `RestoreSources`: a node over several inputs keeps the first input's sources | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue`, `ARestoredNodeBehindTwoSourcesTakesAValueGivenToEither` |
| `Engine::restoreState()`: finishes only the nodes the store left unfinished | `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive` |
| `restoreState()` does not mark the node restored | `AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive` |
| **The changes to D2's keys and D7's count** | |
| `keepRestored()`: a value kept as a stand-in | 8 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `AnIntegerNodeTakesBackWhatItSaves`, `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, and 5 more |
| `restoredValue()`: no sample is not kept | 4 tests: `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and 1 more |
| `restoredValue()`: the kept value not published | 7 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `AnIntegerNodeTakesBackWhatItSaves`, `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, and 4 more |
| `snapshotSampled()`: not between the halves | `EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven` |
| `snapshotSampled()`: a node a restore left new has sampled | `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, `EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven` |
| `snapshotValue()`: a stand-in saved | 5 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, and 2 more |
| `snapshotValue()`: the value from before, between the halves | `EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven` |
| `snapshotValue()`: a value that is not finite saved | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` |
| `snapshotValue()`: an integer no double holds saved | `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas`, `EveryStatefulNodeTakesNoSampleAtAnEvaluationThatBringsItNone` |
| `publishRestored()`: the kept value kept after the publish | `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes`, on `3154ba3` (A), and its counterpart under (B) on `ce2dc8f`; nothing on the prototype, which has no such test |
| `DeltaNode`: `standIn` saved in place of `delta` | 6 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, and 3 more |
| `DeltaNode`: `delta` not read | 9 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 6 more |
| `DelayNode`: `standIn` saved in place of `delayed` | 6 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, and 3 more |
| `DelayNode`: `delayed` not read | 9 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, and 6 more |
| `LatchedDebounceNode`: `standIn` saved in place of `edge` | 6 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, and 3 more |
| `LatchedDebounceNode`: `edge` not read | 7 tests: `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas`, and 4 more |
| `LatchedDebounceNode`: an edge restored as the latch's value whatever it was | 4 tests: `ANodeRestoredFromItsSnapshotHoldsTheValueItsStateDoesNotGive`, `EveryStatefulNodeGivenItsOwnSnapshotIsAsItWas`, `EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven`, and 1 more |
| `ThresholdNode`: no `sampled` saved | 11 tests: `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, and 8 more |
| `ThresholdNode`: `sampled` not read | 5 tests: `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and 2 more |
| `DebounceCountNode`: no `sampled` saved | 12 tests: `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, and 9 more |
| `DebounceCountNode`: `sampled` not read | 4 tests: `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and 1 more |
| `LatchedDebounceNode`: no `sampled` saved | 11 tests: `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, and 8 more |
| `LatchedDebounceNode`: `sampled` not read | 4 tests: `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and 1 more |
| the in-memory node state: a key made and not assigned is held | `ContainsSaysWhetherTheBagHoldsAValue` |
| the in-memory node state holds no key | `ContainsSaysWhetherTheBagHoldsAValue` |
| the JSON node state holds no key | 8 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 5 more |
| `countEval()`: an evaluation of a clean node counted | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample` |
| `givenSinceEvals()`: the first value a sample | `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `givenSinceEvals()`: a dirty node not given | `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `ComputeNode` of no inputs cannot say (the first of the three overrides in dag.hpp) | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `ComputeNode::eval()`: no count | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `InPlaceComputeNode::eval()`: no count | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `TweakableComputeNode::eval()`: no count | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `TweakableComputeNode::eval()`: a tweak not counted | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample` |
| `MemoizedComputeNode::eval()`: no count | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| a compute node of no inputs never given, as the review's `neverGiven()` (the first of the three overrides in dag.hpp) | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| a forced evaluation that publishes another value not counted (`ComputeNode::publish()`) | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample` |
| `countForcedChange()`: a dirty evaluation counted twice | `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| `TweakableComputeNode::eval()`: an invalidation not counted | `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` |
| **The changes to the closing design for D2's keys** | |
| the review's change: `sampled` read as the key's absence, `!s.contains("sampled")`, in the three classes | 10 tests: `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 7 more |
| `JsonFileStateStore::save()`: no `revision` | `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` |
| `JsonFileStateStore::restore()`: the revision not read, every file read as one before revision 1 | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ASnapshotFileSaysWhetherItsBagsHoldEveryKey`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey` |
| `JsonFileStateStore::restore()`: a revision of 0 accepted | `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` |
| `JsonFileStateStore::restore()`: a revision that is not an integer accepted | `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` |
| `JsonFileStateStore::restore()`: a file without a revision read as one at revision 1 (the refusal of D2) | 5 tests: `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther`, `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 2 more |
| the JSON node state's sub-bags do not hold every key | `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` |
| the in-memory node state does not hold every key | `RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState`, `TheInMemoryBagHoldsEveryKey` |
| `readsKey()`: a key read where it does not apply too | 12 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 9 more |
| `readsKey()`: a key read only where the bag holds it | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `RefusesASnapshotThatLacksAKeyItsNodeWritesBesideItsState` |
| `DeltaNode`: no `standIn` saved | 7 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 4 more |
| `DeltaNode`: `standIn` not read | 6 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 3 more |
| `DelayNode`: no `standIn` saved | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey` |
| `DelayNode`: `standIn` not read | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` |
| `LatchedDebounceNode`: no `standIn` saved | `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey` |
| `LatchedDebounceNode`: `standIn` not read | `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` |
| `DeltaNode`: neither `delta` nor `standIn` saved | 15 tests: `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `AnIntegerNodeTakesBackWhatItSaves`, and 12 more |
| `DelayNode`: neither `delayed` nor `standIn` saved | 16 tests: `AGateOnFilledOrIsWarmWaitsForARestoredNode`, `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, and 13 more |
| `LatchedDebounceNode`: neither `edge` nor `standIn` saved | 10 tests: `AGraphGivenBackItsOwnSnapshotGoesOnAsItWas`, `AGraphRestoredGoesOnAsOneThatNeverStopped`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 7 more |
| `ThresholdNode`: `sampled` saved as true | `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot` |
| `DeltaNode`: `delta` read where the node has no previous sample | 4 tests: `ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and 1 more |
| `DelayNode`: `delayed` read where the delay has not filled | 9 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ASnapshotOfNodesThatHaveTakenNoSampleRestoresNewNodes`, `DelayNodeRestoresWarmOnlyWithAFullBuffer`, and 6 more |
| `LatchedDebounceNode`: `edge` read where the node has not sampled | 4 tests: `ANodeSavedBeforeItsFirstSampleIsRestoredAsOneThatHasNot`, `EveryStatefulNodeRefusesASnapshotThatLacksAKey`, `EveryStatefulNodeRefusesAValueOfAnotherType`, and 1 more |
| `DeltaNode`: `delta` read where the snapshot says `standIn` | 6 tests: `AnIntegerNodeTakesBackWhatItSaves`, `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and 3 more |
| `DelayNode`: `delayed` read where the snapshot says `standIn` | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt`, `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` |
| `LatchedDebounceNode`: `edge` read where the snapshot says `standIn` | `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` |
| **On the fix as it lands over `83e55e2` (A): the review's items and the closing designs** | |
| none (the control) | nothing |
| `DeltaNode`: `standIn` beside `delta` taken, the refusal dropped | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` |
| `DelayNode`: `standIn` beside `delayed` taken, the refusal dropped | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` |
| `LatchedDebounceNode`: `standIn` beside `edge` taken, the refusal dropped | `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` |
| `JsonFileStateStore::restore()`: a revision read as an unsigned integer, every integer from 1 below 2^64 taken | `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` |
| `JsonFileStateStore::restore()`: a revision in a fraction's notation taken where it is a whole number, as flywheel-dag#99's D3 takes a count | `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` |
| `DeltaNode`: `standIn` beside `delta` refused after the state is assigned | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` |
| `DelayNode`: `standIn` beside `delayed` refused after the state is assigned | `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` |
| `LatchedDebounceNode`: `standIn` beside `edge` refused after the state is assigned | `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn` |
| `StatefulNodeBase::eval()`: no restore check, on the closing design | the 29 tests of the same change on the prototype |
| `ZScoreNode::eval()`: no restore check, on the closing design | the 4 tests of the same change on the prototype |
| `OutlierGateNode::eval()`: no restore check, on the closing design | the 4 tests of the same change on the prototype |
| `restoreState()` makes no track, so a first restore records neither a sample waiting nor the engine's two marks, on the deleter | the 5 tests of the same change on the prototype |
| `restoreState()` makes a new track each time, so a put-back forgets what the restore readied, on the deleter | `ARestoredNodePutBackBeforeAStepTakesNoSample` |
| `evalRestored()`: a node's first sample after a restore returns the value the node holds, not its evaluation | 76 tests: `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample`, `AGateOnFilledOrIsWarmWaitsForARestoredNode`, `AGraphGivenAnEarlierSnapshotDeliversItsValueAtTheNextStep`, and 73 more |
| `publishRestored()`: lets go of the sources and marks the node finished before `doRestoredValue()`, under (A) | `ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem` |
| `publishRestored()`: takes the sources out of the table and sets the phase `Restored` before `doRestoredValue()`, under (B) | `ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem` |
| `restoreState()` sets the phase `Restored` on a track it finds | `ARestoredNodePutBackBeforeAStepTakesNoSample`, `ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem` |
| **On `cbbd07a` (A) and `a319be2` (B): the review's part 2d** | |
| `takeRestoreMark()` clears the unfinished mark too, under (A) and under (B) | `ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept` |
| `takeRestoreMark()` gives `Unfinished` for an unfinished node whatever the restored mark, under (A) and under (B) | `ANodePutBackIsFinishedByNoRestore`, `ARestoreThatFailsLeavesNoNodeForALaterOneToFinish` |
| `publishRestored()` sets the phase after it tells the consumers, under (A) | `ANodeWhosePublishThrowsInAConsumerIsLeftPublished` |
| `publishRestored()` takes the node's two entries out of the table under two locks, under (B) | none |
| `dropKept()` keeps the value's entry, under (B) | none; superseded by its row on `2a41ea9` and `5bf18cc` below, with the test of what a publish lets go |
| `dropKept()` keeps the sources' entry, under (B) | `ARestoredNodeLetsGoOfWhatItKeptOfItsSources` |
| `evalRestored()` takes the sources out of the table before it asks them, under (B) | `ARestoredNodeWhoseSourceCannotSayKeepsWatchingIt` |
| `evalRestored()` lets go of the sources and settles before its pull, under (A) and under (B) | `ARestoredNodeWhoseInputThrowsKeepsWatchingItsSources` |
| **On `2a41ea9` (A) and `5bf18cc` (B): what a publish lets go** | |
| `publishRestored()` keeps the value the snapshot kept once it has published it, under (A) | `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` |
| `publishRestored()` keeps the sources an earlier restore kept, under (A) | `ARestoredNodeLetsGoOfWhatItKeptOfItsSources`, `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` |
| `dropKept()` keeps the value's entry, under (B) | `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` |
| `dropKept()` keeps the sources' entry, under (B) | `ARestoredNodeLetsGoOfWhatItKeptOfItsSources`, `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` |

Of the earlier rounds' changes, one fails nothing and is equivalent: `settleRestored()` settling again a node that
`finishRestore()` names twice finds the node as the first settle left it, and keeps the same sources again. A sample
waiting at the restore is kept twice, by the node's mark (`samplePending`) and, where its source was given it after its
last pull, by `heldUnpulled()` (D6): so `AValueSetBeforeARestoreIsTakenOnceAtTheNextStep` fails only when both go
(`restoreState()` records no sample waiting, and `markClean()` leaves `unpulled_` as it was), and the mark alone is held
by `ASampleAnotherNodeReadBeforeARestoreIsTakenOnce` and `ARestoreRepeatedBeforeAStepTakesNoSampleOfItsOwn`. A node a
restore readied stays ready through a put-back because `restoreState()` keeps the track it finds, which
`ARestoredNodePutBackBeforeAStepTakesNoSample` alone holds. Of the engine's net, only
`AStoreThatFinishesSomeOfItsNodesGivesWhatTheStoresGive` holds that the engine finishes every node the store restored,
and not only those it left unfinished, and that the first half marks the node restored.

Of the changes to D2's keys and D7's count, one failed nothing in that run: `publishRestored()` keeping the value the
snapshot kept once it has published it. After the publish only another `publishRestored()` reads that value, and it
follows a first half that replaces it or, for a node `finishRestore()` names twice or the engine finishes again,
publishes the same value again; the value is freed at the node's next sample in place of at the publish, which only the
instances alive show: `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` fails it on `3154ba3` (A), and its counterpart
under (B) on `ce2dc8f`, and no other test does (its row). What a save between the two halves writes is held by
`EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven` alone, and a forced evaluation of a compute node of no
inputs by `ACallerInvalidatingAComputeNodeOfNoInputsGivesARestoredNodeASample` alone; and that such a node's evaluation
that finds it dirty is counted once, and not again at its publish, by
`ARestoredNodeBehindAComputeNodeOfNoInputsTakesNoSampleFromItsFirstValue` alone, in its case where an output of the
compute node's own gives it its first value before the restored node reads it.

Of the changes to the closing design, none fails nothing. `LatchedDebounceNode` writes `standIn` only after a restore
that gave it a stand-in, until its next sample, and only `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`
restores such a snapshot at revision 1: it alone fails when the class reads `standIn` as false, or reads `edge` where
the snapshot says `standIn`. The revision's writing, its refusal of a value that is not an integer from 1 below 2^63,
written as one, and the sub-bags' holding every key are held by `ASnapshotFileSaysWhetherItsBagsHoldEveryKey` alone. The
refusal of `standIn` beside the value it stands in for is held through `expectStandInChecked()`, for `DeltaNode` and
`DelayNode` by `ANodeHoldingAValueThatIsNotFiniteSavesAStandInForIt` and for `LatchedDebounceNode` by
`ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`, and each of the review's five changes fails the test its row
names. The three that refuse `standIn` beside the value after the node's state is assigned fail where the test gives a
node that has taken samples the bag alone and finds that it saves what it saved, which nothing else holds: the check
through the store reads the refusal alone. They fail there on this change's headers alone over `84e23f1` too, before
flywheel-dag#100, where of the suite's tests that compile only flywheel-dag#100's own
`ARefusedRestoreLeavesEveryNodeAsItWas` fails without a change. Step 1's changes made again on the closing designs fail
what they failed on the prototype, and a restored node's first sample that returns the value the node holds, in place of
its evaluation, fails 76 tests.

The changes for a publish that throws were made over `7fe288c` (A) and `40db999` (B), the fix with flywheel-dag#100's
engine change over it and the publish's order, with the five suites run whole, each suite with a `TMPDIR` of its own:
each fails the tests its row names and no other. The two that make the publish's changes before `doRestoredValue()` fail
the new test as `3f003f1` and `2beb49d`, without the order, do: under (A) the node whose publish throws loses the sample
given before its first evaluation, (6, 20) where (20, 20) is due, and under (B) it takes the value its source held as a
sample, (17, 6) where (6, 6) is due. Resetting the phase at the first half makes both nodes take that value, (17, 17),
and the node put back too.

The changes for the review's part 2d were made over its fixes before the pull's order was fixed, with the five suites
run whole, each suite with a `TMPDIR` of its own; the change for the pull's order is the code without that fix, run with
`test_engine_state`, the other four suites passing on the same headers. Each fails the tests its row names and no other.
Two fail nothing there: two locks in place of one, since no test can make a lock throw; and, under (B), a publish that
keeps the value's entry, which leaves a value the node no longer reads in the table until a node at the same address
replaces it or the process ends. The test of what a publish lets go fails the second.

The changes for what a publish lets go were made over `2a41ea9` (A) and `5bf18cc` (B), the review's part 2d as
committed, with `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` in its suite, and the five suites run whole, each suite
with a `TMPDIR` of its own: each fails the tests its row names and no other. A publish lets go of what it kept under
both designs, the value the snapshot kept and the sources an earlier restore kept: the test counts the instances of its
node's type alive after each restore, which are the value the source holds and the value the node publishes, and reads
no table. A change that keeps the value fails both counts; one that keeps the sources, the second, after a restore that
follows one that left the node watching.

**Done when:** against the merge the 39 new tests, the four later ones that compile there, and flywheel-dag#99's
`EveryStatefulNodeRefusesASnapshotThatLacksAKey`, changed, fail and the rest pass; with the fix all pass, and no other
test changes its result; each hand-made change fails the tests its row names, and as many as it counts, and the control,
the equivalent change and two locks in place of one, which no test can make throw, none; the full build prints no
warning and `ctest` passes; `bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`; and all nine
rows are timed by the protocol above (Timing), since each flushes a source and `chain`, `gradient` and `tangent`
evaluate stateful nodes, with the numbers sent to Rob for D9.

Commit: `fix: a restored node takes no sample until one reaches it`.

### Step 2 — The comments

- `IStatefulNode::restoreState()` (`dag_state_store.hpp`) says what the first half changes and that `finishRestore()` is
  the second, that a node of one's own that keeps the defaults of the two virtuals calls `invalidate()` there, and that
  a node with a second half is unfinished until a `publishRestored()` publishes the value its state gives, or finds that
  it gives none, or the node takes a sample, saving meanwhile what the snapshot kept, and that a publish that throws
  leaves the node unfinished and a consumer whose invalidation throws leaves it published. `publishRestored()`,
  `settleRestored()` and `finishRestore()` say what each does and in what order, and that the second half evaluates
  nothing; `takeRestoreMark()` that only the engine calls it, and that it forgets the restore and not that the node is
  unfinished, which ends as `restoreState()` says, and `RestoreSources` what the nodes of one `finishRestore()` share;
  `IStateStore::restore()` says that a store calls `finishRestore()` with the nodes it restored, and no other, and that
  through an `Engine` it may leave any of them to the engine.
- `Engine::restoreState()` (`dag_engine.hpp`) says that a restored node holds the value its state gives and takes as a
  sample only what reaches it after the restore; that once the store returns true, if it left any node it restored
  unfinished, the engine finishes every node it restored, in one call; and that before the store runs each node forgets
  an earlier restore that threw or returned false, but not that it is unfinished, so that the engine finishes such a
  node only if the store restores it again (`IStatefulNode::takeRestoreMark()`). The first loop of
  `Engine::restoreState()` (`dag_engine.inl`) says that each node forgets a put-back or a refused restore, but not that
  it is unfinished, so that the marks taken after the store are this restore's. `Engine::restoreState()` also says that
  outside an `Engine` a store calls `finishRestore()` itself; that every output is due at the next cycle; that it throws
  inside a cycle; and that nothing refuses a call from another thread (flywheel-dag#107). `refuseInCycle()` and
  `cycleInFlight()` name the restore beside registration.
- `NodeBase::heldValue()`, `givenSince()` and `heldUnpulled()` (`dag.hpp`) say what a source gives, what a node behind
  one that gives nothing does, and that a source is dirty only when given a value; `markClean()` says that it clears
  `unpulled_`.
- `INodeState::contains()` and `holdsEveryKey()` (`dag_state_store.hpp`) say what they answer, and that their defaults
  keep a node state of one's own compiling, with D2's stand-ins; `holdsEveryKey()` says that its yes speaks for the
  engine's classes at the snapshot's revision, so that a node of one's own that writes a key it did not write when the
  snapshot was saved finds yes and the key absent; the two node states' overrides say what they find;
  `JsonFileStateStore`'s comment documents `revision` beside `version`, what a file without one gives, and that a
  revision is an integer from 1 below 2^63, written as one, and states that a `version` that reads as 1 through an `int`
  restores, citing flywheel-dag#115, whose number joins `test_comment_refs`'s `OPEN_ISSUES` (`tests/CMakeLists.txt`).
  Each of D2's five classes says at `doSaveState()` which key it writes, and when, and why it writes `standIn` in place
  of a value that is not finite (flywheel-dag#104) or an integer its double does not give back (flywheel-dag#103), and
  at `doRestoreState()` that it reads and checks every key before it calls `keepRestored()` and assigns its state, a key
  that applies through `detail::readsKey()`; `DeltaNode`, `DelayNode` and `LatchedDebounceNode` say that a snapshot with
  `standIn` beside the value is refused, naming both; `StatefulNodeBase::keepRestored()`, `snapshotSampled()` and
  `snapshotValue()` say what they keep and give, between the two halves of a restore included.
- The two sentences flywheel-dag#99's Step 4 writes that a restore throws for an absent key, at
  `IStatefulNode::restoreState()` (`dag_state_store.hpp`) and in the list at the top of `dag_timeseries.hpp`, each gain
  the exception that D2 makes: a bag whose `INodeState::holdsEveryKey()` answers no may lack the keys a class writes
  beside its state, and the node gives stand-ins for them (`StatefulNodeBase`'s block, which states the rule). The list
  adds `standIn` true beside the value it stands in for to what a node could not have saved.
- The count of the compute nodes of no inputs, `countEval()`, `countForcedChange()`, and their `heldValue()` and
  `givenSince()` (`dag.hpp`, `dag_memoize.hpp`), say that such a node is given a value only by its caller, that its
  first value is no sample, that a forced evaluation that finds it clean counts only when it publishes another value,
  and that it alone writes the count.
- The design block over `StatefulNodeBase` (`dag_timeseries.hpp`) names `doRestoredValue()` beside the three CRTP
  methods, and says what a restore leaves a node holding, when it next samples, and what a node whose `eval()` is its
  own calls, before anything else. `detail::RestoreTrack` (under (B), `detail::RestoreMarks`) says what each phase
  means, and that a phase an earlier restore left stays until a `publishRestored()` sets it or the node evaluates, and
  its `unfinished` that until a `publishRestored()` publishes the value the state gives, or finds that it gives none, or
  the node takes a sample, the node saves what the snapshot kept, which `takeRestoreMark()` leaves; `publishRestored()`
  says that what may throw comes before anything it changes, and that it sets the phase before it tells the consumers;
  `evalRestored()` that it asks the sources before it changes anything and lets go of them once its pull has returned,
  and under (B) `dropKept()` that it takes both of a node's entries under one lock. `EWMANodeState::blended`,
  `DeltaNodeState::differenced` and `RateLimiterNodeState::passed` say why they stay unpersisted (D3). `ZScoreNode`'s
  two overrides say why it forwards.
- `docs/engine_rules.md`'s list of the calls that throw inside a cycle gains `restoreState()` (D8): "`addOutput()`,
  `addFeedback()`, `install()`, `restoreState()`, `step()` and `run()` throw inside a cycle". That is 18 bytes, and
  leaves 95 of its 6,000 (`test_claude_md_budget`; 5,887 bytes on `main`, which flywheel-dag#88, flywheel-dag#98 and
  flywheel-dag#99 leave as it is). `README.md` and `CLAUDE.md` do not change. The other contracts are at
  `IStateStore::restore()`, at `INodeState::contains()` and `holdsEveryKey()`, at `JsonFileStateStore`'s comment, at
  `NodeBase::heldValue()` and in `StatefulNodeBase`'s block.

**Done when:** each comment states what is true after Step 1, `docs/engine_rules.md` names `restoreState()` among the
calls that throw inside a cycle, and `test_comment_refs` and `test_claude_md_budget` pass.

Commit: `docs: say what a restore leaves a node holding, and when it next samples`.

### Step 3 — Close

Before the push, the GCC 13.3 build and `ctest` of `relwithdebinfo-linux-arm64` in `ubuntu-dev`, with the CI flags, of
the whole fix, D2's keys with their revision and D7's count included. GCC's instruction counts of every function this
plan quotes are beside Apple clang's (What it costs), and where GCC breaks a bar the plan claims, the plan says so
there, with the closing design, which is measured before approval (Progress); they are taken again of the fix as it
lands, and where one moves, the plan says so there. A GCC failure at this step, a warning or a test, gets a commit of
its own, and the Mac checkpoint, the full build and `ctest` of `relwithdebinfo-macos-arm64` with clang-tidy and the CI
flags, and the hand-made changes of Step 1 that touch the lines it changes run again before the push.

GCC 13.3 refuses under `-Werror` a key read into a `const std::optional<double>` whose value is read only where it holds
one: `-Wmaybe-uninitialized` at `detail::fromSnapshot<T>()` for T of `int`, `long`, `unsigned int` and `unsigned long`,
inlined from `DeltaNode<T>::doRestoreState()` and `DelayNode<T>::doRestoreState()`, 10 times under (A) and 9 under (B),
with flywheel-dag#100's prototype over this one (`01a24e6` over (A)'s `9588a22`, `203cd70` over (B)'s `826914b`). Apple
clang accepts that code, and it is correct: GCC misreads the optional. So each of D2's keys is read as a flag and a
plain value, which leaves nothing uninitialized, and the comment in `DeltaNode<T>::doRestoreState()` says why; with
that, GCC built both stacks (`9758d16` and `6a86571`) with no warning and passed 94 of 94 `ctest` tests. An
`-Wmaybe-uninitialized` at a key read into a `std::optional` is this trap again, fixed the same way, never silenced.

The plan gets its Outcome and its Status, and is pushed with Steps 0 to 2: once, `git fetch` first, never forced. CI is
not waited for, and a run is looked at only once it has finished. A closing comment on flywheel-dag#101 says what was
seen, and the issue is closed by hand; a comment on flywheel-dag#100 says what its rollback gets (above).

**Done when:** the push is on `origin/main`, the issue is closed, and the Progress table says so.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** Its notes would say that a restored node takes no sample until one reaches it and holds the value its
  state gives from the restore on, which a callback delivers at the next cycle; that outside an `Engine` a store of
  one's own calls `finishRestore()` with all the nodes it restored, in one call, and that through one, if the store
  leaves any node it restored unfinished, the engine finishes every node it restored (D1); that a node of one's own that
  derives `StatefulNodeBase` gives `doRestoredValue()` to take no sample from a restore (D4); that a source of one's own
  gives `heldValue()` to let a node behind it hold, and is dirty only when given a value (D7); that a snapshot keeps
  what five classes hold beside their state under keys of their own, `sampled` always and `standIn` where a node has no
  value to keep, and that `JsonFileStateStore` writes `revision` 1 into its envelope beside `version`, which stays 1, a
  build before this change ignoring the revision and the keys; that a file at revision 1 that lacks a key that applies
  is refused, naming it, and one without a revision, saved before this change, restores with stand-ins; that a node
  state of one's own gives `INodeState::contains()` for a node to read the keys, and `holdsEveryKey()` true where its
  bags hold every key, for a node to refuse one that is absent (D2); and that `Engine::restoreState()` throws inside a
  cycle (D8).
- **flywheel-dag#100:** a store's restore that throws part-way. Its rollback gets what is above.
- **flywheel-dag#115:** `JsonFileStateStore` reads `version` through an `int`, so that a file whose `version` reads as 1
  through one restores as version 1. `JsonFileStateStore`'s comment states it, citing the issue; folding its fix in
  here is Rob's call (D2).
- **flywheel-dag#107:** `saveState()` inside a cycle, and either call on another thread while a cycle runs. D8 takes
  only the refusal of `restoreState()` inside a cycle.
- **flywheel-dag#102:** `DelayNode`'s window status reads full at the push that still gives its initial value. D2's rule
  for `DelayNode` reads `warm` as the node keeps it today.
- **flywheel-dag#103:** a snapshot keeps an integral node's values as doubles. A node of an integral type holding a
  value above 2^53, given back its own snapshot, publishes the rounded value. D2 writes `standIn` in place of an
  integral value that its double does not give back, so a node that holds one restores with the stand-in until this is
  fixed.
- **flywheel-dag#104:** `JsonFileStateStore` writes NaN and infinity as `null`. D2 writes `standIn` in place of a value
  that is not finite, so a node that holds one restores with the stand-in until this is fixed.
- **flywheel-dag#111:** a feedback edge (`Engine::addFeedback()`) delivers a restored node's value again at the first
  cycle after the restore, so a stateful node behind the fed-back input takes it twice. Not caused by this plan, and not
  changed by it: the joint review measured 6 of 9 steps that differ from a twin on `main`, on flywheel-dag#99's headers
  and under both of D9's designs.

## Self-review — risks and assumptions

- **What flywheel-dag#98's and flywheel-dag#99's revisions would move.** The JSON tests run over flywheel-dag#99's
  `everyStatefulNode()` rows in `tests/stateful_node_rows.hpp` and its `StatefulSubject`; a row added, or a change to
  how a row builds a node, gives it a sample or compares two values, moves the helpers that read them, and
  flywheel-dag#99's `test_stateful_restore_list` is what makes "every class" true. Each store's `restored.push_back(sn)`
  follows its `restoreState()` call, which in the JSON store follows the line where flywheel-dag#99 builds the node's
  bag with its place (`detail::JsonNodeState(nodeObj, "node '" + n->name() + "'")`), and a change to how
  flywheel-dag#99's stores walk the nodes moves it. Each `doRestoredValue()` sits beside the `doRestoreState()`
  flywheel-dag#99 rewrites to read every key first; the line this plan takes out of `RateLimiterNode::doRestoreState()`
  moves with that rewrite. `DelayNode::doRestoredValue()` reads `warm`, which flywheel-dag#98 saves as the samples since
  the node filled, and `RollingMinMaxNode`'s reads the fronts of the deques that flywheel-dag#88's restore trims to the
  window: a change to either moves the value these give.
- **What flywheel-dag#100's rebase onto this prototype moves.** Its `restoreEach()` puts a node back by `restoreState()`
  alone and calls `finishRestore()` once none has thrown, or, through an `Engine`, may leave that to the engine; a
  change to where the stores keep the nodes they restored moves the lines this plan adds to them. Its bags, which keep
  each node's state for the put-back, are the in-memory node state, which gives `INodeState::contains()` and
  `holdsEveryKey()` (D2). A bag that keeps the defaults reads D2's keys as absent, as from a snapshot saved before this
  change: a node put back from it keeps its value, but a save before its next sample writes `standIn` in place of D2's
  value, and one restored from it into a node that has published nothing holds a stand-in.
- **A restore outside the engine, inside a cycle or on another thread.** D8 refuses `Engine::restoreState()` inside a
  cycle; a store's `restore()` called directly, from a callback or another thread, is not refused, and reads the cycle's
  marks (flywheel-dag#107).
- **What a program sees.** A restored node's value appears at the restore, and its consumers are invalidated there; a
  callback delivers it at the next cycle. A node given back its own snapshot fires no callback; one that holds NaN goes
  through its policy, which may call NaN unequal to itself, as `eval()` does with a NaN sample.
- **A node that keeps its sources keeps them alive** until its next evaluation: the source and the value it held. A
  value so kept is never one a source writes again, which is what lets `givenSince()` compare objects: `Input`,
  `ReplayInput` and the two queues make a new value for each they are given, and `AsyncInput`'s `ValueSlot` rewrites
  only a buffer it alone holds. Measured, the steps after a restore allocate no more than a twin's (What it costs); by
  `ValueSlot`'s rule, a kept buffer costs its slot one allocation only if the source is given two values before the node
  next evaluates, once for each source kept.
- **The stand-ins (D2)** are what consumers see after a restart from a snapshot saved before this change: in three
  classes until their next sample, and the three that cannot tell from their state whether they have sampled restored as
  nodes that have. They see them too from a snapshot whose node held a value that is not finite (flywheel-dag#104) or an
  integer that no double holds (flywheel-dag#103), and through a store whose node state keeps `contains()`'s default. A
  store whose node state keeps `holdsEveryKey()`'s default restores with the stand-ins a snapshot of its own that lost a
  key, where `JsonFileStateStore` and `InMemoryStateStore` refuse it: the engine cannot tell such a store's snapshots
  saved before this change from those saved after (D2). `ANodeRestoredFromASnapshotWithoutItsValueHoldsAStandIn`,
  `ANodeRestoredFromASnapshotThatDoesNotSayWhetherItHasSampledIsRestoredAsOneThatHas` and
  `AStoreWhoseNodeStateCannotSayWhetherItHoldsAKeyGivesTheStandIns` pin them;
  `AGraphRestoredGoesOnAsOneThatNeverStopped` fails if a snapshot saved after this change gives one, and
  `EveryStatefulNodeRefusesASnapshotThatLacksAKey` if one at revision 1 that lacks a key restores.
- **The revision** says only that a file's bags hold every key that applies in this change. A later change that adds a
  key a node writes beside its state must raise the revision and have the bags of a file at revision 1 answer for the
  keys of revision 1 alone; one that does not refuses every file this change saved, as D2's alternative refuses those
  saved before it. This change reads a later revision as revision 1, so a later file that lacks a key of revision 1 is
  refused by name, not taken for one saved before it.
- **A save between the two halves of a restore** describes the restored state, D2's keys as the snapshot gave them, and
  not the value the node held before (`EveryStatefulNodeSavedBeforeItsNextSampleSavesWhatItWasGiven`); so does a save of
  a node that a second half that throws did not publish, until a `publishRestored()` publishes the value the state
  gives, or finds that it gives none, or the node takes a sample, through any later restore that does not finish the
  node (`ANodeARestoreLeavesUnfinishedSavesWhatItsSnapshotKept`). A class of one's own that writes keys of its own
  beside its state keeps them as D2's five do, or a save in that window writes what it held before the restore. It reads
  them as they do, too, each as a flag and a plain value: read into a `std::optional`, GCC 13.3 may refuse it under
  `-Werror` (Step 3); and it refuses a key that applies and is absent where the bag holds every key
  (`detail::readsKey()`), or a snapshot of its own that lost the key restores with whatever stand-in it gives.
- **D7's count is compared modulo 2^32.** A restored node behind a compute node of no inputs reads an invalidation as
  none only if the node was evaluated on its dirty path, or forced to another value while clean, a multiple of 2^32
  times between the restore and the restored node's next evaluation, which only a node of no inputs invalidated at
  every cycle, in a branch the restored node's evaluation has not reached for 2^32 cycles, could do. A count of 64 bits
  closes even that, and does not fit the padding.
- **`forceRecompute`** makes a restored node take its input as a sample, as it does any time-series node. A forced
  evaluation of a compute node of no inputs that finds it clean is a sample for a restored node behind it only when it
  publishes another value (D7).
- **A store of one's own** that does not call `finishRestore()`, or calls it for some of its nodes, is finished by
  `Engine::restoreState()`; outside an `Engine` it leaves a clean node it restores delivering the value it held before
  the restore, over the restored state, until its next sample (D1, measured there). The engine finishes a second time
  the nodes such a store finished: a second publish keeps the value, and a second settle readies the node as one finish
  of every node does.
- **The marks a put-back leaves.** The node is unfinished until its next sample or a publish, and saves meanwhile what
  it was put back with. That it was restored lives until its next sample or the next restore through the engine, which
  forgets it before its store runs; only the engine reads it. The engine cannot tell a put-back's mark from that of a
  restore outside it whose store did not call `finishRestore()`, and forgets both, since a put-back is never to be
  finished: so outside an `Engine` a store calls `finishRestore()` itself (D1).
- **A publish's order.** `publishRestored()` leaves its node as it was when it throws only while what may throw,
  `doRestoredValue()`, the value's allocation and the equality policy, comes before anything it changes, under both of
  D9's designs; it sets the node's phase before it tells the consumers, so that one whose invalidation throws leaves the
  node published; and under (B) it takes the node's entries out of the table under one lock, which no test can make
  throw. An edit that moves a change above what may throw breaks that for the throws the test does not make: it throws
  from `doRestoredValue()` alone. A restored node's first evaluation asks its sources before it changes anything, and
  lets go of them only once its pull has returned, so that a source whose `givenSince()` throws, or an input whose
  evaluation throws, leaves the node keeping them (`ARestoredNodeWhoseSourceCannotSayKeepsWatchingIt`,
  `ARestoredNodeWhoseInputThrowsKeepsWatchingItsSources`). A publish lets go of what it kept under both designs, and
  `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` holds it by the instances of its node's type alive, reading no table:
  a change that kept the value past the publish, until the node's next sample under (A) or, under (B), until a node at
  the same address replaced the table's entry or the process ended, fails it (Step 1's hand-made changes). What the
  order keeps is stated with its cost (What the rollback of flywheel-dag#100 gets): after a second half that throws, a
  node an earlier restore left watching holds that restore's value over the state of the one that threw, and an output
  delivers that value, until one of its sources is given a value.
- **The walk at the restore** is shared by the nodes of one `finishRestore()` and visits each node upstream of them
  once, keeping what it found in a hash map: 2.74 ms and 60,021 allocations for 10,000 nodes behind chains of their
  own, and 0.086 ms and 218 behind one chain of 100, where each node walking with a `RestoreSources` of its own takes
  2.99 ms and 55.1 ms (What it costs). A store that calls `finishRestore()` once for each node walks again each time,
  as those do.
- **Determinism, without a feedback edge.** In a graph with no `Engine::addFeedback()`, a replay that restores and steps
  saves at every step what a run that never stopped saves, and holds its values to the bit from the first step after the
  restore, D2's three included where the snapshot has their keys (`AGraphRestoredGoesOnAsOneThatNeverStopped`, whose
  window has not filled); a `RollingStats` saved after its window filled goes on within rounding (above). With a
  feedback edge it does not: the edge delivers a restored node's value again at the first cycle after the restore, and a
  stateful node behind the fed-back input takes it a second time. The joint review measured it in a graph of an
  `EWMANode` of 0.5 fed back into an `Input` that a `RollingSumNode` of 4 reads, posts of 1, 2, 3, none, 4, 5, none,
  none and 6, saved after the third: 6 of the 9 steps differ from a twin, on `main`, on flywheel-dag#99's headers and
  under both of D9's designs. This plan neither causes nor changes it (flywheel-dag#111, Not in this plan). The tests
  compare nodes that run the same code on the same samples, so their comparisons to the bit hold under any compiler. The
  rounding bound holds under GCC 13.3 on aarch64, which fuses multiply-adds (94 `ctest` tests on `9758d16` and on
  `6a86571`); its margin, an eighth or more on the rows' samples, is measured with Apple clang.
- **GCC's counts are the probe's unit's.** GCC 13.3's inliner budgets the whole translation unit, so code anywhere in a
  unit moves what it inlines elsewhere: in the probe's, (A) calls out of line what the merge inlines, and (B) inlines
  what the merge calls (What it costs). A program's unit may inline otherwise, under the merge too, and no header holds
  GCC's choices for it. So the plan holds the fix to its own code on a node's path, under both compilers, and says where
  an inlining moved a GCC count. A closing design that changes the fix's own code on that path, `eval()` returning
  `evalRestored()`, holds in every unit; one that frees the inliner's budget, the deleter whose call is out of line,
  holds its count in the probe's unit only, and the plan says so where it takes one. GCC gives the unit's budget for
  growth as its reason for each call of the push, and holds the push in line with the budget raised; the cold candidate,
  which was to free that budget, moves none of the calls and is not taken.
- **Assumptions:** `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is up;
  flywheel-dag#88, flywheel-dag#98 and flywheel-dag#99 land first, as planned, and flywheel-dag#100 after.

## Progress

| Step | Status | Notes |
|---|---|---|
| Before approval: GCC 13.3 build | Done | `9758d16` (A) and `6a86571` (B), this plan's prototype with flywheel-dag#100's over it and D2's keys read as a flag and a plain value, in `ubuntu-dev` on aarch64: no warning and no CMake warning, 94 of 94 `ctest` tests, `--invariants` match. On the Mac the whole tree of each, with clang-tidy and the CI flags, 146 of 146 with no warning |
| Before approval: GCC 13.3 build of D2's closing design | Done | `d647371` (A) and `bdf8b9c` (B), the closing design over `0214f9f` and `b3d16e0`, in `ubuntu-dev` on aarch64: no warning and no CMake warning, 94 of 94 `ctest` tests, `--invariants` match. On the Mac the whole tree of each, with clang-tidy and the CI flags, 146 of 146 with no warning, and `--invariants` match |
| Before approval: GCC 13.3 instruction counts | Done | of every function the plan quotes, against the merge's headers and the prototype's 14 over them under each design, beside Apple clang's in What it costs, D6, D7 and D9, with the path a node takes; the bars GCC breaks are said there |
| Before approval: the closing designs for what GCC adds | Done | GCC 13.3's counts of each over `d647371` (A) and `bdf8b9c` (B): `eval()` returning `evalRestored()` gives `eval()` the merge's clean return under both designs, and under (A) the track let go through a deleter whose call is out of line holds `publish()`'s increment in line, as on the merge; the restored check of `partials()` and `reduceReads()` `[[unlikely]]` changes none of GCC's instructions and lengthens Apple clang's path, and is not taken; nothing measured holds (A)'s push in `partials()` in line. The fix takes the first two over `83e55e2` (A) and `9a02ecf` (B), with the review's items: Apple clang 21's counts, the whole tree of each with clang-tidy and the CI flags (146 of 146, no warning, `--invariants` match), and Step 1's changes made again on the lines they change (Step 1). In `ubuntu-dev`, GCC 13.3's counts of the fix as it lands over `84e23f1` are the closing designs', function by function; GCC gives the unit's budget for growth as its reason for each call of the push, and holds the push in line with the budget raised; the functions only a restore runs marked cold leave the calls and make `publish()` call its increment again, and are not taken. The push goes to Rob with D9. GCC's build and `ctest`: of `7fe288c` and `40db999` (row: a publish that throws, and the review's notes) |
| Before approval: the review's three items | Done | over `83e55e2` (A) and `9a02ecf` (B), with the closing designs: the revision's comment and test, an integer from 1 below 2^63, written as one, with `1.0`, 2^63 and 2^64 refused; `standIn` beside the value refused in `DeltaNode`, `DelayNode` and `LatchedDebounceNode`, with `expectStandInChecked()`'s case; the contract at `IStatefulNode::restoreState()`, the list at the top of `dag_timeseries.hpp` and `holdsEveryKey()`'s answer. The review's five hand-made changes each fail the test their row names (Step 1); the whole tree as above. GCC 13.3's build and `ctest`: of `7fe288c` and `40db999` (row: a publish that throws, and the review's notes) |
| Before approval: the review of the two items' diffs | Done | over `83e55e2` (A) and `9a02ecf` (B): the revision's comment true from 2^64, which nlohmann/json reads as a double, and 2^64 in the test; a node that has taken samples given the bag with `standIn` beside the value alone, which must save what it saved, held at this change's landing before flywheel-dag#100 and failing the three changes that refuse after the state is assigned (Step 1); `JsonFileStateStore`'s comment citing flywheel-dag#115, 115 in `OPEN_ISSUES`, and D2's choice for Rob; flywheel-dag#100's text for a store that throws and a `finishRestore()` that throws part-way, true of both designs once a publish that throws changes nothing (next row) |
| Before approval: a publish that throws, and the review's notes | Done | `7fe288c` (A) and `40db999` (B), over flywheel-dag#100's engine change (`3f003f1` and `2beb49d`), with the test file's list and the new test's comment in `9bc7ed4` and `3c40f7d`, and flywheel-dag#100's comment of `Engine::restoreState()` over them in `cbbd07a` and `a319be2`, which change comments alone and pass the whole tree on the Mac, 146 of 146, `--invariants` matching: `publishRestored()` calls what may throw before it changes anything, so that a node an earlier restore left watching keeps watching when a later restore's second half throws, under both designs, the other design's cost stated (What the rollback of flywheel-dag#100 gets). `ARestoreWhoseSecondHalfThrowsLeavesTheNodesItDidNotPublishAsItFoundThem` fails on `3f003f1` and `2beb49d`, without the change, and on the merge, fails under each of its three hand-made changes, and passes with the change (Step 1); the five suites, 164 of 164 under each design. Apple clang's counts: the same code with the change in every function counted. The whole tree of `7fe288c` and `40db999`, with clang-tidy and the CI flags, 146 of 146, no warning, `--invariants` match; GCC 13.3 in `ubuntu-dev`, no warning and no CMake warning, 94 of 94 `ctest` tests, `--invariants` match. GCC's counts with the change: (A)'s as before, and (B)'s but for each compute node's `publish()`, 18 instructions more and 10 fewer on the path of a publish of another value, by an inlining of the unit's; a copy in place of the move holds the count, costs the path those 10, and is not taken (What it costs, D9). Also: the stack a restored node's first sample takes, and an `eval()` of one's own that checks before anything else (The fix, "The evaluation"; What it costs); (B)'s two instructions in `partials()` and the `aad::Partials` design, flywheel-dag#116, in D9 |
| Before approval: the review's part 2d | Done | over `cbbd07a` (A) and `a319be2` (B): a node a restore leaves unfinished saves what its snapshot kept, `takeRestoreMark()` forgetting only the restore; under (A) a publish sets the phase before it tells the consumers; under (B) a publish takes the node's table entries under one lock (`dropKept()`), and a first evaluation asks the table before it takes the sources out; under both a first evaluation lets go of its sources once its pull has returned. Four tests, each failing without its fix; the hand-made changes; on the Mac with Apple clang 21 the five suites pass, 168 of 168 under each design, with no warning, and no counted function changes, with Apple clang or with GCC 13.3 (GCC's counts of the commits, `2a41ea9` and `5bf18cc`, against `cbbd07a` and `a319be2`). (B)'s first evaluation after a restore costs 6 to 9 ns a node more for the second lock, and about 7 ns more in chains of their own for the pull's order, nothing behind one shared chain; (A)'s is the same |
| Before approval: what a publish lets go | Done | over `2a41ea9` (A) and `5bf18cc` (B): `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` counts the instances of a node's type alive after two restores and reads no table; the hand-made changes that keep the value the snapshot kept, in the track under (A) and in the table under (B), fail it alone, and those that keep the sources an earlier restore kept fail it and `ARestoredNodeLetsGoOfWhatItKeptOfItsSources`; on the Mac with Apple clang 21 the five suites pass, 169 of 169 under each design, with no warning, and clang-tidy 23 finds nothing in the test's file; the engine's code is unchanged |
| Before approval: when a node is finished, in the comments | Done | over `a788522` (A) and `ba4fa56` (B), whose two comments on the engine's first take, reworded with flywheel-dag#100's, are this plan's (Step 2): `IStatefulNode::restoreState()` and `takeRestoreMark()`, the phase `Restored` and `unfinished` in `detail::RestoreTrack` (A) and `detail::RestoreMarks` (B), and the comments in `StatefulNodeBase::restoreState()` and `takeRestoreMark()` say that a node is unfinished until a `publishRestored()` publishes the value the state gives, or finds that it gives none, and not until one returns: a consumer whose invalidation throws leaves the node published. Comments only, the plan's eight sentences with them; on the Mac with Apple clang 21 the five suites pass, 169 of 169 under each design, with no warning |
| Before approval: the reviewer's part 2e, and the final tops | Done | no code defect in reviews 6 and 7. The tops `2306dba` (A) and `9284d57` (B), over `3154ba3` and `ce2dc8f`, from which they differ in one comment of the test of what a publish lets go; the final runs on `3154ba3` and `ce2dc8f`, on the Mac with clang-tidy and the CI flags, under ASan and UBSan, and with GCC 13.3 in `ubuntu-dev` (The fix: the final tops). On them the change that keeps the value the snapshot kept after the publish fails `ARestoredNodeLetsGoOfWhatItKeptWhenItPublishes` alone, under (A) and as its counterpart under (B), which its row now says; the row the test of what a publish lets go supersedes says so; the `aad::Partials` design is named as flywheel-dag#116 in its row; the `extract()` sentence puts the entry back if `givenSince()` or the pull throws; (A)'s time behind one chain of 100 is 0.137 ms and 0.135 ms; and the plan names the commits its rounds called tips |
| 0 — Approval | Done | Design A and legacy stand-ins approved. |
| 1 — The fix | Done | `64e6dab`, on the landed flywheel-dag#99 implementation. See Outcome for validation limits. |
| 2 — The comments | Done | Public contracts and the between-cycles rule updated with the implementation. |
| 3 — Close | Done | Local macOS validation below; Linux assigned to CI. Store-wide rollback remains flywheel-dag#100. |

## Outcome

The reported eight-slot sum now delivers 6 once and stays at three samples through two empty steps.
The next post of 10 delivers 16 over four samples, as in the uninterrupted graph. The graph-twin tests
cover all 14 built-in stateful classes, fresh and live restores, delivery order, and a snapshot taken before
any sample. The store tests also cover the integral variants, applicable keys, legacy stand-ins and partial
custom-store finishes. An in-cycle engine restore is refused before touching the store.

All 146 macOS arm64 CTest checks passed, including clang-tidy, with the strict CI configure flags.
The six restore-related suites passed under ASan/UBSan. The sanitizer run caught a skipped sample in a new
test that made an integral rate limiter take the absolute value of the least signed integer; the test now
feeds consecutive samples to both graphs.

The benchmark invariants matched unchanged: zero allocations per cycle in all nine rows. In six alternating
runs per binary, median ns/cycle before/after were 255.7/250.3 (chain), 222.5/220.9 (idle-queues),
116.6/118.0 (ingest), 349.1/354.9 (solve), 263.5/254.6 (ops-compute), 280.1/275.3 (ops-moving),
190.5/191.9 (ops-held), 419.3/416.1 (gradient) and 452.7/437.9 (tangent). Eleven arm64 layout checks matched
the proposed sizes, including the 40-byte restore track and the single added pointer on stateful nodes.

Seven isolated mutations were caught: dropping a pending source delivery, a forced clean publish, a dirty
same-value evaluation, the second source of a branch, or a forced sample; and treating an idle queue flush
as a delivery in either live or replay mode. The unmodified control passed. These checks do not repeat the
prototype's entire mutation matrix, instruction counts, alternative design, or alignment sweep. No Linux
build was run locally.
