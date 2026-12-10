# Take build-tools v0.2.0: the checks of the project's own files come from the copy

**Status: Done (2026-12-10).** Approved on 2026-12-09 with build-tools'
[plan repo-file-checks](https://github.com/tomlin256/build-tools/blob/v0.2.0/docs/plans/repo-file-checks.md), whose
step 7 this is.

Closes [flywheel-dag#93](https://github.com/tomlin256/flywheel-dag/issues/93).

## Change

- `cmake/shared/` moves from build-tools v0.1.0 to v0.2.0, written by its `tools/vendor.cmake`; it is never edited in
  place.
- Five tests keep their names and run the copy's checks with this repository's values:
  - `test_cmake_floor`: `check_cmake_floor.cmake` over the checkout.
  - `test_claude_md_budget`: `ROOT_BYTES=6500`, `FILE_CHARS=38000`, `IMPORTS=docs/engine_rules.md`,
    `IMPORT_BYTES=6000`.
  - `test_ci_paths`: `CHECK_DIRS=tests;cmake/shared/checks`, `READS=CLAUDE.md;docs/engine_rules.md`,
    `LINT_TESTS=^clang_tidy_`, `INPUTS=tests/clang_tidy_canary`. The copy's checks read `CLAUDE.md` and
    `docs/engine_rules.md` only through parameters, where no search for a name can see them, so `READS` names them.
  - `test_standard_guard`: the public headers' glob in `HEADERS`, `STANDARD=23`. The copy preprocesses (`-E`) where this
    repository's script compiled (`-fsyntax-only`); the guards are `#error`s, which both see.
  - `test_package_version`: `REFUSED=0.3;0.3.2;0.9`, the requests of consumers of the 0.x series.
- Deleted, since build-tools holds them and their cases: `tests/check_cmake_floor.cmake`,
  `tests/check_claude_md_budget.cmake` with `tests/claude_md_budget/` and its six fixture tests,
  `tests/check_ci_paths.cmake`, `tests/check_standard_guard.cmake` and `tests/check_package_version.cmake`. The comments
  that name the scripts name the copy's.
- `CLAUDE.md` changes only by replacing text, within its 6500 bytes.

## Steps

One step, one commit.

1. Everything above. **Tests:** the five above, registered against the copy; `test_claude_md_budget_accepts` and the
   five `test_claude_md_budget_rejects_*` go, their cases held by build-tools' `test_claude_md_budget_fixtures`.
   **Done:** the full build and ctest pass on the Mac and, in `ubuntu-dev`, in every configuration the workflows build;
   a scratch copy whose `ci.yml` ignores `CLAUDE.md` fails `test_ci_paths`.

## Self-review

- **`test_ci_paths` could lose a read.** Without `READS` the suite could ignore `CLAUDE.md` and `docs/engine_rules.md`
  and pass; the scratch copy of the done line proves that it does not.
- **The copy's checks are stricter in places:** names of CMake files and `CLAUDE.md` read in any case, header globs and
  CI paths matched in exact case, a workflow layout it cannot read refused. Each was run over this checkout, read-only,
  before v0.2.0 was tagged, and passed. A refusal here is a defect of this repository, fixed in the take with an issue,
  or a rule build-tools got wrong, fixed there first.
- **`CLAUDE.md` is 6472 of its 6500 bytes.** Its edits replace text; `test_claude_md_budget` is the judge.
- No compile or link argument changes: the checks read files and configure nothing of the project.

## Outcome

As planned, in `31fe87b`. The copy is build-tools v0.2.0, commit `5ea672f`.

- **Mac** (CMake 4.5.1): relwithdebinfo 147 of 147, with the clang-tidy gate on (LLVM 23.1.4); asan 98 of 98; tsan 97
  of 97. ctest lost the budget's six fixture tests and gained none.
- **`ubuntu-dev`** (GCC 13.3.0): relwithdebinfo 147 of 147, with the clang-tidy gate on, and the benchmark's invariants
  equal the committed file; asan 99 of 99; tsan 97 of 97.
- **The reads that `READS` keeps:** a scratch copy whose `ci.yml` ignores `CLAUDE.md` under both triggers fails
  `test_ci_paths`, which names `CLAUDE.md` as a file that `READS` names and `ci.yml` as a workflow that runs the checks;
  without `READS` the same copy passes, the checks reading 18 files in place of 20. A scratch copy whose
  `docs/engine_rules.md` is 6044 bytes fails `test_claude_md_budget`.
- None of the copy's checks refused a file of this repository, and `CLAUDE.md` needed no edit. The copy also carries
  v0.1.1's change to `build_tools_copy.cmake`, which needed none here.
- Found on the way: flywheel-dag#94, the README's sentence that gives build-tools `test_strict_configure`.
