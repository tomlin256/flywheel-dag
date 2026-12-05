# RollingStats Computes Its Mean and Spread from the Window's Samples Alone

**Status: Done (2026-12-05), not released.** Approved as written, so D1, D2 and D3 stood at their defaults. The
Outcome at the end records what the steps found.

Closes [flywheel-dag#85](https://github.com/tomlin256/flywheel-dag/issues/85).

## Problem

`RollingStats::push` (`dag_timeseries.inl`) takes the oldest sample out of the mean and M2 with the inverse of
Welford's update, and adds the new one with Welford's update. Each step rounds, and nothing recomputes from the buffer,
so the rounding a sample leaves outlives it: the stats carry a residue from samples that are no longer in the window,
and it random-walks for as long as the node runs. `M2` has a guard against going negative; nothing else does.

Measured at `43b3c26` with Apple clang 21 on an M4 Pro, by a throwaway harness in the scratchpad that replays
`push()`'s arithmetic as v1.4.0 writes it (the first row is also the node itself, through an `Input<double>` with
`AlwaysChangedPolicy`, so that a repeated sample still advances the window):

| Case | v1.4.0 |
|---|---|
| Window 100, four samples of 7e-3, then zeros | `mean()` is `-1.0733601507606494e-19` once the window holds only zeros (the issue's figure, to the bit), and never reads 0 |
| Window 100, 2,000 runs of 1 to 500 samples from [0, 0.02), each followed by a window of zeros | the mean is negative in 1,041, positive in 957 and 0 in 2 (splitmix64; the issue's own draw read 985, 1,010 and 5) |
| Window 64, 500 runs of up to 300 samples around c, then two windows of c | the next sample of c scores \|z\| up to 7.94 against the flat window at c = 10⁴ (spread 100) and at c = 10⁶ (spread 10⁴), where it should score 0; `stddev()` reads up to 7.1e-4, above the 1e-12 below which `ZScoreNode` sees no spread |
| Window 8, a sample of 1e16, then 1, 2, 3, … | once 1e16 has left, the mean is 0.21875 below the window's mean, for as long as the node runs |
| Window 8, one NaN | the mean and M2 are NaN for as long as the node runs, long after the NaN has left |
| Window 64, 10,000 samples from [0, 10⁶), then 64 from [0, 1) | `stddev()` is 1.15e-3 from a fresh node's over the same 64 samples (0.4%), and the mean 1.5e-9 |
| Window 64, samples on a 2⁻²⁰ grid in [0, 100), whose window means are exact in a double | the worst error of the mean grows with the run: 1.4e-14 at 10⁴ pushes, 3.6e-14 at 10⁶, 1.2e-13 at 2·10⁷ |

The third row is the one a caller sees first: a series that moves and then holds still can score as an outlier, and
an `OutlierGateNode` or a `ThresholdNode` over the z-score acts on it.

## The fix: two stacks

The window is split in two. The **front** holds the oldest samples and the **back** the newest.

- **The back** keeps Welford's running count, mean and M2 of the samples pushed since the last flip: the update
  v1.4.0 makes, without the removal.
- **The front** keeps, for each of its samples, the mean and M2 of that sample and every newer one in the front (its
  suffix). One backward pass over the window builds them, Welford's update applied newest first, when the front runs
  out: the **flip**, which moves every sample in the window to the front and empties the back.
- **An eviction** drops the front's oldest sample and steps to the next suffix. Nothing is subtracted.
- **The window's stats** are the front's oldest suffix and the back, combined by Chan, Golub and LeVeque's pairwise
  update: with n = n_F + n_B and δ = mean_B − mean_F, mean = mean_F + δ·n_B/n and M2 = M2_F + M2_B + δ²·n_F·n_B/n.

So every value the node publishes is computed from the samples in its window and from nothing else, and the rounding
a sample's arithmetic left goes when the sample does:

- a window of zeros reads 0, and a spread of 0, from the push that leaves only zeros in it;
- a window of one value c reads c and a spread of 0, because Welford's update and the combination are exact when
  every sample is c, so `ZScoreNode` scores 0 against it;
- the mean of samples that are all at least 0 is never negative;
- a sample that is not finite makes the stats not finite while it is in the window, and no longer;
- the error is that of Welford's update over at most `window` samples, however long the node runs.

Each of these is a test in Step 1. A prototype of the fix in the same harness reads, for the cases above in order:
0 in every push from the first with only zeros; 0 of the 2,000 runs negative; 0 pushes of the flat window with a
spread; the mean of the eight samples once 1e16 has left; the NaN gone at the push that evicts it; the history's trace
at 3.9e-16 in the mean and 5.6e-17 (an ulp) in `stddev()`; and a worst error that stops growing at 5.7e-14.

**Until the window first fills** nothing is evicted, the front is empty, and the stats are the back's: Welford's
update as v1.4.0 computes it, so the values are v1.4.0's to the bit (measured: 0 of 1,074 updates differ, at windows
1, 2, 7, 64 and 1000).

**The state.** `RollingStatsState` gains the front, a `std::vector` of `window` (mean, M2) pairs sized in the
constructor, and the back, a count and two doubles: 64 bytes in the node and 16 per window slot, beside the buffer's
8. Nothing allocates after construction.

**The snapshot.** The keys do not change: `buf`, `mean`, `M2`, `prevMean`, `prevStddev` and `count`.
`restoreState()` restores them as v1.4.0 does, so `mean()` and the rest read what they read when saved, and rebuilds
the front and the back from the buffer: every sample goes to the back, in order, as on a node that took them from
cold. A snapshot v1.4.0 wrote restores, and one written after this fix restores in v1.4.0.

**What does not change:** `mean()`, `variance()`, `stddev()`, `count()`, `prevMean()`, `prevStddev()`, `partials()`
(1/count), the reduction step (it works from the mean the node holds), `ZScoreNode`, `OutlierGateNode`, and the
`chain` row's callbacks and checksum in `bench_hot_path --invariants`.

## What it costs

Measured as above, against v1.4.0's `push()` and against the fix the issue proposes (a corrected two-pass recompute of
the mean and M2 from the buffer every `window` pushes, as `RollingSumNode` re-sums):

| | v1.4.0 | Two stacks (this plan) | The issue's recompute |
|---|---|---|---|
| An update, 16 nodes round-robin, window 8 / 64 / 1000 | 5.0 / 5.0 / 5.4 ns | +0.6 / +0.8 / +1.1 ns | +1.2 / +0.9 / +1.2 ns |
| `bench_hot_path` `chain`, 15 rounds in rotation, one layout each | 272.6 ns | +0.84% | +0.70% |
| the rows that do not use `RollingStats`, the same runs | | −1.21% to +0.72% | −0.92% to +0.88% |
| The longest single update, window 10⁴ / 10⁶ | no pass | 15 µs / 1.4 ms | 14 µs / 1.5 ms |
| Memory | 8 bytes per window slot | +16 per slot, +64 per node | +8 per node |

- **Time.** The two designs cost the same in this prototype. Timed in the node itself after the push, they do not:
  the two stacks cost more than the recompute would, and the Outcome has the figures. The `chain` row's reading is
  inside the band that the rows which do not use the node moved, so at that resolution it is unmeasured. `chain`
  holds one `RollingStats` of 64.
- **The pass.** Both designs make one pass over the window per `window` pushes, about 1.4 to 1.5 ns per slot: 90 ns
  at a window of 64, 1.4 ms at 10⁶. `RollingSumNode`'s re-sum makes one of 0.55 ns per slot. v1.4.0 makes none.
- **Memory.** The front is 16 bytes per slot: 1 KiB at a window of 64, 16 MB at 10⁶, where the buffer is 8 MB.

## Decisions to confirm

My defaults, each one a place to edit before approving.

- **D1. Two stacks, not the issue's recompute.** The recompute bounds the drift, but a residue still outlives its
  sample by up to `window − 1` pushes, and the issue's own symptoms are measured inside that span. Measured with it,
  in the cases above:
  - after a full window of zeros, 1,978 of the 2,000 runs still read non-zero (1,021 negative): the window's end
    comes before the next recompute in most runs;
  - the flat window still scores \|z\| up to 7.94 until the recompute;
  - after the 10⁴-sample history, `stddev()` is still 2.5e-5 off, and the mean 2.2e-11;
  - the NaN stays until the next recompute, two pushes after it left in the case above.

  It also has to be the corrected two-pass, which adds Σ(x − m)/n back to the mean. The plain one, `RollingSumNode`'s
  re-sum with a sum of squares after it, turns a flat series from cold, which v1.4.0 holds exactly, into one with a
  spread: at c = 100000.1 the next sample scored z ≠ 0 on 936 of 1,000 pushes. Two stacks read 0 in every case, at
  the same time cost and 16 bytes per slot more.
- **D2. The snapshot's keys stay as they are, and a restored node continues the original to within rounding, not to
  the bit.** The split of the window between front and back is not in the snapshot, so a node restored mid-window
  splits it where the original did not. Measured over the 1,000 pushes after a restore: saved before the first
  eviction, both nodes agree to the bit; saved mid-window (at 96, 1,000 and 1,023 pushes, window 64), they differ in
  the last bits on 951 to 975 pushes, by at most 6.8e-16 relative in the mean and 3.3e-15 in `stddev()`. v1.4.0
  continues to the bit, and no comment or doc promises it does. The alternative is a seventh key, the front's size,
  which rebuilds the split exactly. A snapshot v1.4.0 wrote lacks it, and `INodeState` throws for a key that is not
  set, so the alternative also needs an `INodeState::contains()`, implemented by both stores: an addition to a public
  interface.
- **D3. The flip multiplies by a reciprocal; the push keeps its division.** The flip's pass is one dependency chain
  through the running mean. A division on it costs +1.5 / +2.2 / +3.6 ns per update at windows 8 / 64 / 1000; 1/k,
  which does not depend on the chain, brings that to the figures above. The push's division is not on such a chain,
  and keeping it keeps the values v1.4.0's to the bit until the window first fills. The reciprocal rounds once more
  per step of the pass: the long run's worst error is 5.7e-14 with it and 5.0e-14 without.

## Steps

Every commit subject is scoped to flywheel-dag#85 in the repo's `type(#N): …` form; the subjects below omit the scope.
Every step after Step 0 ends with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with
`-Werror` (the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

### Step 0 — Approval

The plan is committed as Proposed, and is not pushed until it is approved. A comment on flywheel-dag#85 links it.

**Done when:** `git status` is clean on that commit and flywheel-dag#85 carries the link.

Commit: `docs: add plan for computing RollingStats from the window's samples alone`.

### Step 1 — The two stacks, tests first

The tests feed an `Input<double>` with `AlwaysChangedPolicy`, so that a repeated sample still advances the window. In
`tests/test_timeseries.cpp`, a section after `RollingSumNode`'s:

| Test | Asserts |
|---|---|
| `RollingStatsWindow.AWindowOfZerosReadsZero` | window 100, four samples of 7e-3, then 300 zeros: from the push that leaves only zeros, `mean()` and `variance()` are exactly 0 at every push |
| `RollingStatsWindow.NonNegativeSamplesNeverGiveANegativeMean` | window 100, 200 runs of 1 to 500 samples from [0, 0.02) (splitmix64), each followed by a window of zeros: `mean()` is at least 0 at every push, and exactly 0 at each run's last |
| `RollingStatsWindow.AFlatWindowAfterMovementHasNoSpread` | window 64, 500 samples around 10⁴ with a spread of 100, then 128 of 10⁴: once the window holds only 10⁴, `mean()` is 10⁴ and `variance()` 0, exactly, and a `ZScoreNode` over the same stats scores 0 |
| `RollingStatsWindow.ASpikeLeavesNoTraceOnceItHasLeft` | window 8, 1e16 and then 1, 2, …, 40: once 1e16 has left, `mean()` and `stddev()` are the window's, computed in the test, to within 1e-12 relative |
| `RollingStatsWindow.ANonFiniteSampleCountsOnlyWhileInTheWindow` | window 8, a NaN among finite samples and later an infinity: the mean is not finite while either is in the window, and from the push that evicts it the mean and `stddev()` are finite and the window's, as above |
| `RollingStatsWindow.HistoryLeavesNoTrace` | window 64: one node takes 10,000 samples from [0, 10⁶), then it and a fresh node take the same 64 from [0, 1): the two means, and the two `stddev()`s, are within 1e-14 (64 samples of at most 1 round to within 64·2⁻⁵³ ≈ 7e-15) |
| `RollingStatsWindow.MatchesWelfordUntilTheWindowFills` | window 64, 64 samples: `mean()` equals Welford's mean, computed in the test, exactly at each push, and `variance()` to within 4 ulps (a compiler may fuse M2's multiply-add in one and not the other) |

In `tests/test_dag_state_store.cpp`:

| Test | Asserts |
|---|---|
| `NodeStateTests.RollingStatsRestoredContinuesTheOriginal` | window 64, samples from [0, 1), saved after 40 pushes and after 1,000, restored into a fresh node, then both take the same 1,000 samples: saved after 40, the two agree exactly at every push; saved after 1,000, to within 1e-12 relative (D2) |

In `tests/test_json_state_store.cpp`:

| Test | Asserts |
|---|---|
| `JsonStoreTests.RollingStatsRestoresASnapshotWithoutTheFrontAndBack` | a snapshot file written in the test with the keys and the values v1.4.0 saves in the first case of "Problem" (100 zeros, mean `-1.0733601507606494e-19`, M2 `1.1637394073140646e-38`, …) restores; `mean()` then reads the saved mean, and one more zero makes `mean()` and `variance()` exactly 0 |
| `JsonStoreTests.RollingStatsSnapshotHoldsItsSixKeys` | the file a save writes holds, for the node, the keys `buf`, `mean`, `M2`, `prevMean`, `prevStddev` and `count`, and no other (D2) |

The tests run first against the headers as they are. Then the two stacks go in: `RollingStatsState`'s new members,
the front sized in the constructor, `push()`, the flip and the combination, and the rebuild in `doRestoreState()`.
The eviction keeps `RollingSumNode`'s `window_ > 0`, for the reason its comment gives: the disassembly of
`StatefulNodeBase<RollingStats, …>::eval` is read to check that `pop_front()`'s emptiness check is gone from the path
every warm push takes.

Hand-made changes, each on a scratch copy of `include/` with the repo's three test `.cpp` files compiled against it,
and each of the eleven new tests run alone under a 10 s watchdog, with a control that changes nothing:

| Change | Fails |
|---|---|
| `push()` as v1.4.0 writes it | `AWindowOfZerosReadsZero`, `NonNegativeSamplesNeverGiveANegativeMean`, `AFlatWindowAfterMovementHasNoSpread`, `ASpikeLeavesNoTraceOnceItHasLeft`, `ANonFiniteSampleCountsOnlyWhileInTheWindow`, `HistoryLeavesNoTrace`, `RollingStatsRestoresASnapshotWithoutTheFrontAndBack` |
| v1.4.0's `push()` and the issue's recompute (D1) | the same, but `ASpikeLeavesNoTraceOnceItHasLeft`: at a window of 8 the recompute falls while 1e16 is still in it, and the eviction after it rounds to the window's mean |
| the combination's M2 without δ²·n_F·n_B/n | `ASpikeLeavesNoTraceOnceItHasLeft`, `HistoryLeavesNoTrace` and `RollingStatsRestoredContinuesTheOriginal`, each by its spread |
| a restore that leaves the back empty | `RollingStatsRestoredContinuesTheOriginal`, saved after 40 |
| a restore that flips the buffer into the front | `RollingStatsRestoredContinuesTheOriginal`, saved after 40: it agrees to within rounding, not exactly |
| the push with a reciprocal in place of its division (D3) | `MatchesWelfordUntilTheWindowFills` |
| `M2` saved and restored as `m2` | `RollingStatsSnapshotHoldsItsSixKeys`: every round trip still passes |

**Done when:** against the unfixed headers the seven tests in the first row fail and the other four pass; with the
fix all eleven pass and no other test changes its result; each hand-made change fails exactly the tests in its row,
and the control none; the disassembly shows the emptiness check gone; `bench_hot_path --invariants` matches
`benchmarks/expected_invariants.txt`.

Commit: `fix: compute RollingStats from the window's samples alone, with two stacks`.

### Step 2 — The comments

- `RollingStats`' class comment says what the node computes and what that gives (the five points under "The fix"),
  what it costs (O(1) amortised, a pass over the window once per `window` pushes, 24 bytes per slot), and that a
  restored node rebuilds the front and back from the buffer (D2). The catalogue line at the top of
  `dag_timeseries.hpp` ("incremental mean + stddev (Welford)") says the same in a line.
- The new members of `RollingStatsState` say what each holds, at the declaration.
- The Reductions block of `dag_timeseries.hpp` says the average's, the mean's and the sum's steps are "not finite at
  any sample once the node has taken one that is not". That is false for the mean after Step 1, and for the sum
  after its re-sum: it says instead that a step is not finite at any sample while the value its node holds is not.
  The comment over `RollingStats::Step` says the same where it refers to `EWMANode`'s.
- `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: none describes the arithmetic.

**Done when:** each comment states what is true after Step 1, and `test_comment_refs` passes.

Commit: `docs: say what RollingStats' two stacks compute and cost`.

### Step 3 — Close

The plan gets its Outcome and its Status, and is pushed with Steps 1 and 2: once, `git fetch` first, never forced.
CI is not waited for, and a run is looked at only once it has finished. After the push: the GCC 13.3 build and
`ctest` in `ubuntu-dev`; the round-robin update and the `chain` row timed again against v1.4.0's headers. Their
results go in a closing comment on flywheel-dag#85, which is then closed by hand.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** This is a fix on `main` after v1.4.0, and a tag is a separate call. Its notes say that the values
  differ from v1.4.0's in the last bits once a window has filled, and that a NaN no longer outlives its window.
- **`RollingSumNode`,** which keeps a departed sample's rounding until its next re-sum, so that a window of zeros
  reads non-zero for up to `window − 1` pushes (977 of the same 2,000 runs negative): flywheel-dag#86, filed while
  planning this. The same two stacks would close it, at 8 bytes per slot.
- **A flip spread over the pushes,** which would remove the pass. It is the same length as the recompute the issue
  proposes, and the two-stack variants that spread it are far more code than this fix.

## Self-review — risks and assumptions

- **A change in the last bits.** Once a window has filled, the mean and the spread differ from v1.4.0's in the last
  bits, as any fix must: v1.4.0's are the ones with the residue. Every suite that uses the node passes unchanged
  against a prototype of the fix (measured: the eight suites that build one). The `chain` row's checksum does not
  change: its only `RollingStats` output is a threshold alert.
- **A NaN no longer outlives its window.** A caller who relied on a NaN mean as a latch sees it clear. The comments
  in Step 2 say so.
- **The pass is a pause v1.4.0 did not have,** 1.4 ms once per 10⁶ pushes at a window of 10⁶. The recompute the
  issue proposes has the same one.
- **Memory.** 16 bytes per window slot. A window too large to hold still throws from `make()` what an allocation
  throws: the buffer is sized first, so the `SIZE_MAX − 1` tests still see the buffer's `std::length_error`.
- **Restoring.** D2: to within rounding, measured above. A snapshot v1.4.0 wrote is the case the JSON test pins.
- **Other compilers.** GCC's default `-ffp-contract=fast` fuses multiply-adds that Apple clang does not. Every exact
  property holds under fusing (each rests on a δ that is exactly 0, or on rounding that keeps a sign), and the tests
  that compare two computations exactly compare only those that fusing cannot split. Step 3 runs the suites under
  GCC 13.3.
- **The measurements are one machine's,** an M4 Pro with Apple clang 21, timed with one layout per binary; the
  benchmark's noise is about 1%, so the `chain` row's figures are not a cost, and the round-robin ones are.
- **Assumptions:** `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is
  up.

## Progress

| Step | Status | Notes |
|---|---|---|
| 0 — Approval | Done | Approved 2026-12-05 as written. flywheel-dag#85 links this file. |
| 1 — The two stacks, tests first | Done | `820fa98`. Seven of the ten new tests red on the unfixed headers, all ten green with the fix. The seven hand-made changes each killed, the control none; four killed more than predicted, and one test was strengthened (the Outcome says why). ctest 154 of 154, no warnings, invariants match. |
| 2 — The comments | Done | `770167e`. The comments the step lists, and the design-principles bullet on storage. ctest 154 of 154, no warnings. |
| 3 — Close | Done | This commit, pushed with the four before it. flywheel-dag#85 is closed by hand after the push. |

## Outcome

Fixed on `main`, not released. flywheel-dag#85 is closed by hand after the push, with a comment that links this file.

| Commit | Step | What |
|---|---|---|
| `d1410b9`, `8c2a7aa` | 0 | the plan, and its approval |
| `820fa98` | 1 | the two stacks and the ten tests |
| `770167e` | 2 | the comments |
| this commit | 3 | this Outcome |

**The reproduction.** At `43b3c26` the node itself, through an `Input<double>` with `AlwaysChangedPolicy`, gives
`mean()` `-1.0733601507606494e-19` at push 104 of the first case, as the issue measured, and no push through 400
reads 0. The prototype of the fix reads 0 at every one of them.

**Step 1, red first.** Against the unfixed headers seven of the ten new tests failed:

| Test | Failed with |
|---|---|
| `AWindowOfZerosReadsZero` | 201 pushes off, the first at push 104 with the mean `-1.0733601507606494e-19` |
| `NonNegativeSamplesNeverGiveANegativeMean` | 102 pushes with a negative mean, and 200 of the 200 runs not 0 at the end |
| `AFlatWindowAfterMovementHasNoSpread` | after 500 moving samples and 64 of 10⁴, the mean `9999.9999999999891` |
| `ASpikeLeavesNoTraceOnceItHasLeft` | the mean 0.21875 off once 1e16 had left |
| `ANonFiniteSampleCountsOnlyWhileInTheWindow` | the mean still NaN at push 14, which evicts the NaN |
| `HistoryLeavesNoTrace` | the mean 1.6e-9 and `stddev()` 1.17e-3 from the fresh node's |
| `RollingStatsRestoresASnapshotWithoutTheFrontAndBack` | after one more zero, the mean `-1.07e-19` and the variance 1.2e-40 |

`MatchesWelfordUntilTheWindowFills`, `RollingStatsRestoredContinuesTheOriginal` and
`RollingStatsSnapshotHoldsItsSixKeys` passed. With the fix all ten pass.

**The hand-made changes.** Each on a scratch copy of `include/`, the three test files compiled against it, and each of
the ten tests run alone under a 10 s watchdog:

| Change | Failed |
|---|---|
| none (the control) | none |
| `push()` as v1.4.0 writes it | the seven above, as predicted |
| v1.4.0's `push()` and the issue's recompute | nine: all but `RollingStatsSnapshotHoldsItsSixKeys` |
| the combination's M2 without δ²·n_F·n_B/n | `ASpikeLeavesNoTraceOnceItHasLeft`, `ANonFiniteSampleCountsOnlyWhileInTheWindow`, `HistoryLeavesNoTrace` and `RollingStatsRestoredContinuesTheOriginal` (saved after 1,000) |
| a restore that leaves the back empty | `RollingStatsRestoredContinuesTheOriginal`, saved after 40, at the first push |
| a restore that flips the buffer into the front | `RollingStatsRestoredContinuesTheOriginal`, saved after 40, at the first push, in the last bit |
| the push with a reciprocal in place of its division | `MatchesWelfordUntilTheWindowFills` |
| `M2` saved and restored as `m2` | `RollingStatsSnapshotHoldsItsSixKeys` and `RollingStatsRestoresASnapshotWithoutTheFrontAndBack` |

Every change is killed. Three rows killed more than the plan predicted, each for a reason read from the failure:

- The issue's recompute also fails `ASpikeLeavesNoTraceOnceItHasLeft`, by its spread: the plan predicted a pass from
  the mean alone, but the inverse update takes 1e16 out of M2 with a cancellation that leaves `stddev()` 2.8e7 off. It
  fails `MatchesWelfordUntilTheWindowFills` because the recompute at the 64th push moves the mean's last bit, and
  `RollingStatsRestoredContinuesTheOriginal` because its counter is not in the snapshot.
- The combination without its cross term also fails `ANonFiniteSampleCountsOnlyWhileInTheWindow`, which checks the
  spread as well as the mean.
- The renamed key also fails `RollingStatsRestoresASnapshotWithoutTheFrontAndBack`, whose file names `M2`: the
  restore throws for the key it no longer finds.

**The machine code.** `bench_hot_path`'s `StatefulNodeBase<RollingStats, …>::eval` now inlines `doCompute()` and
calls `RollingStats::push()`, where at v1.4.0 it called `doCompute()` with `push()` inlined: one call on the path
either way. `RingBuffer<double>::throwEmpty` is no longer in the binary at all: the emptiness check of `pop_front()`
is gone, as `window_ > 0` is there to make it. The flip stays inline in `push()`: a `[[gnu::noinline]]` flip, tried
on a scratch copy, brings the check back, because `push()` then reloads the buffer's size after the call.

**The gates, on Apple clang 21 and CMake 4.4.5 here.** Configure with `-Werror=author -Werror=deprecated` reported no
diagnostic, each build printed no warning, and ctest passed 154 of 154 after Steps 1 and 2, with the 55 clang-tidy
tests among them. `bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`.

**Where the work differs from the approved plan.**

- The plan counted eleven new tests, four of them passing on the unfixed headers. It lists ten, and three pass.
- `AFlatWindowAfterMovementHasNoSpread` runs 64 lengths of movement, 500 to 563, where the plan had one. With 500
  alone the issue's recompute passed it: its residue depends on where the window turns over against the recompute,
  and at 500 it is 0, where at 510, 520 and 540 it is not. The test's claim is for any series, so it now holds the
  property at every point of the turnover.
- Step 1 commented the state's new members as it added them, and Step 2 completed them. Step 2 also reworded the
  design-principles bullet that named the buffer's allocation as the one a large window fails in: `RollingStats`
  allocates its front too.

**CI and the rest.** Pushed at `995644a`, with `git fetch` first and not forced, and the runs are not waited for.
GCC 15 and the sanitizers are CI's.

**After the push.**

- GCC 13.3 in `ubuntu-dev`: the configure with `-Werror=author -Werror=deprecated` reported no diagnostic, the build
  (20 objects: the 19 suites and the example that include `dag_timeseries.hpp`) printed no warning, and ctest passed
  154 of 154.
- The node itself, timed in isolation: 16 nodes over 16 inputs, updated round-robin, an update being `set()` and
  `eval()`, 9 rounds in rotation, two sessions. Against v1.4.0's 31 to 33 ns per update, the two stacks cost +2.7 /
  +1.2 / +0.7 ns at windows 8 / 64 / 1000, and the recompute D1 weighed (hand-made change 2's headers) +0.9 / +0.5 /
  +0.3 ns. So the two stacks cost 0.4 to 1.8 ns more per update than the recompute would, where "What it costs",
  from a prototype outside the node, has the two the same. The flip's pass is one dependency chain through the
  running mean, and in the node its latency shows.
- The `chain` row, 15 rounds in rotation: +1.09% for the two stacks and +2.43% for the recompute, against −1.78% to
  +1.19% for the rows that do not use the node. Unmeasured at that resolution, as before.
