// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_remote.hpp — wiring between engines: one engine's outputs drive another
// engine's sources
//
//   auto endpoint = dag::remote::Endpoint::make("parent", transport);
//   auto child    = endpoint->link("child-3");               // the name both ends configure
//
//   auto summary = child->input<Summary>("summary", Summary{});   // latest wins; the value while absent
//   auto load    = child->optionalInput<double>("load");          // the same, and nullopt while absent
//   auto fills   = child->queue<Fill>("fills", 1024);             // every value, as std::vector<Fill>
//   child->output<bool>("enabled", enabledNode);                  // this engine's node, sent to the peer
//   auto status  = child->statusNode();                           // LinkStatus, beside the values
//
//   engine.install(endpoint);
//
// A link
// ──────
// A link joins two engines and is named by a string both configure. It holds
// edges in both directions, so "parent" and "child" are an application's words:
// a parent with five children has five links, and each child has one. An
// endpoint owns an engine's links and is a module: Engine::install() registers
// each link as a source and as one output, and opens it on the transport. Links and their edges
// are declared before that. A graph is not rewired once it is built, so a peer
// that attaches adds nothing to it: a link nobody has opened opposite is absent,
// which is what "no children yet" is.
//
// What a graph sees
// ─────────────────
// input<T>() and queue<T>() are sources, named "<link>.<edge>". The link is
// flushed once per cycle like any source, and everything a graph sees of a link
// changes there, on the eval thread: values, the status, a peer arriving or
// going. output<T>() names a node of this engine whose value the peer may
// import.
//
//   - A remote edge is a cycle boundary, as feedback is inside one engine. What
//     the sender published in one of its cycles reaches some later cycle of the
//     receiver.
//   - The sender's cycle travels as one frame, and a frame is applied whole, in
//     one flush, in the order sent.
//   - The receiving end chooses how a slow receiver is served, as a consumer
//     inside a process chooses AsyncInput or AsyncQueue. An input conflates:
//     frames that arrive between two cycles merge, the newer value winning, so
//     what the inputs of one link read together is the sender's state at the end
//     of one of its cycles, never a mix of two. A queue gets every value in
//     order, and one batch may hold several of the sender's cycles.
//   - A queue holds at most its bound. A value that arrives at a full queue
//     drops the oldest, which droppedCount() counts (Overflow::DropOldest), or
//     detaches the link, which then attaches again from the peer's current state
//     (Overflow::Detach): the consumer reads absent, never a batch with a hole.
//
// A peer that is not there
// ────────────────────────
// statusNode() is a source whose value is the link's LinkStatus. While the
// status is not Attached, every input of the link holds its absent value, the
// one its declaration gave, and every queue delivers []. An input goes to its
// absent value in the same flush that turns the status, so a graph never reads a
// value from a peer that has gone as if it were live. The absent value is a
// value like any other: a stateful node downstream takes it as a sample. Where
// no value of T can stand for "nobody there", optionalInput<T>() imports the
// peer's T as std::optional<T> and holds nullopt while absent. To hold the last
// value instead, write a node of your own over the value and the status.
//
// An attach begins with the peer's whole current state: the first frame after
// it carries every input, changed or not. The status turns Attached in the flush
// that applies that frame, so a graph sees the peer arrive with its values, not
// before them. A queue starts empty at an attach.
//
// The status is the link's: it says the peer is joined and has answered, not
// that the peer's engine is cycling. How soon a silent peer becomes Absent is
// the transport's to decide (dag_remote_transport.hpp); the engine runs no timer
// and reads no clock.
//
// Types, and a peer that does not match
// ─────────────────────────────────────
// A type crosses when dag::remote::WireType<T> names it (dag_remote_wire.hpp).
// At an attach each end sends a hello: the protocol version, the link's name,
// and each edge with its wire type. An end refuses the peer when the versions
// differ, when one of its imports has no export of that name and type opposite,
// or when the peer imports what it does not export so. An export nobody imports
// is allowed, and is never sent, so a newer peer may offer more than an older
// one reads. A refusal is logged once at warn, by each end in its own words, and
// shows as LinkState::Refused; refusal() gives the reason. A message that cannot
// be read, or a frame out of order, is refused the same way. A refused link
// stays refused until its transport parts and joins the ends again.
//
// Threads
// ───────
// The transport calls the link from a thread of its own: the link decodes there,
// into storage it keeps, under its lock, and calls the wake hook. flush() swaps
// the staged values in. A flush that finds nothing staged reads a flag and takes
// no lock.
//
// Sending never blocks a cycle. Each link has one node, the frame node, with every
// exported node as an input, and the engine evaluates it as an output: in a
// cycle that changed an exported value it writes the changed values into the
// link's outbox, under the link's lock, and the output's callback offers the
// transport one frame. While the transport has no room the outbox keeps what is
// unsent, as the receiver would: the latest value of an edge the peer imports as
// an input, and up to the peer's bound of an edge it imports as a queue, where a
// value past the bound drops the oldest and tells the peer how many were lost,
// or detaches, as the peer declared. A node below the frame node that throws
// leaves the cycle's frame unsent, and the next cycle sends it.
//
// A value is encoded on the eval thread, in the cycle that published it. For the
// shipped wire types a warm cycle allocates nothing.
//
// Replay
// ──────
// A recorded run of one process is played back alone, with what its peers gave
// it as recorded input. What a graph saw of a link is what each flush applied,
// which is not what the transport delivered: frames conflate in between. So the
// record is taken there. setTap() gives the link a function that a flush calls,
// on the eval thread, with one record of what it applied: the status, each
// input that moved or went absent, each queue's batch. An application stores
// the record with the seq it gives that cycle, as it does for its other
// sources (dag_replay.hpp).
//
// For the replay, the same graph is built with the same links on a transport
// nobody else opens, and each link is given a LinkReplay, registered with the
// engine before the endpoint is installed, so that it is flushed before its
// link. On the cycle whose seq a record carries it stages the record, and the
// link's own flush applies it as it applied the original. What the replayed
// engine would send goes nowhere. A link carries no time: a sender's clock
// crosses as an exported node, and is replayed as its values.
//
// replaySignature() names what a link imports. Store it once beside the records:
// LinkReplay::make() refuses records taken from a link that imported otherwise,
// where a changed graph would otherwise misread them.
//
// Names
// ─────
// A link's name is the same at both ends: the transport joins the two by it. An
// edge has one name on a link, whichever way it goes, so a link cannot export
// and import the same name. A remote source is the node "<link>.<edge>". The
// two nodes that each end has, its status and its frame node, carry the
// endpoint's name, "<link>.@<endpoint>.status" and "<link>.@<endpoint>.out", so
// that the nodes of two ends differ where their endpoints' names do.
//
// Drawing
// ───────
// GraphExporter::toDot() draws each remote edge as a stub, "remote:<link>/<edge>",
// with an arrow from the exported node on the sending side and to the remote
// source on the receiving side. The text is the same on both ends, so toDot()
// over the outputs of two engines in one process shows the edge whole, and the
// drawings of two processes join on the stub. The frame node is not drawn.
//
// State
// ─────
// A remote source is not persisted, as an AsyncInput is not. A restored engine
// holds each input's absent value until its peer attaches, and the first frame
// is a delivery under the restored-sample rule (Engine::restoreState()).
//
// Contents
// ────────
//  LinkStatus, LinkState   — what statusNode() holds
//  RemoteInput<T>          — a source that holds the peer's latest value
//  RemoteQueue<T>          — a source that delivers every value, in batches
//  Link                    — one peer, its edges and its status
//  Endpoint                — an engine's links; an IComputeModule
//  LinkReplay              — plays a link's recorded flushes back into it
//  protocol::              — the messages, for a transport's tests and tools

#include "dag.hpp"
#include "dag_async.hpp"
#include "dag_compute_module.hpp"
#include "dag_engine.hpp"
#include "dag_remote_transport.hpp"
#include "dag_remote_wire.hpp"
#include "dag_replay.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dag::remote {

/// The one protocol version this build speaks. Two ends attach only when theirs
/// are equal.
inline constexpr std::uint16_t kProtocolVersion = 1;

enum class LinkState : std::uint8_t {
    Absent,     ///< no peer is joined, or it has not yet sent its state
    Attached,   ///< the peer is joined and its values are the inputs' values
    Refused,    ///< the peer is joined and the two ends do not match
};

struct LinkStatus {
    LinkState state = LinkState::Absent;
    /// How many times the link has attached. A consumer that must notice a peer
    /// that went and came back between two cycles compares this.
    std::uint64_t attaches = 0;

    bool attached() const noexcept { return state == LinkState::Attached; }
    friend bool operator==(const LinkStatus&, const LinkStatus&) = default;
};

/// How the receiving end of an edge is served.
enum class EdgeMode : std::uint8_t { Input, Queue };

/// What a queue does with a value that arrives when it holds its bound.
enum class Overflow : std::uint8_t { DropOldest, Detach };

// ─────────────────────────────────────────────────────────────────────────────
// protocol — the messages two links exchange.
//
// Every message starts with one byte, its Message. A transport carries them
// whole and does not read them; they are public for a transport's tests and for
// tools that speak to a link.
//
//   Hello   u16 version, text link, count + (text name, text type) per export,
//           count + (text name, text type, u8 mode, u32 bound, u8 overflow) per
//           import
//   Accept  nothing: the sender has read the peer's hello and matches it
//   Refuse  text reason
//   Frame   u64 number (1 for the first after an attach, then one more each),
//           count of edges, then per edge a u32, its place in the receiver's
//           list of imports, and
//             for an input: the value
//             for a queue:  u32 values the sender dropped before these, count,
//                           the values
// ─────────────────────────────────────────────────────────────────────────────
namespace protocol {

enum class Message : std::uint8_t { Hello = 1, Accept = 2, Refuse = 3, Frame = 4 };

struct Offer {
    std::string name;
    std::string type;
    friend bool operator==(const Offer&, const Offer&) = default;
};

struct Want {
    std::string name;
    std::string type;
    EdgeMode mode = EdgeMode::Input;
    std::uint32_t bound = 0;                    ///< a queue's; 0 for an input
    Overflow overflow = Overflow::DropOldest;   ///< a queue's
    friend bool operator==(const Want&, const Want&) = default;
};

struct Hello {
    std::uint16_t version = kProtocolVersion;
    std::string link;
    std::vector<Offer> exports;
    std::vector<Want> imports;
    friend bool operator==(const Hello&, const Hello&) = default;
};

void writeHello(WireWriter& out, const Hello& hello);
/// Reads what follows a Hello's first byte.
Hello readHello(WireReader& in);
void writeAccept(WireWriter& out);
void writeRefuse(WireWriter& out, std::string_view reason);
/// A frame's number and its count of edges; the edges follow.
void beginFrame(WireWriter& out, std::uint64_t number, std::size_t edges);

} // namespace protocol

class Link;

namespace detail {

// One imported edge, as its link drives it. The link's lock is held for stage(),
// stageAbsent(), discard() and take(); publish() and settle() are the eval
// thread's alone.
class ImportEdge {
public:
    virtual ~ImportEdge() = default;

    enum class Staged : std::uint8_t { Ok, Overflowed };

    /// Transport thread: read this edge's part of a frame into staging.
    /// Overflowed: a queue declared Overflow::Detach is full.
    virtual Staged stage(WireReader& in) = 0;
    /// Transport thread: the link is no longer attached.
    virtual void stageAbsent() = 0;
    /// Transport thread: forget what is staged and not yet taken.
    virtual void discard() = 0;
    /// Eval thread: move what is staged to where publish() reads it.
    virtual void take() = 0;
    /// Eval thread: make what take() moved the node's value. Returns 1 when the
    /// node fired.
    virtual std::size_t publish() = 0;
    /// Eval thread, a flush with nothing staged: a queue goes back to [].
    virtual void settle() = 0;
    /// Eval thread, between take() and publish(): write what take() moved, for a
    /// replay. False, with nothing written, when it moved nothing.
    virtual bool record(WireWriter& out) const = 0;
    /// Stage what record() wrote.
    virtual void replay(WireReader& in) = 0;

    const protocol::Want& want() const noexcept { return want_; }
    /// "<link>/<edge>": what both ends of the edge call it in a drawing.
    const std::string& drawnAs() const noexcept { return drawnAs_; }

protected:
    ImportEdge(std::string_view link, protocol::Want want);

private:
    protocol::Want want_;
    std::string drawnAs_;
};

// One exported edge: a node of this engine, and how its value is written.
class ExportEdge {
public:
    virtual ~ExportEdge() = default;

    /// Appends the node's value. Throws std::bad_cast for a node whose value is
    /// not of the type the edge was declared with.
    virtual void encode(WireWriter& out, const ValuePtr& value) const = 0;

    const protocol::Offer& offer() const noexcept { return offer_; }
    const NodePtr& node() const noexcept { return node_; }

protected:
    ExportEdge(protocol::Offer offer, NodePtr node) : offer_(std::move(offer)), node_(std::move(node)) {}

private:
    protocol::Offer offer_;
    NodePtr node_;
};

template<typename T>
class TypedExport final : public ExportEdge {
public:
    TypedExport(protocol::Offer offer, NodePtr node) : ExportEdge(std::move(offer), std::move(node)) {}
    void encode(WireWriter& out, const ValuePtr& value) const override {
        remote::encode<T>(out, get_value<T>(value));
    }
};

// A link's frame node, "<link>.@<endpoint>.out": every exported node is an input of it, so the graph
// evaluates it once per cycle, after all of them, and what they published in
// that cycle goes into one frame. Its value is a count of the evaluations that
// had something to send, so the engine's callback for it fires on those alone.
class FrameNode final : public NodeBase, public IRemoteEnds {
public:
    /// `ends`: for each exported node, in order, what its edge is drawn as.
    FrameNode(std::string name, std::weak_ptr<Link> link, std::vector<NodePtr> exported,
              std::vector<std::string> ends);

    /// Eval thread, from the link's flush: the peer has just joined, in the
    /// joining `session`. The next evaluation sends every input it imports.
    void requestResend(std::uint64_t session);

    ValuePtr eval(EvalContext& ctx) override;
    std::string name() const override { return name_; }
    std::vector<NodePtr> inputs() const override { return exported_; }
    NodeKind kind() const override { return NodeKind::Compute; }
    /// One end for each exported node.
    std::vector<RemoteEnd> remoteEnds() const override;

private:
    std::string name_;
    std::weak_ptr<Link> link_;           // the link owns this node
    std::vector<NodePtr> exported_;
    std::vector<std::string> ends_;
    std::vector<ValuePtr> sent_;         // each exported node's value, as last given to the link
    std::vector<ValuePtr> fresh_;        // scratch: this evaluation's pulls
    std::vector<std::size_t> changed_;   // scratch: the exports whose value moved
    bool resend_ = false;
    std::uint64_t resendSession_ = 0;
    std::uint64_t frames_ = 0;
    ValuePtr value_;
    ValueSlot<std::uint64_t> slot_;
};

} // namespace detail

// ─────────────────────────────────────────────────────────────────────────────
// RemoteInput<T> — a source that holds the latest value a peer published, or the
// absent value while the link is not attached. Made by Link::input<T>().
//
// T is default-constructible and copy-assignable, as AsyncInput's is, and for
// the same reason: the staging storage is kept and assigned into, so a T that
// owns heap costs no allocation once warm.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class RemoteInput final : public NodeBase, public detail::ImportEdge, public IRemoteEnds {
public:
    /// The one end at which the peer's value arrives.
    std::vector<RemoteEnd> remoteEnds() const override { return {{drawnAs(), nullptr}}; }

    /// The value the node holds. Eval thread.
    const T& current() const;

    // ── INode ────────────────────────────────────────────────────────────────
    ValuePtr eval(EvalContext& ctx) override;
    std::string name() const override;
    std::vector<NodePtr> inputs() const override;
    NodeKind kind() const override { return NodeKind::AsyncInput; }
    ValuePtr heldValue() const override { return heldUnpulled() ? nullptr : value_; }

private:
    friend class Link;
    /// `bare`: T is std::optional<U> and the edge carries a U (Link::optionalInput()).
    RemoteInput(std::string_view link, protocol::Want want, T absent, EqualityPolicyPtr eq, bool bare);

    Staged stage(WireReader& in) override;
    void stageAbsent() override;
    void discard() override {}
    void take() override;
    std::size_t publish() override;
    void settle() override {}
    bool record(WireWriter& out) const override;
    void replay(WireReader& in) override;

    enum class Took : std::uint8_t { Nothing, Value, Absent };

    std::string name_;
    ValuePtr value_;
    EqualityPolicyPtr eq_;
    T absent_;
    bool bare_;
    T pending_{};                  // staging; the link's lock
    bool hasPending_ = false;      // the link's lock
    bool toAbsent_ = false;        // the link's lock
    T staged_{};                   // eval thread; swapped with pending_ under the lock
    Took took_ = Took::Nothing;    // eval thread
    ValueSlot<T> slot_;            // eval thread
};

template<typename T>
using RemoteInputPtr = std::shared_ptr<RemoteInput<T>>;

// ─────────────────────────────────────────────────────────────────────────────
// RemoteQueue<T> — a source that delivers every value a peer published, in
// arrival order. Made by Link::queue<T>().
//
// eval() returns std::vector<T>: the values that arrived since the last flush,
// or [] when there were none, as AsyncQueue's does. A delivery allocates its
// batch.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class RemoteQueue final : public NodeBase, public detail::ImportEdge, public IRemoteEnds {
public:
    /// The one end at which the peer's values arrive.
    std::vector<RemoteEnd> remoteEnds() const override { return {{drawnAs(), nullptr}}; }

    /// Values lost to a full queue since the link was made: those this end
    /// dropped and those the sender did. Any thread.
    std::uint64_t droppedCount() const noexcept { return dropped_.load(std::memory_order_relaxed); }

    // ── INode ────────────────────────────────────────────────────────────────
    ValuePtr eval(EvalContext& ctx) override;
    std::string name() const override;
    std::vector<NodePtr> inputs() const override;
    NodeKind kind() const override { return NodeKind::AsyncQueue; }
    ValuePtr heldValue() const override { return heldUnpulled() ? nullptr : value_; }
    bool givenSince(const ValuePtr& held) const override {
        return value_ != held && !get_value<std::vector<T>>(value_).empty();
    }

private:
    friend class Link;
    RemoteQueue(std::string_view link, protocol::Want want);

    Staged stage(WireReader& in) override;
    void stageAbsent() override {}
    void discard() override;
    void take() override;
    std::size_t publish() override;
    void settle() override;
    bool record(WireWriter& out) const override;
    void replay(WireReader& in) override;

    std::string name_;
    ValuePtr value_;                 // holds std::vector<T>
    ValuePtr emptyValue_;            // the one [] value
    std::vector<T> pending_;         // staging; the link's lock
    std::vector<T> drain_;           // eval thread; swapped with pending_ under the lock
    std::atomic<std::uint64_t> dropped_{0};
};

template<typename T>
using RemoteQueuePtr = std::shared_ptr<RemoteQueue<T>>;

// ─────────────────────────────────────────────────────────────────────────────
// Link — one peer: its edges and its status. Made by Endpoint::link().
//
// Declare every edge before the endpoint is installed; a declaration after it
// throws std::logic_error. An edge's name is not empty, does not start with '@'
// and is one edge's on its link: a second declaration of a name, as an import
// or as an export, throws std::invalid_argument.
// ─────────────────────────────────────────────────────────────────────────────
class Link final
    : public async::IFlushable
    , public IChannelHandler
    , public std::enable_shared_from_this<Link>
{
public:
    /// A source that holds the peer's latest value of the edge, and `absent`
    /// while the link is not attached. The peer must export an edge of this name
    /// and type.
    template<Wire T>
    RemoteInputPtr<T> input(std::string edge, T absent, EqualityPolicyPtr eq = nullptr);

    /// A source that holds the peer's latest value of the edge as
    /// std::optional<T>, and nullopt while the link is not attached. The peer
    /// exports the edge as a T, not as an optional.
    template<Wire T>
    RemoteInputPtr<std::optional<T>> optionalInput(std::string edge, EqualityPolicyPtr eq = nullptr);

    /// A source that delivers every value the peer publishes on the edge, as
    /// std::vector<T>. It holds at most maxQueueSize values between two flushes,
    /// which is at least 1 and fits 32 bits: std::invalid_argument otherwise.
    template<Wire T>
    RemoteQueuePtr<T> queue(std::string edge, std::size_t maxQueueSize,
                            Overflow overflow = Overflow::DropOldest);

    /// The peer may import `node`'s value as `edge`. The node's value is a T: the
    /// first evaluation of one that is not throws std::bad_cast out of the cycle.
    /// How the peer is served, as an input or as a queue, is the peer's choice.
    /// Throws std::invalid_argument for a null node.
    template<Wire T>
    void output(std::string edge, NodePtr node);

    /// A source whose value is this link's LinkStatus, named
    /// "<link>.@<endpoint>.status".
    NodePtr statusNode() const;

    /// The status as of the last flush. Eval thread.
    LinkStatus status() const;

    /// Why the link was last refused, by this end or by its peer; empty if it
    /// never was. Any thread.
    std::string refusal() const;

    const std::string& linkName() const noexcept { return name_; }

    // ── Replay ───────────────────────────────────────────────────────────────
    /// `tap` is called by each flush that applied something, on the eval thread,
    /// with one record of it. The record is good only until the call returns.
    /// Set it between cycles, on the thread that runs them.
    void setTap(std::function<void(ByteSpan record)> tap);

    /// Stage a record a tap was given, for the next flush to apply. Throws
    /// WireError for a record that this link's imports cannot read.
    void replay(ByteSpan record);

    /// What this link imports, as one line: each edge's name, wire type and
    /// mode. Two links whose signatures are equal read each other's records.
    std::string replaySignature() const;

    // ── IFlushable ───────────────────────────────────────────────────────────
    std::size_t flush() override;
    std::size_t pendingCount() const override;
    std::string name() const override;
    void setWakeHook(std::function<void()> hook) override;

    // ── IChannelHandler ──────────────────────────────────────────────────────
    void onUp(IChannel& channel) override;
    void onMessage(IChannel& channel, ByteSpan message) override;
    void onWritable(IChannel& channel) override;
    void onDown() override;

private:
    friend class Endpoint;
    friend class detail::FrameNode;
    Link(std::string_view endpoint, std::string name, TransportPtr transport);

    using ImportPtr = std::shared_ptr<detail::ImportEdge>;
    using ExportPtr = std::shared_ptr<detail::ExportEdge>;

    // One export as the joined peer imports it, and what of it is unsent.
    struct Outgoing {
        bool wanted = false;                 // the peer imports it
        std::uint32_t index = 0;             // its place in the peer's imports
        EdgeMode mode = EdgeMode::Input;
        std::uint32_t bound = 0;
        Overflow overflow = Overflow::DropOldest;
        Bytes latest;                        // an input's unsent value
        bool hasLatest = false;
        std::uint64_t version = 0;           // counts the values written to latest
        std::vector<Bytes> values;           // a queue's unsent values, oldest first
        std::uint32_t lost = 0;              // dropped from values, and not yet told to the peer
        // What the frame being sent holds of this edge, for frameSent().
        bool inFrame = false;
        std::uint64_t builtVersion = 0;
        std::size_t builtCount = 0;
        std::uint32_t builtLost = 0;
    };

    struct StageResult {
        bool send = false;                           // there is a frame to offer the transport
        const detail::ExportEdge* full = nullptr;    // a queue the peer declared Overflow::Detach, full
    };

    /// Throws for a declaration made too late or a name that will not do.
    void checkDeclaration(std::string_view call, std::string_view edge) const;

    /// Endpoint::wire(): no more declarations. Writes the hello and makes the frame node.
    void prepare();
    /// Endpoint::wire(): open the link on the transport.
    void open();

    // ── The eval thread, sending ─────────────────────────────────────────────
    /// The frame node: write what moved into the outbox. `values` holds every
    /// export's current value, `changed` the places of those that moved.
    StageResult stage(std::span<const std::size_t> changed, std::span<const ValuePtr> values, bool resend,
                      std::uint64_t resendSession);
    /// The frame node's output callback: offer the transport what is unsent.
    void sendFrames();
    /// The frame node: an outgoing queue the peer declared Overflow::Detach is full.
    void detach(const detail::ExportEdge& full);

    /// flush()'s path when something is staged.
    std::size_t applyArrivals();

    // The functions below are called with mu_ held.
    void beginSession();
    /// Reads one message. Returns the queue declared Overflow::Detach that it
    /// found full, or null.
    const detail::ImportEdge* handle(ByteSpan message);
    void handleHello(WireReader& in);
    const detail::ImportEdge* handleFrame(WireReader& in);
    /// Why this end will not attach to a peer that says this, or empty.
    std::string mismatch(const protocol::Hello& peer) const;
    void refuse(std::string reason);
    void stageNotAttached(LinkState state);
    void queueControl(protocol::Message kind, std::string_view text = {});
    void bindExports(const protocol::Hello& peer);
    void join();
    void stageLatest(std::size_t place, const ValuePtr& value);
    /// Writes the next frame into wire_. False when there is nothing to send.
    bool buildFrame();
    /// The frame in wire_ was taken by the transport.
    void frameSent();
    Bytes spareBytes();

    /// Send what is waiting, in order, until there is nothing or no room. Called
    /// without mu_: a transport may call back into this link from inside send().
    void pumpOut(IChannel& channel);

    /// Leave the link and open it again, for a full queue declared Overflow::Detach.
    void bounce(IChannel& channel);

    void wake() const;

    const std::string name_;
    const std::string ownPrefix_;           // "<link>.@<endpoint>.": names the nodes this end alone has
    const std::string what_;                // what a WireError calls one of this link's messages
    const std::string recordWhat_;          // and one of its replay records
    std::function<void(ByteSpan)> tap_;     // eval thread
    Bytes record_;                          // eval thread: the record being given to tap_
    const TransportPtr transport_;
    std::vector<ImportPtr> imports_;        // fixed once wired_
    std::vector<ExportPtr> exports_;        // fixed once wired_
    std::shared_ptr<detail::FrameNode> frame_;
    dag::InputPtr<LinkStatus> status_;
    bool wired_ = false;
    std::function<void()> wakeHook_;        // set before the link is opened

    // True when something is staged that flush() has not applied. Written with
    // mu_ held and read by flush() without, so a flush that finds it clear takes
    // no lock.
    std::atomic<bool> arrivals_{false};
    bool queuesHold_ = false;               // eval thread: a queue holds a batch to put back to []

    mutable std::mutex mu_;
    // ── Guarded by mu_ ───────────────────────────────────────────────────────
    ChannelPtr channel_;
    Bytes hello_;                           // this end's hello, written once by open()
    LinkStatus staged_;                     // the status the next flush publishes
    bool peerSaidHello_ = false;
    bool weAccepted_ = false;
    bool peerAccepted_ = false;
    bool joined_ = false;                   // both accepted: frames may flow
    bool refused_ = false;
    std::uint64_t lastFrame_ = 0;           // the number of the last frame applied to staging
    std::string refusal_;
    std::vector<Bytes> control_;            // hello, accept and refuse waiting to be sent, oldest first
    bool sending_ = false;                  // a thread is inside pumpOut()'s send
    std::uint64_t session_ = 0;             // counts onUp and onDown: what is unsent from an earlier one is dropped
    std::vector<Outgoing> outgoing_;        // one per export, in exports_' order
    std::vector<Bytes> spare_;              // buffers of sent queue values, kept for their capacity
    bool resendWanted_ = false;             // joined: the next flush asks the frame node for the whole state
    bool fullStaged_ = false;               // the whole state of this joining is in the outbox, or sent
    bool owed_ = false;                     // a frame is owed even if it is empty: the first of a joining
    std::uint64_t framesSent_ = 0;          // in this joining
    Bytes wire_;                            // the frame being sent: the sending thread's, under sending_
};

using LinkPtr = std::shared_ptr<Link>;

// ─────────────────────────────────────────────────────────────────────────────
// Endpoint — an engine's links, as a module.
//
//   auto endpoint = Endpoint::make("parent", transport);
//   auto child = endpoint->link("child-3");
//   ... declare the link's edges ...
//   engine.install(endpoint);
//
// install() registers each link as a source of the engine and its frame node
// as an output, in the order the links were made, and opens each on the
// transport. link() after that throws
// std::logic_error for a name the endpoint does not hold.
// ─────────────────────────────────────────────────────────────────────────────
class Endpoint final : public async::IComputeModule {
public:
    /// Throws std::invalid_argument for a null transport.
    static std::shared_ptr<Endpoint> make(std::string name, TransportPtr transport);

    /// The link of this name, made on the first call. A link's name is not empty.
    LinkPtr link(std::string_view name);

    std::string name() const override;
    void wire(async::Engine& engine) override;

private:
    Endpoint(std::string name, TransportPtr transport);

    std::string name_;
    TransportPtr transport_;
    std::vector<LinkPtr> links_;
    bool wired_ = false;
};

using EndpointPtr = std::shared_ptr<Endpoint>;

// ─────────────────────────────────────────────────────────────────────────────
// LinkReplay — plays a link's recorded flushes back into it.
//
// The counterpart of ReplayInput for a link: it holds the records a tap was
// given, each with the seq of the cycle that gave it, and on the cycle whose
// ReplayCoordinator::currentSeq() matches it stages that record in the link.
// Register it after the coordinator and before the endpoint is installed, so
// that it is flushed after the one and before the link:
//
//   engine.addSource(coordinator);
//   engine.addSource(LinkReplay::make(link, signature, records, coordinator));
//   engine.install(endpoint);
//
// Records are in ascending seq, each seq at least 1 and used once.
// ─────────────────────────────────────────────────────────────────────────────
class LinkReplay final : public async::IFlushable {
public:
    using Record = async::ReplaySample<Bytes>;

    /// `signature` is the replaySignature() of the link the records were taken
    /// from. Throws std::invalid_argument when it is not this link's.
    static std::shared_ptr<LinkReplay> make(LinkPtr link, std::string_view signature, std::vector<Record> records,
                                            async::ReplayCoordinatorPtr coordinator);

    std::size_t flush() override;
    std::size_t pendingCount() const override;
    std::string name() const override;
    /// Stored and never called: the coordinator wakes the engine.
    void setWakeHook(std::function<void()> hook) override;

private:
    LinkReplay(LinkPtr link, std::vector<Record> records, async::ReplayCoordinatorPtr coordinator);

    LinkPtr link_;
    std::vector<Record> records_;
    std::size_t cursor_ = 0;
    async::ReplayCoordinatorPtr coordinator_;
    std::function<void()> wakeHook_;
};

} // namespace dag::remote

#include "dag_remote.inl"
