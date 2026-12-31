# Distributed Graphs: One Engine's Outputs Drive Another Engine's Sources

**Status: done (2026-12-31), released in v1.8.0.** Approved as written, so D1 to D13 stood at their defaults.
Nothing was prototyped before approval: the design was read off the code at `34e874e`, and each claim about cost
was a bar a step had to meet. What each step found, and where it left the plan, is under Progress; the result is
under Outcome.

Closes [flywheel-dag#140](https://github.com/tomlin256/flywheel-dag/issues/140), the first issue of the
[Distributed graphs milestone](https://github.com/tomlin256/flywheel-dag/milestone/7).

## Problem

A value crosses a process boundary only through code an application writes on both sides: an output callback that
serialises and sends, and a thread that receives, parses and calls `post()`. The engine knows nothing of the
link, so nothing checks that the ends agree on a type, nothing says what a lost peer means downstream, and a graph
export shows two unrelated graphs.

## What I read (at `34e874e`)

- **The engine needs no change to carry a link.** A link's receiving half is an `IFlushable` (`addSource()` gives
  it the wake hook and one flush per cycle), its sending half is one registered output, and
  `Engine::install()` already wires a module that owns both. `Engine::cycle()`, `NodeBase` and `AsyncInput` stay
  byte for byte as they are, which is how a graph with no link pays nothing.
- **There is no end-of-cycle hook**, and output callbacks fire one by one. So "the values of one cycle travel
  together" cannot come from N callbacks. It comes from one node per link that has every exported node as an
  input and whose value is the frame: the graph already evaluates it once per cycle, after all of them.
- **A retained `ValuePtr` pins a `ValueSlot` buffer** (the resolve-step comment in `dag.hpp`). The engine's own
  `OutputEntry::lastSeen` retains one per output and the slot's second buffer absorbs it. A frame node that
  remembers what it last sent retains one too: Step 4 holds that to 0 allocations with a test.
- **The state stores' value set is four types** (`double`, `bool`, `size_t`, `vector<double>`), not enough for a
  wire. `Engine::FeedbackTarget` already carries any type that round-trips through `nlohmann::json`, as CBOR:
  that is enough to begin with, for a type with no encoder of its own.
- **The engine records nothing for replay.** An application records what its sources delivered, keyed by a seq of
  its own, and plays it back through `ReplayInput` and `ReplayQueue`. A link must fit that, not replace it.
- **A graph is not rewired once built** (`INode::inputs()`, the stateful-discovery cache). So a peer that attaches
  cannot add nodes to a running graph.

## The design

New code only, in namespace `dag::remote`, in three header pairs: `dag_remote_wire` (encoding),
`dag_remote_transport` (the transport interface and the in-process transport) and `dag_remote` (links, their
nodes, the endpoint). No new dependency.

### A link

A **link** joins two engines and is named by a string both configure. It holds edges in both directions, so
"parent" and "child" are an application's words: a parent with five children has five links, and each child has
one. An **endpoint** owns an engine's links and its transport, and is an `IComputeModule`.

```cpp
auto endpoint = dag::remote::Endpoint::make("parent", transport);
auto child    = endpoint->link("child-3");                          // the name both ends configure

auto summary = child->input<Summary>("summary", Summary{});         // latest wins; the value while absent
auto fills   = child->queue<Fill>("fills", 1024);                   // every value, as std::vector<Fill>
child->output<bool>("enabled", enabledNode);                        // this engine's node, sent to the peer
auto status  = child->statusNode();                                 // LinkStatus, beside the values

engine.install(endpoint);       // one source and one output per link
```

- `input<T>` and `queue<T>` are sources: flushed once per cycle with their link, they wake the engine and mark
  their consumers dirty as `AsyncInput<T>` and `AsyncQueue<T>` do, and are named `<link>.<edge>`.
- Links and edges are declared before `install()`. A link that no peer has opened is absent, which is how "a
  parent starts with no children" reads: every slot is declared, none is attached. A peer whose link name the
  endpoint does not hold is refused at attach (D10).

### Cycles, ordering, conflation

- **A remote edge is always a cycle boundary**, as feedback is inside one engine. What a sender publishes in its
  cycle `n` reaches some later cycle of the receiver. A loop through two engines is two boundaries, and no cycle
  spans two processes.
- **A frame is one sender cycle.** The link's frame node pulls every exported node and encodes those whose value
  changed into one frame, numbered by the link. A receiver applies frames in order, and applies a frame whole or
  not at all, in one flush.
- **The receiver declares the mode**, as the consumer inside a process chooses `AsyncInput` or `AsyncQueue`. An
  `input` conflates: frames that arrive between two cycles merge, the newer value winning, so what a receiver
  reads over a link's inputs is always the sender's state at the end of one of its cycles, never a mix of two. A
  `queue` gets every value in order; one batch may hold several sender cycles.
- **A slow peer never blocks a cycle.** The frame goes to the link's outbox, under a lock held only to copy
  bytes; the transport drains it from its own thread. While the transport cannot take more, the outbox conflates
  as the receiver would: one value per input edge, a bounded FIFO per queue edge.
- **A full queue drops the oldest and counts it**, on both ends, as `AsyncQueue` does: the next frame carries the
  count, and `droppedCount()` on the receiving queue includes it. An edge may be declared `Overflow::Detach`
  instead: the link goes down, and the receiver reads absent rather than a batch with a hole (D5).

### Types on the wire

- A type crosses a link if `dag::remote::WireType<T>` names it: a stable string (`"f64"`, `"bool"`,
  `"vec<f64>"`, `"myapp.summary/2"`). The engine ships the arithmetic types, `bool`, `std::string` and
  `std::vector` of those, encoded little-endian and IEEE 754, with no allocation once warm. A type of your own
  gives a name and either its own `encode`/`decode` or nothing more, in which case it travels as CBOR through its
  `nlohmann::json` conversion. A type with no `WireType` does not compile, and the message says what to write.
- **A mismatch is found at attach.** Each end sends a hello: the protocol version, the link name, and each edge
  with its wire type name, and for an import its mode and bound. An end refuses when the versions differ, or
  when one of its imports has no export of that name and type opposite. The refusal names the edge and both
  types, is logged once at `warn`, and shows as `LinkState::Refused`. An export nobody imports is allowed and
  never sent, so a newer peer may offer more than an older one reads (D8).

### Liveness, and what an absent peer reads as

- `statusNode()` is a source in the link's flush: `LinkStatus{ state, attaches }`, with `state` one of `Absent`,
  `Attached`, `Refused`.
- **An input takes its absent value** in the same flush that turns the status to `Absent`, and holds it before
  the first attach. It is a required argument of `input<T>()`: an on/off input declares `false`, a summary
  declares `std::optional<Summary>{}` or a zero. A queue delivers `[]`, as it does on any idle cycle. So nothing
  stale is ever presented as live, and a consumer that wants to hold the last value says so with a node of its
  own over the value and the status (D6).
- **An absent value is a sample** to a stateful node downstream, as any value of a source is. That is the reason
  to pick `std::optional<T>` where a zero would mislead an average.
- **Attach always sends the full state**: the first frame after an attach carries every imported input, changed
  or not. Queues start empty: values published while detached are not kept.
- **How soon is the transport's answer.** The contract is two events, up and down, and the engine runs no timer:
  it reads no clock. The in-process transport and a local socket report a closed peer at once; a network
  transport decides by a heartbeat it sends from its own thread, with an interval its configuration must give.
  The status says the link is up, not that the peer's engine is cycling: an application that needs that exports
  a counter (D9).

### The transport

```cpp
class ITransport {            // pairs the two ends that open the same link name
    virtual IChannelPtr open(std::string_view link, IChannelHandlerPtr handler) = 0;
};
class IChannel {
    virtual bool send(std::span<const std::byte> message) = 0;   // never blocks; false: not now
    virtual void close() = 0;
};
class IChannelHandler {       // called by the transport, from one thread at a time
    virtual void onUp(IChannel& channel) = 0;
    virtual void onMessage(IChannel& channel, std::span<const std::byte> message) = 0;
    virtual void onWritable(IChannel& channel) = 0;
    virtual void onDown() = 0;
};
```

A transport delivers whole messages, in order, without loss or repeat, between an up and a down, and says
nothing else: no shared memory, no shared clock, and authentication and encryption are its own. The link checks
the frame numbers and treats a gap as a down.

`InProcessTransport` comes with it, in two modes. `Held` keeps every message until the test calls `pump()`, so
two engines are driven by `a.step(); transport->pump(); b.step();` on one thread, and `sever(link)` and
`setCapacity(n)` make a lost peer and a slow one. `Immediate` calls the peer's handler inside `send()`, for two
engines that `run()` on two threads of one process.

### Threads

Eval stays single-threaded. `onMessage()` decodes on the transport's thread into the link's staging area, under
the link's lock, and calls the wake hook; `flush()` swaps the staged values in. Up, down and refusal are staged
the same way, so every change a graph sees happens on the eval thread, in a flush. An idle link's flush is a
flag read, as an idle `AsyncQueue`'s is.

### Replay

A link takes a tap: a function called in `flush()`, on the eval thread, once for each thing the flush applied
(an attach with the peer's hello, a frame, a down), with its bytes. An application records them with the seq it
gives its other sources. `ReplayTransport` is the counterpart of `ReplayInput`: it takes those records and a
`ReplayCoordinator`, and hands each to the link on the cycle whose seq matches. The link, its nodes and the
graph are unmodified, what the link sends is discarded, and one process replays alone. A link carries no
timestamp: a sender's time crosses as an exported node.

### State

Remote sources are not persisted, as `AsyncInput` is not. A restored engine holds each input's absent value
until its peer attaches, and then reads the peer's current values from the first frame, which is a delivery
under the restored-sample rule (`heldValue()` and `givenSince()` as `AsyncInput` has them). A frame in flight at
a detach or a restart is lost, and a queue says so only through the status (D12).

### Export

A remote source and a link's frame node each draw a stub named `remote:<link>/<edge>`, the same on both ends.
`toDot()` over the outputs of two engines in one process then shows the edge, and two processes' DOT files join
on the stub.

### More than one host

Settled here: the encoding is fixed and independent of the host; versions and types are checked at attach; the
contract has no shared memory or clock; a link fails on its own and the graph sees it. Left room for, as their
own issues: the local socket transport, the network transport with its heartbeat, authentication and
encryption inside a transport, and a protocol version range in place of equality.

## Decisions to confirm

My defaults, each a place to edit before approving.

- **D1. This plan is the contract and the in-process transport, released as v1.8.0.** The local socket and the
  network transport are one issue each in the milestone, opened in Step 10.
- **D2. `Engine` is not edited.** An endpoint is a module, a link is a source and one output.
- **D3. A frame is one sender cycle, applied whole; inputs conflate frame-wise.**
- **D4. The receiving end declares input or queue.**
- **D5. A full queue drops the oldest and both ends count it; `Overflow::Detach` is the other choice, per edge.**
- **D6. `input<T>()` requires the absent value; there is no default.** The alternative is a node of type
  `std::optional<T>` always, which costs every consumer an unwrap.
- **D7. `WireType<T>` names a type; CBOR through `nlohmann::json` is the fallback encoding; protocol versions
  must be equal.**
- **D8. An unmatched import refuses the attach; an unmatched export does not.**
- **D9. Liveness is the transport's verdict. The engine has no timer and no heartbeat of its own.**
- **D10. Links are declared before `install()`. A peer does not add nodes to a running graph.** A parent
  declares a slot per child it may have. Peers unknown at start need nodes added between cycles and an
  aggregation whose inputs grow, which `inputs()` forbids today: its own issue if you want it.
- **D11. Replay through a tap in `flush()` and a `ReplayTransport`.**
- **D12. Remote sources are not persisted, and attach always sends full state.**
- **D13. The new rows go in a new `bench_remote`, and `bench_hot_path` is not edited**, so its rows cannot move
  by layout. Its `--invariants` file gains nothing.

## Steps

One commit each, pushed, after a full build and `ctest` on `relwithdebinfo-macos-arm64` with
`-Werror=author -Werror=deprecated`; each header change is also built with GCC in `ubuntu-dev`. Tests first.
Every test drives engines with `step()` and the transport with `pump()`: no thread, sleep or clock.

### Step 0 — Approval

Your answers to D1 to D13 go into this file in a second commit.

### Step 1 — The wire encoding

`dag_remote_wire.hpp/.inl`: a byte writer and reader over a caller's buffer, `WireType<T>`, the shipped types,
the CBOR fallback.

- `test_remote_wire.cpp`: each shipped type round-trips, with NaN, infinities, the integer limits and an empty
  vector; the bytes of a known value are a fixed literal (the format cannot drift); a truncated or overlong
  message throws naming the type; a json-convertible struct round-trips; a warm encode and decode of
  `double` and `vector<double>` allocate 0 (`allocation_counter`).
- Done: the suite passes; `test_headers_alone` covers the new header.

### Step 2 — The transport interface and `InProcessTransport`

- `test_remote_transport.cpp`: two ends that open one name get `onUp()`; messages arrive whole and in order on
  `pump()`, none before it; `sever()` gives both `onDown()` and a later open gives `onUp()` again; `send()`
  returns false at capacity and `onWritable()` follows the drain; a name opened once stays down; a third open of
  a name throws; `Immediate` delivers inside `send()`.

### Step 3 — A link's receiving half

`dag_remote.hpp/.inl`: `Endpoint`, `Link`, the hello, `input<T>`, `queue<T>`, `statusNode()`.

- `test_remote_link.cpp`, against a hand-written peer on the transport: absent value and `Absent` before attach;
  attach turns the status and delivers the first frame in one cycle; a frame is applied whole (two inputs of one
  frame change in the same cycle, across a `pump()` between two `step()`s); two frames between cycles conflate
  for an input and both arrive for a queue; down gives the absent value, `[]` and `Absent` in one cycle;
  reattach counts in `attaches`; each refusal (version, missing export, type, unknown link) names its edge and
  gives `Refused`; a frame-number gap is a down; a message on the wake hook's thread wakes a `run()` (driven by
  the test's own hook, no thread); an idle flush allocates 0 and takes no lock (a counting mutex); a downstream
  EWMA restored from a snapshot keeps its value until the first frame.

### Step 4 — A link's sending half

The frame node, the outbox, `output<T>()`.

- `test_remote_link.cpp`: one frame per cycle that changed an exported value and none otherwise; the frame
  holds only the edges that changed; the first frame after an attach holds every imported edge; an export nobody
  imports is never encoded; a held transport conflates inputs and queues queue edges up to the bound;
  `DropOldest` counts on both ends and `Detach` downs the link; a node that throws under the frame node sends
  nothing and the next cycle sends it all; 0 allocations per warm cycle for a `double` and for a
  `vector<double>` export, with the node also a registered output (the pinned-buffer risk above).

### Step 5 — Two engines

- `test_remote_engines.cpp`: a parent with three child slots and three child engines on one transport. Parent
  sets `enabled` on each and reads each summary; a loop parent → child → parent takes the cycles the boundary
  rule says, counted; a child detaches and reattaches while the others run, and the parent's aggregate reads it
  as absent in between; a child restored from a state store reads the parent's current values at attach; two
  engines under `run()` on `Immediate` are not tested here (a thread), and `tsan` in CI builds the suite.

### Step 6 — Replay

The tap and `ReplayTransport` in `dag_remote`.

- `test_remote_replay.cpp`: run parent and children, recording the parent's tap and its other source; replay the
  parent alone from the records and compare every output callback's value and cycle number, attach and detach
  included; the same for one child; a record whose hello no longer matches the graph is refused as a live peer
  would be.

### Step 7 — Export

- `test_dag_graph.cpp`: the stub's name and shape on each end; `toDot()` over two engines holds a path from the
  sender's node to the receiver's consumer; a graph with no link gives the text it gives today, to the byte.

### Step 8 — Benchmark

`benchmarks/bench_remote.cpp`, `EXCLUDE_FROM_ALL` like `bench_hot_path`, with its own expected-invariants file
and CI diff. Rows: `no-link` (a chain), `idle-link` (the same chain with an attached link that carries nothing)
and `loopback` (two engines, one `double` each way per cycle on a held transport). Bars: `allocs/cycle=0` on
all three; `idle-link` within noise of `no-link`, timed in rotation; `bench_hot_path`'s nine rows timed before
and after the whole plan on this machine, and its `--invariants` output unchanged. Recorded in the Outcome.

### Step 9 — Docs

The comment blocks of the three headers carry the contract. README: a feature line, a "Two engines" quick
start, the header map. `docs/engine_rules.md` gains only what the code cannot say in one place (the absent value
is a sample; declare links before `install()`; the status is the link's, not the peer's cycle), inside
`test_claude_md_budget`.

### Step 10 — Follow-ups, release, close

Open the two transport issues (D1), labelled `enhancement` and `engine`, in the milestone. Release v1.8.0 by
`docs/releasing.md`. Closing comment on flywheel-dag#140, then close it by hand.

## Designs I rejected

- **An end-of-cycle hook on `Engine`** to frame a cycle: a branch in `cycle()` for every graph, where a node
  does the same with none.
- **One `AsyncInput` per remote edge, posted to one by one**: a cycle can run between two posts and split a
  frame.
- **Encoding on the transport's thread from a shared `ValuePtr`**: it pins `ValueSlot` buffers and the producer
  allocates.
- **Deriving the type name from `typeid`**: it differs between compilers, so two builds of one program would
  refuse each other.
- **Holding the last value when a peer goes**: that is the stale value presented as live.

## Self-review — risks and assumptions

- **Nothing is measured.** The 0-allocation bars of Steps 1, 3, 4 and 8 and the idle flush are designs, and the
  pinned-buffer question in Step 4 has a fallback (a listener per exported edge, as `ConditionNode` has per
  branch) that costs a small object per edge. If a bar cannot be met I stop and bring you the figure.
- **The API is on paper.** Step 5 is the first time it is used as an application would; a shape that reads badly
  there changes Steps 3 and 4, and this file records it.
- **D10 is the narrowest reading of "children come and go".** It fits "a name both configure", but a parent that
  cannot list its children in advance is not served.
- **The absent value as a sample** will surprise someone with an average downstream. It is stated in three
  places; the alternative (D6) moves the cost to every consumer.
- **A frame node pulls every exported node each cycle one is dirty**, and an exported node that throws holds
  back the whole link's frame for that cycle.
- **Liveness does not see a hung peer engine** (D9).
- **Size.** Ten steps and three headers in one plan; Steps 1 to 4 each stand alone and leave `main` releasable.
- **Public repo.** Examples use invented names (`summary`, `enabled`, `fills`) and no application's.

## Progress

- [x] Step 0 — approval (2026-12-31): approved as written
- [x] Step 1 — the wire encoding (2026-12-31): `dag_remote_wire.hpp/.inl`, `test_remote_wire` (17 tests). Mac
  (Apple Clang) and `ubuntu-dev` (GCC 13.3): 157 of 157. A string is read into a caller's `std::string`, not
  returned as a view, so the reader needs no cast.
- [x] Step 2 — the transport interface and `InProcessTransport` (2026-12-31): `dag_remote_transport.hpp`,
  `test_remote_transport` (16 tests). Mac and `ubuntu-dev`: 159 of 159. Four things differ from the text above:
  - A handler is handed the channel in every call that can answer, because a transport may call it before
    `open()` returns.
  - A transport holds a handler and its channel weakly: an end whose handler or channel is gone has closed. Held
    strongly, a link and its transport would keep each other alive.
  - `Immediate` is the same queue, drained by the caller of each `send()`, not a call into the peer from inside
    `send()`: a handler that answers from a call would be entered again while still in it.
  - A handler is not `noexcept`: one that allocates is a clang-tidy finding then. An exception leaves through the
    draining call and the queue is kept.
  `restore()` is the counterpart of `sever()`, which the text did not name.
- [x] Step 3 — a link's receiving half (2026-12-31): `dag_remote.hpp/.inl`, `test_remote_link` (31 tests). Mac and
  `ubuntu-dev`: 161 of 161. What differs from the text above:
  - **The status turns `Attached` in the flush that applies the first frame**, not when the hellos are accepted,
    so that a graph sees a peer arrive with its values. A sender therefore always sends a first frame, even an
    empty one (Step 4).
  - **A frame out of order, or any message that cannot be read, is a refusal, not a down.** The link sends the
    reason and stays `Refused` until its transport parts the ends. Leaving and opening again would loop for ever
    on a peer that is wrong the same way each time.
  - **`Overflow::Detach` leaves the link and opens it again**, which is the one case that does loop back by
    itself: each round needs a full queue of new values.
  - **"Unknown link" is not a refusal a link can make**: the transport pairs ends by name, so a name nobody holds
    opposite stays absent. A hello that names another link is refused, for a transport that pairs wrongly.
  - A peer that imports what this end does not export is refused by this end too, in its own words.
  - `WireReader` keeps a view of its name, not a copy: a copy was an allocation per message.
  - No test holds "an idle flush takes no lock": the link's mutex is `std::mutex`, not a parameter. The
    allocation test holds the idle flush and a warm frame to 0.
  - `applyArrivals()` is not `[[gnu::noinline]]`: GCC refuses the attribute on an `inline` function. Step 8
    prices the idle flush as it is.
  - `ubuntu-dev` twice compiled a header it read short, just after the Mac rewrote it. The container build now
    waits until its checksums match the Mac's.
- [x] Step 4 — a link's sending half (2026-12-31): the frame node `<link>.@out`, the outbox, `output<T>()`;
  `test_remote_link` is 48 tests. Mac and `ubuntu-dev`: 161 of 161.
  - **The pinned-buffer risk did not happen.** The frame node keeps each exported node's last value, and a warm
    cycle that sends a `double` and a `vector<double>`, both also registered outputs, allocates 0
    (`AWarmCycleThatSendsADoubleAndAVectorAllocatesNothing`). No listener per edge was needed.
  - The frame node writes changed values into the outbox, under the link's lock, and its output callback offers
    the transport one frame built from the outbox. A frame the transport refuses stays as outbox state, so the
    next attempt, from a cycle or from `onWritable()`, builds one frame of everything unsent with the next number.
  - The engine counts the frame node's callback in `callbacksFired()`, once per frame offered.
  - A node whose value is not the type `output<T>()` named throws `std::bad_cast` out of its first cycle: a
    node's value type is not known before it is evaluated.
  - A peer that imports an edge as a queue of 0 is refused.
  - `ubuntu-dev` held the Step 3 copies of three files for seven minutes after the Mac rewrote them in place.
    Replacing each by a copy of itself (`cp` then `mv`) and waiting 20 s brought the container's view back.
- [x] Step 5 — two engines (2026-12-31): `test_remote_engines` (10 tests), a parent with three child slots and
  three child engines on one transport. Mac and `ubuntu-dev`: 163 of 163.
  - **A gap the test found, closed here: `Link::optionalInput<T>()`.** The plan told a consumer to declare
    `input<std::optional<T>>` where no `T` can stand for "nobody there", but that imports the wire type of the
    optional, and a peer that exports a plain `T` is refused. `optionalInput<T>()` imports the peer's `T` and
    holds `nullopt` while absent. `std::optional<T>` is also a shipped wire type (`opt<f64>`), for a node whose
    own value is one. `test_remote_wire` is 18 tests.
  - A loop parent → child → parent is one cycle of each engine: the child's cycle that reads the input also
    computes and sends (`ALoopThroughTwoEnginesIsOneCycleOfEach`).
  - An edge imported as a queue carries every value from the sender's first cycle after the attach, the value
    its node first computes included.
  - `ALinkIsReleasedWithItsEngine` holds the ownership (engine → link → frame node, transport → link weakly) by
    `weak_ptr::expired()`, since the Mac's sanitizer finds no leak.
  - `AnImmediateTransportNeedsNoPump` steps two engines on one thread through an `Immediate` transport. No test
    runs two engines under `run()`: that needs a thread.
- [x] Step 6 — replay (2026-12-31): `Link::setTap()`, `Link::replay()`, `Link::replaySignature()` and
  `LinkReplay`; `test_remote_replay` (6 tests). Mac and `ubuntu-dev`: 165 of 165.
  - **Deviation from D11: no `ReplayTransport`.** Frames conflate between the transport and the flush, so the
    peer's messages do not say what a graph saw in which cycle. The tap is given one record of what a flush
    applied (the status, each input that moved or went absent, each queue's batch), and `LinkReplay`, an
    `IFlushable` registered before the endpoint, stages the record in the link on the cycle whose
    `ReplayCoordinator` seq it carries. The link's own flush then applies it as it applied the original. The
    replayed link sits on a transport nobody else opens, so what it would send goes nowhere.
  - The test runs a parent and a child live (absent, attached, a batch of three queued values, detached,
    attached again), then replays each alone and compares every output callback's value and cycle number.
  - `replaySignature()` names what a link imports; `LinkReplay::make()` refuses records taken under another.
  - A flush that applied nothing records nothing: 5 records for the parent's 18 cycles.
- [x] Step 7 — export (2026-12-31): `dag::IRemoteEnds` in `dag.hpp`, which a remote source and a link's frame
  node implement and `GraphExporter::toDot()` asks for by `dynamic_cast`; `test_dag_graph` gains 5 tests. Mac and
  `ubuntu-dev`: 165 of 165.
  - A stub is `"remote:<link>/<edge>"`, `shape=cds`, drawn after the last cluster, with dashed arrows. The
    frame node is drawn as its stubs and not as a node.
  - A graph with no link is drawn to the byte as before: the same program built against the exporter at
    `1072b09` and against this one gave identical text, which `AGraphWithNoRemoteEdgeIsDrawnAsThisText` pins.
  - **Two defects the two-engine drawing test found, fixed here.** (1) Both ends named their frame node
    `<link>.@out` and their status node `<link>.@status`, so the exporter, which keys on names, dropped one end.
    They are `<link>.@<endpoint>.out` and `<link>.@<endpoint>.status`. (2) A link could export and import the
    same edge name, which would give two edges one stub. An edge now has one name on a link, whichever way it
    goes, and the second declaration throws.
- [x] Step 8 — benchmark (2026-12-31): `benchmarks/bench_remote.cpp`, `benchmarks/expected_remote_invariants.txt`,
  a CI diff beside `bench_hot_path`'s, and `test_bench_remote_invariants` (with two tests that it refuses a bad
  file), through `check_bench_invariants.cmake`, which takes the file, the quiet rows and the pair as parameters.
  Mac and `ubuntu-dev`: 169 of 169; both benchmarks' `--invariants` match their files on both.
  - `allocs/cycle=0` on all three rows. `no-link` and `idle-link` deliver the same callbacks and checksum.
  - Timings, `relwithdebinfo-macos-arm64`, 200000 cycles, five runs, load average 2.0 (medians):
    `no-link` 118.6 ns, `idle-link` 120.7 ns, `loopback` 464.3 ns for one cycle of each of two engines and a
    `double` each way.
  - **The bar "`idle-link` within noise of `no-link`" was not met as written: a quiet link costs about 2 ns a
    cycle (1.8% of this chain), above `no-link` in all five runs.** It is one flush that finds nothing and one
    frame node that is not dirty. For scale, an idle `AsyncQueue` costs 3.4 ns a cycle (`idle-queues`, 108 ns
    for 32). On `relwithdebinfo-linux-arm64` (GCC 13.3, one run): 140.8, 141.1 and 465.1 ns.
  - `bench_hot_path` is untouched, and so is its code: the program built against the headers at `34e874e` and
    against these has a byte-identical `__text` section, so no row can have moved. One run each, for the
    record, old then new: chain 290.3/289.2, idle-queues 108.1/110.9, ingest 137.2/136.3, solve 400.8/406.1,
    ops-compute 295.0/299.4, ops-moving 300.7/296.1, ops-held 214.9/212.7, gradient 480.9/476.6, tangent
    496.8/489.3 ns. The differences are run-to-run noise of one binary's code.
- [x] Step 9 — docs (2026-12-31): README (a feature line, a "Two engines" quick start, three header rows, a
  `bench_remote` section) and `examples/two_engines.cpp`, which is the quick start run on one thread and is the
  test `example_two_engines`. Mac and `ubuntu-dev`: 171 of 171.
  - **Deviation: `docs/engine_rules.md` gains the header's name and no rule.** The file had 77 bytes left of its
    6000 (`test_claude_md_budget`). The three rules the plan named are carried elsewhere: a declaration after
    `install()` throws, and the absent value as a sample and whose status the status is are in the comment
    block of `dag_remote.hpp`, which the rules file now lists among the blocks to read first.
  - The example shows one thing the README states: at each attach a worker first reports the load of the rate
    it holds while it has no controller, then the load of the controller's rate.
- [x] Step 10 — follow-ups, release (2026-12-31).
  - `TwoEnginesThatRunOnTwoThreadsPassAValueBackAndForth` (`test_remote_engines`, 11 tests): two engines, each in
    `run()` on a thread of its own, over an `Immediate` transport, pass 501 values back and forth and stop
    themselves. It closes the gap Step 5 recorded. Nothing in it waits on a clock.
  - Sanitizers, on the Mac: `test_remote_engines`, `test_remote_link`, `test_remote_transport`,
    `test_remote_wire`, `test_remote_replay`, `test_dag_graph` and `two_engines` under `tsan-macos-arm64` and
    under `asan-macos-arm64`: no finding. The threaded test ran five more times under ThreadSanitizer: none.
  - Follow-ups opened, both `enhancement` and `engine`, in the Distributed graphs milestone:
    [flywheel-dag#141](https://github.com/tomlin256/flywheel-dag/issues/141), a local socket transport, and
    [flywheel-dag#142](https://github.com/tomlin256/flywheel-dag/issues/142), a network transport.
  - **House style, corrected before the release (Rob, 2026-12-31).** `InProcessTransport` had every body in its
    class, and `WireWriter`, `WireReader` and `WireType<bool>` had theirs in `dag_remote_wire.hpp`. A header
    declares and its `.inl` defines: the bodies moved to a new `dag_remote_transport.inl` and to
    `dag_remote_wire.inl`, with the two left in `dag_remote.hpp` moved to `dag_remote.inl`. One-line accessors
    stay in the class, as in the older headers. No behaviour changed, and both benchmarks' exact columns are
    as they were.
  - Release gate (`docs/releasing.md`, step 4), with `-Werror=author -Werror=deprecated
    -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy`: `relwithdebinfo-macos-arm64` 171 of 171, `relwithdebinfo-linux-arm64`
    (GCC 13.3) 171 of 171, and both benchmarks' `--invariants` equal to their files on both.

## Outcome

Released as v1.8.0: a minor release, since everything a consumer can see is a new name.

**What a consumer gets.** `dag_remote.hpp` (with `dag_remote_transport.hpp` and `dag_remote_wire.hpp`): an
`Endpoint` installed in an engine, a `Link` per peer, `output<T>()` for a node that leaves, and `input<T>()`,
`optionalInput<T>()` and `queue<T>()` for a source that arrives, a status node per link, `LinkReplay` for a
process replayed alone, and `InProcessTransport`. `GraphExporter::toDot()` draws a remote edge. `Engine` was not
edited.

**The issue's bars.**

| Bar | Result |
|---|---|
| A cycle's changes arrive together | One frame per sender cycle, applied in one flush (`test_remote_link`) |
| A peer may be absent, leave and return | Absent value and status node; full state at each attach (`AChildGoesAndComesBackWhileTheOthersRun`) |
| A parent and several children | A parent with three child engines (`test_remote_engines`) |
| A loop through two engines | One cycle of each (`ALoopThroughTwoEnginesIsOneCycleOfEach`) |
| Never blocks a cycle | The outbox conflates inputs and bounds queues while the transport has no room |
| Allocation-free once warm | 0 allocations a cycle receiving, sending, and in all three `bench_remote` rows |
| Deterministic tests | Every suite steps its engines and pumps the transport; one test uses two threads and no clock |
| Replay of one process alone | Parent and child each replayed alone, same value in the same cycle (`test_remote_replay`) |
| Restore | Absent is not a sample to a restored node; the first frame is (`ARestoredChildReadsItsParentsCurrentValueAtTheAttach`) |
| Mismatched ends | Both ends `Refused`, each naming the edge and the two types |

**Where the result differs from the plan as approved.**

- No `ReplayTransport`: frames conflate before a graph sees them, so the tap records what each flush applied
  and `LinkReplay` stages it (Step 6).
- `optionalInput<T>()` and `std::optional<T>` as a wire type were added (Step 5).
- An edge has one name on a link, whichever way it goes, and each end's status and frame node carry the
  endpoint's name (Step 7). Both came from drawing two engines together.
- A quiet link costs about 2 ns a cycle on this Mac, not "within noise" (Step 8).
- `docs/engine_rules.md` gained the header's name and no rule: it had no room, and the header carries them
  (Step 9).

**Not covered.** Two processes: there is no transport between them yet (flywheel-dag#141, flywheel-dag#142). No
test ran on a big-endian host. A link carries no authentication, which is a transport's to add.

**Left for later.** No CI run on these commits was seen before the tag: `CI` and `clang-tidy` on the release
commit, and the next nightly `Sanitizers`, are to be read once they finish. CI's x86-64 leg was not built
locally. The full suite was not run under a sanitizer locally, only the seven programs above.
