# Take build-tools v0.5.0: the warning flags, the warning scan and the workflow rule come from the copy

**Status: Approved (2026-12-13)** with build-tools'
[plan warning-flags](https://github.com/tomlin256/build-tools/blob/v0.5.0/docs/plans/warning-flags.md), whose step 5
this is.

Closes [flywheel-dag#112](https://github.com/tomlin256/flywheel-dag/issues/112).

## Change

- `cmake/shared/` moves from build-tools v0.4.0 to v0.5.0, written by its `tools/vendor.cmake`; it is never edited in
  place.
- The root's warning block includes the copy's `modules/build_tools_warnings.cmake` and calls
  `build_tools_get_warning_flags(_flywheel_dag_warning_flags "${CMAKE_CXX_COMPILER_ID}"
  "${FLYWHEEL_DAG_WARNINGS_AS_ERRORS}")` in place of its own list, at the top level only, after `project()`. It keeps the
  option, its default and the line that a tree with the option off prints. The flags go to the targets of `tests`,
  `examples` and `benchmarks` as they do now, after the sanitizer's options.
- The compiler match narrows from ids that hold `GNU` or `Clang` to exactly `GNU`, `Clang` and `AppleClang`, matched
  whole; this repository builds with no other.
- `test_warning_flags` runs the copy's `checks/check_warning_flags.cmake` over the running tree: `BINARY_DIR`,
  `SOURCE_DIR`, `COMPILER_ID`, `WARNINGS_AS_ERRORS` the option's value, `DIRECTORIES` those of `tests`, `examples` and
  `benchmarks` that the tree builds, and `MIN_UNITS=20` (the smallest tree holds 42 of the project's units). It is
  registered for exactly the three ids, at the top level, where the generator writes `compile_commands.json`.
- `check_warning_option` keeps its cases (the option's default and its other value, the status line, a parent with the
  option on, and the consumer) and runs the copy's scan over each tree that it makes: this repository's trees in the
  scan's first mode, the consumer's tree in its second, with `PARENT_UNIT` and `SOURCE_DIR`. Its workflow part goes.
- `test_workflow_options` runs the copy's `checks/check_workflow_options.cmake` with
  `OPTIONS=FLYWHEEL_DAG_WARNINGS_AS_ERRORS` and `BINARY_DIR` the running tree, at the top level: no workflow names the
  option outside a YAML comment, and in a run of GitHub Actions the tree has it on.
- Deleted, since build-tools holds its rules and cases: `tests/check_warning_flags.cmake`. The comments and documents
  that name it, or a rule that moved, name the copy's.
- `CLAUDE.md` changes only by replacing text, within its 6500 bytes.

## Steps

One step, one commit.

1. Everything above.
   - **Tests:** `test_warning_flags` and `test_workflow_options` run the copy's checks, and `test_warning_option` keeps
     its cases with the copy's scan. No test is lost.
   - **Done:** the `compile_commands.json` of every tree on the Mac has the same arguments for every entry as before the
     step. The full build and ctest pass on the Mac and, in `ubuntu-dev`, in every configuration the workflows build.
     Hand-made changes fail what they must: the flags given to `tests` alone, and a `-Wno-unused-parameter` given to the
     tests' targets (`test_warning_flags`); `-DFLYWHEEL_DAG_WARNINGS_AS_ERRORS=OFF` on a workflow's configure line, and
     a tree with the option off run with `GITHUB_ACTIONS=true` (`test_workflow_options`).

## Self-review

- **A compile argument could change.** The list keeps its order and the call stays after the sanitizer's; the done line
  compares every tree's database before and after.
- **The copy's scan holds more than this repository's.** In the project's units it refuses any argument that starts with
  `-Wno-`, `-w`, a warning's level set to 0 and a directory of the checkout taken as a system directory, and it reads
  response files and the options that pass arguments on; in a parent's tree it lets a dependency's own flags be. Before
  v0.5.0 was tagged, build-tools ran its scan read-only over every tree on disk and over the trees that
  `check_warning_option` makes, with these parameters: all passed.
- **`test_workflow_options` reads the tree's cache in CI.** The option is on in every run, since no workflow sets it; a
  run that turned it off by any route, a repository variable or a script, fails there.
- **`CLAUDE.md` is 6464 of its 6500 bytes.** Its edits replace text; `test_claude_md_budget` is the judge.

## Outcome

As planned, in `826e620`, with one change to a parameter. The copy is build-tools v0.5.0, commit `8d55556`.

- **Mac** (CMake 4.5.1, AppleClang 21.0.0): relwithdebinfo 145 of 145, with the clang-tidy gate on (LLVM 23.1.7);
  release 93 of 93; debug 93 of 93; asan 96 of 96; tsan 95 of 95. Each tree gained `test_workflow_options` and lost
  none. Every tree's `compile_commands.json` is byte for byte the one before the step: 68, 68, 68, 70 and 69 entries.
- **`ubuntu-dev`** (CMake 4.4.5, GCC 13.3): relwithdebinfo 145 of 145, with the clang-tidy gate on; the benchmark's
  invariants the same; asan 97 of 97; tsan 95 of 95.
- **The copy's scan** reads 57 of the project's units in relwithdebinfo, release and debug (49 under `tests`, 4 each
  under `examples` and `benchmarks`), 59 in asan and 58 in tsan, each with the five flags, and 11 of the dependencies',
  with neither `-Wpedantic` nor `-Werror=deprecated-declarations`.
- **Hand-made changes:** the flags given to `tests` alone, and a `-Wno-unused-parameter` given to the tests' targets,
  fail `test_warning_flags`, naming the examples' and benchmarks' units and 48 of the tests', and fail
  `test_warning_option`; `-DFLYWHEEL_DAG_WARNINGS_AS_ERRORS=OFF` on `ci.yml`'s configure line fails
  `test_workflow_options`, naming the line, and so does a tree with the option off run with `GITHUB_ACTIONS=true`, which
  passes without it.
- **`WARNINGS_AS_ERRORS` is `ON` or `OFF`,** the option's value as `if()` reads it: the copy's scan refuses an empty
  value as not set, where the root and the copy's module read it as false
  ([build-tools#11](https://github.com/tomlin256/build-tools/issues/11)). A tree configured with
  `-DFLYWHEEL_DAG_WARNINGS_AS_ERRORS=` passes `test_warning_flags`.
- The line that a tree with the option off prints is printed for any compiler, and a compiler that CMake cannot
  identify stops the configure, where before it got no flags. `test_strict_configure` keeps its match of ids that hold
  `GNU` or `Clang`. `README.md` and `CLAUDE.md` did not change; `CLAUDE.md` is 6464 bytes. The plans of earlier work
  still name the deleted check, as their records.
