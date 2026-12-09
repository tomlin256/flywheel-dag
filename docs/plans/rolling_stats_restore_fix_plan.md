# A Restored RollingStats Takes Its Back from the Snapshot

**Status: Done (2026-12-09), not released.** Approved as written, so D1 stood at its default. The Outcome says what
was seen.

Closes [flywheel-dag#90](https://github.com/tomlin256/flywheel-dag/issues/90).

## Problem

The `tsan` job of the Sanitizers workflow has failed every night since `RollingStatsRestoredContinuesTheOriginal`
came in with flywheel-dag#85 (`820fa98`): three runs at `db32828` and one at `4b19bae`, the same way each time. Saved
after 40 samples into a window of 64 and restored into a fresh node, the restored node's `stddev()` is one ulp above
the original's at push 42 (`0.29148638307542751` against `0.29148638307542746`), and `mean()` is equal. `asan` passes
in the same runs, and so does CI's `relwithdebinfo-linux-x86_64`.

The test holds what `RollingStats`' class comment promises: restored before its window first fills, a node continues
to the bit as the one saved would. In the `tsan` tree it does not.

## Cause

- **CI's x86-64 GCC fuses multiply-adds.** `ubuntu-latest` is Ubuntu 26.04, and its x86-64 image takes packages from
  Ubuntu's `amd64v3` architecture variant (actions/runner-images, `images/ubuntu/scripts/build/install-git.sh`, works
  around a PPA's `amd64v3` index). That variant's GCC prints the same `c++ (Ubuntu 15.2.0-16ubuntu1) 15.2.0` as the
  baseline package's, and targets `-march=x86-64-v3`, FMA included. Measured in an amd64 `ubuntu:26.04` container:
  the image's own `g++` reports `-march=x86-64` and `-mfma [disabled]`; with `APT::Architecture-Variants "amd64v3"`
  set and `g++` installed again, `-march=x86-64-v3`, `-mfma [enabled]` and `__FMA__` defined. GCC's default
  `-ffp-contract=fast` then fuses `a * b + c` wherever its passes find the pattern.
- **The back's M2 is computed by two copies of one update.** `pushBack()`'s `backM2 += delta * (x − backMean)` runs
  inlined in the push path, on every sample, and inlined in `doRestoreState()`'s loop, which rebuilds the back from the
  snapshot's samples. GCC decides the fusion in each copy on its own. `test_dag_state_store.cpp` compiled as CI
  compiles it (GCC 15.2.0, `-O2 -g -DNDEBUG -std=gnu++23`, `-march=x86-64-v3`), and disassembled:

  | Tree | The push path's M2 update | The restore loop's | The test |
  |---|---|---|---|
  | `tsan` | fused (`vfmadd213sd`) | not fused | fails in CI |
  | `asan` | fused | fused | passes |
  | `relwithdebinfo` | not fused: its add and the mean's are one `vaddpd` | not fused | passes |

- **CI's figures are those two roundings.** The test's samples through Welford's update with M2 fused at every push
  give `0.29148638307542746` at push 42, the original's figure; unfused for the 40 samples the restore rebuilds and
  fused after, `0.29148638307542751`, the restored node's. Both agree at push 41, as in CI.
- **Reproduced.** CI's `tsan-linux-x86_64` tree of `test_dag_state_store` and `test_json_state_store`, built in an
  amd64 `ubuntu:26.04` container with the `amd64v3` variant's GCC 15.2.0 (Docker Desktop's emulation), and run with
  the instrumented objects linked against a stub runtime (the real one cannot map its shadow memory under emulation):
  at `HEAD` `RollingStatsRestoredContinuesTheOriginal` fails with CI's message, to the digit, and the other 43 tests
  of the two suites pass.

The arm64 trees round the two copies alike, and baseline x86-64 can fuse neither, so the test passes on the Mac, in
`ubuntu-dev`, and in the x86-64 runs the issue lists.

## The fix: the back takes the saved stats

Until the window first fills nothing is evicted, the front is empty, and the push publishes the back's mean and M2 as
they are (`s.mean = s.backMean; s.M2 = s.backM2;`). So a snapshot taken then holds the back's mean and M2 to the bit,
and `restoreState()` can set the back from them, where it now recomputes them: its count is the snapshot's number of
samples, its mean and M2 the saved `mean` and `M2`. The restore then computes nothing, so no build can round it
another way, and a node restored before its window first fills continues the one saved, in every build.

A snapshot of a full window is the other case. Its next sample finds the front empty and flips the window into the
front, which empties the back, so what the restore leaves in the back is never read: that case does not change.

- `RollingStats::doRestoreState()` loses its loop over the samples.
- The snapshot's keys do not change, so a snapshot that any version since v1.4.0 saves restores in any other.
- Nothing else changes: the push, the flip, `pushBack()`, the stats a node publishes, `bench_hot_path --invariants`.

The prototype of the fix, in the reproduction above: the two suites pass, 26 of 26 and 18 of 18, and
`StatefulNodeBase<RollingStats, …>::eval` in the `tsan` object disassembles the same as at `HEAD`.

## What it costs

Nothing on the hot path: the edit is in `doRestoreState()` alone, and Step 1 shows `eval()` and `push()` the same
machine code in `bench_hot_path` before and after. The restore makes one pass fewer over the snapshot.

## Decisions to confirm

My default; edit it before approving.

- **D1. The back takes the saved stats.** The issue's first way, one compiled sequence, means `pushBack()` out of line
  (`[[gnu::noinline]]`), so that the push and the restore call one body: a call on every update, where Apple clang
  inlines `pushBack()` into `push()` and GCC the whole update into `eval()`. Timed on the Mac against `HEAD`'s headers,
  with a second copy of them as the control, in `bench_hot_path`'s `chain` row, which holds a `RollingStats` of 64, at
  16 alignments: with each row run once, +0.53% (1.4 ns of 268; +0.12% to +0.76%, slower at 16 of 16 and beyond the
  control at 15), where the control read −0.01% (−0.20% to +0.38%); in rotation, +0.97% (slower at 14 of 16), the
  control +0.07%. `idle-queues`, which holds no `RollingStats`, moved by at most 0.15% at any alignment. An explicit
  `std::fma` in `pushBack()` wherever the target has one would round every copy alike at no cost, but it overrides a
  consumer's `-ffp-contract=off`: `bench_hot_path` builds with it so that its figures are the same on every platform,
  and would get the update fused where the target has FMA and unfused where it does not. The issue's second way,
  "within rounding", gives up a promise that a design keeps for nothing.
  What D1 changes beyond the fix: a snapshot of fewer samples than the window now continues from its stats as saved,
  where today the next sample recomputes them from the samples. That differs only for a snapshot whose stats are
  not its samples' to within rounding, which only v1.4.0 saves (its stats kept the rounding of samples that had left
  the window), and only when it is restored into a larger window than it was saved from, since a full window flips at
  its next sample. Such a node reads v1.4.0's residue until its window fills, where `main` drops it at the next sample
  and v1.4.0 keeps it for good. The designs that drop it too are the out-of-line `pushBack()` above and a seventh key,
  the front's size, which flywheel-dag#85's D2 declined.

## Steps

Every commit subject is scoped to flywheel-dag#90 in the repo's `type(#N): …` form; the subjects below omit the scope.
Step 1 ends with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with `-Werror` (the
default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

### Step 0 — Approval

The plan is committed as Proposed and pushed with the work, once approved. A comment on flywheel-dag#90 gives its path.

**Done when:** `git status` is clean on that commit and the issue carries the path.

Commit: `docs: add plan for restoring RollingStats' back from the snapshot`.

### Step 1 — The fix, tests first

In `tests/test_json_state_store.cpp`, beside the snapshot written by hand that is already there:

| Test | Asserts |
|---|---|
| `JsonStoreTests.RollingStatsRestoredBeforeItsWindowFillsContinuesItsStats` | a snapshot file written in the test holds the samples 1, 2 and 3 with the mean 2 and the M2 2.5, where Welford's M2 over them is 2: stats that this build would not compute from the samples, as a build that rounds otherwise could save, exaggerated so that every value is exact. Restored into a node of window 8, fresh, and into one that has taken 20 samples of its own and so holds a front, one more sample, 6, gives `mean()` 3 and `variance()` 14.5 / 3, Welford's update of the saved stats, where a back recomputed from the samples gives 14 / 3 |

`NodeStateTests.RollingStatsRestoredContinuesTheOriginal` keeps its body, and its comment says why the two agree
to the bit before the window fills. The comment over `RollingStatsRestoresASnapshotWithoutTheFrontAndBack` says
what the restore does with a snapshot's stats.

The test runs first against the headers as they are, and fails at 14 / 3. Then the fix goes in, with the comments it
makes false: the snapshot paragraph of `RollingStats`' class comment (`dag_timeseries.hpp`), the back's members in
`RollingStatsState`, and the comment in `doRestoreState()`.

Hand-made changes, each on a scratch copy of `include/` with the two suites compiled against it, each `RollingStats`
test of the two run alone under a 10 s watchdog, with a control that changes nothing:

| Change | Fails |
|---|---|
| none (the control) | none |
| the restore as `HEAD` has it: the back recomputed from the samples | the new test |
| the back takes the saved mean, and its M2 is recomputed from the samples | the new test |
| the back's count left at 0 | the new test, and `RollingStatsRestoredContinuesTheOriginal` saved after 40, at push 41 |
| the front not emptied by the restore | the new test, restored into the node with a front |

`RollingStatsRestoredContinuesTheOriginal` passes under the first two on the Mac, where both copies of the update
round alike: the emulated build is the check that it fails without the fix. That build, the reproduction above with
the repo's headers and tests in place of the prototype, fails it at `HEAD` and passes the two suites with the fix.

**Done when:** the new test fails against the unfixed headers and passes with the fix, and no other test changes its
result; each hand-made change fails exactly the tests in its row, and the control none; the emulated `tsan` build
passes both suites; the disassembly of `bench_hot_path`'s `StatefulNodeBase<RollingStats, …>::eval` and
`RollingStats::push`, normalised for addresses, is the same before and after; `bench_hot_path --invariants` matches
`benchmarks/expected_invariants.txt`.

Commit: `fix: restore RollingStats' back from the snapshot's stats, not by recomputing them`.

### Step 2 — Close

The GCC 13.3 build and `ctest` in `ubuntu-dev` run before the push. The plan gets its Outcome and its Status, and is
pushed with Steps 0 and 1: once, `git fetch` first, never forced. CI is not waited for, and a run is looked at only
once it has finished; the next nightly Sanitizers run gives the `tsan` leg's verdict. A closing comment on
flywheel-dag#90 says what was seen, and the issue is closed by hand.

Commit: `docs: record the outcome`.

## Not in this plan

- **flywheel-dag#88,** a snapshot of more samples than the window, for `RollingStats` and three other nodes.
- **What CI builds for.** No CI leg builds baseline x86-64 any more, where nothing can fuse, and the Tool versions
  steps do not show the target: filed as flywheel-dag#92.
- **A release.** Its notes would say that a snapshot of fewer samples than the window continues from its stats as
  saved.

## Self-review — risks and assumptions

- **D1's trade-off,** above: v1.4.0's residue, in a snapshot restored into a larger window, lasts until the window
  fills.
- **A snapshot's doubles must come back exactly.** `InMemoryStateStore` keeps them; `JsonFileStateStore` writes the
  shortest form that reads back to the same double, which the JSON round-trip tests rely on already. A stat that is
  not finite does not survive a JSON file before or after this fix.
- **A snapshot whose `count` is not its number of samples** (a hand-edited one): the back's count is the number of
  samples, and the next sample sets `count` from the front and the back.
- **The reproduction is emulated.** x86-64 code under Docker Desktop's emulation, with a stub for ThreadSanitizer's
  runtime, is not the runner's CPU and runtime. It is evidence because it gives CI's figures to the digit, and the
  arithmetic it checks is IEEE double's, which the emulation does not change.
- **CI's verdict comes later,** from the first nightly Sanitizers run after the push.
- **Assumptions:** `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is
  up; Docker Desktop runs amd64 containers.

## Progress

| Step | Status | Notes |
|---|---|---|
| 0 — Approval | Done | Approved 2026-12-09 as written. flywheel-dag#90 links this file. |
| 1 — The fix, tests first | Done | The new test red on the unfixed headers, at 14 / 3 for both nodes, and green with the fix. The four hand-made changes each killed it and the control nothing; the back's count at 0 killed a test more than its row first said, since a back of no samples also breaks the continuation that `RollingStatsRestoredContinuesTheOriginal` holds (its row now says so). The emulated `tsan` build: 26 of 26 and 19 of 19. `bench_hot_path`: `eval` and `push` (with `flip` and `pushBack` inlined) the same machine code, `doRestoreState` 125 lines to 108, invariants match. ctest 153 of 153 with clang-tidy, no warnings. |
| 2 — Close | Done | This commit, pushed with the two before it. GCC 13.3 in `ubuntu-dev` before the push: no warnings, ctest 153 of 153. flywheel-dag#90 is closed by hand after it. |

## Outcome

Fixed on `main`, not released. flywheel-dag#90 is closed by hand after the push, with a comment that links this file.
The `tsan` leg's verdict comes from the first nightly Sanitizers run after the push.

| Commit | Step | What |
|---|---|---|
| `0d9d04a` | 0 | the plan, with the out-of-line `pushBack()` timed |
| `1262a1b` | 1 | the fix, the new test and the comments |
| this commit | 2 | this Outcome |

**Step 1, red first.** Against the unfixed headers `RollingStatsRestoredBeforeItsWindowFillsContinuesItsStats`
failed at `variance()`, `4.666666666666667` (14 / 3) where it expects `4.833333333333333` (14.5 / 3), for the fresh
node and for the node with a front; `count()` and `mean()` passed. With the fix it passes, and every other test passes
as before.

**The hand-made changes.** Each on a scratch copy of `include/`, the two suites compiled against it, and each of their
six `RollingStats` tests run alone under a 10 s watchdog:

| Change | Failed |
|---|---|
| none (the control) | none |
| the restore as `HEAD` had it: the back recomputed from the samples | the new test, at 14 / 3 for both nodes |
| the back takes the saved mean, and its M2 is recomputed from the samples | the new test, at 14 / 3 for both nodes |
| the back's count left at 0 | the new test (`count()` 1 and `mean()` 6, for both nodes), and `RollingStatsRestoredContinuesTheOriginal` saved after 40, at push 41 |
| the front not emptied by the restore | the new test, for the node with a front only (`count()` 8, `mean()` 58.75) |

The plan's row for the back's count at 0 named the new test alone. A back of no samples breaks every restore of fewer
samples than the window, the in-memory one that `RollingStatsRestoredContinuesTheOriginal` saves after 40 included,
so that test failing too is the mutant doing what it should; the row now says so.

**The emulated CI build.** CI's `tsan-linux-x86_64` tree of the two suites, built with the `amd64v3` variant's GCC
15.2.0 (`-march=x86-64-v3`, `-mfma` enabled) in an amd64 `ubuntu:26.04` under Docker Desktop's emulation, and run
with the instrumented objects linked against a stub runtime. At `HEAD` (`5588f91`),
`RollingStatsRestoredContinuesTheOriginal` failed with CI's message, `0.29148638307542751` against
`0.29148638307542746`, saved after 40, at push 42, and the other 43 tests passed. With `1262a1b`'s headers and tests:
26 of 26 and 19 of 19.

**The hot path.** `bench_hot_path` on the Mac, before and after: `StatefulNodeBase<RollingStats, …>::eval` and
`RollingStats::push`, into which Apple clang inlines `flip()` and `pushBack()`, are the same machine code, normalised
for addresses; `doRestoreState()` went from 125 lines to 108. `--invariants` matches
`benchmarks/expected_invariants.txt`.

**The gates.** `relwithdebinfo-macos-arm64`, configured with `-Werror=author -Werror=deprecated`: built with no
warnings, ctest 153 of 153, the clang-tidy tests among them. GCC 13.3 in `ubuntu-dev`, `relwithdebinfo-linux-arm64`
with the same flags, before the push: built with no warnings (20 objects), ctest 153 of 153.

**Filed.** flywheel-dag#92: no CI leg builds baseline x86-64, and the Tool versions steps do not show the target.
