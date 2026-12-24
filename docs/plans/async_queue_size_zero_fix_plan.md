# `AsyncQueue::make()` Rejects a Queue Size of 0

**Status: Done (2026-12-24), released in v1.7.1.** Approved as written, so D1 stood. The release was asked for with the
approval and is Step 2; the Outcome at the end records what the steps found.

Closes [flywheel-dag#133](https://github.com/tomlin256/flywheel-dag/issues/133).

## Problem

`AsyncQueue<T>::make(name, maxQueueSize)` accepts 0. `post()` then runs

```cpp
if (queue_.size() >= maxSize_) { queue_.pop_front(); ++dropped_; }
```

on an empty `queue_`, and `std::deque::pop_front()` requires a non-empty deque: undefined behaviour at the first
post.

Measured again at `bbfd947` (v1.7.0) with Apple clang 21 and libc++: a program that makes a queue of size 0, posts
twice and flushes (a throwaway harness in the scratchpad, not in the repo).

| Build | Result |
|---|---|
| `-O2`, as the repo builds | both posts return; `pendingCount()` reads 0, `droppedCount()` reads 2, `flush()` returns 0 |
| `-O2 -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE` | the first `post()` traps (SIGTRAP, exit status 133) |

No call site in the tests, the benchmark, the README or the docs makes a queue of size 0, and the header does not
say what 0 means.

## The fix

`make()` throws `std::invalid_argument` for a size of 0, in the form the windowed nodes and `EWMANode` use:

```
AsyncQueue 'ticks': maxQueueSize must be at least 1
```

It is a throw and not an `assert()`, because the default build type defines `NDEBUG`. The check runs once, in
`make()`, before the queue is allocated. `post()`, `flush()` and `deliverArrivals()` do not change, so no cycle and
no post pays for it.

## Decision to confirm

- **D1. Refuse 0, rather than define it as a queue that drops every value.** A drop-everything queue has no use a
  caller could not get by not posting, it would put a second branch in `post()` (which every feed thread runs under
  the lock), and a size of 0 is far more likely a config that was never set than a request. A loud error where the
  queue is made names the queue and the argument.

## Steps

Every commit subject is scoped to flywheel-dag#133 in the repo's `type(#N): …` form. The subjects below omit the
scope. Step 1 ends with a full build and a full `ctest` run, both green, with `-Werror` (the default) and the CI
flags `-Werror=author -Werror=deprecated`, on the Mac and with GCC 13.3 in `ubuntu-dev`.

### Step 0 — Approval

The plan is committed as Proposed. Nothing else lands until it is approved. A comment on flywheel-dag#133 links it.

Commit: `docs: add plan for rejecting a queue size of 0`.

### Step 1 — The check, tests first, and the comment

New tests in `tests/test_dag_async.cpp`, beside `MaxQueueSizeDropsOldestValues`. They post and flush on the test's
own thread, so nothing waits.

| Test | Asserts |
|---|---|
| `AsyncQueue.AQueueSizeOfZeroIsRejected` | `make("rejected", 0)` throws `std::invalid_argument`, and the message is `AsyncQueue 'rejected': maxQueueSize must be at least 1` |
| `AsyncQueue.AQueueSizeOfOneHoldsTheLatestValue` | a queue of size 1, posted 1, 2, 3: `pendingCount()` is 1, `droppedCount()` is 2, `flush()` returns 1 and the batch is `[3]` |

They are run first against the header as it is, then the check goes in `AsyncQueue<T>::make()` in `dag_async.inl`.

The comment over `AsyncQueue` in `dag_async.hpp` says that `maxQueueSize` must be at least 1 and that `make()`
throws `std::invalid_argument` for 0. `CLAUDE.md` and `docs/engine_rules.md` do not change: the header carries it.

Hand-made changes, each on a scratch copy of `include/` with the repo's `test_dag_async.cpp` compiled against it,
and a control with no change:

| Change | Fails |
|---|---|
| the check removed | `AQueueSizeOfZeroIsRejected` only |
| a check that refuses 1 too (`<= 1`) | `AQueueSizeOfOneHoldsTheLatestValue` (and the existing tests are untouched: none makes a queue of size 1) |
| a message that names no queue | `AQueueSizeOfZeroIsRejected` only |

**Done when:** against the unfixed header `AQueueSizeOfZeroIsRejected` fails, because `make()` returns a queue, and
`AQueueSizeOfOneHoldsTheLatestValue` passes; with the check both pass and no other test changes result; each
hand-made change fails exactly the tests in the table, and the control none; `bench_hot_path --invariants` matches
`benchmarks/expected_invariants.txt` unchanged; `test_comment_refs` passes.

Commit: `fix: AsyncQueue::make() rejects a queue size of 0`.

### Step 2 — Release v1.7.1

Added at approval: a patch release, by `docs/releasing.md` (a fix, no new public name). The version moves in its
three places, the gate runs on that tree on the Mac and in `ubuntu-dev`, and the fix and the release commit are
pushed together, then the tag and the release page.

**Done when:** the gate is green on the release commit on both, `v1.7.1` is on the remote and the release page is
the latest.

Commit: `build: release v1.7.1`.

### Step 3 — Outcome

The plan's status and Outcome are written, flywheel-dag#133 gets a closing comment and is closed by hand.

Commit: `docs: plan Outcome`.

## Self-review

- **Assumption: nobody relies on a size of 0.** Nothing in this repo does. A consumer that passes 0 today has
  undefined behaviour at its first post, so a throw at `make()` can only replace a latent fault with a named one.
  It is still a behaviour change for the release notes: a patch release's "fixed" line.
- **Risk: the check is not on a hot path, but `make()` is a template in a header.** The throw is cold code in
  `make()` only. The benchmark's invariants are checked once to confirm the graph does the same work; no timing is
  taken, because `post()` and `flush()` are byte-for-byte the same source.
- **Risk: GCC.** A header change is built with GCC 13.3 in `ubuntu-dev` before the push.
- **Not in scope:** an upper bound on `maxQueueSize`. A huge size allocates nothing up front (`std::deque` grows
  as values arrive), so it has no failure of its own to name.
- **Release:** not part of the plan as proposed; Step 2 was added when it was approved.

## Outcome

**Done and released in v1.7.1 on 2026-12-24.** `AsyncQueue<T>::make()` throws `std::invalid_argument` for a
`maxQueueSize` of 0, with `AsyncQueue '<name>': maxQueueSize must be at least 1`. `post()`, `flush()` and
`deliverArrivals()` are the same source. The fix is `b662979` and the release commit `6953067`.

**Step 1.** Against the unfixed header `AQueueSizeOfZeroIsRejected` failed ("AsyncQueue::make() accepted a queue
size of 0") and `AQueueSizeOfOneHoldsTheLatestValue` passed; with the check both pass. The hand-made changes, each
on a scratch copy of `include/` with the repo's `test_dag_async.cpp` compiled against it, over the 19 `AsyncQueue`
tests:

| Change | Failed |
|---|---|
| none (control) | none |
| the check removed | `AQueueSizeOfZeroIsRejected` |
| a check that refuses 1 too | `AQueueSizeOfOneHoldsTheLatestValue` |
| a message that names no queue | `AQueueSizeOfZeroIsRejected` |

`dag_async.hpp` includes `<stdexcept>` itself, for the throw in its `.inl`.

**The gates**, after Step 1 and again on the release commit's tree: Apple clang 21 on macOS arm64 and GCC 13.3 on
Linux arm64 (`ubuntu-dev`, built before the push), with `-Werror`, `-Werror=author -Werror=deprecated` and
clang-tidy, 153 of 153 `ctest` tests on each, and `bench_hot_path --invariants` equal to
`benchmarks/expected_invariants.txt` on both.

**Step 2.** v1.7.1, a patch: the scope since v1.7.0 is this fix and two plan documents. The tag is on `6953067`, and
the release page is the latest.

**Where the work differs from the approved plan.** The release is Step 2, added at approval. The fix and the
release commit were pushed together, in one push, and not the fix at its own checkpoint.

**CI.** Not waited for, on Rob's instruction. The macOS leg of the two runs before the fix (`0d7ebad`, `a60c833`)
was cancelled after 15 minutes without a runner ("The job was not acquired by Runner of type hosted"): GitHub's
macOS arm64 capacity, and no step ran. Both Linux legs of those runs were green. The run on `6953067` was still in
progress when this was written, and this commit's push cancels it and starts one on the same sources.

**Left for later.** GCC 15.2 (`ubuntu:26.04`) and the sanitizers were not run locally for this change: both
optional. The last nightly `Sanitizers` run on `main`, on `0d7ebad`, was green.
