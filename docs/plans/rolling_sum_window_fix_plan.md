# RollingSumNode Computes Its Sum from the Window's Samples Alone

**Status: Done (2026-12-08), not released.** Approved as written, so D1 and D2 stood at their defaults. The Outcome
at the end records what the steps found.

Closes [flywheel-dag#86](https://github.com/tomlin256/flywheel-dag/issues/86).

## Problem

`RollingSumNode::doCompute` (`dag_timeseries.inl`) takes the oldest sample out of its running total by subtraction,
and re-sums the buffer every `window` pushes. Between re-sums the total carries the rounding of samples that have
left the window, so for up to `window − 1` pushes after the last of them leaves, the sum is not the sum of the samples
in it.

Measured at `a8b14b5`, whose `RollingSumNode` is v1.4.0's, with Apple clang 21 on an M4 Pro, through the node itself,
fed by an `Input<double>` with `AlwaysChangedPolicy` so that a repeated sample still advances the window:

| Case | v1.4.0 |
|---|---|
| Window 4, 0.1 and 0.2, then zeros | pushes 6 and 7 read `2.7755575615628914e-17` with only zeros in the window; push 8 re-sums and reads 0 (the issue's figures) |
| Window 4, k at push k, with a NaN at push 3 | push 7, whose window is 4 to 7, reads NaN; push 8 re-sums and reads 26 (the issue's figures) |
| Window 100, 2,000 runs of 1 to 500 samples from [0, 0.02), each followed by a window of zeros (splitmix64 from 12345) | the sum at a run's end is negative in 977, positive in 934 and 0 in 89: the issue's figures, to the run |
| Window 8, 1e16, then 1, 2, 3, … | once 1e16 has left, pushes 9 to 15 read 4 less than the window's sum (32 for 36 at the first), until the re-sum at push 16 |
| Window 64, 10,000 samples from [0, 10⁶), then 64 on a 2⁻²⁰ grid in [0, 1), whose sum a double holds exactly | the sum is 7.9e-10 off; a fresh node over the same 64 reads it exactly |
| Window 50, the 10,000 samples of `IncrementalMatchesNaiveOverALongRandomSequence` | the worst error is 3.1e-11 of the sum, against a sum taken in `long double` |

So a window of zeros does not read 0, a sum of samples that are all at least 0 can read negative, a NaN or an
infinity outlives its window, and a large sample leaves the total short of the small ones it absorbed, each until the
next re-sum.

## The fix: two stacks

As in `RollingStats` since flywheel-dag#85, the window is split in two. The **front** holds the oldest samples and
the **back** the newest.

- **The back** keeps the running sum of the samples pushed since the last flip.
- **The front** keeps, for each of its samples, the sum of that sample and every newer one in the front (its
  suffix), oldest first, in `front[frontHead, window)`; `front[window]` is 0, the sum of an empty front. One backward
  pass over the window builds them when the front runs out: the **flip**, which moves every sample in the window to
  the front and empties the back.
- **An eviction** drops the front's oldest sample and steps to the next suffix. Nothing is subtracted.
- **The window's sum** is `front[frontHead] + backSum`.

So the sum is computed from the samples in the window and from nothing else, and the rounding a sample's arithmetic
left goes when the sample does:

- a window of zeros reads 0, from the push that leaves only zeros in it;
- the sum of samples that are all at least 0 is never negative;
- a sample that is not finite makes the sum not finite while it is in the window, and no longer;
- a large sample leaves nothing behind: once it has left, no sum the node reads took it in;
- the error is that of adding at most `window` samples, however long the node runs.

Each of these is a test in Step 1. A prototype of the fix on a scratch copy of the headers reads, for the cases above
in order: 0 at pushes 6 and 7; 22 at push 7; 0 of the 2,000 runs negative or positive at the end, and no push
negative; the window's sum, exactly, at every push once 1e16 has left; the exact sum; and a worst error of 8.8e-16.

**Until the window first fills** nothing is evicted, the front is empty, and the sum is the back's: 0.0 plus each
sample in order, as v1.4.0 adds them, its re-sum at push `window` included. So the values are v1.4.0's to the bit.

**The eviction pops first, and the flip is out of line.** The eviction pops the buffer and then, if the front is
empty, flips the `window − 1` samples left, so the flip never builds the suffix of the sample it evicts, and
`[[gnu::noinline]]` keeps its pass out of the push's path. `bench_hot_path`'s
`StatefulNodeBase<RollingSumNode, …>::eval` is then 122 instructions and a call, where v1.4.0's, with the re-sum
inline, is 204. Measured per update, as under "What it costs":

| Shape | window 8 / 64 / 1000 |
|---|---|
| `RollingStats`' order (flip, then pop), the flip inline, a branch for an empty front | +0.8–1.0 / +1.2–1.3 / +1.2–1.4 ns |
| the same, with `front[window]` = 0 in place of the branch | +1.5 / +1.9 / +1.6 ns |
| pop, then flip; `front[window]` = 0; the flip `[[gnu::noinline]]` (this plan) | +0.1–0.2 / +0.5–0.7 / +0.9 ns |
| the same, the flip inline | +1.3 / +1.4 / +1.7 ns |
| the same, the flip `[[gnu::cold]]` | +0.7 / +0.3 / +1.2 ns |

`window_ > 0` stays in the eviction's condition, for the reason its comment gives: without it `eval` is 127
instructions, and keeps `pop_front()`'s emptiness check and its cold throw.

**The state.** `RollingSumNodeState` drops `sinceRecompute` and gains the front, a `std::vector<double>` of
`window + 1` sums sized in the constructor, `frontHead` and `backSum`: 88 bytes where it was 56, and 8 bytes per
window slot beside the buffer's 8. Nothing allocates after construction.

**The snapshot.** The keys do not change: `buf`, `sum` and `sinceRecompute`. `sinceRecompute` holds the back's
count, the samples pushed since the last flip, where v1.4.0 counted the pushes since its last re-sum.
`restoreState()` rebuilds the front from the oldest samples and the back from the newest `sinceRecompute`, as the
node held them, so a restored node continues the one saved to the bit (D1). `sum` restores as saved, and is read
until the node next takes a sample.

- A snapshot v1.4.0 wrote restores: its counter is at most the buffer's size, and splits the buffer into a front and
  a back as validly as any other count. A count above the buffer's size, which no version writes, puts the whole
  buffer in the back.
- A snapshot written after this fix restores in v1.4.0: its counter is at most `window`, which v1.4.0 reads as a
  re-sum due within `window` pushes.
- A snapshot of more samples than the window is refused (D2).

**What does not change:** `sum()`, `capacity()`, `filled()`, `windowStatusNode()`, `partials()` (1), the reduction
step (it works from the sum the node holds), the node's other suites (the 19 that include `dag_timeseries.hpp` pass
unchanged against the prototype), and the `chain` row's callbacks and allocations in `bench_hot_path --invariants`.
Its checksum changes in the last digits (Step 1).

## What it costs

Measured against v1.4.0's `RollingSumNode` with a harness in the scratchpad: 16 nodes over 16 inputs, updated
round-robin, an update being `set()` and `eval()`; the median of 9 runs of each binary alternating, and a range where
sessions differed.

| | v1.4.0 | Two stacks (this plan) |
|---|---|---|
| An update, window 8 / 64 / 1000 | 26.5–26.7 / 26.6–26.8 / 27.1–27.3 ns | +0.1–0.2 / +0.5–0.7 / +0.9 ns |
| `bench_hot_path` `chain`, 15 runs of each binary alternating | 276.6 ns | +0.18% |
| the rows that do not use `RollingSumNode`, the same runs | | −1.15% to +0.90% |
| The longest single update, window 10⁴ / 10⁶ | 5.4–5.5 µs / 546–554 µs (the re-sum) | 5.7–5.8 µs / 563–573 µs (the flip) |
| Memory | 8 bytes per window slot, 56 in the state | +8 per window slot and 8 more for `front[window]`, +32 in the state |

- **Time.** The cost per update is the front's: one more array the push reads, and a store per slot in the flip. It
  grows with the window because the fronts and buffers of 16 nodes of 1000 are 256 KB, past the L1 cache. The
  `chain` row's reading is inside the band the rows that do not use the node moved, so at that resolution it is
  unmeasured. `chain` holds one `RollingSumNode` of 64.
- **The pass.** The flip makes one pass over the window per `window` pushes, as the re-sum did, at about 0.57 ns per
  slot where the re-sum takes 0.55.
- **Memory.** 8 bytes per slot: 8 KB at a window of 1000, 8 MB at 10⁶.

No other design closes the defect for less. A compensated running total (Kahan, Neumaier) shrinks the residue but
still subtracts: a window of zeros need not read 0, and a NaN or an infinity still outlives its window, since
`NaN − NaN` and `∞ − ∞` are NaN. An exact accumulator closes it at many words of arithmetic per push.

## Decisions to confirm

My defaults, each one a place to edit before approving.

- **D1. `sinceRecompute` holds the back's count, and a restored node continues to the bit.** The key is in every
  snapshot since v1.4.0, so the exact split needs no new key. Measured at a window of 64 with samples from [0, 1):
  saved after 40, 64, 65, 1,000, 1,024 and 1,025 pushes, the restored node and the original agree on every one of the
  next 1,000. The alternative is `RollingStats`' restore, which puts every sample in the back: saved mid-front
  (after 65, 1,000 and 1,025), the two then differ on 366 to 659 of the 1,000 pushes, by at most 8.9e-16 relative, and
  the key is written and never read.
- **D2. A snapshot of more samples than the window is refused, by name.** The restore builds the front in
  `front[window − inFront, window)`, which a longer snapshot would overrun, so it first throws `std::runtime_error`
  naming the node, the snapshot's length and the window, and changes nothing. v1.4.0 restores one sample more than
  the window and throws the ring buffer's error at the next `eval()`, and throws that error from the restore for more.
  flywheel-dag#88, filed with this plan, is the same defect in `RollingStats`, `DelayNode`, `RollingMinMaxNode` and
  `WindowNode`, measured. The alternative is to put the excess in the back, which keeps v1.4.0's late error, and leave
  the check to flywheel-dag#88 for all five at once.

## Steps

Every commit subject is scoped to flywheel-dag#86 in the repo's `type(#N): …` form; the subjects below omit the scope.
Every step after Step 0 ends with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with
`-Werror` (the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

### Step 0 — Approval

The plan is committed as Proposed, and is not pushed until it is approved. A comment on flywheel-dag#86 links it, and
one on flywheel-dag#88.

**Done when:** `git status` is clean on that commit and both issues carry the link.

Commit: `docs: add plan for computing RollingSumNode from the window's samples alone`.

### Step 1 — The two stacks, tests first

The tests feed an `Input<double>` with `AlwaysChangedPolicy` where a sample repeats. In `tests/test_timeseries.cpp`,
a section after `RollingStatsWindow`'s, sharing its helpers, with a `TrackedSum` beside its `Tracked`:

| Test | Asserts |
|---|---|
| `RollingSumWindow.AWindowOfZerosReadsZero` | window 4: 1 to 8 samples of 0.1, 0.2, 0.3, …, then 12 zeros, so the zeros begin at every point of the window's turnover: from the push that leaves only zeros, `sum()` is exactly 0 at every push |
| `RollingSumWindow.NonNegativeSamplesNeverGiveANegativeSum` | the third case of "Problem", 2,000 runs: `sum()` is at least 0 at every push, and exactly 0 at each run's last |
| `RollingSumWindow.ASpikeLeavesNoTraceOnceItHasLeft` | window 8, 1e16 and then 1, 2, …, 40: once 1e16 has left, `sum()` is the window's sum, computed in the test, exactly (sums of small integers are exact) |
| `RollingSumWindow.ANonFiniteSampleCountsOnlyWhileInTheWindow` | window 8, the integers 1 to 60 with a NaN at 6 and an infinity at 31: `sum()` is not finite while either is in the window, and from the push that evicts it, it is exactly the window's sum |
| `RollingSumWindow.HistoryLeavesNoTrace` | window 64: one node takes 10,000 samples from [0, 10⁶), then it and a fresh node take the same 64 on a 2⁻²⁰ grid in [0, 1): the two sums are equal, and equal to the window's sum, which a double holds exactly |
| `RollingSumWindow.MatchesTheRunningSumUntilTheWindowFills` | window 64, 64 samples from [−500, 500): `sum()` equals 0.0 + x₁ + … + xₙ, computed in the test, exactly, at each push |

In `tests/test_dag_state_store.cpp`:

| Test | Asserts |
|---|---|
| `NodeStateTests.RollingSumRestoredContinuesTheOriginal` | window 64, samples from [0, 1) with every bit of the significand drawn (splitmix64), so that sums round; saved after 40, 1,000 and 1,024 pushes (before the first flip, mid-front, and with the front just run out), restored into a fresh node; then both take the same 1,000 samples: `sum()` agrees exactly on restore and at every push (D1) |
| `NodeStateTests.RollingSumRefusesASnapshotOfALargerWindow` | snapshots of windows 5 and 8, restored into a node of the same name with a window of 4, throw `std::runtime_error` naming the node, the snapshot's length and the window (D2) |

In `tests/test_json_state_store.cpp`:

| Test | Asserts |
|---|---|
| `JsonStoreTests.RollingSumRestoresASnapshotWhoseSumCarriesAResidue` | a snapshot file written in the test with what v1.4.0 saves after push 6 of the first case (`buf` four zeros, `sum` `2.7755575615628914e-17`, `sinceRecompute` 2) restores; `sum()` reads the saved sum, and one more zero makes it exactly 0 |
| `JsonStoreTests.RollingSumSnapshotHoldsItsThreeKeys` | the file a save writes holds, for the node, the keys `buf`, `sum` and `sinceRecompute`, and no other (D1) |

`RollingSumNodeTests.PeriodicRecomputeRecoversFromCatastrophicCancellation` becomes
`RecoversFromCatastrophicCancellation`, and its comment and its section's say what the node does after this step;
its body does not change.

The tests run first against the headers as they are. Then the two stacks go in: `RollingSumNodeState`'s members, the
front sized in the constructor, the eviction, the flip, the save of the back's count, and the restore's check and
rebuild.

The `chain` row of `bench_hot_path --invariants` changes its checksum, from `69780.955311892729` to
`69780.955311892758`, measured on the prototype; its callbacks (415725) and allocations (0) do not change. Its
`drift` output is a `RollingSumNode` of 64, whose sums differ from v1.4.0's in the last bits once its window has
turned over. `benchmarks/expected_invariants.txt` is regenerated in this commit, and its message says why. The node
adds and never multiplies, and the target builds with `-ffp-contract=off`, so the figure is the same on every
platform; CI's Linux leg checks it.

Hand-made changes, each on a scratch copy of `include/` with the repo's three test `.cpp` files compiled against it,
and each of the ten new tests run alone under a 10 s watchdog, with a control that changes nothing. The fails column
is what the prototype's tests read:

| Change | Fails |
|---|---|
| none (the control) | none |
| `doCompute()`, the save and the restore as v1.4.0 writes them | `AWindowOfZerosReadsZero`, `NonNegativeSamplesNeverGiveANegativeSum`, `ASpikeLeavesNoTraceOnceItHasLeft`, `ANonFiniteSampleCountsOnlyWhileInTheWindow`, `HistoryLeavesNoTrace`, `RollingSumRefusesASnapshotOfALargerWindow`, `RollingSumRestoresASnapshotWhoseSumCarriesAResidue` |
| the flip leaves `backSum` as it was | the first five of those, and `RollingSumRestoredContinuesTheOriginal` |
| a restore that puts every sample in the back, as `RollingStats`' does (D1's alternative) | `RollingSumRestoredContinuesTheOriginal`, saved after 1,000 |
| a restore that puts every sample in the front | `RollingSumRestoredContinuesTheOriginal`, saved after 40 |
| `sinceRecompute` saved and restored as `backCount` | `RollingSumSnapshotHoldsItsThreeKeys` and `RollingSumRestoresASnapshotWhoseSumCarriesAResidue` |
| the restore without its length check | `RollingSumRefusesASnapshotOfALargerWindow` |

**Done when:** against the unfixed headers the seven tests in the second row fail and the other three pass; with the
fix all ten pass and no other test changes its result; each hand-made change fails exactly the tests in its row, and
the control none; the disassembly of `bench_hot_path`'s `StatefulNodeBase<RollingSumNode, …>::eval` calls
`RollingSumNode::flip` and does not reach `RingBuffer<double>::throwEmpty`; `bench_hot_path --invariants` matches the
regenerated file, which differs from the old one in the `chain` row's checksum alone.

Commit: `fix: compute RollingSumNode from the window's samples alone, with two stacks`.

### Step 2 — The comments

- `RollingSumNode`'s class comment says what the node computes and what that gives (the five points under "The
  fix"), what it costs (O(1) amortised, a pass over the window once per `window` pushes, 16 bytes per slot), and how
  a snapshot restores (D1, D2). The "Drift control" paragraph goes. The catalogue line at the top of
  `dag_timeseries.hpp` ("maintained incrementally") says the same in a line, as `RollingStats`' does.
- The members of `RollingSumNodeState` and `flip()` say what each holds or does, at the declaration. The comment
  over the eviction names `pop_front()` where it names `front()`, and says why the flip is out of line.
- The comment over `RollingSumNode::Step` says the step works from the result "whether the update added the sample
  to a running total or re-summed the window": it says instead that it works from the sum the node holds.
- `RollingCycleWindow`'s comment in `dag_engine.hpp` says an integral total, "unlike RollingSumNode's double sum",
  "needs no periodic re-sum to bound drift": it says instead that an integral total subtracts a departed duration
  exactly, where a double one would keep its rounding, which `RollingSumNode` avoids by never subtracting.
- `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: none describes the arithmetic.

**Done when:** each comment states what is true after Step 1, and `test_comment_refs` passes.

Commit: `docs: say what RollingSumNode's two stacks compute and cost`.

### Step 3 — Close

The plan gets its Outcome and its Status, and is pushed with Steps 1 and 2: once, `git fetch` first, never forced.
CI is not waited for, and a run is looked at only once it has finished. After the push: the GCC 13.3 build and
`ctest` in `ubuntu-dev`; the round-robin update and the `chain` row timed again against v1.4.0's headers. Their
results go in a closing comment on flywheel-dag#86, which is then closed by hand.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** This is a fix on `main` after v1.4.0, and a tag is a separate call. Its notes say that the sums
  differ from v1.4.0's in the last bits once a window has turned over, that a NaN no longer outlives its window, and
  that a snapshot of more samples than the window is refused.
- **flywheel-dag#88,** the same refusal for `RollingStats`, `DelayNode`, `RollingMinMaxNode` and `WindowNode`.
- **The same eviction order and out-of-line flip in `RollingStats`.** Measured on a scratch copy, it gains nothing
  there: 29.4 / 30.3 / 30.9 ns per update at windows 8 / 64 / 1000 either way, within 0.5 ns.

## Self-review — risks and assumptions

- **A change in the last bits.** Once a window has turned over, the sums differ from v1.4.0's in the last bits, as
  any fix must: v1.4.0's carry the residue. The node's other suites pass unchanged against the prototype. The `chain`
  row's checksum changes, and the file is regenerated for that reason alone.
- **A NaN no longer outlives its window.** A caller who relied on a NaN sum as a latch sees it clear. Step 2's
  comments say so.
- **The refusal is new behaviour** (D2), for a snapshot that v1.4.0 restored only to fail at the next `eval()`, or
  failed to restore with an error that named no node.
- **The pass is the re-sum's pause, a little longer:** 0.57 ms once per 10⁶ pushes at a window of 10⁶, where the
  re-sum took 0.55.
- **Memory.** 8 bytes per window slot more. A window too large to hold still throws from `make()` what an
  allocation throws: the buffer is sized first, so the `SIZE_MAX − 1` test still sees the buffer's
  `std::length_error`.
- **`[[gnu::noinline]]`** is GCC's and Clang's spelling, which the engine already uses (`dag.hpp`,
  `dag_reduce.hpp`); the build supports no other compiler.
- **Other compilers.** The node only adds, so no fused multiply-add can change a value, and every exact property in
  the tests holds under any IEEE-conforming compiler. Step 3 runs the suites under GCC 13.3.
- **The measurements are one machine's,** an M4 Pro with Apple clang 21, timed with one layout per binary; the
  benchmark's noise is about 1%, so the `chain` row's figure is not a cost, and the round-robin ones are.
- **Assumptions:** `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is
  up.

## Progress

| Step | Status | Notes |
|---|---|---|
| 0 — Approval | Done | Approved 2026-12-08 as written. flywheel-dag#86 and flywheel-dag#88 link this file. |
| 1 — The two stacks, tests first | Done | `0fd1172`. Seven of the ten new tests red on the unfixed headers, all ten green with the fix. The seven hand-made changes and an eighth each killed, the control none; one killed a test more than predicted (the Outcome says why). ctest 153 of 153, no warnings, invariants match the regenerated file. |
| 2 — The comments | Done | `4447724`. The comments the step lists. ctest 153 of 153, no warnings. |
| 3 — Close | Done | `027f6c4`, pushed with the three before it. GCC 13.3 then rejected the flip's attribute: `7c65d0e` and `97a3047` went in a second push (the Outcome says why), and the post-push timings in a third. flywheel-dag#86 is closed by hand after it. |

## Outcome

Fixed on `main`, not released. flywheel-dag#86 is closed by hand after the push, with a comment that links this file.

| Commit | Step | What |
|---|---|---|
| `db32828`, `eab2ffe` | 0 | the plan, and its approval |
| `0fd1172` | 1 | the two stacks and the ten tests |
| `4447724` | 2 | the comments |
| `027f6c4` | 3 | this Outcome |
| `7c65d0e` | 3 | the flip's attribute on its definition, for GCC |
| `97a3047` | 3 | the record of the GCC break |
| this commit | 3 | the post-push timings, and the inline flip's cost in the eviction's comment |

**Step 1, red first.** Against the unfixed headers seven of the ten new tests failed, at the figures under "Problem":

| Test | Failed with |
|---|---|
| `AWindowOfZerosReadsZero` | `2.7755575615628914e-17` after 0.1, 0.2 and four zeros |
| `NonNegativeSamplesNeverGiveANegativeSum` | 977 pushes with a negative sum, each the last of its run, and 1,911 of the 2,000 runs not 0 at the end: 977 negative and 934 positive, as the issue measured |
| `ASpikeLeavesNoTraceOnceItHasLeft` | 32 for the window's 36, at the first push with 1e16 gone |
| `ANonFiniteSampleCountsOnlyWhileInTheWindow` | NaN for the window's 84 at push 14, which evicts the NaN |
| `HistoryLeavesNoTrace` | `26.871367455314612` where the fresh node and the window read `26.871367454528809`, 7.9e-10 off |
| `RollingSumRefusesASnapshotOfALargerWindow` | the snapshot of 5 restored, leaving the sum 90 and 5 samples in a window of 4, and the next `eval()` threw the ring buffer's `std::logic_error`; the snapshot of 8 threw that error from the restore |
| `RollingSumRestoresASnapshotWhoseSumCarriesAResidue` | `2.7755575615628914e-17` after one more zero |

`MatchesTheRunningSumUntilTheWindowFills`, `RollingSumRestoredContinuesTheOriginal` and
`RollingSumSnapshotHoldsItsThreeKeys` passed. With the fix all ten pass, and every other test passes as before.

**The hand-made changes.** Each on a scratch copy of `include/`, the three test files compiled against it, and each of
the ten tests run alone under a 10 s watchdog:

| Change | Failed |
|---|---|
| none (the control) | none |
| `doCompute()`, the save and the restore as v1.4.0 writes them | the seven above, as predicted |
| the flip leaves `backSum` as it was | the five `RollingSumWindow` tests predicted, `RollingSumRestoredContinuesTheOriginal`, and `RollingSumRefusesASnapshotOfALargerWindow` |
| a restore that puts every sample in the back, as `RollingStats`' does (D1's alternative) | `RollingSumRestoredContinuesTheOriginal`, saved after 1,000, at push 1,001 |
| a restore that puts every sample in the front | `RollingSumRestoredContinuesTheOriginal`, saved after 40, at push 41 |
| `sinceRecompute` saved and restored as `backCount` | `RollingSumSnapshotHoldsItsThreeKeys` and `RollingSumRestoresASnapshotWhoseSumCarriesAResidue` |
| the restore without its length check | `RollingSumRefusesASnapshotOfALargerWindow` |
| the length check after the buffer is cleared (not in the plan) | `RollingSumRefusesASnapshotOfALargerWindow` |

Every change is killed. The third row killed one test more than the plan predicted, and the last row is new, for one
reason: `RollingSumRefusesASnapshotOfALargerWindow` also holds D2's "changes nothing". After the refused restore the
node must still hold its three samples and go on from them, through an eviction that flips. A flip that keeps
`backSum` reads 24 there for 14; a check after the buffer is cleared leaves the node empty.

**The machine code.** `bench_hot_path`'s `StatefulNodeBase<RollingSumNode, …>::eval` is 122 instructions, as the
prototype's was, where v1.4.0's is 204. It calls `RollingSumNode::flip`, and does not reach
`RingBuffer<double>::throwEmpty`; `RingBuffer<double>::push_back` is a call in both. With the flip inline, `eval` is 91
instructions and calls `doCompute()` out of line, with the flip in it.

**The gates, on Apple clang 21 and CMake 4.4.5 here.** Configure with `-Werror=author -Werror=deprecated` reported no
diagnostic, each build printed no warning, and ctest passed 153 of 153 after Steps 1 and 2, with the 55 clang-tidy
tests among them. `bench_hot_path --invariants` matches the regenerated `benchmarks/expected_invariants.txt`, which
differs from the old one in the `chain` row's checksum alone: `69780.955311892758`, as the prototype predicted.

**Where the work differs from the approved plan.**

- `RecoversFromCatastrophicCancellation`'s failure message named the periodic re-sum, and changed with its comment.
  The rest of its body did not.
- Two test comments the plan did not list named the re-sum, in `test_aad_timeseries.cpp` and
  `test_dag_reduce_timeseries.cpp`. Step 1 rewrote them, with the test comments it lists.
- `RollingSumRefusesASnapshotOfALargerWindow` also holds D2's "changes nothing", so one hand-made change killed it
  beyond its row, and an eighth change tests it.
- The restore reads every key before it changes anything, so a snapshot that lacks a key leaves the node as it was,
  as a longer one does.
- Step 1 commented the state's new members, the flip and the restore as it wrote them, and named `pop_front()` in the
  eviction's comment; Step 2 completed them. The flip's declaration also says why it is out of line.
- **GCC 13.3 rejected the flip's attribute, after the push.** Step 1 put `[[gnu::noinline]]` on the declaration of
  `flip()` in the class, with the `inline` definition in the `.inl`. GCC's `-Wattributes` refuses an inline
  declaration that follows a noinline one, an error under `-Werror`; Apple clang accepts it, so the Mac's gates
  passed. The GCC build ran after the push, as Step 3 had it, so `027f6c4` broke `main` for GCC, the Linux legs of CI
  included. `7c65d0e` puts the attribute on the definition, after a plain declaration, which GCC 13.3 and Clang 18
  accept and keep as a call: `eval` is the same 122 instructions and calls the flip. The engine's other
  `[[gnu::noinline]]` functions are defined in their classes, which is why none had met this; the self-review's line
  on the attribute missed it. The plan should have run the GCC build before the push.

**CI and the rest.** Pushed at `027f6c4`, `git fetch` first and not forced, and the runs are not waited for. `7c65d0e`
and this record went in a second push, once GCC 13.3 in `ubuntu-dev` built and passed: the configure with
`-Werror=author -Werror=deprecated` reported no diagnostic, the build (26 objects, every one that includes a changed
header) printed no warning, and ctest passed 153 of 153. The timings against v1.4.0's headers follow, here and in the
closing comment on flywheel-dag#86.

**After the push.** Timed in one session on the M4 Pro with Apple clang 21, each binary built from one header set
against the same harness or benchmark source.

- The node in isolation, as under "What it costs": 16 nodes over 16 inputs, updated round-robin, the median of 9 runs
  of each binary in rotation. Against v1.4.0's 25.90 / 25.98 / 26.61 ns per update at windows 8 / 64 / 1000, the two
  stacks read 25.87 / 26.23 / 26.61, so −0.03 / +0.25 / 0.00 ns, where the prototype read +0.1–0.2 / +0.5–0.7 /
  +0.9. With the flip inline they read 28.51 / 28.67 / 28.68: 2.1 to 2.6 ns more than out of line, where the
  prototype's inline flip cost 0.8 to 1.2 ns more. `eval` then calls `doCompute()` out of line, with the flip in it.
  The eviction's comment said "about 1 ns", and gives the range of the two sessions in this commit.
- The `chain` row, 15 runs of each binary in rotation: −0.07% for the two stacks and +0.82% with the flip inline,
  against −1.16% to +0.99% for the rows that do not use the node. Unmeasured at that resolution, as the plan
  expected.
