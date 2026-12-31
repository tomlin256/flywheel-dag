# A Local Socket Transport: Engines in Two Processes on One Host

**Status: done (2026-12-31), released in v1.9.0.** Approved as written, so D1 to D10 stood at their defaults. One
thing was measured before writing: a probe of a Unix domain stream socket on this Mac and in the Linux container
(under "What I read"), because the test design rests on it. What each step found, and where it left the plan, is
under Progress; the result is under Outcome.

Closes [flywheel-dag#141](https://github.com/tomlin256/flywheel-dag/issues/141), in the
[Distributed graphs milestone](https://github.com/tomlin256/flywheel-dag/milestone/7). The contract it implements
was designed in [`distributed_graphs_plan.md`](distributed_graphs_plan.md).

## Problem

`dag::remote` joins two engines through an `ITransport`, and the only one the engine ships,
`InProcessTransport`, joins engines in one process. Two processes on one host have no transport.

## What I read (at `bc368ba`)

- **`send()` is called from two threads.** `Link::pumpOut()` runs on the eval thread (the frame node) and on the
  transport's thread (`onUp`, `onMessage`, `onWritable`), one at a time per link but not per transport. So a
  channel's write side needs a lock of its own, and a `send()` on the eval thread is a system call in a cycle.
- **A link closes and opens its channel from inside `onMessage()`** (`Link::bounce()`, for `Overflow::Detach`).
  So `close()` and `open()` must work on the transport's own thread, inside a handler call, and a close must
  reach the peer as an `onDown` for that link alone.
- **The link's own hello already carries the link name, a protocol version and every edge's type**, and turns a
  mismatch into `LinkState::Refused` on both ends. A transport does not read messages, so it cannot set
  `Refused`; what it can report is up or down.
- **Only `dag_graph.hpp` needs POSIX today**, guarded by `__has_include` and a `FLYWHEEL_DAG_HAS_TO_SVG` macro,
  and its comment says no other header does. `dag_async.hpp` already starts a `std::thread`, so a thread in a
  header is not new.
- **The probe** (a throwaway program, one thread, non-blocking sockets), the same on macOS 27 arm64 and Ubuntu
  (GCC, arm64) unless said:

  | Question | Answer |
  |---|---|
  | `connect()` with no socket file, and with a stale one | `ENOENT`, `ECONNREFUSED`, at once |
  | `bind()` over a stale file | `EADDRINUSE` until the file is unlinked |
  | A second `flock(LOCK_EX \| LOCK_NB)` on one lock file | refused at once |
  | `connect()` before the listener calls `accept()` | returns 0 at once, and the listener is readable at once |
  | Bytes sent | readable by the peer with no wait; a drained peer makes the sender writable with no wait |
  | Default buffer: bytes taken before `EAGAIN` | 8,000 on macOS, 93,000 on Linux |
  | A closed peer | `POLLIN \| POLLHUP` and `recv() == 0` at once |
  | A listener closed with a connection it never accepted | macOS: `recv() == 0`; Linux: `ECONNRESET` |
  | `send()` + `recv()` of 32 bytes, one thread | about 500 ns on macOS, 570 ns on Linux |
  | `sun_path` | 104 bytes on macOS, 108 on Linux |

  So a kernel between the two ends does not need a wait: every effect of one end's call is visible to the
  other end's next call. Two transports stepped in turn from one thread are deterministic.

## The design

One new header pair, `include/flywheel/dag_remote_local_socket.hpp` and `.inl`, in `dag::remote`. No new
dependency, no `.cpp`. `dag_remote.hpp` does not include it: a program that wants it includes it.

```cpp
#include <flywheel/dag_remote_local_socket.hpp>

LocalSocketOptions options;
options.retryInterval = 100ms;      // required: how often an end that is down tries again
options.stallTimeout  = 2s;         // required: how long a peer may refuse bytes before it is down

auto transport = LocalSocketTransport::listen("/run/app/links.sock", options);    // one process
auto transport = LocalSocketTransport::connect("/run/app/links.sock", options);   // each of the others
auto endpoint  = Endpoint::make("worker-3", transport);                           // as with any transport
```

### Sockets and links

- **One path, one listener, one connection per link.** A transport is a listener or a connector on one path. A
  connector makes one connection for each link it opens and names the link in a preamble; the listener hands
  the connection to the end that opened that name. A controller with five workers listens once; each worker
  connects.
- **Why not one shared connection** (D2). It saves a descriptor and a kernel buffer per link, and costs: an
  envelope on every message and control messages for a link's open and close (a close can no longer be a
  close); one link whose peer is slow fills the buffer for all of them, so the slowest link sets the pace and
  `onWritable` goes to every link at once; and one corrupt length loses every link. A connection each costs
  one descriptor and one kernel buffer per link per end (8 KB to about 200 KB at the defaults), and one more
  entry in the `poll()` set. The system calls per message are the same.
- **Either side may start first.** A connector whose `connect()` fails (`ENOENT`, `ECONNREFUSED`, a full
  backlog) tries again every `retryInterval`. A listener waits. A listener that goes takes its connections
  with it, each end is told `onDown`, and the connectors retry until the next listener is there.

### The preamble

The connector sends `"FWDL"`, a `u16` transport version (1) and the link name. The listener answers `"FWDL"`,
its version and one byte: joined, no such link, or busy. `onUp` is told on both ends only after "joined".

| Case | What happens | The link's status |
|---|---|---|
| No end has opened that name on the listener | "no such link"; the connector logs once at `warn` and retries | `Absent`, both |
| The name is already joined | "busy" to the newcomer, logged at `warn`; the first connection stays | first pair unchanged; newcomer `Absent` |
| Bytes that are not a preamble, or another transport version | the listener closes it and logs at `warn`; a connector that reads another version logs and retries | `Absent`, both |
| The transports agree and the links' own protocol versions differ | the transport joins them, and the links refuse each other as they do in process | `Refused`, both |

A reason is logged once per link until the reason changes, so a retry every 100 ms is not a log line every
100 ms.

### The socket path

- **A lock file owns the path.** The listener takes `flock()` on `<path>.lock` for its lifetime. With the lock
  held, a socket file at the path is stale by definition (its owner is gone, and the kernel released its
  lock): the listener unlinks it and binds. Without the lock a live listener and a stale file cannot be told
  apart without a race between two starters.
- **A second listener throws** `std::runtime_error` from `listen()`, naming the path: the lock is taken. It is
  a configuration error, not something to retry.
- **A path too long for `sun_path` throws** `std::invalid_argument` with the limit (104 on macOS, 108 on
  Linux), from `listen()` and from `connect()`.
- A listener unlinks its socket file when it is destroyed and leaves the lock file: unlinking a lock file
  races with the next starter.

### Messages

- A `u32` little-endian length, then the bytes. A length of 0 is a message.
- **A bound on the length**, `maxMessageBytes`, 16 MiB unless set (D5). A received length over it closes the
  connection before a byte of the body is read or a buffer is grown: `onDown`, a `warn`, and a retry. A
  `send()` of a message over it throws `std::length_error` naming the link, the size and the bound: it could
  never be taken, and returning false would have the link try it for ever.
- Each connection keeps one receive buffer and one send buffer, grown to the largest message it has carried
  and never shrunk: no allocation once warm.

### `send()`, room, and a peer that stops reading

- `send()` writes to the socket on the caller's thread, under the connection's write lock, with one
  non-blocking `sendmsg()` of the length and the bytes. All taken: true. None taken: false, and the transport
  watches the socket for room and tells `onWritable`. Part taken, which a stream allows: the rest is copied
  into the connection's send buffer and the answer is true; while a rest is waiting every `send()` is false,
  and `onWritable` follows once it has gone.
- **A peer that stops reading**: when bytes have waited for room for `stallTimeout`, the connection is closed,
  the end is told `onDown`, and it connects again. A peer that is stopped or hung keeps its socket open, so
  the kernel never says. The transport cannot see a peer that has stopped reading while this end has nothing
  to send, and does not need to: nothing is waiting.
- `SO_NOSIGPIPE` on macOS and `MSG_NOSIGNAL` on Linux: a write to a closed peer is an `onDown`, not a signal.
- `sendBufferBytes` sets `SO_SNDBUF`, and 0 leaves the system's (D6).

### The thread, and how a test does without one

The transport's work is one function, a pass: accept, connect what is due, read every readable connection and
tell its handler, flush what waits, close what is closed or stalled. Two ways to drive it:

- **`Drive::Thread`** (the default): a thread of the transport's own runs a pass, then waits in `poll()` for a
  socket, for its wake pipe (a `send()` that was refused, an `open()`, a `close()`), or for the next retry or
  stall deadline. It reads `std::chrono::steady_clock` and nothing else does. Handlers are called from this
  thread only, so "one thread at a time, never inside an earlier call" holds by construction.
- **`Drive::Caller`**: no thread. `step(elapsed)` advances the transport's time by `elapsed` and runs one pass
  on the caller's thread. A test steps two transports and two engines in turn:

  ```cpp
  a.step(); ta->step(); tb->step(); b.step();          // a value crosses
  tb->step(options.retryInterval);                      // and now a retry is due
  ```

  The probe says every effect is visible to the next call, so no test waits. Retry and stall are tested by the
  time a test hands to `step()`, never by a clock.

An exception from a handler leaves through `step()` in `Drive::Caller`, as it leaves `pump()` in
`InProcessTransport`. On the transport's own thread there is nobody to hand it to: it is logged at `error`,
that connection is closed, and the end is told `onDown` and retried.

### Where it does not exist

The header needs `<sys/un.h>`, `<sys/socket.h>`, `<sys/file.h>` and `<poll.h>`. Where they are missing it
declares nothing and still compiles, and `FLYWHEEL_DAG_HAS_LOCAL_SOCKET` is defined where the transport exists,
as `FLYWHEEL_DAG_HAS_TO_SVG` is. **There is no Windows counterpart yet** (D7): Windows has `AF_UNIX`, but
through Winsock, with no `flock()`, no pipe in `WSAPoll()` and no CI leg here to hold it.

## Decisions to confirm

My defaults, each a place to edit before approving.

- **D1. In the engine's headers**, as one opt-in header pair that `dag_remote.hpp` does not include. A library
  of its own would be the repo's first `.cpp` and a second target to install, to keep out a header nobody is
  made to include.
- **D2. One connection per link on one path**, for the costs above.
- **D3. `retryInterval` and `stallTimeout` are required**: `listen()` and `connect()` throw
  `std::invalid_argument` naming the field when either is unset. How soon a peer is down is the
  application's to say, and the engine has no figure worth guessing. `stallTimeout` takes an explicit
  `LocalSocketOptions::never` for a link that should wait for ever.
- **D4. A lock file beside the socket path**, left behind when the listener goes.
- **D5. `maxMessageBytes` defaults to 16 MiB.** It is a bound on damage, not a tuning figure, and a full state
  of a few thousand doubles is far under it. Say if you want it required too.
- **D6. `sendBufferBytes` defaults to the system's.** macOS gives 8 KB, so a larger frame there always takes
  the copy path; the benchmark's frames are far smaller.
- **D7. POSIX only, and no Windows issue opened** unless you want one.
- **D8. A transport-level mismatch reads `Absent`, not `Refused`**, with a `warn`. The alternative is a new
  call on `IChannelHandler`, which changes the contract v1.8.0 released.
- **D9. Released as v1.9.0** at the end of this plan: everything a consumer sees is a new name.
- **D10. The two-process test and benchmark row start the second process themselves** with `posix_spawn`, a
  helper executable built beside them. Nothing in ctest or CI has to start two programs.

## Steps

One commit each, pushed, after a full build and `ctest` on `relwithdebinfo-macos-arm64` with
`-Werror=author -Werror=deprecated`; each header change is also built and its suite run with GCC in
`ubuntu-dev`. Tests first. The suite is `tests/test_remote_local_socket.cpp`, on a socket in a
`std::filesystem::temp_directory_path()` folder of its own, with `Drive::Caller` unless said. It counts
allocations, so it links `allocation_counter.cpp`.

### Step 0 — Approval

Your answers to D1 to D10 go into this file in a second commit.

### Step 1 — Connections, the preamble and whole messages

The header pair with `Drive::Caller` only: `listen()`, `connect()`, `open()`, `close()`, `send()` (all or
nothing for now), `step()`.

- Tests: listener first, and connector first, both reach `onUp` on both ends; no `onUp` before the listener's
  answer; three links on one path each get their own messages; messages arrive whole and in order, an empty
  one and a 1 MiB one included (the receive side must reassemble); the bytes on the socket for a known message
  are a fixed literal, read by a raw socket in the test; `close()` gives the peer `onDown` and this end
  nothing, and a new `open()` gives both `onUp`; a destroyed handler, and a destroyed channel, is an end that
  closed; `close()` then `open()` from inside `onMessage()` joins again (what `Link::bounce()` does); a null
  handler throws; a second `open()` of a name on one transport throws.
- Done: the suite passes on both platforms; `test_headers_alone` covers the new header.

### Step 2 — Room, bounds and a peer that stops reading

Partial writes and the send buffer, `onWritable`, `maxMessageBytes`, `stallTimeout`, `sendBufferBytes`.

- Tests: `send()` until false, then the peer steps and `onWritable` follows, and every message taken arrived
  once and in order; a message larger than the socket's buffer is taken, `send()` is false until it has gone,
  and it arrives whole; a `send()` over the bound throws naming link, size and bound; a raw peer that sends a
  length over the bound gets closed, the end is told `onDown`, and no allocation of that size is made
  (`allocation_counter`); a peer that is not stepped while bytes wait: no `onDown` at `stallTimeout` less one
  tick, `onDown` at `stallTimeout`, then `onUp` again once it steps; `never` never downs; an unset
  `retryInterval` or `stallTimeout` throws naming it; a warm `send()` and a warm receive allocate 0.

### Step 3 — Paths, strangers and retries

The lock file, stale paths, the refusals of the preamble, retry timing and logging.

- Tests: a stale socket file is taken over; a second listener throws naming the path, and the first still
  works; a path one byte over the limit throws with the limit; a connector with no listener makes no attempt
  before `retryInterval` and one at it; a listener destroyed gives every connector's end `onDown`, and a new
  listener gives `onUp` after one interval; a name the listener has not opened stays down and joins once the
  listener opens it; a second connector for a joined name stays down while the first pair still passes
  messages; a raw peer that sends garbage is closed and no handler is called; a raw peer of transport version
  2 is closed, and a connector that meets one stays down; each of those logs one `warn` over ten retries
  (the log capture the suites already use); the listener's socket file is gone after its destructor and the
  lock file is not.

### Step 4 — A thread of its own

`Drive::Thread`, the wake pipe, the destructor, a handler that throws.

- Tests, none of which reads a clock or sleeps: two transports with threads pass 501 messages back and forth
  between two handlers that stop themselves, the test waiting on a `std::promise` the last one sets; the same
  with a `send()` refused for room on the way (a small `sendBufferBytes`), so that the wake pipe and
  `onWritable` are on the path; a transport destroyed while its peer is mid-stream ends its thread and the
  peer is told `onDown`; the last reference to a transport let go inside a handler call, on the transport's
  own thread, does not join itself; a handler that throws is logged at `error` and its end is told `onDown`.
- `tsan-macos-arm64` and `asan-macos-arm64` on the suite, and the threaded tests 20 times under each.

### Step 5 — Links, engines and two processes

No engine code. `tests/test_remote_local_socket_engines.cpp`, and a helper `tests/remote_peer.cpp` built as an
executable the test starts.

- Tests in one process, `Drive::Caller`: two endpoints attach and pass a value each way in the cycles the
  boundary rule says; a hand-written peer whose hello carries another protocol version reads `Refused` on
  both ends; a queue declared `Overflow::Detach` that overflows detaches and attaches again; a listener's
  endpoint destroyed and rebuilt reads `Absent` then `Attached` with `attaches == 2`.
- Tests with two processes, `Drive::Thread`, engines in `run()`: the test starts the peer, passes 501 values
  back and forth and stops; it kills the peer with `SIGKILL` and its status callback reads `Absent`; it starts
  the peer again and reads `Attached` with `attaches == 2` and the peer's current value. Each wait is a
  `run()` that an output callback stops. A ctest `TIMEOUT` bounds a hang and decides no result.
- Whatever `test_sanitizer_coverage` asks of a new executable is done in this step.

### Step 6 — Benchmark

Two rows in `bench_remote`, beside `loopback` and with its graph:

- `socket`: two engines in this process, a listener and a connector in `Drive::Caller`, stepped by hand. What
  the system calls cost, with no scheduler in the figure.
- `two-process`: the second engine in a process the benchmark starts, both in `run()`, strictly alternating,
  so the exact columns are deterministic. What a round trip through the scheduler costs.

Bars: `allocs/cycle=0` on both, counted in the benchmark's process; `socket` has `loopback`'s `callbacks` and
`checksum` exactly, and `test_bench_remote_invariants` holds that pair as it holds `no-link` and `idle-link`;
the three existing rows' exact columns do not change; `bench_hot_path` is not touched. Times are recorded in
the Outcome with the machine's load, and carry no bar: from the probe I expect `socket` at `loopback` plus
about 2 µs, and `two-process` in the tens of microseconds. If `two-process` cannot give the same exact columns
on every run, I stop and bring you the figure before it goes into the expected file.

### Step 7 — Docs and an example

The contract goes in the comment block of the new header. `dag_graph.hpp`'s sentence that no other header
needs POSIX is rewritten to name this one. README: the header map, and "Two processes" under "Two engines".
`examples/two_processes.cpp`: one program that is the controller or the worker by its argument, and starts its
own worker when given none, so that ctest runs it as it runs `two_engines`. `docs/engine_rules.md` gains
nothing unless a trap turns up that the header cannot carry; `test_claude_md_budget` holds it either way.

### Step 8 — Release and close

v1.9.0 by `docs/releasing.md` (D9). Closing comment on flywheel-dag#141, then close it by hand.

## Designs I rejected

- **One connection shared by every link** (D2).
- **A test that waits for the kernel** with a poll loop or a timeout: the probe shows there is nothing to wait
  for, and the global rule forbids it.
- **Telling a stale path from a live one by connecting to it**: two processes that start together both find
  it stale and one unlinks the other's socket.
- **Linux's abstract socket namespace**, which has no stale file: macOS has none.
- **A writer thread with a queue**, so that `send()` never makes a system call: it costs a copy and a wake-up
  system call per message to save one, and puts a second queue behind the outbox that already conflates.
- **`SOCK_SEQPACKET`**, which keeps message boundaries: macOS does not implement it for `AF_UNIX`.
- **`epoll` and `kqueue`**: two code paths for a set of a few descriptors that `poll()` handles.
- **A heartbeat**: a local socket reports a closed peer at once, and a peer that is open and not reading is
  caught by `stallTimeout`. A heartbeat is the network transport's (flywheel-dag#142).

## Self-review — risks and assumptions

- **Only the probe is measured.** The 0-allocation bars and the benchmark figures are designs. If a bar cannot
  be met I stop and bring you the figure.
- **A system call on the eval thread.** Each frame sent is one `sendmsg()` in the cycle, about 0.5 µs by the
  probe. The alternative is in the rejected list with its cost; Step 6 gives the real figure, and if it is
  worse than a writer thread would be I bring you both before going on.
- **Descriptor lifetime.** `send()` runs on another thread than the one that closes a connection. A descriptor
  is closed only under the connection's write lock, so a `send()` cannot write to a number the kernel has
  given to something else. tsan does not see this class of bug; the design has to hold it, and the Step 4
  test that destroys a transport mid-stream is the only test that leans on it.
- **The transport destroyed from its own thread** is the kind of case that works until it deadlocks. It has a
  test of its own in Step 4.
- **`stallTimeout` and a slow reader.** A peer that is only slow, with a `stallTimeout` set too short, flaps:
  down, up, full state, down. That is why it is required and has no default. The outbox already conflates
  while there is no room, so a generous value costs nothing but the time to notice a hung peer.
- **A message over the bound flaps too**: the `send()` throws on whichever thread built the frame. On the eval
  thread it leaves the cycle, as any exception from an output does; on the transport's thread it is logged
  at `error` and the link goes down and comes back each `retryInterval`. Loud, bounded in rate, and not
  recoverable without a larger bound, which the message names.
- **Two processes in a test** is new to this repo. A peer that dies before it attaches would hang a `run()`;
  the test's status callback also stops on a peer that exits, and the ctest `TIMEOUT` is the last resort.
  Under CI's load the test is slower, not different: nothing in it depends on how long anything takes.
- **macOS and Linux differ at the edges** (the probe's `ECONNRESET` row). Every read error is treated as a
  close, so the difference is not visible above the transport; the Linux half of each step is run in
  `ubuntu-dev` to hold that.
- **No authentication.** Whoever can open the socket path can attach. The path's directory permissions are the
  application's; the header says so.
- **Size.** One header pair, eight steps. Steps 1 to 4 each leave `main` releasable, since nothing includes the
  header but its own suite.
- **Public repo.** Examples use invented names and no application's.

## Progress

- [x] Step 0 — approved as written (Rob, 2026-12-31): D1 to D10 at their defaults.
- [x] Steps 1 to 3 — the transport under `step()` (2026-12-31), as one commit: connections, the preamble, room,
  bounds, the path and the refusals are one state machine, and a commit that held a third of it would have held
  code no test reached. `test_remote_local_socket`, 31 tests, one thread, no clock; 173 of 173 on
  `relwithdebinfo-macos-arm64` and on `relwithdebinfo-linux-arm64` (GCC 13.3), clang-tidy included on both.
  Where it differs from the plan:
  - **`Drive` is not here yet.** The transport has `step(elapsed)` and no thread; Step 4 adds the option.
  - **A transport that is destroyed closes its sockets**, and a listener its hold on the path, whoever still
    holds a channel: a channel shares the transport's state, so that its `send()` has something to refuse.
  - **A listener closes a connection that has not named its link within `stallTimeout`**: without it a process
    that connects and says nothing holds a descriptor for as long as it likes.
  - **After a refused `send()` a smaller message may be taken**: the socket had no room for the first and has
    for the second. The contract allows it, and a link's outbox sends in order either way.
  - **`onWritable` is told only to an end that had a `send()` refused.** A large message that drains with no
    send refused meanwhile tells nobody.
  - **A handler destroyed while its channel lives is found at the next `step()`**, not when it happens: a
    `weak_ptr` that expires tells no one. A channel that is destroyed closes its end at once.
  - **"No allocation of that size is made" is not asserted.** `allocation_counter` counts allocations and not
    their sizes. The test holds what can be seen: a length of 2^32 − 1 closes the connection and tells the end
    `onDown`. In the code the bound is checked before the buffer is grown.
  - **The suite's sockets are under `/tmp`**, not `std::filesystem::temp_directory_path()`: a socket's path is
    at most 103 bytes on macOS, and its temporary folder is over half of that.
  - **`check_include_cleaner.cmake` gained an allowance** for the header pair, as `dag_graph.hpp` has: the tool
    asks for the SDK's and glibc's internal headers (`sys/_types/_iovec_t.h`, `bits/types/struct_iovec.h`)
    where the code includes the POSIX ones.
  - A connector with no listener logs at `info`, once: either side may start first, so it is not a warning.
- [x] Step 4 — a thread of its own (2026-12-31). `LocalSocketOptions::drive`: `Drive::Thread`, the default, and
  `Drive::Caller`. `test_remote_local_socket` is 37 tests: five with threads, each waiting on a promise a
  handler keeps, and one more stepped. 173 of 173 on both trees. Under `tsan-macos-arm64` and
  `asan-macos-arm64` the suite and the five threaded tests 20 times more: no finding. The suite 30 times in a
  row on each platform: 30 passes.
  - **Every retry waits `retryInterval`, a lost connection's too.** Steps 1 to 3 tried a lost connection again
    at once, which with a handler that throws, or a peer that closes as soon as it has joined, is a loop at
    the speed of a handshake. A connector's end still connects at once when it is opened.
  - **A listener that cannot accept** (no descriptor left) logs once and looks again after `retryInterval`,
    and its thread stops waiting on the listening socket meanwhile, where it would otherwise spin. Found
    while writing the thread's wait; `AListenerThatCannotAcceptSaysSoOnceAndLooksAgainAfterTheInterval`
    lowers `RLIMIT_NOFILE` to make it happen. Linux keeps the connection queued and macOS drops it, and the
    test holds for both.
  - The stall and retry timers are tested stepped only: under a thread they are the same code with
    `steady_clock` as the time, and a test of them would have to wait on a clock.
- [x] Step 5 — links, engines and two processes (2026-12-31). `test_remote_local_socket_engines`, 5 tests. No
  engine or transport code changed. 175 of 175 on both trees; the suite 30 times in a row on each platform, and
  10 times under `tsan-macos-arm64` and `asan-macos-arm64`: all pass, no finding, and no process left behind.
  - **No `tests/remote_peer.cpp`.** The second process is the test program itself, started again with
    `--peer <path>` by `posix_spawn`. D10's point stands, that nothing in ctest or CI starts two programs; a
    second executable would have been one more target for every tree and for `test_sanitizer_coverage` to hold,
    for forty lines that have to agree with the test anyway.
  - The far process ends itself if its peer goes without telling it to stop, so a test that dies leaves nothing
    running.
  - The transport-level refusal is in Steps 1 to 3's suite. Here a hand-written peer with protocol version 2 is
    joined by the transport and refused by the link, which reads `Refused` and sends it the reason.
- [x] Step 6 — benchmark (2026-12-31). `bench_remote` has `socket` and `two-process`; 177 of 177 on both trees;
  both suites 10 times more under `tsan-macos-arm64` and `asan-macos-arm64`, no finding; `bench_hot_path
  --invariants` equal to its file.

  | Row | macOS arm64, three runs (ns/cycle) | Linux arm64 in `ubuntu-dev`, one run |
  |---|---|---|
  | `loopback` | 486, 498, 519 | 477 |
  | `socket` | 1815, 1848, 1879 | 2990 |
  | `two-process` | 15527, 16471, 16502 | 48426 |

  The Mac was not quiet (load average 15 on 5 users' sessions), and the container shares its CPUs. Every row
  reads `allocs/cycle=0`. `socket` has `loopback`'s `callbacks` and `checksum` to the digit, held by
  `test_bench_remote_invariants_socket`; the three older rows' exact columns did not move; `two-process` gave
  the same exact columns on every run on both platforms, so it is in the expected file.
  - **Against what I expected.** `socket` is `loopback` plus 1.35 µs on the Mac, under the 2 µs I guessed, and
    `two-process` is 16 µs a round trip, in the tens of microseconds as guessed.
  - **A `recv()` that returns less than it was offered has emptied the socket**, so the transport no longer
    spends a second `recv()` to be told so. `socket`, before and after, three runs each on the Mac: 2133, 2134,
    2199 ns, then 1753, 1767, 1779 ns. Linux's `unix_stream_read_generic` and XNU's `soreceive` both fill the
    caller's buffer from everything queued before they return.
  - **That change found a fault in the order of a pass.** A peer that closes and connects again before the
    listener reads sent its last bytes, a close and a new connection; the listener, stopping at the short
    read, had not seen the close and answered the newcomer "busy", so the peer lost a `retryInterval`. A
    listener now reads the holder's connection to its end before it turns a newcomer away
    (`APeerThatLeavesAndComesBackTakesItsPlaceInOneStepOfTheListener`).
  - **The thread reads only what `poll()` reported.** Each wake-up used to try a `recv()` on every connection
    and an `accept()`. A throwaway program (two transports with threads in one process, one busy link that
    passes a 16-byte message back and forth 200,000 times, and N idle links beside it) gave, in ns a round
    trip on the Mac, two runs each: N = 0: 8102, 10636 before and 8352, 9530 after; N = 8: 14461, 15332
    before and 11129, 10886 after. `LinksOnOnePathEachPassTheirOwnValuesAtOnce` runs three busy links on
    threads.
  - **What is left of an idle link's cost is `poll()` itself**, about 0.3 µs for each idle link on each round
    trip on the Mac. `kqueue` and `epoll` do not pay it; the plan rejected them for a set of a few
    descriptors, and a transport with many links is the case that would reopen that:
    [flywheel-dag#143](https://github.com/tomlin256/flywheel-dag/issues/143), `enhancement` and `engine`, in
    the Distributed graphs milestone.
  - **A sendmsg() on the eval thread is what the plan said it would be**: the `socket` row holds two of them
    and two `recv()`s in its 1.35 µs. A writer thread would add a wake-up through the scheduler to each
    frame, which `two-process` prices at several microseconds, so the question the self-review left open is
    closed: `send()` stays on the caller's thread.
  - A far process that its starter has not waited for is killed with it (`FarProcess` in the benchmark, `Peer`
    in the test): my first run of the row threw before the attach and left two `bench_remote --peer`
    processes, which I stopped by pid.
- [x] Step 7 — docs and an example (2026-12-31). 179 of 179 on both trees.
  - `examples/two_processes.cpp` and `example_two_processes`: the controller and the worker of `two_engines`
    as two processes. With no argument it listens, starts itself again as the worker, sets three rates and
    reads each load, then sends a rate below zero, which the worker takes as its cue to end. It prints the same
    five lines on every run, and waits on no clock.
  - README: "Two processes" under "Two engines", the header map, the transport bullet, and `bench_remote`'s
    two rows. The contract is the comment block of `dag_remote_local_socket.hpp`. `dag_graph.hpp`'s sentence
    on POSIX names the new header, and `dag_remote_transport.hpp` points at it.
  - `docs/engine_rules.md` and `CLAUDE.md` gained nothing: no rule turned up that the header does not carry.
- [x] Step 8 — release (2026-12-31). v1.9.0, by `docs/releasing.md`: `build: release v1.9.0`, the tag and the
  release page. Gate, with `-Werror=author -Werror=deprecated -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy`:
  `relwithdebinfo-macos-arm64` 179 of 179, `relwithdebinfo-linux-arm64` (GCC 13.3) 179 of 179, and both
  benchmarks' `--invariants` equal to their files on both.

## Outcome

Released as v1.9.0: a minor release, since everything a consumer can see is a new name, in a header nothing else
includes.

**What a consumer gets.** `dag_remote_local_socket.hpp`: `LocalSocketTransport::listen()` and `connect()` on a
socket path, `LocalSocketOptions`, and the macro `FLYWHEEL_DAG_HAS_LOCAL_SOCKET`. An `Endpoint` and its links are
declared as they are in one process; only the transport's line differs. `examples/two_processes.cpp` is two
processes that do it.

**The issue's list.**

| Asked | Result |
|---|---|
| One side listens and the other connects, either first, each retrying | A listener and any number of connectors on a path; an end that is down tries again every `retryInterval` |
| Several links: one socket or one each, with the cost | One connection for each link on one path (D2); what an idle one costs is measured, and is flywheel-dag#143 |
| Whole messages in order, with a bound on the length | A `u32` length and the bytes; over `maxMessageBytes` the connection closes before the message is read |
| `onUp` and `onDown` in pairs, from a closed socket and from a peer that stops reading | In pairs; a closed or killed peer at once, one that stops reading after `stallTimeout` |
| `send()` false while the buffer is full, and `onWritable` | One non-blocking `sendmsg()`; a part the socket did not take is kept, and `onWritable` follows a refused send |
| A thread of its own, one handler call at a time | `Drive::Thread`; handlers are called from the transport's passes and nowhere else |
| In the headers or a library | The headers, opt-in (D1) |
| A test without sleeps or timeouts | `Drive::Caller` and `step(elapsed)`: 33 tests on one thread; 6 with threads and one with two processes wait on what a callback does |
| A stale path, a second listener, another version | A lock file owns the path: a stale file is replaced and a second listener throws. Another transport version reads `Absent` with a `warn`; another link protocol version reads `Refused` |
| A `bench_remote` row for two processes | `two-process`, and `socket` beside `loopback` |
| Windows | None yet, stated in the header and the README |

**Figures** (macOS arm64, three runs, load average 15): `loopback` 486 to 519 ns a cycle, `socket` 1815 to 1879,
`two-process` 15.5 to 16.5 µs a round trip. No row allocates.

**Where the result differs from the plan as approved.** Each is under Progress with its reason.

- Steps 1 to 3 were one commit.
- No helper executable: the second process is the test, the benchmark or the example started again (D10's
  substance holds).
- Added, none of them asked for: a transport that is destroyed closes its sockets whoever holds a channel; a
  listener closes a connection that does not name its link within `stallTimeout`; a listener that cannot accept
  looks again after `retryInterval`; a listener reads a link's old connection to its end before it turns a new
  one away; the thread reads only what `poll()` reported.
- Not asserted: that no allocation of an announced length is made. The counter counts allocations and not sizes.

**Not covered.** Windows. A transport between hosts (flywheel-dag#142). Authentication: whoever may open the path
may attach. A peer that stops reading while this end has nothing to send. The stall and retry timers under a
thread, which are the stepped code with `steady_clock` as the time. The cost of `poll()` with many idle links
(flywheel-dag#143).

**CI on the release commit**, read after the tag. `clang-tidy`: green on macOS arm64 and Linux x86-64. `CI`: both
Linux x86-64 legs green, which is the first run of the two-process test, the example and the `two-process` row
on a runner; the macOS leg never started ("the job was not acquired by Runner of type hosted even after multiple
attempts") and was cancelled after 15 minutes, so the run reads as failed with no step of it having failed.

**Left for later.** The macOS leg of `CI`, on a later run, and the next nightly `Sanitizers`. GCC 15 was not
built locally. The full suite was not run under a sanitizer locally, only the two new suites. The two-process
test, the example and `bench_remote`'s `two-process` row each start a process: this is the first time CI's
runners are asked to do that.
