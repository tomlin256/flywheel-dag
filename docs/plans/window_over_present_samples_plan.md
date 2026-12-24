# A RollingStats Over the Samples That Are Present

**Status: Done.** Released in v1.7.0 on 2026-12-24. Outcome at the end.

Closes [flywheel-dag#137](https://github.com/tomlin256/flywheel-dag/issues/137).

## Problem

A series that has no value yet is a `std::optional` in this engine (`makeTimeDelayNode` gives
`std::optional<T>`), and nothing in `dag::ts` can take one. `StatefulNodeBase::eval()` pulls its
upstream, reads an `In` and calls `doCompute()`: one sample per evaluation, always. A graph that
wants the mean of such a series has to turn the empty value into a number, and the window averages
that number in.

`DelayNode` produces the same thing: for its first N ticks it gives `initialValue`. A
`RollingStats` of `window` W over anything computed from it holds N stand-ins, its mean is diluted
by them until tick N + W, and its status reads full at tick max(N + 1, W) with stand-ins inside.

The issue lists why nothing outside the window can hold a sample back (an `Eager` window recomputes
behind any gate; a `Lazy` one may recompute on a false alarm; pulling through a `ConditionNode`
holds only while nothing else pulls the window; NaN poisons the window and does not survive a JSON
snapshot). The decision has to be made where the sample is read.

## Design

### The public change

```cpp
namespace dag::ts {

/// Which evaluations give a node a sample.
enum class Samples : std::uint8_t {
    Every,     ///< The upstream gives an In. Each evaluation takes it.
    Present,   ///< The upstream gives a std::optional<In>. An evaluation that finds
               ///< it empty takes nothing.
};

class RollingStats ... {
    static std::shared_ptr<RollingStats> make(
        std::string name, NodePtr upstream, std::size_t window,
        EqualityPolicyPtr eq = nullptr, Samples samples = Samples::Every);

    Samples samples() const noexcept;
};

}
```

A new enum, a defaulted fifth argument and one accessor: a minor release, source-compatible.

### What an evaluation that finds no sample does

- Nothing of the state moves: the buffer, the front and the back, `mean`, `M2`, `prevMean`,
  `prevStddev` and `count` are as they were. `count()`, `filled()` and `newestSample()` say so.
- The value is held and nothing is published. A `Lazy` consumer skips; an `Eager` one recomputes
  and reads the same value, as `Eager` means; an output callback does not fire. The status companion
  is `Eager` and reads the same `filled()`.
- The node ends its evaluation with `endEval()`, as every skip path does. It does not call
  `evaluationFinished()`, which records a completed sample.

**Before its first sample** a `Present` window has to have a value, because a consumer pulls one.
It is 0.0, what `mean()` already returns for a count of 0, published once by the first evaluation.
`count()` and the status (`filled` 0) are what tell it from a mean of 0. The comment at the
declaration says so.

### Where the decision is made

`StatefulNodeBase::eval()` gets one optional CRTP hook, found with `if constexpr (requires ...)`:

```cpp
/// The sample this evaluation takes out of the pulled value, or null for none.
const In* doSample(const ValuePtr& pulled);
```

A class without it compiles to the `eval()` it has today, so the other fourteen nodes are
untouched, to the instruction. `RollingStats` implements it: for `Samples::Every` it returns the
address of the `double`; for `Samples::Present` it reads a `std::optional<double>` and returns the
address of what it holds, or null. One predictable branch on a member, on `RollingStats` alone.

`ZScoreNode` and `OutlierGateNode` build their own `RollingStats` and keep `Samples::Every`.

### Tape, Reduction, temporal tangents

The header's rule is that a node which does not take and give a `double` gives no partials and no
step, and is a barrier. A `Present` window takes a `std::optional<double>`, so it follows that rule:

- `partials()` returns false: a barrier to a tape.
- `reduceStep()` returns null: a barrier to a `Reduction`.
- The temporal tangents (`dag_aad_temporal.inl`) recognise a `RollingStats` by type and read its
  input as a `double`. They ask `samples()` first, and treat a `Present` window as a node they
  cannot differentiate: the tangent is unknown downstream of it.

An `Every` window keeps all three as they are. Differentiating through a `Present` window (the
partial is 1/count when a sample was taken and nothing otherwise, and whether one is taken depends
on the upstream's value) is not in this plan: see Not covered.

### State

No new key. A `Present` window saves and restores what an `Every` one does, and a snapshot of
either restores into the other: the samples in a window are samples whichever way they came. A
restored window holds its restored mean until an input fires, as now, and if that first evaluation
finds no sample it goes on holding it. A window restored empty is new: its first evaluation
publishes 0.0 if it finds no sample.

### Rejected

- **A gate node and a `Lazy` window.** See Problem. A window must take exactly one sample per
  sample, and `Lazy` promises at most "no stale value", not "no extra evaluation".
- **A second, `bool` input that says whether to sample.** `StatefulNodeBase` is single-input, and
  `inputs()`, the restore sources and the reduction reads all rely on it. The `std::optional` says
  the same in one value, and is what the engine's own warm-up node already gives.
- **`Present` for every stateful node at once.** What an absent sample means is clear for a window
  and not for a `DelayNode`, a `DeltaNode` or a debounce; `EWMANode` keeps a `sampled` key that a
  held first evaluation would have to leave false. The hook is in the base, so a node that wants
  the form later adds `doSample()` and its own tests. `RollingSumNode` and `EWMANode` are the
  natural next two, raised as an issue in step 5 and not built unasked.
- **A separate class** (`PresentRollingStats`). Two classes with one state, one snapshot and one
  status companion, and every holder of a `RollingStatsPtr` would have to choose.

## Steps

Every checkpoint: `cmake --build --preset relwithdebinfo-macos-arm64`, `ctest --preset
relwithdebinfo-macos-arm64`, all green, commit, push. The Linux container, clang-tidy and the
benchmark are step 4.

**Step 0: approval.** This plan is pushed as Proposed, and the issue names it.

**Step 1: the hook and the `Present` window.** `dag_timeseries.hpp`, `dag_timeseries.inl`.

Tests, `tests/test_timeseries.cpp` (suite `PresentSamples`), each driven through `Engine::step()`
or direct `eval()` with an `Input<std::optional<double>>`:

- `AnEmptyEvaluationTakesNoSample`: empty, 2.0, empty, 4.0: `count()` reads 0, 1, 1, 2 and the mean
  0, 2, 2, 3.
- `TheMeanIsOfThePresentSamplesAlone`: N empties then W + 3 values, window W: at every step the
  mean, `stddev()` and `prevMean()` equal those of an `Every` window fed the values alone.
- `AnEmptyEvaluationPublishesNothing`: an output callback on the window fires once per present
  sample (and once for the first 0.0); a `Lazy` consumer's functor runs once per present sample.
- `AnEqualPresentSampleIsStillASample`: the same value twice through an `AlwaysChangedPolicy`
  input counts twice.
- `TheStatusFollowsThePresentSamples`: the companion's `filled` does not advance on an empty
  evaluation and is full after W present ones, however many empties came between.
- `BeforeItsFirstSampleTheValueIsZeroAndTheCountIsZero`.
- `AnEveryWindowReadsADoubleAsBefore`: the default argument, and `samples()` on both forms.
- `EvictionCountsPresentSamplesOnly`: W + 2 present samples with empties between evict the two
  oldest present ones.
- `AnEmptyEvaluationAllocatesNothing`, with `allocation_counter`, beside the window's existing
  allocation test.
- `tests/test_stateful_node_base.cpp`: a test node with `doSample()` returning null ends clean
  (`dirty()` false), holds its value, and is evaluated again on the next upstream change; a node
  without the hook behaves as before (the existing suite, unchanged).
- `tests/test_clean_inputs.cpp`: a `Present` window that reads an always-dirty input and finds it
  empty does not end clean over it (the `endEval()` bracket on the skip path).

Done when: those pass and every existing test passes unchanged.

**Step 2: barriers.**

- `tests/test_aad_timeseries.cpp`: a tape over a `Present` window stops at it; the same graph with
  an `Every` window differentiates as today.
- `tests/test_dag_reduce_timeseries.cpp`: a `Reduction` across a `Present` window reports the
  barrier; across an `Every` one it gives the step as today.
- `tests/test_aad_temporal_tangent.cpp`: the tangent downstream of a `Present` window is unknown,
  with no read of its input as a `double`.

**Step 3: state.** `tests/test_timeseries.cpp` and `tests/test_engine_state.cpp`:

- a `Present` window saved after k present samples and empties restores with the same samples,
  stats and split, and continues to the bit against one that was never saved;
- a snapshot of an `Every` window restores into a `Present` one and the reverse;
- a restored `Present` window whose first evaluation is empty holds the restored mean and count;
- one restored empty publishes 0.0 on an empty first evaluation and takes the next present sample
  as its first;
- `tests/stateful_node_rows.hpp` gains the `Present` row if `check_stateful_node_list` asks for one.

**Step 4: comments, docs, gates.**

- `dag_timeseries.hpp`: the catalogue line, the `RollingStats` block (the two forms, the value
  before the first sample, the barriers), the Derivatives and Reductions paragraphs' barrier lists,
  and the `StatefulNodeBase` block (the fourth optional method).
- `README.md`: the node table and the two derivative tables that name `RollingStats`.
- `docs/engine_rules.md`: no line unless the budget test and the declaration's comment leave a
  trap unsaid.
- `bench_hot_path` before and after on the same machine, and `--invariants` against
  `benchmarks/expected_invariants.txt`, which must not change (no row uses the new form).
- The release gate of `docs/releasing.md` step 4 on macOS and in the Linux container, clang-tidy
  included.

**Step 5: release.** v1.7.0 (a new public name; the maintainer confirms the number), by
`docs/releasing.md`. The issue for `RollingSumNode` and `EWMANode` is raised here. Outcome written
once the release commit's CI has finished.

## Self-review

- *The hook changes `StatefulNodeBase::eval()`, the hottest function of the node library.* It is
  compiled in only for a class that declares `doSample()`. Step 1 keeps every existing test
  unchanged, and step 4's benchmark and invariants are the measure.
- *`evaluationFinished()` on an empty evaluation.* Not called, on the reading that it records a
  sample. If an observer needs every evaluation, the temporal-tangent test in step 2 shows it and
  the plan is updated before the code moves on.
- *The restore track.* `evalRestored()` re-enters `eval()`, which may now return without a sample.
  Step 3's two restore tests are the check; a failure there is fixed in this plan.
- *0.0 before the first sample can be read as a mean.* It is what `mean()` gives an `Every` window
  with no samples today, and the count and the status disambiguate. Publishing nothing is not
  possible: a consumer that pulls gets a value.
- *Assumption: `Input<std::optional<double>>` and a `ComputeNode` giving `std::optional<double>`
  are ordinary values to `get_value`.* `makeTimeDelayNode` relies on it already.

## Not covered

- Partials, a reduction step and temporal tangents through a `Present` window.
- `Samples::Present` on any node but `RollingStats`.

## Outcome

Released as v1.7.0 (`build: release v1.7.0`), with flywheel-dag#136's two headers, which had not
been released.

**What was built.** `ts::Samples {Every, Present}`, the fifth parameter of `RollingStats::make()`
and `RollingStats::samples()`. The base's `eval()` asks a derived class for `doSample()` where it
declares one (`if constexpr (requires …)`), so every other stateful node compiles to what it did.
An empty evaluation of a `Present` window ends with `endEval()`; before the first sample it
publishes 0.0 once.

**Deviations from the plan.**

- The allocation test is in `tests/test_value_slot.cpp`, the suite that counts allocations;
  `test_timeseries` does not.
- Clean inputs are covered by two rows in `test_clean_inputs`'s table (a window that takes a
  sample, and one that takes none), not a test of their own.
- No row was added to `tests/stateful_node_rows.hpp`: its rows build each node from a `double`
  upstream, and the `Present` form's restore is tested in `test_timeseries` and
  `test_engine_state`.
- The temporal tangents treat a `Present` window through the generic path, as they do a
  `ComputeNode`: a direction that does not reach the window is unaffected, and one that does
  raises `std::domain_error` at the root.

**Measured.**

- 1,021 test definitions, 21 more than v1.6.0.
- The gate on the release commit: Apple clang 21 on macOS arm64 and GCC 13.3 on Linux arm64 with
  clang-tidy, 153 of 153 on each; GCC 15.2 on Linux arm64, 97 of 97 without clang-tidy;
  `bench_hot_path --invariants` equal to `benchmarks/expected_invariants.txt` on all three.
- `bench_hot_path` on an Apple M4 Pro, eight runs before and eight after, alternated: `chain`
  285.3 and 286.0 ns a cycle at the median, `gradient` 480.6 and 472.5, `tangent` 484.9 and 484.8.
  No row moves beyond the spread between runs.

**Left for later.** The other `dag::ts` nodes have no `Present` form: flywheel-dag#138.
