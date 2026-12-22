# Release the Additions Since v1.5.0 as v1.6.0

**Status: Done (2026-12-21).** Approved as written, so D1 to D3 stood. Released as v1.6.0; the Outcome has what was seen.

Closes [flywheel-dag#135](https://github.com/tomlin256/flywheel-dag/issues/135).

The procedure is `docs/releasing.md`; this plan holds what is particular to this release.

## Scope

Measured at `80ce9dc`, the tip of `main`, against `v1.5.0`: 12 commits, 11 of them besides the merge, 11 files under
`include/` (+526 −25).

| Issue | What | Commits |
|---|---|---|
| [flywheel-dag#81](https://github.com/tomlin256/flywheel-dag/issues/81) (closed) | Temporal tangents: derivatives through a stateful node's state, carried over time | the plan, the feature, two fixes and a lint fix (merged as pull request 130) |
| [flywheel-dag#79](https://github.com/tomlin256/flywheel-dag/issues/79) (closed) | An idle `AsyncQueue::flush()` takes no lock, and the arrival path is kept out of line | the plan, its approval, the change, a comment rewrite, the outcome |
| [flywheel-dag#132](https://github.com/tomlin256/flywheel-dag/issues/132) (closed) | The v1.5.0 release's own outcome | docs only |

### What a consumer sees

- **New public names:** `aad::TemporalTangentNode` (`make(name, roots, seeds)`) and `aad::TemporalTangentNodePtr`
  (`dag_aad.hpp`); `IEvaluationObserver` and the public member `EvalContext::observer` (`dag.hpp`); a non-const
  `OutlierGateNode::stats()` beside the const one (`dag_timeseries.hpp`).
- **Protected, for a node of your own:** `NodeBase::evaluationFinished(ctx)`, which tells the context's observer, if
  any, that the node has evaluated.
- **Layout:** `EvalContext` gains one pointer, and `AsyncQueue` a private `std::atomic<bool>`. Both are source-compatible.
- **Behaviour:** an idle `AsyncQueue::flush()` reads one atomic and returns, where it took the mutex; nothing a caller
  observes changes beyond the time.

### Not covered (open)

[flywheel-dag#82](https://github.com/tomlin256/flywheel-dag/issues/82),
[flywheel-dag#133](https://github.com/tomlin256/flywheel-dag/issues/133) (`AsyncQueue::make(name, 0)`; low priority),
[flywheel-dag#134](https://github.com/tomlin256/flywheel-dag/issues/134).

## Decisions to confirm

- **D1. The number is 1.6.0.** Rob chose it over 1.5.1 on 2026-12-21: flywheel-dag#81 adds public names, which
  `docs/releasing.md` makes a minor. The two layout changes are source-compatible, as the four in v1.4.0 were.
- **D2. flywheel-dag#133 stays out of the release.** It is a low-priority bug no test or shipped size reaches, and its
  fix is a design choice (refuse 0, or a queue that drops every value) for its own plan.
- **D3. One push** for the plan, its approval and the release commit, then the tag and the release. A second push
  carries the Outcome once the release commit's `CI` run has finished.

## Steps

Every commit subject is scoped to flywheel-dag#135 in the repo's `type(#N): …` form.

### Step 0 — Approval

The plan is committed as Proposed, locally, and not pushed.

**Done when:** `git status` is clean on that commit, and flywheel-dag#135 carries the plan's path.

### Step 1 — Version

Set 1.6.0 in the three places `docs/releasing.md` names (`CMakeLists.txt` twice, `README.md` once). Check README and
the headers' comments for a mention of a version that should move with it.

**Tests:** none new: `test_package_version` derives its table from `PROJECT_VERSION`.

**Done when:** `git grep -n '1\.5\.0'` outside `docs/plans/` finds nothing that names the current release.

### Step 2 — Gate

On the tree as committed (the release commit, made locally and not yet pushed), on the Mac and in `ubuntu-dev`:
configure with `-Werror=author -Werror=deprecated -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy`, build, `ctest --preset …`,
and `bench_hot_path --invariants` diffed against `benchmarks/expected_invariants.txt`. The header changes are built with
GCC 13.3 in the container as well as with GCC 15.

Then the consumer check: a downstream build against a copy of the release commit, with a baseline at v1.5.0. Its result
goes in chat, never in this repository.

**Done when:** every build is clean, every `ctest` run passes including the `clang_tidy_` tests, the invariants diff
is empty, and the consumer check has no red that the baseline lacks.

### Step 3 — Commit, tag, release

The release commit, `build: release v1.6.0` scoped to the issue, whose body gives the scope, the access of each change and the gate's
results. The release notes (lead paragraph, Added, Changed, Not covered, Tests, Not changed) and the commit messages
pass the leak audit. Push once, then the annotated tag, then `gh release create v1.6.0 --verify-tag --latest`.

**Done when:** `gh release list` shows v1.6.0 as Latest and not a draft.

### Step 4 — CI and Outcome

Read the release commit's `CI` and `clang-tidy` runs once they have finished, and the last `Sanitizers` run on `main`.
Then the Status and an Outcome here in a docs commit, pushed, and flywheel-dag#135 closed by hand.

**Done when:** the Outcome is pushed and flywheel-dag#135 is closed.

## Self-review

- **CI has not run on `80ce9dc`.** No `CI` or `clang-tidy` run exists for it, and the last two nightly `Sanitizers` runs
  were cancelled. The local gate in Step 2 is the release's check, as `docs/releasing.md` has it; the sanitizers are a
  gap until the next nightly run, and a failure it finds gets a patch release.
- **flywheel-dag#81 reached `main` as a pull request** and was not gated by this procedure; it is a large change to
  `dag_aad.inl`. Step 2 runs every gate on it, the GCC legs and the tidy gate included, so a failure surfaces before the
  tag; a failure there is fixed under its own issue before the release, and this plan records the delay.
- **The hot path gained an observer check** in `NodeBase` (flywheel-dag#81). The invariants row catches an allocation,
  not a slower cycle; timing it is outside this release.
- **A pushed tag is not moved.** The leak audit runs on the tree before the tag push, and quoted subjects in this plan
  carry no `#N`.

## Outcome

Released as [v1.6.0](https://github.com/tomlin256/flywheel-dag/releases/tag/v1.6.0), Latest, tagged on the release
commit (`build: release v1.6.0`), which followed the plan and its approval in one push.

| Step | What was seen |
|---|---|
| 1 | 1.6.0 in the three places; no other mention of 1.5.0 outside `docs/plans/` |
| 2 | macOS arm64, Apple clang 21, CMake 4.5.2, the strict flags and clang-tidy 23: clean, 153 of 153. Linux arm64 in `ubuntu-dev`, GCC 13.3, the same: clean, 153 of 153. GCC 15.2 on Linux arm64 (`ubuntu:26.04`), without clang-tidy: clean, 97 of 97. `bench_hot_path --invariants` equal to the file on macOS and Linux. The consumer check passed as the v1.5.0 baseline did |
| 3 | the notes and the push passed the leak audit; the release page is published |
| 4 | no `CI` or `clang-tidy` run started on the release commit, as none had on the merge before it; nothing was read |

CMake 4.5.2 reports googletest's two `include_directories` as `non-target-directive` warnings at configure, and they
do not fail `-Werror=author`.

Left for later: CI's legs (x86-64, GCC 15.2 with clang-tidy, the sanitizers) when runs start again, and the time of the
observer check that temporal tangents add to each evaluation.
