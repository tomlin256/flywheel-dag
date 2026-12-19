# Release the Fixes and Additions Since v1.4.0

**Status: Approved (2026-12-19)** as written, so D1 to D3 stood at their defaults: the number is 1.5.0.

Closes [flywheel-dag#132](https://github.com/tomlin256/flywheel-dag/issues/132) and
[flywheel-dag#131](https://github.com/tomlin256/flywheel-dag/issues/131).

## Scope

Measured at `0e88b6b`, the tip of `main`, against `v1.4.0` (`8d6db44`, 2026-11-15): 139 commits, 123 of them besides
merges, in 156 files (+23,385 −4,791), 18 of which are headers and `.inl` files under `include/` (+2,098 −343). 41
issues are closed since the tag, and the Engine contracts, Hardening and Hot-path cost milestones were closed on
2026-12-18. Two issues stay open, and the v1.4.0 notes already list both as not covered:
[flywheel-dag#81](https://github.com/tomlin256/flywheel-dag/issues/81) and
[flywheel-dag#82](https://github.com/tomlin256/flywheel-dag/issues/82).

What `main` carries, by issue (Step 2 reads each one with `gh issue view` before the notes, because the v1.4.0 notes
list flywheel-dag#80 as open and it is not):

| Area | Issues |
|---|---|
| Urgent | flywheel-dag#90 (a restored `RollingStats` is one ulp off the one saved: the nightly tsan), flywheel-dag#107 (a save or restore from another thread races a cycle) |
| Time-series nodes | flywheel-dag#85, flywheel-dag#86 (a rolling mean and a rolling sum computed from the window's samples alone), flywheel-dag#80, flywheel-dag#83 (a window of 0 and of `SIZE_MAX`), flywheel-dag#102 (a delay's window status), flywheel-dag#106 (integral differences) |
| Snapshots and restore | flywheel-dag#88, flywheel-dag#98, flywheel-dag#99, flywheel-dag#100, flywheel-dag#101, flywheel-dag#103, flywheel-dag#104, flywheel-dag#111, flywheel-dag#114, flywheel-dag#115 |
| Engine, graph and ops | flywheel-dag#28 (`Engine::checkOrphans()`), flywheel-dag#31, flywheel-dag#50, flywheel-dag#109, flywheel-dag#116, flywheel-dag#78, flywheel-dag#79 |
| Build, CI, tests, docs | flywheel-dag#77, flywheel-dag#84, flywheel-dag#87, flywheel-dag#89, flywheel-dag#92, flywheel-dag#93, flywheel-dag#95, flywheel-dag#96, flywheel-dag#97, flywheel-dag#105, flywheel-dag#108, flywheel-dag#112, flywheel-dag#113, flywheel-dag#91, flywheel-dag#94, flywheel-dag#110 |

State of `main` at `0e88b6b`: `CI` passes (run 50380817669), the nightly `Sanitizers` run passes (50470464886), and
`clang-tidy` fails on both legs (50380817706) with two findings, which is flywheel-dag#131 and Step 1.

### What a consumer sees

A first reading of the diff of the 11 `.hpp` files. Step 2 completes it with the access (`public:`, `protected:` or
`private:`) of every changed signature, and with the behaviour changes that live only in the `.inl` files.

- **New public names:** `Engine::checkOrphans()`; `dag::wire()` for a stateful node, taking its concrete
  `shared_ptr`; `dag::finishRestore()`; `IStatefulNode::publishRestored()`, `publishedValue()`, `settleRestored()` and
  `takeRestoreMark()`, with `RestoreMark` and `RestoreSources`; `INodeState::contains()` and `holdsEveryKey()`;
  `IStateStore::restoreEach()`, protected; `NodeBase::heldValue()` and `givenSince()`; `RollingStats::newestSample()`;
  the optional `doRestoredValue()` and the protected restore helpers of `StatefulNodeBase`.
- **Source-incompatible:** `aad::Partials::entries()` returns `std::span<const Entry>` where it returned
  `const std::vector<Entry>&` (flywheel-dag#116), and `RollingSumNodeState` no longer has `sinceRecompute`, the
  snapshot key of that name being kept (flywheel-dag#86). Nothing in this repository outside the engine's headers and the
  tests uses either.
- **Changed behaviour:** `make()` throws for a window of 0 (four nodes) and of `SIZE_MAX` (six nodes, and the engine's
  rolling window); a restore refuses a snapshot of a larger window and a malformed one, and puts back what it had
  restored when a node refuses; `saveState()` and `restoreState()` exclude cycles and throw inside one;
  `DelayNode::capacity()` and `filled()`; `stop()` before `run()` cancels that run; the JSON store's treatment of NaN,
  infinity and the snapshot revision. Each one was an error that surfaced late or a silent wrong value.
- **Not visible to a consumer:** the headers now include what they use (flywheel-dag#77), and the build, CI and test
  work.

## Decisions to confirm

My defaults, each one a place to edit before approving.

- **D1. The number is 1.5.0.** A new public name is a minor release, and everything else in the list is a fix, which is
  a patch. v1.4.0 made four public classes larger and shipped as a minor, and counted a virtual added to a base class
  as source-compatible. The two source-incompatible changes name a return type and a field of a public struct, which
  only code that reads a tape's partials, or builds a node's state by hand, can meet. If either counts as a break it is
  2.0.0, and Step 3 grows by the `find_package(flywheel_dag 1 …)` requests in the README and the tests, which become 2,
  and a consumer changes its request. The number can change until the release commit in Step 4.
- **D2. The two clang-tidy findings are fixed as the tool says, before the release** (flywheel-dag#131), not silenced:
  the tool is right about both, and a `NOLINT` is for a tool that is wrong.
- **D3. One push for the plan, the fix and the release commit,** then the tag and the release. CI is read once it has
  finished and is never waited for. A second push carries the Outcome, once the release commit's `CI` run has finished
  (`ci.yml` has no `paths-ignore`, so every push starts a run).

## Steps

Every commit subject is scoped to its issue in the repo's `type(#N): …` form. A step that changes code ends with a full
build and a full `ctest` run, both green, with `-Werror` (the default) and the CI flags `-Werror=author
-Werror=deprecated`.

### Step 0 — Approval

The plan is committed as Proposed, locally, and not pushed. Nothing else lands until it is approved.

**Done when:** `git status` is clean on that commit, and flywheel-dag#132 and flywheel-dag#131 carry the plan's path.

Commit: `docs(#132): add plan for releasing the fixes since v1.4.0`, then `docs(#132): record the approval in the plan`.

### Step 1 — The gate green (flywheel-dag#131)

- `include/flywheel/dag_engine.hpp`: `enum class RunState : std::uint8_t`. `<cstdint>` is already included.
- `tests/test_json_state_store.cpp`: `checkMissingKeys(Make make, const std::set<std::string>& optionalKeys = {})`.

Tests: none is added, because the check is the `clang_tidy_` tests, which fail today and are the ones that must pass:
the 21 units that include `dag_engine.hpp`, and the unit of `test_json_state_store.cpp`. They are run first against the
tree as it is, to see them fail, and then the two changes go in. `test_wake_state`, `test_dag_async` and
`test_json_state_store` run the code under the new types and stay green.

Measured, before and after, in the same tree: `sizeof` of the wake state (`BasicWakeState<std::mutex,
std::condition_variable>`) and `bench_hot_path --invariants` against `benchmarks/expected_invariants.txt`. The state is
read and written on the run, stop and poke path, never in a cycle, so no cycle's cost is expected to move. Any other
finding that the Mac's tool reports on this tree is fixed in this step by the tool's own suggestion, and one that
needs a design stops the plan for a decision.

**Done when:** a tree configured with `-Werror=author -Werror=deprecated -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy` builds
with no warning and every `clang_tidy_` test and every other test passes, on the Mac.

Commit: `fix(#131): narrow RunState and take checkMissingKeys' set by reference`.

### Step 2 — The scope, read in full

No commit. `git log --format='%h %s' v1.4.0..HEAD` and `git diff v1.4.0..HEAD --stat -- include`; the access of every
changed signature in the 11 headers; the `.inl` bodies for behaviour changes; `gh issue view` on each of the 41
issues, and the Outcome of each fix's plan. The result is the release commit's scope and the notes' Added and Changed.

Sizes: a throwaway harness in the scratchpad (not in the repo) prints `sizeof` of every public node, state, store and
engine class, built once against a `git archive` copy of `v1.4.0` and once against the release tree. The notes list each
class that differs, as the v1.4.0 notes do.

**Done when:** every public change has its access and its issue, and every size that differs is listed. If a class
that code can hold by value grew, it is in the notes under Changed and D1 is put to you again.

### Step 3 — The version, in three places

`CMakeLists.txt`: the `GIT_TAG vX.Y.Z)` snippet in the header comment, and `project(FLYWHEEL_DAG VERSION X.Y.Z …)`.
`README.md`: the `GIT_TAG vX.Y.Z)` snippet. `find_package(flywheel_dag 1 …)` keeps its request.

Tests: `test_package_version` derives its table from `PROJECT_VERSION`, so it runs against the new number; no test is
added.

**Done when:** `grep -rn '1\.4\.0' CMakeLists.txt README.md` finds nothing that names this project's version, and the
tree builds.

Commit: this is the release commit of Step 4, made first with a short message so that the gate runs on the tree as
committed.

### Step 4 — The gate, on the tree as committed

On the Mac, and in the `ubuntu-dev` container with GCC 13.3 before the push: configure with `-Werror=author
-Werror=deprecated -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy`, build, `ctest --preset …`, and `bench_hot_path --invariants`
against `benchmarks/expected_invariants.txt`. A configure that prints "warnings are not errors in this tree" is a
relaxed tree and no gate.

**Done when:** each platform builds with no warning and passes every test, `--invariants` is the committed file on
both, and the counts are in the release commit's message, which is then amended in place (nothing is pushed yet).

### Step 5 — The notes

`notes.md` in the scratchpad, in the shape of the v1.4.0 notes: a lead paragraph, Added, Changed, Not covered, Tests,
Not changed, issues linked by full URL. It is audited with the repo's leak check, a dry run of the push audit is run
before the push, and no bare `#N` appears in a document body.

**Done when:** both audits report nothing.

### Step 6 — Push, tag, release

`git fetch`, then one push of `main` (never forced). Then `git tag -a vX.Y.Z <sha> -m "flywheel-dag vX.Y.Z"`,
`git push origin vX.Y.Z`, and `gh release create vX.Y.Z --title vX.Y.Z --notes-file notes.md --verify-tag --latest`.

**Done when:** `gh release list` shows it as Latest and not a draft. A pushed tag is never moved.

### Step 7 — CI, afterwards

Not waited for. Once finished, the `CI` and `clang-tidy` runs on the release commit are read, with their annotations and
step lists, and the last `Sanitizers` run on `main`. A failure the release carries gets a patch release.

### Step 8 — The record

This plan's Status and Outcome, flywheel-dag#131 and flywheel-dag#132 closed by hand after their closing comments. The
commit is pushed once the release commit's `CI` run has finished.

Commit: `docs(#132): record the outcome`.

## Self-review

- **The merged tree has not had a full local run.** Most of the 41 issues came in as merged pull requests on 2026-12-18,
  within hours of each other. Step 4 is the first full gate of the tree as a whole, on two platforms. A red test there is
  a finding to fix or to stop on, never to work around, and the plan grows by that fix.
- **Docker is not running** (`docker ps` could not reach the daemon at 2026-12-19). The container leg needs `open -a
  Docker` and `docker start ubuntu-dev`. If it will not come up I stop and ask whether to release on the Mac's gate and
  CI's GCC 15.2 legs alone, because a header change that has not met GCC 13.3 has broken `main` before.
- **clang-tidy's minors differ** between the Mac (23.1.7), the container and CI. A finding that shows on one tool only
  is fixed all the same, and each platform's tool has to report nothing.
- **A source-incompatible change is in the list** (D1). The notes name both, with what they affect.
- **Timing against v1.4.0 is not measured.** `--invariants` is the gate (no allocation per cycle, the same callbacks and
  checksums). A `bench_hot_path` timing before and after is optional, and goes after the push as "left for later" in the
  Outcome, not as a claim in the notes.
- **A public repo.** The notes, this plan, the issues and the commit messages describe the engine only: no private
  repository, no downstream use, and no count of either.
- **CI compute.** Two pushes, one for the release and one for the record, and no polling of runs.

## Outcome

Not yet.
