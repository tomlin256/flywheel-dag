// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_link.cpp — one link, against a peer the test writes by hand.
//
// The peer is a channel handler that speaks the protocol a message at a time, so
// each test decides exactly what the link is told and when. The transport is
// Held and the engine is stepped: one thread, no clock.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include "allocation_counter.hpp"
#include "flywheel/dag.hpp"
#include "flywheel/dag_async.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_remote.hpp"
#include "flywheel/dag_state_store.hpp"
#include "flywheel/dag_timeseries.hpp"
#include "log_capture.hpp"

namespace {

using dag::ComputeNode;
using dag::NodePtr;
using dag::async::Engine;
using dag::remote::Bytes;
using dag::remote::ByteSpan;
using dag::remote::ChannelPtr;
using dag::remote::EdgeMode;
using dag::remote::Endpoint;
using dag::remote::EndpointPtr;
using dag::remote::IChannel;
using dag::remote::InProcessTransport;
using dag::remote::LinkPtr;
using dag::remote::LinkState;
using dag::remote::LinkStatus;
using dag::remote::Overflow;
using dag::remote::WireReader;
using dag::remote::WireWriter;
namespace protocol = dag::remote::protocol;

/// The far end of a link, driven by the test. It keeps what the link sent it,
/// and sends only what the test asks.
class Peer : public dag::remote::IChannelHandler, public std::enable_shared_from_this<Peer> {
public:
    static std::shared_ptr<Peer> open(const std::shared_ptr<InProcessTransport>& transport,
                                      const std::string& link) {
        auto peer = std::make_shared<Peer>();
        peer->link_ = link;
        peer->channel_ = transport->open(link, peer);
        return peer;
    }

    void onUp(IChannel&) override {
        if (!quiet) told.emplace_back("up");
    }
    void onMessage(IChannel&, const ByteSpan message) override {
        if (quiet) {
            ++quietMessages;
            return;
        }
        WireReader in(message, "the link's message");
        switch (static_cast<protocol::Message>(in.u8())) {
            case protocol::Message::Hello:
                told.emplace_back("hello");
                hello = protocol::readHello(in);
                break;
            case protocol::Message::Accept:
                told.emplace_back("accept");
                break;
            case protocol::Message::Refuse:
                told.push_back("refuse: " + in.text());
                break;
            case protocol::Message::Frame:
                told.emplace_back("frame");
                frames.emplace_back(message.begin(), message.end());
                break;
        }
    }
    void onWritable(IChannel&) override {}
    void onDown() override { told.emplace_back("down"); }

    std::vector<std::string> take() { return std::exchange(told, {}); }

    // ── What the test has the peer say ───────────────────────────────────────

    void sayHello(std::vector<protocol::Offer> exports, std::vector<protocol::Want> imports = {}) {
        sayHello(protocol::Hello{dag::remote::kProtocolVersion, link_, std::move(exports), std::move(imports)});
    }
    void sayHello(const protocol::Hello& said) {
        Bytes bytes;
        WireWriter out(bytes);
        protocol::writeHello(out, said);
        channel_->send(bytes);
    }
    void accept() {
        Bytes bytes;
        WireWriter out(bytes);
        protocol::writeAccept(out);
        channel_->send(bytes);
    }
    void refuse(const std::string& reason) {
        Bytes bytes;
        WireWriter out(bytes);
        protocol::writeRefuse(out, reason);
        channel_->send(bytes);
    }
    /// A frame of `edges` edges, which `body` writes.
    void frame(const std::uint64_t number, const std::size_t edges, const std::function<void(WireWriter&)>& body) {
        channel_->send(frameBytes(number, edges, body));
    }
    static Bytes frameBytes(const std::uint64_t number, const std::size_t edges,
                            const std::function<void(WireWriter&)>& body) {
        Bytes bytes;
        WireWriter out(bytes);
        protocol::beginFrame(out, number, edges);
        body(out);
        return bytes;
    }
    void raw(const Bytes& bytes) { channel_->send(bytes); }
    void leave() { channel_->close(); }

    std::vector<std::string> told;
    protocol::Hello hello;       // the link's, as last received
    std::vector<Bytes> frames;   // the link's, whole
    bool quiet = false;          // count messages and keep nothing: for a test that counts allocations
    std::size_t quietMessages = 0;

private:
    std::string link_;
    ChannelPtr channel_;
};

/// Writes input edge `index` of a frame.
template<typename T>
void inputEdge(WireWriter& out, const std::uint32_t index, const T& value) {
    out.u32(index);
    dag::remote::encode(out, value);
}

/// Writes queue edge `index` of a frame.
template<typename T>
void queueEdge(WireWriter& out, const std::uint32_t index, const std::vector<T>& values,
               const std::uint32_t lostBySender = 0) {
    out.u32(index);
    out.u32(lostBySender);
    out.count(values.size());
    for (const T& value : values) dag::remote::encode(out, value);
}

/// An engine with one link, "peer", that imports:
///   0  level   input<double>, absent -1
///   1  marks   input<std::vector<double>>, absent {}
///   2  events  queue<double>, of `bound`
/// and records, for each, every value an output callback was given with the
/// number of the cycle that gave it.
struct Rig {
    explicit Rig(const std::size_t bound = 4, const Overflow overflow = Overflow::DropOldest) {
        level = link->input<double>("level", -1.0);
        marks = link->input<std::vector<double>>("marks", {});
        events = link->queue<double>("events", bound, overflow);
        engine.install(endpoint);
        engine.addOutput<double>(level, [this](const double v) { levels.emplace_back(engine.cycleCount(), v); });
        engine.addOutput<std::vector<double>>(
            marks, [this](const std::vector<double>& v) { markses.emplace_back(engine.cycleCount(), v); });
        engine.addOutput<std::vector<double>>(
            events, [this](const std::vector<double>& v) { batches.emplace_back(engine.cycleCount(), v); });
        engine.addOutput<LinkStatus>(link->statusNode(), [this](const LinkStatus& s) {
            statuses.emplace_back(engine.cycleCount(), s);
        });
    }

    static std::vector<protocol::Offer> offers() {
        return {{"level", "f64"}, {"marks", "vec<f64>"}, {"events", "f64"}};
    }

    /// The peer opens the link and the two exchange hellos and accepts.
    void join() {
        peer = Peer::open(transport, "peer");
        handshake();
    }
    void handshake() {
        transport->pump();
        peer->sayHello(offers());
        peer->accept();
        transport->pump();
    }
    /// join(), and a first frame that gives level and marks.
    void attach(const double firstLevel = 1.0) {
        join();
        firstFrame(firstLevel);
    }
    void firstFrame(const double firstLevel) {
        peer->frame(1, 2, [&](WireWriter& out) {
            inputEdge(out, 0, firstLevel);
            inputEdge(out, 1, std::vector<double>{firstLevel, firstLevel});
        });
        transport->pump();
    }
    void step() { engine.step(); }

    template<typename T>
    using Seen = std::vector<std::pair<std::uint64_t, T>>;

    std::shared_ptr<InProcessTransport> transport = InProcessTransport::make();
    Engine engine;
    EndpointPtr endpoint = Endpoint::make("local", transport);
    LinkPtr link = endpoint->link("peer");
    dag::remote::RemoteInputPtr<double> level;
    dag::remote::RemoteInputPtr<std::vector<double>> marks;
    dag::remote::RemoteQueuePtr<double> events;
    std::shared_ptr<Peer> peer;

    Seen<double> levels;
    Seen<std::vector<double>> markses;
    Seen<std::vector<double>> batches;
    Seen<LinkStatus> statuses;
};

using Told = std::vector<std::string>;
using Levels = Rig::Seen<double>;
using Batches = Rig::Seen<std::vector<double>>;
using Statuses = Rig::Seen<LinkStatus>;

// ── Declarations ─────────────────────────────────────────────────────────────

TEST(RemoteLink, TheHelloSaysWhatTheLinkImports) {
    Rig rig;
    rig.join();
    EXPECT_EQ(rig.peer->hello.version, dag::remote::kProtocolVersion);
    EXPECT_EQ(rig.peer->hello.link, "peer");
    EXPECT_TRUE(rig.peer->hello.exports.empty());
    const std::vector<protocol::Want> wants{
        {"level", "f64", EdgeMode::Input, 0, Overflow::DropOldest},
        {"marks", "vec<f64>", EdgeMode::Input, 0, Overflow::DropOldest},
        {"events", "f64", EdgeMode::Queue, 4, Overflow::DropOldest}};
    EXPECT_EQ(rig.peer->hello.imports, wants);
    EXPECT_EQ(rig.peer->take(), (Told{"up", "hello", "accept"}));
}

TEST(RemoteLink, NodesAreNamedForTheirLinkAndEdge) {
    const Rig rig;
    EXPECT_EQ(rig.level->name(), "peer.level");
    EXPECT_EQ(rig.events->name(), "peer.events");
    EXPECT_EQ(rig.link->statusNode()->name(), "peer.@local.status");
    EXPECT_EQ(rig.link->name(), "peer");
    EXPECT_EQ(rig.endpoint->name(), "local");
    EXPECT_TRUE(rig.level->inputs().empty());
}

TEST(RemoteLink, ADeclarationAfterInstallOrWithABadNameThrows) {
    Rig rig;
    try {
        rig.link->input<double>("late", 0.0);
        FAIL() << "declared an edge after install";
    } catch (const std::logic_error& e) {
        EXPECT_STREQ(e.what(), "dag::remote: link 'peer': input('late') after its endpoint was installed: "
                               "declare every edge before Engine::install()");
    }
    EXPECT_THROW(rig.link->queue<double>("late", 4), std::logic_error);
    EXPECT_THROW(rig.endpoint->link("another"), std::logic_error);
    EXPECT_EQ(rig.endpoint->link("peer"), rig.link);

    const auto transport = InProcessTransport::make();
    const auto endpoint = Endpoint::make("e", transport);
    const auto link = endpoint->link("l");
    EXPECT_EQ(endpoint->link("l"), link);
    link->input<double>("x", 0.0);
    EXPECT_THROW(link->input<double>("x", 0.0), std::invalid_argument);
    EXPECT_THROW(link->queue<double>("x", 4), std::invalid_argument);
    EXPECT_THROW(link->input<double>("", 0.0), std::invalid_argument);
    EXPECT_THROW(link->input<double>("@status", 0.0), std::invalid_argument);
    EXPECT_THROW(link->queue<double>("q", 0), std::invalid_argument);
    EXPECT_THROW(endpoint->link(""), std::invalid_argument);
    EXPECT_THROW(Endpoint::make("e", nullptr), std::invalid_argument);
}

// ── Absent, attached, absent again ───────────────────────────────────────────

TEST(RemoteLink, BeforeAnAttachAnInputHoldsItsAbsentValueAndTheStatusIsAbsent) {
    Rig rig;
    rig.step();
    EXPECT_EQ(rig.levels, (Levels{{1, -1.0}}));
    EXPECT_EQ(rig.batches, (Batches{{1, {}}}));
    EXPECT_EQ(rig.statuses, (Statuses{{1, LinkStatus{LinkState::Absent, 0}}}));
    EXPECT_FALSE(rig.link->status().attached());

    // Joined and accepted, with no frame yet: still absent.
    rig.join();
    rig.step();
    EXPECT_EQ(rig.levels.size(), 1u);
    EXPECT_EQ(rig.statuses.size(), 1u);
}

TEST(RemoteLink, AnAttachTurnsTheStatusAndDeliversTheFirstFrameInOneCycle) {
    Rig rig;
    rig.step();
    rig.attach(5.0);
    rig.step();
    EXPECT_EQ(rig.levels, (Levels{{1, -1.0}, {2, 5.0}}));
    EXPECT_EQ(rig.markses.back(), (std::pair<std::uint64_t, std::vector<double>>{2, {5.0, 5.0}}));
    EXPECT_EQ(rig.statuses, (Statuses{{1, {LinkState::Absent, 0}}, {2, {LinkState::Attached, 1}}}));
    EXPECT_TRUE(rig.link->status().attached());
    EXPECT_EQ(rig.level->current(), 5.0);
}

TEST(RemoteLink, AFrameIsAppliedWholeInOneCycle) {
    Rig rig;
    // A consumer of both inputs: it would see a mix if they changed in two cycles.
    std::vector<std::pair<double, std::size_t>> seen;
    const auto both = ComputeNode<double, double, std::vector<double>>::make(
        "both", {rig.level, rig.marks},
        [&seen](const double level, const std::vector<double>& marks) {
            seen.emplace_back(level, marks.size());
            return level;
        });
    rig.engine.addOutput<double>(both, [](double) {});
    rig.step();
    rig.attach(1.0);
    rig.step();
    rig.peer->frame(2, 2, [](WireWriter& out) {
        inputEdge(out, 0, 2.0);
        inputEdge(out, 1, std::vector<double>{2.0, 2.0, 2.0});
    });
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(seen, (std::vector<std::pair<double, std::size_t>>{{-1.0, 0}, {1.0, 2}, {2.0, 3}}));
}

TEST(RemoteLink, FramesBetweenTwoCyclesConflateForAnInputAndAllArriveForAQueue) {
    Rig rig;
    rig.attach(1.0);
    rig.step();
    rig.peer->frame(2, 2, [](WireWriter& out) {
        inputEdge(out, 0, 2.0);
        queueEdge(out, 2, std::vector<double>{10.0, 11.0});
    });
    rig.peer->frame(3, 2, [](WireWriter& out) {
        inputEdge(out, 0, 3.0);
        queueEdge(out, 2, std::vector<double>{12.0});
    });
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.levels, (Levels{{1, 1.0}, {2, 3.0}}));
    EXPECT_EQ(rig.batches, (Batches{{1, {}}, {2, {10.0, 11.0, 12.0}}}));

    // The batch is read once: a later pull reads [].
    rig.peer->frame(4, 1, [](WireWriter& out) { inputEdge(out, 0, 4.0); });
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.level->current(), 4.0);
    dag::EvalContext ctx;
    const dag::ValuePtr batch = rig.events->eval(ctx);
    EXPECT_TRUE(dag::get_value<std::vector<double>>(batch).empty());
    EXPECT_EQ(rig.batches.size(), 2u);   // and an empty batch wakes nobody
}

TEST(RemoteLink, AFrameThatChangesNothingFiresNothing) {
    Rig rig;
    rig.attach(1.0);
    rig.step();
    const std::uint64_t callbacks = rig.engine.callbacksFired();
    rig.peer->frame(2, 1, [](WireWriter& out) { inputEdge(out, 0, 1.0); });
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.engine.callbacksFired(), callbacks);
}

TEST(RemoteLink, ADownGivesTheAbsentValueAnEmptyBatchAndAbsentInOneCycle) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.transport->sever("peer");
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.levels, (Levels{{1, 5.0}, {2, -1.0}}));
    EXPECT_EQ(rig.markses.back(), (std::pair<std::uint64_t, std::vector<double>>{2, {}}));
    EXPECT_EQ(rig.statuses, (Statuses{{1, {LinkState::Attached, 1}}, {2, {LinkState::Absent, 1}}}));
}

TEST(RemoteLink, AReattachCountsAndBeginsFromThePeersState) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.transport->sever("peer");
    rig.transport->pump();
    rig.step();
    rig.transport->restore("peer");
    rig.handshake();
    rig.step();
    EXPECT_EQ(rig.statuses.size(), 2u);   // joined again, and still absent until the first frame
    rig.firstFrame(7.0);
    rig.step();
    EXPECT_EQ(rig.levels.back(), (std::pair<std::uint64_t, double>{4, 7.0}));
    EXPECT_EQ(rig.statuses.back(), (std::pair<std::uint64_t, LinkStatus>{4, {LinkState::Attached, 2}}));
}

TEST(RemoteLink, APeerThatGoesAndComesBackBetweenTwoCyclesShowsInTheCountAlone) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.transport->sever("peer");
    rig.transport->restore("peer");
    rig.handshake();
    rig.firstFrame(5.0);
    rig.step();
    // The value never moved, so its consumers were not woken; the status did.
    EXPECT_EQ(rig.levels, (Levels{{1, 5.0}}));
    EXPECT_EQ(rig.statuses, (Statuses{{1, {LinkState::Attached, 1}}, {2, {LinkState::Attached, 2}}}));
}

TEST(RemoteLink, APeerThatLeavesIsADown) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.peer->leave();
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.levels.back().second, -1.0);
    EXPECT_EQ(rig.link->status(), (LinkStatus{LinkState::Absent, 1}));
}

// ── Refusals ─────────────────────────────────────────────────────────────────

/// The link's status, its reason and what it told the peer, after the peer said `hello`.
struct Refusal {
    LinkStatus status;
    std::string reason;
    Told told;
    std::size_t warnings = 0;
};

Refusal refusalOf(const std::function<void(protocol::Hello&)>& edit) {
    const LogCapture log;
    Rig rig;
    rig.peer = Peer::open(rig.transport, "peer");
    rig.transport->pump();
    protocol::Hello hello{dag::remote::kProtocolVersion, "peer", Rig::offers(), {}};
    edit(hello);
    rig.peer->sayHello(hello);
    rig.peer->accept();
    rig.transport->pump();
    rig.step();
    return {rig.link->status(), rig.link->refusal(), rig.peer->take(), log.count(LogCapture::Level::warn)};
}

TEST(RemoteLink, AMatchingHelloIsNotRefused) {
    const Refusal none = refusalOf([](protocol::Hello&) {});
    EXPECT_EQ(none.status.state, LinkState::Absent);
    EXPECT_EQ(none.reason, "");
    EXPECT_EQ(none.warnings, 0u);
}

TEST(RemoteLink, AnotherProtocolVersionIsRefused) {
    const Refusal refusal = refusalOf([](protocol::Hello& hello) { hello.version = 2; });
    EXPECT_EQ(refusal.status, (LinkStatus{LinkState::Refused, 0}));
    EXPECT_EQ(refusal.reason, "the peer speaks protocol version 2 and this end speaks 1");
    EXPECT_EQ(refusal.told, (Told{"up", "hello", "refuse: " + refusal.reason}));
    EXPECT_EQ(refusal.warnings, 1u);
}

TEST(RemoteLink, AnImportThePeerDoesNotExportIsRefused) {
    const Refusal refusal = refusalOf([](protocol::Hello& hello) { hello.exports.erase(hello.exports.begin()); });
    EXPECT_EQ(refusal.status.state, LinkState::Refused);
    EXPECT_EQ(refusal.reason, "this end imports 'level' as f64 and the peer exports no edge of that name");
    EXPECT_EQ(refusal.told.back(), "refuse: " + refusal.reason);
    EXPECT_EQ(refusal.warnings, 1u);
}

TEST(RemoteLink, AnImportThePeerExportsAsAnotherTypeIsRefused) {
    const Refusal refusal = refusalOf([](protocol::Hello& hello) { hello.exports[1].type = "vec<f32>"; });
    EXPECT_EQ(refusal.status.state, LinkState::Refused);
    EXPECT_EQ(refusal.reason, "this end imports 'marks' as vec<f64> and the peer exports it as vec<f32>");
}

TEST(RemoteLink, AnEdgeThePeerImportsAndThisEndDoesNotExportIsRefused) {
    const Refusal refusal = refusalOf([](protocol::Hello& hello) {
        hello.imports.push_back({"enabled", "bool", EdgeMode::Input, 0, Overflow::DropOldest});
    });
    EXPECT_EQ(refusal.status.state, LinkState::Refused);
    EXPECT_EQ(refusal.reason, "the peer imports 'enabled' as bool and this end exports no edge of that name");
}

TEST(RemoteLink, AHelloForAnotherLinkIsRefused) {
    const Refusal refusal = refusalOf([](protocol::Hello& hello) { hello.link = "other"; });
    EXPECT_EQ(refusal.reason, "the peer's hello is for link 'other' and this end is link 'peer'");
}

TEST(RemoteLink, AnExportNobodyImportsIsAllowed) {
    const Refusal none = refusalOf([](protocol::Hello& hello) { hello.exports.push_back({"extra", "str"}); });
    EXPECT_EQ(none.reason, "");
    EXPECT_EQ(none.told, (Told{"up", "hello", "accept"}));
}

TEST(RemoteLink, APeersRefusalShowsAsRefusedWithItsReason) {
    const LogCapture log;
    Rig rig;
    rig.peer = Peer::open(rig.transport, "peer");
    rig.transport->pump();
    rig.peer->sayHello(Rig::offers());
    rig.peer->refuse("not today");
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.link->status().state, LinkState::Refused);
    EXPECT_EQ(rig.link->refusal(), "the peer refused: not today");
    EXPECT_EQ(log.count(LogCapture::Level::warn, "link 'peer' was refused by its peer: not today"), 1u);
    EXPECT_EQ(rig.peer->take(), (Told{"up", "hello", "accept"}));   // and no refusal back
}

TEST(RemoteLink, AnAttachedLinkThatIsRefusedGoesToItsAbsentValues) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.peer->refuse("changed my mind");
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.levels.back(), (std::pair<std::uint64_t, double>{2, -1.0}));
    EXPECT_EQ(rig.statuses.back(), (std::pair<std::uint64_t, LinkStatus>{2, {LinkState::Refused, 1}}));
}

/// The reason the link gives for refusing what `misbehave` has an attached peer send.
std::string protocolRefusal(const std::function<void(Rig&)>& misbehave) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.transport->pump();   // the link's own first frame
    rig.peer->take();
    misbehave(rig);
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.link->status().state, LinkState::Refused);
    EXPECT_EQ(rig.level->current(), -1.0);
    const Told told = rig.peer->take();
    EXPECT_EQ(told.size(), 1u);
    if (told.size() == 1) { EXPECT_EQ(told[0], "refuse: " + rig.link->refusal()); }
    return rig.link->refusal();
}

TEST(RemoteLink, AFrameOutOfOrderIsRefused) {
    EXPECT_EQ(protocolRefusal([](Rig& rig) { rig.peer->frame(3, 0, [](WireWriter&) {}); }),
              "a message is frame 3 after frame 1: the transport lost or repeated a "
              "message");
    EXPECT_EQ(protocolRefusal([](Rig& rig) { rig.peer->frame(1, 0, [](WireWriter&) {}); }),
              "a message is frame 1 after frame 1: the transport lost or repeated a "
              "message");
}

TEST(RemoteLink, AMessageThatCannotBeReadIsRefused) {
    EXPECT_EQ(protocolRefusal([](Rig& rig) { rig.peer->raw(Bytes{std::byte{9}}); }),
              "a message starts with byte 9, which is no message");
    EXPECT_EQ(protocolRefusal([](Rig& rig) { rig.peer->raw(Bytes{}); }),
              "a message is cut short: 1 bytes wanted, 0 left");
    // An edge the link does not import.
    EXPECT_EQ(protocolRefusal([](Rig& rig) {
                  rig.peer->frame(2, 1, [](WireWriter& out) { inputEdge(out, 7, 1.0); });
              }),
              "a message names import 7 of 3");
    // A value of another type's size.
    EXPECT_EQ(protocolRefusal([](Rig& rig) {
                  rig.peer->frame(2, 1, [](WireWriter& out) { inputEdge(out, 0, true); });
              }),
              "a message is cut short: 8 bytes wanted, 1 left");
    // Bytes after the last edge.
    EXPECT_EQ(protocolRefusal([](Rig& rig) {
                  rig.peer->frame(2, 0, [](WireWriter& out) { out.u8(0); });
              }),
              "a message has 1 bytes after its value");
    EXPECT_EQ(protocolRefusal([](Rig& rig) { rig.peer->sayHello(Rig::offers()); }),
              "a message is a second hello");
    EXPECT_EQ(protocolRefusal([](Rig& rig) { rig.peer->accept(); }),
              "a message is a second accept");
}

TEST(RemoteLink, AFrameBeforeTheAttachIsRefused) {
    Rig rig;
    rig.peer = Peer::open(rig.transport, "peer");
    rig.transport->pump();
    rig.peer->sayHello(Rig::offers());
    rig.peer->frame(1, 0, [](WireWriter&) {});   // before the peer's accept
    rig.transport->pump();
    EXPECT_EQ(rig.link->refusal(), "a message is a frame before the attach");

    Rig early;
    early.peer = Peer::open(early.transport, "peer");
    early.transport->pump();
    early.peer->accept();
    early.transport->pump();
    EXPECT_EQ(early.link->refusal(), "a message is an accept before the peer's hello");
}

TEST(RemoteLink, ABrokenFrameLeavesNothingOfItselfBehind) {
    Rig rig;
    rig.attach(5.0);
    rig.step();
    // The first edge is good and the second is cut short.
    rig.peer->frame(2, 2, [](WireWriter& out) {
        queueEdge(out, 2, std::vector<double>{10.0});
        out.u32(0);
    });
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.link->status().state, LinkState::Refused);
    EXPECT_EQ(rig.batches, (Batches{{1, {}}}));
}

TEST(RemoteLink, ARefusedLinkReadsNothingMoreUntilTheEndsPartAndThenAttaches) {
    const LogCapture log;
    Rig rig;
    rig.attach(5.0);
    rig.step();
    rig.peer->raw(Bytes{std::byte{9}});
    rig.peer->frame(2, 1, [](WireWriter& out) { inputEdge(out, 0, 6.0); });
    rig.peer->raw(Bytes{std::byte{9}});
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.link->status().state, LinkState::Refused);
    EXPECT_EQ(rig.level->current(), -1.0);
    EXPECT_EQ(log.count(LogCapture::Level::warn), 1u);

    rig.transport->sever("peer");
    rig.transport->pump();
    rig.step();
    EXPECT_EQ(rig.link->status().state, LinkState::Absent);
    rig.transport->restore("peer");
    rig.handshake();
    rig.firstFrame(8.0);
    rig.step();
    EXPECT_EQ(rig.link->status(), (LinkStatus{LinkState::Attached, 2}));
    EXPECT_EQ(rig.level->current(), 8.0);
}

// ── A full queue ─────────────────────────────────────────────────────────────

TEST(RemoteLink, AFullQueueDropsTheOldestAndCountsItWithTheSendersOwn) {
    Rig rig(3);
    rig.attach(1.0);
    rig.step();
    rig.peer->frame(2, 1, [](WireWriter& out) { queueEdge(out, 2, std::vector<double>{1.0, 2.0}); });
    rig.peer->frame(3, 1, [](WireWriter& out) { queueEdge(out, 2, std::vector<double>{3.0, 4.0, 5.0}, 7); });
    rig.transport->pump();
    EXPECT_EQ(rig.events->droppedCount(), 9u);   // two here, seven the sender said
    rig.step();
    EXPECT_EQ(rig.batches.back().second, (std::vector<double>{3.0, 4.0, 5.0}));
    EXPECT_TRUE(rig.link->status().attached());
}

TEST(RemoteLink, AFullQueueDeclaredDetachPartsTheLinkWhichAttachesAgain) {
    const LogCapture log;
    Rig rig(2, Overflow::Detach);
    rig.attach(1.0);
    rig.step();
    rig.transport->pump();   // the link's own first frame
    rig.peer->take();
    rig.peer->frame(2, 1, [](WireWriter& out) { queueEdge(out, 2, std::vector<double>{1.0, 2.0, 3.0}); });
    rig.transport->pump();
    // The link left and opened again: the peer was told down, then up, and sent the link's hello.
    EXPECT_EQ(rig.peer->take(), (Told{"down", "up", "hello"}));
    EXPECT_EQ(log.count(LogCapture::Level::warn,
                        "link 'peer': queue 'events' is full at 2 and is declared Overflow::Detach"),
              1u);
    rig.step();
    EXPECT_EQ(rig.link->status(), (LinkStatus{LinkState::Absent, 1}));
    EXPECT_EQ(rig.level->current(), -1.0);
    EXPECT_EQ(rig.batches, (Batches{{1, {}}}));   // nothing of the batch with a hole
    EXPECT_EQ(rig.events->droppedCount(), 0u);

    rig.peer->sayHello(Rig::offers());
    rig.peer->accept();
    rig.transport->pump();
    rig.firstFrame(9.0);
    rig.step();
    EXPECT_EQ(rig.link->status(), (LinkStatus{LinkState::Attached, 2}));
    EXPECT_EQ(rig.level->current(), 9.0);
}

// ── Waking, and what a flush costs ───────────────────────────────────────────

TEST(RemoteLink, AJoiningAFrameAndADownEachWakeTheEngine) {
    Rig rig;
    int wakes = 0;
    rig.link->setWakeHook([&wakes] { ++wakes; });
    rig.peer = Peer::open(rig.transport, "peer");
    rig.transport->pump();
    rig.peer->sayHello(Rig::offers());
    rig.transport->pump();
    EXPECT_EQ(wakes, 0);   // a hello changes nothing a graph sees, and asks nothing of it
    rig.peer->accept();
    rig.transport->pump();
    EXPECT_EQ(wakes, 1);   // joined: a cycle must send this end's state
    rig.firstFrame(1.0);
    EXPECT_EQ(wakes, 2);
    EXPECT_EQ(rig.link->pendingCount(), 1u);
    rig.step();
    EXPECT_EQ(rig.link->pendingCount(), 0u);
    rig.transport->sever("peer");
    rig.transport->pump();
    EXPECT_EQ(wakes, 3);
}

TEST(RemoteLink, AnIdleFlushAndAWarmFrameAllocateNothing) {
    Rig rig;
    rig.attach(1.0);
    rig.step();
    std::vector<Bytes> frames;
    for (std::uint64_t n = 2; n < 12; ++n)
        frames.push_back(Peer::frameBytes(n, 2, [n](WireWriter& out) {
            inputEdge(out, 0, static_cast<double>(n));
            inputEdge(out, 1, std::vector<double>{static_cast<double>(n), 0.0});
        }));
    const auto deliver = [&](const std::size_t i) {
        rig.peer->raw(frames[i]);
        rig.transport->pump();
        rig.link->flush();
    };
    for (std::size_t i = 0; i < 6; ++i) deliver(i);   // every buffer has been round

    EXPECT_EQ(allocation_counter::allocations_during([&] { deliver(6); deliver(7); deliver(8); }), 0);
    EXPECT_EQ(rig.level->current(), 10.0);
    EXPECT_EQ(allocation_counter::allocations_during([&] { rig.link->flush(); rig.link->flush(); }), 0);
}

// ── Sending ──────────────────────────────────────────────────────────────────

/// A type that counts how often it is written, to show that it never is.
struct Counted {
    double value = 0.0;
    friend bool operator==(const Counted&, const Counted&) = default;
};
int countedEncodes = 0;

} // namespace

template<>
struct dag::remote::WireType<Counted> {
    static std::string name() { return "test.counted/1"; }
    static void encode(WireWriter& out, const Counted& counted) {
        ++countedEncodes;
        dag::remote::encode(out, counted.value);
    }
    static void decode(WireReader& in, Counted& counted) { dag::remote::decode(in, counted.value); }
};

namespace {

std::string listOf(const std::vector<double>& values) {
    std::string text = "[";
    for (const double v : values) {
        if (text.size() > 1) text += ',';
        text += std::format("{}", v);
    }
    return text + "]";
}

/// An engine whose one link, "peer", exports, in this order:
///   price  double
///   book   std::vector<double>
///   tick   double
///   spare  Counted, which the peer never imports
/// to a peer that imports, in this order: 0 book as an input, 1 tick as a queue,
/// 2 price as an input.
struct SendRig {
    SendRig() {
        price = engine.makeInput<double>("price", 1.0);
        book = engine.makeInput<std::vector<double>>("book", std::vector<double>{1.0, 2.0});
        tick = engine.makeInput<double>("tick", 0.0);
        spare = engine.makeInput<Counted>("spare", Counted{});
        link->output<double>("price", price);
        link->output<std::vector<double>>("book", book);
        link->output<double>("tick", tick);
        link->output<Counted>("spare", spare);
        engine.install(endpoint);
        countedEncodes = 0;
    }

    static std::vector<protocol::Want> wants(const std::uint32_t bound, const Overflow overflow) {
        return {{"book", "vec<f64>", EdgeMode::Input, 0, Overflow::DropOldest},
                {"tick", "f64", EdgeMode::Queue, bound, overflow},
                {"price", "f64", EdgeMode::Input, 0, Overflow::DropOldest}};
    }

    /// The peer joins; the cycle that follows sends the first frame, which the pump delivers.
    void attach(const std::uint32_t bound = 4, const Overflow overflow = Overflow::DropOldest) {
        peer = Peer::open(transport, "peer");
        handshake(bound, overflow);
    }
    void handshake(const std::uint32_t bound = 4, const Overflow overflow = Overflow::DropOldest) {
        transport->pump();
        peer->sayHello({}, wants(bound, overflow));
        peer->accept();
        transport->pump();
        engine.step();
        transport->pump();
    }

    /// The frames the peer has had since the last call, each as
    /// "frame <number> edge=value ...", in the order the frame holds its edges.
    std::vector<std::string> frames() {
        std::vector<std::string> out;
        for (const Bytes& frame : std::exchange(peer->frames, {})) {
            WireReader in(frame, "a frame");
            in.u8();
            std::string text = "frame " + std::to_string(in.u64());
            const std::size_t edges = in.count(4);
            for (std::size_t i = 0; i < edges; ++i) {
                const std::uint32_t index = in.u32();
                if (index == 0) {
                    std::vector<double> value;
                    dag::remote::decode(in, value);
                    text += " book=" + listOf(value);
                } else if (index == 1) {
                    const std::uint32_t lost = in.u32();
                    std::vector<double> values(in.count());
                    for (double& value : values) dag::remote::decode(in, value);
                    text += " tick=" + listOf(values);
                    if (lost != 0) text += "~" + std::to_string(lost);
                } else {
                    double value = 0.0;
                    dag::remote::decode(in, value);
                    text += " price=" + std::format("{}", value);
                }
            }
            in.expectDone();
            out.push_back(std::move(text));
        }
        return out;
    }

    /// Set the inputs, run a cycle and deliver what it sent.
    void cycle() {
        engine.step();
        transport->pump();
    }

    std::shared_ptr<InProcessTransport> transport = InProcessTransport::make();
    Engine engine;
    EndpointPtr endpoint = Endpoint::make("local", transport);
    LinkPtr link = endpoint->link("peer");
    dag::InputPtr<double> price;
    dag::InputPtr<std::vector<double>> book;
    dag::InputPtr<double> tick;
    dag::InputPtr<Counted> spare;
    std::shared_ptr<Peer> peer;
};

using Frames = std::vector<std::string>;

TEST(RemoteLinkSending, TheHelloSaysWhatTheLinkExports) {
    SendRig rig;
    rig.attach();
    const std::vector<protocol::Offer> offers{
        {"price", "f64"}, {"book", "vec<f64>"}, {"tick", "f64"}, {"spare", "test.counted/1"}};
    EXPECT_EQ(rig.peer->hello.exports, offers);
    EXPECT_TRUE(rig.peer->hello.imports.empty());
}

TEST(RemoteLinkSending, TheFirstFrameCarriesEveryInputThePeerImportsAndNoQueuedValue) {
    SendRig rig;
    rig.engine.step();   // the values were published before any peer was there
    rig.attach();
    EXPECT_EQ(rig.frames(), (Frames{"frame 1 price=1 book=[1,2]"}));
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{});
}

TEST(RemoteLinkSending, APeerThatImportsNothingIsStillSentAFirstFrame) {
    Rig rig;   // exports nothing
    rig.attach();
    rig.step();
    rig.transport->pump();
    ASSERT_EQ(rig.peer->frames.size(), 1u);
    EXPECT_EQ(rig.peer->frames[0], Peer::frameBytes(1, 0, [](WireWriter&) {}));
}

TEST(RemoteLinkSending, AFrameHoldsWhatChangedInItsCycleAndACycleThatChangedNothingSendsNone) {
    SendRig rig;
    rig.attach();
    rig.frames();

    rig.price->set(2.0);
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{"frame 2 price=2"});

    rig.price->set(3.0);
    rig.book->set({3.0});
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{"frame 3 price=3 book=[3]"});

    rig.price->set(3.0);   // equal: the node does not fire
    rig.cycle();
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{});
}

TEST(RemoteLinkSending, AnEdgeImportedAsAQueueSendsEveryValuePublishedAfterTheAttach) {
    SendRig rig;
    rig.tick->set(-1.0);   // before the attach: not sent
    rig.engine.step();
    rig.attach();
    rig.frames();
    rig.tick->set(1.0);
    rig.cycle();
    rig.tick->set(2.0);
    rig.cycle();
    EXPECT_EQ(rig.frames(), (Frames{"frame 2 tick=[1]", "frame 3 tick=[2]"}));
}

TEST(RemoteLinkSending, AnExportNobodyImportsIsNeverWritten) {
    SendRig rig;
    rig.attach();
    rig.frames();
    rig.spare->set(Counted{5.0});
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{});
    EXPECT_EQ(countedEncodes, 0);
}

TEST(RemoteLinkSending, WhileTheTransportHasNoRoomInputsConflateAndQueuedValuesWait) {
    SendRig rig;
    rig.attach();
    rig.frames();
    rig.transport->setCapacity(1);

    rig.price->set(2.0);
    rig.tick->set(1.0);
    rig.engine.step();     // taken by the transport, and not yet delivered
    rig.price->set(3.0);
    rig.tick->set(2.0);
    rig.engine.step();     // no room
    rig.price->set(4.0);
    rig.tick->set(3.0);
    rig.book->set({4.0});
    rig.engine.step();     // no room

    // The pump delivers the first, tells the link there is room, and delivers
    // what the link then sends: one frame, numbered next, that is the state at
    // the end of the last cycle with every queued value.
    rig.transport->pump();
    EXPECT_EQ(rig.frames(), (Frames{"frame 2 price=2 tick=[1]", "frame 3 price=4 book=[4] tick=[2,3]"}));
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{});
}

TEST(RemoteLinkSending, AFullOutgoingQueueDropsTheOldestAndTellsThePeerHowMany) {
    SendRig rig;
    rig.attach(2);
    rig.frames();
    rig.transport->setCapacity(1);
    rig.price->set(2.0);
    rig.engine.step();   // fills the transport
    for (const double t : {1.0, 2.0, 3.0, 4.0}) {
        rig.tick->set(t);
        rig.engine.step();
    }
    rig.transport->pump();
    EXPECT_EQ(rig.frames(), (Frames{"frame 2 price=2", "frame 3 tick=[3,4]~2"}));

    // The count was told once.
    rig.tick->set(5.0);
    rig.cycle();
    EXPECT_EQ(rig.frames(), Frames{"frame 4 tick=[5]"});
}

TEST(RemoteLinkSending, AFullOutgoingQueueThePeerDeclaredDetachPartsTheLink) {
    const LogCapture log;
    SendRig rig;
    rig.attach(2, Overflow::Detach);
    rig.frames();
    rig.peer->take();
    rig.transport->setCapacity(1);
    rig.price->set(2.0);
    rig.engine.step();
    for (const double t : {1.0, 2.0, 3.0}) {
        rig.tick->set(t);
        rig.engine.step();
    }
    EXPECT_EQ(log.count(LogCapture::Level::warn,
                        "link 'peer': the peer has not taken the values of queue 'tick', which it declared "
                        "Overflow::Detach"),
              1u);
    rig.transport->pump();
    // What was in flight went with the joining; the link left and opened again.
    EXPECT_EQ(rig.peer->take(), (Told{"down", "up", "hello"}));
    EXPECT_EQ(rig.frames(), Frames{});

    rig.transport->setCapacity(100);   // room for the test's peer to say hello and accept at once
    rig.handshake(2, Overflow::Detach);
    EXPECT_EQ(rig.frames(), Frames{"frame 1 price=2 book=[1,2]"});   // the state, and none of the queued values
}

TEST(RemoteLinkSending, AReattachBeginsAgainAtFrameOneWithTheWholeState) {
    SendRig rig;
    rig.attach();
    rig.price->set(2.0);
    rig.cycle();
    rig.frames();
    rig.transport->sever("peer");
    rig.transport->pump();
    rig.price->set(3.0);
    rig.tick->set(9.0);
    rig.cycle();   // nobody to send to
    rig.transport->restore("peer");
    rig.handshake();
    EXPECT_EQ(rig.frames(), Frames{"frame 1 price=3 book=[1,2]"});
}

TEST(RemoteLinkSending, WhatWasUnsentWhenThePeerWentIsNotSentToTheNextOne) {
    SendRig rig;
    rig.attach();
    rig.frames();
    rig.transport->setCapacity(1);
    rig.price->set(2.0);
    rig.engine.step();
    rig.price->set(3.0);
    rig.tick->set(1.0);
    rig.engine.step();   // unsent
    rig.transport->sever("peer");
    rig.transport->pump();
    EXPECT_EQ(rig.frames(), Frames{});
    rig.transport->setCapacity(100);   // room for the test's peer to say hello and accept at once
    rig.transport->restore("peer");
    rig.handshake();
    EXPECT_EQ(rig.frames(), Frames{"frame 1 price=3 book=[1,2]"});
}

TEST(RemoteLinkSending, ANodeThatThrowsSendsNothingAndTheNextCycleSendsItAll) {
    const auto transport = InProcessTransport::make();
    Engine engine;
    const auto endpoint = Endpoint::make("local", transport);
    const auto link = endpoint->link("peer");
    const auto steady = engine.makeInput<double>("steady", 1.0);
    const auto source = engine.makeInput<double>("source", 1.0);
    bool fail = false;
    const auto flaky = ComputeNode<double, double>::make("flaky", {source}, [&fail](const double v) {
        if (fail) throw std::runtime_error("flaky");
        return v * 10.0;
    });
    link->output<double>("steady", steady);
    link->output<double>("flaky", flaky);
    engine.install(endpoint);
    const auto peer = Peer::open(transport, "peer");
    transport->pump();
    peer->sayHello({}, {{"steady", "f64", EdgeMode::Input, 0, Overflow::DropOldest},
                        {"flaky", "f64", EdgeMode::Input, 0, Overflow::DropOldest}});
    peer->accept();
    transport->pump();
    engine.step();
    transport->pump();
    ASSERT_EQ(peer->frames.size(), 1u);

    fail = true;
    steady->set(2.0);
    source->set(2.0);
    EXPECT_THROW(engine.step(), std::runtime_error);
    transport->pump();
    EXPECT_EQ(peer->frames.size(), 1u);

    fail = false;
    engine.step();
    transport->pump();
    ASSERT_EQ(peer->frames.size(), 2u);
    EXPECT_EQ(peer->frames[1], Peer::frameBytes(2, 2, [](WireWriter& out) {
        inputEdge(out, 0, 2.0);
        inputEdge(out, 1, 20.0);
    }));
}

TEST(RemoteLinkSending, ANodeWhoseValueIsNotTheDeclaredTypeThrowsOutOfTheCycle) {
    const auto transport = InProcessTransport::make();
    Engine engine;
    const auto endpoint = Endpoint::make("local", transport);
    const auto link = endpoint->link("peer");
    const auto flag = engine.makeInput<bool>("flag", true);
    link->output<double>("flag", flag);
    engine.install(endpoint);
    const auto peer = Peer::open(transport, "peer");
    transport->pump();
    peer->sayHello({}, {{"flag", "f64", EdgeMode::Input, 0, Overflow::DropOldest}});
    peer->accept();
    transport->pump();
    EXPECT_THROW(engine.step(), std::bad_cast);
}

TEST(RemoteLinkSending, APeerThatImportsAnExportAsAnotherTypeOrAQueueOfNothingIsRefused) {
    SendRig rig;
    rig.peer = Peer::open(rig.transport, "peer");
    rig.transport->pump();
    auto wants = SendRig::wants(4, Overflow::DropOldest);
    wants[2].type = "str";
    rig.peer->sayHello({}, wants);
    rig.transport->pump();
    EXPECT_EQ(rig.link->refusal(), "the peer imports 'price' as str and this end exports it as f64");

    SendRig other;
    other.peer = Peer::open(other.transport, "peer");
    other.transport->pump();
    other.peer->sayHello({}, SendRig::wants(0, Overflow::DropOldest));
    other.transport->pump();
    EXPECT_EQ(other.link->refusal(), "the peer imports 'tick' as a queue that holds nothing");
}

TEST(RemoteLinkSending, AnOutputDeclaredTwiceLateOrWithNoNodeThrows) {
    SendRig rig;
    EXPECT_THROW(rig.link->output<double>("late", rig.price), std::logic_error);

    const auto transport = InProcessTransport::make();
    const auto endpoint = Endpoint::make("e", transport);
    const auto link = endpoint->link("l");
    link->output<double>("x", rig.price);
    EXPECT_THROW(link->output<double>("x", rig.price), std::invalid_argument);
    EXPECT_THROW(link->output<double>("y", nullptr), std::invalid_argument);
    EXPECT_THROW(link->output<double>("@out", rig.price), std::invalid_argument);
    // A name is one edge, whichever way it goes.
    EXPECT_THROW(link->input<double>("x", 0.0), std::invalid_argument);
    EXPECT_THROW(link->queue<double>("x", 4), std::invalid_argument);
    link->input<double>("z", 0.0);
    EXPECT_THROW(link->output<double>("z", rig.price), std::invalid_argument);
}

TEST(RemoteLinkSending, TheFrameNodeHasEveryExportedNodeAsAnInput) {
    const SendRig rig;
    const auto outputs = rig.engine.outputNodes();
    ASSERT_EQ(outputs.size(), 1u);
    EXPECT_EQ(outputs[0]->name(), "peer.@local.out");
    const auto inputs = outputs[0]->inputs();
    ASSERT_EQ(inputs.size(), 4u);
    EXPECT_EQ(inputs[0]->name(), "price");
    EXPECT_EQ(inputs[3]->name(), "spare");
}

TEST(RemoteLinkSending, AWarmCycleThatSendsADoubleAndAVectorAllocatesNothing) {
    const auto transport = InProcessTransport::make();
    Engine engine;
    const auto endpoint = Endpoint::make("local", transport);
    const auto link = endpoint->link("peer");
    // Sources that keep their storage, as the link must: an Input's set() allocates.
    const auto level = dag::async::AsyncInput<double>::make("level", 0.0);
    const auto marks = dag::async::AsyncInput<std::vector<double>>::make("marks", {0.0, 0.0, 0.0});
    engine.addSource(level);
    engine.addSource(marks);
    link->output<double>("level", level);
    link->output<std::vector<double>>("marks", marks);
    // Outputs of the engine too: a second holder of each value.
    double sum = 0.0;
    engine.addOutput<double>(level, [&sum](const double v) { sum += v; });
    engine.addOutput<std::vector<double>>(marks, [&sum](const std::vector<double>& v) { sum += v[0]; });
    engine.install(endpoint);
    const auto peer = Peer::open(transport, "peer");
    transport->pump();
    peer->sayHello({}, {{"level", "f64", EdgeMode::Input, 0, Overflow::DropOldest},
                        {"marks", "vec<f64>", EdgeMode::Input, 0, Overflow::DropOldest}});
    peer->accept();
    transport->pump();
    peer->quiet = true;

    std::vector<double> next{0.0, 0.0, 0.0};
    double n = 0.0;
    const auto cycle = [&] {
        n += 1.0;
        next[0] = n;
        level->post(n);
        marks->post(next);
        engine.step();
        transport->pump();
    };
    for (int i = 0; i < 8; ++i) cycle();
    const std::size_t before = peer->quietMessages;

    EXPECT_EQ(allocation_counter::allocations_during([&] { cycle(); cycle(); cycle(); cycle(); }), 0);
    EXPECT_EQ(peer->quietMessages, before + 4);
    EXPECT_EQ(sum, 2.0 * (12.0 * 13.0 / 2.0));
}

// ── A restored engine ────────────────────────────────────────────────────────

/// An engine whose one link imports `x`, summed by a stateful node.
struct SumRig {
    explicit SumRig(const std::shared_ptr<dag::IStateStore>& store) {
        x = link->input<double>("x", 0.0);
        sum = dag::ts::RollingSumNode::make("sum", x, 8);
        engine.install(endpoint);
        engine.addOutput<double>(sum, [this](const double v) { delivered.push_back(v); });
        engine.setStateStore(store);
        peer = Peer::open(transport, "peer");
        transport->pump();
        peer->sayHello({{"x", "f64"}});
        peer->accept();
        transport->pump();
    }
    void send(const double value) {
        peer->frame(++frames, 1, [value](WireWriter& out) { inputEdge(out, 0, value); });
        transport->pump();
        engine.step();
    }

    std::shared_ptr<InProcessTransport> transport = InProcessTransport::make();
    Engine engine;
    EndpointPtr endpoint = Endpoint::make("local", transport);
    LinkPtr link = endpoint->link("peer");
    dag::remote::RemoteInputPtr<double> x;
    std::shared_ptr<dag::ts::RollingSumNode> sum;
    std::shared_ptr<Peer> peer;
    std::uint64_t frames = 0;
    std::vector<double> delivered;
};

TEST(RemoteLink, ARestoredNodeTakesNoSampleFromAnAbsentPeerAndGoesOnAtTheFirstFrame) {
    const auto store = std::make_shared<dag::InMemoryStateStore>();
    SumRig original(store);
    for (const double x : {1.0, 2.0, 3.0}) original.send(x);
    original.engine.saveState();
    EXPECT_EQ(original.sum->filled(), 3u);

    SumRig fresh(store);
    ASSERT_TRUE(fresh.engine.restoreState());
    fresh.engine.step();
    fresh.engine.step();
    EXPECT_EQ(fresh.sum->filled(), 3u);   // the absent value was not a sample
    EXPECT_EQ(fresh.delivered, (std::vector<double>{6.0}));
    fresh.send(10.0);
    EXPECT_EQ(fresh.sum->filled(), 4u);
    EXPECT_EQ(fresh.delivered, (std::vector<double>{6.0, 16.0}));
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
