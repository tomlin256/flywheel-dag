# A Malformed Snapshot Is Refused Before the Restore Changes Anything

**Status: Implemented.** D1 to D7 were adopted. See Outcome for validation and its limits.

Closes [flywheel-dag#99](https://github.com/tomlin256/flywheel-dag/issues/99).

This plan is the third of five that change the restores, which land in the order flywheel-dag#88, flywheel-dag#98,
flywheel-dag#99, flywheel-dag#101 and flywheel-dag#100. flywheel-dag#88's plan
(`docs/plans/larger_window_snapshot_fix_plan.md`) makes `RollingStats`, `DelayNode`, `RollingMinMaxNode` and
`OutlierGateNode` read every key before they change anything (its D3); flywheel-dag#98's
(`docs/plans/smaller_window_snapshot_fix_plan.md`) has `RollingMinMaxNode` save its ticks counted from the oldest sample
it covers. This plan is measured on a prototype of both fixes, and starts once both have landed. flywheel-dag#100 builds
on the rows of stateful nodes that this plan adds (D7).

## Problem

`IStatefulNode::restoreState()` throws `std::runtime_error` for an absent key, "rather than silently leaving the node in
a half-restored state". Three kinds of snapshot that no node saves break that promise: one that lacks a key, one whose
key holds a value of another type, and a `RollingMinMaxNode` snapshot whose deques do not hold together, which the
restore can read past the end of. Three more restore into a state the node cannot be in, or one it cannot go on from:
a 64-bit node's own greatest value, a `RollingMinMaxNode` tick near 2^64, and a `RollingStats` count other than its
samples'. And the errors name the key alone, not the node whose snapshot holds it.

Measured at `7d5e656` with Apple clang 21, and on a prototype of flywheel-dag#88's fix: each of the 14 classes that
derive `StatefulNodeBase`, and the four templates at `int` as well as at `double` (18 rows), takes 20 samples and is
saved to a `JsonFileStateStore`. The snapshot is changed and restored into a node of the same class that has taken
samples of its own, beside a twin that is never restored, and the two are compared by the snapshot each then saves and
by their next value. Rerun on a prototype of flywheel-dag#88's and flywheel-dag#98's fixes, the three tables below and
the in-memory figures come out the same. flywheel-dag#98's fix changes only the ticks a `RollingMinMaxNode` saves, and
so the state a restored one saves and what one given `maxDeq.ticks` of `[2.5]` gives next, and the `warm` of a
`DelayNode` restored with fewer samples than its delay.

**A key that is absent.** Of the 51 keys and sub-bags, each dropped in turn, every restore throws `std::runtime_error`
naming the key, and 27 change the node first:

| Node | Keys | Changed before the throw at `7d5e656` | With flywheel-dag#88's fix |
|---|---|---|---|
| `RollingStats` | 6 | 5: without `M2`, `count`, `mean`, `prevMean` or `prevStddev`, the samples and the stats read before it | none |
| `ZScoreNode`, `OutlierGateNode` | 7, 9 | 5 and 8: their `RollingStats`', and the gate's flag | none |
| `RollingMinMaxNode` | 5 | 1: without `tick`, both deques | none |
| `DelayNode<double>`, `<int>` | 2 each | 1 each: without `warm`, the samples | none |
| `EWMANode` | 2 | 1: without `initialized`, the average, so the next sample gives 16.75 where the twin gives 3 | the same |
| `DeltaNode<double>`, `<int>` | 2 each | 1 each: without `hasPrev`, the previous sample, so at `double` the next sample gives −25.5 where the twin gives 3 | the same |
| `RateLimiterNode<double>`, `<int>` | 2 each | 1 each: without `hasEmitted`, the last value emitted | the same |
| `LatchedDebounceNode` | 2 | 1: without `count`, the latch | the same |
| the other six rows | 8 | none | none |

The other six read their one key first, or all of theirs: `WindowNode` at both types, `RollingSumNode`,
`EWMATickRateNode`, `ThresholdNode<double>` and `DebounceCountNode`. None of the errors names the node, and a key in
a sub-bag, the stats of a `ZScoreNode` or an `OutlierGateNode`, is named without the sub-bags it is in:
`INodeState: key absent: 'count'`.

**A value of another type.** Neither store checks what a key holds. `JsonFileStateStore` passes nlohmann's conversions
through: they throw `nlohmann::json::type_error`, which is not a `std::runtime_error`, for a string, an array or `null`
where a number is read, and they take some values that are not of the type read. A node at an integral type converts
each saved double with `static_cast<T>`, which truncates a fraction and is undefined beyond the type's range. Each of
the 48 keys that hold a value is given values of another type, and values of its own type that the node may not hold:
332 cases. With flywheel-dag#88's fix:

| The key holds | Keys | Given | What happens |
|---|---|---|---|
| a number | 19 | `"x"`, `true`, `null`, `[1.0]` | `type_error` |
| | | `2.5`, `1e30`, `−1e30` | restores: a double, for 17 keys; at `int`, `DeltaNode`'s `prev` and `RateLimiterNode`'s `lastEmitted` truncate `2.5` to 2, and their conversion of `±1e30` is undefined (UBSan, at the restore's `static_cast`) |
| a count | 7 | `"3"`, `null` | `type_error`, 2 of the 14 after a change |
| | | `true`, `false` | restores as 1 and 0 |
| | | `−1`, `−0.5`, `2.5`, `1e30` | restores as 2^64 − 1, 0 and 2; `1e30` is undefined (UBSan, in nlohmann's `from_json.hpp:425`) |
| | | `3.0` | restores as 3; at `RollingMinMaxNode`'s `tick`, it leaves the deques holding ticks from after it |
| true or false | 10 | `1`, `0`, `"true"`, `null` | `type_error`, 20 of the 40 after a change |
| an array | 12 | `"x"`, `5`, `["x"]`, `[true]`, `[null]`, `{}` | `type_error` |
| | | `[2.5]`, `[1e30]` | restores: an array of doubles, for 7 of the 8 that hold doubles; at `int`, `WindowNode`'s and `DelayNode`'s samples truncate `2.5`, and their conversion of `1e30` is undefined; `RollingMinMaxNode`'s ticks truncate or are undefined, `minDeq.values` holds one value for four ticks, and `minDeq.ticks` one tick for four values, which the restore reads past |

That is 202 cases that throw an exception that is not a `std::runtime_error`, 22 of them after a change; 59 that restore
a value the node's state cannot hold; and 71 that restore a value of the key's own type, of which the fix restores 62
and refuses 9, whose `RollingStats` count then differs from the number of its samples (D6). A count takes `true` as 1
on the Mac because `std::size_t` is `unsigned long` there and `std::uint64_t` is `unsigned long long`, so nlohmann
converts a count through its generic arithmetic path (`from_json.hpp:409`), which takes a boolean; where the two are
one type, as on 64-bit Linux, it goes through `get_arithmetic_value()` (`from_json.hpp:72`), which throws. The Linux
path is read from the source, not measured. A JSON file holds `null` for a double that is not finite, which no restore
takes back (flywheel-dag#104).

`InMemoryStateStore` holds each value in a `std::any` as the type it was set as, and throws `std::bad_any_cast`, not a
`std::runtime_error`, when a node reads another: the snapshot of a node of another class, saved under the name.
Measured with a stand-in node that writes `initialized` as a double: an `EWMANode` given it throws `std::bad_any_cast`
with its average already the snapshot's, and gives 50 at its next sample, where a node left as it was gives 1.

**A `RollingMinMaxNode` deque the node could not have saved.** Each deque is saved as two lists, `values` and
`ticks`: the samples that may yet be the window's min or max, and the tick at which each was taken. The pushes leave
both lists of one length, and the ticks whole numbers below `tick`, each greater than the one before. The restore
reads `ticks[i]` for each value, converts it with `static_cast<std::size_t>`, and trusts the order. A node of 4 that
has taken 1, 2 and 1.5 is given 17 snapshots, most of them the one a node of 4 saves after 10, 20 and 15 with one
thing changed, and runs 60 more pushes beside its twin. At `7d5e656`, and the same with flywheel-dag#88's fix:

| The snapshot | What happens |
|---|---|
| a deque's values longer than its ticks (4 cases, the issue's among them) | the restore reads past the end of the ticks: AddressSanitizer reports a heap-buffer-overflow, a read of 8 bytes, in `RollingMinMaxNode::doRestoreState()`, in each. Without it, three restore, and the fourth, 1,000 values for 2 ticks, throws the ring buffer's `std::logic_error` with the deque part-filled |
| a deque's ticks longer than its values (2 cases) | restores, and ignores the extra ticks |
| a tick of −1, −0.5, 1.5 or 1e30 | restores; the conversion of −1 and of 1e30 is undefined (UBSan, at the restore's `static_cast`), −0.5 becomes 0 and 1.5 becomes 1 |
| a tick equal to `tick` | restores; the entry stays one push past its window |
| the max deque's one entry from tick 50, at a `tick` of 3 | restores; 100 reads as the max for 48 pushes, though the node's window never held it |
| ticks out of order, or repeated (3 cases) | restores; at a `tick` of 10, with the min deque's ticks `[9, 6, 7, 8]` or `[9, 9, 9, 9]`, the second push throws the ring buffer's `std::logic_error`: the deque holds more entries than its window has ticks, and the eviction, which looks at the front alone, does not see it |
| six entries at one tick, or six from after `tick` | the restore throws the ring buffer's `std::logic_error` with the deque part-filled |

**A 64-bit node's own greatest value.** A node at an integral type saves `static_cast<double>` of each value it holds. A
double holds every value of a type of up to 53 bits, but `std::int64_t`'s greatest, 2^63 − 1, only rounded to 2^63,
and `std::uint64_t`'s to 2^64, neither of which the type holds, and the restore's `static_cast<T>` of them is undefined.
Measured on a prototype of flywheel-dag#88's and flywheel-dag#98's fixes: the four templates at `std::int64_t`, holding
the type's greatest value, saved to a `JsonFileStateStore` and restored into a node of their own. UBSan reports the
conversion of 9.22337e+18 in each of the four restores. Apple clang on arm64 converts it to the greatest value, so the
node restores what it saved; x86-64's conversion gives the least (read from the instruction's definition, not measured).
Above 2^53 a 64-bit value is rounded when it is saved, which is flywheel-dag#103.

**A `RollingMinMaxNode` tick near 2^64.** A push evicts an entry once `idx + window <= tick`, and flywheel-dag#88's
restore keeps an entry while `idx + max(window, 1) >= tick`: near 2^64 both sums wrap. flywheel-dag#98's save writes a
tick of at most `max(window, 1)`, so no node saves such a snapshot, but one written by hand, or damaged, can hold any
tick a count holds. Measured with both fixes: a node of 4096 given a snapshot at a tick of 2^64 − 4096, with entries
4096 and 2048 samples before it, beside one given the same snapshot at a tick of 4096. Both give (2, 6.18) at the first
push. At the second the first gives (2, 2.36) where the other gives (2, 6.18): the first push's entry, at 2^64 − 4096,
wraps to 0 when the window is added to it, and the second push evicts it.

**A `RollingStats` count other than its samples'.** `count` is saved beside the samples, and is always the number of
them. The restore takes it as saved, and `filled()` and the stats read it. Measured with both fixes: a `RollingStats` of
3 saved after 20 samples, its snapshot restored as saved and with `count` made 2, 4 or 1000. Each restores, and reports
`filled()` 2, 4 and 1000 of its 3 samples, and a standard deviation of 4.41, 2.55 and 0.14 where the snapshot as saved
gives 3.12; the mean is the same. A node of 5 saved after 3 samples does the same, and with a count of 1000 reports
`filled()` 1000, more than its window. The next sample sets both right; until then, a reader of `filled()` or of the
stats sees a window the node does not hold.

## The fix

**Every restore reads every key, and checks every value it refuses, before it changes anything (D1).** `EWMANode`,
`DeltaNode<T>`, `RateLimiterNode<T>` and `LatchedDebounceNode`, the four that flywheel-dag#88 leaves, read their keys
into locals first, as the other ten do with that plan.

**The stores refuse a value of another type, and every error names the node, the sub-bags and the key (D2).**
`JsonFileStateStore`'s getters take what the setter of their type writes and throw `std::runtime_error` for anything
else: a number for a double, `true` or `false` for a bool, a whole number from 0 below 2^64 for a count, written as an
integer or as `3.0` (D3), and an array of numbers for a vector. `InMemoryStateStore`'s value knows its key, and throws
`std::runtime_error` in place of `std::bad_any_cast`. Each store names a node's bag `node 'n'`, and a bag names a
sub-bag it holds after itself, so each error says where the key is:

```
INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key absent: 'count'
INodeState: node 'range': key 'tick' holds -1, where a whole number from 0 is read
INodeState: node 'recent': key 'buf' holds a string at index 3, where an array of numbers is read
INodeState: node 'smooth': key 'initialized' holds a value of another type, where true or false is read
```

**A node at an integral type takes every value it saves, and refuses any other (D4).** `DeltaNode<T>`,
`RateLimiterNode<T>`, `WindowNode<T>` and `DelayNode<T>`, at an integral `T`, take a whole number from `T`'s least value
to the double `T`'s greatest rounds to, and restore that double as `T`'s greatest. They refuse a fraction, and a number
beyond those, whose conversion is undefined. At any other `T` nothing changes.

```
DeltaNode 'delta': the snapshot's 'prev' holds 2.5, which the node's type cannot hold
WindowNode 'recent': the snapshot's 'buf' holds 1e+30 at index 3, which the node's type cannot hold
```

**`RollingMinMaxNode` refuses a deque it could not have saved, and goes on from any tick as from its window (D5).**
Before anything changes, each deque's values and ticks must be of one length, and its ticks whole numbers below `tick`,
each greater than the one before. The node then keeps the entries in its window, as flywheel-dag#88's D2 does, and
counts their ticks from the oldest sample its window covers, as flywheel-dag#98's save writes them. The second error
below is one line, wrapped here:

```
RollingMinMaxNode 'range': the snapshot's 'minDeq.values' and 'minDeq.ticks' differ in length, 3 and 1
RollingMinMaxNode 'range': the snapshot's 'maxDeq.ticks' holds -1 at index 0, where each is a whole number below its
    'tick' of 3 and greater than the one before it
```

**`RollingStats` refuses a count other than the number of samples its snapshot holds (D6).** `ZScoreNode` and
`OutlierGateNode` restore through theirs.

```
RollingStats 'stats': the snapshot's 'count' is 1000, where the number of samples in its 'buf' is 3
```

**The tests that hold every class read one list (D7).** `tests/stateful_node_rows.hpp` has a row for each class that
derives `StatefulNodeBase`, and for the four templates at `std::int64_t` as well, and `test_stateful_restore_list` holds
it to the classes in the headers, as `test_stateful_node_list` holds the discovery test's, so a class added later is
tested too.

**What does not change:** the snapshots' keys and what a node saves; every push path, and so everything
`bench_hot_path` runs; a snapshot of the right types that the node could have saved, which restores as before, `3.0`
for a count included.

A prototype on a scratch copy of the headers, flywheel-dag#88's and flywheel-dag#98's fixes included, with the tests of
Steps 1 to 3 on scratch copies of `tests/test_json_state_store.cpp` and a new `tests/stateful_node_rows.hpp`:

- The 12 new tests fail on flywheel-dag#88's and flywheel-dag#98's fixes, but for `AnIntegerNodeTakesBackWhatItSaves`,
  which fails there under UBSan alone, and pass with this one; the 27 tests already in the suite pass with both. Each
  step's tests fail on the step before it (the tables in Steps 1 to 3).
- The dropped-key survey: each of the 51 cases throws `std::runtime_error` naming the node, and none changes it. The
  type survey: 270 of the 332 throw `std::runtime_error` naming the node, and none changes it, the 9 of D6 among them;
  the other 62 restore.
- The 17 malformed deques: each restore throws `std::runtime_error` naming the node and the key, and the node then saves
  what its twin saves and gives what it gives.
- The JSON suite, `test_dag_state_store` and `test_engine_state` run clean under AddressSanitizer and UBSan.
- The 18 other suites that include `dag_timeseries.hpp` or `dag_state_store.hpp` pass: `test_dag_state_store`,
  `test_engine_state`, `test_engine_stateful_discovery`, `test_stateful_node_base`, `test_timeseries`,
  `test_aad_timeseries`, `test_dag_reduce_timeseries`, `test_window_status_integration`, `test_lazy_invalidation`,
  `test_clean_inputs`, `test_dag_graph`, `test_value_slot`, `test_aad_gradient_node`, `test_aad_reverse`,
  `test_aad_tangent_node`, `test_aad_tape`, `test_dag_reduce` and `test_reduction_node`.
- `tests/check_stateful_node_list.cmake` with the new parameter passes on the rows, and fails on a copy without a row,
  naming the class; without it, it passes on the checkout as it does today.
- `tests/check_comment_refs.cmake` passes with `OPEN_ISSUES` 31, 81 and 103, and fails without 103.
- clang-tidy 23 with the repo's `.clang-tidy` finds nothing in the units of the JSON suite, `test_dag_state_store` and
  `test_engine_state`, the headers and `tests/stateful_node_rows.hpp` included.

## What it costs

Nothing on the hot path: `restoreState()`, the stores' getters and the bags' construction alone change, and
`bench_hot_path` never calls them. A restore checks each key's type once, each saved value of an integral node once,
each of `RollingMinMaxNode`'s ticks once, and a `RollingStats` count once; the JSON store builds each node's place,
`node 'n'`, once per restore, and each sub-bag's when it is read; the in-memory store builds it at the save. A snapshot
refused that restored before costs the program its start from that snapshot, and until flywheel-dag#100 is fixed, the
nodes before the refusal in the store's order are restored and the rest are not.

Measured with flywheel-dag#100's restore probe (a copy, `cost.cpp`, that can also give the nodes longer names): 10,000
nodes with windows of 1,000, each full, saved to each store and restored into a fresh graph. Each time is the median of
three sessions' medians of 5 restores (six sessions for the mixed graph, whose median is the mean of the middle two),
with the two builds alternating in each session; Apple clang 21, `-O2`. The 5 restores of one session spread over 1.5
to 8.6 ms in memory, but for one session with a restore of 52.9 ms, and over 5.6 to 23.8 ms in JSON.

| Graph | Store | flywheel-dag#88's and flywheel-dag#98's fixes | With this plan |
|---|---|---|---|
| `RollingStats`, named `n0` to `n9999` | `InMemoryStateStore` | 15.9 ms | 16.2 ms |
| | `JsonFileStateStore` | 1,349.8 ms | 1,353.7 ms |
| `RollingStats`, names of 38 to 41 characters, past the short-string buffer | `InMemoryStateStore` | 16.2 ms | 16.3 ms |
| | `JsonFileStateStore` | 1,377.5 ms | 1,377.5 ms |
| 2,000 each of `RollingStats`, `RollingSumNode`, `DelayNode<double>`, `WindowNode<double>` and `RollingMinMaxNode` | `InMemoryStateStore` | 25.15 ms | 25.8 ms |
| | `JsonFileStateStore` | 1,096.1 ms | 1,102.1 ms |

The peak memory a restore holds beyond the fresh graph does not change: 162.5 MB for the `RollingStats` graph's JSON
restore and none for its in-memory one; 146.1 MB and 15.7 MB for the mixed graph's. The probe does not time the save,
where the in-memory store builds each node's place beside the copy of its samples.

## Decisions to confirm

- **D1. Each restore reads every key into locals, and checks what it refuses, before it changes anything.** It is the
  form `RollingSumNode`'s restore has, and flywheel-dag#88's D3 gives four more; the dropped-key test holds it for
  every class, a later one included. The alternative is a transaction in `StatefulNodeBase::restoreState()`: restore
  into a copy of `State` and assign it on success. It would hold a node by construction, but it copies `State` at
  every restore, which allocates for the five classes with a buffer, and it does not reach what three restores change
  outside `State`: `RateLimiterNode`'s cached value, and the inner nodes that `ZScoreNode` and `OutlierGateNode`
  restore through. Those would still need the read-first order.
- **D2. The stores check a value's type, and their errors name the node and each sub-bag down to the key.** Only the
  store sees the JSON type and knows the key, so it checks and throws `std::runtime_error`. To name the node, each store
  builds a node's bag with its place, `node 'n'`, a bag builds a sub-bag with its own place and `, sub-bag 'k'`, and a
  value refers to its bag's place, so an error is built at the throw from strings built once per bag. The alternative is
  to catch the error where a store restores a node and throw it again with the node's name. It cannot name the
  sub-bags, which only the bag that reads them knows, so the bag would carry its path anyway; it would name the node
  twice in a node's own refusal, which names it already (`RollingMinMaxNode 'range': …`), unless it told the two
  apart; and it builds every message twice. What the place costs: one string per bag, which the restore of 10,000
  nodes does not show (What it costs); and a bag is built with its place and is neither copied nor moved, since its
  values refer to it. No store copies or moves one: the in-memory store keeps its bags in a `std::unordered_map`, whose
  elements stay where they are built, and the JSON store builds one per node on the stack. Catching nlohmann's and
  `std::any`'s exceptions alone, or widening the contract to `std::exception`, names no key and leaves the values
  nlohmann converts without a word (`true`, `−1`, `2.5` and `1e30` for a count).
- **D3. A count in a JSON file is a whole number from 0 below 2^64, written as an integer or with a fraction's
  notation.** A count written as `3.0` restores today for each of the 7 counts, and a tool that rewrites the file may
  write it, so the notation stays. `true`, `false`, a negative number, a fraction and 2^64 are refused. The
  alternative is integers alone, which refuses a file that restores today.
- **D4. A node at an integral type takes every value it saves, and refuses a fraction and a value beyond them.** It
  saves `static_cast<double>` of its value: a whole number from `T`'s least, 0 or −2^digits, to the double `T`'s
  greatest rounds to, which is the greatest itself up to 53 bits and 2^digits at 64, above every value of `T`. Each
  bound is exact in a double, so the check is exact at both ends; the top one restores as `T`'s greatest, at one
  compare per value (`detail::fromSnapshot()`), so a 64-bit node takes back its own snapshot. A fraction, or a number
  beyond the bounds, is no value the node saved, and its conversion is undefined. Above 2^53 a 64-bit value is rounded
  when it is saved, and restores rounded (flywheel-dag#103): the check takes it as saved. The alternative is to keep
  truncating a fraction and refuse only what is beyond the range.
- **D5. `RollingMinMaxNode` checks the lengths and the ticks, not the order of the values, and counts the ticks it
  keeps from the oldest sample its window covers.** Values longer than their ticks are read past the end, a tick a
  `size_t` does not hold makes the conversion undefined, and a tick from `tick` on or out of order keeps an entry past
  its window or overfills the deque. A deque the node saved can hold its values out of order: a node of 4 that takes
  1, NaN and 0.5 holds 1, NaN, 0.5 in both deques, since no comparison with a NaN pops, so a check on their order would
  refuse a snapshot that `InMemoryStateStore`, which keeps a double as it is, took from the node itself (its JSON
  snapshot holds `[1.0, null, 0.5]`, which flywheel-dag#104 is about). Values out of order give a wrong min or max only
  until the entries leave the window. Entries from before the window are dropped, by flywheel-dag#88's D2, not refused.
  With `reach = max(window, 1)`, `covered = min(tick, reach)` and `oldest = tick − covered`, the restore keeps an entry
  if `tick − idx <= reach`, at `idx − oldest`, and goes on from a tick of `covered`: a snapshot at a tick above its
  window goes on as it would at a tick of `reach`, and no sum in a push nears 2^64. For a snapshot of
  flywheel-dag#98's save `tick` is at most `reach`, `oldest` is 0, and nothing changes. The alternatives are to refuse
  values out of order too, which needs a rule for NaN that the pushes do not have, and to refuse a tick from
  2^64 − `reach` on, a bound that means nothing to a snapshot.
- **D6. `RollingStats` refuses a count other than the number of samples its snapshot holds.** The node's count is
  always that number, and `filled()` and the stats read it, so a snapshot with another is no state the node could
  have saved. The check is one compare. Two keys that disagree with the samples in other nodes stay as they are:
  `RollingSumNode`'s `sinceRecompute` beyond its samples, which the restore clamps to them, since any split of the
  samples between the front and the back is a state the node can hold (flywheel-dag#86's design); and a `DelayNode`
  warm with fewer samples than its delay, which the restore makes not warm (flywheel-dag#98's D1). The alternative is to
  take the number of samples and ignore the key, which restores a snapshot no node saved without a word.
- **D7. The tests that hold every class read one list, `tests/stateful_node_rows.hpp`, held by
  `test_stateful_restore_list`; flywheel-dag#88's four dropped-key tests stay.** A row builds a node of its class under
  a name, at a size among 0, 1 and 3 that its `make()` takes, with an input of its own; gives it its k-th sample; and
  compares two values, NaN equal to NaN. The four templates have a row at `std::int64_t` as well as at `double`, whose
  samples cycle through the type's least and greatest values, so that every test that reads the rows holds an integral
  node at both ends. This plan's dropped-key, type and round-trip tests read it, and so does flywheel-dag#100's test of
  every class, which registers no list of its own. Each case is built from the class's own `saveState()`, so a test
  needs no snapshot written by hand. `tests/check_stateful_node_list.cmake` takes an `OPENER`, the line that opens the
  code to read, so one script holds both lists. flywheel-dag#88's tests check a snapshot written by hand, with values
  chosen to show a half-restore at once, and stay. The alternatives are a test per node, which a new node does not get,
  and a list in each suite, each with a registration of its own.

## Steps

Every commit subject is scoped to flywheel-dag#99 in the repo's `type(#N): …` form; the subjects below omit the scope.
Steps 1 to 4 end with a full build and a full `ctest` run of `relwithdebinfo-macos-arm64`, both green, with `-Werror`
(the default), the CI flags `-Werror=author -Werror=deprecated`, and the tree's clang-tidy tests on.

Hand-made changes, in Steps 1 to 3: each on a scratch copy of the fixed headers, with the JSON suite,
`test_dag_state_store` and `test_engine_state` compiled against it and each run whole under a 120 s watchdog, and a
control that changes nothing. The JSON suite names its temporary directories from `std::rand()`, never seeded, so two
copies run at once need a `TMPDIR` each (flywheel-dag#105). Measured on the prototype with the tests of Steps 1 to 3; a
test from a later step that also fails is named after "from Step N". `test_engine_state` fails under none of them, and
`test_dag_state_store` under one, named in its row.

### Step 0 — Approval

The plan is committed as Proposed and pushed with the work, once approved. A comment on flywheel-dag#99 gives its path.

**Done when:** `git status` is clean on that commit and the issue carries the path.

Commit: `docs: add plan for refusing a malformed snapshot`.

### Step 1 — Every key read first, every absent key named with its node, and a node's greatest value taken back

- `dag_timeseries.inl`: `EWMANode`, `DeltaNode<T>`, `RateLimiterNode<T>` and `LatchedDebounceNode` read their keys into
  locals before they change anything. `detail::fromSnapshot<T>()` (declared in `dag_timeseries.hpp`) converts a saved
  double to `T`, the double `T`'s greatest rounds to as `T`'s greatest, and the four integral restores convert through
  it; its comment cites flywheel-dag#103, and `OPEN_ISSUES` in `tests/CMakeLists.txt` gains 103.
- `dag_state_store.hpp` and `.inl`: `MapNodeState` and `detail::JsonNodeState` are built with their place, and are
  neither copied nor moved; `detail::JsonValue`, which throws for an absent key, refers to its bag's place.
  `InMemoryStateStore::save()` and `JsonFileStateStore`'s save and restore build a node's bag as `node 'n'`, and
  `sub()` builds a sub-bag as its bag's place and `, sub-bag 'k'`. The errors for an absent key and an absent sub-bag
  begin `INodeState: <place>: `.

In `tests/stateful_node_rows.hpp` (new), namespace `stateful_node_rows`: `StatefulSubject`, a node, how to give it its
k-th sample and how to compare two of its values; `StatefulNodeRow`, a class's name, whether its numbers are integers,
its sizes and how to build a node; `sameValue<T>()`, `firingInput<T>()`, `sample<T>()` and `row<Out, In>()`; and
`everyStatefulNode()`, 18 rows. A row's callables that capture nothing are function pointers, not `std::function`s,
whose copy GCC 15 reports when it holds an empty lambda (`docs/engine_rules.md`).

In `tests/test_json_state_store.cpp`: `subject()`, a node of a row at its largest size; `statesOf()`, the states a node
and its twin save; `savedAfterTwenty()`; `keysOf()`, the paths of a state's keys, its sub-bags and the keys in them
included, and `keysAlong()`, the keys on a path; `expectRefused()`: a snapshot written to a file and restored into a
node that has taken 0 or 3 samples, beside a twin that took the same, throws `std::runtime_error` naming the node
(`'n'`, or `'n.` for a node inside it), each sub-bag down to the key and the key, and the node then saves what the twin
saves and gives what it gives for 10 more samples; `expectRestores()`; `savedGate()` and two `expectGateRefusedWith()`,
one for each store, which hold an `OutlierGateNode`'s error to the letter; and `Writer`, a stand-in node that saves
under a name what it is given.

| Test | Asserts |
|---|---|
| `JsonStoreTests.EveryStatefulNodeRefusesASnapshotThatLacksAKey` | for each of the 18 rows, the state saved after 20 samples with each of its keys and sub-bags dropped in turn, 51 snapshots, each restored after 0 and after 3 samples: `expectRefused()`; and the whole snapshot restores into a node that has taken 3, which then saves it |
| `JsonStoreTests.AnIntegerNodeTakesBackWhatItSaves` | each of the four rows at `std::int64_t`, at each of its sizes, after each of the first 12 samples of its cycle, 96 cases: the state saved and restored into a node of its own, which then saves what was saved and gives what the saved node gives for 6 more samples |
| `JsonStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn` | an `OutlierGateNode` named `gate`, given its snapshot without its stats' count, or without the stats, throws `INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key absent: 'count'` and `INodeState: node 'gate', sub-bag 'zscore': sub-bag absent: 'stats'`, to the letter |
| `InMemoryStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn` | `gate`, given by `Writer` an empty stats sub-bag, or no z-score sub-bag, throws `INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key absent: 'buf'` and `INodeState: node 'gate': sub-bag absent: 'zscore'` |

`tests/check_stateful_node_list.cmake` takes `OPENER`, which defaults to the discovery test's `TEST(...)` line, and
reads the code from that line to the first closing brace in column 0. `tests/CMakeLists.txt` registers
`test_stateful_restore_list` beside `test_stateful_node_list`, at the top level as it is, with `TEST_FILE`
`tests/stateful_node_rows.hpp` and `OPENER` `inline std::vector<StatefulNodeRow> everyStatefulNode()`. It passes on the
rows, and fails on a copy without the `EWMATickRateNode` row: `inline std::vector<StatefulNodeRow> everyStatefulNode()
does not build 1 of the 14 classes that derive StatefulNodeBase: EWMATickRateNode`.

Measured on the prototype, against flywheel-dag#88's and flywheel-dag#98's fixes:

| Test | Fails before the fix with |
|---|---|
| `EveryStatefulNodeRefusesASnapshotThatLacksAKey` | all 102 cases: none names the node, and the 26 that drop a key or a sub-bag inside a sub-bag name no sub-bag. 11 change the node first: `EWMANode` without `initialized`, `DeltaNode` at both types without `hasPrev` and `RateLimiterNode` at both without `hasEmitted`, each after 0 and after 3 samples, and `LatchedDebounceNode` without `count` after 3 (after 0 its latch holds the snapshot's already). Each of the 11 saves another state than its twin; after 3 samples `EWMANode`, `DeltaNode` at both types, `RateLimiterNode<std::int64_t>` and `LatchedDebounceNode` also give another value. Under UBSan: the conversion of 2^63 to `std::int64_t`, the saved greatest value, in each of the four integral restores, and the negation of the least value in `RateLimiterNode<std::int64_t>`'s `std::abs()`, once its restore has set `lastEmitted` alone |
| `AnIntegerNodeTakesBackWhatItSaves` | passes on the Mac, where the conversion of 2^63 gives the greatest value. Under UBSan, run alone, it reports that conversion in each of the four restores; in the whole suite the dropped-key test reports them first. Where the conversion gives the least value, as x86-64's does, it fails (not measured) |
| `JsonStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn` | `INodeState: key absent: 'count'` and `INodeState: sub-bag absent: 'stats'` |
| `InMemoryStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn` | `INodeState: key absent: 'buf'` and `INodeState: sub-bag absent: 'zscore'` |

Then the fix.

| Change | Fails |
|---|---|
| none (the control) | none; built as CI's sanitizer workflow builds it, none under UBSan |
| `EWMANode`: `ewma` set before `initialized` is read | `EveryStatefulNodeRefusesASnapshotThatLacksAKey`; from Step 2, `EveryStatefulNodeRefusesAValueOfAnotherType` and `InMemoryStoreTests.RefusesAKeyOfAnotherType` |
| `DeltaNode<T>`: `prev` set before `hasPrev` is read | `EveryStatefulNodeRefusesASnapshotThatLacksAKey`; from Step 2, `EveryStatefulNodeRefusesAValueOfAnotherType` |
| `RateLimiterNode<T>`: `lastEmitted` set before `hasEmitted` is read | the same two |
| `LatchedDebounceNode`: `latched` set before `count` is read | the same two |
| `InMemoryStateStore::save()`: a node's bag given no place | `InMemoryStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn`; from Step 2, `InMemoryStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` and `RefusesAKeyOfAnotherType` |
| `JsonFileStateStore::restore()`: a node's bag given no place | `EveryStatefulNodeRefusesASnapshotThatLacksAKey` and `JsonStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn`; from Step 2, `EveryStatefulNodeRefusesAValueOfAnotherType` and `JsonStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `JsonNodeState::sub()`: a sub-bag given its bag's place | the same four |
| `MapNodeState::sub()`: a sub-bag given its bag's place | `InMemoryStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn`; from Step 2, `InMemoryStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| JSON: an absent key's error without the place | `EveryStatefulNodeRefusesASnapshotThatLacksAKey` and `JsonStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn` |
| in memory: an absent key's error without the place | `InMemoryStoreTests.AnAbsentKeysErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `fromSnapshot()`: the top double converted (`<=` for `<`) | none in a plain build on the Mac, where the conversion of 2^63 gives the greatest value. Built as CI's sanitizer workflow builds it, the suite stops in `EveryStatefulNodeRefusesASnapshotThatLacksAKey` at the conversion |
| `fromSnapshot()`: the top double restored as the greatest − 1 | `AnIntegerNodeTakesBackWhatItSaves`; from Step 2, `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` |
| `WindowNode<T>`: the samples converted with `static_cast` | as the top double converted: under UBSan alone |
| `check_stateful_node_list.cmake`: `OPENER` ignored | `test_stateful_restore_list`: `found no TEST(StatefulDiscovery, CastWorksOnEveryStatefulNodeType) in` the rows' header |

**Done when:** against flywheel-dag#88's and flywheel-dag#98's fixes the new tests fail as in the first table, the
round-trip test under UBSan, and the rest pass; with the fix all pass, and the suite runs clean under UBSan; each
hand-made change fails the tests in its row that exist by this step, and the control none; the full build prints no
warning and `ctest` passes, `test_stateful_restore_list`, `test_stateful_node_list` and `test_comment_refs` included;
`bench_hot_path --invariants` matches `benchmarks/expected_invariants.txt`.

Commit: `fix: read every key first, name the node in an absent key's error, and take back a node's greatest value`.

### Step 2 — The stores check a value's type, and an integral node its values

- `dag_state_store.hpp` and `.inl`: `JsonValue`'s four getters check the JSON type and throw `std::runtime_error`
  naming the place, the key, the value (a number, `true`, `false` or `null` as written, otherwise its kind) and what is
  read; a vector names the index of the first element that is not a number, in the one pass that reads it. `MapValue`
  takes its key and its bag's place at construction, and reads through `get<T>()`, which throws the same, the value
  named as "a value of another type", in place of `std::bad_any_cast`.
- `dag_timeseries.hpp` and `.inl`: `detail::holdsSnapshotValue<T>()`, true for every double at a `T` that is not
  integral, and at an integral `T` for a whole number from `T`'s least to `static_cast<double>` of its greatest;
  `detail::checkSnapshotValue<T>()` and `checkSnapshotValues<T>()`, which throw naming the node and the key;
  `detail::snapshotNumber()`, a double as the shortest text that reads back as it. `DeltaNode<T>`, `RateLimiterNode<T>`,
  `WindowNode<T>` and `DelayNode<T>` call them before they change anything.

| Test | Asserts |
|---|---|
| `JsonStoreTests.EveryStatefulNodeRefusesAValueOfAnotherType` | for each row's state after 20 samples, each key that holds a value given each value of another type, restored after 0 and after 3 samples (`expectRefused()`), 446 cases: a number given a string, `true`, an array or an object; a count a string, `true`, `null`, −1 written as an integer and as `−1.0`, 2.5 and 2^64; true or false a number, a string or `null`; an array a string, a number, an object, or itself with its last element a string or `true`; and at `std::int64_t` a number given 2.5 and 1e30, and an array itself with its last element 2.5 or 1e30. The state with each count written with a fraction's notation, `4.0` for 4, restores, and the node then saves the state as saved |
| `JsonStoreTests.AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` | a `DeltaNode` at `int`, `unsigned`, `std::int64_t` and `std::uint64_t` restores its type's least value, and the double its greatest rounds to, as the least and the greatest: a sample equal to it then gives 0. It refuses the doubles next beyond them, whose conversion is undefined: −2^31 − 1 and 2^31 at `int`, −1 and 2^32 at `unsigned`, −2^63 − 2048 and 2^63 + 2048 at `std::int64_t`, −1 and 2^64 + 4096 at `std::uint64_t` |
| `JsonStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` | `gate`, given its snapshot with its stats' mean a string, throws `INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key 'mean' holds a string, where a number is read` |
| `InMemoryStoreTests.RefusesAKeyOfAnotherType` | `Writer` saves under a node's name what it is given: an `EWMANode` given `ewma` as a bool, or `initialized` as a double, a `DebounceCountNode` given `count` as a double, and a `WindowNode` given `buf` as a double each throw `std::runtime_error` that begins `INodeState: node '<name>': key '<key>' holds `; the `EWMANode` then gives its twin's value, the `DebounceCountNode` stays below its count, and the `WindowNode` stays empty |
| `InMemoryStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` | `gate`, given by `Writer` a stats' buf that is a number, throws `INodeState: node 'gate', sub-bag 'zscore', sub-bag 'stats': key 'buf' holds a value of another type, where an array of numbers is read` |

The JSON type test leaves out `null` for a number: a JSON file holds `null` for a double that is not finite, and
whether that should restore as NaN is flywheel-dag#104.

Measured on the prototype, against Step 1:

| Test | Fails before the fix with |
|---|---|
| `EveryStatefulNodeRefusesAValueOfAnotherType` | all 446 cases. 360 throw nlohmann's `type_error`, which is not a `std::runtime_error`; 86 restore: each of the 7 counts given `true`, −1, `−1.0`, 2.5 or 2^64, and the four templates at `std::int64_t` given 2.5 or 1e30. 84 of the 86 leave the node saving another state than its twin, and 71 of them giving another value. Under UBSan: nlohmann's conversion of `−1.0` to a count (`from_json.hpp:425`), and the negation of the least value in `RateLimiterNode<std::int64_t>`'s `std::abs()` after a restore it should have refused. Where `std::size_t` is `std::uint64_t`, a count given `true` throws `type_error` instead (read from nlohmann's source) |
| `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` | the 8 values beyond the four types' ranges restore: the four below the least are converted with undefined behaviour (UBSan, in `fromSnapshot()`), and the four above the greatest restore as the greatest. The 8 at the ends restore as they should |
| `ATypeErrorNamesTheNodeAndTheSubBagsItIsIn`, both | nlohmann's `type_error` and `std::bad_any_cast` |
| `RefusesAKeyOfAnotherType` | each of the 4 restores throws `std::bad_any_cast` |

Then the fix.

| Change | Fails |
|---|---|
| `JsonValue`: a type error without the place | `EveryStatefulNodeRefusesAValueOfAnotherType` and `JsonStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `MapValue`: a type error without the place | `InMemoryStoreTests.RefusesAKeyOfAnotherType` and `InMemoryStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `JsonValue::asDouble()`: no type check | `EveryStatefulNodeRefusesAValueOfAnotherType` and `JsonStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `asBool()`: no type check | `EveryStatefulNodeRefusesAValueOfAnotherType` |
| `asSizeT()`: any integer taken, a negative one included | the same |
| `asSizeT()`: a fraction truncated | the same |
| `asSizeT()`: 2^64 taken (`<=` for `<`) | the same |
| `asSizeT()`: no number with a fraction's notation taken | the same |
| `asSizeT()`: one from −1 taken (`d >= -1.0` for `d >= 0.0`) | the same |
| `asVecDouble()`: no array check | the same |
| `asVecDouble()`: the first element alone checked | the same |
| `asVecDouble()`: no element checked | the same |
| `JsonValue`: the error names no key | `EveryStatefulNodeRefusesAValueOfAnotherType` and `JsonStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `MapValue::get()`: `std::any_cast`'s own `std::bad_any_cast` | `InMemoryStoreTests.RefusesAKeyOfAnotherType` and `InMemoryStoreTests.ATypeErrorNamesTheNodeAndTheSubBagsItIsIn` |
| `MapValue`: given no key | the same two |
| `DeltaNode<T>`: `prev` not checked | `EveryStatefulNodeRefusesAValueOfAnotherType` and `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` |
| `RateLimiterNode<T>`: `lastEmitted` not checked | `EveryStatefulNodeRefusesAValueOfAnotherType` |
| `WindowNode<T>`: samples not checked | the same |
| `DelayNode<T>`: samples not checked | the same |
| `holdsSnapshotValue<T>()`: `T`'s least refused (`>` for `>=`) | `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` and `AnIntegerNodeTakesBackWhatItSaves` |
| `holdsSnapshotValue<T>()`: `T`'s greatest refused (`<` for `<=`) | the same two, `EveryStatefulNodeRefusesASnapshotThatLacksAKey` and `EveryStatefulNodeRefusesAValueOfAnotherType` |
| `holdsSnapshotValue<T>()`: below 2^digits, which refuses a 64-bit node's greatest | the same four |
| `holdsSnapshotValue<T>()`: up to twice `T`'s greatest taken | `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` |
| `holdsSnapshotValue<T>()`: a fraction taken | `EveryStatefulNodeRefusesAValueOfAnotherType` |
| `checkSnapshotValues<T>()`: the first value alone checked | the same |
| `checkSnapshotValue<T>()`: the error names no key | the same |

**Done when:** against Step 1 the new tests fail as in the first table and the rest pass; with the fix all pass, and
the suite runs clean under UBSan; each hand-made change fails the tests in its row that exist by this step, and the
control none; the full build prints no warning and `ctest` passes; `bench_hot_path --invariants` matches
`benchmarks/expected_invariants.txt`.

Commit: `fix: refuse a snapshot value of another type, or one an integral node does not hold`.

### Step 3 — `RollingMinMaxNode` refuses a deque it could not have saved, and `RollingStats` a count

- `RollingMinMaxNode::doRestoreState()` checks both deques after it reads its keys and before it changes anything:
  values and ticks of one length, and each tick a whole number from 0 below 2^64 (`detail::holdsTick()`), below `tick`,
  and greater than the one before. It keeps the entries in its window counted from the oldest sample the window covers
  (D5), and the comment over it says that they fit: at most `max(window, 1)`, whose ticks differ.
- `RollingStats::doRestoreState()` refuses a count other than the number of its samples, after it reads its keys and
  before it changes anything.

| Test | Asserts |
|---|---|
| `JsonStoreTests.RollingMinMaxRefusesADequeItCouldNotHaveSaved` | the snapshot a node of 4 saves after 10, 20 and 15, with one key changed, 10 cases: the min deque's values or ticks one longer, the max deque's values or ticks one shorter; a max tick of −1, 0.5 or 1e30; one equal to `tick`; ticks out of order, and repeated. Restored into a node of 4 that has taken 1, 2 and 1.5: the restore throws `std::runtime_error` that begins `RollingMinMaxNode 'mm': ` and names the key, and the node saves what its twin saves and gives what it gives for 10 more pushes. The snapshot unchanged restores, and the node then saves it |
| `JsonStoreTests.RollingMinMaxGoesOnFromAnyTickAsFromItsWindow` | a node of 4096 given a snapshot at a tick of 2^64 − 4096, with entries 4096 and 2048 samples before it, saves what one given the same snapshot at a tick of 4096 saves, and gives what it gives for three windows of pushes |
| `JsonStoreTests.RollingStatsRefusesACountOtherThanItsSamples` | the state a `RollingStats`, a `ZScoreNode` and an `OutlierGateNode` of 3 save after 20 samples, with the stats' count of 3 made 2, 4 or 1000, restored after 0 and after 3 samples, 18 cases: `expectRefused()` |

Measured on the prototype, against Step 2:

| Test | Fails before the fix with |
|---|---|
| `RollingMinMaxRefusesADequeItCouldNotHaveSaved` | all 10 snapshots restore, and each leaves the node saving another state than its twin and giving another value at the next push. Under AddressSanitizer the two whose values are longer than their ticks read past the end of the ticks, a heap-buffer-overflow in the restore, a read of 8 bytes each; under UBSan, the conversion of the tick −1, the first of the two it cannot convert (UBSan reports each place once) |
| `RollingMinMaxGoesOnFromAnyTickAsFromItsWindow` | the second push gives (2, 2.36) where the node at 4096 gives (2, 6.18) |
| `RollingStatsRefusesACountOtherThanItsSamples` | all 18 restore, each leaving the node saving another state than its twin; 16 give another value within 10 samples, all but the `OutlierGateNode`'s with a count of 2 or 4 after 0 samples |

Then the fix.

| Change | Fails |
|---|---|
| `RollingMinMaxNode`: the lengths not compared | `RollingMinMaxRefusesADequeItCouldNotHaveSaved` |
| a tick a `std::size_t` does not hold taken | the same |
| a tick from `tick` on taken | the same |
| `tick` itself taken (`>` for `>=`) | the same |
| a repeated tick taken (`<` for `<=`) | the same |
| the order of the ticks not checked | the same |
| the max deque not checked | the same |
| the min deque not checked | the same |
| the error for a tick names no node | the same |
| the ticks and the tick taken as saved | `RollingMinMaxGoesOnFromAnyTickAsFromItsWindow` |
| the ticks counted from the window's oldest sample, the tick taken as saved | `RollingMinMaxGoesOnFromAnyTickAsFromItsWindow`, flywheel-dag#98's `RollingMinMaxSnapshotCountsItsTicksFromTheOldestSampleItCovers` and flywheel-dag#88's `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` |
| an entry one sample older than the window kept | flywheel-dag#88's `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn` |
| the ticks counted from `tick − reach`, which wraps for a `tick` below it | `RollingMinMaxRefusesADequeItCouldNotHaveSaved`, flywheel-dag#88's `RollingMinMaxTakesASnapshotOfALargerWindowAtItsOwn`, and flywheel-dag#98's `RollingMinMaxContinuesFromASnapshotOfItsOwnWindow` and `RollingMinMaxFillsOnFromASnapshotOfASmallerWindow`; in `test_dag_state_store`, flywheel-dag#98's `AGateOnFilledOrIsWarmWaitsForARestoredNode` and `RollingMinMaxFillsOnFromASnapshotOfASmallerWindow` |
| `RollingStats`: the count not compared | `RollingStatsRefusesACountOtherThanItsSamples` |
| `RollingStats`: the count compared after the samples are taken | the same |
| `RollingStats`: the count's error names no node | the same |

**Done when:** against Step 2 the new tests fail as in the first table and the rest pass; with the fix all pass, and
the suite runs clean under AddressSanitizer and UBSan; each hand-made change fails the tests in its row, and the
control none; the full build prints no warning and `ctest` passes; `bench_hot_path --invariants` matches
`benchmarks/expected_invariants.txt`.

Commit: `fix: refuse a RollingMinMaxNode deque, or a RollingStats count, the node could not have saved`.

### Step 4 — The comments

- `IStatefulNode::restoreState()` (`dag_state_store.hpp`) says that it throws `std::runtime_error` naming the node, and
  leaves the node as it was, when a key is absent, holds a value of another type, or holds a value the node refuses,
  which the node's class comment names. `INodeState::Value::as<T>()` says what each getter reads, and that it throws
  naming the node, each sub-bag down to the key, and the key. `MapValue`'s, `MapNodeState`'s, `JsonValue`'s and
  `JsonNodeState`'s comments say what they hold, that a bag is built with its place, which its values refer to, and
  that it is neither copied nor moved.
- `StatefulNodeBase`'s block (`dag_timeseries.hpp`) says that `doRestoreState()` reads every key, and checks every
  value it refuses, before it changes anything.
- The class comments of `WindowNode<T>`, `DeltaNode<T>`, `RateLimiterNode<T>` and `DelayNode<T>` say what they refuse at
  an integral `T`, and that the double `T`'s greatest rounds to restores as the greatest; `RollingMinMaxNode`'s, which
  deques it refuses and that it counts the ticks it takes from the oldest sample its window covers; `RollingStats`',
  that it refuses a count other than its samples'. `fromSnapshot()`'s says that a 64-bit value above 2^53 restores
  rounded, and cites flywheel-dag#103.
- The design principles at the top of `dag_timeseries.hpp` gain a line, after the lines flywheel-dag#88 and
  flywheel-dag#98 add on a snapshot of another window: `restoreState()` throws `std::runtime_error` naming the node,
  and changes nothing, for a snapshot that lacks a key or holds a value of another type under one, and for one the node
  could not have saved: at an integral `T`, a number that no value of `T` is saved as; a `RollingMinMaxNode` deque
  whose values and ticks differ in length, or whose ticks are not whole numbers below the snapshot's tick, each greater
  than the one before; and a `RollingStats` count other than the number of its samples.
- `README.md`, `CLAUDE.md` and `docs/engine_rules.md` do not change: none describes what a restore refuses.

**Done when:** each comment states what is true after Step 3, and `test_comment_refs` passes.

Commit: `docs: say what a restore refuses`.

### Step 5 — Close

Before the push, the GCC 13.3 build and `ctest` of `relwithdebinfo-linux-arm64` in `ubuntu-dev`, with the CI flags.
The plan gets its Outcome and its Status, and is pushed with Steps 0 to 4: once, `git fetch` first, never forced. CI is
not waited for, and a run is looked at only once it has finished. A closing comment on flywheel-dag#99 says what was
seen, and the issue is closed by hand.

Commit: `docs: record the outcome`.

## Not in this plan

- **A release.** Its notes would say that a restore throws `std::runtime_error` naming the node and the key for a value
  of another type, where `JsonFileStateStore` threw nlohmann's `type_error` and `InMemoryStateStore`
  `std::bad_any_cast`; that a count is refused as `true`, `false`, a negative number or a fraction, where nlohmann
  converted it; that a node at an integral type refuses a fraction it truncated; that `RollingMinMaxNode` refuses a
  deque it read past the end of, and `RollingStats` a count other than its samples'; and that every error for a key
  names the node.
- **flywheel-dag#100:** a store's restore that throws part-way leaves the nodes before the throw restored and the rest
  cold. This plan refuses more snapshots, so it throws there more often. Its plan lands last, includes
  `tests/stateful_node_rows.hpp`, and registers no list of its own.
- **flywheel-dag#101:** a restored node takes its source's held value as a sample at the first cycle that brings it
  none. Its plan lands after this one.
- **flywheel-dag#103:** a 64-bit value above 2^53 restores rounded. This plan takes the rounded value as saved.
- **flywheel-dag#104:** a JSON file holds `null` for a double that is not finite, and its restore refuses `null`, so a
  node that holds NaN or infinity saves a snapshot it cannot restore. This plan keeps the refusal, now a
  `std::runtime_error` naming the node and the key, and leaves `null` for a number out of its test.
- **flywheel-dag#105:** the JSON suite names its temporary directories from an unseeded `std::rand()`. The hand-made
  changes here give each run a `TMPDIR` of its own.

## Self-review — risks and assumptions

- **The refusals are new behaviour.** A file that restored a count of `true`, −1 or 2.5, an integral node's fraction,
  or a `RollingStats` count other than its samples', now fails at the restore, and a program that caught
  `nlohmann::json::exception` or `std::bad_any_cast` gets a `std::runtime_error` instead. Each was a value no node
  saves.
- **A snapshot at a tick above its window restores at its window.** Only a snapshot saved before flywheel-dag#98's fix,
  or written by hand, holds such a tick; the node goes on from it as it would have, counting its ticks from the oldest
  sample its window covers. flywheel-dag#98's tests of a snapshot of another window pass unchanged.
- **A bag is built with its place, and is neither copied nor moved.** flywheel-dag#100's plan keeps a bag of each
  node's state for the put-back, in a `std::vector` of `n` bags. On this plan it builds them in a `std::deque` instead,
  each with the place the in-memory store gives a node's bag, since a `std::vector` of them neither default-constructs
  nor moves them, and its JSON restore builds a node's bag with its place. Its tests' expected messages gain
  `node '<name>': `.
- **flywheel-dag#101 lands after this plan** and changes what a restored node takes at its next cycle. The tests here
  give the node and its twin a sample at every cycle, from an input that fires on every set, so they hold either way;
  a refused restore must leave what that fix adds as it was, which the comparisons with the twin check.
- **The dropped-key and type tests compare a node with its twin,** which run the same code on the same samples, so
  they hold under any compiler. They read a node's state through `JsonFileStateStore`, so they hold what the JSON
  store's getters do; `InMemoryStoreTests.RefusesAKeyOfAnotherType` and the in-memory naming tests hold the other
  store's.
- **The integral check is exact at both ends of every type.** The bounds are `T`'s least, 0 or −2^digits, and
  `static_cast<double>` of its greatest, which is the greatest itself up to 53 bits and 2^digits at 64; each is exact
  in a double. `AnIntegerNodeTakesEveryValueOfItsTypeAndNoOther` holds both ends at four types, and
  `AnIntegerNodeTakesBackWhatItSaves` the round trip of the least and the greatest at `std::int64_t`. Above 2^53 a
  64-bit value is rounded when it is saved (flywheel-dag#103), which the check takes as saved.
- **Two hand-made changes are caught under UBSan alone on the Mac:** `fromSnapshot()` converting the top double, and
  `WindowNode` converting without it. Apple clang on arm64 converts 2^63 to the greatest value, so they change no
  result there. Built as CI's sanitizer workflow builds the suite, stopping at the first UBSan report, the suite stops
  at the conversion in the dropped-key test; where the conversion gives another value, as x86-64's does, the
  round-trip test fails on them (not measured).
- **A refused restore leaves the node clean,** as with flywheel-dag#88: `StatefulNodeBase::restoreState()` invalidates
  the node only after `doRestoreState()` returns, and nothing changed.
- **Assumptions:** flywheel-dag#88 and flywheel-dag#98 have landed as their plans say;
  `build/relwithdebinfo-macos-arm64` is configured and current, with clang-tidy on; `ubuntu-dev` is up.

## Outcome

`482def1` implements Steps 1 to 4 together, on the landed window fixes. The 12 new tests cover
both stores. The shared rows exercise all 14 stateful classes and the four integral variants;
removing a row made the coverage check fail by name. Review also identified a non-object JSON
sub-bag: opening it now reports the bag's path instead of blaming a missing key inside it.
The guarantee is per node, not per store: flywheel-dag#100 still covers a later node refusing
after an earlier node has restored.

On macOS arm64 all 146 CTest tests passed, including clang-tidy. The three state-store and engine
state suites passed under AddressSanitizer and UndefinedBehaviorSanitizer, and the benchmark
invariants matched. Configuration used the CI flags; CMake emitted two non-target-directive
warnings in the fetched GoogleTest sources.

The unmodified JSON suite passed in isolation and caught 15 selected changes to read order,
integral endpoints, count notation, and diagnostic names and paths. The prototype's complete
red-first and mutation matrices were not rerun. No Linux build was run locally; Linux validation
is left to CI.
