# Reword the text that names a private repository

**Status: Done (2026-12-15).**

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

- **Step 1** is `f0e8615`: line 464 says the image has `clang-tidy-23`, added in the image's own repository, with its
  suite green twice and three hand-made changes failing as stated. The full build and ctest in
  `relwithdebinfo-macos-arm64` passed, 93 of 93.
- **flywheel-dag#46** (D1 (a)): its body names the container `ubuntu-dev`, the one phrase that changed. GitHub's edit
  history still holds the earlier body; deleting that revision is the author's to do, on the issue's page.
- **Done check.** A name that public text uses as an ordinary word cannot be grepped bare, so the check took the forms
  that the leak denylist denies: the name alone, in either spelling of `-` and `_`, or, for such a word, its
  `owner/name` and `name#N` forms. `git grep` of every tracked file found none of the owner's private repositories, and
  neither did a grep of flywheel-dag#46's body.
