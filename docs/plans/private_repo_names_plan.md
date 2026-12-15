# Reword the text that names a private repository

**Status: Approved (2026-12-15).**

Closes [flywheel-dag#110](https://github.com/tomlin256/flywheel-dag/issues/110).

## Goal

No tracked file or issue text names one of the owner's private repositories. This repository is public: its text says
what it relies on, such as the `ubuntu-dev` container's image, without naming where that is kept.

## Context — measured 2026-12-15

- `docs/plans/clang_tidy_ci_plan.md` line 464 names the repository of the `ubuntu-dev` container's image, with an issue
  and a plan of that repository.
- flywheel-dag#46's body, in its author's words, names the same repository as the container's.
- No other tracked file, issue, pull request, comment or release note names a private repository, and no commit
  message does.

## Decisions

### D1. flywheel-dag#46's body

(a) Edit it to name the container, `ubuntu-dev`. GitHub keeps the earlier body in the issue's edit history, and only
the issue's web page can delete a revision there: that is the author's to do or leave.

(b) Leave it, as history.

Recommend (a): the body is public text like any file here.

## Steps

### Step 1 — the rewording

- Line 464 says what the image has and how it was checked, without the repository's name, issue or plan;
  flywheel-dag#46's body as D1 decides.
- **Tests:** the full build and ctest in `relwithdebinfo-macos-arm64`, since only a document changes.
- **Done:** a `git grep` for each of the owner's private repositories' names (`gh repo list --visibility private`), in
  every spelling of `-` and `_`, finds nothing in a tracked file, and flywheel-dag#46's body names none.

## Self-review

- The plan records finished work. Its words change and what it records does not: the sentence keeps its meaning.
- The names cannot appear here either, so the Done line names the command that gives them rather than the names.

## Outcome
