# An Idle `AsyncQueue::flush()` Takes No Lock and Builds No Frame

**Status: Done (2026-12-19), not released.** Approved as written, with D1 at the flag design and D2 at no release in this plan. The Outcome at the end records what the steps found.

Closes [flywheel-dag#79](https://github.com/tomlin256/flywheel-dag/issues/79).

## Problem

`Engine::cycle()` flushes every source once a cycle, so a queue that nothing was posted to still runs
`AsyncQueue<T>::flush()` once a cycle. Its idle path takes the queue's mutex, reads the size of the queue, drops the
mutex, rebinds `value_` to the one shared empty batch and returns 0. The arrival path, which builds the batch, publishes
it, and dirties and invalidates downstream, is in the same function, so the compiler builds one frame for both.

Measured at `5c1541f`, v1.5.0, whose `dag_async.inl` is v1.4.0's, as `AsyncQueue<double>::flush()` sits in
`bench_hot_path`, with Apple clang 21 on an M4 Pro. The idle path is 37 instructions:

| Part of the idle path | Instructions | What it is |
|---|---|---|
| The frame | 15 | `sub sp` and six `stp` on entry, six `ldp` and `add sp` on exit: the registers x19 to x28 and the frame pair, saved for an arrival path that does not run |
| The lock | 7 | a call to the mutex's lock, the size read, a call to its unlock |
| The rebind | 13 | `value_ = emptyValue_` copy-assigns a `shared_ptr` that holds the empty batch already: an atomic add and an atomic subtract on the one control block |
| The rest | 2 | the return value and `ret` |

`idle-queues`, 32 queues stepped with nothing posted, reads 237.5 ns a cycle: 7.4 ns a queue.

GCC's code has the same shape (read, not timed; the figures are under "What it costs"). On aarch64 it saves four register
pairs and a stack-protector canary on the idle path, and on x86-64 it pushes six registers, around the same two calls.

The issue asks whether the arrival path in a function of its own, not inlined, takes the frame off the idle path, at what
cost to an arrival, and what GCC does with it. Measured below, the frame is small: moving the arrival path out takes
1.1% off an idle cycle, and 1.4% with the compare that stops the rebind, and costs an arrival 0.5% to 0.7%. The lock is
the cost, most of the cycle. So the plan takes the lock off the idle path too, and prices the issue's own design beside
it (D1).

## The fix

Three changes to `AsyncQueue<T>`, none of them visible outside it.

**1. A flag that says whether `queue_` holds values, read without the lock.** `std::atomic<bool> arrivals_`, true
exactly when `queue_` is not empty. It is written only under `mutex_`: `post()` sets it after the push, and the arrival
path stores `!queue_.empty()` after it swaps `queue_` out. That is false, unless the last delivery threw before it cleared
`drain_`, and then true, so that the values the throw left behind come out with the next delivery, as they do today.
`flush()` reads it with a relaxed load, and a flush that reads it clear takes no lock.

- **A post that races a flush lands where it would have.** Today it lands before the flush takes the lock, and the flush
  delivers it, or after, and the next flush does. With the flag it lands before the flush reads the flag, or after.
  A value the flush misses stays in `queue_` with the flag set, and `post()` signals the wake hook after the store, so the
  engine runs the next cycle on its own: the value does not wait for another post.
- **Relaxed is enough because the flag carries no data.** A flush that reads it set takes the lock before it reads
  `queue_`, and the lock orders the values. A flush that reads it clear reads nothing a poster wrote. What the flag must
  give is that a post which happens before a flush is not missed by it. On one thread that is program order, and across
  threads it is any ordering at all: a `join()`, a future, or the wake hook's `signalWork()` and `run()`'s
  `waitForWork()`, which both take `BasicWakeState::mu_`. The poster's store is then ordered before the load, which reads
  it or a later write. A post that nothing orders against the flush has no "before".
- **The flag is lock-free,** which a `static_assert` states beside it. `pendingCount()` and `droppedCount()` keep the lock.

**2. The arrival path out of line.** A private `[[gnu::noinline]] std::size_t deliverArrivals()` holds the lock, the
swap, the batch, the publication and the downstream invalidation, and `flush()` ends with `return deliverArrivals();`,
a tail call. The frame is `deliverArrivals()`'s, and `flush()` has none on the path that finds the flag clear and
`value_` bound. The attribute is on the declaration in the class, and the definition in the `.inl` is not `inline`: the
form GCC's `-Wattributes` accepts for a member of a class template, which Step 1 builds with GCC 13.3.

**3. The rebind only when `value_` is not the empty batch.** `if (value_ != emptyValue_) value_ = emptyValue_;`. The first
idle flush after a delivery rebinds, as today, and the next finds `value_` bound and leaves the control block alone. The
refresh keeps its place before the return: a node dirtied by a different input still reads `[]`. libstdc++'s
`shared_ptr` assignment already compares the control blocks, so this changes libc++'s code, the Mac's, and not GCC's.

**What does not change.** The values `flush()` returns, the batches it publishes and when it dirties downstream, the
empty-batch refresh on every idle cycle, `post()`'s drop-oldest overflow and `droppedCount()`, the wake hook, `eval()`,
`heldValue()`, `givenSince()`, the engine's flush loop, and `bench_hot_path --invariants`. The interface is the same.
`sizeof(AsyncQueue<double>)` goes from 328 to 336 bytes on this machine: the flag, and the padding before the mutex.

## What it costs

**The timings.** Each design was built from one copy of `include/` and `bench_hot_path`'s source, behind a pad of 0 to 15
nops, so that `Engine::cycle()` lands at each of the 16 alignments of a cache line (`-O2 -DNDEBUG -ffp-contract=off`,
Apple clang 21, arm64). At each alignment the designs ran back to back in a block, in shuffled order, and a design's
change there is the median over the blocks of its ratio to HEAD's run in the same block, so that a change in the
machine's load reaches every design alike. A row was timed two ways, because the two can disagree:

- **each row once**, in a process warmed for 300 ms: 12 blocks of 300,000 cycles;
- **in rotation**: each row five times in turn in one process, and the median of the five: 6 blocks of 300,000 cycles.

**The control** is HEAD's code built again: the same machine code, differing from HEAD's binary in its UUID and signature
alone, run at the same alignments in the same blocks. It reads the method's own noise.

Each row once, at 237.54, 69.62, 273.42 and 128.10 ns/cycle for HEAD. The change from HEAD is the mean over the 16
alignments, its range, and at how many of the 16 the design was slower:

| Design | `idle-queues` | `queue-arrivals` | `chain` | `ingest` |
|---|---|---|---|---|
| The control | −0.01% (−0.15 to +0.15) | −0.06% (−0.40 to +0.37) | +0.01% (−0.30 to +0.40) | −0.04% (−0.28 to +0.20) |
| Split, as the issue has it | −1.08% (−1.22 to −0.87), 0 | +0.66% (+0.06 to +1.41), 16 | +0.03% (−0.35 to +0.36), 9 | −0.23% (−0.51 to +0.30), 2 |
| Split and compare | −1.44% (−1.79 to −1.16), 0 | +0.73% (+0.29 to +1.25), 16 | −0.30% (−0.63 to +0.11), 2 | −0.06% (−0.53 to +0.32), 7 |
| **Flag, compare and split (this plan)** | **−55.69% (−56.78 to −55.23), 0** | **+0.00% (−0.35 to +0.32), 9** | −0.31% (−0.85 to +0.18), 1 | −0.33% (−0.86 to +0.16), 1 |

In rotation, at 237.24, 69.50, 275.34 and 128.68 ns/cycle for HEAD:

| Design | `idle-queues` | `queue-arrivals` | `chain` | `ingest` |
|---|---|---|---|---|
| The control | −0.02% (−0.14 to +0.15) | −0.09% (−1.95 to +0.80) | +0.18% (−0.48 to +1.15) | −0.01% (−0.25 to +0.20) |
| Split, as the issue has it | −0.94% (−1.27 to −0.72), 0 | +0.46% (−1.47 to +1.43), 14 | +0.03% (−0.90 to +1.35), 9 | −0.03% (−0.32 to +0.45), 5 |
| Split and compare | −1.32% (−1.61 to −1.06), 0 | +0.60% (−0.46 to +2.62), 15 | −0.35% (−1.28 to +0.40), 3 | −0.19% (−0.52 to +0.09), 3 |
| **Flag, compare and split (this plan)** | **−55.56% (−55.91 to −55.23), 0** | **−0.11% (−0.79 to +0.43), 5** | −0.19% (−0.74 to +0.96), 3 | −0.22% (−0.56 to +0.28), 2 |

A second sweep, each row once, 12 blocks, with HEAD at 237.69, 69.77, 273.49 and 128.13 ns/cycle, prices the flag without
the split, which is the flag and the compare with the arrival path left inline, beside this plan's design again:

| Design | `idle-queues` | `queue-arrivals` | `chain` | `ingest` |
|---|---|---|---|---|
| The control | −0.05% (−0.32 to +0.12) | −0.14% (−0.74 to +0.21) | +0.00% (−0.28 to +0.47) | +0.02% (−0.35 to +0.34) |
| Flag and compare, arrival path inline | −48.43% (−48.69 to −48.04), 0 | −0.13% (−1.18 to +0.59), 6 | −0.03% (−0.55 to +0.65), 6 | −0.36% (−0.94 to −0.05), 0 |
| **Flag, compare and split (this plan)** | **−55.76% (−56.55 to −55.17), 0** | **−0.11% (−1.28 to +0.33), 9** | −0.27% (−0.62 to +0.16), 2 | −0.43% (−0.79 to +0.06), 1 |

- **The frame is small and the lock is not.** The issue's split takes 1.1% off an idle cycle, 2.6 ns over the 32 queues,
  at every alignment and both ways, and the compare another 0.4%. Together they remove 19 of the 37 instructions and 4 of
  the 6 register pairs. What is left is the lock and the unlock, and the flag, which removes them, takes 55.7% off the
  row: 237.5 to 105.4 ns, 7.4 ns a queue to 3.3, at 16 of 16 alignments and both ways.
- **The split still earns its place beside the flag.** Without it the row reads 122.7 ns, and with it 105.4, 7.3 points
  of the row for nothing on an arrival.
- **The split's price, alone, is on the arrival.** The arrival path pays a call for it, 0.5% to 0.7% of a `queue-arrivals`
  cycle, 0.3 to 0.5 ns, slower at 16 of 16 alignments once and at 14 or 15 of 16 in rotation. The 2.6 ns it saves is spread
  over 32 idle flushes, 0.08 ns each, so it pays back only for an engine with more than six idle queues for every arriving
  one. With the flag the arrival costs nothing the method can read: +0.00% and −0.11% once, −0.11% in rotation, the control's
  band being −0.40% to +0.37% and wider.
- **`chain` and `ingest` hold no `AsyncQueue`,** and move by −0.43% to +0.03% with the designs, inside the layout noise of
  the rows a change in another function lands among.
- **Acquire and release** in place of relaxed, measured as a design of its own: −55.63% and −0.16% once, −55.47% and −0.18%
  in rotation. The two cost the same here, and the plan chooses on what the flag does (Self-review).

**The machine code,** `AsyncQueue<double>::flush()` as `bench_hot_path` holds it, Apple clang 21:

| Design | Idle path, `value_` bound | Registers saved | Calls on it | The function |
|---|---|---|---|---|
| HEAD | 37 instructions | 6 pairs, a 128-byte frame | lock, unlock | 201 instructions |
| Split | 27 | 2 pairs | lock, unlock | 53, and `deliver()`: 168 |
| Split and compare | 18 | 2 pairs | lock, unlock | 56, and `deliver()`: 168 |
| **Flag, compare and split** | **8** | **none** | **none** | 32, and `deliverArrivals()`: 179 |

The plan's idle path is `ldrb`, `tbz`, two `ldr`, `cmp`, `b.eq`, `mov` and `ret`. The first idle flush after a delivery,
which rebinds `value_`, is 25 instructions and saves the 2 pairs the release of the old batch needs. An arrival is `ldrb`,
`tbz` and a branch to `deliverArrivals()`, which is HEAD's arrival path with its own six pairs. `post()` gains a `mov` and
a `strb` to the flag, inside the lock it holds.

**GCC,** compiled and read, not timed: GCC 13.3 (Ubuntu 24.04, aarch64, in `ubuntu-dev`) and GCC 15.2 (Ubuntu 26.04: aarch64,
and x86-64 cross-compiled at `-march=x86-64` and at `-march=x86-64-v3`, which is what CI's `amd64v3` runner defaults to),
at `-O2 -DNDEBUG` with Ubuntu's default hardening, which adds a stack-protector canary. Every design compiles with no
diagnostic on the four: HEAD, the split and compare, and this plan. The idle path, with `value_` bound:

| Compiler, target | HEAD | This plan |
|---|---|---|
| GCC 13.3, aarch64 | 53 instructions: 4 register pairs saved, the canary, calls to `pthread_mutex_lock` and `pthread_mutex_unlock` | 16: 2 pairs, saved before the compare, no call |
| GCC 15.2, aarch64 | 53: the same | 11: no frame, no call |
| GCC 15.2, x86-64 | 52: 6 registers pushed, `sub rsp, 152`, the canary, the two calls | 10: no push, no stack adjustment, no call |
| GCC 15.2, x86-64-v3 | 55: as above, with the stack realigned for AVX | 10: the same |

The frame the issue describes is there on GCC too, and so is the lock. GCC 13.3 on aarch64 keeps two pairs on the idle path,
saved before the compare, because it shrink-wraps less than GCC 15.2 does; on the other three the idle path has no frame
at all. An arrival is a direct branch to `deliverArrivals()` on all four.

## Decisions to confirm

My defaults, each one a place to edit before approving.

- **D1. The design: the flag, the arrival path out of line, and the compare.** The issue's own design is the second
  change alone, and prices as the tables say: 1.1% off an idle cycle, and 0.5% to 0.7% on an arrival. The flag takes 55.7%
  off the idle cycle and nothing off the arrival, and costs 8 bytes a queue, a byte store in `post()`, and the argument
  under "The fix", which the stress test and the hand-made changes of Step 1 hold. The alternatives, if that argument is not
  worth it: the split and the compare alone (−1.4% and +0.7%), or the split alone, which is what the issue proposes (−1.1%
  and +0.7%). Both leave the lock where it is.
- **D2. No release in this plan.** A header changes, so the change is in the next release (`docs/releasing.md`). v1.5.0's
  notes list flywheel-dag#79 under Not covered, and the next notes move it. The number is for the maintainer to give.

## Steps

Every commit subject is scoped to flywheel-dag#79 in the repo's `type(#N): …` form; the subjects below omit the scope.
Every step after Step 0 ends with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with
`-Werror` (the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

### Step 0 — Approval

The plan is committed as Proposed, and is not pushed until it is approved. A comment on flywheel-dag#79 links it. No code and
no test changes.

**Done when:** `git status` is clean on that commit and the issue carries the link.

Commit: `docs: add plan for taking the lock and the frame off an idle AsyncQueue flush`.

### Step 1 — The flag, the split and the compare, tests first

Three tests join the `AsyncQueue` section of `tests/test_dag_async.cpp`, after `AlternatingEmptyAndNonemptyFlushes`, with
`HookedInt` beside them: an `int` whose copy constructor runs a hook once, and that has no move constructor, so the queue's
moves of it are copies. (A move constructor that throws on purpose draws a clang-tidy finding whichever way it is spelled,
`bugprone-unsafe-to-allow-exceptions` for `noexcept(false)` and `performance-noexcept-move-constructor` for nothing, and a
copy constructor draws none.) The hook is how a test makes a post land at the one point in `flush()` where another thread's
can, after the lock is gone and before the batch is published.

| Test | Asserts |
|---|---|
| `AsyncQueue.APostDuringDeliveryIsDeliveredByTheNextFlush` | a value is queued, and the hook posts a second from inside the delivery's batch build: that flush returns 1 and delivers `[1]`, `pendingCount()` is 1, and the next flush returns 1 and delivers `[2]`, so the flag the first delivery cleared was set again by the post. A third flush returns 0, with `[]` |
| `AsyncQueue.ValuesWhoseDeliveryThrewComeOutWithTheNextArrivals` | two values are queued and the hook throws from the batch build, so the flush throws. A third is posted and delivered alone, the two the throw left behind are queued again (`pendingCount()` is 2), and the next flush returns 2 with `[1, 2]`, which it does only if the delivery left the flag set for them |
| `AsyncQueue.ConcurrentPostsAreEachDeliveredOnceAndInOrder` | a poster thread posts 0 to 19,999 to a queue that cannot fill while the test thread flushes until the poster is done, then joins it and flushes once more: the batches add up to 0 to 19,999, in order, none missing and none twice. The last flush is for posts that finished before it, which the flag must not miss |

All three pass on v1.5.0's code: they pin what the flag must not change. The third is a stress test with a fixed assertion
and no timing in it, as `AsyncInput.ThreadSafety_ConcurrentPostAndFlush` is, and it runs under ThreadSanitizer in this
step. What pins the rest of the design is in the suite already, and no test changes:

- the empty-batch refresh and the one shared `[]`: `EmptyFlushReturnsTheSameValuePointer`,
  `EmptyFlushRefreshesToEmptyNotStaleBatch`, `BatchValueSurvivesALaterEmptyFlush`, `AlternatingEmptyAndNonemptyFlushes`;
- the delivery: `AllValuesDeliveredInOrder`, `FlushReturnsDeliveredCount`, `FlushReturnsZeroWhenEmpty`,
  `FlushInvalidatesDownstream`, `MaxQueueSizeDropsOldestValues`, and the engine's queue cases in `EngineSources`;
- the allocations: `IdleAsyncQueuesAllocateNothing` and `QueueArrivalAllocatesOnlyItsBatch` in `test_value_slot.cpp`.

Then the change goes in: the flag with its `static_assert`, `deliverArrivals()`, the compare, and the comments of the
code it touches. What the compare saves is a reference count that goes up and down by the same one, which no test can
read, so it is held by what it must not change (the first group above) and by the hand-made changes.

Hand-made changes, each on a scratch copy of `include/` with `test_dag_async.cpp` (with the three tests) and
`test_value_slot.cpp` compiled against it, each suite run whole, and a suite that dies or hangs run test by test under a
20 s watchdog. The control changes nothing. The failing column is what the suites read against the prototype, and again
against the committed code, which gave the same rows:

| Change | Fails |
|---|---|
| none (the control) | none |
| `post()` never sets the flag | 19: 13 of the 17 `AsyncQueue` tests (every one that delivers), `FeedRegistry.PendingCountSumsTheMembers`, four engine cases (`EngineSources.AnAsyncQueueAddedTwiceDeliversItsBatch` and `AnAsyncQueueInTwoRegistriesDeliversItsBatch`, `EngineWakeHook.APostStillWakesARunningEngine`, `EngineNestedCycle.ACallbackThatStepsTheEngineIsRefused`) and `QueueArrivalAllocatesOnlyItsBatch` |
| the delivery never clears the flag | `EmptyFlushReturnsTheSameValuePointer` |
| `flush()` ignores the flag, and delivers every time | `EmptyFlushReturnsTheSameValuePointer` and `IdleAsyncQueuesAllocateNothing` |
| the flag cleared after the batch is published, outside the lock | `APostDuringDeliveryIsDeliveredByTheNextFlush` and `ValuesWhoseDeliveryThrewComeOutWithTheNextArrivals`. v1.5.0's suite passes it |
| the delivery stores `false`, in the lock or after it, in place of `!queue_.empty()` | `ValuesWhoseDeliveryThrewComeOutWithTheNextArrivals`. v1.5.0's suite passes it |
| the flag stored from `!queue_.empty()` after the lock is released | none in 600 plain runs of the stress test. Under ThreadSanitizer the stress test reports a data race in `deque::push_back`, and the control reports none |
| the idle path never rebinds `value_` | 6: `EmptyFlushReturnsTheSameValuePointer`, `EmptyFlushRefreshesToEmptyNotStaleBatch`, `BatchValueSurvivesALaterEmptyFlush`, `AlternatingEmptyAndNonemptyFlushes`, `APostDuringDeliveryIsDeliveredByTheNextFlush`, `ConcurrentPostsAreEachDeliveredOnceAndInOrder` |
| the compare inverted | the same 6 |
| the rebind allocates a fresh empty batch | `EmptyFlushReturnsTheSameValuePointer` |
| `markDirty()` omitted | the four engine cases above |
| `notifyDownstream()` omitted | `FlushInvalidatesDownstream` |
| `drain_.clear()` omitted | `AlternatingEmptyAndNonemptyFlushes`, `APostDuringDeliveryIsDeliveredByTheNextFlush`, `ConcurrentPostsAreEachDeliveredOnceAndInOrder`, `ValuesWhoseDeliveryThrewComeOutWithTheNextArrivals` |
| the swap omitted | 17: 11 `AsyncQueue` tests, `FeedRegistry.PendingCountSumsTheMembers`, the four engine cases and `QueueArrivalAllocatesOnlyItsBatch` |
| the batch never published | 15: 10 `AsyncQueue` tests, the four engine cases and `QueueArrivalAllocatesOnlyItsBatch` |
| the delivery returns 0 | `FlushReturnsDeliveredCount`, `AlternatingEmptyAndNonemptyFlushes`, `APostDuringDeliveryIsDeliveredByTheNextFlush`, `ValuesWhoseDeliveryThrewComeOutWithTheNextArrivals` |

Two of the changes pass v1.5.0's suite and fall to the new tests, which is what the tests are for. The rebind's saving is not
a change any test can see, and the rows for the compare are what hold its effect.

**Done when:**

- against v1.5.0's headers the three new tests pass, and with the change they pass and no other test changes its result;
- each hand-made change fails the tests in its row, and the control none;
- `AsyncQueue<double>::flush()` in `bench_hot_path` reads `ldrb`, `tbz`, two `ldr`, `cmp` and `b.eq` before its return on
  the idle path, with no stack adjustment and no call, and its arrival path is a branch to `deliverArrivals()`;
- `bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`, which does not change;
- the GCC 13.3 build and `ctest` in `ubuntu-dev` pass, with `-Werror=author -Werror=deprecated`;
- `test_dag_async` passes under `tsan-macos-arm64`, and the concurrent test with `--gtest_repeat=20`;
- the committed code's `flush()` is the prototype's instruction for instruction.

Commit: `perf: skip the lock when no value is queued, and keep the arrival path out of line`.

### Step 2 — The comments

- The block comment over `AsyncQueue` says what the two paths are and what each costs: that `flush()` reads a flag, the
  flag's invariant and who writes it, that an idle flush takes no lock and builds no frame, what a post that races a flush
  does, and that the delivery is out of line. The `idle-queues` and `queue-arrivals` rows are named as what prices them.
- `arrivals_`, `deliverArrivals()`, the comment over the drain deque and the comments in `flush()` were written with Step 1,
  so that no commit leaves one false: the one over the drain deque no longer says the idle path is where a local deque
  would cost an allocation, and says what a throw leaves in `drain_`. This step reads them again beside the block comment.
- `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: none describes the queue's locking, and "feed threads
  call `post()` (mutex-guarded)" still holds.
- No test changes: comments only.

**Done when:** each comment states what is true after Step 1, and `test_comment_refs` passes.

Commit: `docs: say what an idle AsyncQueue flush reads and what it takes`.

### Step 3 — Close

The plan gets its Outcome and its Status, and is pushed with Steps 1 and 2: once, `git fetch` first, never forced. CI is
not waited for, and a run is looked at only once it has finished. After the push, unless Step 1's machine-code check
read the prototype's, the committed code is timed at the 16 alignments against v1.5.0's headers as under "What it costs".
The results go in a closing comment on flywheel-dag#79, which is then closed by hand. No code and no test changes.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release** (D2).
- **`AsyncInput<T>::flush()`'s idle path,** which takes the lock and stores `hasPending_` and `skipped_` on every idle flush,
  with the delivery in the same frame, and `ReplayQueue<T>::flush()`'s, which has the queue's rebind. `bench_hot_path` has no
  row for an idle input, so that plan starts with one: flywheel-dag#134.
- **`AsyncQueue::make(name, 0)`,** where `post()` pops an empty deque: flywheel-dag#133, found while reading `post()`.

## Self-review — risks and assumptions

- **The concurrency argument is the new risk.** It is under "The fix", and four things hold it: the invariant has one
  writer under one lock; the two tests that make a post land inside a delivery, one of them where the flag has to survive a
  throw; the stress test, under ThreadSanitizer; and the hand-made changes. One of those, the flag stored after the lock
  is released, survives 600 plain runs of the stress test, because the window is a few instructions wide, and ThreadSanitizer
  kills it, by the unlocked read of `queue_`. So the stress test is evidence and ThreadSanitizer is a check on it; the proof
  is the argument that every writer holds the lock.
- **Relaxed, not acquire and release.** The two cost the same on this machine (`ldaprb` against `ldrb`: −55.63% and −55.69%
  on `idle-queues`), so the choice is made on what the flag does. It gates a lock and publishes nothing, and a reader that
  saw an acquire would look for the data it guards.
- **A flush that reads the flag clear while a post is in flight delivers that value a cycle later.** So did a flush that
  took the lock a moment before the post did. `post()` signals the wake hook after the store, so the next cycle runs without
  another post.
- **Measured on one machine and one timed compiler.** Apple clang 21 on an M4 Pro, where the lock is a call into a library.
  On x86-64 and with GCC an uncontended lock and unlock may cost less, and the saving with it. The direction is the code's:
  the idle path loses the lock, the frame and the atomics, and gains one byte load, on every compiler read above.
- **The noise.** The control reads −0.15% to +0.15% on `idle-queues` once, so a change of 1% is real there and the 55% is not
  in question. On `queue-arrivals` it reads −0.40% to +0.37% once and −1.95% to +0.80% in rotation, so the 0.5% to 0.7% the
  split costs there is at the edge of what the method sees, at 14 to 16 of 16 alignments in the same direction. That is why
  the plan does not rest on the split alone.
- **The compare is three instructions on the path the flag made short.** It earns them on the rebind path, where the first
  idle flush after a delivery would otherwise do the atomics on a block it already holds, and on libc++ only.
- **`[[gnu::noinline]]`** is GCC's and Clang's spelling, which the engine already uses (`dag.hpp`, `dag_reduce.hpp`).
- **Assumptions:** `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is up;
  `tsan-macos-arm64` is configured.

## Progress

| Step | Status | Notes |
|---|---|---|
| 0 — Approval | Done | Committed as Proposed; approved by Rob on 2026-12-19 as written, D1 and D2 at their defaults |
| 1 — The flag, the split and the compare, tests first | Done | Mac: full build and `ctest` 150 of 150 with the CI flags and the clang-tidy tests, `bench_hot_path --invariants` matches, `flush()` is the prototype's instruction for instruction, `test_dag_async` clean under ThreadSanitizer (the stress test 20 times). GCC 13.3: build and `ctest` 150 of 150. GCC 15.2 compiles both async test files with no diagnostic, on aarch64 and at x86-64-v3. The hand-made changes gave the table's rows against the committed code. The hook is a copy constructor and the stress test flushes until the poster is done, as the text above now says |
| 2 — The comments | Done | The block comment over `AsyncQueue` and the drain deque's member comment; the rest were written with Step 1. Mac: full build and `ctest` 150 of 150 with the CI flags |
| 3 — Close | Done | The Outcome, the push, the closing comment on flywheel-dag#79 |

## Outcome

Done on `main`, not released. flywheel-dag#79 is closed by hand after the push, with a comment that links this file.

| Commit | Step | What |
|---|---|---|
| `7ef625b`, `f81280f` | 0 | the plan, and its approval |
| `0df55ca` | 1 | the flag, `deliverArrivals()`, the compare, and the three tests |
| `5b7c32e` | 2 | the block comment over `AsyncQueue`, and the drain deque's comment |
| this commit | 3 | this Outcome |

**The numbers stand for the committed code.** In `bench_hot_path` the committed `AsyncQueue<double>::flush()` is the
prototype's, instruction for instruction (36 lines of normalised disassembly, no difference): `ldrb`, `tbz`, two `ldr`,
`cmp` and `b.eq` before the return on the idle path, no stack adjustment and no call, and a branch to `deliverArrivals()`
on an arrival. `deliverArrivals()` is the prototype's too, but for three `adrp`/`add` pairs that load a vtable's address,
which sit where the two binaries' layouts put them. So the committed code was not timed again, and the figures under
"What it costs" are its figures: `idle-queues` 237.5 to 105.4 ns a cycle (−55.7%, slower at none of the 16 alignments,
each row once and in rotation), `queue-arrivals` +0.00% once and −0.11% in rotation, the idle path 37 instructions to 8.

**Step 1, tests first.** The three new tests pass against v1.5.0's headers, and the three of them 200 times in a row.
With the change the 17 `AsyncQueue` tests and the 21 in `test_value_slot` pass, and no other test changes its result.

**The hand-made changes,** on a scratch copy of `include/` with the committed tests compiled against it, gave the rows of
the table in Step 1 test for test, and none for the control. The flag cleared after the batch is published and the
delivery storing `false`, in the lock or after it, pass v1.5.0's suite (checked again against the committed code) and
fall to the new tests. The flag stored from `!queue_.empty()` once the lock is released survives 600 plain runs of the
stress test again, which now flushes until the poster is done, and fails 5 runs of 5 under ThreadSanitizer with a data
race in `deque::push_back`, where the control is clean 5 of 5.

**The gates, Apple clang 21 and CMake 4.4.5 here.**

- Configure with `-Werror=author -Werror=deprecated` printed no diagnostic and each build no warning. `ctest` passed
  150 of 150 after Step 1 and after Step 2, the clang-tidy tests among them.
- `bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`, which did not change.
- `test_dag_async` under `tsan-macos-arm64`: 156 tests and no report, and the concurrent test 20 times, no report.
- GCC 13.3 in `ubuntu-dev`: build with no warning and `ctest` 150 of 150, after Step 1 and again on the final tree.
- GCC 15.2 in a throwaway `ubuntu:26.04`: `test_dag_async.cpp` and `test_value_slot.cpp` compile with `-Wall -Wextra
  -Wpedantic -Werror` and no diagnostic, on aarch64 and at `-march=x86-64-v3`. Nothing else of the suite was built there.

**Where the work differs from the approved plan.**

- `HookedInt`'s hook is a copy constructor, and the type has no move constructor, so the queue's moves of it are copies.
  A move constructor that throws on purpose drew a clang-tidy finding either way: `performance-noexcept-move-constructor`
  without a specifier and `bugprone-unsafe-to-allow-exceptions` with `noexcept(false)`. The tests assert the same things.
- The stress test flushes until the poster is done and not 2,000 times, which is the shape `stressConcurrentReads` has
  in the same file, and puts every post against a flush.
- The comments of the code Step 1 touched were written with Step 1, so that no commit leaves one false. Step 2 is the
  block comment over `AsyncQueue` and the drain deque's member comment.
- One commit the plan did not list: `f81280f`, which records the approval in Status and Progress.

**Left for later.**

- The release (D2). v1.5.0's notes list flywheel-dag#79 under Not covered, and the next notes move it.
- flywheel-dag#133 (`make(name, 0)`, where `post()` pops an empty deque) and flywheel-dag#134 (`AsyncInput::flush()`'s
  idle path, which needs an idle-input row in `bench_hot_path` first).
- The x86-64 and GCC timings. Their code was read, and not timed.
- CI is not waited for: it runs on the push, and a run is looked at once it has finished.
