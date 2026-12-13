# Take build-tools v0.4.0: the build-tree guard and the presets and tree-name checks come from the copy

**Status: Done (2026-12-13).** Approved on 2026-12-13 with build-tools'
[plan platform-guard](https://github.com/tomlin256/build-tools/blob/v0.4.0/docs/plans/platform-guard.md), whose step 6
this is.

Closes [flywheel-dag#108](https://github.com/tomlin256/flywheel-dag/issues/108).

## Change

- `cmake/shared/` moves from build-tools v0.3.0 to v0.4.0, written by its `tools/vendor.cmake`; it is never edited in
  place.
- The root's guard block includes the copy's `modules/build_tools_platform.cmake` and calls
  `build_tools_guard_tree(RECORD FLYWHEEL_DAG_TREE_PLATFORM SANITIZE "${FLYWHEEL_DAG_SANITIZE}" SANITIZE_OPTION
  FLYWHEEL_DAG_SANITIZE)`, in place of `cmake/flywheel_dag_platform.cmake`. It stays before `project()` and at the top
  level only. The record keeps its name, so every tree on disk keeps its record.
- `test_presets` runs the copy's `checks/check_presets.cmake` with
  `KINDS=relwithdebinfo:RelWithDebInfo;release:Release;debug:Debug;asan:RelWithDebInfo:asan;tsan:RelWithDebInfo:tsan`,
  `SANITIZE_OPTION=FLYWHEEL_DAG_SANITIZE` and `DOCS=README.md`, registered at the top level as today.
- `test_tree_name` runs the copy's `checks/check_tree_name.cmake` with `RECORD=FLYWHEEL_DAG_TREE_PLATFORM`,
  `KIND=relwithdebinfo`, `SANITIZE_OPTION=FLYWHEEL_DAG_SANITIZE`, and as `CONFIGURE_ARGS` the options and the offline
  sources of spdlog and nlohmann_json that this repository's check passes today.
- Deleted, since build-tools holds them and their cases: `cmake/flywheel_dag_platform.cmake`,
  `tests/check_platform.cmake` with `test_platform_name`, `tests/check_presets.cmake` and `tests/check_tree_name.cmake`.
  The comments and documents that name them name the copy's. `test_ci_paths` gains `README.md` in `READS` only if no
  script still names it.
- `CMakePresets.json` and `README.md` do not change: the copy's presets check passed them, read-only, before v0.4.0
  was tagged.
- `CLAUDE.md` changes only by replacing text, within its 6500 bytes.

## Steps

One step, one commit.

1. Everything above.
   - **Tests:** `test_presets` and `test_tree_name` are registered against the copy. `test_platform_name` goes; its
     cases are held by build-tools' `test_platform`.
   - **Done:** every tree on disk, on the Mac and in `ubuntu-dev`, passes the copy's `build_tools_check_tree_name` with
     its name, its record and its mode, read from its cache. The trees of the step configure and record their
     platform. The full build and ctest pass on the Mac and, in `ubuntu-dev`, in every configuration the workflows
     build.

## Self-review

- **A tree could lose its record** and be taken for a first configure. The record keeps its name and its `INTERNAL`
  type, and the done line reads every tree on disk.
- **The copy's checks hold more than this repository's.** The presets check reads only the presets that
  `CMakePresets.json` defines, so a developer's `CMakeUserPresets.json` no longer fails it. It also refuses a member
  beyond each preset's place, and reads more spellings of building in `build` in `README.md`. Run read-only over this
  repository's file and `README.md` with v0.4.0's rules, it passed. build-tools' review configured a scratch copy of
  this root with the copy's guard called as above: the tree-name check's 15 cases held, with Unix Makefiles and with
  Ninja.
- **The refusals' texts change a little.** They lose the `flywheel-dag: ` prefix, since the copy names no project.
  The tree that they suggest keeps the refused name's kind: a name with no kind is told to use `<platform>`, not
  `relwithdebinfo-<platform>`, and a tree refused for its record is told to use `<kind>-<platform>`. The rest is this
  repository's, the quoted mode included. Only the copy's checks match the texts.
- **The copy is needed before `project()`.** Its module includes the one-copy guard, which reads
  `cmake/shared/VERSION`; a checkout without the copy stops at the guard block.
- **`CLAUDE.md` is 6472 of its 6500 bytes.** Its edits replace text; `test_claude_md_budget` is the judge.

## Outcome

As planned, in `eef49cc`. The copy is build-tools v0.4.0, commit `b679e3e`.

- **Mac** (CMake 4.5.1): relwithdebinfo 144 of 144, with the clang-tidy gate on (LLVM 23.1.7); asan 95 of 95; tsan 94
  of 94. Each tree lost `test_platform_name` and gained none, and kept `FLYWHEEL_DAG_TREE_PLATFORM` as `macos-arm64`.
  `test_tree_name`'s 15 cases hold; `test_presets` holds the five kinds on three hosts, and `README.md`.
- **`ubuntu-dev`** (CMake 4.4.5, GCC 13.3): relwithdebinfo 144 of 144, with the clang-tidy gate on; the benchmark's
  invariants the same; asan 96 of 96; tsan 94 of 94.
- **Every tree on disk** passes the copy's guard with its name, record and mode on its own host: the five
  `macos-arm64` trees on the Mac, the five `linux-arm64` trees in `ubuntu-dev`. The guard refuses each tree of the
  other host, `relwithdebinfo-linux-x86_64` on both, with its text.
- **Hand-made changes:** the guard after `project()` (7 of 15 cases) and the guard without its mode (3 of 15) fail
  `test_tree_name`; a `base` with `cacheVariables` and a `README.md` line that configures `build` fail `test_presets`.
- `CMakePresets.json` and `README.md` did not change. `CLAUDE.md` is 6464 bytes. The plans of earlier work still name the
  deleted files, as their records.
