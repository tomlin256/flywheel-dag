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
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "allocation_counter.hpp"
#include "flywheel/dag.hpp"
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

    void onUp(IChannel&) override { told.emplace_back("up"); }
    void onMessage(IChannel&, const ByteSpan message) override {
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
    protocol::Hello hello;   // the link's, as last received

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
    EXPECT_EQ(rig.link->statusNode()->name(), "peer.@status");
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

TEST(RemoteLink, WhatAGraphWouldSeeWakesTheEngineAndWhatItWouldNotDoesNot) {
    Rig rig;
    int wakes = 0;
    rig.link->setWakeHook([&wakes] { ++wakes; });
    rig.join();
    EXPECT_EQ(wakes, 0);   // hello and accept change nothing a graph sees
    rig.firstFrame(1.0);
    EXPECT_EQ(wakes, 1);
    EXPECT_EQ(rig.link->pendingCount(), 1u);
    rig.step();
    EXPECT_EQ(rig.link->pendingCount(), 0u);
    rig.transport->sever("peer");
    rig.transport->pump();
    EXPECT_EQ(wakes, 2);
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
